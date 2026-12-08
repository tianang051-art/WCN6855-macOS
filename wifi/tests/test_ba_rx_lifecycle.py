#!/usr/bin/env python3
"""Compile real RX BA teardown, control taskq routing, and zombie-BA watchdog from qwz.c."""
from pathlib import Path
import re
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
source = (root / "qwz/qwz.c").read_text()


def function(name):
    match = re.search(r"(?:static inline |static )?(?:struct taskq \*|int|void)\n" + name + r"\(", source)
    assert match, name
    start = match.start()
    end = source.index("{", match.end()) + 1
    depth = 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[start:end]


prefix = r'''
#include <cassert>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>

constexpr int IEEE80211_NUM_TID = 16;
constexpr int IEEE80211_S_RUN = 4;
constexpr int IEEE80211_BA_AGREED = 2;
constexpr int IEEE80211_REASON_TIMEOUT = 39;
constexpr int ATH11K_FLAG_CRASH_FLUSH = 0;
constexpr int ATH11K_SCAN_IDLE = 0;
constexpr int ATH11K_SCAN_RUNNING = 2;

struct taskq { int id = 0; };
struct task { int adds = 0; };
struct ieee80211_rx_ba { int ba_state = IEEE80211_BA_AGREED; uint16_t ba_winstart = 0, ba_winsize = 64; };
struct ieee80211_node {
    uint8_t ni_macaddr[6]{};
    ieee80211_rx_ba ni_rx_ba[IEEE80211_NUM_TID]{};
};
struct qwz_node {
    ieee80211_node ni;
    uint16_t peer_id = 1;
};
struct ieee80211com {
    int ic_state = IEEE80211_S_RUN;
    ieee80211_node *ic_bss = nullptr;
    void *ic_softc = nullptr;
};
struct dp_rx_tid {
    uint8_t tid = 0;
    int active = 0;
    uint32_t ba_win_sz = 64;
    uint64_t paddr = 0;
};
struct ath11k_peer {
    dp_rx_tid rx_tid[IEEE80211_NUM_TID + 1]{};
};
struct qwz_ba_task_data {
    uint32_t start_tidmask = 0;
    uint32_t stop_tidmask = 0;
    uint32_t gen = 0;
    uint32_t queued_gen = 0;
};
struct qwz_vif { int vdev_id = 0; };
struct qwz_softc {
    struct { const char *dv_xname = "qwz0"; } sc_dev;
    qwz_vif sc_vif;
    ieee80211com sc_ic;
    taskq *sc_ctrlwq = nullptr;
    qwz_ba_task_data ba_rx;
    struct {
        uint64_t rx_msdus = 0;
        uint64_t rx_batches = 0;
        uint64_t prev_msdus = 0;
        uint64_t prev_batches = 0;
        uint32_t bad_streak = 0;
        uint32_t cooldown_sec = 0;
        uint32_t backoff_sec = 0;
        uint32_t recoveries = 0;
        uint32_t addba_tx_retries = 0;
        uint32_t reo_cmd_fails = 0;
    } ba_mon;
    struct { int state = ATH11K_SCAN_IDLE; } scan;
    task ba_task;
    uint32_t sc_flags = 0;
    int task_refs = 0;
};

static ath11k_peer g_peer;
static taskq g_systq{1}, g_ctrlwq{2};
static taskq *systq = &g_systq;
static taskq *last_tq = nullptr;
static int qwz_barecover = 1;
static int delba_sent = 0;
static uint8_t last_delba_tid = 255;

static int splnet() { return 0; }
static void splx(int) {}
static int test_bit(int bit, uint32_t flags) { return (flags >> bit) & 1; }
static void refcnt_rele_wake(int *r) { --(*r); }
static void qwz_add_task(qwz_softc *sc, taskq *tq, task *t) { last_tq = tq; ++t->adds; ++sc->task_refs; }
static const char *ether_sprintf(const uint8_t *) { return "50:88:11:bb:85:4b"; }
static void qwz_log(const char *, ...) {}
static ath11k_peer *qwz_peer_find_by_id(qwz_softc *, uint16_t) { return &g_peer; }
static void ieee80211_delba_request(ieee80211com *, ieee80211_node *, uint16_t, uint8_t, uint8_t tid) {
    ++delba_sent;
    last_delba_tid = tid;
}

static dp_rx_tid *last_reo_tid = nullptr;
static uint32_t last_reo_winsz = 0;
static int reo_updates = 0;
static int wmi_stops = 0;
static uint8_t last_wmi_tid = 255;
static uint64_t last_wmi_paddr = 0;

static int qwz_peer_rx_tid_reo_update(qwz_softc *, ath11k_peer *,
    dp_rx_tid *rx_tid, uint32_t ba_win_sz, uint16_t, int) {
    ++reo_updates;
    last_reo_tid = rx_tid;
    last_reo_winsz = ba_win_sz;
    rx_tid->ba_win_sz = ba_win_sz;
    return 0;
}

static int qwz_wmi_peer_rx_reorder_queue_setup(qwz_softc *, int, uint8_t,
    uint8_t *, uint64_t paddr, uint8_t tid, int, uint32_t) {
    ++wmi_stops;
    last_wmi_tid = tid;
    last_wmi_paddr = paddr;
    return 0;
}

static int agg_starts = 0;
static uint32_t started_tids = 0;
static int clear_on_first_start = 0;
void qwz_ba_clear(qwz_softc *sc);

static void qwz_rx_agg_start(qwz_softc *sc, ieee80211_node *, uint8_t tid,
    uint16_t, uint16_t) {
    ++agg_starts;
    started_tids |= (1U << tid);
    if (clear_on_first_start) {
        clear_on_first_start = 0;
        qwz_ba_clear(sc);
    }
}
'''

names = [
    "qwz_ctrl_tq",
    "qwz_rx_agg_stop",
    "qwz_ba_clear",
    "qwz_ba_watchdog_tick",
    "qwz_ba_task",
    "qwz_ampdu_rx_start",
    "qwz_ampdu_rx_stop",
]

main = r'''
int main() {
    qwz_softc sc;
    qwz_node bss;
    sc.sc_ic.ic_softc = &sc;
    sc.sc_ic.ic_bss = &bss.ni;
    sc.sc_ic.ic_state = IEEE80211_S_RUN;
    sc.sc_ctrlwq = &g_ctrlwq;

    for (uint8_t i = 0; i < IEEE80211_NUM_TID; ++i) {
        g_peer.rx_tid[i].tid = i;
        g_peer.rx_tid[i].active = 1;
        g_peer.rx_tid[i].ba_win_sz = 64;
        g_peer.rx_tid[i].paddr = 0x100000ULL + i * 0x1000ULL;
    }

    // 1. BA work routes to dedicated sc_ctrlwq (not systq), and stopping TID 6 never touches TID 0.
    qwz_ampdu_rx_stop(&sc.sc_ic, &bss.ni, 6);
    assert(last_tq == &g_ctrlwq);
    qwz_ba_task(&sc);
    assert(reo_updates == 1 && wmi_stops == 1);
    assert(last_reo_tid == &g_peer.rx_tid[6]);
    assert(last_reo_winsz == 1 && g_peer.rx_tid[6].ba_win_sz == 1 && g_peer.rx_tid[0].ba_win_sz == 64);
    assert(last_wmi_tid == 6 && last_wmi_paddr == g_peer.rx_tid[6].paddr);

    // 2. Start then stop on same TID: latest intent wins.
    qwz_ampdu_rx_start(&sc.sc_ic, &bss.ni, 2);
    assert(last_tq == &g_ctrlwq);
    qwz_ampdu_rx_stop(&sc.sc_ic, &bss.ni, 2);
    qwz_ba_task(&sc);
    assert(agg_starts == 0 && reo_updates == 2 && last_reo_tid == &g_peer.rx_tid[2]);
    assert(g_peer.rx_tid[0].ba_win_sz == 64);

    // 3. Stale queued BA work dropped after qwz_ba_clear.
    qwz_ampdu_rx_start(&sc.sc_ic, &bss.ni, 0);
    qwz_ba_clear(&sc);
    qwz_ba_task(&sc);
    assert(agg_starts == 0);

    // 4. Mid-loop generation change aborts remaining TIDs.
    qwz_ampdu_rx_start(&sc.sc_ic, &bss.ni, 0);
    qwz_ampdu_rx_start(&sc.sc_ic, &bss.ni, 6);
    clear_on_first_start = 1;
    qwz_ba_task(&sc);
    assert(agg_starts == 1 && started_tids == (1U << 0) && sc.ba_rx.start_tidmask == 0);

    // 5. Zombie-BA watchdog: low load never triggers.
    for (int i = 0; i < 10; ++i) {
        sc.ba_mon.rx_msdus += 100;
        sc.ba_mon.rx_batches += 100;
        qwz_ba_watchdog_tick(&sc);
    }
    assert(delba_sent == 0);

    // 6. Healthy high load (>= 4 MSDU/batch) never triggers.
    for (int i = 0; i < 10; ++i) {
        sc.ba_mon.rx_msdus += 1000;
        sc.ba_mon.rx_batches += 50;
        qwz_ba_watchdog_tick(&sc);
    }
    assert(delba_sent == 0);

    // 7. Sustained zombie BA (< 2 MSDU/batch at >= 300 pkt/s) triggers DELBA on 5th second with 30s cooldown.
    for (int i = 0; i < 4; ++i) {
        sc.ba_mon.rx_msdus += 600;
        sc.ba_mon.rx_batches += 550;
        qwz_ba_watchdog_tick(&sc);
    }
    assert(delba_sent == 0);
    sc.ba_mon.rx_msdus += 600;
    sc.ba_mon.rx_batches += 550;
    qwz_ba_watchdog_tick(&sc);
    assert(delba_sent == 1 && last_delba_tid == 0 && sc.ba_mon.cooldown_sec == 30 && sc.ba_mon.backoff_sec == 30);

    // 8. During cooldown, no DELBA spam; after 30s cooldown, next 5 bad seconds trigger DELBA #2 with 60s backoff.
    for (int i = 0; i < 30; ++i) {
        sc.ba_mon.rx_msdus += 600;
        sc.ba_mon.rx_batches += 550;
        qwz_ba_watchdog_tick(&sc);
    }
    assert(delba_sent == 2 && sc.ba_mon.backoff_sec == 60 && sc.ba_mon.cooldown_sec == 60);

    // 9. Healthy aggregation resets backoff.
    sc.ba_mon.rx_msdus += 1200;
    sc.ba_mon.rx_batches += 40;
    qwz_ba_watchdog_tick(&sc);
    assert(sc.ba_mon.backoff_sec == 0 && sc.ba_mon.bad_streak == 0);

    // 10. Scan or barecover=0 suppresses trigger.
    sc.ba_mon.cooldown_sec = 0;
    qwz_barecover = 0;
    for (int i = 0; i < 6; ++i) {
        sc.ba_mon.rx_msdus += 600;
        sc.ba_mon.rx_batches += 550;
        qwz_ba_watchdog_tick(&sc);
    }
    assert(delba_sent == 2);
    qwz_barecover = 1;
    sc.scan.state = ATH11K_SCAN_RUNNING;
    for (int i = 0; i < 6; ++i) {
        sc.ba_mon.rx_msdus += 600;
        sc.ba_mon.rx_batches += 550;
        qwz_ba_watchdog_tick(&sc);
    }
    assert(delba_sent == 2);

    puts("ok: control taskq isolation, TID indexing, association generation, and zombie-BA watchdog PASS");
    return 0;
}
'''

code = prefix + "\n\n".join(function(n) for n in names) + "\n" + main
with tempfile.TemporaryDirectory(prefix="qwz-ba-lifecycle-") as td:
    src = Path(td) / "test.cpp"
    exe = Path(td) / "test"
    src.write_text(code)
    subprocess.run([
        "xcrun", "clang++", "-std=c++14", "-Wall", "-Wextra", "-Wno-unused-parameter", "-Werror",
        "-fsanitize=address,undefined", str(src), "-o", str(exe),
    ], check=True)
    subprocess.run([str(exe)], check=True)
