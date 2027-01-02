/*
 * qwz_mon - monitor-mode capture on the WCN6855 (see qwz_mon.h).
 *
 * Copyright (c) 2026 razvanccr. GPL-2.0-or-later (see LICENSE).
 */
#include "qwz_compat.h"
#include "qwzreg.h"
#include "qwzvar.h"
#include "qwz_mon.h"
#include "qwz_awdl0.h"

/* qwz.c keeps these Linux porting macros private; same definitions. */
#ifndef __bf_shf
#define __bf_shf(x) (__builtin_ffsll(x) - 1)
#endif
#ifndef FIELD_GET
#define FIELD_GET(_m, _v) ((typeof(_m))(((_v) & (_m)) >> __bf_shf(_m)))
#endif
#ifndef FIELD_PREP
#define FIELD_PREP(_m, _v) (((typeof(_m))(_v) << __bf_shf(_m)) & (_m))
#endif

/*
 * The WCL scan gate lives in the Airport build only: the Ethernet-style QwzMac
 * product has no IO80211 layer, so 'struct ieee80211com' there carries no
 * ic_wcl_* members at all (ieee80211_var.h puts them behind AIRPORT_WCL). This
 * file is compiled into both products, so every test of "a WCL scan is asking
 * for the radio" must go through this; on QwzMac there is no such scan and the
 * answer is always false.
 */
#ifdef AIRPORT_WCL
#define QWZ_WCL_SCAN_REQ(ic)	((ic)->ic_wcl_scan_requested)
#else
#define QWZ_WCL_SCAN_REQ(ic)	(0)
#endif

/* qwz.c (no shared header: OpenBSD keeps its prototypes in the .c) */
int	qwz_wmi_vdev_create(struct qwz_softc *, uint8_t *, struct vdev_create_params *);
int	qwz_wmi_vdev_start(struct qwz_softc *, struct wmi_vdev_start_req_arg *, int, int);
int	qwz_wmi_vdev_up(struct qwz_softc *, uint32_t, uint32_t, uint32_t, const uint8_t *, uint8_t *, uint32_t, uint32_t);
int	qwz_wmi_vdev_down(struct qwz_softc *, uint32_t, uint8_t);
int	qwz_wmi_vdev_stop(struct qwz_softc *, uint8_t, uint8_t);
int	qwz_wmi_vdev_set_param_cmd(struct qwz_softc *, uint32_t, uint8_t, uint32_t, uint32_t);
int	qwz_wmi_pdev_set_param(struct qwz_softc *, uint32_t, uint32_t, uint8_t);	/* K1 (W3) */
void	qwz_mac_vdev_chan_args(struct qwz_softc *, struct ieee80211_node *, struct wmi_vdev_start_req_arg *);	/* K5 (L1-C4): the station's own vdev-start channel arguments */
int	qwz_mac_setup_vdev_create_params(struct qwz_softc *, struct qwz_vif *, struct qwz_pdev *, struct vdev_create_params *);
int	qwz_mac_op_update_vif_offload(struct qwz_softc *, struct qwz_pdev *, struct qwz_vif *);
int	qwz_get_num_chains(uint32_t);
int	qwz_dp_tx_htt_rx_filter_setup(struct qwz_softc *, uint32_t, int, enum hal_ring_type, size_t, struct htt_rx_ring_tlv_filter *);
uint8_t	qwz_htc_get_credit_allocation(struct qwz_htc *, uint16_t);
struct mbuf *qwz_wmi_alloc_mbuf(size_t);
int	qwz_wmi_cmd_send(struct qwz_pdev_wmi *, struct mbuf *, uint32_t);
int	qwz_wmi_cmd_send_nowait(struct qwz_pdev_wmi *, struct mbuf *, uint32_t);
int	qwz_mac_mgmt_tx_wmi(struct qwz_softc *, struct qwz_vif *, uint8_t, struct ieee80211_node *, struct mbuf *);
int	qwz_peer_create(struct qwz_softc *, struct qwz_vif *, uint8_t, struct ieee80211_node *, struct peer_create_params *);
int	qwz_wmi_send_peer_create_cmd(struct qwz_softc *, uint8_t, struct peer_create_params *);
int	qwz_wmi_send_peer_delete_cmd(struct qwz_softc *, const uint8_t *, uint8_t, uint8_t);
int	qwz_peer_delete(struct qwz_softc *, uint32_t, uint8_t, struct ath11k_peer *);
struct ath11k_peer *qwz_peer_find_by_addr(struct qwz_softc *, const uint8_t *);
IOCommandGate *qwz_compat_gate(void);
int	qwz_awdl_vdev_busy(struct qwz_softc *);
int	qwz_mon_awdl_addr_ours(struct qwz_softc *, const uint8_t *);
int	qwz_mac_vdev_restart(struct qwz_softc *, struct qwz_vif *, int);

/* ---- M1 transmit state ----------------------------------------------- */

static void qwz_mon_sender_peer(struct qwz_softc *, const uint8_t *, int);
static void qwz_mon_coex_quota_apply(struct qwz_softc *, int);	/* F2-3 */
static void qwz_mon_coex_quota_clear(struct qwz_softc *);
static void qwz_mon_native_auto_start(struct qwz_softc *);
static int qwz_mon_parse_mac(const char *, uint8_t *);
static void qwz_mon_radio_rx_tick(struct qwz_softc *);
static uint8_t *mon_mgmt_buf;	/* QWZ_MONCAP_MAXFRAME bytes, accessed under the gate. */
static struct qwz_softc *qwz_mon_sc;	/* the one softc; set by qwz_mon_attach() */

uint32_t qwz_mon_tx_mode;		/* bit 2: auto unicast reply */
uint32_t qwz_mon_hold;			/* debug.qwz.monhold (qwz_mon.h) */
static int qwz_mon_run_raised;		/* fix F4: THIS cell raised IFF_RUNNING (qwz_mon_start); qwz_mon_stop and qwz_mon_epoch_reset clear the flag only then, not by the monhold value read at stop time */

/* Private KPI (xnu kpi_interface.h under KERNEL_PRIVATE); C linkage. */
#ifdef __cplusplus
extern "C" {
#endif
extern errno_t ifnet_set_eflags(ifnet_t, u_int32_t new_flags, u_int32_t mask);
extern u_int32_t ifnet_eflags(ifnet_t);
/* xnu: the delegate lends its family/subfamily to IFNET_IS_WIFI() & co. */
extern errno_t ifnet_set_delegate(ifnet_t, ifnet_t delegated);
#ifdef __cplusplus
}
#endif
#define QWZ_IFEF_AWDL	0x00100000

int
qwz_mon_awdlif(const char *cmd)
{
	ifnet_t ifp, dlg = NULL;
	char name[IFNAMSIZ], dname[IFNAMSIZ];
	const char *p = cmd, *eq;
	int clear = 0, err;
	size_t n;
	u_int32_t before, after;

	/* "feth0", "feth0=en3" (delegate to the Wi-Fi interface too), "-feth0". */
	if (p[0] == '-') {
		clear = 1;
		p++;
	}
	eq = strchr(p, '=');
	n = eq ? (size_t)(eq - p) : strlen(p);
	if (n == 0 || n >= sizeof(name))
		return EINVAL;
	memcpy(name, p, n);
	name[n] = 0;
	dname[0] = 0;
	if (eq && !clear) {
		if (strlen(eq + 1) == 0 || strlen(eq + 1) >= sizeof(dname))
			return EINVAL;
		strlcpy(dname, eq + 1, sizeof(dname));
	}
	err = ifnet_find_by_name(name, &ifp);
	if (err)
		return err;
	if (dname[0] != 0) {
		err = ifnet_find_by_name(dname, &dlg);
		if (err) {
			ifnet_release(ifp);
			return err;
		}
	}
	if (clear)
		(void)ifnet_set_delegate(ifp, NULL);
	else if (dlg != NULL) {
		err = ifnet_set_delegate(ifp, dlg);
		printf("qwz: mon: awdlif %s: delegate %s -> %d\n", name, dname, err);
	}
	before = ifnet_eflags(ifp);
	err = ifnet_set_eflags(ifp, clear ? 0 : QWZ_IFEF_AWDL, QWZ_IFEF_AWDL);
	after = ifnet_eflags(ifp);
	printf("qwz: mon: awdlif %s: %s IFEF_AWDL -> %d, eflags 0x%08x -> 0x%08x\n",
	    name, clear ? "clear" : "set", err, before, after);
	if (dlg != NULL)
		ifnet_release(dlg);
	ifnet_release(ifp);
	return err;
}

int
qwz_mon_holding(struct ieee80211com *ic)
{
	struct qwz_softc *sc = ic ? (struct qwz_softc *)ic->ic_if.if_softc : NULL;

	/* K5 (L1-C5): a coex cell runs beside a genuinely running station; that is not the hold state (Wi-Fi off/on must run the real stop/init) */
	if (sc != NULL && sc->mon_coex)
		return 0;
	/* merge glue (D1): a torn-down, crashed or DEAD firmware never holds; the next enable then runs the full qwz_init */
	return sc != NULL && qwz_mon_hold != 0 && sc->mon_active && sc->fw_initialized && !QWZ_CRASHED(sc);
}

/* K5 (L1-C5): a coex cell is running beside the station (mon_coex is 1 only then; it is set just before mon_active and cleared with it) */
int
qwz_mon_coex_running(struct qwz_softc *sc)
{
	return sc != NULL && sc->mon_active && sc->mon_coex && sc->fw_initialized && !QWZ_CRASHED(sc);
}

/* W9: a native cell is up on the associated station's own primary channel: the case without visits, where nothing brings reception back by itself. */
static int
qwz_mon_native_same_channel_up(struct qwz_softc *sc)
{
	return qwz_mon_coex_running(sc) && sc->mon_native_owned && sc->sc_monvif.is_up &&
	    sc->sc_ic.ic_state == IEEE80211_S_RUN && sc->sc_ic.ic_bss != NULL &&
	    sc->sc_ic.ic_bss->ni_chan != NULL && sc->mon_freq != 0 &&
	    sc->sc_ic.ic_bss->ni_chan->ic_freq == sc->mon_freq;
}

/* Legacy diagnostic holds remain cache-only; native AWDL shares real scans. */
int
qwz_mon_scan_hold(struct ieee80211com *ic)
{
	struct qwz_softc *sc = ic ? (struct qwz_softc *)ic->ic_if.if_softc : NULL;

	/* Native AWDL yields its visits to a real scan in qwz_scan(). The old
	 * diagnostic listener keeps its explicit cache-only policy.
	 * W9, debug.qwz.nativescanhold (default 0): a native cell on the station's own channel may be given that policy too. */
	return qwz_mon_holding(ic) || (qwz_moncoexscan != 0 &&
	    qwz_mon_coex_running(sc) && !sc->mon_native_owned) ||
	    (qwz_nativescanhold != 0 && sc != NULL && qwz_mon_native_same_channel_up(sc));
}

/* W9 (qwz_scanfix.h): a station scan ended. Only notes the time; the cell's timer hands the repair to the task. */
void
qwz_mon_scanfix_scan_finished(struct qwz_softc *sc)
{
	if (sc == NULL || sc != qwz_mon_sc)
		return;
	qwz_scanfix_scan_finished(&sc->mon_scanfix, qwz_nativescanfix > 0 && qwz_mon_native_same_channel_up(sc), getnsecuptime());
}

/* W7: a normal scan replaces the scan engine's promiscuous receive mode.
 * Keep action-frame reception requested when a native listener shares the
 * associated station's primary channel. There is no later off-channel visit
 * to request it again in this case. Scans still run, with their real results;
 * station/AWDL ownership and validation remain in the receive path. */
int
qwz_mon_scan_promisc(struct qwz_softc *sc)
{
	if (!qwz_nativescanpromisc || !qwz_mon_coex_running(sc) ||
	    !sc->mon_native_owned || !sc->sc_monvif.is_up ||
	    sc->sc_ic.ic_state != IEEE80211_S_RUN || sc->sc_ic.ic_bss == NULL ||
	    sc->sc_ic.ic_bss->ni_chan == NULL || sc->mon_freq == 0)
		return 0;
	return sc->sc_ic.ic_bss->ni_chan->ic_freq == sc->mon_freq;
}

/* W8: normal scans do not leave broadcast action reception enabled on this
 * firmware (w7 hardware capture). Opt-in home-channel listens use the same
 * passive/promiscuous scan command and scan-yield ownership as other-channel
 * visits; no vdev restart, filter swap or firmware-owned buffer reclamation. */
static int
qwz_mon_home_listen(struct qwz_softc *sc)
{
	if (!qwz_nativehomelisten || !qwz_mon_coex_running(sc) ||
	    !sc->mon_native_owned || !sc->sc_monvif.is_up ||
	    sc->sc_ic.ic_state != IEEE80211_S_RUN || sc->sc_ic.ic_bss == NULL ||
	    sc->sc_ic.ic_bss->ni_chan == NULL || sc->mon_freq == 0)
		return 0;
	return sc->sc_ic.ic_bss->ni_chan->ic_freq == sc->mon_freq;
}

/* K5 (L1-C12): qwz_mon_coex_running for a caller that only has the ieee80211com */
int
qwz_mon_coex_running_ic(struct ieee80211com *ic)
{
	return qwz_mon_coex_running(ic ? (struct qwz_softc *)ic->ic_if.if_softc : NULL);
}

/*
 * K5 (L1-C2): 1 while qwz_mon_start of a coex cell is in progress (mon_coex_setup) or the coex cell runs (mon_coex). The create, start and filter code of
 * a cell takes its coex branches on this, because mon_coex itself is only set just before mon_active.
 */
#define QWZ_MON_COEX_ON(sc)	((sc)->mon_coex || (sc)->mon_coex_setup)
/* K5 (L1-C2): ends the setup window of a coex start (the newstate task waits on it for at most 2 s) */
#define QWZ_MON_COEX_SETUP_END(sc)	do { (sc)->mon_coex_setup = 0; wakeup(&(sc)->mon_coex_setup); } while (0)
/* K5 (L1-C14): the deaf-station probe after a coex cell stop: station frame counters at the stop, and how far the escalation went (0 none, 1 silent logged, 2 filter restored, 3 vdev restarted, 4 init queued) */
static uint32_t qwz_mon_probe_data0, qwz_mon_probe_mgmt0;
static int qwz_mon_probe_step;
static uint8_t mon_psf[512];		/* last PSF heard, without FCS */
static size_t mon_psf_len;
static uint8_t mon_psf_src[6];
static uint64_t mon_last_tx_ns;
static uint16_t mon_tx_seq;
/* merge glue (D7): ItlQwz re-allocates the softc after a failed attach, so "the maps exist" is read from the softc, never from a static flag */
static inline int
qwz_mon_have_maps(struct qwz_softc *sc)
{
	return sc->sc_monvif.txmgmt.data[0].map != NULL;
}
static const uint8_t qwz_awdl_bssid[6] = { 0x00, 0x25, 0x00, 0xff, 0x94, 0x73 };
static const uint8_t qwz_bcast[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };

/*
 * K5 (L1-C6): the station's management frames while a coex cell runs, tested before the cell's claim. A unicast reply to our address is the station's by
 * A1 alone; a frame of the joined BSS by A3; a group-addressed frame the associated AP sent (beacons keep A3 = BSSID, other broadcasts A2 = the AP).
 */
int
qwz_mon_is_station_frame(struct qwz_softc *sc, const uint8_t *f, size_t len)
{
	struct ieee80211com *ic = &sc->sc_ic;
	struct ieee80211_node *bss = ic->ic_bss;

	if (len < 24)
		return 0;
	if (IEEE80211_ADDR_EQ(f + 4, ic->ic_myaddr) || IEEE80211_ADDR_EQ(f + 4, sc->sc_vif.vdev_addr))
		return 1;
	if (bss != NULL && IEEE80211_ADDR_EQ(f + 16, bss->ni_bssid))
		return 1;
	if ((f[4] & 0x01) && bss != NULL && IEEE80211_ADDR_EQ(f + 10, bss->ni_macaddr))
		return 1;
	return 0;
}

/* Scan beacons/probe responses retain their own RSSI and normal net80211
 * validation. Outside a native scan, foreign management frames stay filtered.
 * Call after the station and AWDL claims, so their ownership is unchanged. */
int
qwz_mon_is_scan_frame(struct qwz_softc *sc, const uint8_t *f, size_t len)
{
	if (!sc->mon_native_owned ||
	    (sc->scan.state != ATH11K_SCAN_STARTING && sc->scan.state != ATH11K_SCAN_RUNNING) ||
	    len < 36 || (f[0] & (IEEE80211_FC0_VERSION_MASK | IEEE80211_FC0_TYPE_MASK)) != IEEE80211_FC0_TYPE_MGT)
		return 0;
	const uint8_t subtype = f[0] & IEEE80211_FC0_SUBTYPE_MASK;
	return subtype == IEEE80211_FC0_SUBTYPE_BEACON || subtype == IEEE80211_FC0_SUBTYPE_PROBE_RESP;
}

/* K5 (L1-C6): the cell's management frames: on the cell's frequency and in the AWDL BSS (or the debug.qwz.monbssid one), or sent to the cell vdev's address */
int
qwz_mon_claims_mgmt(struct qwz_softc *sc, const uint8_t *f, size_t len, uint32_t chan_freq)
{
	if (len < 24)
		return 0;
	if (chan_freq != sc->mon_freq) {
		/* F2d: evidence only. An AWDL-BSS frame the firmware tagged with another frequency is refused as before, but counted and shown once. */
		if (IEEE80211_ADDR_EQ(f + 16, qwz_awdl_bssid) && ++sc->mon_stats.coex_awdl_otherfreq == 1)
			printf("qwz: mon: coex: first AWDL-BSS management frame reported on %u MHz while the cell is on %u MHz (refused; sender %s)\n",
			    chan_freq, sc->mon_freq, ether_sprintf((uint8_t *)(f + 10)));
		return 0;
	}
	if (IEEE80211_ADDR_EQ(f + 16, qwz_awdl_bssid))
		return 1;
	if (sc->mon_bssid_set && IEEE80211_ADDR_EQ(f + 16, sc->mon_bssid))
		return 1;
	return IEEE80211_ADDR_EQ(f + 4, sc->sc_monvif.vdev_addr);
}

/* K5 (L1-C7): data frames, see qwz_mon.h. The station's frames are never the cell's; everything not positively the cell's is not claimed. */
int
qwz_mon_claims_data(struct qwz_softc *sc, const uint8_t *a1, const uint8_t *a2, const uint8_t *a3)
{
	struct ieee80211com *ic = &sc->sc_ic;
	struct ieee80211_node *bss = ic->ic_bss;

	(void)a2;
	if (!sc->mon_coex)
		return 1;
	if (IEEE80211_ADDR_EQ(a1, ic->ic_myaddr) || (bss != NULL && IEEE80211_ADDR_EQ(a3, bss->ni_bssid)))
		return 0;
	if (IEEE80211_ADDR_EQ(a3, qwz_awdl_bssid) || (sc->mon_bssid_set && IEEE80211_ADDR_EQ(a3, sc->mon_bssid)) ||
	    IEEE80211_ADDR_EQ(a1, sc->sc_monvif.vdev_addr) || qwz_mon_awdl_addr_ours(sc, a1))
		return 1;
	return 0;
}

/* Management action, category 127, Apple OUI, AWDL type 8, subtype 0 (PSF). */
static int
qwz_mon_is_psf(const uint8_t *f, size_t len)
{
	return len >= 32 && f[0] == 0xd0 && f[24] == 127 &&
	    f[25] == 0x00 && f[26] == 0x17 && f[27] == 0xf2 && f[28] == 8 && f[30] == 0;
}

/* merge glue (D2): what our qwz_wmi_cmd_send returns for a crashed firmware counts as a firmware that stopped answering, like EAGAIN and ETIMEDOUT */
#define QWZ_MON_FW_SILENT(r)	((r) == EAGAIN || (r) == ETIMEDOUT || (r) == ESHUTDOWN)

/*
 * K1 (W1): the two halves of qwz_mon_tx_blocked below, so that the user-space write (qwz_mon_tx_bytes, debug.qwz.monnocred) can answer each exactly:
 * qwz_mon_fw_unavail is "the firmware cannot be used": crashed or DEAD, not initialised, a sleep pending (ENXIO);
 * qwz_mon_no_credit is "no WMI credit right now": the endpoint's credits are all in flight or the starve injection is on (ENOSPC). Same tests, same operands.
 */
static int
qwz_mon_fw_unavail(struct qwz_softc *sc)
{
	if (sc->mon_coex_halt)	/* K5 (L1-C13): the station is leaving, the cell is being stopped: user frames answer ENXIO */
		return 1;
	return QWZ_CRASHED(sc) || !sc->fw_initialized || __atomic_load_n(&qwz_pm_pending, __ATOMIC_ACQUIRE) != 0;
}

/*
 * Reserve credits for the station when the shared endpoint has room for both
 * users. Shadow-register hardware such as WCN6855 gets only one WMI credit.
 * Leave at least one usable for the cell; HTC still serializes both senders.
 */
static int
qwz_mon_credit_reserve(struct qwz_softc *sc, const struct qwz_htc_ep *ep)
{
	if (!sc->mon_coex || qwz_moncoexcred <= 0 ||
	    !sc->hw_params.credit_flow || !ep->tx_credit_flow_enabled)
		return 0;
	const int allocated = qwz_htc_get_credit_allocation(&sc->htc, ep->service_id);
	return allocated <= 1 ? 0 : MIN(qwz_moncoexcred, allocated - 1);
}

static int
qwz_mon_no_credit(struct qwz_softc *sc)
{
	struct qwz_pdev_wmi *wmi = &sc->wmi.wmi[sc->pdevs[0].pdev_id];

	if ((unsigned int)wmi->eid >= (unsigned int)ATH11K_HTC_EP_COUNT ||
	    (__atomic_load_n(&sc->sc_inject, __ATOMIC_ACQUIRE) & QWZ_INJ_WMI_STARVE) != 0)
		return 1;
	const struct qwz_htc_ep *ep = &sc->htc.endpoint[wmi->eid];
	return sc->hw_params.credit_flow && ep->tx_credit_flow_enabled &&
	    ep->tx_credits <= qwz_mon_credit_reserve(sc, ep);
}

/*
 * merge glue (D4): OUR credit pre-check, the predicate of qwz_awdltest_tx's fix2 (qwz.c). qwz_wmi_cmd_send waits up to 3 s for a WMI credit with
 * the gate released, and the capture path must never sleep that way: a teardown could run meanwhile. Nonzero: refuse at once with EAGAIN.
 */
static int
qwz_mon_tx_blocked(struct qwz_softc *sc)
{
	if (qwz_mon_fw_unavail(sc))
		return 1;
	if (sc->mon_native_owned && (sc->scan.state != ATH11K_SCAN_IDLE || QWZ_WCL_SCAN_REQ(&sc->sc_ic)))
		return 1;
	return qwz_mon_no_credit(sc);
}

/*
 * K1 W2b: evidence helpers for the 'qwz: mon: lat:' line. They only read the clock and fill sc->mon_lat; nothing here changes what is sent.
 */
static void
qwz_mon_lat_push(uint32_t *a, uint32_t *n, uint32_t *lost, uint32_t cap, uint64_t ns)
{
	uint64_t us = ns / 1000ULL;

	if (*n >= cap) {
		(*lost)++;
		return;
	}
	a[(*n)++] = us > 0xffffffffULL ? 0xffffffffU : (uint32_t)us;
}

static void
qwz_mon_lat_stamp(struct qwz_softc *sc, int slot)
{
	if (slot >= 0 && slot < (int)nitems(sc->mon_lat.tx_ns))
		sc->mon_lat.tx_ns[slot] = getnsecuptime();
}

/*
 * K2c (C2): free one occupied slot of the capture TX ring whose completion never came back. Under the command gate only (the cell timer and the
 * user-frame write both run there). Counts like a completion would (queued, ufr_inflight for kind 2 and 3) and clears the slot's stamp and kind. The
 * caller has checked the age. The first 8 per boot are logged.
 */
static void
qwz_mon_reap_slot(struct qwz_softc *sc, int slot, uint64_t now)
{
	static unsigned int reap_logged;
	struct qwz_txmgmt_queue *q = &sc->sc_monvif.txmgmt;
	struct qwz_tx_data *td = &q->data[slot];
	uint8_t kind = sc->mon_tx_kind[slot];
	uint64_t st = sc->mon_lat.tx_ns[slot];

	if (td->m == NULL)
		return;
	if (reap_logged < 8) {
		reap_logged++;
		printf("qwz: mon: tx reap: slot %d kind %u age %llu ms\n", slot, (unsigned)kind,
		    (unsigned long long)(st != 0 && now > st ? (now - st) / 1000000ULL : 0));
	}
	bus_dmamap_unload(sc->sc_dmat, td->map);
	m_freem(td->m);
	td->m = NULL;
	td->ni = NULL;
	if (q->queued > 0)
		q->queued--;
	if ((kind == 2 || kind == 3) && sc->mon_stats.ufr_inflight > 0)
		sc->mon_stats.ufr_inflight--;
	sc->mon_tx_kind[slot] = 0;
	if (slot >= 0 && slot < (int)nitems(sc->mon_tx_tries))
		sc->mon_tx_tries[slot] = 0;	/* RS (f2u): a frame whose completion never came is not sent again */
	sc->mon_lat.tx_ns[slot] = 0;
	sc->mon_stats.ufr_reaped++;
}

/* K2c (C2): the cell timer, every 100 ms: free slots older than 3 s. A held slot without a stamp (it cannot happen: every send stamps) gets one now so it ages. */
static void
qwz_mon_reap_stale(struct qwz_softc *sc, uint64_t now)
{
	struct qwz_txmgmt_queue *q = &sc->sc_monvif.txmgmt;
	int i;

	for (i = 0; i < (int)nitems(q->data) && i < (int)nitems(sc->mon_lat.tx_ns); i++) {
		if (q->data[i].m == NULL)
			continue;
		if (sc->mon_lat.tx_ns[i] == 0)
			sc->mon_lat.tx_ns[i] = now;
		else if (now - sc->mon_lat.tx_ns[i] > 3000000000ULL)
			qwz_mon_reap_slot(sc, i, now);
	}
}

/* K2c (C4): age in ms of the oldest slot still held in the capture TX ring (0 = none held); evidence only */
static uint32_t
qwz_mon_oldest_ms(struct qwz_softc *sc, uint64_t now)
{
	struct qwz_txmgmt_queue *q = &sc->sc_monvif.txmgmt;
	uint64_t oldest = 0;
	int i;

	for (i = 0; i < (int)nitems(q->data) && i < (int)nitems(sc->mon_lat.tx_ns); i++)
		if (q->data[i].m != NULL && sc->mon_lat.tx_ns[i] != 0 && now > sc->mon_lat.tx_ns[i] &&
		    now - sc->mon_lat.tx_ns[i] > oldest)
			oldest = now - sc->mon_lat.tx_ns[i];
	return (uint32_t)(oldest / 1000000ULL);
}

void
qwz_mon_lat_credit(struct qwz_softc *sc, int eid, int credits, int what)
{
	uint64_t now;

	if (sc == NULL || !sc->mon_active || credits <= 0 || eid != (int)sc->wmi.wmi[sc->pdevs[0].pdev_id].eid)
		return;
	now = getnsecuptime();
	if (what == 0) {
		if (sc->mon_lat.cr_out == 0)
			sc->mon_lat.cr_stamp = now;
		sc->mon_lat.cr_out += (uint32_t)credits;
	} else if (sc->mon_lat.cr_out > 0) {
		if (what == 1) {
			sc->mon_lat.cr_reports++;
			qwz_mon_lat_push(sc->mon_lat.cr, &sc->mon_lat.ncr, &sc->mon_lat.cr_lost, nitems(sc->mon_lat.cr), now - sc->mon_lat.cr_stamp);
		}
		sc->mon_lat.cr_out = sc->mon_lat.cr_out > (uint32_t)credits ? sc->mon_lat.cr_out - (uint32_t)credits : 0;
		sc->mon_lat.cr_stamp = now;
	}
}

void
qwz_mon_lat_rxring(struct qwz_softc *sc, int ring, int n)
{
	if (sc != NULL && sc->mon_active && ring >= 0 && ring < 4 && n > 0)
		sc->mon_lat.rxring[ring] += (uint32_t)n;
}

/* p50, p90 and max of the first n samples (sorted in place, shell sort); all zero for n == 0 */
static void
qwz_mon_lat_pct(uint32_t *a, uint32_t n, uint32_t *p50, uint32_t *p90, uint32_t *max)
{
	uint32_t gap, i, j, t;

	*p50 = *p90 = *max = 0;
	if (n == 0)
		return;
	for (gap = n / 2; gap > 0; gap /= 2) {
		for (i = gap; i < n; i++) {
			t = a[i];
			for (j = i; j >= gap && a[j - gap] > t; j -= gap)
				a[j] = a[j - gap];
			a[j] = t;
		}
	}
	*p50 = a[n / 2];
	*p90 = a[(n * 9) / 10 < n ? (n * 9) / 10 : n - 1];
	*max = a[n - 1];
}

/*
 * Replay the kept PSF as ours: sender = the capture vdev's MAC, so the
 * hardware recognises the ACK; BSSID unchanged; new sequence number.
 */
static int
qwz_mon_tx_copy(struct qwz_softc *sc, const uint8_t *dst)
{
	struct qwz_vif *vif = &sc->sc_monvif;
	struct mbuf *m;
	uint8_t *p;
	int ret;
	int slot_lat;	/* K1 W2b */

	if (qwz_mon_tx_blocked(sc))	/* merge glue (D4) */
		return EAGAIN;
	if (!sc->mon_active || !vif->is_up || mon_psf_len == 0 || !qwz_mon_have_maps(sc))
		return ENXIO;
	slot_lat = qwz_txmgmt_find_free(&vif->txmgmt,
	    0,
	    (int)nitems(vif->txmgmt.data));
	if (slot_lat < 0)
		return ENOSPC;
	vif->txmgmt.cur = slot_lat;
	m = m_gethdr(M_DONTWAIT, MT_DATA);
	if (m == NULL)
		return ENOBUFS;
	MCLGET(m, M_DONTWAIT);
	if ((M_FLAGS(m) & M_EXT) == 0) {
		m_freem(m);
		return ENOBUFS;
	}
	M_SETLEN(m, mon_psf_len);
	p = mtod(m, uint8_t *);
	memcpy(p, mon_psf, mon_psf_len);
	p[2] = p[3] = 0;				/* duration */
	memcpy(p + 4, dst, 6);				/* addr1 */
	memcpy(p + 10, vif->vdev_addr, 6);		/* addr2: ours */
	p[22] = (uint8_t)((mon_tx_seq & 0x0f) << 4);	/* sequence control */
	p[23] = (uint8_t)(mon_tx_seq >> 4);
	mon_tx_seq = (mon_tx_seq + 1) & 0x0fff;

	slot_lat = vif->txmgmt.cur;	/* K1 W2b */
	ret = qwz_mac_mgmt_tx_wmi(sc, vif, sc->pdevs[0].pdev_id, NULL, m);
	if (ret) {
		sc->mon_stats.tx_fail++;
		return ret;
	}
	qwz_mon_lat_stamp(sc, slot_lat);	/* K1 W2b: completion latency starts here */
	sc->mon_lat.tx_bytes += mon_psf_len;
	sc->mon_lat.tx_frames++;
	sc->mon_stats.tx_sent++;
	mon_last_tx_ns = getnsecuptime();
	return 0;
}

/* Every captured frame passes here (under the gate) before the ring. */
static void
qwz_mon_rx_hook(struct qwz_softc *sc, const uint8_t *frame, size_t len, uint16_t flags)
{
	if ((flags & QWZ_MONCAP_F_FCS) && len >= 4)
		len -= 4;
	if (!qwz_mon_is_psf(frame, len) || len > sizeof(mon_psf) ||
	    memcmp(frame + 16, qwz_awdl_bssid, 6) != 0)
		return;
	sc->mon_stats.rx_psf++;
	memcpy(mon_psf, frame, len);
	mon_psf_len = len;
	memcpy(mon_psf_src, frame + 10, 6);
	if ((qwz_mon_flags & QWZ_MON_F_PEER_SENDER) && !sc->mon_sender_peer)
		qwz_mon_sender_peer(sc, mon_psf_src, 1);
	if ((qwz_mon_tx_mode & 2) && getnsecuptime() - mon_last_tx_ns > 50000000ULL &&
	    !qwz_mon_tx_blocked(sc))	/* merge glue (D4): no credit, no reply (never sleep here) */
		qwz_mon_tx_copy(sc, mon_psf_src);	/* the peer is on our channel right now */
}

/*
 * SD (f2v), debug.qwz.nativescanrest. Whether a native AirDrop transfer is running, for the scan path (WCL.cpp): a background scan takes the radio off
 * the AirDrop channel for 0.6 to 4.2 s (f2u hardware: 13 s of scans in 61 s of a transfer). Native data frames, sent and received, are counted in
 * one-second windows; QWZ_MON_BUSY_FRAMES in a window is a transfer (idle AWDL traffic is a few frames a second), and it counts as running for
 * QWZ_MON_BUSY_HOLD_NS after the last such window, longer than the longest scan, so that the second scan of a pair is judged as the first was.
 */
#define QWZ_MON_BUSY_FRAMES	50
#define QWZ_MON_BUSY_HOLD_NS	6000000000ULL

static void
qwz_mon_busy_note(struct qwz_softc *sc)
{
	const uint64_t now = getnsecuptime();

	if (now - sc->mon_busy_win_ns >= 1000000000ULL) {
		sc->mon_busy_win_ns = now;
		sc->mon_busy_cur = 0;
	}
	if (++sc->mon_busy_cur >= QWZ_MON_BUSY_FRAMES)
		sc->mon_busy_until_ns = now + QWZ_MON_BUSY_HOLD_NS;
}

int
qwz_mon_native_busy(void)
{
	struct qwz_softc *sc = qwz_mon_sc;

	return sc != NULL && sc->mon_active && sc->mon_native_owned && getnsecuptime() < sc->mon_busy_until_ns;
}

/*
 * RS (f2u), debug.qwz.nativeresend. A native AirDrop data frame (qwz_mon_tx_raw) the receiver did not acknowledge is no longer dropped. The completion
 * says the firmware has finished with it, so its mbuf leaves the transmit slot and waits in sc->mon_rs, ordered by the frame's first submission. The
 * native pump sends the oldest waiting frame of a receiver again when that receiver is expected on the channel (the per-destination hold), with the Retry
 * bit and the same bytes, before any newer frame for that receiver. Bounds: `nativeresend` submissions per frame (at most 16), QWZ_MON_RS_WINDOW_NS from
 * the first submission, QWZ_MON_RS_MAX frames waiting; past a bound the frame is dropped as before and the transport above recovers it. Only unicast
 * data of the native lane: management, control and group frames and the user-space lane never wait here. Every access runs in the gate, as the transmit
 * slots' own accounting does.
 */
#define QWZ_MON_RS_WINDOW_NS	700000000ULL

static uint64_t
qwz_mon_rs_backoff_ns(unsigned int tries)	/* after the tries-th unacknowledged submission; the hold decides the rest */
{
	return tries <= 1 ? 0 : tries == 2 ? 5000000ULL : 25000000ULL;
}

static unsigned int
qwz_mon_rs_limit(void)
{
	return qwz_nativeresend <= 0 ? 0 : qwz_nativeresend > 16 ? 16U : (unsigned int)qwz_nativeresend;
}

static void
qwz_mon_rs_remove(struct qwz_softc *sc, unsigned int index, int free_frame)
{
	unsigned int i;

	if (index >= sc->mon_rs_count)
		return;
	if (free_frame && sc->mon_rs[index].m != NULL)
		m_freem(sc->mon_rs[index].m);
	for (i = index; i + 1 < sc->mon_rs_count; i++)
		sc->mon_rs[i] = sc->mon_rs[i + 1];
	sc->mon_rs_count--;
	memset(&sc->mon_rs[sc->mon_rs_count], 0, sizeof(sc->mon_rs[0]));
}

/* Every waiting frame is freed and no slot remembers a native frame: with the transmit ring's purge and at a cell's start. */
static void
qwz_mon_rs_flush(struct qwz_softc *sc)
{
	while (sc->mon_rs_count > 0)
		qwz_mon_rs_remove(sc, sc->mon_rs_count - 1, 1);
	memset(sc->mon_tx_tries, 0, sizeof(sc->mon_tx_tries));
	memset(sc->mon_tx_serial, 0, sizeof(sc->mon_tx_serial));
	memset(sc->mon_tx_first_ns, 0, sizeof(sc->mon_tx_first_ns));
	sc->mon_rs_ctx_tries = 0;
	sc->mon_rs_ctx_serial = 0;
	sc->mon_rs_ctx_first_ns = 0;
}

/*
 * The completion of slot `id` reported no acknowledgement for frame `m`. 1: the frame now waits for another try and the caller must not free it; 0: the
 * caller frees it as before. A frame that failed again goes back to its place by first submission, so it stays ahead of the newer frames behind it.
 */
static int	qwz_mon_rs_keep_ex(struct qwz_softc *, struct mbuf *, uint8_t, uint32_t, uint64_t, uint64_t);

static int
qwz_mon_rs_keep(struct qwz_softc *sc, unsigned int id, struct mbuf *m, uint64_t now)
{
	if (id >= nitems(sc->mon_tx_tries))
		return 0;
	return qwz_mon_rs_keep_ex(sc, m, sc->mon_tx_tries[id], sc->mon_tx_serial[id], sc->mon_tx_first_ns[id], now);
}

/* The same for a frame whose history (tries so far, serial, first submission) the caller holds: the data path's frames (W5). */
static int
qwz_mon_rs_keep_ex(struct qwz_softc *sc, struct mbuf *m, uint8_t tries, uint32_t serial, uint64_t first, uint64_t now)
{
	const unsigned int limit = qwz_mon_rs_limit();
	const uint8_t *f;
	unsigned int at, i;

	if (limit == 0 || tries == 0 || m == NULL || !sc->mon_active || sc->mon_coex_halt)
		return 0;
	f = mtod(m, const uint8_t *);
	if (M_PKTLEN(m) < 24 || (f[0] & 0x0c) != 0x08 || (f[4] & 0x01))	/* unicast data only */
		return 0;
	if (tries >= limit || first == 0 || now < first || now - first >= QWZ_MON_RS_WINDOW_NS) {
		sc->mon_stats.ufr_data_gaveup++;
		return 0;
	}
	if (sc->mon_rs_count >= nitems(sc->mon_rs)) {
		sc->mon_stats.ufr_data_rsfull++;
		return 0;
	}
	for (at = sc->mon_rs_count; at > 0 && (int32_t)(sc->mon_rs[at - 1].serial - serial) > 0; at--)
		;
	for (i = sc->mon_rs_count; i > at; i--)
		sc->mon_rs[i] = sc->mon_rs[i - 1];
	sc->mon_rs_count++;
	sc->mon_rs[at].m = m;
	sc->mon_rs[at].first_ns = first;
	sc->mon_rs[at].notbefore_ns = now + qwz_mon_rs_backoff_ns(tries);
	sc->mon_rs[at].serial = serial;
	sc->mon_rs[at].tries = tries;
	return 1;
}


int
qwz_mon_tx_compl(struct qwz_softc *sc, struct wmi_mgmt_tx_compl_event *ev)
{
	struct qwz_txmgmt_queue *q = &sc->sc_monvif.txmgmt;
	struct qwz_tx_data *td;
	int kept = 0;	/* RS (f2u): the frame waits for another try, its mbuf is not freed here */

	if (ev->desc_id < QWZ_MON_TX_DESC_BASE ||
	    ev->desc_id - QWZ_MON_TX_DESC_BASE >= nitems(q->data))
		return 0;
	const uint32_t slot = ev->desc_id - QWZ_MON_TX_DESC_BASE;

	td = &q->data[slot];
	if (td->m == NULL) {
		sc->mon_stats.ufr_compl_nom++;
		return 1;
	}
	if (sc->mon_lat.tx_ns[slot] != 0 && slot < nitems(sc->mon_lat.tx_ns)) {	/* K1 W2b: completion latency */
		qwz_mon_lat_push(sc->mon_lat.cl, &sc->mon_lat.ncl, &sc->mon_lat.cl_lost, nitems(sc->mon_lat.cl),
		    getnsecuptime() - sc->mon_lat.tx_ns[slot]);
		sc->mon_lat.tx_ns[slot] = 0;
	}
	if (sc->mon_tx_kind[slot] == 2) {
		if (ev->status == 0)
			sc->mon_stats.ufr_data_acked_bytes += M_PKTLEN(td->m);
		else if (ev->status == 3) {
			sc->mon_stats.ufr_data_noack++;
			kept = qwz_mon_rs_keep(sc, slot, td->m, getnsecuptime());	/* RS (f2u) */
		}
	}
	if (slot < nitems(sc->mon_tx_tries))
		sc->mon_tx_tries[slot] = 0;	/* RS: the slot's frame is leaving it either way */
	bus_dmamap_unload(sc->sc_dmat, td->map);
	if (!kept)
		m_freem(td->m);
	td->m = NULL;
	td->ni = NULL;
	if (q->queued > 0)
		q->queued--;
	switch (sc->mon_tx_kind[slot]) {
	case 1: if (ev->status == 0) sc->mon_stats.ufr_mgmt_ok++; else sc->mon_stats.ufr_mgmt_bad++; break;
	case 2: if (ev->status == 0) sc->mon_stats.ufr_data_ok++; else sc->mon_stats.ufr_data_bad++; break;
	case 3: if (ev->status == 0) sc->mon_stats.ufr_ctrl_ok++; else sc->mon_stats.ufr_ctrl_bad++; break;
	default: break;
	}
	if ((sc->mon_tx_kind[slot] == 2 || sc->mon_tx_kind[slot] == 3) && sc->mon_stats.ufr_inflight > 0)
		sc->mon_stats.ufr_inflight--;	/* K2b (W1b): a user DATA or CONTROL frame left the ring (never below zero) */
	sc->mon_tx_kind[slot] = 0;
	/* WMI_MGMT_TX_COMP_TYPE_*: 0 complete ok, 1 discard, 2 inspect, 3 complete no ack. */
	if (ev->status == 0) {
		sc->mon_stats.tx_ok++;
		sc->mon_stats.last_ack_rssi = (int32_t)ev->ack_rssi;
	} else if (ev->status == 1)
		sc->mon_stats.tx_discard++;
	else if (ev->status == 2)
		sc->mon_stats.tx_inspect++;
	else if (ev->status == 3)
		sc->mon_stats.tx_noack++;
	else
		sc->mon_stats.tx_other++;
	if (qwz_mon_flags & QWZ_MON_F_VERBOSE)
		printf("qwz: mon: tx compl desc %u status %u ack_rssi %d\n", slot,
		    ev->status, (int32_t)ev->ack_rssi);
	return 1;
}

/*
 * K4 (M1), debug.qwz.monfmt: the per-frame header of a user frame (qwz_montx_hdr) reaches qwz_mon_tx_bytes through these two
 * statics, which qwz_mon_txframe_gated sets and clears around its one call (it runs inside the command gate); the other caller path
 * (qwz_mon_tx_copy) never sets qwz_mon_fmt_user, so its frames always go with tx_params_valid 0. The presets are the lane M ones
 * (QWZ_AWDL_TXP_MC0 / UC0 / DATA1 in qwz.c: 20 dBm, 1 stream, 20 MHz, OFDM preamble).
 */
#define QWZ_MON_TXP_MC0		0x10104028u
#define QWZ_MON_TXP_UC0		0x4011c028u
#define QWZ_MON_TXP_DATA1	0x00108400u
static int qwz_mon_fmt_user;
static uint16_t qwz_mon_fmt_flags;
static uint8_t qwz_mon_fmt_rate;

/* The daemon's rate byte (500 kbit/s units) as the index of the OFDM rate in the firmware's mcs_mask (bit 4 + index): 6, 9, 12, 18, 24, 36, 48, 54 Mbit/s; zero, CCK and anything else is OFDM 12 (index 2) */
static int
qwz_mon_fmt_rate_idx(uint8_t rate)
{
	switch (rate) {
	case 12: return 0;
	case 18: return 1;
	case 24: return 2;
	case 36: return 3;
	case 48: return 4;
	case 72: return 5;
	case 96: return 6;
	case 108: return 7;
	}
	return 2;
}

/* 1 and the two tx_params dwords when this user frame is sent with a tx_params block under debug.qwz.monfmt, else 0 */
static int
qwz_mon_fmt_pick(uint8_t kind, size_t len, uint32_t *d0, uint32_t *d1, unsigned *retry, unsigned *rate,
    int nativeMode = -1)
{
	int mode = qwz_monfmt > 2 ? 2 : qwz_monfmt;	/* 3 (offchan data command) is not implemented: acts as 2 */
	uint32_t preset = QWZ_MON_TXP_MC0;
	unsigned r = 2, idx = 2;
	if (nativeMode >= 0) {
		// Explicit native context never inherits a userspace injection header,
		// including while another gated WMI sender is asleep on a credit.
		// The f2q native rate experiment coincided with repeated firmware
		// asserts. No native mode may emit that tx_params block.
		return 0;
	}

	if (mode <= 0 || !qwz_mon_fmt_user)
		return 0;
	if (kind == 2 && mode >= 2) {
		preset = QWZ_MON_TXP_UC0;
		r = (qwz_mon_fmt_flags & QWZ_MONTX_F_NO_ACK) ? 1 : (QWZ_MON_TXP_UC0 >> 28);
		idx = qwz_mon_fmt_rate_idx(qwz_mon_fmt_rate);
	} else if (len >= 150)
		return 0;
	*d0 = (preset & 0x000000ffu) | ((1u << (4 + idx)) << 8) | (preset & 0x0ff00000u) | (r << 28);
	*d1 = kind == 2 ? QWZ_MON_TXP_DATA1 : (QWZ_MON_TXP_DATA1 & ~(1u << 20));	/* frame_type bit: Data = 1, management and control 0 */
	*retry = r;
	{
		static const uint8_t units[8] = { 12, 18, 24, 36, 48, 72, 96, 108 };

		*rate = units[idx];	/* 500 kbit/s units, as logged */
	}
	return 1;
}

/* Transmit `frame` (no FCS) on the capture vdev; the slot remembers the frame type. */

/*
 * ---- W4/W5 probe, debug.qwz.celldata: AirDrop data through the firmware's data path -------------------------------------
 *
 * The cell is an AP-type vdev, yet every frame it sends leaves through the management path: one WMI command and one
 * completion per frame, at one fixed rate (debug.qwz.monrate), with no aggregation. That is why a transfer moves at a
 * fraction of what the same radio does on the station's link. ForbiddenItlwm's speed comes from a firmware station
 * per Apple device with a data queue, real rates and Block Ack.
 *
 * With celldata on, the device a unicast AirDrop data frame is addressed to becomes such a station of this AP vdev: a
 * firmware peer with a host entry (so its id is learnt from the firmware's map event), its receive queues set up,
 * associated (1: as 802.11a, 2: as 802.11n on the cell's 20 MHz channel) and authorised - the steps of
 * qwz_awdl_peer_add (the data lane of the M builds), on a default peer instead of a TDLS one. Its data frames then go
 * through qwz_dp_tx on the cell vdev. One device at a time; frames for anyone else, frames before the peer is ready,
 * and everything the data path refuses keep going through the management path.
 *
 * w4 on hardware (2026-11-29): the firmware accepts all of it and such frames are acknowledged within milliseconds,
 * but 57% went unacknowledged with nobody sending them again, and the peer stayed after the switch went back to 0:
 * twelve minutes later the firmware kicked it out as inactive and from then on discarded every frame of the cell.
 * W5 therefore: (1) a frame the data path reports unacknowledged joins the cell's re-send list with its history, as
 * a management-path frame does; (2) the peer lives only while it is used: it is removed when the switch goes to 0,
 * after QWZ_MON_DP_IDLE_MS without one of its frames, on the firmware's kickout, and with the cell; (3) a firmware
 * restart is noticed (the peer is gone with it).
 */
struct ieee80211_node;
int	qwz_dp_peer_setup(struct qwz_softc *, int, int, struct ieee80211_node *);
void	qwz_dp_vdev_tx_attach(struct qwz_softc *, struct qwz_pdev *, struct qwz_vif *);
int	qwz_dp_tx(struct qwz_softc *, struct qwz_vif *, uint8_t, struct ieee80211_node *, struct mbuf *);
int	qwz_wmi_set_peer_param(struct qwz_softc *, uint8_t *, uint32_t, uint32_t, uint32_t, uint32_t);
int	qwz_wmi_send_peer_assoc_cmd(struct qwz_softc *, uint8_t, struct peer_assoc_params *);
int	qwz_peer_delete(struct qwz_softc *, uint32_t, uint8_t, struct ath11k_peer *);

#define QWZ_MON_DP_INFLIGHT_MAX	256	/* frames of the cell in the data ring at once */
#define QWZ_MON_DP_IDLE_MS	20000	/* the peer is removed after this long without one of its data frames */
#define QWZ_MON_DP_SWITCH_FRAMES	8	/* W6: this many frames for another device within a second ... */
#define QWZ_MON_DP_SWITCH_IDLE_MS	500	/* ... while the peer had none for this long: the data path changes hands */

/* The host entry of a peer, when it is still in the list (a firmware restart frees the list). */
static struct ath11k_peer *
qwz_mon_dp_linked(struct qwz_softc *sc, struct ath11k_peer *peer)
{
	struct ath11k_peer *p;

	TAILQ_FOREACH(p, &sc->peers, entry)
		if (p == peer)
			return p;
	return NULL;
}

/* The frames kept for their completions are freed; a completion that still comes finds nothing and does nothing. */
static void
qwz_mon_dp_flush(struct qwz_softc *sc)
{
	unsigned int i;

	for (i = 0; i < nitems(sc->mon_dp_slot); i++) {
		if (sc->mon_dp_slot[i].orig != NULL) {
			m_freem(sc->mon_dp_slot[i].orig);
			sc->mon_dp_slot[i].orig = NULL;
		}
	}
}

/* In the gate, may sleep: the peer leaves the firmware the way a station of an AP does (qwz_peer_delete). State 0 from the start. */
static void
qwz_mon_dp_remove(struct qwz_softc *sc, const char *why)
{
	struct ath11k_peer *peer;
	uint8_t addr[IEEE80211_ADDR_LEN];
	int ret;

	IEEE80211_ADDR_COPY(addr, sc->mon_dp_addr);
	sc->mon_dp_state = 0;	/* from here on its frames take the management path again */
	if (!sc->fw_initialized || QWZ_CRASHED(sc) || sc->mon_dp_epoch != sc->sc_fw_epoch) {
		printf("qwz: mon: data: peer %s forgotten (%s): the firmware restarted meanwhile, nothing to remove\n",
		    ether_sprintf(addr), why);
		return;
	}
	peer = qwz_peer_find_by_addr(sc, addr);
	if (peer == NULL || peer->vdev_id != sc->sc_monvif.vdev_id) {
		printf("qwz: mon: data: peer %s has no host entry on the cell vdev (%s): nothing to remove\n", ether_sprintf(addr), why);
		return;
	}
	ret = qwz_peer_delete(sc, sc->sc_monvif.vdev_id, sc->pdevs[0].pdev_id, peer);
	sc->mon_dp_removed++;
	printf("qwz: mon: data: peer %s removed (%s): %d\n", ether_sprintf(addr), why, ret);
}

/* systq, in the gate, may sleep: makes sc->mon_dp_addr a station of the cell's AP vdev (state 1), or removes it (state 3). */
static void
qwz_mon_dp_task_fn(void *arg)
{
	struct qwz_softc *sc = (struct qwz_softc *)arg;
	struct ieee80211com *ic;
	struct qwz_vif *vif;
	struct qwz_pdev *pdev;
	struct peer_create_params pp;
	struct ath11k_peer *peer;
	struct ieee80211_node *ni;
	uint8_t addr[IEEE80211_ADDR_LEN];
	uint32_t epoch, gen;
	struct peer_assoc_params pa;
	int ret, rx = -1, assoc = -1, auth = -1, n, id;
	static const uint8_t ofdm[] = { 12, 18, 24, 36, 48, 72, 96, 108 };	/* 6 to 54 Mbit/s in 500 kbit/s units */

	if (sc == NULL || sc != qwz_mon_sc)
		return;
	if (sc->mon_dp_state == 3) {
		qwz_mon_dp_remove(sc, sc->mon_dp_why != NULL ? sc->mon_dp_why : "asked");
		return;
	}
	if (sc->mon_dp_state != 1)
		return;
	ic = &sc->sc_ic;
	vif = &sc->sc_monvif;
	pdev = &sc->pdevs[0];
	epoch = sc->sc_fw_epoch;
	gen = sc->mon_dp_gen;
	if (!sc->mon_active || !vif->is_up || sc->mon_coex_halt || !sc->fw_initialized || QWZ_CRASHED(sc) ||
	    qwz_celldata == 0) {
		sc->mon_dp_state = 0;
		return;
	}
	if (vif->vdev_type != WMI_VDEV_TYPE_AP) {
		printf("qwz: mon: data: the cell vdev is not an AP vdev (type %d): the data path stays unused\n", (int)vif->vdev_type);
		sc->mon_dp_state = -1;
		return;
	}
	IEEE80211_ADDR_COPY(addr, sc->mon_dp_addr);
	if (sc->mon_sender_peer)	/* debug.qwz.monpeer's test peer has no host entry, so no id: it makes way */
		qwz_mon_sender_peer(sc, NULL, 0);
	qwz_dp_vdev_tx_attach(sc, pdev, vif);
	if (qwz_peer_find_by_addr(sc, addr) != NULL) {
		printf("qwz: mon: data: %s already has a firmware peer: the data path stays unused\n", ether_sprintf(addr));
		sc->mon_dp_state = -1;
		return;
	}
	ni = sc->mon_dp_ni;
	if (ni == NULL) {
		ni = (*ic->ic_node_alloc)(ic);
		if (ni == NULL) {
			sc->mon_dp_state = -1;
			return;
		}
		ni->ni_refcnt = 1;	/* never freed while the driver runs: completions of frames in flight hold it */
		sc->mon_dp_ni = ni;
	} else if (sc->sc_awdl_inflight != 0) {
		sc->mon_dp_state = 0;	/* frames of the previous device are still in flight on this node: asked again by the next frame */
		return;
	}
	IEEE80211_ADDR_COPY(ni->ni_macaddr, addr);
	ni->ni_chan = ic->ic_bss != NULL ? ic->ic_bss->ni_chan : ic->ic_ibss_chan;
	((struct qwz_node *)ni)->peer_id = HAL_INVALID_PEERID;

	peer = (struct ath11k_peer *)malloc(sizeof(*peer), M_DEVBUF, M_ZERO | M_NOWAIT);
	if (peer == NULL) {
		sc->mon_dp_state = -1;
		return;
	}
	peer->peer_id = HAL_INVALID_PEERID;
	peer->sec_type = HAL_ENCRYPT_TYPE_OPEN;
	peer->sec_type_grp = HAL_ENCRYPT_TYPE_OPEN;
	peer->vdev_id = vif->vdev_id;
	peer->pdev_id = pdev->pdev_id;
	IEEE80211_ADDR_COPY(peer->addr, addr);
	TAILQ_INSERT_TAIL(&sc->peers, peer, entry);
	sc->num_peers++;
	sc->peer_mapped = 0;
	memset(&pp, 0, sizeof(pp));
	pp.peer_addr = addr;
	pp.peer_type = WMI_PEER_TYPE_DEFAULT;
	pp.vdev_id = vif->vdev_id;
	ret = qwz_wmi_send_peer_create_cmd(sc, pdev->pdev_id, &pp);
	/* The command and the wait below may sleep with the gate released: a firmware restart frees the peer list, a cell teardown removes the vdev. */
	for (n = 0; ret == 0 && n < 30; n++) {
		if (epoch != sc->sc_fw_epoch || !sc->fw_initialized)
			break;
		if (gen != sc->mon_dp_gen || peer->peer_id != HAL_INVALID_PEERID)
			break;
		tsleep_nsec(&sc->peer_mapped, 0, "qwzmdp", MSEC_TO_NSEC(100));
	}
	if (epoch != sc->sc_fw_epoch || !sc->fw_initialized) {
		sc->mon_dp_state = 0;	/* the list, and this entry with it, are gone */
		return;
	}
	if (gen != sc->mon_dp_gen || ret != 0 || peer->peer_id == HAL_INVALID_PEERID) {
		if (qwz_mon_dp_linked(sc, peer) != NULL) {
			TAILQ_REMOVE(&sc->peers, peer, entry);
			sc->num_peers--;
			free(peer, M_DEVBUF, sizeof(*peer));
		}
		printf("qwz: mon: data: peer %s on the cell vdev: create %d, %s\n", ether_sprintf(addr), ret,
		    gen != sc->mon_dp_gen ? "the cell stopped meanwhile" : "the firmware never mapped it (3 s)");
		sc->mon_dp_state = gen != sc->mon_dp_gen ? 0 : -1;
		return;
	}
	id = peer->peer_id;
	((struct qwz_node *)ni)->peer_id = (uint16_t)id;
	sc->mon_dp_epoch = epoch;	/* from here on there is a firmware peer to remove */
	rx = qwz_dp_peer_setup(sc, vif->vdev_id, pdev->pdev_id, ni);
	if (epoch != sc->sc_fw_epoch || !sc->fw_initialized || gen != sc->mon_dp_gen) {
		sc->mon_dp_state = 0;
		return;
	}
	/*
	 * The association, as for any station of an AP vdev, before the peer is authorised: this firmware needs a peer's
	 * QoS state before AUTHORIZE (qwz_peer_assoc_h_basic). celldata 1: an 802.11a peer, 6 to 54 Mbit/s, one stream;
	 * celldata 2: an 802.11n peer on the cell's 20 MHz channel, MCS 0 to 15, short guard interval. No keys: AirDrop
	 * frames are not encrypted at this layer.
	 */
	memset(&pa, 0, sizeof(pa));
	pa.peer_new_assoc = 1;
	IEEE80211_ADDR_COPY(pa.peer_mac, addr);
	pa.vdev_id = vif->vdev_id;
	pa.peer_associd = 1;
	pa.auth_flag = 1;
	pa.peer_listen_intval = 1;
	pa.peer_nss = 1;
	pa.is_wme_set = 1;
	pa.qos_flag = 1;
	pa.peer_phymode = MODE_11A;
	memcpy(pa.peer_legacy_rates.rates, ofdm, sizeof(ofdm));
	pa.peer_legacy_rates.num_rates = sizeof(ofdm);
	if (qwz_celldata >= 2) {
		pa.peer_phymode = MODE_11NA_HT20;
		pa.ht_flag = true;
		pa.peer_nss = 2;
		pa.peer_ht_caps = IEEE80211_HTCAP_SGI20;
		pa.peer_max_mpdu = (1 << 16) - 1;
		pa.peer_rate_caps = WMI_HOST_RC_HT_FLAG | WMI_HOST_RC_DS_FLAG | WMI_HOST_RC_SGI_FLAG;
		for (n = 0; n < 16; n++)
			pa.peer_ht_rates.rates[n] = (uint8_t)n;
		pa.peer_ht_rates.num_rates = 16;
	}
	sc->peer_assoc_done = 0;
	assoc = qwz_wmi_send_peer_assoc_cmd(sc, pdev->pdev_id, &pa);
	for (n = 0; assoc == 0 && n < 10 && !sc->peer_assoc_done; n++) {
		if (epoch != sc->sc_fw_epoch || !sc->fw_initialized || gen != sc->mon_dp_gen)
			break;
		tsleep_nsec(&sc->peer_assoc_done, 0, "qwzmdpa", MSEC_TO_NSEC(100));
	}
	if (epoch != sc->sc_fw_epoch || !sc->fw_initialized || gen != sc->mon_dp_gen) {
		sc->mon_dp_state = 0;
		return;
	}
	if (assoc == 0 && !sc->peer_assoc_done)
		assoc = ETIMEDOUT;
	if (assoc == 0) {
		auth = qwz_wmi_set_peer_param(sc, addr, vif->vdev_id, pdev->pdev_id, WMI_PEER_AUTHORIZE, 1);
		if (epoch != sc->sc_fw_epoch || !sc->fw_initialized || gen != sc->mon_dp_gen) {
			sc->mon_dp_state = 0;
			return;
		}
	}
	printf("qwz: mon: data: peer %s on the cell vdev %u: id %d, receive setup %d, association as %s %d, authorize %d -> %s\n",
	    ether_sprintf(addr), vif->vdev_id, id, rx, qwz_celldata >= 2 ? "802.11n 20 MHz, 2 streams" : "802.11a",
	    assoc, auth, assoc == 0 && auth == 0 ? "its data frames take the data path" : "FAILED, management path as before");
	if (assoc == 0 && auth == 0) {
		sc->mon_dp_last_ms = (uint32_t)(getnsecuptime() / 1000000ULL);
		sc->mon_dp_state = 2;
	} else {
		/* A peer the firmware half knows must not stay behind (the kickout of w4). */
		sc->mon_dp_state = 2;
		qwz_mon_dp_remove(sc, "its set-up failed");
		sc->mon_dp_state = -1;
	}
}

/* The cell is going away (in the gate, may sleep): the data peer goes first, as the firmware wants before a vdev is deleted. */
static void
qwz_mon_dp_teardown(struct qwz_softc *sc)
{
	sc->mon_dp_gen++;
	if (sc->mon_dp_state == 2 || sc->mon_dp_state == 3)
		qwz_mon_dp_remove(sc, "the AirDrop interface stops");
	sc->mon_dp_state = 0;
	qwz_mon_dp_flush(sc);
}

/* From the cell's five-second tick (in the gate, never sleeps): a peer that is not wanted any more is handed to the task. */
static void
qwz_mon_dp_poll(struct qwz_softc *sc)
{
	const uint32_t now_ms = (uint32_t)(getnsecuptime() / 1000000ULL);

	if (sc->mon_dp_state == 2 && sc->mon_dp_epoch != sc->sc_fw_epoch) {
		sc->mon_dp_state = 0;	/* the firmware restarted: its peer went with it */
		qwz_mon_dp_flush(sc);
		return;
	}
	if (sc->mon_dp_state != 2)
		return;
	if (qwz_celldata == 0)
		sc->mon_dp_why = "debug.qwz.celldata is 0";
	else if (now_ms - sc->mon_dp_last_ms > QWZ_MON_DP_IDLE_MS)
		sc->mon_dp_why = "no data for it for 20 s";
	else
		return;
	sc->mon_dp_state = 3;
	task_add(systq, &sc->mon_dp_task);
}

/* From the WMI event handler: the firmware kicked a station out. When it is the data path's peer, it is removed. */
void
qwz_mon_dp_kickout(struct qwz_softc *sc, const uint8_t *addr)
{
	if (sc != qwz_mon_sc || sc->mon_dp_state != 2 || !IEEE80211_ADDR_EQ(addr, sc->mon_dp_addr))
		return;
	sc->mon_dp_why = "the firmware reported it inactive";
	sc->mon_dp_state = 3;
	task_add(systq, &sc->mon_dp_task);
}

/*
 * One unicast data frame of the cell. 0: on its way through the data path. ENOSPC: the data path is full, try again
 * later (what a full management ring answers). EOPNOTSUPP: not for the data path, send it as before.
 */
static int
qwz_mon_dp_tx(struct qwz_softc *sc, const uint8_t *frame, size_t len)
{
	struct ieee80211com *ic = &sc->sc_ic;
	struct mbuf *m, *o;
	const uint64_t now = getnsecuptime();
	int ret, slot;

	if (sc->mon_dp_seen != qwz_celldata) {	/* written again: an earlier failure may be retried */
		sc->mon_dp_seen = qwz_celldata;
		if (sc->mon_dp_state < 0)
			sc->mon_dp_state = 0;
	}
	if (sc->mon_dp_state == 2 && sc->mon_dp_epoch != sc->sc_fw_epoch) {
		sc->mon_dp_state = 0;	/* the firmware restarted: its peer went with it */
		qwz_mon_dp_flush(sc);
	}
	if (sc->mon_dp_state == 0) {
		IEEE80211_ADDR_COPY(sc->mon_dp_addr, frame + 4);
		sc->mon_dp_state = 1;
		task_add(systq, &sc->mon_dp_task);
	}
	if (sc->mon_dp_state != 2 || sc->mon_dp_ni == NULL || !IEEE80211_ADDR_EQ(frame + 4, sc->mon_dp_addr) ||
	    len > MCLBYTES) {
		sc->mon_dp_other++;
		/*
		 * W6: one device at a time has the data path, and up to w5 that was whoever was sent a unicast frame first, for
		 * as long as it was sent anything at all in 20 s: a device that merely exchanges a few frames now and then could
		 * hold it while the transfer went to another one frame by frame. Now a device that is sent
		 * QWZ_MON_DP_SWITCH_FRAMES frames within a second, while the peer was sent none for QWZ_MON_DP_SWITCH_IDLE_MS,
		 * takes it over: the peer is removed (the task), and the next frame makes the busy device the peer.
		 */
		if (sc->mon_dp_state == 2 && len <= MCLBYTES && !IEEE80211_ADDR_EQ(frame + 4, sc->mon_dp_addr)) {
			const uint32_t now_ms = (uint32_t)(now / 1000000ULL);

			if (!IEEE80211_ADDR_EQ(frame + 4, sc->mon_dp_alt_addr) || now_ms - sc->mon_dp_alt_ms > 1000) {
				IEEE80211_ADDR_COPY(sc->mon_dp_alt_addr, frame + 4);
				sc->mon_dp_alt_ms = now_ms;
				sc->mon_dp_alt_n = 0;
			}
			if (++sc->mon_dp_alt_n >= QWZ_MON_DP_SWITCH_FRAMES && now_ms - sc->mon_dp_last_ms >= QWZ_MON_DP_SWITCH_IDLE_MS) {
				sc->mon_dp_alt_n = 0;
				sc->mon_dp_switched++;
				sc->mon_dp_why = "another device is being sent the data now";
				sc->mon_dp_state = 3;
				task_add(systq, &sc->mon_dp_task);
			}
		}
		return EOPNOTSUPP;
	}
	if (sc->sc_awdl_inflight >= QWZ_MON_DP_INFLIGHT_MAX ||
	    sc->dp.tx_ring[0].queued + 8 >= (int)sc->hw_params.tx_ring_size)
		return ENOSPC;
	/* Two copies: one for the data path, which rewrites its header, and the frame as it is, for the re-send list. */
	m = m_gethdr(M_DONTWAIT, MT_DATA);
	o = m_gethdr(M_DONTWAIT, MT_DATA);
	if (m != NULL)
		MCLGET(m, M_DONTWAIT);
	if (o != NULL)
		MCLGET(o, M_DONTWAIT);
	if (m == NULL || o == NULL || (M_FLAGS(m) & M_EXT) == 0 || (M_FLAGS(o) & M_EXT) == 0) {
		if (m != NULL)
			m_freem(m);
		if (o != NULL)
			m_freem(o);
		return ENOSPC;
	}
	memcpy(mtod(m, void *), frame, len);
	M_SETLEN(m, len);
	memcpy(mtod(o, void *), frame, len);
	M_SETLEN(o, len);
	ieee80211_ref_node(sc->mon_dp_ni);
	sc->sc_dp_last_slot = -1;
	ret = qwz_dp_tx(sc, &sc->sc_monvif, sc->pdevs[0].pdev_id, sc->mon_dp_ni, m);
	if (ret) {
		/* As qwz_awdl_data_tx: qwz_dp_tx frees its mbuf on some of its errors and not on others, so that one is left alone here. */
		ieee80211_release_node(ic, sc->mon_dp_ni);
		m_freem(o);
		sc->mon_dp_suberr++;
		return ret == ENOSPC || ret == ENOMEM || ret == ENOBUFS ? ENOSPC : EOPNOTSUPP;
	}
	slot = sc->sc_dp_last_slot;
	if (slot >= 0 && slot < (int)nitems(sc->mon_dp_slot)) {
		if (sc->mon_dp_slot[slot].orig != NULL)
			m_freem(sc->mon_dp_slot[slot].orig);	/* a completion that never came */
		sc->mon_dp_slot[slot].orig = o;
		sc->mon_dp_slot[slot].tries = sc->mon_rs_ctx_tries != 0 ? sc->mon_rs_ctx_tries : 1;
		sc->mon_dp_slot[slot].serial = sc->mon_rs_ctx_tries != 0 ? sc->mon_rs_ctx_serial : ++sc->mon_rs_serial;
		sc->mon_dp_slot[slot].first_ns = sc->mon_rs_ctx_tries != 0 ? sc->mon_rs_ctx_first_ns : now;
	} else
		m_freem(o);
	qwz_mon_busy_note(sc);	/* SD (f2v), as the management path does for a native data frame */
	sc->mon_dp_sub++;
	sc->mon_dp_last_ms = (uint32_t)(now / 1000000ULL);
	sc->mon_lat.tx_bytes += len;
	sc->mon_lat.tx_frames++;
	return 0;
}

/*
 * From the data path's completion handlers: the firmware's verdict on one such frame (ts NULL: released without a
 * status). An acknowledged frame is counted as the management path counts its own; any other joins the re-send list
 * with its history, or is given up by that list's rules.
 */
void
qwz_mon_dp_done(struct qwz_softc *sc, struct qwz_tx_data *tx_data, int slot, struct hal_tx_status *ts)
{
	const uint64_t now = getnsecuptime();
	const uint32_t age = (uint32_t)(now / 1000000ULL) - tx_data->t_ms;
	const int acked = ts != NULL && ts->status == HAL_WBM_TQM_REL_REASON_FRAME_ACKED;
	struct mbuf *o = NULL;
	uint8_t tries = 0;
	uint32_t serial = 0;
	uint64_t first = 0;

	sc->mon_dp_done++;
	sc->mon_dp_status[ts == NULL ? 7 : ts->status < 7 ? ts->status : 6]++;	/* 0 acknowledged, 2 sent but not acknowledged, 6 other, 7 no status */
	if (acked)
		sc->mon_dp_acked++;
	if (ts != NULL)
		sc->mon_dp_rate = ts->rate_stats;
	sc->mon_dp_agesum += age;
	if (age > sc->mon_dp_agemax)
		sc->mon_dp_agemax = age;
	if (slot >= 0 && slot < (int)nitems(sc->mon_dp_slot)) {
		o = sc->mon_dp_slot[slot].orig;
		tries = sc->mon_dp_slot[slot].tries;
		serial = sc->mon_dp_slot[slot].serial;
		first = sc->mon_dp_slot[slot].first_ns;
		sc->mon_dp_slot[slot].orig = NULL;
	}
	if (o == NULL)
		return;
	if (acked) {
		sc->mon_stats.ufr_data_acked_bytes += M_PKTLEN(o);
		sc->mon_stats.ufr_data_ok++;
		m_freem(o);
		return;
	}
	sc->mon_stats.ufr_data_noack++;
	sc->mon_stats.ufr_data_bad++;
	if (qwz_mon_rs_keep_ex(sc, o, tries, serial, first, now))
		sc->mon_dp_kept++;
	else
		m_freem(o);
}

static int
qwz_mon_tx_bytes(struct qwz_softc *sc, const uint8_t *frame, size_t len, uint8_t kind, int nativeMode = -1)
{
	struct qwz_vif *vif = &sc->sc_monvif;
	struct mbuf *m;
	int slot, ret;
	int fmt_used = 0;	/* K4 (M1) */
	static int fmt_logged, fmt_fail_logged;	/* K4 (M1): first 8 tx_params frames and first 4 fallbacks per boot */

	if (sc->mon_coex_halt)	/* K5 (L1-C13): the cell is being stopped because the station leaves RUN */
		return ENXIO;

	/* K1 (W1), debug.qwz.monnocred: XNU re-runs a sysctl handler while it returns EAGAIN, so EAGAIN here spins inside the kernel; answer exactly instead (the checks below stay for monnocred 0) */
	if (qwz_monnocred) {
		if (qwz_mon_fw_unavail(sc))
			return ENXIO;
		if (qwz_mon_no_credit(sc)) {
			sc->mon_stats.ufr_nocred++;
			return ENOSPC;
		}
	}
	if (qwz_mon_tx_blocked(sc))	/* merge glue (D4) */
		return EAGAIN;
	if (!sc->mon_active || !vif->is_up || !qwz_mon_have_maps(sc))
		return ENXIO;
	if (len < 10 || len > QWZ_MONTX_MAXFRAME)
		return EINVAL;
	/* W4 probe, debug.qwz.celldata (0 = this block never runs): a native unicast data frame tries the data path first. */
	if (qwz_celldata != 0 && kind == 2 && nativeMode == 0 && len >= 26 && !IEEE80211_IS_MULTICAST(frame + 4)) {
		ret = qwz_mon_dp_tx(sc, frame, len);
		if (ret != EOPNOTSUPP)
			return ret;
	}
	/* K1 (W1), debug.qwz.monqmax: DATA and CONTROL frames (kind 2, 3) stop at N IN FLIGHT; management frames (kind 1, PSF/MIF sync) keep all 63 slots and are never counted. K2b: N is compared with ufr_inflight (user data and control frames only), NOT with txmgmt.queued, which also holds the management sync frames and starved every data frame at N below the management queue depth */
	if (qwz_monqmax != 0 && kind != 1 &&
	    sc->mon_stats.ufr_inflight >= (qwz_monqmax > 63U ? 63U : qwz_monqmax)) {
		sc->mon_stats.ufr_qmax++;
		return ENOSPC;
	}
	if (vif->txmgmt.queued >= (int)nitems(vif->txmgmt.data) - 1)
		return ENOSPC;
	/* K2c (C2), debug.qwz.monreap: the slot the next send takes is still occupied (a lost completion, then a wrap): qwz_mac_mgmt_tx_wmi would overwrite its mbuf and leak it. Reap it when it is older than 250 ms, else refuse */
	if (qwz_monreap && vif->txmgmt.cur >= 0 && vif->txmgmt.cur < (int)nitems(vif->txmgmt.data) &&
	    vif->txmgmt.data[vif->txmgmt.cur].m != NULL) {
		int cs = vif->txmgmt.cur;
		uint64_t now = getnsecuptime(), st = cs < (int)nitems(sc->mon_lat.tx_ns) ? sc->mon_lat.tx_ns[cs] : 0;

		if (st != 0 && now - st > 250000000ULL)
			qwz_mon_reap_slot(sc, cs, now);
		else {
			if (st == 0 && cs < (int)nitems(sc->mon_lat.tx_ns))
				sc->mon_lat.tx_ns[cs] = now;
			sc->mon_stats.ufr_livefull++;
			return ENOSPC;
		}
	}
	slot = qwz_txmgmt_find_free(&vif->txmgmt,
	    0,
	    (int)nitems(vif->txmgmt.data));
	if (slot < 0)
		return ENOSPC;
	vif->txmgmt.cur = slot;
	m = m_gethdr(M_DONTWAIT, MT_DATA);
	if (m == NULL)
		return ENOBUFS;
	if (len <= MCLBYTES)
		MCLGET(m, M_DONTWAIT);
	else
		MCLGETL(m, M_DONTWAIT, len);
	if ((M_FLAGS(m) & M_EXT) == 0) {
		m_freem(m);
		return ENOBUFS;
	}
	M_SETLEN(m, len);
	memcpy(mtod(m, uint8_t *), frame, len);
	slot = vif->txmgmt.cur;
	{	/* K4 (M1), debug.qwz.monfmt: this frame goes with a tx_params block (one-shot fields of sc, read by qwz_wmi_mgmt_send) */
		uint32_t fd0 = 0, fd1 = 0;
		unsigned fretry = 0, frate = 0;

		fmt_used = qwz_mon_fmt_pick(kind, len, &fd0, &fd1, &fretry, &frate, nativeMode);
		if (fmt_used) {
			sc->mon_txp_d0 = fd0;
			sc->mon_txp_d1 = fd1;
			sc->mon_txp_err = 0;
			sc->mon_txp_valid = 1;
			if (fmt_logged < 8) {
				fmt_logged++;
				printf("qwz: mon: fmt: kind %u len %u retry %u rate %u params 0x%08x 0x%08x\n", (unsigned)kind, (unsigned)len, fretry, frate, fd0, fd1);
			}
		}
	}
	ret = qwz_mac_mgmt_tx_wmi(sc, vif, sc->pdevs[0].pdev_id, NULL, m);
	if (fmt_used) {
		sc->mon_txp_valid = 0;
		if (sc->mon_txp_err != 0 && sc->mon_txp_err != ESHUTDOWN) {
			sc->mon_stats.ufr_fmtfail++;
			if (fmt_fail_logged++ < 4)
				printf("qwz: mon: TX parameters rejected (%d), plain send result %d\n",
				    sc->mon_txp_err, ret);
		} else if (ret == 0)
			sc->mon_stats.ufr_fmt++;
	}
	if (ret)
		return ret;
	sc->mon_tx_kind[slot] = kind;
	if (slot >= 0 && slot < (int)nitems(sc->mon_tx_tries)) {	/* RS (f2u): only a native data frame has a history; every other frame clears the slot's */
		if (nativeMode >= 0 && kind == 2) {
			qwz_mon_busy_note(sc);	/* SD (f2v) */
			sc->mon_tx_tries[slot] = sc->mon_rs_ctx_tries != 0 ? sc->mon_rs_ctx_tries : 1;
			sc->mon_tx_serial[slot] = sc->mon_rs_ctx_tries != 0 ? sc->mon_rs_ctx_serial : ++sc->mon_rs_serial;
			sc->mon_tx_first_ns[slot] = sc->mon_rs_ctx_tries != 0 ? sc->mon_rs_ctx_first_ns : getnsecuptime();
		} else
			sc->mon_tx_tries[slot] = 0;
	}
	if (kind == 2 || kind == 3)
		sc->mon_stats.ufr_inflight++;	/* K2b (W1b): counted only after the firmware accepted the frame */
	qwz_mon_lat_stamp(sc, slot);	/* K1 W2b */
	sc->mon_lat.tx_bytes += len;
	sc->mon_lat.tx_frames++;
	return 0;
}

static IOReturn
qwz_mon_txframe_gated(OSObject *, void *arg0, void *arg1, void *arg2, void *)
{
	struct qwz_softc *sc = qwz_mon_sc;
	const uint8_t *buf = (const uint8_t *)arg0;
	size_t len = (size_t)(uintptr_t)arg1;
	int *errp = (int *)arg2;
	const struct qwz_montx_hdr *h = (const struct qwz_montx_hdr *)buf;
	const uint8_t *frame = buf + sizeof(*h);
	size_t flen = len - sizeof(*h);
	uint8_t type, kind;
	int ret;

	if (sc == NULL) {
		*errp = ENXIO;
		return kIOReturnSuccess;
	}
	sc->mon_stats.ufr_gate++;	/* K2c (C4): evidence only */
	type = (frame[0] >> 2) & 3;
	kind = type == 0 ? 1 : type == 2 ? 2 : 3;
	qwz_mon_fmt_flags = h->flags;	/* K4 (M1): the per-frame header, for qwz_mon_fmt_pick */
	qwz_mon_fmt_rate = h->rate;
	qwz_mon_fmt_user = 1;
	ret = qwz_mon_tx_bytes(sc, frame, flen, kind);
	qwz_mon_fmt_user = 0;
	if (ret == 0)
		sc->mon_stats.ufr_sent++;
	else if (ret == ENOSPC)
		sc->mon_stats.ufr_full++;
	else
		sc->mon_stats.ufr_fail++;
	(void)h;	/* flags and rate are recorded by the caller for now */
	*errp = ret;
	return kIOReturnSuccess;
}

/* F2 (native AWDL): free slots for data frames on the cell, the same limits qwz_mon_tx_bytes applies (ring reservation, monqmax). */
int
qwz_mon_tx_room(void)
{
	struct qwz_softc *sc = qwz_mon_sc;
	struct qwz_vif *vif;
	int room, qroom;

	if (sc == NULL || !sc->mon_active || sc->mon_coex_halt || qwz_mon_fw_unavail(sc) || qwz_mon_tx_blocked(sc))
		return 0;
	vif = &sc->sc_monvif;
	if (!vif->is_up || !qwz_mon_have_maps(sc))
		return 0;
	if (qwz_txmgmt_find_free(&vif->txmgmt,
	    0,
	    (int)nitems(vif->txmgmt.data)) < 0)
		return 0;
	room = (int)nitems(vif->txmgmt.data) - 1 - vif->txmgmt.queued;
	if (qwz_monqmax != 0) {
		qroom = (int)(qwz_monqmax > 63U ? 63U : qwz_monqmax) - (int)sc->mon_stats.ufr_inflight;
		if (qroom < room)
			room = qroom;
	}
	return room > 0 ? room : 0;
}

/* F2 (native AWDL): one frame from the cell, no per-frame header, the gate held by the caller. */
int
qwz_mon_tx_raw(const uint8_t *frame, size_t len)
{
	struct qwz_softc *sc = qwz_mon_sc;
	uint8_t type, kind;
	int ret;

	if (sc == NULL)
		return ENXIO;
	if (frame == NULL || len < 10)
		return EINVAL;
	if (!qwz_mon_native_tx_ready())
		return EAGAIN;
	if (len >= 24 && !IEEE80211_ADDR_EQ(frame + 10, sc->sc_monvif.vdev_addr))
		return EADDRNOTAVAIL;
	type = (frame[0] >> 2) & 3;
	kind = type == 0 ? 1 : type == 2 ? 2 : 3;
	ret = qwz_mon_tx_bytes(sc, frame, len, kind, 0);
	if (ret == 0)
		sc->mon_stats.ufr_sent++;
	else if (ret == ENOSPC)
		sc->mon_stats.ufr_full++;
	else
		sc->mon_stats.ufr_fail++;
	return ret;
}

void
qwz_mon_native_get_tx_stats(struct qwz_mon_native_tx_stats *out)
{
	struct qwz_softc *sc = qwz_mon_sc;
	memset(out, 0, sizeof(*out));
	if (sc == NULL || !sc->mon_active)
		return;
	out->acked_bytes = sc->mon_stats.ufr_data_acked_bytes;
	out->acked = sc->mon_stats.ufr_data_ok;
	out->failed = sc->mon_stats.ufr_data_bad;
	out->noack = sc->mon_stats.ufr_data_noack;
	out->inflight = sc->mon_stats.ufr_inflight;
	out->resent = sc->mon_stats.ufr_data_resent;
	out->gaveup = sc->mon_stats.ufr_data_gaveup + sc->mon_stats.ufr_data_rsfull;
	out->waiting = sc->mon_rs_count;
}

/*
 * RS (f2u): the native pump's view of the frames waiting for another try (see qwz_mon_rs_keep), the gate held by the caller.
 * _first: the index, at or after `from`, of the first waiting frame that is the oldest one for its receiver, with that receiver's address; -1 none.
 * _blocks: 1 while a frame for this receiver waits, so that no newer frame for it is taken from the queue.
 * _send: 0 the frame went to the firmware again and left the list; EAGAIN not due yet; ETIMEDOUT past its bounds, dropped; else the send's errno, the
 * frame keeps waiting (ENOSPC: no slot or credit now).
 */
int
qwz_mon_native_resend_first(unsigned int from, uint8_t *dest)
{
	struct qwz_softc *sc = qwz_mon_sc;
	unsigned int i, k;

	if (sc == NULL || !sc->mon_active || dest == NULL)
		return -1;
	for (i = from; i < sc->mon_rs_count; i++) {
		const uint8_t *a = mtod(sc->mon_rs[i].m, const uint8_t *) + 4;

		for (k = 0; k < i; k++)
			if (IEEE80211_ADDR_EQ(mtod(sc->mon_rs[k].m, const uint8_t *) + 4, a))
				break;
		if (k < i)
			continue;
		IEEE80211_ADDR_COPY(dest, a);
		return (int)i;
	}
	return -1;
}

int
qwz_mon_native_resend_blocks(const uint8_t *dest)
{
	struct qwz_softc *sc = qwz_mon_sc;
	unsigned int i;

	if (sc == NULL || !sc->mon_active || dest == NULL)
		return 0;
	for (i = 0; i < sc->mon_rs_count; i++)
		if (IEEE80211_ADDR_EQ(mtod(sc->mon_rs[i].m, const uint8_t *) + 4, dest))
			return 1;
	return 0;
}

int
qwz_mon_native_resend_send(unsigned int index)
{
	struct qwz_softc *sc = qwz_mon_sc;
	struct mbuf *m;
	uint64_t now;
	uint8_t *f;
	unsigned int i;
	int ret;

	if (sc == NULL || !sc->mon_active || index >= sc->mon_rs_count)
		return ENXIO;
	auto *e = &sc->mon_rs[index];
	m = e->m;
	now = getnsecuptime();
	if (e->tries >= qwz_mon_rs_limit() || now < e->first_ns || now - e->first_ns >= QWZ_MON_RS_WINDOW_NS) {
		sc->mon_stats.ufr_data_gaveup++;
		qwz_mon_rs_remove(sc, index, 1);
		return ETIMEDOUT;
	}
	if (now < e->notbefore_ns)
		return EAGAIN;
	if (!qwz_mon_native_tx_ready())
		return ENOSPC;
	f = mtod(e->m, uint8_t *);
	f[1] |= 0x08;	/* IEEE80211_FC1_RETRY: the same frame and sequence number, so a receiver that did hear the first copy discards this one */
	sc->mon_rs_ctx_tries = (uint8_t)(e->tries + 1);
	sc->mon_rs_ctx_serial = e->serial;
	sc->mon_rs_ctx_first_ns = e->first_ns;
	ret = qwz_mon_tx_bytes(sc, f, (size_t)M_PKTLEN(m), 2, 0);
	sc->mon_rs_ctx_tries = 0;
	if (ret == 0) {
		sc->mon_stats.ufr_sent++;
		sc->mon_stats.ufr_data_resent++;
		/* qwz_mon_tx_bytes sent its own copy. The entry is found again by its frame, not by `index`: should the send ever sleep, the list may have moved or been emptied meanwhile */
		for (i = 0; i < sc->mon_rs_count; i++) {
			if (sc->mon_rs[i].m == m) {
				qwz_mon_rs_remove(sc, i, 1);
				break;
			}
		}
	} else if (ret == ENOSPC)
		sc->mon_stats.ufr_full++;
	else
		sc->mon_stats.ufr_fail++;
	return ret;
}

int
qwz_mon_tx_frame(const void *buf, size_t len)
{
	IOCommandGate *gate = qwz_compat_gate();
	int err = ENXIO;

	if (gate == NULL || qwz_mon_sc == NULL)
		return ENXIO;
	if (len < sizeof(struct qwz_montx_hdr) + 10 ||
	    len > sizeof(struct qwz_montx_hdr) + QWZ_MONTX_MAXFRAME)
		return EINVAL;
	gate->runAction(qwz_mon_txframe_gated, (void *)buf, (void *)(uintptr_t)len, &err);
	return err;
}

static IOReturn
qwz_mon_peer_gated(OSObject *, void *arg0, void *arg1, void *, void *)
{
	struct qwz_softc *sc = qwz_mon_sc;
	const char *cmd = (const char *)arg0;
	int *errp = (int *)arg1;
	uint8_t mac[6];

	if (sc == NULL || !sc->mon_active) {
		*errp = ENXIO;
		return kIOReturnSuccess;
	}
	if (strncmp(cmd, "add ", 4) == 0 && qwz_mon_parse_mac(cmd + 4, mac)) {
		if (sc->mon_sender_peer && memcmp(sc->mon_sender_addr, mac, 6) != 0)
			qwz_mon_sender_peer(sc, NULL, 0);	/* one peer at a time for now */
		qwz_mon_sender_peer(sc, mac, 1);
		*errp = sc->mon_sender_peer ? 0 : EIO;
	} else if (strncmp(cmd, "del", 3) == 0) {
		qwz_mon_sender_peer(sc, NULL, 0);
		*errp = 0;
	} else
		*errp = EINVAL;
	return kIOReturnSuccess;
}

int
qwz_mon_peer(const char *cmd)
{
	IOCommandGate *gate = qwz_compat_gate();
	int err = ENXIO;

	if (gate == NULL || qwz_mon_sc == NULL)
		return ENXIO;
	gate->runAction(qwz_mon_peer_gated, (void *)cmd, &err);
	return err;
}

static void
qwz_mon_txq_purge(struct qwz_softc *sc)
{
	struct qwz_txmgmt_queue *q = &sc->sc_monvif.txmgmt;
	int i;

	for (i = 0; i < nitems(q->data); i++) {
		if (q->data[i].m) {
			bus_dmamap_unload(sc->sc_dmat, q->data[i].map);
			m_freem(q->data[i].m);
			q->data[i].m = NULL;
		}
		q->data[i].ni = NULL;
	}
	q->cur = q->queued = 0;
	memset(sc->mon_lat.tx_ns, 0, sizeof(sc->mon_lat.tx_ns));	/* K2c (C3): no per-slot stamp or kind outlives the slots */
	memset(sc->mon_tx_kind, 0, sizeof(sc->mon_tx_kind));
	qwz_mon_rs_flush(sc);	/* RS (f2u): nor does a frame waiting for another try */
}

/*
 * Two firmware-level receive filters that Linux ath11k never sends but the
 * firmware API (wmi_unified.h) documents; experiments for frames the HTT
 * filter alone does not deliver.
 */
struct qwz_wmi_mnt_filter_cmd {
	uint32_t tlv_header;
	uint32_t vdev_id;
	uint32_t clear_or_set;
	uint32_t configure_type;	/* 0 mgmt, 1 ctrl, 2 data, 3 all */
} __packed;
#define QWZ_WMI_MNT_FILTER_CONFIG_ALL	3

struct qwz_wmi_pdev_set_rx_filter_promiscuous_cmd {
	uint32_t tlv_header;
	uint32_t pdev_id;
	uint32_t rx_filter_promiscuous_enable;
} __packed;

static int
qwz_mon_wmi_mnt_filter(struct qwz_softc *sc, uint32_t vdev_id, int set)
{
	struct qwz_pdev_wmi *wmi = &sc->wmi.wmi[0];
	struct qwz_wmi_mnt_filter_cmd *cmd;
	struct mbuf *m = qwz_wmi_alloc_mbuf(sizeof(*cmd));
	int ret;

	if (m == NULL)
		return ENOMEM;
	cmd = (struct qwz_wmi_mnt_filter_cmd *)(mtod(m, uint8_t *) +
	    sizeof(struct ath11k_htc_hdr) + sizeof(struct wmi_cmd_hdr));
	cmd->tlv_header = FIELD_PREP(WMI_TLV_TAG, WMI_TAG_MNT_FILTER_CMD) |
	    FIELD_PREP(WMI_TLV_LEN, sizeof(*cmd) - TLV_HDR_SIZE);
	cmd->vdev_id = vdev_id;
	cmd->clear_or_set = set ? 1 : 0;
	cmd->configure_type = QWZ_WMI_MNT_FILTER_CONFIG_ALL;
	ret = qwz_wmi_cmd_send(wmi, m, WMI_MNT_FILTER_CMDID);
	if (ret && ret != ENOMEM && ret != EFBIG)
		m_freem(m);
	printf("qwz: mon: WMI_MNT_FILTER vdev %u %s: %d\n", vdev_id, set ? "set" : "clear", ret);
	return ret;
}

struct qwz_wmi_vdev_filter_nrp_cmd {
	uint32_t tlv_header;
	uint32_t vdev_id;
	uint32_t addr[2];	/* wmi_mac_addr */
	uint32_t action;	/* 1 add, 2 remove */
	uint32_t type;		/* 1 AP BSSID, 2 station MAC */
	uint32_t flag;		/* 1 capture RX only */
	uint32_t bssid_idx;
} __packed;

static int
qwz_mon_wmi_nrp(struct qwz_softc *sc, uint32_t vdev_id, const uint8_t *mac, int add, int sta)
{
	struct qwz_pdev_wmi *wmi = &sc->wmi.wmi[0];
	struct qwz_wmi_vdev_filter_nrp_cmd *cmd;
	struct mbuf *m = qwz_wmi_alloc_mbuf(sizeof(*cmd));
	int ret;

	if (m == NULL)
		return ENOMEM;
	cmd = (struct qwz_wmi_vdev_filter_nrp_cmd *)(mtod(m, uint8_t *) +
	    sizeof(struct ath11k_htc_hdr) + sizeof(struct wmi_cmd_hdr));
	cmd->tlv_header = FIELD_PREP(WMI_TLV_TAG, WMI_TAG_VDEV_FILTER_NRP_CONFIG_CMD) |
	    FIELD_PREP(WMI_TLV_LEN, sizeof(*cmd) - TLV_HDR_SIZE);
	cmd->vdev_id = vdev_id;
	memcpy(cmd->addr, mac, 6);	/* wmi_mac_addr: bytes 0-3 in word 0, 4-5 low in word 1 */
	cmd->action = add ? 1 : 2;
	cmd->type = sta ? 2 : 1;
	cmd->flag = 1;
	cmd->bssid_idx = 0;
	ret = qwz_wmi_cmd_send(wmi, m, WMI_VDEV_FILTER_NEIGHBOR_RX_PACKETS_CMDID);
	if (ret && ret != ENOMEM && ret != EFBIG)
		m_freem(m);
	printf("qwz: mon: WMI neighbour-rx filter vdev %u %s %s (%s): %d\n", vdev_id,
	    add ? "add" : "remove", ether_sprintf((u_char *)mac), sta ? "sta" : "bssid", ret);
	return ret;
}

static int
qwz_mon_wmi_promisc(struct qwz_softc *sc, int enable)
{
	struct qwz_pdev_wmi *wmi = &sc->wmi.wmi[0];
	struct qwz_wmi_pdev_set_rx_filter_promiscuous_cmd *cmd;
	struct mbuf *m = qwz_wmi_alloc_mbuf(sizeof(*cmd));
	int ret;

	if (m == NULL)
		return ENOMEM;
	cmd = (struct qwz_wmi_pdev_set_rx_filter_promiscuous_cmd *)(mtod(m, uint8_t *) +
	    sizeof(struct ath11k_htc_hdr) + sizeof(struct wmi_cmd_hdr));
	cmd->tlv_header = FIELD_PREP(WMI_TLV_TAG, WMI_TAG_PDEV_SET_RX_FILTER_PROMISCUOUS_CMD) |
	    FIELD_PREP(WMI_TLV_LEN, sizeof(*cmd) - TLV_HDR_SIZE);
	cmd->pdev_id = sc->pdevs[0].pdev_id;
	cmd->rx_filter_promiscuous_enable = enable ? 1 : 0;
	ret = qwz_wmi_cmd_send(wmi, m, WMI_PDEV_SET_RX_FILTER_PROMISCUOUS_CMDID);
	if (ret && ret != ENOMEM && ret != EFBIG)
		m_freem(m);
	printf("qwz: mon: WMI_PDEV_SET_RX_FILTER_PROMISCUOUS %d: %d (service bit %s)\n", enable, ret,
	    isset(sc->wmi.svc_map, WMI_TLV_SERVICE_RX_PROMISC_ENABLE_SUPPORT) ? "advertised" : "absent");
	return ret;
}

uint32_t qwz_mon_flags = QWZ_MON_F_REO;
char qwz_mon_bssid_str[32];

/* "xx:xx:xx:xx:xx:xx" -> 6 bytes; 0 when empty or malformed. */
static int
qwz_mon_parse_mac(const char *s, uint8_t *out)
{
	int i, v;

	if (s[0] == 0)
		return 0;
	for (i = 0; i < 6; i++) {
		char a = s[i * 3], b = s[i * 3 + 1];
		int ha = (a >= '0' && a <= '9') ? a - '0' : (a >= 'a' && a <= 'f') ? a - 'a' + 10 : (a >= 'A' && a <= 'F') ? a - 'A' + 10 : -1;
		int hb = (b >= '0' && b <= '9') ? b - '0' : (b >= 'a' && b <= 'f') ? b - 'a' + 10 : (b >= 'A' && b <= 'F') ? b - 'A' + 10 : -1;
		if (ha < 0 || hb < 0)
			return 0;
		v = ha * 16 + hb;
		out[i] = (uint8_t)v;
		if (i < 5 && s[i * 3 + 2] != ':')
			return 0;
	}
	return 1;
}


/* ---- capture ring ----------------------------------------------------- */

#define QWZ_MONCAP_SIZE		(512 * 1024)
#define QWZ_MONCAP_MAXFRAME	4096

static uint8_t *moncap_ring;
static size_t moncap_head, moncap_tail;	/* producer, consumer */
static IOLock *moncap_lock;
static uint32_t moncap_seq, moncap_dropped;

static size_t
moncap_free(void)
{
	return (moncap_tail + QWZ_MONCAP_SIZE - moncap_head - 1) % QWZ_MONCAP_SIZE;
}

/* F2 (native AWDL): the second consumer of every captured frame (qwz_mon.h). */
static qwz_mon_native_rx_fn qwz_mon_native_rx;
static void *qwz_mon_native_rx_arg;
static qwz_mon_native_plan_fn qwz_mon_native_plan;	/* AL (aligned visits) */
static void *qwz_mon_native_plan_arg;
static int qwz_mon_native_peers;			/* IV: peers holding our timing, see qwz_mon_set_native_peers() */

void
qwz_mon_set_native_peers(int count)
{
	const int was = __atomic_exchange_n(&qwz_mon_native_peers, count, __ATOMIC_ACQ_REL);

	if (count > 0 && was <= 0)
		qwz_mon_native_activity(1);	/* a peer that has our timing is listening: leave the idle profile now */
}

void
qwz_mon_set_native_plan(qwz_mon_native_plan_fn fn, void *arg)
{
	if (fn == NULL)
		__atomic_store_n(&qwz_mon_native_plan, (qwz_mon_native_plan_fn)NULL, __ATOMIC_RELEASE);
	__atomic_store_n(&qwz_mon_native_plan_arg, arg, __ATOMIC_RELEASE);
	__atomic_store_n(&qwz_mon_native_plan, fn, __ATOMIC_RELEASE);
}
static const char *qwz_mon_native_state = "disabled";

/* Persistent RX uses a PDEV command, not a scan flag. Its service observer
 * is independent of the driver's accumulated svc_map. All entries hold the
 * gate, and the credit admission below prevents the sender from sleeping. */
static int
qwz_mon_radio_rx_send(void *arg, int enable)
{
	struct qwz_softc *sc = (struct qwz_softc *)arg;
	struct qwz_wmi_pdev_set_rx_filter_promiscuous_cmd *cmd;
	struct mbuf *m = qwz_wmi_alloc_mbuf(sizeof(*cmd));
	if (m == NULL)
		return ENOMEM;
	cmd = (struct qwz_wmi_pdev_set_rx_filter_promiscuous_cmd *)(mtod(m, uint8_t *) +
	    sizeof(struct ath11k_htc_hdr) + sizeof(struct wmi_cmd_hdr));
	cmd->tlv_header = FIELD_PREP(WMI_TLV_TAG, WMI_TAG_PDEV_SET_RX_FILTER_PROMISCUOUS_CMD) |
	    FIELD_PREP(WMI_TLV_LEN, sizeof(*cmd) - TLV_HDR_SIZE);
	cmd->pdev_id = sc->pdevs[0].pdev_id;
	cmd->rx_filter_promiscuous_enable = enable ? 1 : 0;
	const int ret = qwz_wmi_cmd_send_nowait(&sc->wmi.wmi[0], m,
	    WMI_PDEV_SET_RX_FILTER_PROMISCUOUS_CMDID);
	/* This port's HTC sender frees m on DMA-map errors other than ENOBUFS.
	 * Its macOS mapper returns ENOMEM/EFBIG; credit/CE errors retain m.
	 * Respect that existing contract here without changing other senders. */
	if (ret != 0 && ret != ENOMEM && ret != EFBIG)
		m_freem(m);
	return ret;
}

static int
qwz_mon_radio_services_ready(struct qwz_softc *sc)
{
	return !QWZ_CRASHED(sc) && sc->fw_initialized && sc->wmi.service_ready &&
	    sc->mon_radio_services_epoch == sc->sc_fw_epoch;
}

static int
qwz_mon_radio_credit_ready(struct qwz_softc *sc)
{
	const struct qwz_pdev_wmi *wmi = &sc->wmi.wmi[0];
	if ((unsigned)wmi->eid >= (unsigned)ATH11K_HTC_EP_COUNT ||
	    sc->htc.target_credit_size <= 0 ||
	    (__atomic_load_n(&sc->sc_inject, __ATOMIC_ACQUIRE) & QWZ_INJ_WMI_STARVE))
		return 0;
	const unsigned bytes = sizeof(struct qwz_wmi_pdev_set_rx_filter_promiscuous_cmd) +
	    sizeof(struct ath11k_htc_hdr) + sizeof(struct wmi_cmd_hdr);
	const unsigned needed = 1 + (bytes - 1) / (unsigned)sc->htc.target_credit_size;
	/* Keep a credit for infrastructure control traffic. No wait/retry loop
	 * inside this call, no firmware access while power or scans own the radio. */
	return sc->htc.endpoint[wmi->eid].tx_credits > (int)needed;
}

static void
qwz_mon_radio_rx_tick(struct qwz_softc *sc)
{
	if (sc == NULL || sc != qwz_mon_sc)
		return;
	struct qwz_radio_rx_facts f = {};
	const struct ieee80211_node *bss = sc->sc_ic.ic_bss;
	f.epoch = sc->sc_fw_epoch;
	f.request_generation = __atomic_load_n(&qwz_nativerxctl_generation, __ATOMIC_ACQUIRE);
	f.requested = __atomic_load_n(&qwz_nativerxctl, __ATOMIC_ACQUIRE) == 1;
	f.ready = qwz_mon_radio_services_ready(sc) &&
	    __atomic_load_n(&qwz_pm_pending, __ATOMIC_ACQUIRE) == 0;
	f.native_listener = sc->mon_active && sc->mon_coex && sc->mon_native_owned && !sc->mon_coex_halt &&
	    sc->sc_monvif.is_up && sc->sc_ic.ic_state == IEEE80211_S_RUN &&
	    sc->sc_awdl_addr_valid && IEEE80211_ADDR_EQ(sc->sc_monvif.vdev_addr, sc->sc_awdl_addr) &&
	    __atomic_load_n(&qwz_mon_native_rx, __ATOMIC_ACQUIRE) != NULL;
	f.same_channel = sc->mon_freq != 0 && bss != NULL && bss->ni_chan != NULL && bss->ni_chan->ic_freq == sc->mon_freq;
	f.supported = (sc->mon_radio_services & QWZ_RADIO_SVC_RX_PROMISC) != 0;
	f.external_owner = sc->mon_active && (qwz_mon_flags & QWZ_MON_F_PROMISC);
	f.scanning = sc->scan.state != ATH11K_SCAN_IDLE || QWZ_WCL_SCAN_REQ(&sc->sc_ic) ||
	    sc->mon_dwell_inflight || sc->mon_dwell_submitting || sc->mon_radio_roc_busy;
	f.credits = f.ready && qwz_mon_radio_credit_ready(sc);
	struct qwz_radio_rx_state *s = &sc->mon_radio_rx;
	const enum qwz_radio_rx_status before = s->status;
	const uint32_t commands = s->enable_submissions + s->disable_submissions, errors = s->errors;
	qwz_radio_rx_reconcile(s, &f, getnsecuptime(), qwz_mon_radio_rx_send, sc);
	if ((f.requested || s->lease || commands) && (before != s->status || errors != s->errors ||
	    commands != s->enable_submissions + s->disable_submissions))
		printf("qwz: radio rx: %s epoch %u services 0x%x lease %d enable_sub %u disable_sub %u error %d\n",
		    qwz_radio_rx_status_name(s->status), s->epoch, sc->mon_radio_services, s->lease,
		    s->enable_submissions, s->disable_submissions, s->last_error);
}

void
qwz_mon_radio_scan_finished(struct qwz_softc *sc)
{
	if (sc != NULL)
		qwz_radio_rx_invalidate(&sc->mon_radio_rx);
}

void
qwz_mon_radio_get_info(struct qwz_mon_radio_info *out)
{
	if (out == NULL)
		return;
	memset(out, 0, sizeof(*out));
	struct qwz_softc *sc = qwz_mon_sc;
	if (sc == NULL)
		return;
	out->epoch = sc->sc_fw_epoch;
	out->services_ready = qwz_mon_radio_services_ready(sc);
	out->services = out->services_ready ? sc->mon_radio_services : 0;
	out->requested = __atomic_load_n(&qwz_nativerxctl, __ATOMIC_ACQUIRE) == 1;
	out->rx = sc->mon_radio_rx;
}

/* W9: the repair's counters, for the radio statistics (read in the gate). */
void
qwz_mon_scanfix_get(struct qwz_scanfix_state *out)
{
	if (out == NULL)
		return;
	if (qwz_mon_sc == NULL)
		memset(out, 0, sizeof(*out));
	else
		*out = qwz_mon_sc->mon_scanfix;
}

void
qwz_mon_set_native_rx(qwz_mon_native_rx_fn fn, void *arg)
{
	if (fn == NULL && qwz_mon_sc != NULL) {
		qwz_mon_sc->mon_native_auto = 0;
		qwz_mon_native_state = "stopped";
		if (qwz_mon_sc->mon_native_owned) {
			__atomic_fetch_or(&qwz_mon_sc->mon_coex_task_why, 1, __ATOMIC_ACQ_REL);
			task_add(systq, &qwz_mon_sc->mon_coex_task);
		}
	}
	__atomic_store_n(&qwz_mon_native_rx_arg, arg, __ATOMIC_RELEASE);
	__atomic_store_n(&qwz_mon_native_rx, fn, __ATOMIC_RELEASE);
}

/* The Intel listener binds its MAC to awdl0 and filters on the AWDL BSSID.
 * Native mode needs the same identity on the Qualcomm vdev. The daemon's
 * independent cell retains its previous address-selection rules. */
static int
qwz_mon_native_identity(struct qwz_softc *sc)
{
	if (__atomic_load_n(&qwz_mon_native_rx, __ATOMIC_ACQUIRE) == NULL)
		return 0;
	const uint8_t *address = sc->sc_awdl_addr;
	const uint8_t zero[6] = {0};
	if (!__atomic_load_n(&sc->sc_awdl_addr_valid, __ATOMIC_ACQUIRE) ||
	    (address[0] & 1) || IEEE80211_ADDR_EQ(address, zero))
		return EADDRNOTAVAIL;
	if (IEEE80211_ADDR_EQ(address, sc->sc_ic.ic_myaddr) ||
	    IEEE80211_ADDR_EQ(address, sc->sc_vif.vdev_addr))
		return EADDRINUSE;
	IEEE80211_ADDR_COPY(sc->sc_monvif.vdev_addr, address);
	IEEE80211_ADDR_COPY(sc->mon_bssid, qwz_awdl_bssid);
	sc->mon_bssid_set = 1;
	return 0;
}

int
qwz_mon_native_tx_ready(void)
{
	struct qwz_softc *sc = qwz_mon_sc;
	if (sc == NULL || !sc->mon_active || sc->mon_coex_halt || sc->mon_scanfix.busy ||	/* W9: nothing is sent while the cell is being put back */
	    sc->scan.state != ATH11K_SCAN_IDLE || QWZ_WCL_SCAN_REQ(&sc->sc_ic) ||
	    !sc->sc_monvif.is_up || qwz_mon_fw_unavail(sc) ||
	    __atomic_load_n(&qwz_mon_native_rx, __ATOMIC_ACQUIRE) == NULL ||
	    !__atomic_load_n(&sc->sc_awdl_addr_valid, __ATOMIC_ACQUIRE) ||
	    !IEEE80211_ADDR_EQ(sc->sc_monvif.vdev_addr, sc->sc_awdl_addr))
		return 0;
	const struct ieee80211_node *bss = sc->sc_ic.ic_bss;
	if (sc->mon_coex && qwz_moncoexdwell > 0 && bss != NULL && bss->ni_chan != NULL &&
	    bss->ni_chan->ic_freq != sc->mon_freq)
		return sc->mon_dwell_inflight && sc->mon_dwell_onchannel;
	return 1;
}

static void
moncap_put(const uint8_t *frame, size_t len, uint16_t flags, uint8_t decap,
    uint8_t chan, int8_t rssi, uint8_t rate)
{
	struct qwz_moncap_hdr hdr;
	size_t rec = sizeof(hdr) + ((len + 3) & ~(size_t)3), need = rec;
	qwz_mon_native_rx_fn native = __atomic_load_n(&qwz_mon_native_rx, __ATOMIC_ACQUIRE);

	if (qwz_mon_sc != NULL) {	/* K1 W2b: bytes received through the cell (every frame that reaches the capture path) */
		qwz_mon_sc->mon_lat.rx_bytes += len;
		qwz_mon_sc->mon_lat.rx_frames++;
	}
	if (native != NULL && qwz_mon_sc != NULL && len >= 24 && (frame[0] & 0x0c) == 0x08)
		qwz_mon_busy_note(qwz_mon_sc);	/* SD (f2v): a data frame received for the native path */
	if (native != NULL)	/* F2: the native AWDL path sees the frame first; the userspace ring is unaffected */
		native(__atomic_load_n(&qwz_mon_native_rx_arg, __ATOMIC_ACQUIRE), frame, len, flags, chan, rssi);
	if (moncap_ring == NULL)
		return;
	IOLockLock(moncap_lock);
	if (moncap_head + rec > QWZ_MONCAP_SIZE)
		need += QWZ_MONCAP_SIZE - moncap_head;	/* the tail of the buffer is skipped */
	if (need > moncap_free()) {
		moncap_dropped++;
		IOLockUnlock(moncap_lock);
		return;
	}
	if (moncap_head + rec > QWZ_MONCAP_SIZE) {
		if (QWZ_MONCAP_SIZE - moncap_head >= sizeof(uint32_t)) {
			uint32_t skip = QWZ_MONCAP_SKIP;
			memcpy(moncap_ring + moncap_head, &skip, sizeof(skip));
		}
		moncap_head = 0;
	}
	uint64_t us = getnsecuptime() / 1000ULL;

	hdr.len = (uint32_t)len;
	hdr.ts_lo = (uint32_t)us;
	hdr.flags = flags;
	hdr.decap = decap;
	hdr.chan = chan;
	hdr.seq = moncap_seq++;
	hdr.rssi = rssi;
	hdr.rate = rate;
	hdr.ts_hi = (uint16_t)(us >> 32);
	memcpy(moncap_ring + moncap_head, &hdr, sizeof(hdr));
	memcpy(moncap_ring + moncap_head + sizeof(hdr), frame, len);
	moncap_head = (moncap_head + rec) % QWZ_MONCAP_SIZE;
	IOLockUnlock(moncap_lock);
}

size_t
qwz_mon_cap_pending(void)
{
	size_t n;

	if (moncap_ring == NULL)
		return 0;
	IOLockLock(moncap_lock);
	n = (moncap_head + QWZ_MONCAP_SIZE - moncap_tail) % QWZ_MONCAP_SIZE;
	IOLockUnlock(moncap_lock);
	return n;
}

size_t
qwz_mon_cap_drain(void *buf, size_t max)
{
	size_t n = 0, rec;
	uint32_t len;

	if (moncap_ring == NULL)
		return 0;
	IOLockLock(moncap_lock);
	while (moncap_tail != moncap_head) {
		if (QWZ_MONCAP_SIZE - moncap_tail < sizeof(struct qwz_moncap_hdr)) {
			moncap_tail = 0;
			continue;
		}
		memcpy(&len, moncap_ring + moncap_tail, sizeof(len));
		if (len == QWZ_MONCAP_SKIP) {
			moncap_tail = 0;
			continue;
		}
		if (len > QWZ_MONCAP_MAXFRAME) {	/* corrupt ring: give up on it */
			moncap_tail = moncap_head;
			break;
		}
		rec = sizeof(struct qwz_moncap_hdr) + ((len + 3) & ~3U);
		if (n + rec > max)
			break;
		memcpy((uint8_t *)buf + n, moncap_ring + moncap_tail, rec);
		n += rec;
		moncap_tail = (moncap_tail + rec) % QWZ_MONCAP_SIZE;
	}
	IOLockUnlock(moncap_lock);
	return n;
}

/* ---- channel ------------------------------------------------------------ */

static uint32_t
qwz_mon_chan_freq(int chan)
{
	if (chan >= 1 && chan <= 13)
		return 2407 + 5 * chan;
	if (chan == 14)
		return 2484;
	if (chan >= 36 && chan <= 177)
		return 5000 + 5 * chan;
	return 0;
}

/* ---- receive filter ------------------------------------------------------ */

/* ath11k's HTT command uses the fixed WCN6855 RX descriptor layout. */
static int
qwz_mon_rx_filter_mask(struct qwz_softc *sc, int enable, unsigned int mask)
{
	struct qwz_pdev_dp *dp = &sc->pdev_dp;
	struct htt_rx_ring_tlv_filter f = {};

	if (enable && !sc->hw_params.rx_mac_buf_ring)
		return ENOTSUP;
	if (!enable)
		mask = sc->mon_rx_filter_mask;
	f.rx_filter = HTT_RX_MON_FILTER_TLV_FLAGS_MON_BUF_RING &
	    ~HTT_RX_FILTER_TLV_FLAGS_PER_MSDU_HEADER;
	f.pkt_filter_flags0 = HTT_RX_FP_MGMT_FILTER_FLAGS0;
	f.pkt_filter_flags1 = HTT_RX_FP_MGMT_FILTER_FLAGS1;
	f.pkt_filter_flags2 = HTT_RX_FP_CTRL_FILTER_FLASG2;
	f.pkt_filter_flags3 = HTT_RX_FP_CTRL_FILTER_FLASG3 |
	    HTT_RX_FP_DATA_FILTER_FLASG3;
	if (enable && !(qwz_mon_flags & QWZ_MON_F_FP_ONLY) &&
	    !(QWZ_MON_COEX_ON(sc) && qwz_moncoexfilter == 2)) {
		f.pkt_filter_flags0 |= HTT_RX_MON_MO_MGMT_FILTER_FLAGS0;
		f.pkt_filter_flags1 |= HTT_RX_MON_MO_MGMT_FILTER_FLAGS1;
		f.pkt_filter_flags2 |= HTT_RX_MON_MO_CTRL_FILTER_FLASG2;
		f.pkt_filter_flags3 |= HTT_RX_MON_MO_CTRL_FILTER_FLASG3 |
		    HTT_RX_MON_MO_DATA_FILTER_FLASG3;
	}

	for (int i = 0; i < sc->hw_params.num_rxmda_per_pdev; i++) {
		const unsigned int bit = 1u << i;
		if (!(mask & bit))
			continue;
		int ret = qwz_dp_tx_htt_rx_filter_setup(sc, dp->rx_mac_buf_ring[i].ring_id,
		    dp->mac_id + i, HAL_RXDMA_BUF, DP_RX_BUFFER_SIZE, &f);
		if (ret)
			return ret;
		if (enable)
			sc->mon_rx_filter_mask |= bit;
		else
			sc->mon_rx_filter_mask &= ~bit;
	}
	return 0;
}

/* Every ring (the K4 cell and moncoexfilter 1 and 2); the restore is the same call with enable 0. */
static int
qwz_mon_rx_filter(struct qwz_softc *sc, int enable)
{
	return qwz_mon_rx_filter_mask(sc, enable, ~0U);
}

/*
 * F2d: the rx_mac_buf_ring the cell's frames arrive on when the firmware runs the cell on its own MAC (DBS: one MAC per band; HTT ring i is lmac i,
 * as the ath11k RXDMA setup programs them). debug.qwz.moncoexmac 0 or 1 decides; -1 picks by band from the firmware's phy table of the
 * configured hardware mode: the lmac whose bands hold the cell's band and not the station's. When the table does not decide (same band, or no
 * table), ring 0 for a 2.4 GHz cell (the only MAC with 2.4 GHz on this card) and ring 1 for a 5 GHz one. The table is printed so the ring shows the basis.
 */
static int
qwz_mon_coex_pick_ring(struct qwz_softc *sc, uint32_t cell_freq, uint32_t sta_freq)
{
	const int cell2g = cell_freq < 3000, sta2g = sta_freq != 0 && sta_freq < 3000;
	const uint32_t mode = (sc->hwm_map_have_ev && sc->hwm_map_tlen >= 16) ? sc->hwm_map_index : (uint32_t)(sc->hwm_asked_set ? sc->hwm_asked : 1);
	const int nrings = sc->hw_params.num_rxmda_per_pdev > 0 ? sc->hw_params.num_rxmda_per_pdev : 1;
	int k, pick = -1;

	for (k = 0; k < sc->hwm_nphys; k++) {
		const uint32_t b = sc->hwm_phys[k].bands;

		if (sc->hwm_phys[k].hw_mode_id != mode)
			continue;
		printf("qwz: mon: coex: hw mode %u phy %u: lmac %u pdev %u bands 0x%x (2.4 GHz %s, 5 GHz %s)\n", mode, sc->hwm_phys[k].phy_id,
		    sc->hwm_phys[k].lmac_id, sc->hwm_phys[k].pdev_id, b, (b & WMI_HOST_WLAN_2G_CAP) ? "yes" : "no", (b & WMI_HOST_WLAN_5G_CAP) ? "yes" : "no");
		if (pick < 0 && sta_freq != 0 && cell2g != sta2g && (b & (cell2g ? WMI_HOST_WLAN_2G_CAP : WMI_HOST_WLAN_5G_CAP)) &&
		    !(b & (sta2g ? WMI_HOST_WLAN_2G_CAP : WMI_HOST_WLAN_5G_CAP)) && sc->hwm_phys[k].lmac_id < (uint32_t)nrings)
			pick = (int)sc->hwm_phys[k].lmac_id;
	}
	if (qwz_moncoexmac >= 0 && qwz_moncoexmac < nrings)
		return qwz_moncoexmac;
	if (pick >= 0)
		return pick;
	return cell2g ? 0 : (nrings > 1 ? 1 : 0);
}

/*
 * AL (aligned visits), debug.qwz.moncoexalign (the longest such visit in ms, default 130; 0 = off, every visit the fixed
 * one). A visit is due. With frames queued for a receiver whose schedule is known, the visit is put where that receiver is:
 * - it is on the channel now, or will be within the lead: start, for what is left of its run (30 ms to the limit);
 * - it arrives later: put the start off until QWZ_MON_ALIGN_LEAD_US before then, unless that would leave more than
 *   QWZ_MON_ALIGN_MAXGAP_NS since the last visit ended; then an ordinary visit goes first (discovery, other peers).
 * Fixed visits met a receiver's entries by chance: an idle iPhone is on the channel in 2 to 5 of 16 entries. The rest
 * between visits (debug.qwz.moncoexrest) is unchanged, and an aligned visit is never longer than the limit, so the
 * station is away no more than before. Returns 1 to start a visit now, 0 when the start was put off.
 */
#define QWZ_MON_ALIGN_LEAD_US	12000U		/* command to on-channel is about 6 ms, the timer tick 10 ms */
#define QWZ_MON_ALIGN_MAXGAP_NS	350000000ULL
#define QWZ_MON_ALIGN_MIN_MS	30
static int
qwz_mon_dwell_plan(struct qwz_softc *sc, uint64_t now)
{
	const qwz_mon_native_plan_fn plan = __atomic_load_n(&qwz_mon_native_plan, __ATOMIC_ACQUIRE);
	const int limit = qwz_moncoexalign > 500 ? 500 : qwz_moncoexalign;
	uint32_t delay_us = 0, run_us = 0;
	int ms;

	sc->mon_dwell_plan_ms = 0;
	if (limit < QWZ_MON_ALIGN_MIN_MS || plan == NULL ||
	    !plan(__atomic_load_n(&qwz_mon_native_plan_arg, __ATOMIC_ACQUIRE), &delay_us, &run_us))
		return 1;
	if (delay_us > QWZ_MON_ALIGN_LEAD_US) {
		const uint64_t wait_ns = (uint64_t)(delay_us - QWZ_MON_ALIGN_LEAD_US) * 1000ULL;

		if (sc->mon_dwell_ended_ns != 0 && now >= sc->mon_dwell_ended_ns &&
		    now + wait_ns - sc->mon_dwell_ended_ns <= QWZ_MON_ALIGN_MAXGAP_NS) {
			__atomic_store_n(&sc->mon_dwell_next_ns, now + wait_ns, __ATOMIC_RELAXED);
			sc->mon_stats.dwell_deferred++;
			return 0;
		}
		return 1;
	}
	ms = (int)(((uint64_t)delay_us + run_us) / 1000ULL);
	sc->mon_dwell_plan_ms = ms < QWZ_MON_ALIGN_MIN_MS ? QWZ_MON_ALIGN_MIN_MS : ms > limit ? limit : ms;
	if (++sc->mon_stats.dwell_aligned == 1)
		printf("qwz: mon: coex: dwell: first visit timed to a receiver's schedule (%d ms; debug.qwz.moncoexalign %d)\n",
		    sc->mon_dwell_plan_ms, qwz_moncoexalign);
	return 1;
}

/*
 * IV (idle visits), debug.qwz.nativeidlevisit (default 1, read live). Until now a coex cell on another channel
 * visited it for debug.qwz.moncoexdwell ms and rested debug.qwz.moncoexrest ms for as long as the cell ran,
 * queued data or not: at the 100/100 default the station gave up about half its air time and the driver sent a
 * WMI scan command every 200 ms even when nothing was waiting for the cell. That is what a long transfer on the
 * station pays for a Mac that merely keeps AirDrop visible.
 *
 * With no native data demand for QWZ_MON_IDLE_HOLD_NS the visits turn sparse: one QWZ_MON_IDLE_DWELL_MS visit
 * (an AWDL availability window, long enough for one sync frame at the 45 ms idle interval) after at least
 * QWZ_MON_IDLE_REST_NS on the station channel. Queued, resent or just-transferred data (qwz_mon_native_activity)
 * restores the configured profile and the aligned visits of qwz_mon_dwell_plan at once, and cuts a pending idle
 * rest short. Same-channel cells (qwz_mon_home_listen) are unaffected: they cost the station nothing.
 *
 * The sparse profile is for an AWDL instance with no peer at all. A peer that has our timing (qwz_mon_set_native_peers)
 * is also listening for us, and 64 ms out of every 940 -- 6% of the time, on a schedule that drifts against the peer's
 * 16-slot availability window -- is not enough to stay in its table: the iPhone drops the Mac, and AirDrop works one way
 * only, the Mac still seeing the iPhone it can receive from. Measured: at 0.2 data frames/s the iPhone listed nothing;
 * with the configured 100/100 profile the same link listed the Mac within seconds. So any peer at all holds IV off.
 */
#define QWZ_MON_IDLE_DWELL_MS	64
#define QWZ_MON_IDLE_REST_NS	940000000ULL
#define QWZ_MON_IDLE_HOLD_NS	1500000000ULL

static int
qwz_mon_idle_now(struct qwz_softc *sc, uint64_t now)
{
	const uint64_t last = __atomic_load_n(&sc->mon_native_activity_ns, __ATOMIC_ACQUIRE);

	if (qwz_nativeidlevisit <= 0)
		return 0;
	if (__atomic_load_n(&qwz_mon_native_peers, __ATOMIC_ACQUIRE) > 0)
		return 0;			/* IV: a peer holds our timing and is waiting for us */
	if (last == 0)
		return 1;			/* never any demand since the cell started */
	if (now < last)
		return 0;			/* a clock that went back: keep the full profile */
	return now - last >= QWZ_MON_IDLE_HOLD_NS;
}

/* Timer-safe (the AWDL radio timer, no gate): records native data demand and pulls the next visit forward. */
void
qwz_mon_native_activity(int active)
{
	struct qwz_softc *sc = qwz_mon_sc;
	uint64_t now;

	if (sc == NULL || !active || !sc->mon_active || !sc->mon_coex)
		return;
	now = getnsecuptime();
	__atomic_store_n(&sc->mon_native_activity_ns, now, __ATOMIC_RELEASE);
	if (!sc->mon_dwell_inflight && !sc->mon_dwell_submitting &&
	    __atomic_load_n(&sc->mon_dwell_next_ns, __ATOMIC_RELAXED) > now + 20000000ULL) {
		/* An idle rest is running; the visit this data needs must not wait it out. */
		__atomic_store_n(&sc->mon_dwell_next_ns, now, __ATOMIC_RELAXED);
		__atomic_fetch_add(&sc->mon_stats.dwell_wake, 1, __ATOMIC_RELAXED);
	}
}

static void
qwz_mon_reap(void *arg)
{
	struct qwz_softc *sc = (struct qwz_softc *)arg;
	uint64_t now;
	int home_listen;

	if (!sc->mon_active)
		return;

	now = getnsecuptime();
	/* W9 (qwz_scanfix.h): a station scan ended a moment ago beside a cell on the station's own channel: the task puts the cell back */
	if (qwz_scanfix_due(&sc->mon_scanfix, qwz_nativescanfix > 0 && qwz_mon_native_same_channel_up(sc),
	    sc->scan.state != ATH11K_SCAN_IDLE || QWZ_WCL_SCAN_REQ(&sc->sc_ic), now)) {
		__atomic_fetch_or(&sc->mon_coex_task_why, 16, __ATOMIC_ACQ_REL);
		task_add(systq, &sc->mon_coex_task);
	}
	home_listen = qwz_mon_home_listen(sc);
	if (sc->mon_coex && qwz_moncoexdwell > 0 &&
	    sc->scan.state == ATH11K_SCAN_IDLE && !QWZ_WCL_SCAN_REQ(&sc->sc_ic) &&
	    !sc->mon_dwell_submitting && sc->sc_ic.ic_bss != NULL && sc->sc_ic.ic_bss->ni_chan != NULL &&
	    (sc->sc_ic.ic_bss->ni_chan->ic_freq != sc->mon_freq || home_listen)) {
		/* F2e: the next visit to the cell's channel is due; the scan command is sent by the task (it may wait for a WMI credit) */
		if (sc->mon_dwell_inflight && now - sc->mon_dwell_sent_ns > 4000000000ULL) {
			sc->mon_dwell_inflight = 0;	/* no completion in 4 s: count it and go on */
			sc->mon_dwell_onchannel = 0;
			sc->mon_stats.dwell_lost++;
		}
		if (!sc->mon_dwell_inflight &&
		    now >= __atomic_load_n(&sc->mon_dwell_next_ns, __ATOMIC_RELAXED)) {
			int start = 0;

			if (home_listen) {
				/* Home listens also serve discovery when there is no queued data.
				 * Do not defer them to an individual receiver's channel schedule. */
				sc->mon_dwell_plan_ms = 0;
				start = 1;
			} else if (qwz_mon_idle_now(sc, now)) {	/* IV: nothing wants the cell */
				/* Sparse, short visits only; a pending idle rest is not put off
				 * any further, so qwz_mon_dwell_plan is not asked at all here. */
				sc->mon_dwell_plan_ms = 0;
				if (sc->mon_dwell_ended_ns == 0 || now < sc->mon_dwell_ended_ns ||
				    now - sc->mon_dwell_ended_ns >= QWZ_MON_IDLE_REST_NS) {
					sc->mon_dwell_plan_ms = QWZ_MON_IDLE_DWELL_MS;
					if (++sc->mon_stats.dwell_idle == 1)
						printf("qwz: mon: coex: dwell: no native data demand, sparse idle visits (%d ms after %llu ms on the station channel; debug.qwz.nativeidlevisit %d)\n",
						    QWZ_MON_IDLE_DWELL_MS, (unsigned long long)(QWZ_MON_IDLE_REST_NS / 1000000ULL), qwz_nativeidlevisit);
					start = 1;
				}
			} else
				start = qwz_mon_dwell_plan(sc, now);	/* AL */
			if (start) {
				sc->mon_dwell_inflight = 1;
				sc->mon_dwell_onchannel = 0;
				sc->mon_dwell_sent_ns = now;
				task_add(systq, &sc->mon_dwell_task);
			}
		}
	}
	{	/* K2c (C2), debug.qwz.monreap: every 100 ms free the capture TX slots whose frame is older than 3 s; this timer runs on the command-gate work loop, like the ring work above */
		static uint64_t reap_last_ns;

		if (qwz_monreap && now - reap_last_ns >= 100000000ULL) {
			reap_last_ns = now;
			qwz_mon_reap_stale(sc, now);
		}
	}
	if (now - sc->mon_stats.last_log > 5000000000ULL) {
		sc->mon_stats.last_log = now;
		printf("qwz: mon: ch %u: entries %u mpdus %u frames %u mgmt %u reo %u "
		    "reo_err %u wbm_err %u bufs %u badcookie %u nolink %u duplink %u "
		    "linkret_fail %u capdrop %u wmi_rx %u ring_mgmt %u\n",
		    sc->mon_chan, sc->mon_stats.entries, sc->mon_stats.mpdus,
		    sc->mon_stats.frames, sc->mon_stats.mgmt, sc->mon_stats.reo,
		    sc->mon_stats.reo_err, sc->mon_stats.wbm_err, sc->mon_stats.bufs,
		    sc->mon_stats.badcookie, sc->mon_stats.nolink, sc->mon_stats.duplink,
		    sc->mon_stats.linkret_fail, moncap_dropped, sc->mon_stats.wmi_mgmt_rx_events, sc->mon_stats.ring_mgmt_frames);
		if (sc->mon_coex) {
			const unsigned int eid = sc->wmi.wmi[sc->pdevs[0].pdev_id].eid;
			const struct qwz_htc_ep *ep = eid < ATH11K_HTC_EP_COUNT ? &sc->htc.endpoint[eid] : NULL;
			printf("qwz: mon: coex: counters st_mgmt %u cell_mgmt %u st_data %u cell_data %u drop %u; resv %d credits_left %d filter %d ring %d otherfreq %u\n",
			    sc->mon_stats.coex_st_mgmt, sc->mon_stats.coex_cell_mgmt, sc->mon_stats.coex_st_data, sc->mon_stats.coex_cell_data,
			    sc->mon_stats.coex_drop, ep ? qwz_mon_credit_reserve(sc, ep) : -1,
			    ep ? (int)ep->tx_credits : -1, qwz_moncoexfilter,
			    sc->mon_coex_swap_ring, sc->mon_stats.coex_awdl_otherfreq);	/* F2d: the swapped ring (-1 none) and the other-frequency count */
		}
		if (sc->mon_coex && sc->mon_stats.coex_scan_mgmt)
			printf("qwz: mon: native scan: beacons/probe responses handed %u rssi %d..%d dBm\n",
			    sc->mon_stats.coex_scan_mgmt, sc->mon_stats.coex_scan_rssi_min, sc->mon_stats.coex_scan_rssi_max);
		if (sc->mon_coex && (qwz_moncoexdwell > 0 || sc->mon_stats.dwell_start))	/* F2e */
			printf("qwz: mon: coex: dwell: asked %u onchan %u done %u fail %u lost %u; dwell %d ms rest %d ms; freq %u wrongfreq %u lastvisit %u ms ready %d; aligned %u deferred %u align %d; idle %u wake %u idlevisit %d peers %d\n", sc->mon_stats.dwell_start,
			    sc->mon_stats.dwell_onchan, sc->mon_stats.dwell_done, sc->mon_stats.dwell_fail, sc->mon_stats.dwell_lost, qwz_moncoexdwell, qwz_moncoexrest,
			    sc->mon_stats.dwell_lastfreq, sc->mon_stats.dwell_wrongfreq, sc->mon_stats.dwell_lastms, sc->mon_dwell_onchannel,
			    sc->mon_stats.dwell_aligned, sc->mon_stats.dwell_deferred, qwz_moncoexalign,
			    sc->mon_stats.dwell_idle, sc->mon_stats.dwell_wake, qwz_nativeidlevisit,
			    __atomic_load_n(&qwz_mon_native_peers, __ATOMIC_ACQUIRE));	/* AL, IV */
		if (sc->mon_coex)	/* K6 (K6-1): the WBM error ring tap, adjacent additive line */
			printf("qwz: mon: coex: wbm counters taken %u skipped %u badhdr %u wbm_err %u; moncoexwbm %d\n",
			    sc->mon_stats.coex_wbm_taken, sc->mon_stats.coex_wbm_skipped, sc->mon_stats.coex_wbm_badhdr, sc->mon_stats.wbm_err, qwz_moncoexwbm);
		qwz_mon_dp_poll(sc);	/* W5 probe: a data-path peer that is no longer wanted goes */
		if (qwz_celldata != 0 || sc->mon_dp_sub != 0)	/* W4 probe */
			printf("qwz: mon: data: celldata %d state %d peer %s; submitted %u (refused by the data path %u, left to the management path %u), completed %u, acknowledged %u, status [%u %u %u %u %u %u %u %u], last rate info 0x%x, age avg %u ms max %u ms, in flight %u; kept for another try %u, received from the peer %u, peers removed %u (%u of them for a busier device)\n",
			    qwz_celldata, sc->mon_dp_state, ether_sprintf(sc->mon_dp_addr), sc->mon_dp_sub, sc->mon_dp_suberr, sc->mon_dp_other,
			    sc->mon_dp_done, sc->mon_dp_acked, sc->mon_dp_status[0], sc->mon_dp_status[1], sc->mon_dp_status[2], sc->mon_dp_status[3],
			    sc->mon_dp_status[4], sc->mon_dp_status[5], sc->mon_dp_status[6], sc->mon_dp_status[7], sc->mon_dp_rate,
			    sc->mon_dp_done ? sc->mon_dp_agesum / sc->mon_dp_done : 0, sc->mon_dp_agemax, (unsigned)sc->sc_awdl_inflight,
			    sc->mon_dp_kept, sc->mon_dp_rx, sc->mon_dp_removed, sc->mon_dp_switched);
		if (sc->mon_stats.ufr_data_noack || sc->mon_stats.ufr_data_resent)	/* RS, RT (f2u): adjacent additive line */
			printf("qwz: mon: resend: data unacknowledged %u, sent again %u, given up %u, list full %u, waiting %u; nativeresend %d; rate %d Mbit/s (monrate %d)\n",
			    sc->mon_stats.ufr_data_noack, sc->mon_stats.ufr_data_resent, sc->mon_stats.ufr_data_gaveup, sc->mon_stats.ufr_data_rsfull,
			    sc->mon_rs_count, qwz_nativeresend, sc->mon_rate_applied, qwz_monrate);
		if (sc->mon_stats.ufr_sent || sc->mon_stats.ufr_full || sc->mon_stats.ufr_fail)
			printf("qwz: mon: utx: sent %u full %u fail %u; mgmt ok %u bad %u, data ok %u bad %u, ctrl ok %u bad %u; nocred %u qmax %u inflight %u; pending %d reaped %u livefull %u compl range %u nom %u sta %u; held_ms %u gate %u fmt %u fmtfail %u\n",
			    sc->mon_stats.ufr_sent, sc->mon_stats.ufr_full, sc->mon_stats.ufr_fail,
			    sc->mon_stats.ufr_mgmt_ok, sc->mon_stats.ufr_mgmt_bad,
			    sc->mon_stats.ufr_data_ok, sc->mon_stats.ufr_data_bad,
			    sc->mon_stats.ufr_ctrl_ok, sc->mon_stats.ufr_ctrl_bad,
			    sc->mon_stats.ufr_nocred, sc->mon_stats.ufr_qmax, sc->mon_stats.ufr_inflight,
			    (int)(sc->mon_stats.ufr_sent - (sc->mon_stats.ufr_mgmt_ok + sc->mon_stats.ufr_mgmt_bad + sc->mon_stats.ufr_data_ok +
			    sc->mon_stats.ufr_data_bad + sc->mon_stats.ufr_ctrl_ok + sc->mon_stats.ufr_ctrl_bad)),	/* K2c (C3): user frames sent minus all completions seen */
			    sc->mon_stats.ufr_reaped, sc->mon_stats.ufr_livefull, sc->mon_stats.ufr_compl_range,
			    sc->mon_stats.ufr_compl_nom, sc->mon_stats.ufr_compl_sta, qwz_mon_oldest_ms(sc, now), sc->mon_stats.ufr_gate,
			    sc->mon_stats.ufr_fmt, sc->mon_stats.ufr_fmtfail);
		if (sc->mon_stats.rx_psf || sc->mon_stats.tx_sent)
			printf("qwz: mon: tx: psf heard %u, sent %u fail %u, compl ok %u discard %u inspect %u noack %u other %u, last ack rssi %d, mode 0x%x\n",
			    sc->mon_stats.rx_psf, sc->mon_stats.tx_sent, sc->mon_stats.tx_fail,
			    sc->mon_stats.tx_ok, sc->mon_stats.tx_discard, sc->mon_stats.tx_inspect,
			    sc->mon_stats.tx_noack, sc->mon_stats.tx_other,
			    sc->mon_stats.last_ack_rssi, qwz_mon_tx_mode);
		{	/* K1 W2b: the one new line per 5 s; the latency windows restart here */
			uint32_t cp50, cp90, cmax, rp50, rp90, rmax;

			qwz_mon_lat_pct(sc->mon_lat.cl, sc->mon_lat.ncl, &cp50, &cp90, &cmax);
			qwz_mon_lat_pct(sc->mon_lat.cr, sc->mon_lat.ncr, &rp50, &rp90, &rmax);
			printf("qwz: mon: lat: rx %llu B/%u fr (total %llu B) tx %llu B/%u fr (total %llu B); reap reo %u/%u/%u/%u err0 %u; "
			    "compl us n %u lost %u p50 %u p90 %u max %u; credit us n %u lost %u p50 %u p90 %u max %u out %u\n",
			    (unsigned long long)(sc->mon_lat.rx_bytes - sc->mon_lat.rx_bytes_l), sc->mon_lat.rx_frames - sc->mon_lat.rx_frames_l,
			    (unsigned long long)sc->mon_lat.rx_bytes,
			    (unsigned long long)(sc->mon_lat.tx_bytes - sc->mon_lat.tx_bytes_l), sc->mon_lat.tx_frames - sc->mon_lat.tx_frames_l,
			    (unsigned long long)sc->mon_lat.tx_bytes,
			    sc->mon_lat.rxring[0] - sc->mon_lat.rxring_l[0], sc->mon_lat.rxring[1] - sc->mon_lat.rxring_l[1],
			    sc->mon_lat.rxring[2] - sc->mon_lat.rxring_l[2], sc->mon_lat.rxring[3] - sc->mon_lat.rxring_l[3],
			    sc->mon_lat.rxring[4] - sc->mon_lat.rxring_l[4],
			    sc->mon_lat.ncl, sc->mon_lat.cl_lost, cp50, cp90, cmax,
			    sc->mon_lat.ncr, sc->mon_lat.cr_lost, rp50, rp90, rmax, sc->mon_lat.cr_out);
			sc->mon_lat.rx_bytes_l = sc->mon_lat.rx_bytes;
			sc->mon_lat.tx_bytes_l = sc->mon_lat.tx_bytes;
			sc->mon_lat.rx_frames_l = sc->mon_lat.rx_frames;
			sc->mon_lat.tx_frames_l = sc->mon_lat.tx_frames;
			memcpy(sc->mon_lat.rxring_l, sc->mon_lat.rxring, sizeof(sc->mon_lat.rxring_l));
			sc->mon_lat.ncl = sc->mon_lat.cl_lost = 0;
			sc->mon_lat.ncr = sc->mon_lat.cr_lost = 0;
		}
	}
	timeout_add_msec(&sc->mon_cell_timer, 10);
}

/* ---- the monitor vdev ------------------------------------------------------ */

static int
qwz_mon_vdev_create(struct qwz_softc *sc)
{
	struct ieee80211com *ic = &sc->sc_ic;
	struct qwz_pdev *pdev = &sc->pdevs[0];
	struct qwz_vif *vif = &sc->sc_monvif;
	struct vdev_create_params params;
	int ret, bit, nss;

	if (sc->free_vdev_map == 0 || sc->mon_vdev_created)
		return EBUSY;
	bit = ffs(sc->free_vdev_map) - 1;

	memset(vif, 0, offsetof(struct qwz_vif, txmgmt));	/* the DMA maps persist */
	vif->vdev_id = bit;
	vif->vdev_type = (qwz_mon_flags & QWZ_MON_F_AP) ? WMI_VDEV_TYPE_AP : WMI_VDEV_TYPE_MONITOR;
	vif->vdev_subtype = WMI_VDEV_SUBTYPE_NONE;
	sc->mon_dp_state = 0;	/* W5 probe: a new cell vdev has no data-path peer */
	/* Derived from the card's own address, not the interface's: macOS
	 * gives the station a private (random) address when Wi-Fi comes on,
	 * and an AWDL address that changes between runs leaves phones with
	 * stale records. Locally administered (bit 1 of the first byte) so it
	 * differs from the station vdev's: two vdevs with one address left the
	 * station unable to associate after a cell session. iPhones use a
	 * local address for AWDL too. */
	IEEE80211_ADDR_COPY(vif->vdev_addr, sc->mac_addr);
	vif->vdev_addr[0] |= 0x02;
	if ((qwz_mon_flags & QWZ_MON_F_BSSID_MAC) && sc->mon_bssid_set)
		IEEE80211_ADDR_COPY(vif->vdev_addr, sc->mon_bssid);
	/*
	 * K5 (L1-C3): beside a running station the cell's address must differ from the station vdev's and from the interface address (two vdevs with one
	 * address left the station unable to associate, commit 884a7e8). Flip the low bits of the last octet, the local bit in the first octet stays.
	 * The daemon reads the address from debug.qwz.monmac after the start, so a changed address is harmless.
	 */
	if (QWZ_MON_COEX_ON(sc)) {
		uint8_t last = vif->vdev_addr[5];
		int k;

		for (k = 1; k < 4 && (IEEE80211_ADDR_EQ(vif->vdev_addr, sc->sc_vif.vdev_addr) || IEEE80211_ADDR_EQ(vif->vdev_addr, ic->ic_myaddr)); k++) {
			vif->vdev_addr[5] = last ^ (uint8_t)k;
			if (k == 1)
				printf("qwz: mon: coex: cell MAC adjusted\n");
		}
	}
	ret = qwz_mon_native_identity(sc);
	if (ret) {
		printf("qwz: mon: native listener identity refused: %d\n", ret);
		return ret;
	}
	if (__atomic_load_n(&qwz_mon_native_rx, __ATOMIC_ACQUIRE) != NULL)
		printf("qwz: mon: native listener f2h: MAC matches awdl0, BSSID 00:25:00:ff:94:73\n");

	memset(&params, 0, sizeof(params));
	ret = qwz_mac_setup_vdev_create_params(sc, vif, pdev, &params);
	if (ret)
		return ret;
	ret = qwz_wmi_vdev_create(sc, vif->vdev_addr, &params);
	if (ret) {
		printf("qwz: mon: vdev %d create failed: %d\n", bit, ret);
		return ret;
	}
	sc->mon_vdev_created = 1;
	sc->num_created_vdevs++;
	sc->allocated_vdev_map |= 1U << bit;
	sc->free_vdev_map &= ~(1U << bit);
	printf("qwz: mon: vdev %d created, type %s, mac %s\n", bit,
	    vif->vdev_type == WMI_VDEV_TYPE_AP ? "AP" : "MONITOR", ether_sprintf(vif->vdev_addr));

	ret = qwz_mac_op_update_vif_offload(sc, pdev, vif);
	if (ret)
		return ret;
	nss = qwz_get_num_chains(sc->cfg_tx_chainmask) ? : 1;
	if (QWZ_MON_COEX_ON(sc) && qwz_moncoexnss == 1)	/* K5 (L1-C3): optional, no Linux precedent */
		nss = 1;
	ret = qwz_wmi_vdev_set_param_cmd(sc, vif->vdev_id, pdev->pdev_id,
	    WMI_VDEV_PARAM_NSS, nss);
	if (ret)
		printf("qwz: mon: vdev %d nss failed: %d\n", bit, ret);

	/*
	 * Linux creates an AP vdev's own peer right after the vdev (its
	 * management frames go out through that entry); without it the
	 * firmware completes our transmits with DISCARD. Goes through the
	 * port's peer list so the map/unmap events find it.
	 */
	sc->mon_self_peer = 0;
	if (vif->vdev_type == WMI_VDEV_TYPE_AP && !(qwz_mon_flags & QWZ_MON_F_NO_SELF_PEER)) {
		struct peer_create_params pp;
		struct qwz_node dummy;

		memset(&pp, 0, sizeof(pp));
		memset(&dummy, 0, sizeof(dummy));
		pp.peer_addr = vif->vdev_addr;
		pp.peer_type = WMI_PEER_TYPE_DEFAULT;
		pp.vdev_id = vif->vdev_id;
		ret = qwz_peer_create(sc, vif, pdev->pdev_id, &dummy.ni, &pp);
		printf("qwz: mon: self peer %s on vdev %d: %d\n",
		    ether_sprintf(vif->vdev_addr), bit, ret);
		sc->mon_self_peer = (ret == 0);
	}
	return 0;
}

/*
 * The smallest beacon an AP vdev can carry: hidden SSID, basic rates, DS
 * parameter, an empty TIM (the firmware fills the timestamp and TIM). Sent
 * with WMI_BCN_TMPL as Linux ath11k_wmi_bcn_tmpl() does.
 */
static int
qwz_mon_bcn_tmpl(struct qwz_softc *sc, int chan)
{
	struct qwz_vif *vif = &sc->sc_monvif;
	struct qwz_pdev_wmi *wmi = &sc->wmi.wmi[0];
	struct wmi_bcn_tmpl_cmd *cmd;
	struct wmi_bcn_prb_info *info;
	struct wmi_tlv *tlv;
	struct mbuf *m;
	uint8_t bcn[96], *p = bcn;
	uint32_t blen, aligned, tim_off;
	int len, ret;

	memset(bcn, 0, sizeof(bcn));
	p[0] = 0x80;					/* beacon */
	memset(p + 4, 0xff, 6);				/* addr1 */
	memcpy(p + 10, vif->vdev_addr, 6);		/* addr2 */
	memcpy(p + 16, sc->mon_bssid_set ? sc->mon_bssid : vif->vdev_addr, 6);	/* addr3 */
	p += 24;
	p += 8;						/* timestamp: firmware */
	p[0] = 100; p[1] = 0; p += 2;			/* beacon interval, TU */
	p[0] = 0x01; p[1] = 0x00; p += 2;		/* capability: ESS */
	*p++ = 0; *p++ = 0;				/* SSID, hidden */
	*p++ = 1; *p++ = 8;				/* supported rates */
	memcpy(p, "\x82\x84\x8b\x96\x0c\x12\x18\x24", 8); p += 8;
	*p++ = 3; *p++ = 1; *p++ = (uint8_t)chan;	/* DS parameter set */
	tim_off = (uint32_t)(p - bcn);
	*p++ = 5; *p++ = 4; *p++ = 0; *p++ = 1; *p++ = 0; *p++ = 0;	/* TIM */
	blen = (uint32_t)(p - bcn);
	aligned = roundup(blen, 4);

	len = sizeof(*cmd) + sizeof(*info) + TLV_HDR_SIZE + aligned;
	m = qwz_wmi_alloc_mbuf(len);
	if (m == NULL)
		return ENOMEM;
	cmd = (struct wmi_bcn_tmpl_cmd *)(mtod(m, uint8_t *) +
	    sizeof(struct ath11k_htc_hdr) + sizeof(struct wmi_cmd_hdr));
	cmd->tlv_header = FIELD_PREP(WMI_TLV_TAG, WMI_TAG_BCN_TMPL_CMD) |
	    FIELD_PREP(WMI_TLV_LEN, sizeof(*cmd) - TLV_HDR_SIZE);
	cmd->vdev_id = vif->vdev_id;
	cmd->tim_ie_offset = tim_off;
	cmd->buf_len = blen;
	info = (struct wmi_bcn_prb_info *)((uint8_t *)cmd + sizeof(*cmd));
	info->tlv_header = FIELD_PREP(WMI_TLV_TAG, WMI_TAG_BCN_PRB_INFO) |
	    FIELD_PREP(WMI_TLV_LEN, sizeof(*info) - TLV_HDR_SIZE);
	tlv = (struct wmi_tlv *)((uint8_t *)info + sizeof(*info));
	tlv->header = FIELD_PREP(WMI_TLV_TAG, WMI_TAG_ARRAY_BYTE) |
	    FIELD_PREP(WMI_TLV_LEN, aligned);
	memcpy(tlv->value, bcn, blen);
	ret = qwz_wmi_cmd_send(wmi, m, WMI_BCN_TMPL_CMDID);
	if (ret && ret != ENOMEM && ret != EFBIG)
		m_freem(m);
	printf("qwz: mon: beacon template (%u bytes) for vdev %u: %d\n", blen, vif->vdev_id, ret);
	return ret;
}

/* A firmware peer for the peer we talk to, bypassing the port's single-peer list. */
static void
qwz_mon_sender_peer(struct qwz_softc *sc, const uint8_t *addr, int add)
{
	struct peer_create_params pp;
	int ret;

	if (add) {
		if (sc->mon_sender_peer)
			return;
		memset(&pp, 0, sizeof(pp));
		pp.peer_addr = (uint8_t *)addr;
		pp.peer_type = WMI_PEER_TYPE_DEFAULT;
		pp.vdev_id = sc->sc_monvif.vdev_id;
		ret = qwz_wmi_send_peer_create_cmd(sc, sc->pdevs[0].pdev_id, &pp);
		if (ret == 0) {
			sc->mon_sender_peer = 1;
			memcpy(sc->mon_sender_addr, addr, 6);
		}
		printf("qwz: mon: raw peer %s on vdev %u: %d\n", ether_sprintf((u_char *)addr),
		    sc->sc_monvif.vdev_id, ret);
	} else if (sc->mon_sender_peer) {
		ret = qwz_wmi_send_peer_delete_cmd(sc, sc->mon_sender_addr,
		    sc->sc_monvif.vdev_id, sc->pdevs[0].pdev_id);
		printf("qwz: mon: raw peer %s deleted: %d\n", ether_sprintf(sc->mon_sender_addr), ret);
		sc->mon_sender_peer = 0;
	}
}

/*
 * K1 (W3), debug.qwz.monparams: right after the cell vdev is up. 1: MGMT_RATE OFDM 12 Mbit/s (the rate code of qwz_awdl_vdev_params, lane M's listen vdev);
 * 2: also WMI_PDEV_PARAM_MGMT_RETRY_LIMIT 3 and WMI_VDEV_PARAM_NON_AGG_SW_RETRY_TH 4. Each set logs one "qwz: mon: params:" line; a failure logs and
 * continues, the cell start is never aborted. The firmware restarts after every cell (mon_fw_dirty), so nothing leaks into the station.
 */
/*
 * RT (f2u), debug.qwz.monrate: the cell vdev's WMI_VDEV_PARAM_MGMT_RATE in Mbit/s. Every frame of the cell leaves through the management path, so this is
 * the rate of the AirDrop data frames too; the firmware's own is 6 Mbit/s on 5 GHz. The same vdev parameter Linux ath11k sets from the basic rates
 * (ath11k_recalculate_mgmt_rate), an OFDM rate code as qwz_mon_cell_params below; not the per-frame tx_params block (monfmt, nativefmt). Returns the
 * hardware rate index, -1 for a value that is no OFDM rate.
 */
static int
qwz_mon_rate_index(int mbit)
{
	switch (mbit) {
	case 6: return ATH11K_HW_RATE_OFDM_6M;
	case 9: return ATH11K_HW_RATE_OFDM_9M;
	case 12: return ATH11K_HW_RATE_OFDM_12M;
	case 18: return ATH11K_HW_RATE_OFDM_18M;
	case 24: return ATH11K_HW_RATE_OFDM_24M;
	case 36: return ATH11K_HW_RATE_OFDM_36M;
	case 48: return ATH11K_HW_RATE_OFDM_48M;
	case 54: return ATH11K_HW_RATE_OFDM_54M;
	default: return -1;
	}
}

/*
 * Gives the cell vdev the rate debug.qwz.monrate asks for, once per value: after the vdev is up and, for a value changed while the cell runs, from the
 * visit task (both may sleep in the gate). 0 leaves a fresh cell alone and takes a cell that was given a rate back to 6 Mbit/s, on 5 GHz only. One
 * "qwz: mon: rate:" line per attempt; a failure logs and is not repeated until the value changes.
 */
static void
qwz_mon_cell_rate(struct qwz_softc *sc)
{
	struct qwz_vif *vif = &sc->sc_monvif;
	const int want = qwz_monrate, had = sc->mon_rate_applied;
	int mbit = want, idx, ret;

	sc->mon_rate_applied = want;
	if (want == 0) {
		if (had <= 0 || sc->mon_chan <= 14)
			return;
		mbit = 6;
	}
	idx = qwz_mon_rate_index(mbit);
	if (idx < 0) {
		printf("qwz: mon: rate: debug.qwz.monrate %d is no OFDM rate (6, 9, 12, 18, 24, 36, 48, 54); the cell keeps its rate\n", want);
		return;
	}
	if (!vif->is_up || qwz_mon_fw_unavail(sc)) {	/* not mon_active: the cell's start calls this before it sets that */
		printf("qwz: mon: rate: skipped, the cell vdev or the firmware is unavailable (monrate %d)\n", want);
		return;
	}
	ret = qwz_wmi_vdev_set_param_cmd(sc, vif->vdev_id, sc->pdevs[0].pdev_id, WMI_VDEV_PARAM_MGMT_RATE,
	    ATH11K_HW_RATE_CODE(idx, 0, WMI_RATE_PREAMBLE_OFDM));
	printf("qwz: mon: rate: vdev %u MGMT_RATE 0x%08x (OFDM %d Mbit/s, debug.qwz.monrate %d): %d\n", vif->vdev_id,
	    (unsigned)ATH11K_HW_RATE_CODE(idx, 0, WMI_RATE_PREAMBLE_OFDM), mbit, want, ret);
}

static void
qwz_mon_cell_params(struct qwz_softc *sc)
{
	struct qwz_vif *vif = &sc->sc_monvif;
	uint8_t pdev_id = sc->pdevs[0].pdev_id;
	uint32_t rate = ATH11K_HW_RATE_CODE(ATH11K_HW_RATE_OFDM_12M, 0, WMI_RATE_PREAMBLE_OFDM);
	int mode = qwz_monparams, ret;

	if (mode <= 0) {
		qwz_mon_cell_rate(sc);	/* RT (f2u): debug.qwz.monrate; monparams above 0 keeps its own fixed 12 Mbit/s below */
		return;
	}
	sc->mon_rate_applied = qwz_monrate;	/* RT: monparams owns the rate until monrate changes */
	if (qwz_mon_fw_unavail(sc)) {
		printf("qwz: mon: params: skipped, firmware unavailable (monparams %d)\n", mode);
		return;
	}
	ret = qwz_wmi_vdev_set_param_cmd(sc, vif->vdev_id, pdev_id, WMI_VDEV_PARAM_MGMT_RATE, rate);
	printf("qwz: mon: params: vdev %u MGMT_RATE 0x%08x (OFDM 12 Mbit/s): %d\n", vif->vdev_id, (unsigned)rate, ret);
	if (mode < 2)
		return;
	if (qwz_mon_fw_unavail(sc)) {
		printf("qwz: mon: params: skipped the rest, firmware unavailable\n");
		return;
	}
	ret = qwz_wmi_pdev_set_param(sc, WMI_PDEV_PARAM_MGMT_RETRY_LIMIT, 3, pdev_id);
	printf("qwz: mon: params: pdev %u MGMT_RETRY_LIMIT 3: %d\n", pdev_id, ret);
	if (qwz_mon_fw_unavail(sc)) {
		printf("qwz: mon: params: skipped NON_AGG_SW_RETRY_TH, firmware unavailable\n");
		return;
	}
	ret = qwz_wmi_vdev_set_param_cmd(sc, vif->vdev_id, pdev_id, WMI_VDEV_PARAM_NON_AGG_SW_RETRY_TH, 4);
	printf("qwz: mon: params: vdev %u NON_AGG_SW_RETRY_TH 4: %d\n", vif->vdev_id, ret);
}

/* W9: `restart` 1 sends the same request as a vdev restart to a cell that is started and up (qwz_mon_scanfix_run, level 3); 0 is the start of a new cell, as before. */
static int
qwz_mon_vdev_wait(struct qwz_softc *sc, int error)
{
	while (error == 0 && sc->mon_vdev_wait != QWZ_MON_VDEV_IDLE &&
	    !sc->mon_vdev_done && !QWZ_CRASHED(sc))
		error = tsleep_nsec(&sc->mon_vdev_done, 0, "qwzmonvdev", SEC_TO_NSEC(1));
	if (error == 0)
		error = sc->mon_vdev_done ? sc->mon_vdev_error : ESHUTDOWN;
	sc->mon_vdev_wait = QWZ_MON_VDEV_IDLE;
	return error;
}

static int
qwz_mon_vdev_start(struct qwz_softc *sc, int chan, uint32_t freq, int restart)
{
	struct ieee80211com *ic = &sc->sc_ic;
	struct qwz_pdev *pdev = &sc->pdevs[0];
	struct qwz_vif *vif = &sc->sc_monvif;
	struct wmi_vdev_start_req_arg arg;
	int ret;

	memset(&arg, 0, sizeof(arg));
	arg.vdev_id = vif->vdev_id;
	arg.channel.freq = freq;
	arg.channel.band_center_freq1 = freq;
	arg.channel.band_center_freq2 = freq;
	arg.channel.allow_ht = true;
	arg.channel.mode = chan <= 14 ? MODE_11NG_HT20 : MODE_11NA_HT20;
	arg.channel.passive = chan >= 52 && chan <= 144;	/* DFS: never transmit */
	arg.channel.min_power = 0;
	arg.channel.max_power = 20;
	arg.channel.max_reg_power = 20;
	arg.channel.max_antenna_gain = 0;
	arg.pref_tx_streams = sc->num_tx_chains;
	arg.pref_rx_streams = sc->num_rx_chains;
	if (vif->vdev_type == WMI_VDEV_TYPE_AP) {
		static uint8_t ssid[] = "qwzmon";
		arg.ssid = ssid;
		arg.ssid_len = 6;
		arg.hidden_ssid = true;
		arg.bcn_intval = 100;
		arg.dtim_period = 1;
	}
	/*
	 * K5 (L1-C4): beside the running station the firmware should see ONE chandef for both vdevs, as under Linux (one channel context). Mode 0 asks the
	 * station's own routine for freq, centre frequency and phy mode (VHT80 / HE80 on 149), mode 1 keeps the HT20-on-the-primary block above. passive:
	 * moncoexpassive 1 copies the station vdev's rule (qwz_mac_vdev_start_restart: passive from channel 52 up), 0 keeps the K4 cell's. The beacon
	 * interval is the station's BSS (Linux wants the two to match). No beacon template (QWZ_MON_F_BEACON stays the fallback if vdev-up is refused).
	 */
	if (QWZ_MON_COEX_ON(sc) && ic->ic_bss != NULL && ic->ic_bss->ni_chan != NULL) {
		struct ieee80211_node *bn = ic->ic_bss;
		const int mcc = qwz_moncoexmcc != 0 && ieee80211_chan2ieee(ic, bn->ni_chan) != chan;	/* F2-2: another channel: the HT20 block above, never the station's chandef */

		if (qwz_moncoexmode == 0 && !mcc) {
			qwz_mac_vdev_chan_args(sc, bn, &arg);
			arg.channel.min_power = 0;
			arg.channel.max_power = 20;
			arg.channel.max_reg_power = 20;
			arg.channel.max_antenna_gain = 0;
			if (vif->vdev_type == WMI_VDEV_TYPE_AP) {
				arg.bcn_intval = bn->ni_intval ? bn->ni_intval : 100;
				arg.dtim_period = 1;
			}
		}
		if (qwz_moncoexpassive != 0)
			arg.channel.passive = ieee80211_chan2ieee(ic, bn->ni_chan) >= 52;
		printf("qwz: mon: coex: cell vdev %u start freq %u cfreq1 %u mode %u passive %u bcn_intval %u\n", vif->vdev_id,
		    (unsigned int)arg.channel.freq, (unsigned int)arg.channel.band_center_freq1, (unsigned int)arg.channel.mode,
		    (unsigned int)arg.channel.passive, (unsigned int)arg.bcn_intval);
	}

	sc->mon_vdev_wait = QWZ_MON_VDEV_START;
	sc->mon_vdev_done = 0;
	ret = qwz_wmi_vdev_start(sc, &arg, pdev->pdev_id, restart);
	ret = qwz_mon_vdev_wait(sc, ret);
	if (ret) {
		printf("qwz: mon: vdev %d %s failed: %d\n", vif->vdev_id,
		    restart ? "restart" : "start", ret);
		return ret;
	}
	if (!restart)
		sc->num_started_vdevs++;
	vif->is_started = 1;
	vif->chan_mode = arg.channel.mode;
	vif->chan_cfreq1 = freq;
	if (QWZ_MON_COEX_ON(sc))	/* K5 (L1-C4): the centre frequency actually sent (the primary only in mode 1) */
		vif->chan_cfreq1 = arg.channel.band_center_freq1;

	if (vif->vdev_type == WMI_VDEV_TYPE_AP && (qwz_mon_flags & QWZ_MON_F_BEACON))
		qwz_mon_bcn_tmpl(sc, chan);

	{
		const uint8_t *bssid = sc->mon_bssid_set ? sc->mon_bssid : vif->vdev_addr;

		ret = qwz_wmi_vdev_up(sc, vif->vdev_id, pdev->pdev_id, 0, bssid, NULL, 0, 0);
		if (ret) {
			printf("qwz: mon: vdev %d up failed: %d\n", vif->vdev_id, ret);
			return ret;
		}
		vif->is_up = 1;
		printf("qwz: mon: vdev %d up on channel %d (%u MHz), bssid %s\n", vif->vdev_id,
		    chan, freq, ether_sprintf((u_char *)bssid));
	}
	qwz_mon_cell_params(sc);	/* K1 (W3): debug.qwz.monparams, 0 = nothing */
	return 0;
}

/* Returns 1 when the firmware stopped answering (WMI timeouts). */
static int
qwz_mon_vdev_teardown(struct qwz_softc *sc)
{
	struct qwz_pdev *pdev = &sc->pdevs[0];
	struct qwz_vif *vif = &sc->sc_monvif;
	int ret, wedged = 0;

	qwz_mon_sender_peer(sc, NULL, 0);
	qwz_mon_dp_teardown(sc);	/* W4 probe */

	if (vif->is_up) {
		ret = qwz_wmi_vdev_down(sc, vif->vdev_id, pdev->pdev_id);
		if (ret)
			printf("qwz: mon: vdev %d down failed: %d\n", vif->vdev_id, ret);
		if (QWZ_MON_FW_SILENT(ret))
			wedged = 1;
		vif->is_up = 0;
	}
	if (vif->is_started) {
		sc->mon_vdev_wait = QWZ_MON_VDEV_STOP;
		sc->mon_vdev_done = 0;
		ret = qwz_wmi_vdev_stop(sc, vif->vdev_id, pdev->pdev_id);
		ret = qwz_mon_vdev_wait(sc, ret);
		if (ret)
			printf("qwz: mon: vdev %d stop failed: %d\n", vif->vdev_id, ret);
		if (QWZ_MON_FW_SILENT(ret))
			wedged = 1;
		vif->is_started = 0;
		if (sc->num_started_vdevs > 0)
			sc->num_started_vdevs--;
	}
	if (sc->mon_self_peer) {
		struct ath11k_peer *peer = qwz_peer_find_by_addr(sc, vif->vdev_addr);

		if (peer != NULL) {
			ret = qwz_peer_delete(sc, vif->vdev_id, pdev->pdev_id, peer);
			printf("qwz: mon: self peer deleted: %d\n", ret);
		}
		sc->mon_self_peer = 0;
	}
	if (sc->mon_vdev_created) {
		ret = qwz_mac_vdev_delete_wait(sc, vif);
		if (ret)
			printf("qwz: mon: vdev %d delete failed: %d\n", vif->vdev_id, ret);
		else {
			sc->mon_vdev_created = 0;
			qwz_mon_txq_purge(sc);
			printf("qwz: mon: vdev %d deleted\n", vif->vdev_id);
		}
		if (QWZ_MON_FW_SILENT(ret))
			wedged = 1;
	}
	return wedged;
}

/*
 * merge glue (D3): the capture cell's firmware stopped answering. With the engine armed (recover and m0 both on) the engine owns the restart:
 * declare DEAD (the waiters wake, the engine tears down and brings the firmware back) and end the cell host-only. In legacy mode (recover=0 or
 * m0=0) upstream's inline firmware restart stays.
 */
static void
qwz_mon_fw_wedged(struct qwz_softc *sc, const char *why)
{
	if (sc->mon_driver_stopping)
		return;
	if (qwz_dead_armed()) {
		/*
		 * fix F6: one cell wedge is not the two-timeouts-in-30-s verdict of qwz_note_wait_timeout, so debug.qwz.silent decides as it does there:
		 * DEAD only when the switch is at its declaring level (2); otherwise the cell ends host-only and the next qwz_init restarts the firmware
		 * (mon_fw_dirty, which qwz_init_impl tests apart from mon_active, so it is reachable with no cell). silent=0 stays quiet.
		 */
		if (qwz_silent >= 2) {
			qwz_declare_dead(sc, QWZ_DEAD_SILENT, why);
			qwz_mon_epoch_reset(sc);
		} else {
			if (qwz_silent != 0)
				printf("qwz: mon: would declare DEAD (%s): cell ended host-only\n", why);
			qwz_mon_epoch_reset(sc);
			sc->mon_fw_dirty = 1;	/* after the reset, which clears it */
		}
	} else if (sc->fw_initialized)
		qwz_core_deinit(sc);
}

/* The caller holds ioctl_rwl. Native AWDL starts alongside the station. */
static int
qwz_mon_start(struct qwz_softc *sc, int chan)
{
	struct ifnet *ifp = &sc->sc_ic.ic_if;
	uint32_t freq = qwz_mon_chan_freq(chan);
	int ret;
	int coex = 0;			/* K5 (L1-C2): this start runs beside the associated station (debug.qwz.moncoex) */

	if (freq == 0)
		return EINVAL;
	if (!sc->attached)
		return ENXIO;
	if (!sc->fw_initialized) {
		printf("qwz: mon: refused: the firmware is down (turn Wi-Fi on first)\n");
		return ENXIO;
	}
	if (QWZ_CRASHED(sc) || __atomic_load_n(&qwz_pm_pending, __ATOMIC_ACQUIRE) != 0) {	/* merge glue (D6) */
		printf("qwz: mon: refused: the firmware is crashed or DEAD, or a sleep/stop is pending\n");
		return EBUSY;
	}
	if (sc->mon_active)
		return EALREADY;
	/*
	 * merge glue (C): the completion demux tells a capture completion from a BSS one only by slot occupancy in the shared desc_id space 0..63, so
	 * none of our own management lanes may be in flight while a cell runs.
	 */
	if (qwz_awdl_vdev_busy(sc) != 0) {
		printf("qwz: mon: refused: lane M's AWDL listen vdev or test lane is up (debug.qwz.awdltest=7 first)\n");
		return EBUSY;
	}
	if (sc->sc_awdltest_txmask != 0 || sc->sc_awdl_pmask != 0) {
		printf("qwz: mon: refused: AWDL management frames are still in flight (txmask 0x%x pmask 0x%x)\n",
		    sc->sc_awdltest_txmask, sc->sc_awdl_pmask);
		return EBUSY;
	}
	if (sc->mon_vdev_created || sc->free_vdev_map == 0)
		return EBUSY;
	if (mon_mgmt_buf == NULL || moncap_ring == NULL || moncap_lock == NULL ||
	    !qwz_mon_have_maps(sc))
		return ENOMEM;
	/*
	 * K5 (L1-C2): debug.qwz.moncoex 1 and a station that is up: the cell starts BESIDE the associated station, on its own channel (6, 44 or 149), and
	 * the station is never stopped. Every refusal here is EBUSY and changes nothing. No station running at all (IFF_RUNNING clear) falls through to the
	 * cell-alone path below, unchanged. moncoex 0: this block is skipped and the code below is K4's.
	 */
	if (qwz_moncoex != 0 && (ifp->if_flags & IFF_RUNNING)) {
		struct ieee80211com *cic = &sc->sc_ic;
		int stachan, ci;

		if (cic->ic_state != IEEE80211_S_RUN || !sc->sc_vif.is_up || !sc->sc_vif.is_started || cic->ic_bss == NULL || cic->ic_bss->ni_chan == NULL) {
			printf("qwz: mon: coex: refused: the station is not associated (state %d, up %d, started %d)\n",
			    (int)cic->ic_state, sc->sc_vif.is_up, sc->sc_vif.is_started);
			return EBUSY;
		}
		stachan = ieee80211_chan2ieee(cic, cic->ic_bss->ni_chan);
		/* F2g: on the station's OWN channel any non-DFS channel is allowed (36 to 48, 149 to 165, 1 to 13): the same-channel cell needs no second channel from the firmware. Another channel stays 6, 44 or 149. */
		if ((stachan != chan && !qwz_moncoexmcc) || (stachan != chan && !(chan == 6 || chan == 44 || chan == 149)) || (chan >= 52 && chan <= 144) || chan < 1 || chan > 165) {
			printf("qwz: mon: coex: refused: the station is on channel %d, the cell asked for %d (the cell runs only on the station's channel, 6, 44 or 149, never 52 to 144; debug.qwz.moncoexmcc=1 allows another channel)\n",
			    stachan, chan);
			return EBUSY;
		}
		if (stachan != chan)	/* F2-2: two channels, the firmware's scheduler shares the radio (as STA+AP on Android) */
			printf("qwz: mon: coex: mcc: the station stays on channel %d, the cell starts on %d (HT20)\n", stachan, chan);
		if (qwz_mon_flags & QWZ_MON_F_DELETE_STA) {
			printf("qwz: mon: coex: refused: monflags has DELETE_STA, which deletes the station vdev (clear 0x20 first)\n");
			return EBUSY;
		}
		if (sc->mon_coex_setup || sc->ns_nstate != cic->ic_state) {
			printf("qwz: mon: coex: refused: a state change is in flight (ns %d, state %d, setup %d)\n",
			    (int)sc->ns_nstate, (int)cic->ic_state, sc->mon_coex_setup);
			return EBUSY;
		}
		sc->mon_coex_setup = 1;		/* qwz_newstate_task waits on this for at most 2 s */
		coex = 1;
		sc->mon_coex_base_vdevs = sc->num_started_vdevs;
		sc->mon_coex_base_peers = sc->num_peers;
		sc->mon_coex_swapped = 0;
		sc->mon_coex_probe = 0;		/* K5 (L1-C14): a new cell ends any watch of the previous one */
		IEEE80211_ADDR_COPY(sc->mon_coex_sta_addr, cic->ic_myaddr);
		/* the station's management ring must be empty: up to 100 ms in 10 ms steps, asleep with the gate released (a bounded delay where sleeping is refused) */
		for (ci = 0; ci < 10 && sc->sc_vif.txmgmt.queued != 0; ci++) {
			if (tsleep_delay_nsec(&sc->mon_active, 0, "qwzcoexq", MSEC_TO_NSEC(10)) == EDEADLK)
				delay(10000);
		}
		if (!sc->fw_initialized || QWZ_CRASHED(sc) || __atomic_load_n(&qwz_pm_pending, __ATOMIC_ACQUIRE) != 0 ||
		    !(ifp->if_flags & IFF_RUNNING) || cic->ic_state != IEEE80211_S_RUN || !sc->sc_vif.is_up) {
			printf("qwz: mon: coex: refused: the station or the firmware changed state while the cell waited\n");
			QWZ_MON_COEX_SETUP_END(sc);
			return EBUSY;
		}
		if (sc->sc_vif.txmgmt.queued != 0) {
			printf("qwz: mon: coex: refused: station management frames are still queued (%d)\n", sc->sc_vif.txmgmt.queued);
			QWZ_MON_COEX_SETUP_END(sc);
			return EBUSY;
		}
		if (sc->num_started_vdevs > sc->mon_coex_base_vdevs || sc->num_peers > sc->mon_coex_base_peers) {
			printf("qwz: mon: coex: refused: a vdev or peer appeared during the admission (vdevs %d > %d or peers %d > %d)\n",
			    sc->num_started_vdevs, sc->mon_coex_base_vdevs, sc->num_peers, sc->mon_coex_base_peers);
			QWZ_MON_COEX_SETUP_END(sc);
			return EBUSY;
		}
		goto k5_coex_guards_done;	/* skips the stop-in-place block and the two cell-alone guards below */
	}
	/* WCN6855's station stop powers down the firmware. */
	if (ifp->if_flags & IFF_RUNNING)
		return EBUSY;
	if (sc->sc_vif.txmgmt.queued != 0) {
		printf("qwz: mon: refused: station management frames are still queued (%d)\n", sc->sc_vif.txmgmt.queued);
		return EBUSY;
	}
	if (sc->num_started_vdevs > 0 || !TAILQ_EMPTY(&sc->peers)) {
		printf("qwz: mon: refused: a vdev is still started or peers remain\n");
		return EBUSY;
	}
k5_coex_guards_done:	/* K5 (L1-C2) */
	memset(&sc->mon_stats, 0, sizeof(sc->mon_stats));
	sc->mon_scanfix.due_ns = 0;	/* W9: a cell that starts now needs no repair for a scan that ended before it */
	qwz_mon_rs_flush(sc);	/* RS (f2u): nothing waits from an earlier cell */
	sc->mon_busy_win_ns = sc->mon_busy_until_ns = 0;	/* SD (f2v) */
	sc->mon_busy_cur = 0;
	sc->mon_rate_applied = -1;	/* RT (f2u) */
	sc->mon_stats.ufr_inflight = 0;	/* K2b (W1b): no user frame is in flight in a new cell */
	memset(sc->mon_tx_kind, 0, sizeof(sc->mon_tx_kind));	/* K2b (W1b): no stale per-slot kind from the previous cell may count against the cap */
	memset(&sc->mon_lat, 0, sizeof(sc->mon_lat));	/* K1 W2b */

	sc->mon_chan = chan;
	sc->mon_freq = freq;
	sc->mon_bssid_set = qwz_mon_parse_mac(qwz_mon_bssid_str, sc->mon_bssid);
	if (qwz_mon_bssid_str[0] != 0 && !sc->mon_bssid_set)
		printf("qwz: mon: monbssid '%s' is not xx:xx:xx:xx:xx:xx; ignored\n", qwz_mon_bssid_str);
	printf("qwz: mon: starting on channel %d, flags 0x%x\n", chan, qwz_mon_flags);

	if ((qwz_mon_flags & QWZ_MON_F_DELETE_STA) && sc->num_created_vdevs > 0 &&
	    (sc->allocated_vdev_map & (1U << sc->sc_vif.vdev_id))) {
		/* qwz_init() recreates it on the next interface-up (num_created_vdevs == 0). */
		ret = qwz_mac_vdev_delete_wait(sc, &sc->sc_vif);
		printf("qwz: mon: station vdev %u deleted for the capture: %d\n",
		    sc->sc_vif.vdev_id, ret);
		if (ret)
			return ret;
	}

	ret = qwz_mon_vdev_create(sc);
	if (ret)
		goto fail;
	ret = qwz_mon_vdev_start(sc, chan, freq, 0);
	if (ret)
		goto fail;
	if (coex) {
		sc->mon_coex_swap_ring = -1;
		sc->mon_dwell_inflight = 0;	/* F2e */
		sc->mon_dwell_onchannel = 0;
		sc->mon_dwell_arrived_ns = 0;
		__atomic_store_n(&sc->mon_dwell_next_ns, 0, __ATOMIC_RELAXED);
		sc->mon_dwell_ended_ns = 0;	/* AL */
		sc->mon_dwell_plan_ms = 0;
		if (qwz_moncoexfilter == 3) {
			/*
			 * F2d: the cell on another band runs on its own MAC (DBS), and the firmware forwards only that AP vdev's own frames from there
			 * (every cell beside the station on another channel heard nothing with the filter kept). Its rx_mac_buf_ring gets the K4 cell's
			 * monitor filter (filter-pass plus monitor-other); the station's ring is not touched, so the station keeps its descriptors.
			 * KEEP_FILTER in monflags does not veto this one. mon_coex_swapped 2 = one ring; the stop restores both rings as for 1.
			 */
			const uint32_t sta_freq = (sc->sc_ic.ic_bss != NULL && sc->sc_ic.ic_bss->ni_chan != NULL) ? sc->sc_ic.ic_bss->ni_chan->ic_freq : 0;
			const int ring = qwz_mon_coex_pick_ring(sc, freq, sta_freq);

			sc->mon_coex_swapped = 2;	/* before the command: a failed swap is restored by the fail path */
			sc->mon_coex_swap_ring = ring;
			ret = qwz_mon_rx_filter_mask(sc, 1, 1u << ring);
			if (ret)
				goto fail;
			printf("qwz: mon: coex: filter 3: monitor filter on rx_mac_buf_ring %d only (cell %u MHz, station %u MHz, moncoexmac %d); the station's ring is untouched when the firmware runs it on the other MAC. If the ping dies now, the station shares this ring: debug.qwz.mon=0, then debug.qwz.moncoexmac=%d and start again\n",
			    ring, freq, sta_freq, qwz_moncoexmac, ring ? 0 : 1);
			goto k5_coex_filter_kept;
		}
		/* K5 (L1-C10): beside the station the filter is never swapped (KEEP_FILTER forced) unless moncoexfilter says 1 or 2; remember the swap so the stop restores exactly then */
		sc->mon_coex_swapped = (qwz_moncoexfilter != 0 && !(qwz_mon_flags & QWZ_MON_F_KEEP_FILTER)) ? 1 : 0;
		if (!sc->mon_coex_swapped)
			goto k5_coex_filter_kept;
	}
	if (!(qwz_mon_flags & QWZ_MON_F_KEEP_FILTER)) {
		ret = qwz_mon_rx_filter(sc, 1);
		if (ret)
			goto fail;
	}
k5_coex_filter_kept:	/* K5 (L1-C10) */
	if (qwz_mon_flags & QWZ_MON_F_MNTFILTER)
		qwz_mon_wmi_mnt_filter(sc, sc->sc_monvif.vdev_id, 1);
	if (qwz_mon_flags & QWZ_MON_F_PROMISC)
		qwz_mon_wmi_promisc(sc, 1);
	if ((qwz_mon_flags & (QWZ_MON_F_NRP | QWZ_MON_F_NRP_STA)) && sc->mon_bssid_set)
		qwz_mon_wmi_nrp(sc, sc->sc_monvif.vdev_id, sc->mon_bssid, 1,
		    !!(qwz_mon_flags & QWZ_MON_F_NRP_STA));
	if (coex) {
		/* K5 (L1-C2): the station must still be in RUN with its vdev up, else the cell goes again (the caller may retry) */
		if (sc->sc_ic.ic_state != IEEE80211_S_RUN || !sc->sc_vif.is_up || !(ifp->if_flags & IFF_RUNNING)) {
			printf("qwz: mon: coex: the station left RUN during the cell start (state %d): cell torn down\n", (int)sc->sc_ic.ic_state);
			ret = EAGAIN;
			goto fail;
		}
		sc->mon_coex = 1;	/* just before mon_active: every K5 branch tests this */
	}
	sc->mon_active = 1;
	timeout_set(&sc->mon_cell_timer, qwz_mon_reap, sc);	/* merge glue (E): the cell has its own timer; mon_reap_timer belongs to the DP code (qwz_stop deletes it) */
	timeout_add_msec(&sc->mon_cell_timer, 10);
	/* merge glue (G): the hold state IS "interface UP|RUNNING, no station": macOS sees Wi-Fi on and sharingd advertises */
	if (coex)
		goto k5_coex_no_hold;	/* K5 (L1-C2): the station already is UP|RUNNING; qwz_mon_run_raised stays 0 so the stop never clears its flag */
	if (qwz_mon_hold) {
		ifp->if_flags |= IFF_RUNNING;
		qwz_mon_run_raised = 1;	/* fix F4 */
	}
k5_coex_no_hold:
	qwz_awdl0_link(1);	/* merge glue (H3) */
	if (coex) {
		printf("qwz: mon: coex: station RUN on %d kept (vdev %u, mode %u, cfreq %u)\n", chan, sc->sc_monvif.vdev_id,
		    (unsigned int)sc->sc_monvif.chan_mode, (unsigned int)sc->sc_monvif.chan_cfreq1);
		printf("qwz: mon: coex: base_vdevs %d base_peers %d, cred reserve %d, filter mode %d (swapped %d), mgmt ids %d to %d, scan %d join %d fw %d\n",
		    sc->mon_coex_base_vdevs, sc->mon_coex_base_peers, qwz_moncoexcred, qwz_moncoexfilter, sc->mon_coex_swapped,
		    QWZ_MON_TX_DESC_BASE, QWZ_MON_TX_DESC_BASE + (int)nitems(sc->sc_monvif.txmgmt.data) - 1, qwz_moncoexscan, qwz_moncoexjoin, qwz_moncoexfw);
		if (qwz_moncoexfilter == 1 && sc->mon_coex_swapped)	/* K6 (K6-3) */
			printf("qwz: mon: coex: filter 1 swapped: the station is deaf while the cell runs (diagnostic mode)\n");
		QWZ_MON_COEX_SETUP_END(sc);
	}
	if (coex && qwz_moncoexmcc != 0 && qwz_moncoexquota > 0)	/* F2-3 */
		qwz_mon_coex_quota_apply(sc, chan);
	printf("qwz: mon: capturing\n");
	return 0;

fail:
	if (coex)
		goto k5_coex_fail;	/* K5 (L1-C2): nothing was stopped, the firmware restart below is not wanted */
	sc->mon_fw_dirty = 1;
	if (qwz_mon_vdev_teardown(sc)) {
		printf("qwz: mon: start failed and the firmware stopped answering: restarting it\n");
		qwz_mon_fw_wedged(sc, "mon start: the firmware stopped answering");
	}
	return ret;

k5_coex_fail:
	/*
	 * K5 (L1-C2): a coex start failed. The station was never stopped, so nothing is restarted: the cell vdev is torn down, the receive filter is
	 * restored when it was swapped, and mon_fw_dirty is set only when the teardown found the firmware silent (the engine then owns the restart)
	 * or moncoexfw is 1 (the old restart at the next qwz_init). qwz_init is never called.
	 */
	{
		int wedged = qwz_mon_vdev_teardown(sc);

		if (sc->mon_coex_swapped && !wedged && sc->fw_initialized && !QWZ_CRASHED(sc))
			printf("qwz: mon: coex: station filter restored: %d\n", qwz_mon_rx_filter(sc, 0));
		sc->mon_coex_swapped = 0;
		sc->mon_coex = 0;
		if (wedged) {
			printf("qwz: mon: coex: start failed (%d) and the firmware stopped answering: restarting it\n", ret);
			qwz_mon_fw_wedged(sc, "mon coex start: the firmware stopped answering");
		} else {
			if (qwz_moncoexfw == 1)
				sc->mon_fw_dirty = 1;
			printf("qwz: mon: coex: start failed (%d): cell torn down, the station was not touched\n", ret);
		}
		QWZ_MON_COEX_SETUP_END(sc);
		return ret;
	}
}

/*
 * F2-3: the firmware's multi-channel scheduler. With an mcc cell the radio has two channels to serve, the station's and the
 * cell's; left to its adaptive scheduler the firmware stays on the busy station channel and the cell on 149 hears nothing
 * (f2b, 11-13: 0 % ping loss and zero frames heard). Qualcomm's own driver fixes the split with WMI_RESMGR_SET_CHAN_TIME_QUOTA
 * (percent per channel, two channels) after disabling the adaptive scheduler (WMI_RESMGR_ADAPTIVE_OCS_EN_DIS). Layouts from
 * fw-api wmi_unified.h: fixed parameters, then a byte-array TLV of {chan_mhz, channel_time_quota} entries.
 */
struct wmi_resmgr_adaptive_ocs_cmd { uint32_t tlv_header; uint32_t enable; uint32_t pdev_id; } __attribute__((packed));
struct wmi_resmgr_chan_time_quota_cmd { uint32_t tlv_header; uint32_t num_chans; } __attribute__((packed));
struct wmi_resmgr_chan_time_quota { uint32_t chan_mhz; uint32_t channel_time_quota; } __attribute__((packed));
static int qwz_mon_quota_applied;

static int
qwz_mon_wmi_adaptive_ocs(struct qwz_softc *sc, int enable)
{
	struct qwz_pdev_wmi *wmi = &sc->wmi.wmi[sc->pdevs[0].pdev_id];
	struct wmi_resmgr_adaptive_ocs_cmd *cmd;
	struct mbuf *m;
	int ret;

	m = qwz_wmi_alloc_mbuf(sizeof(*cmd));
	if (m == NULL)
		return ENOMEM;
	cmd = (struct wmi_resmgr_adaptive_ocs_cmd *)(mtod(m, uint8_t *) + sizeof(struct ath11k_htc_hdr) + sizeof(struct wmi_cmd_hdr));
	cmd->tlv_header = FIELD_PREP(WMI_TLV_TAG, WMI_TAG_RESMGR_ADAPTIVE_OCS_ENABLE_DISABLE_CMD) |
	    FIELD_PREP(WMI_TLV_LEN, sizeof(*cmd) - TLV_HDR_SIZE);
	cmd->enable = enable ? 1 : 0;
	cmd->pdev_id = sc->pdevs[0].pdev_id;
	ret = qwz_wmi_cmd_send(wmi, m, WMI_RESMGR_ADAPTIVE_OCS_EN_DIS_CMDID);
	if (ret && ret != ENOMEM && ret != EFBIG)
		m_freem(m);
	return ret;
}

static int
qwz_mon_wmi_chan_quota(struct qwz_softc *sc, uint32_t freq1, uint32_t pct1, uint32_t freq2)
{
	struct qwz_pdev_wmi *wmi = &sc->wmi.wmi[sc->pdevs[0].pdev_id];
	struct wmi_resmgr_chan_time_quota_cmd *cmd;
	struct wmi_resmgr_chan_time_quota *q;
	struct wmi_tlv *tlv;
	struct mbuf *m;
	const uint32_t qlen = 2 * sizeof(*q);
	int ret;

	m = qwz_wmi_alloc_mbuf(sizeof(*cmd) + TLV_HDR_SIZE + qlen);
	if (m == NULL)
		return ENOMEM;
	cmd = (struct wmi_resmgr_chan_time_quota_cmd *)(mtod(m, uint8_t *) + sizeof(struct ath11k_htc_hdr) + sizeof(struct wmi_cmd_hdr));
	cmd->tlv_header = FIELD_PREP(WMI_TLV_TAG, WMI_TAG_RESMGR_SET_CHAN_TIME_QUOTA_CMD) |
	    FIELD_PREP(WMI_TLV_LEN, sizeof(*cmd) - TLV_HDR_SIZE);
	cmd->num_chans = 2;
	tlv = (struct wmi_tlv *)((uint8_t *)cmd + sizeof(*cmd));
	tlv->header = FIELD_PREP(WMI_TLV_TAG, WMI_TAG_ARRAY_BYTE) | FIELD_PREP(WMI_TLV_LEN, qlen);
	q = (struct wmi_resmgr_chan_time_quota *)tlv->value;
	q[0].chan_mhz = freq1;
	q[0].channel_time_quota = pct1;
	q[1].chan_mhz = freq2;
	q[1].channel_time_quota = 100 - pct1;
	ret = qwz_wmi_cmd_send(wmi, m, WMI_RESMGR_SET_CHAN_TIME_QUOTA_CMDID);
	if (ret && ret != ENOMEM && ret != EFBIG)
		m_freem(m);
	return ret;
}

static void
qwz_mon_coex_quota_apply(struct qwz_softc *sc, int chan)
{
	struct ieee80211com *ic = &sc->sc_ic;
	uint32_t cell_freq = qwz_mon_chan_freq(chan), sta_freq;
	int pct = qwz_moncoexquota, r1, r2;

	if (pct <= 0 || ic->ic_bss == NULL || ic->ic_bss->ni_chan == NULL || cell_freq == 0)
		return;
	if (pct < 5)
		pct = 5;
	if (pct > 95)
		pct = 95;
	sta_freq = ic->ic_bss->ni_chan->ic_freq;
	if (!((sc->wmi.svc_map[WMI_TLV_SERVICE_ADAPTIVE_OCS / 8] >> (WMI_TLV_SERVICE_ADAPTIVE_OCS % 8)) & 1))
		printf("qwz: mon: coex: quota: the firmware does not list the adaptive-OCS service (39); trying anyway\n");
	r1 = qwz_mon_wmi_adaptive_ocs(sc, 0);
	r2 = qwz_mon_wmi_chan_quota(sc, cell_freq, (uint32_t)pct, sta_freq);
	qwz_mon_quota_applied = (r1 == 0 || r2 == 0);
	printf("qwz: mon: coex: quota: adaptive scheduler off: %d; cell %u MHz %d %%, station %u MHz %d %%: %d\n",
	    r1, (unsigned int)cell_freq, pct, (unsigned int)sta_freq, 100 - pct, r2);
}

static void
qwz_mon_coex_quota_clear(struct qwz_softc *sc)
{
	int r;

	if (!qwz_mon_quota_applied)
		return;
	qwz_mon_quota_applied = 0;
	r = qwz_mon_wmi_adaptive_ocs(sc, 1);
	printf("qwz: mon: coex: quota: adaptive scheduler back on: %d\n", r);
}


void
qwz_mon_stop(struct qwz_softc *sc)
{
	if (!sc->mon_active)
		return;
	/* merge glue (D2): a firmware that is gone cannot be told anything; the cell ends host-only (the daemon's mon=0 after a Wi-Fi off succeeds silently) */
	if (QWZ_CRASHED(sc) || !sc->fw_initialized) {
		qwz_mon_epoch_reset(sc);
		return;
	}
	sc->mon_active = 0;
	sc->mon_native_owned = 0;
	sc->mon_native_activity_ns = 0;
	if (sc->mon_dwell_inflight) {
		const int stopped = qwz_mon_dwell_cancel(sc);
		if (stopped)
			printf("qwz: mon: dwell cancellation failed: %d\n", stopped);
	}
	sc->mon_dwell_onchannel = 0;
	sc->mon_dwell_inflight = 0;
	timeout_del(&sc->mon_cell_timer);
	qwz_mon_radio_rx_tick(sc); /* Restore this control's lease before vdev teardown when transport permits. */
	qwz_mon_coex_quota_clear(sc);	/* F2-3: the firmware's scheduler back to adaptive, while the firmware is up */
	/*
	 * Every cell leaves the firmware unable to serve the station: its own
	 * frames went out but no replies reached the host any more, so no
	 * network could be joined until a reboot. Mark it, and qwz_init
	 * restarts the firmware (the full bring-up, which is what works at
	 * boot) before the station comes up. Not here: another cell may
	 * follow without Wi-Fi in between, and it needs the firmware running.
	 */
	if (sc->mon_coex && qwz_moncoexfw != 1)
		goto k5_coex_no_dirty;	/* K5 (L1-C13): the station kept running beside the coex cell; the restart is only the old behaviour (debug.qwz.moncoexfw 1) */
	sc->mon_fw_dirty = 1;
k5_coex_no_dirty:
	/* merge glue (G, H3): the hold flag raised IFF_RUNNING at start; no station runs now, so the interface must not claim it, and awdl0 loses its link */
	if (qwz_mon_run_raised) {	/* fix F4: this cell raised it (the monhold value now may differ) */
		sc->sc_ic.ic_if.if_flags &= ~IFF_RUNNING;
		qwz_mon_run_raised = 0;
	}
	qwz_awdl0_link(0);
	if (qwz_mon_flags & QWZ_MON_F_PROMISC)
		qwz_mon_wmi_promisc(sc, 0);
	if ((qwz_mon_flags & QWZ_MON_F_MNTFILTER) && sc->sc_monvif.is_up)
		qwz_mon_wmi_mnt_filter(sc, sc->sc_monvif.vdev_id, 0);
	if ((qwz_mon_flags & (QWZ_MON_F_NRP | QWZ_MON_F_NRP_STA)) && sc->mon_bssid_set &&
	    sc->sc_monvif.is_up)
		qwz_mon_wmi_nrp(sc, sc->sc_monvif.vdev_id, sc->mon_bssid, 0,
		    !!(qwz_mon_flags & QWZ_MON_F_NRP_STA));
	if (qwz_mon_vdev_teardown(sc)) {
		printf("qwz: mon: the firmware stopped answering: restarting it now\n");
		qwz_mon_fw_wedged(sc, "mon stop: the firmware stopped answering");
		sc->mon_coex = 0;	/* K5 (L1-C2) */
		sc->mon_coex_swapped = 0;
		sc->mon_coex_halt = 0;	/* K5 (L1-C13) */
		return;
	}
	if (sc->mon_coex) {
		/* K5 (L1-C10): beside the station the filter is restored exactly when the start swapped it */
		if (sc->mon_coex_swapped)
			printf("qwz: mon: coex: station filter restored: %d\n", qwz_mon_rx_filter(sc, 0));
		goto k5_coex_filter_done;
	}
	if (!(qwz_mon_flags & QWZ_MON_F_KEEP_FILTER)) {
		if (qwz_mon_rx_filter(sc, 0))
			printf("qwz: mon: could not restore the station filter\n");
	}
k5_coex_filter_done:
	printf("qwz: mon: stopped: entries %u mpdus %u frames %u mgmt %u reo %u "
	    "reo_err %u wbm_err %u bufs %u badcookie %u nolink %u duplink %u "
	    "linkret_fail %u capdrop %u\n",
	    sc->mon_stats.entries, sc->mon_stats.mpdus, sc->mon_stats.frames,
	    sc->mon_stats.mgmt, sc->mon_stats.reo, sc->mon_stats.reo_err,
	    sc->mon_stats.wbm_err, sc->mon_stats.bufs, sc->mon_stats.badcookie,
	    sc->mon_stats.nolink, sc->mon_stats.duplink, sc->mon_stats.linkret_fail,
	    moncap_dropped);
	printf("qwz: mon: tx: psf heard %u, sent %u fail %u, compl ok %u discard %u inspect %u noack %u other %u, last ack rssi %d\n",
	    sc->mon_stats.rx_psf, sc->mon_stats.tx_sent, sc->mon_stats.tx_fail,
	    sc->mon_stats.tx_ok, sc->mon_stats.tx_discard, sc->mon_stats.tx_inspect,
	    sc->mon_stats.tx_noack, sc->mon_stats.tx_other, sc->mon_stats.last_ack_rssi);
	if (sc->mon_coex) {
		/* K5 (L1-C15, C14): the station kept running; watch it for 20 s unless debug.qwz.moncoexfw restores the old restart */
		printf("qwz: mon: coex: stopped, station frames since stop 0, fw_dirty %d\n", sc->mon_fw_dirty);
		if (qwz_moncoexfw != 1) {
			qwz_mon_probe_data0 = sc->sc_stall_data_seen;
			qwz_mon_probe_mgmt0 = sc->sc_stall_mgmt_seen;
			qwz_mon_probe_step = 0;
			sc->mon_coex_stopped_ns = getnsecuptime();
			sc->mon_coex_probe = 1;
		}
	}
	sc->mon_coex = 0;		/* K5 (L1-C2): the coex cell is over (mon_active went 0 above) */
	sc->mon_coex_swapped = 0;
	sc->mon_coex_halt = 0;		/* K5 (L1-C13) */
}

/*
 * merge glue (A): ends a capture cell WITHOUT talking to the firmware. Host state only: no WMI, no sleep, no allocation, idempotent, safe with no cell,
 * before qwz_mon_attach and with the DP rings already freed. qwz_core_deinit (when any cell field is set) and qwz_init_impl (a cell whose firmware is
 * gone) call it; qwz_mon_stop and qwz_mon_fw_wedged do too. C linkage: declared in qwz_mon.h and, identically, in qwz.c.
 */
void
qwz_mon_epoch_reset(struct qwz_softc *sc)
{
	int was_active;

	if (sc == NULL)
		return;
	was_active = sc->mon_active;
	if (was_active)
		printf("qwz: mon: capture cell ended by a firmware teardown (epoch %u)\n", sc->sc_fw_epoch);
	sc->mon_active = 0;
	sc->mon_coex = 0;		/* K5 (L1-C2): a firmware teardown ends a coex cell too */
	sc->mon_native_owned = 0;
	sc->mon_native_activity_ns = 0;
	sc->mon_dwell_inflight = 0;
	sc->mon_dwell_onchannel = 0;
	sc->mon_dwell_arrived_ns = 0;
	sc->mon_coex_swapped = 0;
	sc->mon_coex_halt = 0;		/* K5 (L1-C13) */
	sc->mon_coex_probe = 0;		/* K5 (L1-C14): no firmware left to watch */
	sc->mon_fw_dirty = 0;
	if (sc->mon_cell_timer != NULL)	/* never set up: nothing to cancel (timeout_del needs the gate) */
		timeout_del(&sc->mon_cell_timer);
	sc->sc_monvif.is_up = 0;
	sc->sc_monvif.is_started = 0;
	sc->mon_vdev_created = 0;
	if (sc->mon_vdev_wait != QWZ_MON_VDEV_IDLE) {
		sc->mon_vdev_wait = QWZ_MON_VDEV_IDLE;
		sc->mon_vdev_done = 0;
		wakeup(&sc->mon_vdev_done);
	}
	sc->mon_dp_gen++;
	sc->mon_dp_state = 0;
	qwz_mon_dp_flush(sc);
	sc->mon_radio_roc_busy = 0;
	sc->mon_rx_filter_mask = 0;
	memset(&sc->mon_radio_rx, 0, sizeof(sc->mon_radio_rx));
	sc->mon_self_peer = 0;
	sc->mon_sender_peer = 0;
	memset(sc->mon_tx_kind, 0, sizeof(sc->mon_tx_kind));
	sc->mon_stats.ufr_inflight = 0;	/* K2b (W1b): the ring is purged below */
	if (sc->sc_monvif.txmgmt.data[0].map != NULL)
		qwz_mon_txq_purge(sc);
	/* a hold raised IFF_RUNNING for the cell (qwz_mon_start); it must not outlive the cell, or enableGated would skip qwz_init */
	if (qwz_mon_run_raised) {	/* fix F4: this cell raised it; the flag is only ever set while a cell runs */
		sc->sc_ic.ic_if.if_flags &= ~IFF_RUNNING;
		qwz_mon_run_raised = 0;
	}
	qwz_awdl0_link(0);
}

/* ---- entry points ----------------------------------------------------------- */

/*
 * Management frames never reach the RXDMA rings on this firmware: it
 * delivers them through WMI_MGMT_RX_EVENTID, with the channel, SNR and rate.
 * The event handler calls this while a capture runs instead of feeding
 * net80211. No FCS on this path.
 */

void
qwz_mon_capture_reo_mbuf(struct qwz_softc *sc, struct mbuf *m)
{
	int len = M_PKTLEN(m);

	if (!sc->mon_active || mon_mgmt_buf == NULL || len <= 0 ||
	    len > QWZ_MONCAP_MAXFRAME)
		return;
	m_copydata(m, 0, len, mon_mgmt_buf);
	sc->mon_stats.reo++;
	moncap_put(mon_mgmt_buf, (size_t)len, QWZ_MONCAP_F_REO,
	    DP_RX_DECAP_TYPE_NATIVE_WIFI, (uint8_t)sc->mon_chan, 0, 0);
}

/*
 * Copy a complete frame from the fixed ath11k DMA layout. The RX caller
 * keeps ownership of the mbuf, link descriptor and refill slot.
 */
#define QWZ_MON_RX_DEDUP_SLOTS 64
#define QWZ_MON_RX_DEDUP_NS    250000000ULL

struct qwz_mon_rx_dedup_entry {
	uint64_t ts_ns;
	uint8_t  addr2[IEEE80211_ADDR_LEN];
	uint16_t seq_ctrl;
	uint8_t  tid;
	uint8_t  valid;
};

static struct qwz_mon_rx_dedup_entry qwz_mon_rx_dedup[QWZ_MON_RX_DEDUP_SLOTS];
static uint32_t qwz_mon_rx_dedup_idx;

static int
qwz_mon_rx_is_dup(const uint8_t *frame, size_t len)
{
	const struct ieee80211_frame *wh = (const struct ieee80211_frame *)frame;
	uint16_t seq_ctrl;
	uint8_t tid = 0;
	uint64_t now_ns;
	uint32_t i;

	if (len < sizeof(*wh))
		return 0;
	/* Only deduplicate unicast data frames arriving off REO/WBM/RXDMA. */
	if (IEEE80211_IS_MULTICAST(wh->i_addr1))
		return 0;
	if ((wh->i_fc[0] & IEEE80211_FC0_TYPE_MASK) != IEEE80211_FC0_TYPE_DATA)
		return 0;
	if ((wh->i_fc[0] & IEEE80211_FC0_SUBTYPE_QOS) &&
	    len >= sizeof(struct ieee80211_qosframe)) {
		const struct ieee80211_qosframe *qwh =
		    (const struct ieee80211_qosframe *)frame;
		tid = qwh->i_qos[0] & IEEE80211_QOS_TID;
	}
	seq_ctrl = le16toh(*(const uint16_t *)wh->i_seq);
	now_ns = getnsecuptime();
	for (i = 0; i < QWZ_MON_RX_DEDUP_SLOTS; i++) {
		struct qwz_mon_rx_dedup_entry *e = &qwz_mon_rx_dedup[i];
		if (e->valid && e->seq_ctrl == seq_ctrl && e->tid == tid &&
		    memcmp(e->addr2, wh->i_addr2, IEEE80211_ADDR_LEN) == 0 &&
		    now_ns >= e->ts_ns && (now_ns - e->ts_ns) < QWZ_MON_RX_DEDUP_NS)
			return 1;
	}
	i = qwz_mon_rx_dedup_idx++ & (QWZ_MON_RX_DEDUP_SLOTS - 1);
	qwz_mon_rx_dedup[i].ts_ns = now_ns;
	memcpy(qwz_mon_rx_dedup[i].addr2, wh->i_addr2, IEEE80211_ADDR_LEN);
	qwz_mon_rx_dedup[i].seq_ctrl = seq_ctrl;
	qwz_mon_rx_dedup[i].tid = tid;
	qwz_mon_rx_dedup[i].valid = 1;
	return 0;
}

static int
qwz_mon_capture_rx_desc(struct qwz_softc *sc, struct mbuf *m, uint16_t flags)
{
	const struct ath11k_hw_ops *ops = sc->hw_params.hw_ops;
	struct hal_rx_desc *d;
	const struct rx_mpdu_start_wcn6855 *mpdu;
	const uint32_t valid = RX_MPDU_START_INFO1_MPDU_FCTRL_VALID |
	    RX_MPDU_START_INFO1_MAC_ADDR1_VALID | RX_MPDU_START_INFO1_MAC_ADDR2_VALID |
	    RX_MPDU_START_INFO1_MAC_ADDR3_VALID;
	size_t desc_sz = sc->hw_params.hal_desc_sz, offset, len;
	uint8_t decap;
	const uint8_t *frame;

	if (!sc->mon_active || mon_mgmt_buf == NULL || m == NULL ||
	    desc_sz != sizeof(struct hal_rx_desc_wcn6855) || (size_t)M_LEN(m) < desc_sz)
		return 0;
	d = mtod(m, struct hal_rx_desc *);
	if (FIELD_GET(HAL_TLV_HDR_TAG, le32toh(d->u.wcn6855.mpdu_start_tag)) != HAL_RX_MPDU_START ||
	    !ops->rx_desc_get_first_msdu(d) || !ops->rx_desc_get_last_msdu(d))
		return 0;
	const struct rx_attention *attention = &d->u.wcn6855.attention;

	if (!(le32toh(attention->info2) & RX_ATTENTION_INFO2_MSDU_DONE) ||
	    (le32toh(attention->info1) & (RX_ATTENTION_INFO1_FCS_ERR |
	    RX_ATTENTION_INFO1_DECRYPT_ERR | RX_ATTENTION_INFO1_UNDECRYPT_FRAME_ERR |
	    RX_ATTENTION_INFO1_OVERFLOW_ERR | RX_ATTENTION_INFO1_MSDU_LEN_ERR |
	    RX_ATTENTION_INFO1_MPDU_LEN_ERR | RX_ATTENTION_INFO1_TKIP_MIC_ERR)))
		return 0;
	mpdu = &d->u.wcn6855.mpdu_start;
	if (sc->mon_coex && ((le32toh(mpdu->info1) & valid) != valid ||
	    (le16toh(mpdu->frame_ctrl) & IEEE80211_FC0_TYPE_MASK) != IEEE80211_FC0_TYPE_DATA ||
	    !qwz_mon_claims_data(sc, mpdu->addr1, mpdu->addr2, mpdu->addr3)))
		return 0;

	decap = ops->rx_desc_get_decap_type(d);
	offset = desc_sz + ops->rx_desc_get_l3_pad_bytes(d);
	len = ops->rx_desc_get_msdu_len(d);
	if (len < sizeof(struct ieee80211_frame) || offset + len > (size_t)M_LEN(m) ||
	    offset + len > DP_RX_BUFFER_SIZE || len > QWZ_MONCAP_MAXFRAME)
		return 0;
	frame = mtod(m, const uint8_t *) + offset;
	if (decap == DP_RX_DECAP_TYPE_RAW) {
		if (len < sizeof(struct ieee80211_frame) + IEEE80211_CRC_LEN)
			return 0;
		flags |= QWZ_MONCAP_F_FCS;
	} else if (decap == DP_RX_DECAP_TYPE_NATIVE_WIFI) {
		/*
		 * Native Wi-Fi DMA still has a decap header. Restore the original
		 * header from hdr_status and keep the body after the decap header.
		 */
		const uint8_t *hdr = ops->rx_desc_get_hdr_status(d);
		size_t hdrlen, decap_len;

		if (FIELD_GET(HAL_TLV_HDR_TAG, le32toh(d->u.wcn6855.hdr_status_tag)) != HAL_RX_HEADER)
			return 0;
		hdrlen = ieee80211_get_hdrlen((const struct ieee80211_frame *)hdr);
		decap_len = ieee80211_get_hdrlen((const struct ieee80211_frame *)frame);
		if (decap_len > len || hdrlen > HAL_RX_DESC_HDR_STATUS_LEN ||
		    hdrlen + len - decap_len > QWZ_MONCAP_MAXFRAME)
			return 0;
		memcpy(mon_mgmt_buf, hdr, hdrlen);
		memcpy(mon_mgmt_buf + hdrlen, frame + decap_len, len - decap_len);
		frame = mon_mgmt_buf;
		len = hdrlen + len - decap_len;
		flags |= QWZ_MONCAP_F_REO | QWZ_MONCAP_F_HDR_SYNTH;
	} else
		return 0;

	if (sc->mon_coex && qwz_mon_rx_is_dup(frame, len))
		return 0;

	qwz_mon_rx_hook(sc, frame, len, flags);
	moncap_put(frame, len, flags, decap, (uint8_t)sc->mon_chan, 0, 0);
	if (sc->mon_coex)
		sc->mon_stats.coex_cell_data++;
	return 1;
}

/* ath11k may report the missing queue on the REO exception ring or WBM.
 * In both cases the caller still owns the buffer and its ring bookkeeping. */
void
qwz_mon_capture_reo_error(struct qwz_softc *sc, struct mbuf *m)
{
	if (sc->mon_coex && (qwz_mon_flags & QWZ_MON_F_REO))
		qwz_mon_capture_rx_desc(sc, m, QWZ_MONCAP_F_REO);
}

int
qwz_mon_capture_wbm_msdu(struct qwz_softc *sc, struct qwz_rx_msdu *msdu)
{
	if (!sc->mon_coex || !qwz_moncoexwbm ||
	    msdu->err_rel_src != HAL_WBM_REL_SRC_MODULE_REO ||
	    msdu->err_code != HAL_REO_DEST_RING_ERROR_CODE_DESC_ADDR_ZERO || msdu->m == NULL ||
	    msdu->rx_desc != mtod(msdu->m, struct hal_rx_desc *))
		return 0;
	if (!qwz_mon_capture_rx_desc(sc, msdu->m, 0))
		return 0;
	sc->mon_stats.coex_wbm_taken++;
	return 1;
}

void
qwz_mon_capture_rxdma_mbuf(struct qwz_softc *sc, struct mbuf *m, uint32_t info)
{
	if ((info & (RX_MSDU_DESC_INFO0_FIRST_MSDU_IN_MPDU |
	    RX_MSDU_DESC_INFO0_LAST_MSDU_IN_MPDU | RX_MSDU_DESC_INFO0_MSDU_CONTINUATION)) !=
	    (RX_MSDU_DESC_INFO0_FIRST_MSDU_IN_MPDU | RX_MSDU_DESC_INFO0_LAST_MSDU_IN_MPDU))
		return;
	sc->mon_stats.entries++;
	sc->mon_lat.rxring[4]++;
	if (qwz_mon_capture_rx_desc(sc, m, QWZ_MONCAP_F_RXDMA_ERR)) {
		sc->mon_stats.mpdus++;
		sc->mon_stats.frames++;
		sc->mon_stats.bufs++;
	}
}

void
qwz_mon_capture_mgmt_mbuf(struct qwz_softc *sc, struct mbuf *m, int rssi,
    uint32_t rate_kbps)
{
	uint32_t r = rate_kbps / 500;
	int len = M_PKTLEN(m);

	if (!sc->mon_active || mon_mgmt_buf == NULL || len <= 0 ||
	    len > QWZ_MONCAP_MAXFRAME)
		return;
	m_copydata(m, 0, len, mon_mgmt_buf);
	sc->mon_stats.mgmt++;
	qwz_mon_rx_hook(sc, mon_mgmt_buf, (size_t)len, QWZ_MONCAP_F_WMI);
	moncap_put(mon_mgmt_buf, (size_t)len, QWZ_MONCAP_F_WMI,
	    DP_RX_DECAP_TYPE_RAW, (uint8_t)sc->mon_chan,
	    (int8_t)(rssi < -127 ? -127 : rssi > 0 ? 0 : rssi),
	    (uint8_t)(r > 255 ? 255 : r));
}

static void qwz_mon_coex_task_fn(void *);

static int
qwz_mon_dwell_clamp(int v, int lo, int hi)
{
	return v < lo ? lo : v > hi ? hi : v;
}

/* F2e: sends one visit (systq, in the gate, may sleep). A refusal (a real scan running, no credit) is retried after 300 ms. */
static void
qwz_mon_dwell_task_fn(void *arg)
{
	struct qwz_softc *sc = (struct qwz_softc *)arg;
	int ret;

	if (sc == NULL || sc != qwz_mon_sc || !sc->mon_dwell_inflight || sc->mon_dwell_submitting)
		return;
	if (!qwz_radio_may(sc, QWZ_RADIO_OP_AWDL_DWELL) || qwz_moncoexdwell <= 0) {
		sc->mon_dwell_inflight = 0;
		sc->mon_dwell_onchannel = 0;
		return;
	}
	const uint32_t epoch = sc->sc_fw_epoch;
	sc->mon_dwell_submitting = 1;
	if (sc->mon_rate_applied != qwz_monrate)	/* RT (f2u): a debug.qwz.monrate changed while the cell runs reaches the vdev here (may sleep, like the visit) */
		qwz_mon_cell_rate(sc);
	ret = epoch != sc->sc_fw_epoch ? ESHUTDOWN :
	    qwz_mon_dwell_start(sc, sc->mon_freq, sc->mon_dwell_plan_ms > 0 ? sc->mon_dwell_plan_ms :	/* AL: a visit timed to a receiver */
	    qwz_mon_dwell_clamp(qwz_moncoexdwell, 20, 1000));
	sc->mon_dwell_submitting = 0;
	/* The WMI send may sleep with the gate released across a reset. */
	if (epoch != sc->sc_fw_epoch)
		return;
	if (ret) {
		if (++sc->mon_stats.dwell_fail == 1)
			printf("qwz: mon: coex: dwell: first visit not sent: %d\n", ret);
		__atomic_store_n(&sc->mon_dwell_next_ns, getnsecuptime() + 300000000ULL, __ATOMIC_RELAXED);
		sc->mon_dwell_inflight = 0;
		sc->mon_dwell_onchannel = 0;
		return;
	}
	if (++sc->mon_stats.dwell_start == 1)
		printf("qwz: mon: coex: dwell: first visit to %u MHz sent (%d ms there, %d ms rest)\n", sc->mon_freq, qwz_moncoexdwell, qwz_moncoexrest);
}

/* Called with the gate held after the station reserved SCAN_STARTING. Do not
 * tear down the AWDL vdev, discard a firmware-owned DMA buffer, or declare a
 * submitted visit complete. Wait for its real end (normally <=100 ms). An
 * already queued, unsent task will see SCAN_STARTING and withdraw itself.
 * A sender asleep on credits must return too before a station scan can start.
 */
int
qwz_mon_scan_drain(struct qwz_softc *sc)
{
	if (!sc->mon_active || !sc->mon_coex || !sc->mon_native_owned)
		return 0;
	const uint32_t epoch = sc->sc_fw_epoch;
	const uint64_t deadline = getnsecuptime() + 1500000000ULL;
	while (sc->mon_dwell_inflight || sc->mon_dwell_submitting) {
		if (qwz_mon_fw_unavail(sc) || epoch != sc->sc_fw_epoch)
			return ESHUTDOWN;
		if (sc->scan.state != ATH11K_SCAN_STARTING)
			return EBUSY;
		if (getnsecuptime() >= deadline) {
			printf("qwz: mon: native scan: visit still owned by firmware/sender; scan refused\n");
			return EBUSY;
		}
		int ret = tsleep_nsec(&sc->mon_dwell_inflight, 0, "qwzscyield", MSEC_TO_NSEC(10));
		if (ret && ret != EWOULDBLOCK && ret != ETIMEDOUT)
			return ret;
	}
	if (qwz_mon_fw_unavail(sc) || epoch != sc->sc_fw_epoch)
		return ESHUTDOWN;
	if (sc->scan.state != ATH11K_SCAN_STARTING)
		return EBUSY;
	printf("qwz: mon: native scan: visits yielded; listener retained on %d\n", sc->mon_chan);
	return 0;
}

/* F2e: a visit's scan events (qwz_scan_event). The arrival on the cell's channel is counted; any end of the scan schedules the next visit. */
void
qwz_mon_dwell_event(struct qwz_softc *sc, uint32_t type, uint32_t freq, uint32_t reason)
{
	/* The dispatcher already checked the visit's scan/request/vdev IDs. Stop
	 * may have cancelled the host listener, but a cancel submission is not an
	 * end event. Keep persistent-RX writes out until firmware really finishes.
	 * PREEMPTED is not terminal: firmware may restart the preempted scan. */
	if (sc->mon_radio_roc_busy && (type == WMI_SCAN_EVENT_COMPLETED ||
	    type == WMI_SCAN_EVENT_DEQUEUED || type == WMI_SCAN_EVENT_START_FAILED)) {
		sc->mon_radio_roc_busy = 0;
		qwz_mon_radio_scan_finished(sc);
	}
	if (!sc->mon_active || !sc->mon_coex || !sc->mon_dwell_inflight)
		return;
	const uint64_t now = getnsecuptime();
	if (sc->mon_dwell_onchannel && (type == WMI_SCAN_EVENT_BSS_CHANNEL ||
	    type == WMI_SCAN_EVENT_FOREIGN_CHAN_EXIT || type == WMI_SCAN_EVENT_START_FAILED ||
	    type == WMI_SCAN_EVENT_PREEMPTED || type == WMI_SCAN_EVENT_COMPLETED || type == WMI_SCAN_EVENT_DEQUEUED)) {
		sc->mon_stats.dwell_lastms = (uint32_t)((now - sc->mon_dwell_arrived_ns) / 1000000ULL);
		sc->mon_dwell_onchannel = 0;
	}
	switch (type) {
	case WMI_SCAN_EVENT_FOREIGN_CHAN:
		sc->mon_stats.dwell_lastfreq = freq;
		if (freq != sc->mon_freq) {
			sc->mon_stats.dwell_wrongfreq++;
			sc->mon_dwell_onchannel = 0;
			break;
		}
		if (sc->mon_dwell_onchannel)
			break;
		sc->mon_dwell_arrived_ns = now;
		sc->mon_dwell_onchannel = 1;
		if (++sc->mon_stats.dwell_onchan == 1)
			printf("qwz: mon: coex: dwell: the radio is on %u MHz (first arrival)\n", freq);
		break;
	case WMI_SCAN_EVENT_START_FAILED:
	case WMI_SCAN_EVENT_PREEMPTED:
		if (++sc->mon_stats.dwell_fail == 1)
			printf("qwz: mon: coex: dwell: first visit refused by the firmware (event 0x%x reason %u)\n", type, reason);
		/* FALLTHROUGH */
	case WMI_SCAN_EVENT_COMPLETED:
	case WMI_SCAN_EVENT_DEQUEUED:
		if (type == WMI_SCAN_EVENT_COMPLETED)
			sc->mon_stats.dwell_done++;
		__atomic_store_n(&sc->mon_dwell_next_ns,
		    now + (uint64_t)qwz_mon_dwell_clamp(qwz_moncoexrest, 20, 5000) * 1000000ULL,
		    __ATOMIC_RELAXED);
		sc->mon_dwell_ended_ns = now;	/* AL */
		sc->mon_dwell_inflight = 0;
		break;
	default:
		break;
	}
}

void
qwz_mon_attach(struct qwz_softc *sc)
{
	qwz_mon_sc = sc;
	task_set(&sc->mon_coex_task, qwz_mon_coex_task_fn, sc, "qwzcoex");	/* K5 (L1-C13, C14) */
	task_set(&sc->mon_dwell_task, qwz_mon_dwell_task_fn, sc, "qwzdwell");	/* F2e */
	task_set(&sc->mon_dp_task, qwz_mon_dp_task_fn, sc, "qwzmondp");	/* W4 probe */
	sc->mon_dwell_inflight = 0;
	sc->mon_coex_task_why = 0;
	if (moncap_lock == NULL)
		moncap_lock = IOLockAlloc();
	if (moncap_ring == NULL)
		moncap_ring = (uint8_t *)IOMalloc(QWZ_MONCAP_SIZE);
	if (mon_mgmt_buf == NULL)
		mon_mgmt_buf = (uint8_t *)IOMalloc(QWZ_MONCAP_MAXFRAME);
	if (!qwz_mon_have_maps(sc)) {	/* merge glue (D7): the softc decides, not a static flag (ItlQwz re-allocates it after a failed attach) */
		struct qwz_txmgmt_queue *q = &sc->sc_monvif.txmgmt;
		const bus_size_t size = IEEE80211_MAX_LEN;
		int i, ret = 0;

		memset(q, 0, sizeof(*q));
		for (i = 0; i < nitems(q->data) && ret == 0; i++)
			ret = bus_dmamap_create(sc->sc_dmat, size, 1, size, 0,
			    BUS_DMA_WAITOK | BUS_DMA_ALLOCNOW, &q->data[i].map);
		if (ret) {
			for (i = 0; i < nitems(q->data); i++)
				if (q->data[i].map != NULL) {
					bus_dmamap_destroy(sc->sc_dmat, q->data[i].map);
					q->data[i].map = NULL;
				}
			printf("qwz: mon: transmit DMA maps failed: %d (no M1 transmit)\n", ret);
		}
	}
	moncap_head = moncap_tail = 0;
}

/*
 * merge glue (F): the softc is about to go (ItlQwz::detachGated, under the gate, after qwz_sysctl_set_mon(NULL)). Ends a cell host-only first (the
 * queue's mbufs are unloaded through the maps), frees the capture buffers and the lock, destroys the 64 maps and forgets the softc. Attach
 * allocates them again.
 */
void
qwz_mon_detach(struct qwz_softc *sc)
{
	struct qwz_txmgmt_queue *q;
	uint8_t *ring = moncap_ring, *mgmt = mon_mgmt_buf;
	IOLock *lock = moncap_lock;
	int i;

	if (sc == NULL || qwz_mon_sc != sc)
		return;
	task_del(systq, &sc->mon_coex_task);	/* K5 (L1-C13, C14) */
	task_del(systq, &sc->mon_dwell_task);	/* F2e */
	task_del(systq, &sc->mon_dp_task);	/* W4 probe */
	qwz_mon_epoch_reset(sc);
	timeout_free(&sc->mon_cell_timer);
	q = &sc->sc_monvif.txmgmt;
	for (i = 0; i < (int)nitems(q->data); i++)
		if (q->data[i].map != NULL) {
			bus_dmamap_destroy(sc->sc_dmat, q->data[i].map);
			q->data[i].map = NULL;
		}
	if (qwz_mon_sc == sc)
		qwz_mon_sc = NULL;
	if (lock != NULL)
		IOLockLock(lock);
	moncap_ring = NULL;
	moncap_head = moncap_tail = 0;
	if (lock != NULL)
		IOLockUnlock(lock);
	mon_mgmt_buf = NULL;
	moncap_lock = NULL;
	if (ring != NULL)
		IOFree(ring, QWZ_MONCAP_SIZE);
	if (mgmt != NULL)
		IOFree(mgmt, QWZ_MONCAP_MAXFRAME);
	if (lock != NULL)
		IOLockFree(lock);
}

static IOReturn
qwz_mon_gated(OSObject *, void *arg0, void *arg1, void *user, void *)
{
	struct qwz_softc *sc = qwz_mon_sc;
	int chan = (int)(intptr_t)arg0;
	int *errp = (int *)arg1;
	int ret;

	if (sc == NULL) {
		*errp = ENXIO;
		return kIOReturnSuccess;
	}
	ret = rw_enter_write(&sc->ioctl_rwl);	/* merge glue (D5): ours returns EBUSY when the lock stays busy */
	if (ret != 0) {
		*errp = ret;
		return kIOReturnSuccess;
	}
	if (user != NULL) {
		sc->mon_native_manual = 1;
		if (chan == 0) {
			sc->mon_native_preferred_channel = 0;
			sc->mon_native_preferred_user = 0;
		}
		qwz_mon_native_state = "manual";
	}
	if (chan == 0) {
		qwz_mon_stop(sc);
		*errp = 0;
	} else {
		if (sc->mon_active)
			qwz_mon_stop(sc);
		*errp = qwz_mon_start(sc, chan);
	}
	if (user != NULL && chan > 0 && *errp == 0 && sc->mon_native_auto && sc->mon_coex &&
	    __atomic_load_n(&qwz_mon_native_rx, __ATOMIC_ACQUIRE) != NULL) {
		// A successful native coex channel selection is a preference, not
		// an instruction to leave AWDL disabled after the next Wi-Fi join.
		// Explicit channel 0 and legacy/exclusive monitoring stay manual.
		sc->mon_native_preferred_channel = chan;
		sc->mon_native_preferred_user = 1;	/* W6: chosen by hand: it outranks debug.qwz.nativesamechan */
		sc->mon_native_manual = 0;
		sc->mon_native_owned = 1;
		qwz_mon_native_state = "running";
	}
	rw_exit(&sc->ioctl_rwl);
	return kIOReturnSuccess;
}

int
qwz_mon_native_pause(struct ieee80211com *ic)
{
	struct qwz_softc *sc = qwz_mon_sc;
	if (sc == NULL || ic != &sc->sc_ic ||
	    __atomic_load_n(&qwz_mon_native_rx, __ATOMIC_ACQUIRE) == NULL)
		return ENOTSUP;
	// Give the tether scan/retry/join sequence time to finish. Further
	// directed requests renew this window, without changing manual policy.
	sc->mon_native_next_ns = getnsecuptime() + 12000000000ULL;
	sc->mon_native_pause_until_ns = sc->mon_native_next_ns;
	qwz_mon_native_state = sc->mon_native_manual ? "manual" : "paused-for-wifi";
	if (sc->mon_coex_setup)
		return EBUSY;
	if (!sc->mon_active)
		return 0;
	if (!sc->mon_coex)
		return EBUSY;
	int result = 0;
	qwz_mon_gated(NULL, NULL, &result, NULL, NULL);
	return result;
}

/*
 * K5 (L1-C13): the station is about to leave RUN (the newstate task, which runs inside the gate on a thread-call thread): stop a running coex cell first,
 * through the same gated entry the sysctl uses (ioctl_rwl, qwz_mon_stop; the gate is recursive for its holder). mon_coex_halt makes the user-frame write
 * answer ENXIO meanwhile. Bounded: 20 tries, 100 ms apart, then the cell ends host-only (qwz_mon_epoch_reset), the firmware's cell vdev is then left to the
 * teardown that follows. Not counted in task_refs; qwz_stop stops the cell before it waits for the tasks, so the lock order has no cycle.
 */
int
qwz_mon_coex_halt(struct qwz_softc *sc)
{
	IOCommandGate *gate = qwz_compat_gate();
	int i, err = 0;

	if (sc == NULL || gate == NULL || !qwz_mon_coex_running(sc))
		return 0;
	printf("qwz: mon: coex: stopped (station leaving)\n");
	sc->mon_coex_halt = 1;
	for (i = 0; i < 20 && sc->mon_active; i++) {
		err = 0;
		gate->runAction(qwz_mon_gated, (void *)(intptr_t)0, &err);
		if (!sc->mon_active)
			break;
		if (tsleep_delay_nsec(&sc->mon_coex_halt, 0, "qwzhalt", MSEC_TO_NSEC(100)) == EDEADLK)
			break;
	}
	if (sc->mon_active) {
		printf("qwz: mon: coex: the cell did not stop in 2 s (%d): ended host-only\n", err);
		qwz_mon_epoch_reset(sc);
	}
	sc->mon_coex_halt = 0;
	return 1;
}

/*
 * W9 (qwz_scanfix.h), systq, in the gate, may sleep: the cell on the station's own channel is put back after a station scan,
 * at the strength debug.qwz.nativescanfix says. The ioctl lock is held throughout, as for every other start and stop of the
 * cell, and never waited for: when it is taken, or a scan or a cell start is in the way, the repair is asked again a little
 * later. The cell sends nothing meanwhile (mon_scanfix.busy). Each command may sleep with the gate released, so the firmware
 * start (epoch) and the cell (mon_dp_gen moves at every vdev teardown) are checked again after it. A lighter step whose
 * command fails is followed by the full restart, so that a cell is never left half done.
 */
static void
qwz_mon_scanfix_run(struct qwz_softc *sc)
{
	struct qwz_scanfix_state *s = &sc->mon_scanfix;
	struct qwz_vif *vif = &sc->sc_monvif;
	struct qwz_pdev *pdev = &sc->pdevs[0];
	const uint8_t *bssid = sc->mon_bssid_set ? sc->mon_bssid : vif->vdev_addr;
	const int level = qwz_scanfix_level(qwz_nativescanfix);
	const uint32_t epoch = sc->sc_fw_epoch, gen = sc->mon_dp_gen;
	const int chan = sc->mon_chan;
	const uint32_t freq = sc->mon_freq;
	int ret = 0, done = level, escalated = 0, gone;

	if (level == 0 || !qwz_mon_native_same_channel_up(sc) || qwz_mon_fw_unavail(sc))
		return;	/* switched off meanwhile, or the cell is gone or on another channel: nothing to put back */
	if (sc->scan.state != ATH11K_SCAN_IDLE || QWZ_WCL_SCAN_REQ(&sc->sc_ic) || sc->mon_coex_setup || sc->mon_coex_halt ||
	    rw_enter(&sc->ioctl_rwl, RW_WRITE | RW_NOSLEEP) != 0) {
		qwz_scanfix_defer(s, getnsecuptime());
		return;
	}
	s->busy = 1;
	if (level == 1) {
		ret = qwz_wmi_vdev_up(sc, vif->vdev_id, pdev->pdev_id, 0, bssid, NULL, 0, 0);
	} else if (level == 2) {
		ret = qwz_wmi_vdev_down(sc, vif->vdev_id, pdev->pdev_id);
		vif->is_up = 0;
		if (ret == 0 && epoch == sc->sc_fw_epoch && gen == sc->mon_dp_gen && sc->mon_active && !qwz_mon_fw_unavail(sc)) {
			ret = qwz_wmi_vdev_up(sc, vif->vdev_id, pdev->pdev_id, 0, bssid, NULL, 0, 0);
			if (ret == 0)
				vif->is_up = 1;
		} else if (ret == 0)
			ret = ECANCELED;
	} else if (level == 3) {
		ret = qwz_mon_vdev_start(sc, chan, freq, 1);
	}
	gone = epoch != sc->sc_fw_epoch || gen != sc->mon_dp_gen || !sc->mon_active || qwz_mon_fw_unavail(sc);
	if (!gone && (level >= 4 || ret != 0)) {
		escalated = level < 4;
		done = 4;
		qwz_mon_stop(sc);
		ret = qwz_mon_start(sc, chan);
		/* As qwz_mon_native_auto_start: the start waits for the firmware with the gate released, and a native interface that went away meanwhile must not be left a cell */
		if (ret == 0 && (!sc->mon_native_auto || sc->mon_native_manual || getnsecuptime() < sc->mon_native_pause_until_ns ||
		    __atomic_load_n(&qwz_mon_native_rx, __ATOMIC_ACQUIRE) == NULL)) {
			qwz_mon_stop(sc);
			qwz_mon_native_state = "stopped";
		} else {
			sc->mon_native_owned = ret == 0;
			qwz_mon_native_state = ret == 0 ? "running" : "retrying";
		}
	}
	s->busy = 0;
	rw_exit(&sc->ioctl_rwl);
	qwz_scanfix_ran(s, done, gone && ret == 0 ? ECANCELED : ret, escalated);
	printf("qwz: mon: scan repair: level %d%s on channel %d -> %d%s (asked %u, run %u/%u/%u/%u, failed %u)\n", done,
	    escalated ? " (after the lighter step failed)" : "", chan, ret, gone ? ", the cell or the firmware changed meanwhile" : "",
	    s->asked, s->run[1], s->run[2], s->run[3], s->run[4], s->failed);
}

/* K5 (L1-C13, C14): the work the 1 s tick hands over (bit 1 stop the cell, 2 restore the RX filter, 4 restart the station vdev); runs in the gate on systq, where sleeping is allowed */
static void
qwz_mon_coex_task_fn(void *arg)
{
	struct qwz_softc *sc = (struct qwz_softc *)arg;
	struct ieee80211com *ic;
	int why, ret;

	if (sc == NULL || sc != qwz_mon_sc)
		return;
	why = __atomic_exchange_n(&sc->mon_coex_task_why, 0, __ATOMIC_ACQ_REL);
	ic = &sc->sc_ic;
	if (why & 1)
		qwz_mon_coex_halt(sc);
	if ((why & 2) && !sc->mon_active && sc->fw_initialized && !QWZ_CRASHED(sc) && ic->ic_state == IEEE80211_S_RUN) {
		ret = qwz_mon_rx_filter(sc, 0);
		printf("qwz: mon: coex: step 2: station receive filter restored explicitly: %d\n", ret);
	}
	if ((why & 4) && !sc->mon_active && sc->fw_initialized && !QWZ_CRASHED(sc) && ic->ic_state == IEEE80211_S_RUN &&
	    sc->sc_vif.is_started && ic->ic_bss != NULL) {
		ret = qwz_mac_vdev_restart(sc, &sc->sc_vif, sc->pdevs[0].pdev_id);
		if (ret == 0)
			ret = qwz_wmi_vdev_up(sc, sc->sc_vif.vdev_id, sc->pdevs[0].pdev_id, sc->sc_vif.aid, sc->sc_vif.bssid, NULL, 0, 0);
		printf("qwz: mon: coex: step 3: station vdev restarted and brought up: %d\n", ret);
	}
	if ((why & 8) && !(why & 7))
		qwz_mon_native_auto_start(sc);
	if ((why & 16) && !(why & 7))	/* W9: not when the cell is being stopped or the station restored in this same run */
		qwz_mon_scanfix_run(sc);
}

void
qwz_mon_native_auto_enable(int enable)
{
	struct qwz_softc *sc = qwz_mon_sc;
	if (sc == NULL)
		return;
	sc->mon_native_auto = enable != 0;
	sc->mon_native_manual = 0;
	sc->mon_native_next_ns = 0;
	sc->mon_native_pause_until_ns = 0;
	qwz_mon_native_state = enable ? "waiting-for-wifi" : "manual";
}

const char *
qwz_mon_native_auto_state(void)
{
	return qwz_mon_native_state;
}

int
qwz_mon_native_preferred_channel(void)
{
	return qwz_mon_sc != NULL ? qwz_mon_sc->mon_native_preferred_channel : 0;
}

int
qwz_mon_native_set_preferred_channel(int channel)
{
	if (qwz_mon_sc == NULL)
		return ENXIO;
	if (channel != 0 && channel != 6 && channel != 44 && channel != 149)
		return EINVAL;
	qwz_mon_sc->mon_native_preferred_channel = channel;
	qwz_mon_sc->mon_native_preferred_user = 0;	/* W6: the property list's default, not a choice made while running */
	return 0;
}

int
qwz_radio_may(struct qwz_softc *sc, enum qwz_radio_op op)
{
	if (sc == NULL || !sc->attached || qwz_mon_fw_unavail(sc))
		return 0;

	/* Time-critical station work (RX ADDBA setup, active scan) always wins the radio. */
	if (sc->ba_rx.start_tidmask != 0 ||
	    sc->scan.state != ATH11K_SCAN_IDLE ||
	    QWZ_WCL_SCAN_REQ(&sc->sc_ic))
		return 0;

	switch (op) {
	case QWZ_RADIO_OP_AWDL_START:
		return getnsecuptime() >= sc->mon_native_pause_until_ns &&
		    sc->sc_ic.ic_state == IEEE80211_S_RUN &&
		    sc->sc_vif.is_up && sc->sc_vif.is_started &&
		    sc->ns_nstate == IEEE80211_S_RUN &&
		    sc->sc_ic.ic_bss != NULL && sc->sc_ic.ic_bss->ni_chan != NULL &&
		    (!sc->sc_ic.ic_bss->ni_rsnprotos || sc->sc_ic.ic_bss->ni_port_valid) &&
		    !(sc->sc_ic.ic_flags & IEEE80211_F_BGSCAN);
	case QWZ_RADIO_OP_AWDL_DWELL:
		return sc->mon_active && sc->mon_coex && !sc->mon_coex_halt;
	default:
		return 0;
	}
}

static int
qwz_mon_native_auto_allowed(struct qwz_softc *sc)
{
	return sc != NULL && sc == qwz_mon_sc && sc->mon_native_auto && !sc->mon_native_manual &&
	    __atomic_load_n(&qwz_mon_native_rx, __ATOMIC_ACQUIRE) != NULL &&
	    __atomic_load_n(&sc->sc_awdl_addr_valid, __ATOMIC_ACQUIRE) &&
	    !sc->mon_active && !sc->mon_coex_setup &&
	    qwz_radio_may(sc, QWZ_RADIO_OP_AWDL_START);
}

/*
 * W6, debug.qwz.nativesamechan (default 0 = off): the station's own channel, when AirDrop devices meet on it (44 or 149).
 * A cell there needs no visits: the radio is on that channel all the time (qwz_mon_reap and qwz_mon_native_tx_ready
 * test exactly this), so nothing is lost to channel changes and the station keeps its whole airtime. The cell beside
 * the station on 149 was chosen when the router sat on a channel no AirDrop device listens on; with the router on 44
 * the devices of the same network spend most of their schedule there and only 2 to 5 of 16 entries on 149.
 */
static int
qwz_mon_native_same_channel(struct qwz_softc *sc)
{
	struct ieee80211com *ic = &sc->sc_ic;
	int ch;

	if (qwz_nativesamechan == 0 || ic->ic_bss == NULL || ic->ic_bss->ni_chan == NULL)
		return 0;
	ch = ieee80211_chan2ieee(ic, ic->ic_bss->ni_chan);
	if ((ch != 44 && ch != 149) || !isset(ic->ic_chan_active, ch) ||
	    (ic->ic_channels[ch].ic_flags & (IEEE80211_CHAN_DFS | IEEE80211_CHAN_NOADHOC)))
		return 0;
	return ch;
}

/* Use only active channels that permit initiating traffic. The verified setup
 * is 149/HT20; 6 is the fallback, as for the Intel listener. */
static int
qwz_mon_native_auto_channel(struct qwz_softc *sc)
{
	struct ieee80211com *ic = &sc->sc_ic;
	if (!sc->mon_native_preferred_user) {	/* W6: only a channel chosen while running (debug.qwz.mon) comes first; the property list's default (149) does not */
		const int same = qwz_mon_native_same_channel(sc);

		if (same != 0)
			return same;
	}
	if (sc->mon_native_preferred_channel > 0) {
		const unsigned ch = (unsigned)sc->mon_native_preferred_channel;
		if (ch >= nitems(ic->ic_channels))
			return 0;
		const struct ieee80211_channel *c = &ic->ic_channels[ch];
		// An explicit native channel uses the existing manual tuning policy.
		// PASSIVE controls probe scanning; do not silently replace a requested
		// listener channel with 6. Firmware still accepts/rejects vdev/ROC/TX.
		return c->ic_freq != 0 && isset(ic->ic_chan_active, ch) &&
		    !(c->ic_flags & (IEEE80211_CHAN_DFS | IEEE80211_CHAN_NOADHOC)) ? (int)ch : 0;
	}
	const unsigned candidates[] = {(unsigned)sc->mon_native_preferred_channel, 149, 6};
	for (unsigned i = 0; i < nitems(candidates); ++i) {
		const unsigned ch = candidates[i];
		if (ch == 0 || ch >= nitems(ic->ic_channels))
			continue;
		const struct ieee80211_channel *c = &ic->ic_channels[ch];
		if (c->ic_freq != 0 && isset(ic->ic_chan_active, ch) &&
		    !(c->ic_flags & (IEEE80211_CHAN_PASSIVE | IEEE80211_CHAN_DFS | IEEE80211_CHAN_NOADHOC)))
			return (int)ch;
	}
	return 0;
}

void
qwz_mon_native_auto_tick(void)
{
	struct qwz_softc *sc = qwz_mon_sc;
	if (sc == NULL)
		return;
	qwz_mon_radio_rx_tick(sc);
	if (!sc->mon_native_auto || sc->mon_native_manual)
		return;
	if (sc->mon_active) {
		qwz_mon_native_state = sc->mon_native_owned ? "running" : "manual";
		return;
	}
	if (getnsecuptime() < sc->mon_native_pause_until_ns) {
		qwz_mon_native_state = "paused-for-wifi";
		return;
	}
	if (!qwz_mon_native_auto_allowed(sc)) {
		const struct ieee80211com *ic = &sc->sc_ic;
		qwz_mon_native_state = ic->ic_state != IEEE80211_S_RUN ? "waiting-for-wifi" :
		    !sc->sc_awdl_addr_valid ? "waiting-for-address" :
		    sc->scan.state != ATH11K_SCAN_IDLE || QWZ_WCL_SCAN_REQ(ic) || (ic->ic_flags & IEEE80211_F_BGSCAN) ? "waiting-for-scan" :
		    ic->ic_bss && ic->ic_bss->ni_rsnprotos && !ic->ic_bss->ni_port_valid ? "waiting-for-authorization" : "waiting-for-device";
		return;
	}
	const uint64_t now = getnsecuptime();
	if (now < sc->mon_native_next_ns)
		return;
	sc->mon_native_next_ns = now + 5000000000ULL;
	qwz_mon_native_state = "queued";
	__atomic_fetch_or(&sc->mon_coex_task_why, 8, __ATOMIC_ACQ_REL);
	task_add(systq, &sc->mon_coex_task);
}

/* systq worker, under the gate. Never wait for another ioctl's lock: it may
 * be doing a Wi-Fi transition. All prerequisites are checked again here. */
static void
qwz_mon_native_auto_start(struct qwz_softc *sc)
{
	if (!qwz_mon_native_auto_allowed(sc))
		return;
	if (rw_enter(&sc->ioctl_rwl, RW_WRITE | RW_NOSLEEP) != 0) {
		qwz_mon_native_state = "waiting-for-ioctl";
		return;
	}
	const int channel = qwz_mon_native_auto_channel(sc);
	if (channel == 0) {
		qwz_mon_native_state = "no-active-channel";
		rw_exit(&sc->ioctl_rwl);
		return;
	}
	qwz_moncoex = qwz_moncoexmcc = 1;
	qwz_moncoexjoin = 1;
	qwz_moncoexquota = qwz_moncoexfilter = 0;
	qwz_mon_flags = QWZ_MON_F_KEEP_FILTER | QWZ_MON_F_REO | QWZ_MON_F_AP;
	qwz_moncoexdwell = qwz_moncoexrest = 100;
	qwz_moncoexdwellflags = 7;
	/* W6: on the station's own channel by debug.qwz.nativesamechan the switch also says which form the cell takes: 1 its own 20 MHz channel, 2 a copy of the station's channel setting. A channel chosen by hand keeps debug.qwz.moncoexmode as it was set. */
	const int same = !sc->mon_native_preferred_user && channel == qwz_mon_native_same_channel(sc);
	if (same)
		qwz_moncoexmode = qwz_nativesamechan == 2 ? 0 : 1;
	const int result = qwz_mon_start(sc, channel);
	// Start releases the gate while awaiting firmware. Cancellation during
	// that wait must not leave an automatically created cell behind.
	if (result == 0 && (!sc->mon_native_auto || sc->mon_native_manual ||
	    getnsecuptime() < sc->mon_native_pause_until_ns ||
	    __atomic_load_n(&qwz_mon_native_rx, __ATOMIC_ACQUIRE) == NULL)) {
		qwz_mon_stop(sc);
		qwz_mon_native_state = "stopped";
	} else {
		sc->mon_native_owned = result == 0;
		qwz_mon_native_state = result == 0 ? "running" : "retrying";
	}
	printf("qwz: mon: native auto: channel %d start result %d (%s)%s\n", channel, result, qwz_mon_native_state,
	    !same ? "" : qwz_moncoexmode == 1 ? "; the station's own channel, 20 MHz cell (debug.qwz.nativesamechan)" :
	    "; the station's own channel, the station's channel setting (debug.qwz.nativesamechan)");
	rw_exit(&sc->ioctl_rwl);
}

/*
 * K5 (L1-C13 (5), C14): called once a second from qwz_watchdog, on the workloop thread (under the gate, may not sleep: everything slow is handed to
 * qwz_mon_coex_task_fn). While a coex cell runs: the cell stops when the station left RUN or its channel is no longer the cell's. After a coex cell
 * stopped (mon_coex_probe, 20 s): the station's received-frame counters (sc_stall_data_seen and sc_stall_mgmt_seen, the ones the data-stall watcher uses)
 * must move; if nothing arrived by 5 s while the station is in RUN, escalate once per cell: step 1 log (the null-data probe frame is NOT implemented, the
 * tree has no null-data sender), step 2 at 6 s restore the RX filter, step 3 at 8 s restart the station vdev, step 4 at 11 s mon_fw_dirty and init_task
 * (today's behaviour). debug.qwz.moncoexfw 1 never arms the probe: the old restart stays.
 */
void
qwz_mon_coex_probe(struct qwz_softc *sc)
{
	struct ieee80211com *ic;
	uint64_t now, el;
	uint32_t frames;

	if (sc == NULL || sc != qwz_mon_sc)
		return;
	ic = &sc->sc_ic;
	qwz_mon_radio_rx_tick(sc); /* Also drain restoration after native AWDL has stopped its timer. */
	if (sc->mon_active && sc->mon_coex) {
		if (sc->mon_coex_halt || sc->mon_coex_task_why != 0)
			return;
		if (ic->ic_state != IEEE80211_S_RUN || ic->ic_bss == NULL || ic->ic_bss->ni_chan == NULL ||
		    (qwz_moncoexmcc == 0 && ieee80211_chan2ieee(ic, ic->ic_bss->ni_chan) != sc->mon_chan)) {	/* F2-2: with mcc the channels differ by design */
			printf("qwz: mon: coex: the station left RUN or changed channel (state %d): stopping the cell\n", (int)ic->ic_state);
			__atomic_fetch_or(&sc->mon_coex_task_why, 1, __ATOMIC_ACQ_REL);
			task_add(systq, &sc->mon_coex_task);
		}
		return;
	}
	if (!sc->mon_coex_probe)
		return;
	if (sc->mon_active || ic->ic_state != IEEE80211_S_RUN || !sc->fw_initialized || QWZ_CRASHED(sc)) {
		sc->mon_coex_probe = 0;
		return;
	}
	now = getnsecuptime();
	el = (now - sc->mon_coex_stopped_ns) / 1000000ULL;
	frames = (sc->sc_stall_data_seen - qwz_mon_probe_data0) + (sc->sc_stall_mgmt_seen - qwz_mon_probe_mgmt0);
	if (frames != 0) {
		printf("qwz: mon: coex: station frames since stop %u after %llu ms: the station hears (escalation step %d)\n", frames,
		    (unsigned long long)el, qwz_mon_probe_step);
		sc->mon_coex_probe = 0;
		return;
	}
	if (el >= 20000) {
		printf("qwz: mon: coex: station silent for 20 s after the cell stop (escalation step %d), probe ends\n", qwz_mon_probe_step);
		sc->mon_coex_probe = 0;
		return;
	}
	if (qwz_mon_probe_step == 0 && el >= 5000) {
		qwz_mon_probe_step = 1;
		printf("qwz: mon: coex: station silent after cell stop (%llu ms, 0 frames); probe frame not implemented (no null-data sender in this tree)\n", (unsigned long long)el);
	} else if (qwz_mon_probe_step == 1 && el >= 6000) {
		qwz_mon_probe_step = 2;
		__atomic_fetch_or(&sc->mon_coex_task_why, 2, __ATOMIC_ACQ_REL);
		task_add(systq, &sc->mon_coex_task);
	} else if (qwz_mon_probe_step == 2 && el >= 8000) {
		qwz_mon_probe_step = 3;
		__atomic_fetch_or(&sc->mon_coex_task_why, 4, __ATOMIC_ACQ_REL);
		task_add(systq, &sc->mon_coex_task);
	} else if (qwz_mon_probe_step == 3 && el >= 11000) {
		qwz_mon_probe_step = 4;
		printf("qwz: mon: coex: step 4: still silent after %llu ms: firmware restart queued (mon_fw_dirty, init_task)\n", (unsigned long long)el);
		sc->mon_fw_dirty = 1;
		sc->mon_coex_probe = 0;
		task_add(systq, &sc->init_task);
	}
}

static int
qwz_mon_set_kind(int chan, int user)
{
	IOCommandGate *gate = qwz_compat_gate();
	int err = ENXIO;

	if (gate == NULL || qwz_mon_sc == NULL)
		return ENXIO;
	if (chan < 0 || (chan != 0 && qwz_mon_chan_freq(chan) == 0))
		return EINVAL;
	gate->runAction(qwz_mon_gated, (void *)(intptr_t)chan, &err, user ? (void *)1 : NULL);
	return err;
}

int
qwz_mon_set(int chan)
{
	return qwz_mon_set_kind(chan, 0);
}

int
qwz_mon_user_set(int chan)
{
	return qwz_mon_set_kind(chan, 1);
}

static IOReturn
qwz_mon_tx_gated(OSObject *, void *arg0, void *arg1, void *, void *)
{
	struct qwz_softc *sc = qwz_mon_sc;
	int ops = (int)(intptr_t)arg0, *errp = (int *)arg1, ret = 0;

	if (sc == NULL) {
		*errp = ENXIO;
		return kIOReturnSuccess;
	}
	qwz_mon_tx_mode = ops & 2;
	if (ops & 1)
		ret = qwz_mon_tx_copy(sc, qwz_bcast);
	if ((ops & 4) && ret == 0)
		ret = qwz_mon_tx_copy(sc, mon_psf_src);
	if (ops & 5)
		printf("qwz: mon: tx: ops 0x%x -> %d (psf %zu bytes from %s)\n", ops, ret,
		    mon_psf_len, ether_sprintf(mon_psf_src));
	*errp = ret;
	return kIOReturnSuccess;
}

int
qwz_mon_tx(int ops)
{
	IOCommandGate *gate = qwz_compat_gate();
	int err = ENXIO;

	if (gate == NULL || qwz_mon_sc == NULL)
		return ENXIO;
	gate->runAction(qwz_mon_tx_gated, (void *)(intptr_t)ops, &err);
	return err;
}

void
qwz_mon_mac_str(char *out, size_t len)
{
	struct qwz_softc *sc = qwz_mon_sc;
	const uint8_t *m;

	if (sc == NULL) {
		snprintf(out, len, "00:00:00:00:00:00");
		return;
	}
	m = sc->mon_active ? sc->sc_monvif.vdev_addr : sc->mac_addr;
	snprintf(out, len, "%02x:%02x:%02x:%02x:%02x:%02x", m[0], m[1], m[2], m[3], m[4], m[5]);
}

int
qwz_mon_status(void)
{
	struct qwz_softc *sc = qwz_mon_sc;

	return (sc != NULL && sc->mon_active) ? sc->mon_chan : 0;
}
