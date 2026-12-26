// SPDX-License-Identifier: BSD-2-Clause-Patent
// Socrates speaker playback only. Mode 1, QUP2 SE0, two independently reset CS35L41s.
#include "SocratesAmp.h"
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <libkern/c++/OSSharedPtr.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <kern/thread_call.h>
#include <pexpert/pexpert.h>
#include <sys/errno.h>
#include "AppsSmmuLock.h"
#include <string.h>
extern "C" {
#include "ShengAdsp.h"
#include "ShengGpr.h"
#include "ShengAudioReach.h"
#include "ShengCs35l43.h"
#include "GeniI2c.h"
#include "TouchBoard.h"
#include "SmmuBypass.h"
#include "QcomRpmh.h"
#include "ShengAudioAbi.h"
}
#include <IOKit/IOService.h>
#include <libkern/OSKextLib.h>
#include <mach/kmod.h>

#include "SpeakerPCM.h"
#include "DisplayGate.h"
#include "BoardClock.h"
extern "C" {extern volatile int32_t native_audio_service[8];}
extern "C" bool sm8550_gcc_update32(volatile uint32_t *,uint32_t,uint32_t) __attribute__((weak_import));

extern "C" ShengAdspChannel *sheng_adsp_channel(const char *, uint32_t, uint32_t, int, const ShengAdspClient *, void *) __attribute__((weak_import));
extern "C" int sheng_adsp_send(ShengAdspChannel *, const void *, uint32_t) __attribute__((weak_import));
// [0] stage (see the list above, x10 for sub-steps, 60 serving; negative: the step that failed), [1] last DSP status, [2] DSP
// answers, [3] buffer map handle, [4] periods sent, [5] periods returned, [6] amplifiers identified (bit per amplifier),
// [7] amplifiers with the PLL locked, [8] amplifiers reporting errors, [9] SMMU result (bit per stream, or an error code << 8),
// [10] bus 0 engine (proto << 24 | clock config), [11] bus 1 engine, [12] last opcode received, [13] I2C failures,
// [14] output starts | stops << 16, [15] ms from start to serving
extern "C" {volatile int32_t native_audio_stats[16];}
extern "C" {volatile int32_t native_audio_passed;}   // buffer answers command() passed on to handle()
// Per amplifier: device id, revision, EINT1, EINT2 while playing.
extern "C" {volatile uint32_t native_audio_amps[CS35_AMPS][4];}
// The microphone path (audio bit 2, after the speaker graphs): [0] stage (positive progress, negative the step that failed), [1] last PRM
// status, [2] codec rail (bit 0 found, bit 1 voted), [3] TX SoundWire master version, [4] its link status, [5] device status register
// (2 bits per device number), [6] device 1 id bytes 5..4 | 3..0 low word, [7] high word, [8] the codec's efuse register, [9] its chip
// id registers, [10] TX macro MCLK control, [11] VA macro MCLK control, [12] master interrupt status, [13] component parameters,
// [14] reads that timed out, [15] ms the stage took
extern "C" {volatile int32_t native_mic_stats[16];}
// After the TX master start: TX macro 0x0/0x4/0x8/0x90, VA macro 0x0/0x4/0x80, master 0x4/0x18/0x1044/0x104c/0x5060/0x5064/0x5000, the TX
// SoundWire clock pin configuration, the slew register
extern "C" {volatile uint32_t native_mic_regs[16];}
extern "C" {volatile uint64_t native_audio_pa;}   // the DSP period buffer
// PMIC discovery result, hardware config, nonzero envelopes, successful starts,
// successful stops, and failed SPMI writes. Then fault, HPWR, play, amplitude,
// VMAX, enable, boost revision/status, routing, duration, power-ready count,
// self-test result, read errors and the latest pulse's input peak.
extern "C" {volatile uint32_t native_haptics_stats[20];}
extern "C" int socrates_haptics_publish_ready(void);

namespace {
constexpr uint32_t kIntentSize = 512, kIntentCount = 20, kRing = 16, kMessage = 128;
constexpr uint32_t kPort = 0x2001;                   // our GPR port; every answer comes back to it
constexpr uint32_t kRate = SHENG_AUDIO_RATE, kChannels = SHENG_AUDIO_OUT_CHANNELS, kPeriodFrames = SHENG_AUDIO_PERIOD_FRAMES;
constexpr uint32_t kPeriodBytes = kPeriodFrames * kChannels * 2, kSlots = 8, kBufferBytes = 64 * 1024;
constexpr uint64_t kGcc = 0x00100000ULL, kTlmm = 0x0f100000ULL, kSmmu = 0x15000000ULL;
constexpr uint64_t kSe[2] = {0x00a94000ULL, 0x00880000ULL};
// GCC (gcc-sm8550.c): vote registers and bits, branch halt registers, the engines' DFS clock sources.
constexpr uint32_t kVote2 = 0x52010, kVote2Bits = 0x1fu;
constexpr uint32_t kHalts[] = {0x233cc, 0x233d0, 0x233d4, 0x23004, 0x1e004};
constexpr uint32_t kRcg[2] = {0x18628, 0x1e010};
// TLMM pins: secondary MI2S (function 1, 8 mA), I2C (function 2, pull-up), amplifier reset.
constexpr unsigned kI2sPins[] = {121, 122, 123, 124}, kI2cPins[] = {0,1};
uintptr_t resets[2];
bool faulted;
PlaybackWatch playback;
constexpr uint16_t kStreams[] = {0x1001, 0x1081, 0x1061};
// GENI I2C at 400 kHz from 19.2 MHz (i2c-qcom-geni.c): divider 2, high 5, low 11, cycle 22.
constexpr uint32_t kSclCounters = 5u << 20 | 11u << 10 | 22u, kClkCfg = 2u << 4 | 1u;

constexpr uint32_t kInFlight=4;
static_assert(kChannels==2 && kPeriodFrames==480 && kRate==48000);
static_assert(kInFlight*kPeriodFrames+SpeakerPCM::lag==NATIVE_IOA2_DEFAULT_OUT_LATENCY_FRAMES);
NativeIOA2SharedState speaker{};
SpeakerPCM pcm{};

struct Region {OSSharedPtr<IOMemoryMap> keep; uintptr_t va = 0;};
bool mapRegion(uint64_t phys, uint64_t length, Region &region, IOOptionBits cache = kIOMapInhibitCache) {
    const uint64_t pageMask = uint64_t(PAGE_SIZE) - 1u;
    const uint64_t offset = phys & pageMask;
    const uint64_t span = (length + offset + pageMask) & ~pageMask;
    IODeviceMemory *memory = IODeviceMemory::withRange(phys - offset, span);
    if (!memory) return false;
    region.keep = OSSharedPtr<IOMemoryMap>(memory->map(kIOMapAnywhere | cache), OSNoRetain);
    memory->release();
    region.va = region.keep ? static_cast<uintptr_t>(region.keep->getVirtualAddress() + offset) : 0;
    return region.va != 0;
}
uint32_t rd32(uintptr_t base, uint32_t reg) {return *reinterpret_cast<volatile uint32_t *>(base + reg);}
void wr32(uintptr_t base, uint32_t reg, uint32_t value) {
    *reinterpret_cast<volatile uint32_t *>(base + reg) = value;
    __asm__ volatile("dsb sy" ::: "memory");
}
void cacheClean(const void *p, size_t len) {
    uint64_t ctr;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    const size_t line = 4u << ((ctr >> 16) & 15);
    for (uintptr_t a = reinterpret_cast<uintptr_t>(p) & ~(line - 1), end = reinterpret_cast<uintptr_t>(p) + len; a < end; a += line)
        __asm__ volatile("dc cvac, %0" :: "r"(a) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
}
uint32_t ioRd(void *ctx, uint32_t reg) {return rd32(reinterpret_cast<uintptr_t>(ctx), reg);}
void ioWr(void *ctx, uint32_t reg, uint32_t value) {wr32(reinterpret_cast<uintptr_t>(ctx), reg, value);}
uint32_t smmuRd(void *ctx, unsigned o) {return rd32(reinterpret_cast<uintptr_t>(ctx), o);}
void smmuWr(void *ctx, unsigned o, uint32_t v) {wr32(reinterpret_cast<uintptr_t>(ctx), o, v);}
int32_t smmuErrorCode(const char *e) {
    static const char *const names[] = {"SMMU AArch64 stage 1 unsupported", "DMA exceeds SMMU address width", "unsupported SMMU geometry",
        "conflicting stream mapping", "reserved context bank is not a bypass bank", "no free stream-match group",
        "SMMU bypass bank readback", "SMMU stream context readback", "SMMU stream mapping readback", "no free context bank", "bad window",
        "SMMU window bank readback", "SMMU window stream readback"};
    for (unsigned i = 0; i < sizeof names / sizeof *names; ++i) if (strcmp(e, names[i]) == 0) return static_cast<int32_t>(i) + 1;
    return 99;
}
uint64_t nowMs() {uint64_t ns; absolutetime_to_nanoseconds(mach_absolute_time(), &ns); return ns / 1000000;}

// Socrates stock DT: PM8550B SID 7, HAP_CFG at f000 and HAP_PTN at f100.
// HAP525 uses a 5 us period step and a hardware-dependent VMAX step.
extern "C" {
extern volatile uint32_t soc_tap[3];
extern volatile uint32_t soc_drive[10];
extern volatile uint32_t soc_probe[6];
extern volatile int32_t native_buttons_stats[10];
}
struct SocratesActuator {
    static constexpr uint8_t kRevision = 0x01, kFaultStatus = 0x0c, kHardwareConfig = 0x0d;
    static constexpr uint8_t kEnable = 0x46, kVmax = 0x48, kWaveform = 0x49;
    static constexpr uint8_t kPlay = 0x4c, kPeriodHigh = 0x5c, kPeriodLow = 0x5d;
    static constexpr uint8_t kAutores = 0x63, kAmplitude = 0x26;
    static constexpr uint8_t kPower = 0x0b, kPriority = 0x4b, kSwr = 0x4e, kCalibration = 0x72;
    static constexpr uint8_t kBrake = 0x50, kBrakeAmp = 0x70;
    static constexpr uint8_t kDirect = 0x01, kBrakeOn = 0x08, kPlayOn = 0x80;
    static constexpr uint32_t kTimeoutMs = 30, kTapMs = 40, kAuditMs = 8;
    Region core, ownership, observer, channels;
    IOLock *lock = nullptr;
    thread_call_t watchdog = nullptr;
    int config = -1, pattern = -1, boost = -1;
    bool armed = false, configured = false, playing = false;
    bool reportedPulse = false, audited = false, trailing = false;
    uint8_t vmaxCode = 0;
    uint64_t lastSampleMs = 0, startedMs = 0;
    // HAP525 revision 4: Direct is an 8-bit register on both observed
    // configurations. Keep voltage selection independent of signal scaling.
    static constexpr uint8_t kDefaultFloor = 96, kTapFloor = 100, kHoldFloor = 112;
    static_assert(kDefaultFloor <= kTapFloor && kTapFloor < kHoldFloor && kHoldFloor <= 127);
    uint8_t hw = 0, attack = 0, lastPlain = 0;
    bool stable = false;

    int readStatus(int apid, uint8_t reg, uint8_t &value) {
        const br_arbiter arb{nullptr, nullptr, 0};
        const int status = br_read8(reinterpret_cast<volatile uint32_t *>(observer.va), &arb, apid, reg, &value);
        if (status) __atomic_add_fetch(&native_haptics_stats[18], 1u, __ATOMIC_RELAXED);
        return status;
    }

    bool read(int apid, uint8_t reg, uint8_t &value) {
        return readStatus(apid, reg, value) == 0;
    }

    bool write(int apid, uint8_t reg, uint8_t value) {
        const int status = br_write8(reinterpret_cast<volatile uint32_t *>(channels.va), apid, reg, value);
        if (status) __atomic_add_fetch(&native_haptics_stats[5], 1u, __ATOMIC_RELAXED);
        return status == 0;
    }

    bool update(uint8_t reg, uint8_t mask, uint8_t value) {
        uint8_t current = 0;
        return read(config, reg, current) && write(config, reg, uint8_t((current & ~mask) | value));
    }

    bool healthy() {
        uint8_t fault = 0;
        if (!read(config, kFaultStatus, fault)) return false;
        native_haptics_stats[6] = fault;
        return !(fault & 7u);
    }

    // PM8550B AUTO_RES_ERROR is latched after some pulses. Only acknowledge
    // that bit while stopped. Keep power/short faults and live audits strict.
    bool readyForPulse() {
        uint8_t fault = 0;
        if (playing || !read(config, kFaultStatus, fault)) return false;
        native_haptics_stats[6] = fault;
        if (fault == 0x02) {
            constexpr uint8_t kFaultClear = 0x66;
            if (!write(config, kFaultClear, 0x02) || !healthy()) return false;
            if (!reportedRecovery) {
                reportedRecovery = true;
                IOLog("socrates-haptics: AUTO_RES latch cleared before pulse\n");
            }
            return true;
        }
        return !(fault & 7u);
    }
    bool reportedRecovery = false;

    bool setup() {
        constexpr unsigned period = 5714u / 5u;
        // Select SPMI rather than the haptics SoundWire slave. Program the
        // socrates LRA and closed-loop brake while the output is disabled.
        if (!write(config, kPlay, 0) || !update(kSwr, 0xe0, 0) ||
            !update(kPriority, 0x10, 0x10) || !update(kEnable, 0x80, 0) ||
            !write(config, kVmax, vmaxCode) || !update(kWaveform, 0x13, 1) ||
            !update(kBrake, 0xcf, 0x41)) return false;
        constexpr uint8_t brake[] = {0xff, 0x3f, 0x1f, 0, 0, 0, 0, 0};
        for (unsigned i = 0; i < sizeof(brake); ++i)
            if (!write(pattern, uint8_t(kBrakeAmp + i), brake[i])) return false;
        uint8_t vmax = 0, swr = 0, priority = 0;
        if (!update(kCalibration, 0x0c, 0x04) || !update(kPeriodHigh, 0x0f, period >> 8) ||
            !write(config, kPeriodLow, uint8_t(period)) || !update(kAutores, 0x80, 0x80) ||
            !read(config, kVmax, vmax) || !read(config, kSwr, swr) ||
            !read(config, kPriority, priority)) return false;
        native_haptics_stats[10] = vmax;
        native_haptics_stats[14] = (uint32_t(priority) << 8) | swr;
        return vmax == vmaxCode && !(swr & 0xe0) && (priority & 0x10);
    }

    uint32_t snapshot(int apid, uint8_t reg) {
        uint8_t value = 0;
        return read(apid, reg, value) ? value : 0xffu;
    }

    // Match only an existing nonzero IOA2 burst. Classify once, at onset.
    // A release can precede delivery via the audio ring by a few buckets.
    uint8_t touchAttack(uint64_t t) const {
        if (!stable || (hw != 0x03 && hw != 0x10) || native_buttons_stats[3]) return 0;
        const uint32_t down = __atomic_load_n(&soc_tap[0], __ATOMIC_ACQUIRE);
        const uint32_t up = __atomic_load_n(&soc_tap[1], __ATOMIC_ACQUIRE);
        if (!down && (!up || uint32_t(t) - up > 120)) return 0;
        const uint32_t age = down ? uint32_t(t) - down : __atomic_load_n(&soc_tap[2], __ATOMIC_RELAXED);
        if (age > 6000) return 0;
        return age >= 180 ? kHoldFloor : kTapFloor;
    }

    // Once per pulse on the watchdog, never wait for power in the audio callback.
    bool auditLocked() {
        audited = true;
        auto *v = native_haptics_stats;
        v[7] = snapshot(config, kPower);
        v[8] = snapshot(config, kPlay);
        uint8_t measured = 0;
        const bool valid = read(pattern, kAmplitude, measured);
        v[9] = valid ? measured : 0x100u;
        v[11] = snapshot(config, kEnable);
        if (boost >= 0)
            v[13] = (snapshot(boost, 0x41) << 16) | (snapshot(boost, 0x46) << 8) | snapshot(boost, 0x0b);
        const bool ready = v[7] != 0xffu && (v[7] & 3u) == 3u &&
                           v[8] == (kPlayOn | kBrakeOn | kDirect);
        const bool ok = healthy();
        if (attack && valid && ready && ok && v[9] == soc_drive[6])
            __atomic_add_fetch(&soc_drive[7], 1u, __ATOMIC_RELAXED);
        if (ready)
            __atomic_add_fetch(&v[16], 1u, __ATOMIC_RELAXED);
        return ok;
    }

    void stopLocked() {
        if (!playing) return;
        const bool stopped = write(config, kPlay, kBrakeOn | kDirect);
        native_haptics_stats[15] = uint32_t(nowMs() - startedMs);
        write(pattern, kAmplitude, 0);
        playing = !stopped;
        if (playing) {
            if (update(kEnable, 0x80, 0)) playing = false;
            configured = false;
            armed = false;
        }
        attack = 0;
        if (!playing) __atomic_add_fetch(&native_haptics_stats[4], 1u, __ATOMIC_RELAXED);
    }

    void scheduleWatchdog(uint32_t delayMs) {
        uint64_t deadline = 0;
        clock_interval_to_deadline(delayMs, kMillisecondScale, &deadline);
        thread_call_enter_delayed(watchdog, deadline);
    }

    static void onWatchdog(thread_call_param_t param, thread_call_param_t) {
        auto &self = *static_cast<SocratesActuator *>(param);
        IOLockLock(self.lock);
        if (self.playing) {
            const uint64_t end = self.trailing ? self.startedMs + kTapMs :
                self.lastSampleMs + kTimeoutMs;
            if (self.armed && !self.audited && nowMs() < end && !self.auditLocked())
                self.armed = false;
            const uint64_t now = nowMs();
            // Do not leave a boosted last sample active beyond the touch
            // window when IOA2 stalls before its trailing zero.
            const uint64_t limit = self.startedMs + kTapMs;
            if (self.armed && self.attack && now >= limit && now < end) {
                self.attack = 0;
                self.armed = self.write(self.pattern, kAmplitude, self.lastPlain);
            }
            const uint64_t next = self.attack && limit < end ? limit : end;
            if (self.armed && now < next) self.scheduleWatchdog(uint32_t(next - now));
            else {
                self.stopLocked();
                if (self.playing) self.scheduleWatchdog(kTimeoutMs);
            }
        }
        IOLockUnlock(self.lock);
    }

    // Called on audioThread, before IOA2 decides whether to create Actuator.
    // A failed read used to suppress this endpoint until the next boot.
    // Only replay the read-only identity transaction. Never retry a PLAY,
    // a fault acknowledgement, a remap or an ownership refusal here.
    static constexpr unsigned kProbeAttempts = 8;
    bool probeIdentity() {
        for (unsigned i = 0; i < 6; ++i) soc_probe[i] = 0;
        for (unsigned attempt = 0; attempt < kProbeAttempts; ++attempt) {
            if (attempt) {
                const uint32_t delay = 1u << attempt; // 2, 4, ..., 128 ms
                soc_probe[4] += delay;
                IOSleep(delay);
            }
            soc_probe[0] = attempt + 1;
            uint8_t cfg = 0, ptn = 0, h0 = 0, h1 = 0, h2 = 0;
            unsigned stage = 1;
            int rc = readStatus(config, kRevision, cfg);
            if (!rc) { stage = 2; rc = readStatus(pattern, kRevision, ptn); }
            soc_probe[3] = (uint32_t(cfg) << 8) | ptn;
            if (!rc && (cfg != 4 || ptn != 4)) {
                // A successful but unsupported revision must never arm.
                stage = 3;
                rc = ENXIO;
            }
            if (!rc) { stage = 4; rc = readStatus(config, kHardwareConfig, h0); }
            if (!rc) { stage = 5; rc = readStatus(config, kHardwareConfig, h1); }
            if (!rc) { stage = 6; rc = readStatus(config, kHardwareConfig, h2); }
            if (rc) {
                soc_probe[1] = stage;
                soc_probe[2] = unsigned(rc);
                continue;
            }

            // Do not vote across attempts. A mixed HW_CONFIG keeps the
            // conservative direct setting and never enables touch gain.
            stable = h0 == h1 && h1 == h2;
            hw = h0;
            soc_drive[0] = (uint32_t(h0) << 16) | (uint32_t(h1) << 8) | h2;
            soc_drive[1] = stable;
            vmaxCode = uint8_t(1400u / ((!stable || (hw & 2u)) ? 50u : 32u));
            __atomic_store_n(&native_haptics_stats[1], hw, __ATOMIC_RELAXED);
            soc_probe[5] = 1;
            return true;
        }
        return false;
    }

    static int start(void *ctx) {
        auto &self = *static_cast<SocratesActuator *>(ctx);
        if (self.watchdog) return 0;
        __atomic_store_n(&native_haptics_stats[0], 1u, __ATOMIC_RELAXED);
        if (!mapRegion(0xc400000, 0x3000, self.core) ||
            !mapRegion(0xc42d000, 0x4000, self.ownership)) return ENXIO;
        const br_arbiter arb{reinterpret_cast<volatile uint32_t *>(self.core.va),
                             reinterpret_cast<volatile uint32_t *>(self.ownership.va), 0};
        const uint32_t version = arb.core[0];
        const uint32_t count = arb.core[BR_FEATURES / 4] & BR_FEATURES_APIDS_MASK;
        if (version < BR_VERSION_V7_MIN || version >= BR_VERSION_V8_MIN || !count || count > 1024u)
            return ENXIO;
        int configOwner = -1, patternOwner = -1;
        self.config = bc_find(&arb, count, 0x7f0, &configOwner);
        self.pattern = bc_find(&arb, count, 0x7f1, &patternOwner);
        if (self.config < 0 || self.pattern < 0 || configOwner != arb.ee || patternOwner != arb.ee) {
            IOLog("socrates-haptics: SPMI config APID/owner %d/%d pattern %d/%d\n",
                  self.config, configOwner, self.pattern, patternOwner);
            return ENXIO;
        }
        if (!mapRegion(0xc440000, count * BR_OBS_APID_STRIDE, self.observer) ||
            !mapRegion(0xc500000, count * BR_CHNL_APID_STRIDE, self.channels)) return ENXIO;
        if (!self.probeIdentity()) {
            IOLog("socrates-haptics: probe exhausted tries=%u stage=%u rc=%u rev=%x\n",
                  soc_probe[0], soc_probe[1], soc_probe[2], soc_probe[3]);
            return ENXIO;
        }
        // Read-only diagnostics. Never change boost voltage, protection or ownership.
        int owner = -1;
        self.boost = bc_find(&arb, count, 0x7f2, &owner);
        native_haptics_stats[12] = self.boost < 0 ? 0xffffu :
            (self.snapshot(self.boost, 1) << 8) | self.snapshot(self.boost, 0);
        self.lock = IOLockAlloc();
        if (!self.lock) return ENOMEM;
        self.watchdog = thread_call_allocate(onWatchdog, &self);
        if (!self.watchdog) {
            IOLockFree(self.lock);
            self.lock = nullptr;
            return ENOMEM;
        }
        __atomic_store_n(&native_haptics_stats[0], 2u, __ATOMIC_RELAXED);
#if defined(SOCRATES_HAPTICS_SELFTEST) && SOCRATES_HAPTICS_SELFTEST
        // Diagnostic build only. This runs before the actuator endpoint is
        // published. Submit through the same guarded path as a UI event.
        for (unsigned tap = 0; tap < 2; ++tap) {
            const uint32_t before = native_haptics_stats[16];
            arm(ctx);
            for (unsigned tick = 0; tick < 4; ++tick) {
                submitAmplitude(ctx, 127);
                IOSleep(12);
            }
            cancel(ctx);
            if (native_haptics_stats[16] > before)
                native_haptics_stats[17] = native_haptics_stats[17] | (1u << tap);
            IOLog("socrates-haptics: boot tap %u ready-mask=%x fault=%x hpwr=%x play=%x amp=%x ms=%u\n",
                  tap, native_haptics_stats[17], native_haptics_stats[6], native_haptics_stats[7],
                  native_haptics_stats[8], native_haptics_stats[9], native_haptics_stats[15]);
            if (native_haptics_stats[6] || native_haptics_stats[5]) break;
            if (!tap) IOSleep(150);
        }
#endif
        IOLog("socrates-haptics: PM8550B direct-play ready\n");
        return 0;
    }

    static void arm(void *ctx) {
        auto &self = *static_cast<SocratesActuator *>(ctx);
        IOLockLock(self.lock);
        if (!self.playing) self.armed = true;
        IOLockUnlock(self.lock);
    }

    // NativeIOA2 delivers an unsigned 7-bit envelope. HAP525 PTN
    // DIRECT_PLAY (0x26) has an unsigned 8-bit full scale. Keep VMAX
    // at the board default and the old mapping on other hardware.
    static uint8_t directCode(uint8_t envelope) {
        return uint8_t((uint32_t(envelope) * 255u + 63u) / 127u);
    }

    static void submitAmplitude(void *ctx, uint8_t amplitude) {
        auto &self = *static_cast<SocratesActuator *>(ctx);
        amplitude &= 0x7f;
        if (amplitude) __atomic_add_fetch(&native_haptics_stats[2], 1u, __ATOMIC_RELAXED);
        IOLockLock(self.lock);
        const uint64_t now = nowMs();
        self.directLocked(amplitude, now);
        IOLockUnlock(self.lock);
    }

    void directLocked(uint8_t amplitude, uint64_t now) {
        auto &self = *this;
        if (!self.armed) {
            self.stopLocked();
        } else if (!amplitude) {
            // NativeIOA2 can deliver the peak and its trailing zero together.
            // A real cancel still stops immediately, even inside this window.
            if (self.playing && now < self.startedMs + kTapMs) {
                self.trailing = true;
                if (self.audited) self.scheduleWatchdog(uint32_t(self.startedMs + kTapMs - now));
            } else self.stopLocked();
        } else {
            const bool fresh = !self.playing;
            if (fresh) {
                self.attack = self.touchAttack(now);
                native_haptics_stats[19] = 0;
                self.armed = self.readyForPulse();
                if (self.armed && !self.configured) self.configured = self.setup();
            }
            if (amplitude > native_haptics_stats[19]) native_haptics_stats[19] = amplitude;
            const bool wide = self.stable && self.hw == 3u;
            self.lastPlain = wide ? directCode(amplitude) : amplitude;
            if (native_buttons_stats[3] || (!fresh && now - self.startedMs >= kTapMs))
                self.attack = 0;
            if (fresh || now - self.startedMs < kTapMs) {
                const uint8_t peak = uint8_t(native_haptics_stats[19]);
                const uint8_t floor = self.attack ? self.attack : kDefaultFloor;
                amplitude = peak < floor ? floor : peak;
            }
            // Outside the touch attack keep E16HY's response, including
            // button chords, notifications and the rest of a long waveform.
            const uint8_t drive = (self.attack || wide)
                ? directCode(amplitude) : amplitude;
            if (!self.armed || !self.configured || !self.write(self.pattern, kAmplitude, drive) ||
                (fresh && !self.update(kEnable, 0x80, 0x80))) {
                self.armed = false;
                self.stopLocked();
                IOLog("socrates-haptics: direct-play setup or amplitude write failed\n");
            } else {
                if (self.attack) {
                    soc_drive[5] = native_haptics_stats[19];
                    soc_drive[6] = drive;
                }
                self.trailing = false;
                self.lastSampleMs = nowMs();
                if (fresh) {
                    self.startedMs = self.lastSampleMs;
                    self.audited = false;
                    // A timed-out PLAY command may still have reached the PMIC.
                    self.playing = true;
                    if (self.write(self.config, kPlay, kPlayOn | kBrakeOn | kDirect)) {
                        __atomic_add_fetch(&native_haptics_stats[3], 1u, __ATOMIC_RELAXED);
                        const unsigned path = self.attack == kHoldFloor ? 3u :
                            (self.attack ? 2u : 4u);
                        __atomic_add_fetch(&soc_drive[path], 1u, __ATOMIC_RELAXED);
                        if (native_buttons_stats[3])
                            __atomic_add_fetch(&soc_drive[8], 1u, __ATOMIC_RELAXED);
                        self.scheduleWatchdog(kAuditMs);
                        if (!self.reportedPulse) {
                            self.reportedPulse = true;
                            IOLog("socrates-haptics: actuator 8-bit tap40 input=%u\n", amplitude);
                        }
                    } else {
                        self.armed = false;
                        self.stopLocked();
                        if (self.playing) self.scheduleWatchdog(kTimeoutMs);
                    }
                }
            }
        }
    }

    static void cancel(void *ctx) {
        auto &self = *static_cast<SocratesActuator *>(ctx);
        IOLockLock(self.lock);
        self.armed = false;
        self.stopLocked();
        IOLockUnlock(self.lock);
    }
};

SocratesActuator actuator;
void fail(int step) {
    native_audio_stats[0] = -step;
    IOLog("soc-au: FAIL step=%d dsp=%d amps=%x/%x/%x i2cf=%d\n", step, native_audio_stats[1],
          native_audio_stats[6], native_audio_stats[7], native_audio_stats[8], native_audio_stats[13]);
}
void stage(int step) {native_audio_stats[0] = step;}

struct Audio {
    Region gccLow, gcc18, gcc1e, gcc23, gccVote, smmu, se[2];
    Region pins[16];
    unsigned pinCount;
    GeniI2c bus[2];
    OSSharedPtr<IOBufferMemoryDescriptor> buffer;
    uint8_t *bufferVa;
    uint64_t bufferPa;
    Region low;
    uint64_t dspAddr;   // the buffer as the DSP takes it
    ShengAdspChannel *channel;
    IOLock *lock;
    IOSimpleLock *ringLock;
    struct {uint32_t length; uint8_t data[kMessage];} ring[kRing];
    uint32_t ringHead, ringCount, token, handle;
    volatile uint32_t up;

    volatile uint32_t serving;
    bool running;
    uint64_t next,done;
    uint32_t inFlight,epoch,tokenBase;
};
Audio gAudio;

// DSP thread: copy and wake, nothing else.
void dspState(void *, int up) {
    native_audio_service[4]=up?1:0;
    __atomic_store_n(&gAudio.up, up ? 1u : 0u, __ATOMIC_RELEASE);
    IOLockWakeup(gAudio.lock, &gAudio.ringCount, false);
}
void dspReceive(void *, const uint8_t *data, uint32_t length) {
    IOSimpleLockLock(gAudio.ringLock);
    if (gAudio.ringCount < kRing) {
        auto &slot = gAudio.ring[(gAudio.ringHead + gAudio.ringCount) % kRing];
        slot.length = length < kMessage ? length : kMessage;
        memcpy(slot.data, data, slot.length);
        gAudio.ringCount++;
    }
    IOSimpleLockUnlock(gAudio.ringLock);
    IOLockWakeup(gAudio.lock, &gAudio.ringCount, false);
}
// The next answer, waiting up to ms; false on timeout.
bool nextAnswer(ArAnswer &a, uint32_t ms) {
    const uint64_t end = nowMs() + ms;
    for (;;) {
        uint8_t data[kMessage];
        uint32_t length = 0;
        IOSimpleLockLock(gAudio.ringLock);
        if (gAudio.ringCount) {
            auto &slot = gAudio.ring[gAudio.ringHead];
            length = slot.length;
            memcpy(data, slot.data, length);
            gAudio.ringHead = (gAudio.ringHead + 1) % kRing;
            gAudio.ringCount--;
        }
        IOSimpleLockUnlock(gAudio.ringLock);
        if (length) {
            if (ar_parse(data, length, &a) == ArBad) continue;
            native_audio_stats[2] = native_audio_stats[2] + 1;
            native_audio_stats[12] = (int32_t)a.opcode;
            return true;
        }
        const uint64_t now = nowMs();
        if (now >= end) return false;
        uint64_t deadline;
        clock_interval_to_deadline((uint32_t)(end - now), kMillisecondScale, &deadline);
        IOLockLock(gAudio.lock);
        if (!gAudio.ringCount) IOLockSleepDeadline(gAudio.lock, &gAudio.ringCount, deadline, THREAD_UNINT);
        IOLockUnlock(gAudio.lock);
    }
}
bool send(const uint8_t *packet, uint32_t length) {return length && sheng_adsp_send(gAudio.channel, packet, length) == 0;}
// Sends an APM command and waits for its basic result (or, for the map, the handle).
// Buffer answers that arrive while a command waits for its result belong to the running streams: once the service runs they go to handle()
// ([audio-sync] passed=). Dropping them (until i537) left inFlight / capInFlight counting buffers the DSP had returned, so every graph
// command during playback or capture shrank the DSP's queue until the stream starved: the stutter of playback and recordings.
void handle(const ArAnswer &a);
bool command(uint32_t length, const uint8_t *packet, uint32_t opcode) {
    if (!send(packet, length)) return false;
    ArAnswer a;
    const uint64_t end = nowMs() + 2000;
    while (nowMs() < end) {
        if (!nextAnswer(a, 2000)) break;
        if (a.opcode == AR_OP_MEM_MAP_DONE && opcode == AR_OP_MEM_MAP) {gAudio.handle = a.handle; native_audio_stats[3] = (int32_t)a.handle; return true;}
        if (a.opcode == GPR_OP_BASIC_RESULT && a.result_opcode == opcode) {native_audio_stats[1] = (int32_t)a.status; return a.status == 0;}
        if ((a.opcode == AR_OP_PRM_REQUEST_DONE && opcode == AR_OP_PRM_REQUEST) || (a.opcode == AR_OP_PRM_RELEASE_DONE && opcode == AR_OP_PRM_RELEASE)) {
            native_mic_stats[1] = (int32_t)a.status;
            return a.status == 0;
        }
        if (gAudio.serving && (a.opcode == AR_OP_WRITE_DONE || a.opcode == AR_OP_READ_DONE)) {
            handle(a);
            native_audio_passed = native_audio_passed + 1;
        }
    }
    native_audio_stats[1] = -60;
    return false;
}

// One I2C transfer on bus b, waiting by polling (20 us steps, 20 ms per stage of the timeout ladder).
bool transfer(unsigned b, uint8_t address, const Cs35Action &act, uint32_t *value) {
    GeniI2c &g = gAudio.bus[b];
    g.address = address;
    const int started = act.read_length ? geni_i2c_start_read_bytes(&g, act.bytes, act.length, act.read_length)
                                        : geni_i2c_start_write_bytes(&g, act.bytes, act.length);
    if (started) return false;
    for (int stageLeft = 3; stageLeft > 0; ) {
        for (unsigned i = 0; i < 1000; ++i) {
            const int r = geni_i2c_poll(&g);
            if (r == GeniDone) {if (value) *value = cs35_wire_value(g.rx); return true;}
            if (r == GeniFailed) {native_audio_stats[13] = native_audio_stats[13] + 1; return false;}
            IODelay(20);
        }
        const int r = geni_i2c_timeout(&g);
        if (r != GeniPending) break;
        --stageLeft;
    }
    native_audio_stats[13] = native_audio_stats[13] + 1;
    return false;
}
struct Amp {
    uint8_t addr;
    bool read(unsigned reg,unsigned &v) {
        Cs35Action a={};
        pack(a.bytes,reg); a.length=4; a.read_length=4;
        return transfer(1,addr,a,&v);
    }
    static void pack(uint8_t *buf,unsigned v) {
        for (int i=0;i<4;i++) buf[i]=(uint8_t)(v>>(24-8*i));
    }
    bool write(unsigned reg,unsigned v) {
        Cs35Action a={};
        pack(a.bytes,reg); pack(a.bytes+4,v); a.length=8;
        return transfer(1,addr,a,nullptr);
    }
    void wait() {IOSleep(1);}
};
Amp amps[2]={{socamp::left},{socamp::right}};
void silence() {
    for (auto p:resets) if (p) wr32(p,4,0);
    faulted=true;
    native_audio_stats[8]=3;
}
// The DSP's audio streams in pass-through (the bypass bank the storage and touch drivers share). Programming a translating context for
// them reset the board every time (i496 to i502, whatever bank or table): the hypervisor does not let the kernel translate them.
bool setupSmmu() {
    if (!mapRegion(kSmmu, TB_APPS_SMMU_SIZE, gAudio.smmu)) return false;
    struct smmu_io io = {reinterpret_cast<void *>(gAudio.smmu.va), smmuRd, smmuWr};
    AppsSmmuLock smmuGuard;
    if (!smmuGuard.ready()) return false;
    int32_t result = 0;
    for (unsigned i = 0; i < sizeof kStreams / sizeof *kStreams; ++i) {
        struct smmu_plan plan = smmu_plan_bypass(&io, kStreams[i], gAudio.bufferPa, kBufferBytes);
        const char *e = plan.error ? plan.error : smmu_configure_bypass(&io, &plan, kStreams[i]);
        if (!e) result |= 1 << i;
        else if (!(result >> 8)) result |= smmuErrorCode(e) << 8;
    }
    native_audio_stats[9] = result;
    return (result & 1) != 0;
}

// The DSP takes 32-bit buffer addresses (its client hands it 32-bit IOVAs; i491 to i495: a buffer above 4 GiB was refused with status 1),
// and every page the kernel owns lies above 4 GiB. The buffer is 64 KiB of low DRAM the UEFI memory map leaves conventional and nothing
// uses after boot (the gap 0xCCF80000 to 0xD8000000; audio-pa moves it), mapped write-combined (normal non-cacheable: memset and
// memcpy need normal memory). The DSP takes it as address | stream index << 32: index 1 of the audio streams (0x1001 & 0xf), as its
// client sends it; i491 to i495 sent a 36-bit address, whose upper word the DSP read as stream 8 and refused with status 1.
extern "C" unsigned long gPhysBase;
constexpr uint64_t kLowBuffer = 0xd0000000ULL;
bool setupBuffer() {
    uint64_t pa = kLowBuffer;
    if (gPhysBase < pa + kBufferBytes) return false;

    if ((pa & 0xfff) || pa + kBufferBytes > 0x100000000ULL || !mapRegion(pa, kBufferBytes, gAudio.low, kIOMapWriteCombineCache)) return false;
    gAudio.bufferPa = pa;
    gAudio.dspAddr = pa | 1ull << 32;
    gAudio.bufferVa = reinterpret_cast<uint8_t *>(gAudio.low.va);
    native_audio_pa = gAudio.bufferPa;
    memset(gAudio.bufferVa, 0, kBufferBytes);
    return true;
}

bool setupPins() {
    auto pin = [](unsigned gpio) -> uintptr_t {
        if (gAudio.pinCount >= 16 || !mapRegion(kTlmm + tb_tlmm_ctl(gpio), 0x1000, gAudio.pins[gAudio.pinCount])) return 0;
        return gAudio.pins[gAudio.pinCount++].va;
    };
    for (unsigned g : kI2sPins) {uintptr_t p = pin(g); if (!p) return false; wr32(p, 0, 1u << 2 | 3u << 6);}
    for (unsigned g : kI2cPins) {uintptr_t p = pin(g); if (!p) return false; wr32(p, 0, 2u << 2 | 0u << 6 | 3u);}
    resets[0]=pin(182); resets[1]=pin(183);
    const uintptr_t select=pin(68);
    if (!resets[0] || !resets[1] || !select) return false;
    auto output=[](uintptr_t p,uint32_t cfg){
        const unsigned eg=(rd32(p,0)&0x800)?0x1000:0;
        wr32(p,4,0); wr32(p,0,eg|cfg);
    };
    for(auto p:resets) output(p,0x3c0);
    output(select,0x200);
    IOSleep(5);
    for(auto p:resets) wr32(p,4,2);
    IOSleep(20);
    return true;
}

bool setupClocks() {
    if (!mapRegion(kGcc, 0x1000, gAudio.gccLow) || !mapRegion(kGcc + 0x18000, 0x1000, gAudio.gcc18) ||
        !mapRegion(kGcc + 0x1e000, 0x1000, gAudio.gcc1e) || !mapRegion(kGcc + 0x23000, 0x1000, gAudio.gcc23) ||
        !mapRegion(kGcc + 0x52000, 0x1000, gAudio.gccVote)) return false;
    wr32(gAudio.gccVote.va, TB_GCC_GPLL0_ENABLE & 0xfff, rd32(gAudio.gccVote.va, TB_GCC_GPLL0_ENABLE & 0xfff) | 1u);
    for (unsigned i = 0; i < 10000 && !(rd32(gAudio.gccLow.va, TB_GCC_GPLL0_MODE) & (1u << 31)); ++i) IODelay(10);
    if (sm8550_gcc_update32) {
        if (!sm8550_gcc_update32(reinterpret_cast<volatile uint32_t *>(gAudio.gccVote.va + (kVote2 & 0xfff)),0,kVote2Bits)) return false;
    } else wr32(gAudio.gccVote.va, kVote2 & 0xfff, rd32(gAudio.gccVote.va, kVote2 & 0xfff) | kVote2Bits);
    auto halt = [](uint32_t reg) -> uint32_t {
        const uintptr_t page = (reg >> 12) == 0x18 ? gAudio.gcc18.va : (reg >> 12) == 0x1e ? gAudio.gcc1e.va : gAudio.gcc23.va;
        return rd32(page, reg & 0xfff);
    };
    bool ok = false;
    for (unsigned i = 0; i < 2000 && !ok; ++i) {
        ok = true;
        for (uint32_t reg : kHalts) {const uint32_t v = halt(reg); if ((v & TB_CBCR_CLK_OFF) && !(v & 2u)) ok = false;}
        if (!ok) IODelay(10);
    }
    return ok;   // never touch an engine without running clocks
}

// Brings one engine to I2C at 400 kHz if the boot loader left it unconfigured, then hands it to the transfer core.
bool setupBus(unsigned b) {
    if (!mapRegion(kSe[b], TB_SE_SIZE, gAudio.se[b])) return false;
    const uintptr_t se = gAudio.se[b].va;
    const uintptr_t rcg = (b == 0 ? gAudio.gcc18.va : gAudio.gcc1e.va) + (kRcg[b] & 0xfff);
    unsigned level = 0xff;
    for (unsigned l = 0; l < TB_DFS_LEVELS && level == 0xff; ++l) {
        const uint64_t hz = tb_dfs_level_hz(rd32(rcg, TB_RCG_PERF_CFG(l)), rd32(rcg, TB_RCG_PERF_M(l)), rd32(rcg, TB_RCG_PERF_N(l)));
        if (hz == 19200000ULL) level = l;
    }
    const uint32_t proto = (rd32(se, GENI_FW_REVISION) >> 8) & 0xff;
    native_audio_stats[10 + b] = (int32_t)(proto << 24 | (rd32(se, GENI_CLK_CFG) & 0xffffff));
    if (proto != GENI_PROTO_I2C) return false;
    if (!(rd32(se, GENI_CLK_CFG) & 1u) || !rd32(se, GENI_SCL_COUNTERS)) {
        if (level == 0xff) return false;
        wr32(se, 0x28, rd32(se, 0x28) | 0x7fu);             // clock gating controls on
        wr32(se, 0xe30, rd32(se, 0xe30) | 0xfu);            // DMA clock gating controls on
        wr32(se, 0x24, 0x7fu);                              // default output control
        wr32(se, 0x20, 1u);                                 // force default
        wr32(se, 0xe18, 0);                                 // no GSI events
        wr32(se, 0x7c, level);
        wr32(se, GENI_CLK_CFG, kClkCfg);
        wr32(se, GENI_SCL_COUNTERS, kSclCounters);
    }
    const GeniIo io = {ioRd, ioWr, reinterpret_cast<void *>(se)};
    uint32_t config = 0;
    if (geni_i2c_prepare(&gAudio.bus[b], &io, 0x40, &config)) return false;
    native_audio_stats[10 + b] = (int32_t)config;
    return true;
}

bool setupAmps() {
    for (unsigned n=0;n<2;n++) {
        unsigned id=0,rev=0;
        bool ok=socamp::identify(amps[n],id,rev);
        native_audio_amps[n][0]=id; native_audio_amps[n][1]=rev;
        if (!ok) return false;
        native_audio_stats[6]=native_audio_stats[6]|(1<<n);
    }
    for (unsigned n=0;n<2;n++) if (!socamp::init(amps[n],n)) return false;
    return true;
}
bool ampHealthy() {
    for (unsigned i=0;i<2;i++) {
        unsigned irq,pll;
        if (!amps[i].read(0x10010,irq) || !amps[i].read(0x10018,pll)) return false;
        native_audio_amps[i][2]=irq;native_audio_amps[i][3]=pll;
        if ((irq&socamp::faults) || (pll&0x80000010u)) return false;
    }
    return true;
}
void powerDownAmps() {
    if (faulted) return;
    for (auto &a:amps) if (!a.write(0x6000,socamp::mute)) {silence();return;}
    IOSleep(5);
    for (auto &a:amps) if (!socamp::off(a)) {silence();return;}
    native_audio_stats[7]=0;
}
bool waitUp(uint32_t ms) {
    const uint64_t end = nowMs() + ms;
    while (!__atomic_load_n(&gAudio.up, __ATOMIC_ACQUIRE)) {
        if (nowMs() >= end) return false;
        IOSleep(10);
    }
    return true;
}

// Asks until the framework manager says ready (status 1), 100 ms apart, at most 100 times.
bool dspReady() {
    uint8_t b[GPR_MAX_PACKET];
    for (unsigned query = 0; query < 100; ++query) {
        const GprPacket q = {.dst_domain = GPR_DOMAIN_ADSP, .src_domain = GPR_DOMAIN_APPS, .src_port = kPort, .dst_port = GPR_PORT_APM,
                             .token = ++gAudio.token, .opcode = GPR_OP_APM_GET_SPF_STATE};
        if (send(b, gpr_encode(b, sizeof b, &q, nullptr, 0))) {
            const uint64_t end = nowMs() + 1000;
            ArAnswer a;
            while (nowMs() < end && nextAnswer(a, 1000)) {
                if (a.opcode == GPR_OP_APM_SPF_STATE) {native_audio_stats[1] = (int32_t)a.status; if (a.status == 1) return true; break;}
                if (a.opcode == GPR_OP_BASIC_RESULT && a.result_opcode == GPR_OP_APM_GET_SPF_STATE) {native_audio_stats[1] = (int32_t)a.status; break;}
            }
        }
        IOSleep(100);
    }
    fail(51);
    return false;
}


bool requested(){
    return __atomic_load_n(&speaker.speaker_running,__ATOMIC_ACQUIRE)!=0 &&
        __atomic_load_n(&speaker.wanted_route,__ATOMIC_ACQUIRE)==NATIVE_IOA2_ROUTE_SPEAKER;
}
bool active(){
    return requested() && gAudio.epoch==__atomic_load_n(&speaker.output_epoch,__ATOMIC_ACQUIRE);
}
bool submit(uint64_t n) {
    uint8_t b[GPR_MAX_PACKET];
    const uint32_t slot = (uint32_t)(n % kSlots);
    int16_t *dst = reinterpret_cast<int16_t *>(gAudio.bufferVa + slot * kPeriodBytes);

    const unsigned vol=__atomic_load_n(&speaker.speaker_volume,__ATOMIC_ACQUIRE);
    native_audio_service[7]=pcm.pull(speaker.speaker_ring,dst,kPeriodFrames,pcm.origin+n*kPeriodFrames,vol);
    if(!active())return false;
    if(native_audio_service[7]>native_audio_service[6])native_audio_service[6]=native_audio_service[7];
    cacheClean(dst, kPeriodBytes);
    if (!send(b, ar_write(b, sizeof b, kPort, gAudio.tokenBase+(uint32_t)n, gAudio.dspAddr + slot * kPeriodBytes, gAudio.handle, kPeriodBytes))) return false;
    native_audio_stats[4] = native_audio_stats[4] + 1;
    gAudio.inFlight++;
    return true;
}

bool graphs(uint32_t opcode) {
    uint8_t b[GPR_MAX_PACKET];
    const uint32_t first = opcode == AR_OP_GRAPH_STOP ? AR_SG_PLAY : AR_SG_SPEAKER, second = first == AR_SG_PLAY ? AR_SG_SPEAKER : AR_SG_PLAY;
    const bool a = command(ar_graph_command(b, sizeof b, kPort, ++gAudio.token, opcode, first), b, opcode);
    const bool c = command(ar_graph_command(b, sizeof b, kPort, ++gAudio.token, opcode, second), b, opcode);
    return a && c;
}

bool powerUpAmps() {
    for (auto &a:amps) if (!socamp::power(a)) return false;
    if (!ampHealthy()) return false;
    native_audio_stats[7]=3;
    for (auto &a:amps) if (!a.write(0x6000,socamp::low)) return false;
    return true;
}
#include "SpeakerClock.h"
SpeakerClock clocks;
bool voteSpeaker(bool bit,bool on){
    uint8_t b[GPR_MAX_PACKET];
    const uint32_t token=++gAudio.token;
    const uint32_t len=speakerVote(b,sizeof b,token,bit,on);
    native_audio_stats[1]=-60;
    if(!send(b,len))return false;
    const auto start=nowMs();
    for(;;){
        const auto elapsed=nowMs()-start;
        ArAnswer a{};
        if(elapsed>=2000 || !nextAnswer(a,(uint32_t)(2000-elapsed)))return false;
        if(a.token!=token || a.src_port!=AR_PRM_IID)continue;
        if(a.opcode!=(on?AR_OP_PRM_REQUEST_DONE:AR_OP_PRM_RELEASE_DONE) &&
           !(a.opcode==GPR_OP_BASIC_RESULT && a.result_opcode==(on?AR_OP_PRM_REQUEST:AR_OP_PRM_RELEASE)))continue;
        native_audio_stats[1]=(int32_t)a.status;
        return !a.status;
    }
}
void startOutput() {
    if (gAudio.running || faulted || !requested()) return;
    gAudio.epoch=__atomic_load_n(&speaker.output_epoch,__ATOMIC_ACQUIRE);
    const int rc=clocks.acquire(voteSpeaker);
    if(rc){silence();fail(rc);return;}
    IODelay(100);
    for (auto &a:amps) if (!a.write(0x10018,0x12)) {silence();fail(60);return;}
    if (!graphs(AR_OP_GRAPH_PREPARE) || !graphs(AR_OP_GRAPH_START)) {silence();graphs(AR_OP_GRAPH_STOP);fail(61);return;}
    if (!active()) {
        // Cancelled while waiting for DSP. Both amps are still muted and off.
        if(!graphs(AR_OP_GRAPH_STOP)){silence();fail(64);}
        if(!clocks.release(voteSpeaker)){silence();fail(69);}
        return;
    }
    if (!powerUpAmps()) {silence();graphs(AR_OP_GRAPH_STOP);fail(62);return;}

    const auto anchor=__atomic_load_n(&speaker.speaker_anchor_host,__ATOMIC_ACQUIRE);
    const auto now=mach_absolute_time();
    pcm.origin=native_ioa2_ticks_to_frames(now>=anchor?now-anchor:0,&pcm.timebase);
    gAudio.tokenBase+=(uint32_t)gAudio.next+1;
    gAudio.next=gAudio.done=0;
    gAudio.inFlight=0;
    playback.arm(nowMs(),0);
    gAudio.running=true;
    native_audio_stats[14]=native_audio_stats[14]+1;
}
void stopOutput(){
    gAudio.running=false;
    powerDownAmps();
    if(!graphs(AR_OP_GRAPH_STOP)){silence();fail(64);}
    if(!clocks.release(voteSpeaker)){silence();fail(69);}
    native_audio_stats[14]=native_audio_stats[14]+0x10000;
}
void handle(const ArAnswer &a){
    if(!gAudio.running || a.opcode!=AR_OP_WRITE_DONE || !gAudio.inFlight)return;
    // Late replies from a stopped graph cannot release a live DMA slot.
    if(a.token!=gAudio.tokenBase+(uint32_t)gAudio.done || a.handle!=gAudio.handle ||
       a.address!=gAudio.dspAddr+(gAudio.done%kSlots)*kPeriodBytes)return;
    if(a.status){native_audio_stats[1]=(int32_t)a.status;silence();fail(65);return;}
    native_audio_stats[5]=native_audio_stats[5]+1;
    gAudio.inFlight--;
    gAudio.done++;
    if(active())native_ioa2_on_output_dma(NATIVE_IOA2_ROUTE_SPEAKER,pcm.origin+gAudio.done*kPeriodFrames,mach_absolute_time());
}
void selfTestBeep() {
    if (faulted) return;
    const int rc = clocks.acquire(voteSpeaker);
    if (rc) { IOLog("soc-au: BEEP clock fail rc=%d\n", rc); return; }
    IODelay(100);
    for (auto &a : amps) if (!a.write(0x10018, 0x12)) { clocks.release(voteSpeaker); IOLog("soc-au: BEEP amp10018 fail\n"); return; }
    if (!graphs(AR_OP_GRAPH_PREPARE) || !graphs(AR_OP_GRAPH_START)) {
        graphs(AR_OP_GRAPH_STOP); clocks.release(voteSpeaker);
        IOLog("soc-au: BEEP graph fail dsp=%d\n", native_audio_stats[1]); return;
    }
    if (!powerUpAmps()) {
        graphs(AR_OP_GRAPH_STOP); clocks.release(voteSpeaker);
        IOLog("soc-au: BEEP amp power fail amps=%x/%x/%x\n", native_audio_stats[6], native_audio_stats[7], native_audio_stats[8]); return;
    }
    gAudio.tokenBase += (uint32_t)gAudio.next + 1;
    gAudio.next = gAudio.done = 0;
    gAudio.inFlight = 0;
    gAudio.running = true;
    const uint32_t totalPeriods = 20; // 200 ms at 10 ms/period
    uint32_t phase = 0;
    while (gAudio.done < totalPeriods && !faulted) {
        while (gAudio.inFlight < kInFlight && gAudio.next < totalPeriods) {
            uint8_t b[GPR_MAX_PACKET];
            const uint32_t slot = (uint32_t)(gAudio.next % kSlots);
            int16_t *dst = reinterpret_cast<int16_t *>(gAudio.bufferVa + slot * kPeriodBytes);
            for (uint32_t f = 0; f < kPeriodFrames; ++f) {
                // 500 Hz triangle wave (96 frames/cycle), gentle amplitude +/-2400 at -24 dB amp gain
                const uint32_t p = phase % 96u;
                const int32_t tri = p < 48u ? (int32_t)p * 100 - 2400 : (int32_t)(96u - p) * 100 - 2400;
                dst[f * 2] = (int16_t)tri;
                dst[f * 2 + 1] = (int16_t)tri;
                ++phase;
            }
            cacheClean(dst, kPeriodBytes);
            if (!send(b, ar_write(b, sizeof b, kPort, gAudio.tokenBase + (uint32_t)gAudio.next,
                                  gAudio.dspAddr + slot * kPeriodBytes, gAudio.handle, kPeriodBytes))) break;
            native_audio_stats[4] = native_audio_stats[4] + 1;
            gAudio.inFlight++;
            gAudio.next++;
        }
        ArAnswer a{};
        if (nextAnswer(a, 50)) {
            if (a.opcode == AR_OP_WRITE_DONE && gAudio.inFlight) {
                if (a.status) { native_audio_stats[1] = (int32_t)a.status; break; }
                native_audio_stats[5] = native_audio_stats[5] + 1;
                gAudio.inFlight--;
                gAudio.done++;
            }
        } else {
            break;
        }
    }
    IOLog("soc-au: BEEP done=%llu/%u inFlight=%u dsp=%d amps=%x/%x/%x\n",
          (unsigned long long)gAudio.done, totalPeriods, gAudio.inFlight,
          native_audio_stats[1], native_audio_stats[6], native_audio_stats[7], native_audio_stats[8]);
    stopOutput();
}
void serve(){
    uint64_t check=0;
    while(!faulted){
        native_audio_service[2]=__atomic_load_n(&speaker.speaker_volume,__ATOMIC_ACQUIRE);
        if(gAudio.running && !active()){stopOutput();continue;}
        if(!requested()){IOSleep(8);continue;}
        if(!gAudio.running){startOutput();continue;}
        while(gAudio.inFlight<kInFlight && active()){
            if(!submit(gAudio.next)){if(active()){silence();fail(66);}break;}
            ++gAudio.next;
        }
        if(faulted || !active())continue;
        ArAnswer a;
        if(nextAnswer(a,20))handle(a);
        const uint64_t now=nowMs();
        if(!faulted && active() && now>=check){
            check=now+100;
            if(!playback.healthy(now,gAudio.done,__atomic_load_n(&gAudio.up,__ATOMIC_ACQUIRE),gAudio.inFlight) || !ampHealthy()){
                silence();fail(63);
            }
        }
    }
    if(gAudio.running){gAudio.running=false;graphs(AR_OP_GRAPH_STOP);}
    const int status=native_audio_stats[1];
    clocks.release(voteSpeaker);
    native_audio_stats[1]=status;
}
bool openGraphs() {
    uint8_t b[GPR_MAX_PACKET];
    const ArFormat f = {kRate, 16, kChannels};
    if (!command(ar_open_speaker_device(b, sizeof b, kPort, ++gAudio.token), b, AR_OP_GRAPH_OPEN)) {fail(54); return false;}
    if (!command(ar_config_speaker_device(b, sizeof b, kPort, ++gAudio.token, &f), b, AR_OP_SET_CFG)) {fail(55); return false;}
    if (!command(ar_open_playback_stream(b, sizeof b, kPort, ++gAudio.token), b, AR_OP_GRAPH_OPEN)) {fail(56); return false;}
    if (!command(ar_config_playback_stream(b, sizeof b, kPort, ++gAudio.token, &f), b, AR_OP_SET_CFG)) {fail(57); return false;}
    if (!command(ar_config_playback_shmem(b, sizeof b, kPort, ++gAudio.token, &f), b, AR_OP_SET_CFG)) {fail(58); return false;}
    if (!command(ar_map(b, sizeof b, kPort, ++gAudio.token, gAudio.dspAddr, kBufferBytes), b, AR_OP_MEM_MAP)) {fail(53); return false;}
    return true;
}
extern "C" {extern volatile unsigned e78_audio[6];}
void audioThread(void *, wait_result_t) {
    thread_set_thread_name(current_thread(), "audio");
    const uint64_t start = nowMs();
    // Publish after root mount. Defer panel-dependent hardware work until display is live.
    stage(4);
    while(!__atomic_load_n(&e78_audio[0],__ATOMIC_ACQUIRE)) IOSleep(50);
    stage(10);

    NativeIOA2Config cfg{};
    native_ioa2_config_init_defaults(&cfg);
    cfg.endpoint_mask=NATIVE_IOA2_EP_ALL;
    cfg.initial_route=NATIVE_IOA2_ROUTE_SPEAKER;
    cfg.receiver_channels=1;
    cfg.mic_channels=1;
    static const NativeIOA2ActuatorOps actOps = {
        &actuator, SocratesActuator::start, SocratesActuator::arm,
        SocratesActuator::submitAmplitude, SocratesActuator::cancel
    };
    cfg.enable_actuator=true;
    cfg.actuator_ops=&actOps;
    cfg.speaker_channels=kChannels;
    cfg.service_counters=native_audio_service;
    mach_timebase_info_data_t tb{};
    clock_timebase_info(&tb);
    if(!native_ioa2_timebase_init(kRate,tb.numer,tb.denom,&pcm.timebase)){fail(9);return;}
    if(pcm.timebase.ticks_num==400*pcm.timebase.ticks_den)native_ioa2_config_set_slew_19_2mhz(&cfg);
    pcm.slew.enabled=cfg.enable_zts_slew;
    for(unsigned i=0;i<3;i++)pcm.slew.cum_extra[i]=cfg.zts_slew_cum_extra[i];
    if(native_ioa2_audio_publish_into(&cfg,&speaker)||!speaker.speaker_ring||!speaker.receiver_ring||!speaker.mic_ring){fail(59);return;}
    if (speaker.actuator_ring && __atomic_load_n(&native_haptics_stats[0], __ATOMIC_ACQUIRE) == 2u) {
        const int ready = socrates_haptics_publish_ready();
        IOLog("socrates-haptics: ready notifier result=%d\n", ready);
    }
    e78_audio[5]=displayLive()?0:1;
    stage(12);
    while(!displayLive()) IOSleep(100);
    IOSleep(1500);
    if (!setupBuffer()) {fail(10); return;}
    if (!setupSmmu()) {fail(11); return;}
    stage(20);
    if (!setupPins()) {fail(20); return;}
    stage(30);
    if (!setupClocks()) {silence();fail(30);return;}
    if (!setupBus(1)) {silence();fail(31);return;}
    stage(40);
    if (!setupAmps()) {silence();fail(40);return;}
    stage(50);
    if (!waitUp(60000)) {fail(50); return;}
    stage(51);
    if (!dspReady()) return;
    stage(52);
    if (!openGraphs()) return;
    stage(56);
    __atomic_store_n(&gAudio.serving, 1u, __ATOMIC_RELEASE);
    native_audio_stats[15] = (int32_t)(nowMs() - start);
    stage(60);
    IOLog("soc-au: READY st=60 amps=%x pub=%d ms=%d\n", native_audio_stats[6], native_audio_service[0], native_audio_stats[15]);
    selfTestBeep();

    serve();
}
}
extern "C" void sheng_audio_probe(void) {
    unsigned mode = 0;
    if (!PE_parse_boot_argn("audio", &mode, sizeof mode) || mode != 1 || native_audio_stats[0]) return;
    native_audio_stats[0] = 1;
    if (!sheng_adsp_channel || !sheng_adsp_send) {fail(1); return;}
    gAudio.lock = IOLockAlloc();
    gAudio.ringLock = IOSimpleLockAlloc();
    if (!gAudio.lock || !gAudio.ringLock) {fail(2); return;}
    static const ShengAdspClient client = {dspState, dspReceive};
    gAudio.channel = sheng_adsp_channel("adsp_apps", kIntentSize, kIntentCount, 1, &client, nullptr);
    if (!gAudio.channel) {fail(49); return;}
    thread_t thread;
    if (kernel_thread_start(audioThread, nullptr, &thread) != KERN_SUCCESS) {fail(3); return;}
    thread_deallocate(thread);
}

// 16K board bridge stubs for socrates dual CS35L43 audio
extern "C" {
volatile unsigned e78_audio[6] = {1, 0, 0, 0, 0, 0};
volatile uint32_t sheng_audio_mic_active;
IOBufferMemoryDescriptor *sheng_audio_memory(uint32_t) { return nullptr; }
int sheng_audio_request(uint32_t) { return -19; }
}
