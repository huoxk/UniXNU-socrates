// SPDX-License-Identifier: BSD-2-Clause-Patent
// Platform sleep (boot-arg platform-sleep=1) for socrates (SM8550, iOS 27) and sheng (macOS).
// Registers wake sources with ArmCpu (armcpu_sleep_register) and hooks IOPMrootDomain sleep/wake.
// On iOS 27 (socrates): secondary cores enter PSCI CPU_OFF, boot core enters PSCI 0x40000004
// (rail power-down), waking on Power button (SPMI SPI 481), Modem/ADSP IPCC (SPI 229),
// IPA mobile data (SPI 432), or WCN7850 Wi-Fi PCIe MSI0 (SPI 141).
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IORegistryEntry.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOMessage.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <pexpert/pexpert.h>
extern "C" {
#include "ShengSleep.h"
#include "TouchBoard.h"
}
#include "ShengPowerPolicy.h"

struct armcpu_sleep_board {
    void (*prepare)(void);
    int (*should_wake)(uint32_t intid);
    void (*restore)(void);
    const uint32_t *wake_spis;
    uint32_t wake_spi_count;
    void (*tick)(void);
    uint32_t tick_s;
};
struct armcpu_sleep_stats {
    uint32_t phase, entries, spurious, last_intid, last_reason, cpu_off_failures;
    uint64_t asleep_ticks;
    uint32_t masked, ticks, unarmed;
};
static_assert(sizeof(armcpu_sleep_board) == 56, "armcpu_sleep_board differs from ArmCpuSleep.h");
static_assert(sizeof(armcpu_sleep_stats) == 48, "armcpu_sleep_stats differs from ArmCpuSleep.h");
extern "C" int armcpu_sleep_register(const struct armcpu_sleep_board *) __attribute__((weak_import));
extern "C" volatile struct armcpu_sleep_stats armcpu_sleep_stats __attribute__((weak_import));
extern "C" int sheng_buttons_sleep_check(void) __attribute__((weak_import));
extern "C" void sheng_wifi_awdl_sleep_quiesce(void) __attribute__((weak_import));
extern "C" void sheng_wifi_sleep_radio(int sleeping) __attribute__((weak_import));
extern "C" void sheng_wifi_wake(void) __attribute__((weak_import));
extern "C" volatile uint32_t sheng_wifi_sleep_off_enabled __attribute__((weak_import));
extern "C" volatile uint32_t sheng_wifi_sleep_stats[6] __attribute__((weak_import));
extern "C" int fuxi_mm_display_sleep(int asleep) __attribute__((weak_import));
extern "C" size_t fuxi_mm_rail_text(char *out, size_t capacity) __attribute__((weak_import));
extern "C" volatile unsigned native_legacy_panel_off __attribute__((weak_import));
extern "C" void sheng_display_standby_sleep_quiesce(void) __attribute__((weak_import));
extern "C" void sheng_display_standby_wake_async(void) __attribute__((weak_import));
extern "C" void sheng_dp_sleep_quiesce(void) __attribute__((weak_import));
extern "C" void sheng_dp_sleep_wake(void) __attribute__((weak_import));
extern "C" void boot_reset_watchdog_ping(void) __attribute__((weak_import));
extern "C" int boot_reset_watchdog_sleep_suspend(void) __attribute__((weak_import));
extern "C" void boot_reset_watchdog_sleep_resume(void) __attribute__((weak_import));
extern "C" int armcpu_sleep_register_deep(int (*)(void), void (*)(void)) __attribute__((weak_import));
extern "C" int armcpu_sleep_psci_control(int set, uint32_t value) __attribute__((weak_import));
extern "C" int socrates_ipcc_sleep_enter(void);
extern "C" int socrates_ipcc_sleep_should_wake(void);
extern "C" void socrates_ipcc_sleep_leave(void);
extern "C" void socrates_ipcc_sleep_resume(void);
extern "C" volatile uint32_t socrates_ipcc_last_wake_id __attribute__((weak_import));
extern "C" volatile uint32_t socrates_ipcc_wake_sig[4] __attribute__((weak_import));
extern "C" {extern volatile int32_t native_buttons_stats[10] __attribute__((weak_import));}
extern "C" {extern volatile int32_t native_keyboard_stats[17] __attribute__((weak_import));}
extern "C" {
volatile int32_t sheng_sleep_stats[8];
volatile uint32_t sheng_system_sleeping;
}

namespace {
constexpr IOOptionBits kWakeEventSource = 0x1;   // kIOPMWakeEventSource

uint64_t counterMs(uint64_t ticks) {
    uint64_t hz;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(hz));
    return hz ? ticks / (hz / 1000) : 0;
}

void tick() {
    if (boot_reset_watchdog_ping) boot_reset_watchdog_ping();
}
int tickSuspend() {return boot_reset_watchdog_sleep_suspend ? boot_reset_watchdog_sleep_suspend() : -1;}
void tickResume() {if (boot_reset_watchdog_sleep_resume) boot_reset_watchdog_sleep_resume();}

#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
constexpr uint32_t kIo = 0x4, kIntrCfg = 0x8, kIntrStatus = 0xc;
IOMemoryMap *gTlmmMap;
uintptr_t gTlmm;
uint32_t gSaved[SHENG_SLEEP_GPIO_COUNT], gAsleep[SHENG_SLEEP_GPIO_COUNT];
volatile int gLidClosedAtSleep;
volatile int gSource;
const uint32_t kWakeSpis[] = {SHENG_SLEEP_LID_INTID, SHENG_SLEEP_POWER_INTID};

volatile uint32_t *reg(uint32_t gpio, uint32_t offset) {
    return reinterpret_cast<volatile uint32_t *>(gTlmm + static_cast<uintptr_t>(gpio) * TB_GPIO_STRIDE + offset);
}
void barrier() {__asm__ volatile("dsb sy" ::: "memory");}
int lidClosed() {return !sheng_sleep_lid_wakes(*reg(SHENG_SLEEP_LID_GPIO, kIo));}

void prepare() {
    gSource = ShengWakeNone;
    for (uint32_t i = 0; i < SHENG_SLEEP_GPIO_COUNT; ++i) gSaved[i] = sheng_sleep_pin_usable(i) ? *reg(i, kIntrCfg) : 0;
    sheng_sleep_tlmm_keep(gSaved, gAsleep);
    const uint32_t lidArmedCfg = sheng_sleep_lid_cfg(gSaved[SHENG_SLEEP_LID_GPIO], gLidClosedAtSleep || lidClosed());
    gAsleep[SHENG_SLEEP_LID_GPIO] = sheng_power_lid_sleep_cfg(gSaved[SHENG_SLEEP_LID_GPIO], lidArmedCfg,
                                                              SHENG_SLEEP_INTR_ENABLE, sheng_power_read_settings());
    for (uint32_t i = 0; i < SHENG_SLEEP_GPIO_COUNT; ++i) {
        if (sheng_sleep_pin_usable(i) && gAsleep[i] != gSaved[i]) *reg(i, kIntrCfg) = gAsleep[i];
    }
    if (sheng_sleep_clear_lid_status(lidClosed())) *reg(SHENG_SLEEP_LID_GPIO, kIntrStatus) = 0;
    barrier();
    sheng_sleep_stats[1] = sheng_sleep_stats[1] + 1;
}

int shouldWake(uint32_t intid) {
    if (intid == SHENG_SLEEP_LID_INTID) {
        if (sheng_power_bit_enabled(SHENG_PM_BIT_WAKE_ON_CLAMSHELL) && !lidClosed()) {gSource = ShengWakeLid; return 1;}
        *reg(SHENG_SLEEP_LID_GPIO, kIntrStatus) = 0;
        barrier();
        sheng_sleep_stats[4] = sheng_sleep_stats[4] + 1;
        return 0;
    }
    if (intid == SHENG_SLEEP_POWER_INTID && sheng_buttons_sleep_check && sheng_buttons_sleep_check()) {gSource = ShengWakePower; return 1;}
    return 0;
}

void restore() {
    for (uint32_t i = 0; i < SHENG_SLEEP_GPIO_COUNT; ++i) {
        if (sheng_sleep_pin_usable(i) && gAsleep[i] != gSaved[i]) *reg(i, kIntrCfg) = gSaved[i];
    }
    barrier();
    if (gSource == ShengWakeLid) sheng_sleep_stats[2] = sheng_sleep_stats[2] + 1;
    if (gSource == ShengWakePower) sheng_sleep_stats[3] = sheng_sleep_stats[3] + 1;
}

bool lidArmed() {return &native_keyboard_stats && native_keyboard_stats[0] >= 5;}
bool powerArmed() {return &native_buttons_stats && native_buttons_stats[0] == 3 && sheng_buttons_sleep_check;}

IOReturn sleepWake(void *, void *, natural_t message, IOService *, void *, vm_size_t) {
    IOPMrootDomain *root = IOService::getPMRootDomain();
    switch (message) {
    case kIOMessageSystemWillSleep: {
        __atomic_store_n(&sheng_system_sleeping, 1u, __ATOMIC_RELEASE);
        if (sheng_audio_sleep_quiesce) sheng_audio_sleep_quiesce();
        if (sheng_bt_sleep_quiesce) sheng_bt_sleep_quiesce();
        if (sheng_gpu_sleep_quiesce) sheng_gpu_sleep_quiesce();
        if (sheng_cpufreq_sleep_quiesce) sheng_cpufreq_sleep_quiesce();
        if (sheng_wifi_awdl_sleep_quiesce) sheng_wifi_awdl_sleep_quiesce();
        if (sheng_wifi_sleep_radio) sheng_wifi_sleep_radio(1);
        if (sheng_dp_sleep_quiesce) sheng_dp_sleep_quiesce();
        if (sheng_display_standby_sleep_quiesce) sheng_display_standby_sleep_quiesce();
        gLidClosedAtSleep = lidClosed();
        const bool wakeOnLid = sheng_power_bit_enabled(SHENG_PM_BIT_WAKE_ON_CLAMSHELL);
        sheng_sleep_stats[6] = sheng_sleep_stats[6] + 1;
        IOLog("sheng sleep: sleeping, lid %s; wakes by lid %s, power key %s\n", gLidClosedAtSleep ? "closed" : "open",
              (lidArmed() && wakeOnLid) ? "yes" : "NO", powerArmed() ? "yes" : "NO");
        break;
    }
    case kIOMessageSystemWillNotSleep:
        __atomic_store_n(&sheng_system_sleeping, 0u, __ATOMIC_RELEASE);
        if (sheng_display_standby_wake_async) sheng_display_standby_wake_async();
        if (sheng_dp_sleep_wake) sheng_dp_sleep_wake();
        if (sheng_wifi_sleep_radio) sheng_wifi_sleep_radio(0);
        break;
    case kIOMessageSystemWillPowerOn:
        if (root && gSource != ShengWakeNone) root->claimSystemWakeEvent(root, kWakeEventSource, gSource == ShengWakeLid ? "sheng lid" : "sheng power");
        break;
    case kIOMessageSystemHasPoweredOn: {
        __atomic_store_n(&sheng_system_sleeping, 0u, __ATOMIC_RELEASE);
        if (sheng_display_standby_wake_async) sheng_display_standby_wake_async();
        if (sheng_dp_sleep_wake) sheng_dp_sleep_wake();
        if (sheng_wifi_sleep_radio) sheng_wifi_sleep_radio(0);
        const volatile struct armcpu_sleep_stats &st = armcpu_sleep_stats;
        sheng_sleep_stats[7] = sheng_sleep_stats[7] + 1;
        IOLog("sheng sleep: woke by %s (intid %u) after %llu ms; sleeps %u, spurious %u, masked %u, ticks %u, unarmed %u, cpu_off failures "
              "%u, phase %u\n", sheng_sleep_woke_by(st.last_reason, gSource), st.last_intid, counterMs(st.asleep_ticks), st.entries,
              st.spurious, st.masked, st.ticks, st.unarmed, st.cpu_off_failures, st.phase);
        if (root && gSource != ShengWakeNone) root->requestUserActive(root, gSource == ShengWakeLid ? "sheng lid" : "sheng power");
        break;
    }
    default:
        break;
    }
    return kIOReturnSuccess;
}
#else
// iOS 27 (socrates / SM8550): Power button (SPMI SPI 481), Modem/ADSP IPCC (SPI 229),
// IPA mobile data (SPI 432), WCN7850 Wi-Fi PCIe MSI0 (SPI 141).
constexpr uint32_t kSpmiWakeIntid = 32u + 481u;   // INTID 513
constexpr uint32_t kIpccWakeIntid = 32u + 229u;   // INTID 261
constexpr uint32_t kDataWakeIntid = 32u + 432u;   // INTID 464
constexpr uint32_t kWifiWakeIntid = 32u + 141u;   // INTID 173
const uint32_t kWakeSpis[] = {kSpmiWakeIntid, kIpccWakeIntid, kDataWakeIntid, kWifiWakeIntid};

enum SocWakeSource { SocWakeNone = 0, SocWakePower = 1, SocWakeModem = 2, SocWakeData = 3, SocWakeWifi = 4 };
volatile int gSource = SocWakeNone;
volatile uint32_t gModemWakes, gDataWakes, gWifiWakes;
volatile uint64_t gTotalAsleepMs;
volatile int gDisplayRc;
volatile uint32_t gMmSleeps, gMmWakes;
bool gMmSleepEnabled;
bool gIpccMasked;

bool panelIsOff() {
    return !&native_legacy_panel_off ||
           __atomic_load_n(&native_legacy_panel_off, __ATOMIC_ACQUIRE) != 0u;
}

void resumeGovernors() {
    __atomic_store_n(&sheng_system_sleeping, 0u, __ATOMIC_RELEASE);
    if (gMmSleepEnabled && &fuxi_mm_display_sleep) {
        const int rc = fuxi_mm_display_sleep(0);
        if (rc) {
            gDisplayRc = rc;
            IOLog("socrates sleep: display clock/rails restore failed (%d)\n", rc);
        } else {
            gMmWakes = gMmWakes + 1;
        }
    }
}

void publishSleepDiag(const char *tag) {
    char buf[384];
    const volatile struct armcpu_sleep_stats *st = &armcpu_sleep_stats;
    const uint32_t wifiLvl = &sheng_wifi_sleep_off_enabled
                                 ? __atomic_load_n(&sheng_wifi_sleep_off_enabled, __ATOMIC_ACQUIRE)
                                 : 0u;
    const uint32_t wifiOff = &sheng_wifi_sleep_stats ? sheng_wifi_sleep_stats[0] : 0u;
    const uint32_t wifiM3 = &sheng_wifi_sleep_stats ? sheng_wifi_sleep_stats[4] : 0u;
    const uint32_t ipccId = &socrates_ipcc_last_wake_id ? socrates_ipcc_last_wake_id : 0u;
    const uint32_t s0 = &socrates_ipcc_wake_sig ? socrates_ipcc_wake_sig[0] : 0u;
    const uint32_t s1 = &socrates_ipcc_wake_sig ? socrates_ipcc_wake_sig[1] : 0u;
    const uint32_t s2 = &socrates_ipcc_wake_sig ? socrates_ipcc_wake_sig[2] : 0u;
    const uint32_t s3 = &socrates_ipcc_wake_sig ? socrates_ipcc_wake_sig[3] : 0u;
    snprintf(buf, sizeof buf,
             "tag=%s st=%d rc=%d entries=%u total_ms=%llu last_ms=%llu intid=%u rsn=%u sp=%u fail=%u pwr=%d mdm=%u dat=%u wifi=%u ws=%d po=%d mm_rc=%d mm_s=%u mm_w=%u wifi_lvl=%u wifi_off=%u wifi_m3=%u ipcc_id=%#x ipcc_s=%u/%u/%u/%u",
             tag, sheng_sleep_stats[0], sheng_sleep_stats[5],
             st ? st->entries : 0u, (unsigned long long)gTotalAsleepMs,
             st ? (unsigned long long)counterMs(st->asleep_ticks) : 0ull,
             st ? st->last_intid : 0u, st ? st->last_reason : 0u,
             st ? st->spurious : 0u, st ? st->cpu_off_failures : 0u,
             sheng_sleep_stats[3], gModemWakes, gDataWakes, gWifiWakes,
             sheng_sleep_stats[6], sheng_sleep_stats[7],
             gDisplayRc, gMmSleeps, gMmWakes, wifiLvl, wifiOff, wifiM3,
             ipccId, s0, s1, s2, s3);
    if (auto *root = IORegistryEntry::fromPath("IOService:/")) {
        root->setProperty("soc-sleep-diag", buf);
        root->release();
    }
}

void prepare() {
    gSource = SocWakeNone;
    gIpccMasked = socrates_ipcc_sleep_enter() != 0;
    sheng_sleep_stats[1] = sheng_sleep_stats[1] + 1;
}

int shouldWake(uint32_t intid) {
    if (intid == kSpmiWakeIntid) {
        if (sheng_buttons_sleep_check && sheng_buttons_sleep_check()) {
            gSource = SocWakePower;
            return 1;
        }
        return 0;
    }
    if (intid == kIpccWakeIntid) {
        if (gIpccMasked && socrates_ipcc_sleep_should_wake()) {
            gSource = SocWakeModem;
            return 1;
        }
        return 0;
    }
    if (intid == kDataWakeIntid) { gSource = SocWakeData; return 1; }
    if (intid == kWifiWakeIntid) { gSource = SocWakeWifi; return 1; }
    return 0;
}

void restore() {
    if (gIpccMasked) {
        socrates_ipcc_sleep_leave();
        gIpccMasked = false;
    }
    if (gSource == SocWakePower) sheng_sleep_stats[3] = sheng_sleep_stats[3] + 1;
    else if (gSource == SocWakeModem) gModemWakes = gModemWakes + 1;
    else if (gSource == SocWakeData) gDataWakes = gDataWakes + 1;
    else if (gSource == SocWakeWifi) gWifiWakes = gWifiWakes + 1;
}

IOReturn sleepWake(void *, void *, natural_t message, IOService *, void *, vm_size_t) {
    IOPMrootDomain *root = IOService::getPMRootDomain();
    switch (message) {
    case kIOMessageSystemWillSleep:
        // Follow fuxi dpm_suspend order (socrates M11 standby is owned by AppleARMBacklight,
        // NOT ShengDisplayStandby): radios (Wi-Fi AWDL + radio/M3, then BT) -> GPU ->
        // display clock/MMCX+MXC rails -> CPU/DDR/LLCC votes last.
        if (sheng_wifi_awdl_sleep_quiesce) sheng_wifi_awdl_sleep_quiesce();
        if (sheng_wifi_sleep_radio) sheng_wifi_sleep_radio(1);
        if (sheng_bt_sleep_quiesce) sheng_bt_sleep_quiesce();
        __atomic_store_n(&sheng_system_sleeping, 1u, __ATOMIC_RELEASE);
        if (sheng_gpu_sleep_quiesce) sheng_gpu_sleep_quiesce();
        if (gMmSleepEnabled && &fuxi_mm_display_sleep && panelIsOff()) {
            const int rc = fuxi_mm_display_sleep(1);
            gDisplayRc = rc;
            if (!rc) gMmSleeps = gMmSleeps + 1;
            else IOLog("socrates sleep: display clock/rails sleep failed (%d)\n", rc);
        }
        if (sheng_cpufreq_sleep_quiesce) sheng_cpufreq_sleep_quiesce();
        sheng_sleep_stats[6] = sheng_sleep_stats[6] + 1;
        break;
    case kIOMessageSystemWillNotSleep:
        resumeGovernors();
        if (sheng_wifi_sleep_radio) sheng_wifi_sleep_radio(0);
        if (sheng_wifi_wake) sheng_wifi_wake();
        break;
    case kIOMessageSystemWillPowerOn:
        resumeGovernors();
        if (root && gSource == SocWakePower)
            root->claimSystemWakeEvent(root, kWakeEventSource, "socrates power");
        break;
    case kIOMessageSystemHasPoweredOn: {
        resumeGovernors();
        socrates_ipcc_sleep_resume();
        if (sheng_wifi_sleep_radio) sheng_wifi_sleep_radio(0);
        if (sheng_wifi_wake) sheng_wifi_wake();
        sheng_sleep_stats[7] = sheng_sleep_stats[7] + 1;
        if (&armcpu_sleep_stats) {
            const uint64_t ms = counterMs(armcpu_sleep_stats.asleep_ticks);
            gTotalAsleepMs = gTotalAsleepMs + ms;
            IOLog("socrates sleep: S3 woke src=%d intid=%u rsn=%u after %llu ms (entries=%u total=%llu ms fail=%u mm_rc=%d)\n",
                  gSource, armcpu_sleep_stats.last_intid, armcpu_sleep_stats.last_reason,
                  (unsigned long long)ms, armcpu_sleep_stats.entries,
                  (unsigned long long)gTotalAsleepMs, armcpu_sleep_stats.cpu_off_failures, gDisplayRc);
        }
        publishSleepDiag("wake");
        if (root && gSource == SocWakePower)
            root->requestUserActive(root, "socrates power");
        break;
    }
    default:
        break;
    }
    return kIOReturnSuccess;
}
#endif

const armcpu_sleep_board gBoard = {prepare, shouldWake, restore, kWakeSpis, sizeof kWakeSpis / sizeof kWakeSpis[0], tick, 10};

void sleepThread(void *, wait_result_t) {
    thread_set_thread_name(current_thread(), "sheng sleep");
    int rc = -1;
    for (unsigned tries = 0; tries <= 240; ++tries) {
        rc = armcpu_sleep_register(&gBoard);
        if (rc == 0) break;
        IOSleep(250);
    }
    sheng_sleep_stats[5] = rc;
    if (rc) {
        sheng_sleep_stats[0] = -3;
        IOLog("socrates sleep: ArmCpu refused wake sources (%d)\n", rc);
#if !(defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX)
        publishSleepDiag("armcpu_refused");
#endif
        return;
    }
    if (armcpu_sleep_register_deep) (void)armcpu_sleep_register_deep(tickSuspend, tickResume);
    uint32_t psciArg = 0;
    if (!PE_parse_boot_argn("platform-sleep-psci", &psciArg, sizeof psciArg) && armcpu_sleep_psci_control)
        (void)armcpu_sleep_psci_control(1, 0x40000004u);
    IONotifier *notifier = nullptr;
    for (unsigned tries = 0; tries <= 240 && !notifier; ++tries) {
        if (IOService::getPMRootDomain()) notifier = registerSleepWakeInterest(sleepWake, nullptr, nullptr);
        if (!notifier) IOSleep(250);
    }
    if (!notifier) {
        sheng_sleep_stats[0] = -4;
        IOLog("socrates sleep: no sleep/wake interest\n");
#if !(defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX)
        publishSleepDiag("no_interest");
#endif
        return;
    }
    sheng_sleep_stats[0] = 2;
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
    IOLog("sheng sleep: wake sources lid (intid %u) and power (intid %u)%s\n", SHENG_SLEEP_LID_INTID, SHENG_SLEEP_POWER_INTID,
          sheng_buttons_sleep_check ? "" : ", power key check missing");
#else
    unsigned mmSleep = 1u;
    PE_parse_boot_argn("mm-display-sleep", &mmSleep, sizeof mmSleep);
    gMmSleepEnabled = mmSleep != 0u;
    if (&sheng_wifi_sleep_off_enabled) {
        uint32_t wifiOff = 2u;   // radio off + MHI M3 suspend (matches fuxi Wi-Fi sleep)
        PE_parse_boot_argn("wifi-sleep-off", &wifiOff, sizeof wifiOff);
        __atomic_store_n(&sheng_wifi_sleep_off_enabled, wifiOff, __ATOMIC_RELEASE);
    }
    if (&fuxi_mm_rail_text) {
        char mmBuf[256];
        if (fuxi_mm_rail_text(mmBuf, sizeof mmBuf) > 0) {
            if (auto *root = IORegistryEntry::fromPath("IOService:/")) {
                root->setProperty("soc-mm-diag", mmBuf);
                root->release();
            }
        }
    }
    IOLog("socrates sleep: iOS S3 armed (power=513 ipcc=261 data=464 wifi=173 psci=0x40000004 mm_rails=%u wifi_off=2)\n", mmSleep);
    publishSleepDiag("armed");
#endif
}
}  // namespace

#if !(defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX)
extern "C" volatile unsigned native_legacy_panel_off __attribute__((weak_import));
namespace {
void iosPanelQuiesceThread(void *, wait_result_t) {
    thread_set_thread_name(current_thread(), "socrates panel quiesce");
    uint32_t offMs = 0;
    bool quiesced = false;
    for (;;) {
        IOSleep(500);
        const bool panelOff = (&native_legacy_panel_off &&
                               __atomic_load_n(&native_legacy_panel_off, __ATOMIC_ACQUIRE) != 0);
        if (!panelOff) {
            offMs = 0;
            quiesced = false;
            continue;
        }
        if (offMs < 3000u) offMs += 500u;
        if (!quiesced && offMs >= 3000u) {
            quiesced = true;
            if (sheng_wifi_awdl_sleep_quiesce) sheng_wifi_awdl_sleep_quiesce();
            if (sheng_gpu_sleep_quiesce) sheng_gpu_sleep_quiesce();
            if (sheng_cpufreq_sleep_quiesce) sheng_cpufreq_sleep_quiesce();
            IOLog("socrates sleep: panel_off >= 3s quiesced awdl/gpu/cpufreq\n");
        }
    }
}
}  // namespace
#endif

extern "C" void sheng_sleep_probe(void) {
    if (sheng_power_policy_probe) sheng_power_policy_probe();
    if (sheng_led_probe) sheng_led_probe();
#if !(defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX)
    {
        static bool iosQuiesceStarted = false;
        if (!iosQuiesceStarted) {
            iosQuiesceStarted = true;
            thread_t qt = nullptr;
            if (kernel_thread_start(iosPanelQuiesceThread, nullptr, &qt) == KERN_SUCCESS) thread_deallocate(qt);
        }
    }
#endif
    unsigned enabled = 0;
    if (!PE_parse_boot_argn("platform-sleep", &enabled, sizeof enabled) || enabled != 1 || sheng_sleep_stats[0]) return;
    sheng_sleep_stats[0] = 1;
    if (!armcpu_sleep_register) {sheng_sleep_stats[0] = -1; return;}
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
    IODeviceMemory *memory = IODeviceMemory::withRange(TB_TLMM_BASE, static_cast<IOByteCount>(SHENG_SLEEP_GPIO_COUNT) * TB_GPIO_STRIDE);
    gTlmmMap = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    if (memory) memory->release();
    gTlmm = gTlmmMap ? static_cast<uintptr_t>(gTlmmMap->getVirtualAddress()) : 0;
    if (!gTlmm) {sheng_sleep_stats[0] = -2; return;}
#endif
    thread_t thread = nullptr;
    if (kernel_thread_start(sleepThread, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
    else sheng_sleep_stats[0] = -5;
}
