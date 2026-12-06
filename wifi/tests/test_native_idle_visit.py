#!/usr/bin/env python3
"""IV (idle visits): the production idle-visit decision of qwz_mon.c, driven over a small clock model.

A coex AWDL cell on another channel used to visit it 100 ms on / 100 ms off for as long as it ran, queued data or
not, so the station gave up about half its air time and the driver sent a WMI scan command every 200 ms just to
keep AirDrop visible. This test compiles the real qwz_mon_idle_now / qwz_mon_native_activity and the real decision
block of qwz_mon_reap, and checks that

  * with no native data demand the visits become sparse (64 ms after >= 940 ms on the station channel),
  * any data demand restores the configured profile and the aligned planner immediately, and cuts a pending idle
    rest short,
  * a same-channel cell (home listen) and debug.qwz.nativeidlevisit=0 keep the old behaviour.

It then measures, with the same 10 ms tick / 6 ms command-to-channel model as test_native_visit_alignment.py, how
much station air time the sparse profile gives back.
"""
from pathlib import Path
import re
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
mon = (root / 'qwz/qwz_mon.c').read_text()

start = mon.index('#define QWZ_MON_IDLE_DWELL_MS')
end = mon.index('\nstatic void\nqwz_mon_reap(void *arg)', start)
idle = mon[start:end]
assert 'qwz_mon_idle_now(struct qwz_softc *sc, uint64_t now)' in idle
assert 'qwz_mon_native_activity(int active)' in idle

decide_start = mon.index('\t\tif (!sc->mon_dwell_inflight &&\n\t\t    now >= __atomic_load_n(&sc->mon_dwell_next_ns, __ATOMIC_RELAXED)) {\n\t\t\tint start = 0;')
decide_end = mon.index('\t{\t/* K2c (C2), debug.qwz.monreap', decide_start)
decide = mon[decide_start:decide_end]
# Drop the closing brace of the enclosing `if (sc->mon_coex && ...)`: the block is wrapped in a function here.
assert decide.endswith('\n\t}\n'), repr(decide[-40:])
decide = decide[:-len('\n\t}\n')] + '\n'
# The block must be the whole decision: one outer guard, the three cases, and the single start path.
assert decide.count('task_add(systq, &sc->mon_dwell_task);') == 1, 'exactly one place may start a visit'
assert 'qwz_mon_dwell_plan(sc, now)' in decide, 'demand must still reach the aligned planner'
assert 'QWZ_MON_IDLE_REST_NS' in decide, 'the sparse rest must gate the idle visit'
assert 'QWZ_MON_IDLE_DWELL_MS' in decide, 'the idle visit must be short'

task = mon[mon.index('qwz_mon_dwell_task_fn(void *arg)\n{'):]
assert 'sc->mon_dwell_plan_ms > 0 ? sc->mon_dwell_plan_ms' in task[:1500], 'the visit must use the planned length'

code = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
using namespace std;

struct qwz_softc {
    int mon_dwell_plan_ms = 0;
    int mon_dwell_inflight = 0, mon_dwell_onchannel = 0, mon_dwell_submitting = 0;
    int mon_active = 1, mon_coex = 1;
    uint64_t mon_dwell_ended_ns = 0, mon_dwell_next_ns = 0, mon_dwell_sent_ns = 0;
    uint64_t mon_native_activity_ns = 0;
    int mon_dwell_task = 0;
    struct { uint32_t dwell_idle = 0, dwell_wake = 0, dwell_aligned = 0; } mon_stats;
};

static struct qwz_softc *qwz_mon_sc;
static int qwz_nativeidlevisit = 1;
static int qwz_mon_native_peers = 0;
static uint64_t clockNS = 0;
static uint64_t getnsecuptime() { return clockNS; }

static void *systq;
static int tasksAdded;
static void task_add(void *, void *) { ++tasksAdded; }

/* The aligned planner of qwz_mon.c stands in as itself: it is asked, or it is not. */
static int plannerAsked, plannerAnswer = 1, plannerMS = 130;
static int qwz_mon_dwell_plan(struct qwz_softc *sc, uint64_t) {
    ++plannerAsked; sc->mon_dwell_plan_ms = plannerMS; return plannerAnswer;
}

''' + idle + r'''

/* The decision block of qwz_mon_reap, verbatim. */
static int
reap_decide(struct qwz_softc *sc, uint64_t now, int home_listen)
{
''' + decide + r'''
    return sc->mon_dwell_inflight;
}

static const uint64_t MS = 1000000ULL;

/* The 10 ms timer tick, 6 ms from command to channel, the configured 100/100 profile. */
static void
simulate(struct qwz_softc &sc, uint64_t seconds, bool demand)
{
    uint64_t away = 0, visits = 0;
    const uint64_t end = clockNS + seconds * 1000 * MS;
    while (clockNS < end) {
        if (demand && (clockNS / MS) % 50 == 0)
            qwz_mon_native_activity(1);
        if (reap_decide(&sc, clockNS, 0)) {
            const uint64_t on = clockNS + 6 * MS;
            const uint64_t off = on + uint64_t(sc.mon_dwell_plan_ms > 0 ? sc.mon_dwell_plan_ms : 100) * MS;
            away += off - clockNS;
            ++visits;
            clockNS = off;
            sc.mon_dwell_inflight = 0;
            sc.mon_dwell_ended_ns = off;
            sc.mon_dwell_next_ns = off + 100 * MS;
            continue;
        }
        clockNS += 10 * MS;
    }
    printf("  %-22s visits %4llu, radio away from the station %5.1f%%\n",
        demand ? "data demand" : "no data demand",
        (unsigned long long)visits, 100.0 * double(away) / double(seconds * 1000 * MS));
    assert(visits > 0);
}

int main()
{
    struct qwz_softc sc;

    /* 1. No demand at all: never started, the planner is not asked, the plan stays ordinary. */
    clockNS = 10000 * MS;
    sc.mon_dwell_next_ns = 0;
    assert(qwz_mon_idle_now(&sc, clockNS) == 1);
    assert(reap_decide(&sc, clockNS, 0) == 1 && sc.mon_dwell_plan_ms == QWZ_MON_IDLE_DWELL_MS);
    assert(sc.mon_stats.dwell_idle == 1 && plannerAsked == 0);

    /* 2. Idle, but the last visit ended less than the sparse rest ago: no visit, and nothing is deferred. */
    sc = qwz_softc();
    sc.mon_dwell_ended_ns = clockNS - 500 * MS;
    sc.mon_dwell_next_ns = clockNS - 400 * MS;
    assert(reap_decide(&sc, clockNS, 0) == 0 && sc.mon_dwell_inflight == 0);
    assert(sc.mon_dwell_plan_ms == 0 && plannerAsked == 0 && sc.mon_stats.dwell_idle == 0);

    /* 3. Idle and the sparse rest has passed: one short visit. */
    sc.mon_dwell_ended_ns = clockNS - 950 * MS;
    assert(reap_decide(&sc, clockNS, 0) == 1 && sc.mon_dwell_plan_ms == QWZ_MON_IDLE_DWELL_MS);
    assert(sc.mon_stats.dwell_idle == 1);

    /* 4. A clock that went back never starves the cell. */
    sc = qwz_softc();
    sc.mon_dwell_ended_ns = clockNS + 50 * MS;
    assert(reap_decide(&sc, clockNS, 0) == 1);

    /* 5. Data demand: the configured profile and the aligned planner at once, even inside an idle rest. */
    sc = qwz_softc();
    sc.mon_dwell_ended_ns = clockNS - 10 * MS;
    sc.mon_dwell_next_ns = clockNS - 5 * MS;
    sc.mon_native_activity_ns = clockNS - 100 * MS;
    assert(qwz_mon_idle_now(&sc, clockNS) == 0);
    plannerMS = 130;
    assert(reap_decide(&sc, clockNS, 0) == 1 && sc.mon_dwell_plan_ms == 130 && plannerAsked == 1);
    assert(sc.mon_stats.dwell_idle == 0);

    /* 6. The hold expires 1.5 s after the last demand. */
    sc.mon_native_activity_ns = clockNS - QWZ_MON_IDLE_HOLD_NS + 1;
    assert(qwz_mon_idle_now(&sc, clockNS) == 0);
    sc.mon_native_activity_ns = clockNS - QWZ_MON_IDLE_HOLD_NS;
    assert(qwz_mon_idle_now(&sc, clockNS) == 1);

    /* 7. A same-channel cell costs the station nothing and keeps its ordinary visit. */
    sc = qwz_softc();
    assert(reap_decide(&sc, clockNS, 1) == 1 && sc.mon_dwell_plan_ms == 0 && plannerAsked == 1);

    /* 8. The switch restores the old fixed profile. */
    qwz_nativeidlevisit = 0;
    sc = qwz_softc();
    assert(qwz_mon_idle_now(&sc, clockNS) == 0);
    assert(reap_decide(&sc, clockNS, 0) == 1 && plannerAsked == 2 && sc.mon_stats.dwell_idle == 0);
    qwz_nativeidlevisit = 1;

    /* 9. qwz_mon_native_activity cuts a pending idle rest short. */
    sc = qwz_softc();
    qwz_mon_sc = &sc;
    clockNS = 5000 * MS;
    sc.mon_dwell_next_ns = clockNS + 800 * MS;
    qwz_mon_native_activity(1);
    assert(sc.mon_dwell_next_ns == clockNS && sc.mon_stats.dwell_wake == 1);
    assert(sc.mon_native_activity_ns == clockNS);
    /* No cell, no demand, or a visit already in flight: nothing is touched. */
    sc.mon_dwell_next_ns = clockNS + 800 * MS;
    qwz_mon_native_activity(0);
    assert(sc.mon_dwell_next_ns == clockNS + 800 * MS && sc.mon_stats.dwell_wake == 1);
    sc.mon_coex = 0;
    qwz_mon_native_activity(1);
    assert(sc.mon_stats.dwell_wake == 1);
    sc.mon_coex = 1;
    sc.mon_dwell_inflight = 1;
    qwz_mon_native_activity(1);
    assert(sc.mon_dwell_next_ns == clockNS + 800 * MS && sc.mon_stats.dwell_wake == 1);

    /* 10. What the station gets back over 60 s. */
    clockNS = 100 * MS;
    sc = qwz_softc();
    simulate(sc, 60, true);
    const double busy = 0;   /* placeholder, printed above */
    (void)busy;
    clockNS = 100 * MS;
    sc = qwz_softc();
    simulate(sc, 60, false);

    puts("actual idle-visit decision of qwz_mon.c: PASS");
}
'''
with tempfile.TemporaryDirectory(prefix='qwz-idle-visit-') as directory:
    src = Path(directory) / 'test.cpp'
    exe = Path(directory) / 'test'
    src.write_text(code)
    subprocess.run(['xcrun', 'clang++', '-std=c++14', '-Wall', '-Wno-unused-function',
                    str(src), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
