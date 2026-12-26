// SPDX-License-Identifier: BSD-2-Clause-Patent
// Default-off staged bring-up of the socrates Goodix GT9916R (Berlin-D) touch controller.
// Activated via `sheng-touch=<1..4>` so it plugs directly into BootProgress and NativeHidInput:
//   1  read-only snapshot of GCC branches, S4 DFS levels, SPI pins, IRQ GPIO 25, Reset GPIO 24
//   2  vote QUP1 SE4 clocks, configure SPI pins (GPIO 44..47), read GENI engine identity (0xa90000)
//   3  init GENI SPI (+ SMMU bypass DMA if FIFO_IF_DISABLE), set <= 8 MHz, read GT9916R fw_version & ic_info
//   4  enter touch frame loop (IRQ GPIO 25 falling-edge + polled fallback) and publish contacts to NativeHidInput
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <string.h>
#include <libkern/c++/OSSharedPtr.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <pexpert/pexpert.h>
extern "C" {
#include "GeniSpi.h"
#include "GoodixBoard.h"
#include "GoodixProtocol.h"
#include "TouchDiagExport.h"
#include "QcomRpmh.h"
#include "SmmuBypass.h"
}

extern "C" {
char native_touch_rows[4][120];
char native_touch_trace[8][120];
volatile uint32_t native_touch_loop_step;
volatile uint32_t native_touch_stage_req, native_touch_stage_done, native_touch_step, native_touch_frames,
    native_touch_valid, native_touch_contacts, native_touch_hid_reports;
volatile int native_touch_error;
volatile int native_touch_last_x = -1, native_touch_last_y = -1;
// Latest finger set for the HID digitizer source (NativeHidInput); sequence is odd while being written.
volatile uint32_t native_touch_seq;
volatile uint32_t native_touch_count;
volatile int native_touch_xs[12], native_touch_ys[12], native_touch_ids[12];
volatile int32_t native_touch_strokes[16][7];
volatile uint32_t native_touch_stroke_count;
volatile int32_t native_touch_extent[4] = {0x7fffffff, -1, 0x7fffffff, -1};
volatile uint32_t native_touch_irq_stats[4];
volatile uint32_t native_touch_wake_diag[6];
volatile uint32_t native_touch_jitter[3];
volatile uint32_t native_touch_hold[14];
volatile uint32_t native_touch_doze[4];
volatile uint32_t native_touch_cost[9];
volatile uint32_t native_touch_filter[5];
volatile uint32_t native_swipe_stats[16];
struct sheng_touch_snapshot native_touch_snapshot;
volatile uint32_t native_touch_snapshot_request, native_touch_snapshot_seq;
void sheng_touch_lid_changed(void) {}
void sheng_touch_charger_changed(int) {}
void sheng_touch_post_display_wake(void) {}
const void *sheng_touch_trace_freeze(uint32_t *total) { if (total) *total = 0; return nullptr; }
void sheng_external_display_static_init_stub(void) __asm__("__GLOBAL__sub_I_ShengExternalDisplay.cpp");
void sheng_external_display_static_init_stub(void) {}
void *sheng_external_display_allocate(void) { return nullptr; }
void sheng_ext_display_stats(uint32_t out[12]) { if (out) memset(out, 0, 12 * sizeof(uint32_t)); }
}

namespace {
struct Region { OSSharedPtr<IOMemoryMap> keep; uintptr_t va = 0; };

bool mapRegion(uint64_t phys, uint64_t length, Region &region) {
    const uint64_t pageMask = static_cast<uint64_t>(PAGE_SIZE) - 1u;
    const uint64_t offset = phys & pageMask;
    const uint64_t span = (length + offset + pageMask) & ~pageMask;
    IODeviceMemory *memory = IODeviceMemory::withRange(phys - offset, span);
    if (!memory) return false;
    region.keep = OSSharedPtr<IOMemoryMap>(memory->map(kIOMapAnywhere | kIOMapInhibitCache), OSNoRetain);
    memory->release();
    region.va = region.keep ? static_cast<uintptr_t>(region.keep->getVirtualAddress() + offset) : 0;
    return region.va != 0;
}

uint32_t rd32(uintptr_t base, uint32_t reg) { return *reinterpret_cast<volatile uint32_t *>(base + reg); }
void wr32(uintptr_t base, uint32_t reg, uint32_t value) {
    *reinterpret_cast<volatile uint32_t *>(base + reg) = value;
    __asm__ volatile("dsb sy" ::: "memory");
}

constexpr size_t kDmaBytes = 4096;
void cacheRange(void *p, size_t len, int op) {
    uint64_t ctr;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    size_t line = 4u << ((ctr >> 16) & 15);
    uintptr_t a = reinterpret_cast<uintptr_t>(p) & ~(line - 1), end = reinterpret_cast<uintptr_t>(p) + len;
    for (; a < end; a += line) {
        if (op == 0) __asm__ volatile("dc cvac, %0" :: "r"(a) : "memory");
        else if (op == 1) __asm__ volatile("dc civac, %0" :: "r"(a) : "memory");
        else __asm__ volatile("dc ivac, %0" :: "r"(a) : "memory");
    }
    __asm__ volatile("dsb sy" ::: "memory");
}
void dmaClean(void *, void *p, size_t len) { cacheRange(p, len, 0); }
void dmaCleanInval(void *, void *p, size_t len) { cacheRange(p, len, 1); }
void dmaInval(void *, void *p, size_t len) { cacheRange(p, len, 2); }
uint32_t smmuRd(void *ctx, unsigned o) { return rd32(reinterpret_cast<uintptr_t>(ctx), o); }
void smmuWr(void *ctx, unsigned o, uint32_t v) { wr32(reinterpret_cast<uintptr_t>(ctx), o, v); }
uint32_t ioRd(void *ctx, uint32_t reg) { return rd32(reinterpret_cast<uintptr_t>(ctx), reg); }
void ioWr(void *ctx, uint32_t reg, uint32_t value) { wr32(reinterpret_cast<uintptr_t>(ctx), reg, value); }
void ioDelayUs(void *, unsigned us) {
    if (us > 50) { IODelay(us); return; }
    uint64_t frequency = 0, start = 0, now = 0;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(frequency));
    __asm__ volatile("isb\n\tmrs %0, cntpct_el0" : "=r"(start));
    const uint64_t ticks = (frequency ? frequency : 19200000) * us / 1000000 + 1;
    do { __asm__ volatile("isb\n\tmrs %0, cntpct_el0" : "=r"(now)); } while (now - start < ticks);
}
void busDelayMs(void *, unsigned ms) { IOSleep(ms); }

struct Session {
    Region gccLow, gccS4, gccHalt, gccVote, tlmmIrq, tlmmReset, tlmmSpi, wrapper, se, smmu;
    IOBufferMemoryDescriptor *dmaMem = nullptr;
    uint64_t dmaPhys = 0;
    int smmuSlot = -1, smmuBank = -1, smmuErr = 0;
    struct geni_spi spi = {};
    struct goodix_fw_version ver = {};
    struct goodix_ic_info info = {};
    uint64_t levelHz[TB_DFS_LEVELS] = {};
    unsigned level = 0, div = 0;
    uint64_t actualHz = 0;
    uint32_t vals[24] = {};
    int lastRc = 0;
    uint32_t lastLen = 0, xIrq = 0, xGeni = 0, xTx = 0, xRx = 0;
    uint32_t badFrames = 0, resets = 0;
    uint16_t cmdAck = 0;
    uint8_t lastHead[8] = {};
    uint8_t txScratch[GOODIX_MAX_XFER_BUF];
    uint8_t rxScratch[GOODIX_MAX_XFER_BUF];
};

int busXfer(void *ctx, const uint8_t *tx, uint8_t *rx, size_t len) {
    Session *s = static_cast<Session *>(ctx);
    int rc = geni_spi_transfer(&s->spi, tx, rx, len, 0);
    s->lastRc = rc;
    s->lastLen = static_cast<uint32_t>(len);
    if (rc && s->spi.snap_valid) {
        s->xIrq = s->spi.snap_irq;
        s->xGeni = s->spi.snap_status;
        s->xTx = s->spi.snap_txfs;
        s->xRx = s->spi.snap_rxfs;
    }
    return rc;
}

void fail(unsigned step, int code) {
    if (!native_touch_error) { native_touch_step = step; native_touch_error = code ? code : -1; }
}

void rows(const Session &s) {
    const uint32_t *v = s.vals;
    if (native_touch_step == 6 && native_touch_error) {
        snprintf(native_touch_rows[0], sizeof native_touch_rows[0],
            "GT s%u/%u st6 e%d rc%d n%u %uHz rx=%02x%02x%02x%02x.%02x%02x%02x%02x.%02x%02x%02x%02x irq%u rst%u",
            native_touch_stage_done, native_touch_stage_req, native_touch_error,
            s.lastRc, s.lastLen, (unsigned)s.actualHz,
            s.rxScratch[0], s.rxScratch[1], s.rxScratch[2], s.rxScratch[3],
            s.rxScratch[4], s.rxScratch[5], s.rxScratch[6], s.rxScratch[7],
            s.rxScratch[8], s.rxScratch[9], s.rxScratch[10], s.rxScratch[11],
            v[13] & 1u, v[18] & 3u);
    } else {
        snprintf(native_touch_rows[0], sizeof native_touch_rows[0],
            "GT s%u/%u st%u e%d vote%08x h%08x %08x %08x %08x %08x gp%08x dfs%08x",
            native_touch_stage_done, native_touch_stage_req, native_touch_step, native_touch_error,
            v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7]);
    }
    snprintf(native_touch_rows[1], sizeof native_touch_rows[1],
        "GT p%08x %08x %08x %08x irq%08x rst%08x fw%08x if%08x L%u/%u %uHz",
        v[9], v[10], v[11], v[12], v[13], v[18], v[15], v[16], s.level, s.div, (unsigned)s.actualHz);
    snprintf(native_touch_rows[2], sizeof native_touch_rows[2],
        "GT %.6s %.8s cfg%08x td%05x ca%05x=%04x fr%u/%u c%u %d,%d hid%u iq%u h%02x%02x%02x%02x",
        s.ver.rom_pid[0] ? s.ver.rom_pid : "-", s.ver.patch_pid[0] ? s.ver.patch_pid : "-",
        s.info.config_id, s.info.touch_data_addr, s.info.cmd_addr, s.cmdAck, native_touch_frames, s.badFrames,
        native_touch_contacts, native_touch_last_x, native_touch_last_y, native_touch_hid_reports,
        native_touch_irq_stats[1],
        s.lastHead[0], s.lastHead[1], s.lastHead[2], s.lastHead[3]);
    snprintf(native_touch_rows[3], sizeof native_touch_rows[3],
        "GT xf rc%d n%u ev%08x gs%08x tx%08x rx%08x sm%d/%d/e%d irq%u/%u",
        s.lastRc, s.lastLen, s.xIrq, s.xGeni, s.xTx, s.xRx, s.smmuSlot, s.smmuBank, s.smmuErr,
        native_touch_irq_stats[0], native_touch_irq_stats[1]);
}

void mark(const Session &s, unsigned step) { native_touch_step = step; rows(s); }

static void (*gTouchSink)(void *);
static void *gTouchSinkContext;
extern "C" void native_touch_set_sink(void (*sink)(void *), void *context) {
    gTouchSinkContext = context;
    __atomic_store_n(&gTouchSink, sink, __ATOMIC_RELEASE);
}

// Track single-contact intervals only. Do not send gestures or change HID data.
// Down, release and held duration in ms.
extern "C" { volatile uint32_t soc_tap[3]; }
// Config samples, stable, tap/hold/other starts, peak, drive, verified, keys, holds.
extern "C" { volatile uint32_t soc_drive[10]; }
// Probe attempts, last failed step, status, revision pair, requested sleep, accepted.
extern "C" { volatile uint32_t soc_probe[6]; }
static void socContactChange(unsigned n) {
    if (n == native_touch_contacts) return;
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    const uint32_t now = uint32_t(ns / 1000000);
    if (!native_touch_contacts && n == 1) {
        __atomic_store_n(&soc_tap[1], 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&soc_tap[0], now, __ATOMIC_RELEASE);
    } else {
        const auto start = __atomic_exchange_n(&soc_tap[0], 0u, __ATOMIC_ACQ_REL);
        if (!n && start) {
            const uint32_t held = now - start;
            if (held >= 180) __atomic_add_fetch(&soc_drive[9], 1u, __ATOMIC_RELAXED);
            __atomic_store_n(&soc_tap[2], held, __ATOMIC_RELAXED);
            __atomic_store_n(&soc_tap[1], now, __ATOMIC_RELEASE);
        } else __atomic_store_n(&soc_tap[1], 0u, __ATOMIC_RELEASE);
    }
}

void publishContacts(const struct goodix_frame &fr) {
    unsigned n = fr.count > GOODIX_MAX_TOUCH ? GOODIX_MAX_TOUCH : fr.count;
    native_touch_seq = native_touch_seq + 1;
    __asm__ volatile("dmb ish" ::: "memory");
    native_touch_count = n;
    for (unsigned i = 0; i < n; ++i) {
        int hx = goodix_scale_axis(fr.contacts[i].x, GT_PANEL_MAX_X, GT_HID_AXIS_X);
        int hy = goodix_scale_axis(fr.contacts[i].y, GT_PANEL_MAX_Y, GT_HID_AXIS_Y);
        native_touch_xs[i] = hx;
        native_touch_ys[i] = hy;
        native_touch_ids[i] = fr.contacts[i].id;
    }
    __asm__ volatile("dmb ish" ::: "memory");
    native_touch_seq = native_touch_seq + 1;
    socContactChange(n);
    native_touch_contacts = n;
    if (n > 0) {
        native_touch_last_x = fr.contacts[0].x;
        native_touch_last_y = fr.contacts[0].y;
    }
    if (void (*sink)(void *) = __atomic_load_n(&gTouchSink, __ATOMIC_ACQUIRE)) sink(gTouchSinkContext);
}

void powerTouchRails() {
    // socrates live.dtb: vdd-supply = ldob12 (1.8 V, RPMh VRM 0x40a00), avdd-supply = ldob14 (3.2 V, RPMh VRM 0x41700).
    // apps_rsc drv@2 at 0x17a20000, tcs-offset 0xd00; use active TCS 2 (WiFi uses 0, ADSP uses 1).
    Region rsc = {};
    if (!mapRegion(0x17a20000ULL, 0x10000, rsc)) return;
    volatile uint32_t *r = reinterpret_cast<volatile uint32_t *>(rsc.va);
    const QcomRscLayout layout = qcom_rsc_layout(r[0]);
    const unsigned tcs = 2;
    constexpr uint32_t kTcsOff = 0xd00;
    r[kTcsOff / 4] = 7u;
    __asm__ volatile("dsb sy" ::: "memory");
    auto send = [&](uint32_t address, uint32_t value) {
        QcomRpmhWrite writes[16];
        const unsigned n = qcom_rpmh_active_request(&layout, tcs, &address, &value, 1, writes, 16);
        for (unsigned i = 0; i < n; ++i) r[(kTcsOff + writes[i].offset) / 4] = writes[i].value;
        __asm__ volatile("dsb sy" ::: "memory");
        IOSleep(2);
        const unsigned m = qcom_rpmh_finish(&layout, tcs, writes, 16);
        for (unsigned i = 0; i < m; ++i) r[(kTcsOff + writes[i].offset) / 4] = writes[i].value;
        __asm__ volatile("dsb sy" ::: "memory");
    };
    const uint32_t rails[2][2] = {{0x40a00u, 1800u}, {0x41700u, 3200u}};
    for (unsigned i = 0; i < 2; ++i) {
        send(rails[i][0] + 8u, 7u);           // HPM mode
        send(rails[i][0], rails[i][1]);       // voltage in mV
        send(rails[i][0] + 4u, 1u);           // enable
        IOSleep(10);
    }
    IOSleep(10);
}

void pulseReset(Session &s) {
    // TLMM GPIO 24: func=0 (GPIO), pull-up (3), drive 8 mA (3<<6), OE=1 (bit 9). Active-low reset 10 ms -> high -> 120 ms boot.
    uint32_t ctl = 3u | (3u << 6) | (1u << 9);
    wr32(s.tlmmReset.va, 0, ctl);
    wr32(s.tlmmReset.va, 4, 0u);               // drive low (assert reset)
    IOSleep(10);
    wr32(s.tlmmReset.va, 4, (1u << 1));        // bit 1 = GPIO_OUT high (deassert reset)
    IOSleep(120);
    s.vals[18] = rd32(s.tlmmReset.va, 4);
    ++s.resets;
}

bool snapshot(Session &s) {
    mark(s, 1);
    if (!mapRegion(TB_GCC_BASE + 0x0000, 0x1000, s.gccLow) ||
        !mapRegion(TB_GCC_BASE + 0x18000, 0x1000, s.gccS4) ||
        !mapRegion(TB_GCC_BASE + 0x23000, 0x1000, s.gccHalt) ||
        !mapRegion(TB_GCC_BASE + 0x52000, 0x1000, s.gccVote) ||
        !mapRegion(TB_TLMM_BASE + tb_tlmm_ctl(GT_GPIO_IRQ), 0x1000, s.tlmmIrq) ||
        !mapRegion(TB_TLMM_BASE + tb_tlmm_ctl(GT_GPIO_RESET), 0x1000, s.tlmmReset) ||
        !mapRegion(TB_TLMM_BASE + tb_tlmm_ctl(TB_GPIO_SPI_MISO), 4 * TB_GPIO_STRIDE, s.tlmmSpi)) {
        fail(1, -12);
        return false;
    }
    uint32_t *v = s.vals;
    v[0] = rd32(s.gccVote.va, TB_GCC_VOTE_ENABLE & 0xfff);
    v[1] = rd32(s.gccHalt.va, TB_HALT_M_AHB & 0xfff);
    v[2] = rd32(s.gccHalt.va, TB_HALT_S_AHB & 0xfff);
    v[3] = rd32(s.gccHalt.va, TB_HALT_CORE & 0xfff);
    v[4] = rd32(s.gccHalt.va, TB_HALT_CORE_2X & 0xfff);
    v[5] = rd32(s.gccS4.va, TB_HALT_S4 & 0xfff);
    v[6] = rd32(s.gccLow.va, TB_GCC_GPLL0_MODE);
    v[7] = rd32(s.gccS4.va, (TB_S4_RCG + TB_RCG_DFSR_CMD) & 0xfff);
    for (unsigned l = 0; l < TB_DFS_LEVELS; ++l) {
        uint32_t cfg = rd32(s.gccS4.va, (TB_S4_RCG + TB_RCG_PERF_CFG(l)) & 0xfff);
        uint32_t m = rd32(s.gccS4.va, (TB_S4_RCG + TB_RCG_PERF_M(l)) & 0xfff);
        uint32_t n = rd32(s.gccS4.va, (TB_S4_RCG + TB_RCG_PERF_N(l)) & 0xfff);
        s.levelHz[l] = tb_dfs_level_hz(cfg, m, n);
    }
    for (unsigned i = 0; i < 4; ++i) v[9 + i] = rd32(s.tlmmSpi.va, i * TB_GPIO_STRIDE);
    v[13] = rd32(s.tlmmIrq.va, 4);
    v[18] = rd32(s.tlmmReset.va, 4);
    return true;
}

bool enableEngine(Session &s) {
    mark(s, 2);
    wr32(s.gccVote.va, TB_GCC_GPLL0_ENABLE & 0xfff, rd32(s.gccVote.va, TB_GCC_GPLL0_ENABLE & 0xfff) | 1u);
    for (unsigned i = 0; i < 10000 && !(rd32(s.gccLow.va, TB_GCC_GPLL0_MODE) & (1u << 31)); ++i) IODelay(10);
    s.vals[6] = rd32(s.gccLow.va, TB_GCC_GPLL0_MODE);
    wr32(s.gccVote.va, TB_GCC_VOTE_ENABLE & 0xfff, rd32(s.gccVote.va, TB_GCC_VOTE_ENABLE & 0xfff) | TB_VOTE_ALL);
    auto running = [](uint32_t cbcr) { return !(cbcr & TB_CBCR_CLK_OFF) || (cbcr & 2u); };
    bool ok = false;
    for (unsigned i = 0; i < 2000 && !ok; ++i) {
        ok = running(rd32(s.gccHalt.va, TB_HALT_M_AHB & 0xfff)) &&
             running(rd32(s.gccHalt.va, TB_HALT_S_AHB & 0xfff)) &&
             !(rd32(s.gccHalt.va, TB_HALT_CORE & 0xfff) & TB_CBCR_CLK_OFF) &&
             !(rd32(s.gccHalt.va, TB_HALT_CORE_2X & 0xfff) & TB_CBCR_CLK_OFF) &&
             !(rd32(s.gccS4.va, TB_HALT_S4 & 0xfff) & TB_CBCR_CLK_OFF);
        if (!ok) IODelay(10);
    }
    s.vals[0] = rd32(s.gccVote.va, TB_GCC_VOTE_ENABLE & 0xfff);
    s.vals[1] = rd32(s.gccHalt.va, TB_HALT_M_AHB & 0xfff);
    s.vals[2] = rd32(s.gccHalt.va, TB_HALT_S_AHB & 0xfff);
    s.vals[3] = rd32(s.gccHalt.va, TB_HALT_CORE & 0xfff);
    s.vals[4] = rd32(s.gccHalt.va, TB_HALT_CORE_2X & 0xfff);
    s.vals[5] = rd32(s.gccS4.va, TB_HALT_S4 & 0xfff);
    if (!ok) { fail(2, -110); return false; }
    // socrates live.dtb pin pulls: GPIO 44..46 pull-down 6 mA, GPIO 47 pull-up 6 mA; IRQ GPIO 25 pull-up 8 mA input.
    const uint32_t cfgPd = tb_pin_cfg(TB_FUNC_QUP1_SE4, TB_DRIVE_6MA) | 1u;
    const uint32_t cfgPu = tb_pin_cfg(TB_FUNC_QUP1_SE4, TB_DRIVE_6MA) | 3u;
    for (unsigned i = 0; i < 3; ++i) wr32(s.tlmmSpi.va, i * TB_GPIO_STRIDE, cfgPd);
    wr32(s.tlmmSpi.va, 3 * TB_GPIO_STRIDE, cfgPu);
    wr32(s.tlmmIrq.va, 0, 3u | (3u << 6));     // func 0, pull-up, 8 mA, input
    for (unsigned i = 0; i < 4; ++i) s.vals[9 + i] = rd32(s.tlmmSpi.va, i * TB_GPIO_STRIDE);
    powerTouchRails();
    mark(s, 3);
    if (!mapRegion(TB_QUP_WRAPPER_BASE, 0x2000, s.wrapper) || !mapRegion(TB_SE_BASE, TB_SE_SIZE, s.se)) {
        fail(3, -12); return false;
    }
    s.spi.se = (struct geni_io){ reinterpret_cast<void *>(s.se.va), ioRd, ioWr, ioDelayUs };
    s.spi.wrapper = (struct geni_io){ reinterpret_cast<void *>(s.wrapper.va), ioRd, ioWr, ioDelayUs };
    int r = geni_spi_read_info(&s.spi);
    s.vals[14] = s.spi.info.qup_hw_version;
    s.vals[15] = s.spi.info.fw_revision;
    s.vals[16] = s.spi.info.if_disable;
    s.vals[17] = s.spi.info.hw_param0;
    if (r) { fail(3, r); return false; }
    return true;
}

bool prepareDma(Session &s) {
    mark(s, 41);
    s.dmaMem = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task,
        static_cast<IOOptionBits>(kIODirectionInOut) | static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous),
        2 * kDmaBytes, 0xfffffff000ULL);
    if (!s.dmaMem || s.dmaMem->prepare() != kIOReturnSuccess) { fail(41, -12); return false; }
    addr64_t segLen = 0;
    s.dmaPhys = s.dmaMem->getPhysicalSegment(0, &segLen);
    uint8_t *virt = static_cast<uint8_t *>(s.dmaMem->getBytesNoCopy());
    if (!virt || !s.dmaPhys || segLen < 2 * kDmaBytes) { fail(42, -14); return false; }
    memset(virt, 0, 2 * kDmaBytes);
    cacheRange(virt, 2 * kDmaBytes, 1);
    if (!mapRegion(TB_APPS_SMMU_BASE, TB_APPS_SMMU_SIZE, s.smmu)) { fail(43, -12); return false; }
    struct smmu_io io = { reinterpret_cast<void *>(s.smmu.va), smmuRd, smmuWr };
    struct smmu_plan plan = smmu_plan_bypass(&io, TB_QUP_SMMU_SID, s.dmaPhys, 2 * kDmaBytes);
    s.smmuSlot = static_cast<int>(plan.slot);
    s.smmuBank = static_cast<int>(plan.bank);
    if (plan.error) { s.smmuErr = 1; fail(43, -101); return false; }
    if (smmu_configure_bypass(&io, &plan, TB_QUP_SMMU_SID)) { s.smmuErr = 2; fail(44, -102); return false; }
    s.spi.use_dma = 1;
    s.spi.dma.ctx = nullptr;
    s.spi.dma.clean = dmaClean;
    s.spi.dma.clean_inval = dmaCleanInval;
    s.spi.dma.inval = dmaInval;
    s.spi.dma.tx_virt = virt;
    s.spi.dma.rx_virt = virt + kDmaBytes;
    s.spi.dma.tx_phys = s.dmaPhys;
    s.spi.dma.rx_phys = s.dmaPhys + kDmaBytes;
    s.spi.dma.size = kDmaBytes;
    return true;
}

bool openSpi(Session &s) {
    mark(s, 4);
    s.spi.poll_limit = 400000;
    s.spi.poll_only = 2;
    if (s.spi.info.fifo_disabled && !prepareDma(s)) return false;
    int r = geni_spi_init(&s.spi);
    if (r) { fail(4, r); return false; }
    struct tb_clock_choice choice = {};
    if (tb_choose_clock(s.levelHz, TB_DFS_LEVELS, s.spi.oversampling, GT_SPI_DEFAULT_HZ, &choice)) {
        fail(5, -22); return false;
    }
    s.level = choice.level;
    s.div = choice.div;
    s.actualHz = choice.actual_hz;
    r = geni_spi_set_clock(&s.spi, GT_SPI_DEFAULT_HZ, static_cast<unsigned>(choice.sclk_hz), choice.level);
    if (r) { fail(5, r); return false; }
    r = geni_spi_setup(&s.spi, GT_SPI_MODE, 0);
    if (r) { fail(5, r); return false; }
    return true;
}

extern "C" int armcpu_spi_attach(uint32_t, bool, void (*)(void *), void *, uint32_t *, uint64_t *) __attribute__((weak_import));
static volatile uint32_t gTouchIrqEvents;
static volatile uint32_t *gTouchPin;

static void touchIrq(void *) {
    if (!(gTouchPin[0xc / 4] & 1)) { native_touch_irq_stats[2] = native_touch_irq_stats[2] + 1; return; }
    gTouchPin[0xc / 4] = 0;
    native_touch_irq_stats[1] = native_touch_irq_stats[1] + 1;
    __atomic_fetch_add(&gTouchIrqEvents, 1, __ATOMIC_RELEASE);
    thread_wakeup((event_t)&gTouchIrqEvents);
}

bool armTouchIrq(Session &s) {
    gTouchPin = reinterpret_cast<volatile uint32_t *>(s.tlmmIrq.va);
    // Goodix GT9916R IRQ is falling-edge (pinctrl-msm.c): target AP (3<<5), neg-edge (2<<2), polarity high (1<<1), raw status (1<<4).
    uint32_t cfg = gTouchPin[0x8 / 4];
    cfg &= ~((7u << 5) | (3u << 2) | (1u << 1) | 1u);
    cfg |= (3u << 5) | (2u << 2) | (1u << 1) | (1u << 4);
    gTouchPin[0x8 / 4] = cfg;
    gTouchPin[0xc / 4] = 0;
    __asm__ volatile("dsb sy" ::: "memory");
    if (!armcpu_spi_attach) { native_touch_irq_stats[0] = 2; native_touch_irq_stats[3] = 0xffff; return false; }
    int rc = armcpu_spi_attach(32 + 208, false, touchIrq, nullptr, nullptr, nullptr);
    native_touch_irq_stats[3] = static_cast<uint32_t>(rc);
    if (rc) { native_touch_irq_stats[0] = 2; return false; }
    gTouchPin[0x8 / 4] = cfg | 1u;   // enable interrupt
    __asm__ volatile("dsb sy" ::: "memory");
    native_touch_irq_stats[0] = 1;
    return true;
}

void touchThread(void *, wait_result_t) {
    thread_set_thread_name(current_thread(), "socrates-goodix");
    Session *s = static_cast<Session *>(IOMalloc(sizeof(Session)));
    if (!s) { fail(0, -12); return; }
    memset(s, 0, sizeof(*s));
    s->smmuSlot = -1;
    s->smmuBank = -1;

    do {
        if (!snapshot(*s)) break;
        native_touch_stage_done = 1;
        rows(*s);
        if (native_touch_stage_req < 2) break;

        if (!enableEngine(*s)) break;
        native_touch_stage_done = 2;
        rows(*s);
        if (native_touch_stage_req < 3) break;

        if (!openSpi(*s)) break;
        struct goodix_bus bus = { s, busXfer, busDelayMs };
        mark(*s, 6);
        // Always perform a clean power-on reset pulse on GPIO 24 after enabling ldob12/ldob14 rails.
        pulseReset(*s);
        (void)goodix_dev_confirm(&bus, s->txScratch, s->rxScratch);
        int rc = goodix_read_fw_version(&bus, &s->ver, s->txScratch, s->rxScratch);
        if (rc) {
            pulseReset(*s);
            (void)goodix_dev_confirm(&bus, s->txScratch, s->rxScratch);
            rc = goodix_read_fw_version(&bus, &s->ver, s->txScratch, s->rxScratch);
        }
        if (rc) { fail(6, rc); break; }
        mark(*s, 7);
        rc = goodix_enter_coord_mode(&bus, &s->info, s->txScratch, s->rxScratch, &s->cmdAck);
        if (rc) { fail(7, rc); break; }
        native_touch_stage_done = 3;
        rows(*s);
        if (native_touch_stage_req < 4) break;

        bool irqArmed = armTouchIrq(*s);
        native_touch_stage_done = 4;
        rows(*s);

        // Consume a pending first contact through the normal checked read before clearing it.
        uint32_t tick = 0;
        for (;;) {
            native_touch_loop_step = 1;
            if (irqArmed) {
                uint32_t seen = __atomic_load_n(&gTouchIrqEvents, __ATOMIC_ACQUIRE);
                if (rd32(s->tlmmIrq.va, 4) & 1u) {
                    // Wait up to 16 ms for IRQ pulse; periodic wake catches any missed edge.
                    uint64_t deadline = 0;
                    clock_interval_to_deadline(16, kMillisecondScale, &deadline);
                    assert_wait_deadline((event_t)&gTouchIrqEvents, THREAD_UNINT, deadline);
                    if (__atomic_load_n(&gTouchIrqEvents, __ATOMIC_ACQUIRE) == seen) {
                        thread_block(THREAD_CONTINUE_NULL);
                    } else {
                        clear_wait(current_thread(), THREAD_AWAKENED);
                    }
                }
            }
            native_touch_loop_step = 2;
            struct goodix_frame fr = {};
            int pr = goodix_poll_frame(&bus, s->info.touch_data_addr, &fr, s->txScratch, s->rxScratch);
            if (fr.raw_head[0] || (!s->lastHead[0] && (fr.raw_head[1] || fr.raw_head[2] || fr.raw_head[3]))) {
                memcpy(s->lastHead, fr.raw_head, sizeof(s->lastHead));
            }
            if (pr == 1) {
                native_touch_frames = native_touch_frames + 1;
                native_touch_valid = native_touch_valid + 1;
                publishContacts(fr);
            } else if (pr < 0) {
                ++s->badFrames;
            }
            if (fr.reset_requested) {
                pulseReset(*s);
                rc = goodix_enter_coord_mode(&bus, &s->info, s->txScratch, s->rxScratch, &s->cmdAck);
                if (rc) {
                    if (irqArmed) gTouchPin[0x8 / 4] = gTouchPin[0x8 / 4] & ~1u;
                    native_touch_stage_done = 2;
                    fail(7, rc);
                    break;
                }
            }
            if ((++tick & 15u) == 0) rows(*s);
            if (!irqArmed) IOSleep(8);
        }
    } while (0);
    rows(*s);
}
}  // namespace

extern "C" void native_touch_probe(void) {
    unsigned stage = 0;
    if (!PE_parse_boot_argn("sheng-touch", &stage, sizeof stage) || stage < 1 || native_touch_stage_req) return;
    if (stage > 4) stage = 4;
    native_touch_stage_req = stage;
    thread_t thread = nullptr;
    if (kernel_thread_start(touchThread, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
    else native_touch_error = -12;
}
