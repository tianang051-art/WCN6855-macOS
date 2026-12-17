#!/usr/bin/env python3
"""Regression checks for hardening items ported from f0xeri/qwz-macos review:
1. LMAC SRNG shadow pointer zeroing in qwz_hal_srng_setup().
2. Physical contiguity, alignment, and <4 GB validation in qwz_alloc_low().
3. VHT SU beamformee (WMI_VDEV_PARAM_TXBF) and HE MU/OFDMA (WMI_VDEV_PARAM_SET_HEMU_MODE).
4. 5 GHz 80 MHz 4-channel block validation (qwz_vht_check_80mhz) & regulatory checks.
5. KASSERT routing through qwz_rassert_hit() (debug.qwz.softassert).
"""
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]
QWZ_C = (ROOT / "qwz" / "qwz.c").read_text()
COMPAT_CPP = (ROOT / "qwz" / "qwz_compat.cpp").read_text()
COMPAT_H = (ROOT / "qwz" / "qwz_compat.h").read_text()


def extract_func(src: str, name: str) -> str:
    m = re.search(rf"^{re.escape(name)}\([^;]*?\)\n\{{", src, re.M)
    assert m, f"function {name} not found"
    i = m.end() - 1
    depth = 0
    for j in range(i, len(src)):
        if src[j] == "{":
            depth += 1
        elif src[j] == "}":
            depth -= 1
            if depth == 0:
                return src[m.start():j + 1]
    raise AssertionError(f"unterminated function {name}")


def test_lmac_srng_shadow_zero():
    fn = extract_func(QWZ_C, "qwz_hal_srng_setup")
    assert "if (srng_config->lmac_ring)" in fn
    lmac_part = fn.split("if (srng_config->lmac_ring)", 1)[1].split("qwz_hal_srng_hw_init", 1)[0]
    assert "*srng->u.src_ring.tp_addr = 0;" in lmac_part
    assert "*srng->u.src_ring.hp_addr = 0;" in lmac_part
    assert "*srng->u.dst_ring.hp_addr = 0;" in lmac_part
    assert "*srng->u.dst_ring.tp_addr = 0;" in lmac_part


def test_dma_alloc_low_validation():
    fn = extract_func(COMPAT_CPP, "qwz_alloc_low")
    assert "for (off = 0; off < size; off += seglen)" in fn
    assert "seg != base + off" in fn
    assert "base + size - 1 > limit" in fn
    assert "(base & (align - 1)) != 0" in fn
    assert "va == NULL" in fn


def test_txbf_and_he_mode():
    txbf = extract_func(QWZ_C, "qwz_mac_set_txbf_conf")
    assert "WMI_VDEV_PARAM_TXBF_SU_TX_BFEE" in txbf
    assert "WMI_VDEV_PARAM_TXBF" in txbf
    he = extract_func(QWZ_C, "qwz_mac_set_he_mode")
    assert "WMI_VDEV_PARAM_SET_HEMU_MODE" in he
    assert "HE_MODE_DL_OFDMA | HE_MODE_UL_OFDMA" in he
    assert "HE_MODE_SU_TX_BFEE" in he
    run = extract_func(QWZ_C, "qwz_run")
    pos_he = run.find("qwz_mac_set_he_mode(")
    pos_assoc = run.find("qwz_wmi_send_peer_assoc_cmd(")
    assert pos_he != -1 and pos_assoc != -1 and pos_he < pos_assoc


def test_vht80_block_validation():
    init_ch = extract_func(QWZ_C, "qwz_init_channels")
    assert "REGULATORY_CHAN_NO_80MHZ" in init_ch
    assert "rule->max_bw >= 80" in init_ch
    assert "qwz_vht_check_80mhz(sc);" in init_ch
    world = extract_func(QWZ_C, "qwz_init_channels_world")
    assert "qwz_vht_check_80mhz(sc);" in world
    chk = extract_func(QWZ_C, "qwz_vht_check_80mhz")
    assert "chan->ic_flags &= ~IEEE80211_CHAN_VHT80;" in chk


def test_kassert_softassert():
    assert re.search(r"#define\s+KASSERT\(e\).*qwz_rassert_hit\(", COMPAT_H), \
        "KASSERT should route through qwz_rassert_hit()"


def main():
    for fn in (
        test_lmac_srng_shadow_zero,
        test_dma_alloc_low_validation,
        test_txbf_and_he_mode,
        test_vht80_block_validation,
        test_kassert_softassert,
    ):
        fn()
        print(f"PASS: {fn.__name__}")


if __name__ == "__main__":
    main()
