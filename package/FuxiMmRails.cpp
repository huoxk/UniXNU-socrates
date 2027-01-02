/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Shared refcounted SM8550 MMCX/MXC/MM1/MM0 RPMh rail and display-sleep controller.
 * Ported from UniXNU-fuxi FuxiMmRails.cpp for socrates (SM8550, 1440x3200 @120Hz):
 * - fuxi_mm_display_sleep(1): parks disp_cc_mdss_mdp_cmd_rcgr on 19.2 MHz CXO, puts
 *   disp_cc_pll0 into standby, lowers MM0 (MNOC display bus) to minimum non-zero vote (1, 1),
 *   and drops mmcx.lvl -> LowSvs and mxc.lvl -> Retention via APPS_RSC TCS 2 under AppsSmmuLock.
 * - fuxi_mm_display_sleep(0): restores mxc.lvl & mmcx.lvl -> Nominal, restores MM0 active
 *   display bandwidth vote, relocks disp_cc_pll0 and restores disp_cc_mdss_mdp_cmd_rcgr. */
#include <IOKit/IOLib.h>
#include <IOKit/IODeviceMemory.h>
#include <sys/errno.h>
#include <string.h>
#include "AppsSmmuLock.h"
#include "FuxiMmRails.h"
extern "C" {
#include "QcomRpmh.h"
extern volatile uint32_t native_legacy_panel_off __attribute__((weak_import));
}

namespace {
constexpr uint64_t kRscBase = 0x17a20000ull;
constexpr uint64_t kRscSize = 0x10000ull;
constexpr uint64_t kCmdDbBase = 0x81c60000ull;
constexpr uint64_t kCmdDbSize = 0x20000ull;
constexpr uint32_t kRscTcsOffset = 0xd00u;
constexpr unsigned kOwnedTcs = 2u;       // Shared under AppsSmmuLock with CpuFreq/Audio/SDX70
constexpr uint32_t kLevelRetention = 16u, kLevelMinSvs = 48u, kLevelLowSvs = 64u, kLevelSvs = 128u, kLevelSvsL1 = 192u, kLevelNominal = 256u;

// socrates 1440x3200 @120Hz active display MNOC bandwidth (kB/s), matching kalama-sde.dtsi qcom,sde-ib-bw-vote.
constexpr uint64_t kDisplayAvgKbps = 2211840ull;   // 1440 * 3200 * 120 * 4 / 1000
constexpr uint64_t kDisplayPeakKbps = 2500000ull;
constexpr uint32_t kMm0VoteMask = 0x3fffu;
constexpr uint32_t kMm0SleepCmd = (1u << 30) | (1u << 29) | (1u << 14) | 1u;   // commit=1, valid=1, x=1, y=1

struct MmWindow {
    IOMemoryMap *map;
    volatile uint8_t *va;
};

struct MmRailsCtx {
    MmWindow rsc;
    QcomRscLayout layout;
    uint32_t mmcxAddr;
    uint32_t mmcxNom;
    uint32_t mxcAddr;
    uint32_t mxcNom;
    uint32_t mm1Addr;
    uint32_t mm0Addr;
    uint32_t mm0ActiveCmd;
    bool haveMm0;
    QcomRpmhResource mmcx, mxc;
    uint32_t idleLevel;
    bool initialized;
    bool cameraTop;
    FuxiMmRailState state;
} gMm;

void barrier() { __asm__ volatile("dsb sy" ::: "memory"); }
uint32_t rd32(const MmWindow &w, uint32_t off) { return *reinterpret_cast<volatile uint32_t *>(w.va + off); }
void wr32(const MmWindow &w, uint32_t off, uint32_t val) {
    *reinterpret_cast<volatile uint32_t *>(w.va + off) = val;
    barrier();
}

bool mapWindow(MmWindow &w, uint64_t base, uint64_t size) {
    IODeviceMemory *mem = IODeviceMemory::withRange(base, size);
    w.map = mem ? mem->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    if (mem) mem->release();
    w.va = w.map ? reinterpret_cast<volatile uint8_t *>(w.map->getVirtualAddress()) : nullptr;
    return w.va != nullptr;
}

void unmapWindow(MmWindow &w) {
    if (w.map) w.map->release();
    w = {};
}

uint32_t encodeMm0ActiveCmd(const QcomRpmhBcm &bcm) {
    // qns_mem_noc_hf: channels=2, buswidth=32, vote_scale=1000 (FuxiIccKalama.h).
    auto div1 = [](uint64_t v, uint32_t d) -> uint64_t { return v && v < d ? 1u : (d ? v / d : 0u); };
    const uint64_t a = div1(kDisplayAvgKbps * bcm.width, 32u * 2u);
    const uint64_t p = div1(kDisplayPeakKbps * bcm.width, 32u);
    uint64_t x = div1(a * 1000ull, bcm.unit);
    uint64_t y = div1(p * 1000ull, bcm.unit);
    if (x > kMm0VoteMask) x = kMm0VoteMask;
    if (y > kMm0VoteMask) y = kMm0VoteMask;
    if (!x && !y) x = y = 1u;
    return (1u << 30) | (1u << 29) | (static_cast<uint32_t>(x) << 14) | static_cast<uint32_t>(y);
}

bool ensureResourcesLocked() {
    if (gMm.initialized) return true;
    uint8_t *db = static_cast<uint8_t *>(IOMallocData(kCmdDbSize));
    MmWindow dbw = {};
    bool ok = db && mapWindow(dbw, kCmdDbBase, kCmdDbSize) &&
              (gMm.rsc.va || mapWindow(gMm.rsc, kRscBase, kRscSize));
    if (ok) {
        for (uint32_t i = 0; i < kCmdDbSize; i += 4u) {
            const uint32_t word = rd32(dbw, i);
            memcpy(db + i, &word, sizeof(word));
        }
        gMm.layout = qcom_rsc_layout(rd32(gMm.rsc, 0u));
        QcomRpmhResource mmcx = {}, mxc = {}, mm1 = {};
        QcomRpmhBcm mm0 = {};
        uint32_t mmcxLvl = 0u, mxcLvl = 0u;
        const bool haveMmcx = !qcom_cmd_db_find(db, kCmdDbSize, "mmcx.lvl", &mmcx) &&
                              !qcom_rpmh_level_index(&mmcx, kLevelNominal, &mmcxLvl);
        const bool haveMxc = !qcom_cmd_db_find(db, kCmdDbSize, "mxc.lvl", &mxc) &&
                             !qcom_rpmh_level_index(&mxc, kLevelNominal, &mxcLvl);
        const bool haveMm1 = !qcom_cmd_db_find(db, kCmdDbSize, "MM1", &mm1);
        ok = haveMmcx && haveMxc && haveMm1;
        if (ok) {
            gMm.mmcxAddr = mmcx.address;
            gMm.mmcxNom = mmcxLvl;
            gMm.mxcAddr = mxc.address;
            gMm.mxcNom = mxcLvl;
            gMm.mm1Addr = mm1.address;
            gMm.mmcx = mmcx;
            gMm.mxc = mxc;
            if (!qcom_cmd_db_bcm(db, kCmdDbSize, "MM0", &mm0)) {
                gMm.mm0Addr = mm0.address;
                gMm.mm0ActiveCmd = encodeMm0ActiveCmd(mm0);
                gMm.haveMm0 = true;
            }
            gMm.initialized = true;
        }
    }
    unmapWindow(dbw);
    if (db) IOFreeData(db, kCmdDbSize);
    return ok;
}

bool sendActiveOneLocked(uint32_t address, uint32_t value) {
    if (!gMm.rsc.va) return false;
    wr32(gMm.rsc, kRscTcsOffset, rd32(gMm.rsc, kRscTcsOffset) & ~(1u << kOwnedTcs));
    QcomRpmhWrite writes[16];
    const unsigned n = qcom_rpmh_active_request(&gMm.layout, kOwnedTcs, &address, &value, 1u, writes, 16u);
    if (!n) return false;
    for (unsigned i = 0; i < n; ++i) wr32(gMm.rsc, kRscTcsOffset + writes[i].offset, writes[i].value);
    const uint32_t bit = 1u << kOwnedTcs;
    const uint32_t cmdStatusOff = gMm.layout.tcs_stride * kOwnedTcs + gMm.layout.cmd_data + 4u;
    bool done = false;
    for (unsigned ms = 0; ms < 50u; ++ms) {
        if ((rd32(gMm.rsc, kRscTcsOffset + gMm.layout.irq_status) & bit) != 0u ||
            (rd32(gMm.rsc, kRscTcsOffset + cmdStatusOff) & (1u << 16)) != 0u) {
            done = true;
            break;
        }
        IOSleep(1);
    }
    const unsigned m = qcom_rpmh_finish(&gMm.layout, kOwnedTcs, writes, 16u);
    for (unsigned i = 0; i < m; ++i) wr32(gMm.rsc, kRscTcsOffset + writes[i].offset, writes[i].value);
    return done;
}

struct DisplayClock {uint32_t cfg, l, alpha, vcoKhz, khz;};
bool readDisplayClock(DisplayClock &c) {
    MmWindow cc = {};
    if (!mapWindow(cc, 0xaf00000ull, 0xa000)) return false;
    c.cfg = rd32(cc, 0x80dc);
    const uint32_t src = c.cfg >> 8 & 7, pll = src == 1 ? 0 : 0x1000, div2 = (c.cfg & 0x1f) + 1;
    c.l = rd32(cc, pll + 0x10);
    c.alpha = rd32(cc, pll + 0x14) & 0xffff;
    c.vcoKhz = 19200 * (c.l & 0xffff) + (uint32_t)((uint64_t)19200 * c.alpha >> 16);
    c.khz = src == 0 ? 19200 : (uint32_t)((uint64_t)(src == 6 ? c.vcoKhz / 2 : c.vcoKhz) * 2 / (div2 > 1 ? div2 : 2));
    unmapWindow(cc);
    return true;
}

uint32_t displayLevel() {
    DisplayClock c = {};
    if (!readDisplayClock(c)) return kLevelNominal;
    const uint32_t core = c.khz <= 200000 ? kLevelLowSvs : c.khz <= 325000 ? kLevelSvs : c.khz <= 375000 ? kLevelSvsL1 : kLevelNominal;
    const uint32_t pll = c.vcoKhz <= 615000 ? kLevelLowSvs : c.vcoKhz <= 1100000 ? kLevelSvs : c.vcoKhz <= 1600000 ? kLevelSvsL1 : kLevelNominal;
    return core > pll ? core : pll;
}

bool voteIdleLocked(bool idle) {
    const uint32_t level = idle ? displayLevel() : kLevelNominal;
    uint32_t mmcx = 0, mxc = 0;
    // Keep mxc.lvl at >= kLevelMinSvs (48) on socrates so DPU9 / DSI0 PHY never lose register state
    // (dropping to kLevelRetention=16 without re-initializing M11/DSI0 causes garbled display on wake).
    if (qcom_rpmh_level_index(&gMm.mmcx, level, &mmcx) ||
        qcom_rpmh_level_index(&gMm.mxc, !idle ? kLevelNominal : kLevelMinSvs, &mxc)) return false;
    const bool ok = idle ? sendActiveOneLocked(gMm.mmcxAddr, mmcx) && sendActiveOneLocked(gMm.mxcAddr, mxc)
                         : sendActiveOneLocked(gMm.mxcAddr, mxc) && sendActiveOneLocked(gMm.mmcxAddr, mmcx);
    gMm.idleLevel = idle && ok ? level : 0;
    return ok;
}

uint32_t gIdleRails;
bool gDisplayAsleep;
constexpr uint32_t kMdpCmd = 0x80d8, kMdpCfg = 0x80dc, kPllMode = 0x0, kPllOpmode = 0x4, kPllUser = 0x18;
constexpr uint32_t kCmdUpdate = 1u << 0, kCmdRootEn = 1u << 1, kCmdRootOff = 1u << 31;
constexpr uint32_t kCfgFields = 0x371f;
constexpr uint32_t kCfgCxo = 1;
constexpr uint32_t kPllOutCtrl = 1u << 0, kPllResetN = 1u << 2, kPllLock = 1u << 31, kPllOutputs = 7, kPllFsmVote = 1u << 25;
uint32_t gDisplayCfg;
bool gDisplayPll;

bool configureCoreClock(const MmWindow &cc, uint32_t cfg) {
    auto poll = [&](uint32_t bit) {
        for (unsigned us = 0; us < 500; ++us) {if (!(rd32(cc, kMdpCmd) & bit)) return true; IODelay(1);}
        return false;
    };
    wr32(cc, kMdpCmd, rd32(cc, kMdpCmd) | kCmdRootEn);
    bool ok = poll(kCmdRootOff);
    if (ok) {
        wr32(cc, kMdpCfg, (rd32(cc, kMdpCfg) & ~kCfgFields) | cfg);
        wr32(cc, kMdpCmd, rd32(cc, kMdpCmd) | kCmdUpdate);
        ok = poll(kCmdUpdate);
    }
    wr32(cc, kMdpCmd, rd32(cc, kMdpCmd) & ~kCmdRootEn);
    return ok;
}

int parkDisplayClock() {
    MmWindow cc = {};
    if (!mapWindow(cc, 0xaf00000ull, 0xa000)) return -ENOMEM;
    const uint32_t cfg = rd32(cc, kMdpCfg) & kCfgFields;
    int error = (cfg >> 8 & 7) == 1 ? 0 : -ENODEV;
    if (!error && !configureCoreClock(cc, kCfgCxo)) error = -EBUSY;
    if (!error) {
        gDisplayCfg = cfg;
        const uint32_t user = rd32(cc, kPllUser);
        if (!(user & kPllFsmVote)) {
            wr32(cc, kPllMode, rd32(cc, kPllMode) & ~kPllOutCtrl);
            wr32(cc, kPllUser, user & ~kPllOutputs);
            wr32(cc, kPllOpmode, 0);
            gDisplayPll = true;
        }
    }
    unmapWindow(cc);
    return error;
}

int restoreDisplayClock() {
    if (!gDisplayCfg) return 0;
    MmWindow cc = {};
    if (!mapWindow(cc, 0xaf00000ull, 0xa000)) return -ENOMEM;
    int error = 0;
    if (gDisplayPll) {
        wr32(cc, kPllMode, rd32(cc, kPllMode) | kPllResetN);
        wr32(cc, kPllOpmode, 1);
        for (unsigned us = 0; us < 200 && !(rd32(cc, kPllMode) & kPllLock); ++us) IODelay(1);
        if (!(rd32(cc, kPllMode) & kPllLock)) {
            error = -ETIMEDOUT;
        } else {
            wr32(cc, kPllUser, rd32(cc, kPllUser) | kPllOutputs);
            wr32(cc, kPllMode, rd32(cc, kPllMode) | kPllOutCtrl);
            gDisplayPll = false;
        }
    }
    if (!error && !configureCoreClock(cc, gDisplayCfg)) error = -EBUSY;
    if (!error) gDisplayCfg = 0;
    unmapWindow(cc);
    return error;
}

int railsOn(uint32_t client_bit) {
    AppsSmmuLock guard;
    if (!guard.ready()) return -EBUSY;
    const int plan = fuxi_mm_rail_plan_get(&gMm.state, client_bit);
    if (plan < 0) return -EINVAL;
    if (client_bit == FUXI_MM_CLIENT_CAMERA) gMm.cameraTop = true;
    if (plan == 0) return 0;
    const bool ok = ensureResourcesLocked() &&
                    sendActiveOneLocked(gMm.mxcAddr, gMm.mxcNom) &&
                    sendActiveOneLocked(gMm.mmcxAddr, gMm.mmcxNom) &&
                    sendActiveOneLocked(gMm.mm1Addr, fuxi_mm_rail_bcm_cmd(1u));
    fuxi_mm_rail_commit_get(&gMm.state, client_bit, ok ? 1 : 0);
    return ok ? 0 : -EIO;
}

void railsOff(uint32_t client_bit) {
    AppsSmmuLock guard;
    if (!guard.ready()) return;
    const int plan = fuxi_mm_rail_plan_put(&gMm.state, client_bit);
    if (plan < 0) return;
    if (plan == 0) return;
    bool ok = false;
    if (gMm.initialized) {
        ok = sendActiveOneLocked(gMm.mm1Addr, fuxi_mm_rail_bcm_cmd(0u));
        if (gIdleRails) (void)voteIdleLocked(true);
    }
    fuxi_mm_rail_commit_put(&gMm.state, client_bit, ok ? 1 : 0);
}
} // namespace

extern "C" int fuxi_mm_display_sleep(int asleep) {
    AppsSmmuLock guard;
    if (!guard.ready() || !ensureResourcesLocked()) return -EBUSY;
    if (asleep) {
        if (gDisplayAsleep) return 0;
        // Safe rail-only sleep on socrates: leave disp_cc_pll0 locked (325 MHz) and lower
        // mmcx.lvl -> SVS (displayLevel) and mxc.lvl -> MinSvs (state-retaining).
        if (!gMm.state.clients_mask && !voteIdleLocked(true)) return -EIO;
        gDisplayAsleep = true;
        return 0;
    }
    if (!gDisplayAsleep) return 0;
    int error = 0;
    if (!gMm.state.clients_mask && !voteIdleLocked(false)) error = -EIO;
    gDisplayAsleep = false;
    if (gIdleRails && !gMm.state.clients_mask) (void)voteIdleLocked(true);
    return error;
}

extern "C" int fuxi_mm_idle_control(int set, int value) {
    if (!set) return (int)gIdleRails;
    if (value < 0 || value > 1) return -2;
    AppsSmmuLock guard;
    if (!guard.ready() || !ensureResourcesLocked()) return -1;
    gIdleRails = (uint32_t)value;
    return gMm.state.clients_mask || voteIdleLocked(value) ? 0 : -5;
}

extern "C" int fuxi_mm_rail_get(uint32_t client_bit) {
    if (!fuxi_mm_client_bit_valid(client_bit)) return -EINVAL;
    return railsOn(client_bit);
}

extern "C" void fuxi_mm_rail_put(uint32_t client_bit) {
    if (!fuxi_mm_client_bit_valid(client_bit)) return;
    railsOff(client_bit);
}

extern "C" size_t fuxi_mm_rail_text(char *out, size_t capacity) {
    const bool panelOn = !&native_legacy_panel_off || !__atomic_load_n(&native_legacy_panel_off, __ATOMIC_ACQUIRE);
    DisplayClock c = {};
    const bool mapped = panelOn && readDisplayClock(c);
    static const char kFmt[] __attribute__((section("__DATA_CONST,__const"))) =
        "mm_rails clients=%#x active=%#x on=%u off=%u errors=%u mmcx_nom=%u mxc_nom=%u idle_level=%u panel=%u mapped=%u mdp_mhz=%u mdp_cfg=%#x\n";
    const int n = snprintf(out, capacity, kFmt, fuxi_mm_rail_clients_mask(), fuxi_mm_rail_active_mask(), gMm.state.on_count,
                           gMm.state.off_count, gMm.state.errors, gMm.mmcxNom, gMm.mxcNom, gMm.idleLevel, panelOn, mapped, c.khz / 1000, c.cfg);
    return n > 0 ? (size_t)n < capacity ? (size_t)n : capacity - 1 : 0;
}

extern "C" uint32_t fuxi_mm_rail_active_mask(void) {
    return __atomic_load_n(&gMm.state.active_mask, __ATOMIC_ACQUIRE);
}

extern "C" uint32_t fuxi_mm_rail_clients_mask(void) {
    return __atomic_load_n(&gMm.state.clients_mask, __ATOMIC_ACQUIRE);
}
