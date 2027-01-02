// SPDX-License-Identifier: MIT
// Qualcomm HCI policy for the existing IntelBTPatcher hook. No synthetic events.
#pragma once
#include <stdint.h>
#include <stddef.h>

namespace QcaBluetooth {
static constexpr size_t MaxCommandBytes = 258;
inline bool supportedBuild(const char *build) {
    const char *known[] = {"25G332", "25G342", "25G429", "25G450"};
    if (!build) return false;
    for (const char *candidate : known) {
        size_t i = 0;
        while (candidate[i] && candidate[i] == build[i]) ++i;
        if (!candidate[i] && !build[i]) return true;
    }
    return false;
}
enum class BuildGate { KernelTag, OsBuild, UnsupportedKernel, UnsupportedBuild };
inline bool verifiedKernel(const char *kernel) {
    // Signed Tahoe kernel collections: 25G332/25G342 and 25G429/25G450 (macOS 26.7.4/26.7.5).
    const char *tags[] = {
        "xnu-12377.161.15.701.48~2/RELEASE_X86_64",
        "xnu-12377.161.15.702.20~3/RELEASE_X86_64",
    };
    if (!kernel) return false;
    for (const char *p = kernel; *p; ++p) {
        for (const char *tag : tags) {
            size_t i = 0;
            while (tag[i] && p[i] == tag[i]) ++i;
            if (!tag[i] && (!p[i] || p[i] == '\n')) return true;
        }
    }
    return false;
}
inline BuildGate buildGate(const char *kernel, const char *build) {
    if (!verifiedKernel(kernel)) return BuildGate::UnsupportedKernel;
    // launchd/user space may not have filled kern.osversion when Lilu starts.
    // The exact kernel fingerprint is the early-boot fallback, never the major version.
    if (!build || !*build) return BuildGate::KernelTag;
    return supportedBuild(build) ? BuildGate::OsBuild : BuildGate::UnsupportedBuild;
}
inline bool allowed(BuildGate gate) {
    return gate == BuildGate::KernelTag || gate == BuildGate::OsBuild;
}
inline const char *gateReason(BuildGate gate) {
    switch (gate) {
    case BuildGate::KernelTag: return "verified-kernel-tag";
    case BuildGate::OsBuild: return "verified-os-build-and-kernel";
    case BuildGate::UnsupportedKernel: return "unsupported-kernel";
    case BuildGate::UnsupportedBuild: return "unsupported-os-build";
    }
    return "unknown";
}
inline bool targetDevice(uint32_t vendor, uint32_t product) {
    // Qualcomm WCN7850 and WCN6855 USB Bluetooth controllers.
    return (vendor == 0x0489 && (product == 0xe10a || product == 0xe0c8 ||
                                 product == 0xe0d0 || product == 0xe0e2)) ||
           (vendor == 0x04ca && product == 0x3a26) ||
           (vendor == 0x0cf3 && product == 0xe600) ||
           (vendor == 0x13d3 && (product == 0x3566 || product == 0x3567));
}
inline bool command(const uint8_t *bytes, size_t size) {
    return bytes && size >= 3 && size == size_t(bytes[2]) + 3;
}
inline uint16_t opcode(const uint8_t *bytes) {
    return uint16_t(bytes[0]) | uint16_t(bytes[1]) << 8;
}
inline bool scanAddress(const uint8_t *address) {
    const uint8_t fixed[] = {0x94, 0x50, 0x64, 0xd0, 0x78, 0x6b};
    for (size_t i = 0; i < 6; ++i)
        if (address[i] != fixed[i]) return false;
    return true;
}
struct State {
    uint8_t general[6] {};
    uint8_t addresses[32][6] {};
    uint32_t knownSets {};
    uint32_t addressedSets {};
    uint32_t existingSets {};
    uint32_t randomSets {};
    uint32_t pendingEnable {};
    bool haveGeneral {};
    bool scanInitialized {};
};
struct Action {
    uint8_t bytes[10] {};
    size_t size {};
};
struct EnablePlan {
    Action addresses[32] {};
    size_t count {};
};
inline void copyAddress(uint8_t *to, const uint8_t *from) {
    for (size_t i = 0; i < 6; ++i) to[i] = from[i];
}
// Called after a synchronous submission or an asynchronous USB completion succeeds.
// Submission is not an HCI acknowledgement; counters must not claim otherwise.
inline Action submitted(State &state, const uint8_t *bytes, size_t size) {
    Action action {};
    if (!command(bytes, size)) return action;
    switch (opcode(bytes)) {
    case 0x0c03: // HCI Reset
        state = State{};
        break;
    case 0x2005: // LE Set Random Address
        if (size == 9 && !scanAddress(bytes + 3)) {
            copyAddress(state.general, bytes + 3);
            state.haveGeneral = true;
        }
        break;
    case 0x2035: // LE Set Advertising Set Random Address
        // macOS may send this before creating the set; remember and replay after 0x2036.
        if (size == 10 && bytes[3] < 32 && !scanAddress(bytes + 4)) {
            copyAddress(state.addresses[bytes[3]], bytes + 4);
            state.knownSets |= uint32_t(1) << bytes[3];
            if (state.existingSets & (uint32_t(1) << bytes[3]))
                state.pendingEnable &= ~(uint32_t(1) << bytes[3]);
        }
        break;
    case 0x2036: // LE Set Extended Advertising Parameters
        if (size == 28 && bytes[3] < 32) {
            const uint32_t bit = uint32_t(1) << bytes[3];
            state.existingSets |= bit;
            if (bytes[13] == 1) state.randomSets |= bit;
            else {
                state.randomSets &= ~bit;
                state.pendingEnable &= ~bit;
            }
        }
        if (size == 28 && bytes[3] < 32 && bytes[13] == 1) {
            const uint32_t bit = uint32_t(1) << bytes[3];
            if (!(state.addressedSets & bit) && ((state.knownSets & bit) || state.haveGeneral)) {
                action.bytes[0] = 0x35;
                action.bytes[1] = 0x20;
                action.bytes[2] = 7;
                action.bytes[3] = bytes[3];
                copyAddress(action.bytes + 4, (state.knownSets & bit) ? state.addresses[bytes[3]] : state.general);
                action.size = 10;
                state.pendingEnable |= bit;
            }
        }
        break;
    case 0x203c: // LE Remove Advertising Set
        if (size == 4 && bytes[3] < 32) {
            const uint32_t bit = uint32_t(1) << bytes[3];
            state.knownSets &= ~bit;
            state.addressedSets &= ~bit;
            state.existingSets &= ~bit;
            state.randomSets &= ~bit;
            state.pendingEnable &= ~bit;
            for (auto &b : state.addresses[bytes[3]]) b = 0;
        }
        break;
    case 0x203d: // LE Clear Advertising Sets
        state.knownSets = state.addressedSets = 0;
        state.existingSets = state.randomSets = state.pendingEnable = 0;
        for (auto &address : state.addresses)
            for (auto &b : address) b = 0;
        break;
    default: break;
    }
    return action;
}
inline void addressSubmitted(State &state, const Action &action) {
    if (action.size == 10 && action.bytes[3] < 32)
        state.addressedSets |= uint32_t(1) << action.bytes[3];
}
inline bool changesAdvertising(const uint8_t *bytes, size_t size) {
    if (!command(bytes, size)) return false;
    switch (opcode(bytes)) {
    case 0x0c03: return size == 3;
    case 0x2005: return size == 9;
    case 0x2035: return size == 10;
    case 0x2036: return size == 28;
    case 0x203c: return size == 4;
    case 0x203d: return size == 3;
    default: return false;
    }
}
inline EnablePlan beforeEnable(const State &state, const uint8_t *bytes, size_t size) {
    EnablePlan plan {};
    if (!command(bytes, size) || opcode(bytes) != 0x2039 || size < 5 ||
        bytes[3] != 1 || !bytes[4] || size != size_t(5) + size_t(bytes[4]) * 4)
        return plan;
    uint32_t seen = 0;
    for (size_t index = 0; index < bytes[4]; ++index) {
        const uint8_t handle = bytes[5 + index * 4];
        if (handle > 0xef) return EnablePlan{};
        for (size_t previous = 0; previous < index; ++previous)
            if (bytes[5 + previous * 4] == handle) return EnablePlan{};
        if (handle >= 32) continue;
        const uint32_t bit = uint32_t(1) << handle;
        if ((seen & bit) || !(state.pendingEnable & state.existingSets & state.randomSets & bit))
            continue;
        seen |= bit;
        if (!(state.knownSets & bit) && !state.haveGeneral) continue;
        auto &action = plan.addresses[plan.count++];
        action.bytes[0] = 0x35;
        action.bytes[1] = 0x20;
        action.bytes[2] = 7;
        action.bytes[3] = handle;
        copyAddress(action.bytes + 4, (state.knownSets & bit) ? state.addresses[handle] : state.general);
        action.size = 10;
    }
    return plan;
}
inline void enableSubmitted(State &state, const EnablePlan &plan, uint32_t prepared) {
    for (size_t index = 0; index < plan.count; ++index) {
        const auto &action = plan.addresses[index];
        const uint8_t handle = action.bytes[3];
        if (action.size != 10 || handle >= 32) continue;
        const uint32_t bit = uint32_t(1) << handle;
        if (!(prepared & state.pendingEnable & state.existingSets & state.randomSets & bit)) continue;
        const uint8_t *current = state.knownSets & bit ? state.addresses[handle] : state.general;
        if (!(state.knownSets & bit) && !state.haveGeneral) continue;
        bool same = true;
        for (size_t addressByte = 0; addressByte < 6; ++addressByte)
            if (current[addressByte] != action.bytes[4 + addressByte]) same = false;
        if (same) {
            state.pendingEnable &= ~bit;
            state.addressedSets |= bit;
        }
    }
}
inline bool disableDuplicateFilter(uint8_t *bytes, size_t size) {
    if (!command(bytes, size) || opcode(bytes) != 0x2042 || size != 9 ||
        bytes[3] != 1 || !bytes[4] || bytes[4] > 2)
        return false;
    const uint32_t duration = uint32_t(bytes[5]) | uint32_t(bytes[6]) << 8;
    const uint32_t period = uint32_t(bytes[7]) | uint32_t(bytes[8]) << 8;
    if ((bytes[4] == 2 && (!duration || !period)) ||
        (period && duration >= period * 128U)) return false;
    bytes[4] = 0;
    return true;
}
inline bool relaxScanPair(uint8_t *intervalBytes, const uint8_t *windowBytes) {
    // Bluetooth Core Spec scan interval/window units are 0.625 ms slots.
    // Relax continuous background scans (interval >= 100 ms / 160 slots, such as
    // macOS's 30 ms / 300 ms 10% Continuity scan) to <= 5% duty cycle (at least
    // 600 ms / 960 slots, capped at 1000 ms / 1600 slots) so Classic A2DP audio
    // on shared-radio WCN6855 controllers is not starved by BLE scan bursts.
    // Short foreground discovery/pairing bursts (interval < 100 ms) stay untouched.
    const uint16_t interval = uint16_t(intervalBytes[0]) | uint16_t(intervalBytes[1]) << 8;
    const uint16_t window = uint16_t(windowBytes[0]) | uint16_t(windowBytes[1]) << 8;
    if (window < 4 || interval < 160 || window > interval) return false;
    uint32_t target = uint32_t(window) * 20U;
    if (target < 960U) target = 960U;
    if (target > 1600U) target = 1600U;
    if (interval >= target) return false;
    intervalBytes[0] = uint8_t(target & 0xffU);
    intervalBytes[1] = uint8_t((target >> 8) & 0xffU);
    return true;
}
inline bool relaxScanDutyCycle(uint8_t *bytes, size_t size) {
    if (!command(bytes, size)) return false;
    const uint16_t op = opcode(bytes);
    if (op == 0x200b) { // LE Set Scan Parameters
        if (size != 10) return false;
        return relaxScanPair(bytes + 4, bytes + 6);
    }
    if (op == 0x2041) { // LE Set Extended Scan Parameters
        if (size < 6) return false;
        const uint8_t phys = bytes[5];
        if (!phys || (phys & ~0x05U)) return false;
        const size_t phyCount = size_t((phys & 0x01U) != 0) + size_t((phys & 0x04U) != 0);
        if (size != 6 + phyCount * 5) return false;
        bool changed = false;
        for (size_t i = 0; i < phyCount; ++i) {
            const size_t off = 6 + i * 5;
            if (relaxScanPair(bytes + off + 1, bytes + off + 3))
                changed = true;
        }
        return changed;
    }
    return false;
}
inline bool needsScanAddress(const State &state, const uint8_t *bytes, size_t size) {
    return command(bytes, size) && opcode(bytes) == 0x200b && size == 10 && !state.scanInitialized;
}
inline bool widenEventMask(uint8_t *bytes, size_t size) {
    if (!command(bytes, size) || opcode(bytes) != 0x2001 || size != 11) return false;
    // Keep all requested bits, add Connection Parameter Request, Data Length Change,
    // Enhanced Connection Complete, PHY Update Complete and Extended Advertising
    // Report (bits 5, 6, 9, 11, 12). Extended Create Connection (0x2043), enabled
    // by our bluetoothd path, completes through the enhanced event (0x0a).
    const bool changed = (bytes[3] & 0x60) != 0x60 || (bytes[4] & 0x1a) != 0x1a;
    bytes[3] |= 0x60;
    bytes[4] |= 0x1a;
    return changed;
}
}
