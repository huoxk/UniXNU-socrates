// SPDX-License-Identifier: BSD-2-Clause-Patent
// Socrates M11 OLED. Reuse CoreBrightness properties, replace both tablet I2C engines.
#include "brightness/Brightness.h"
#include "M11Panel.h"
#include "M11Refresh.h"
#include <mach/mach_time.h>
#include "DisplayGate.h"
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOInterruptEventSource.h>
#include <IOKit/IOPlatformExpert.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSCollectionIterator.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSSymbol.h>
#include <pexpert/pexpert.h>
#include "GeniI2c.h"
#include "LidClamshell.h"
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
#include <IOKit/IOMessage.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#endif

// [0] service stage, [1] requests, [2] last DBV, [3] ctrl, [9] last result, [15] sends
extern "C" {extern volatile int32_t native_backlight_stats[16];}
// The last brightness asked for: [0] level, [1] fade in milliseconds; [2] request timer runs, [3] fades begun from a request; [4] interrupts
// with no status bit set, [5] the last status an interrupt saw.
extern "C" {volatile int32_t native_backlight_request[6];}
extern "C" int armcpu_spi_attach(uint32_t, bool, void (*)(void *), void *, uint32_t *, uint64_t *) __attribute__((weak_import));
// The frames the display shows (GopFramebuffer NativeLegacyDisplay.cpp): [7] copies, [9] flips, [10] latches.
extern "C" volatile uint32_t native_legacy_swapstat[16] __attribute__((weak_import));

extern "C" {
extern volatile unsigned native_legacy_panel_off;
extern volatile unsigned native_dpu_pipes[54];
extern volatile unsigned native_dpu_more[40];
volatile unsigned soc_m11_rate[16];
}
namespace {
constexpr uint32_t kMinNits = 2, kMidNits = 132, kMaxNits = 500;
constexpr uint32_t kMaxLevel=2047;
struct Window {IOMemoryMap *map; volatile uint32_t *va;};
Window gDsi, gDisp;
extern "C" {
extern volatile int32_t native_als_stats[16],native_qrtr_stats[16],native_fastrpc_stats[16],native_tftp_stats[8];
extern volatile int32_t soc_sns_aux[5][6];
extern volatile uint32_t soc_motion_stats[3][6];
int soc_aux_read(unsigned,uint32_t *);
void soc_aux_retry(void);
void soc_lift_enable(unsigned);
extern uint32_t soc_pickup[12];
extern uint32_t soc_pick_trace[2][12],soc_pick_log[32][12],soc_pick_seq;

uint32_t soc_lift_stamp(void);
extern uint32_t soc_lift_diag[5];
int soc_voice_lease(void) __attribute__((weak_import));
extern volatile int32_t soc_voice_stats[12] __attribute__((weak_import));
extern volatile uint32_t native_als_ev_stats[16],soc_sensor_fs[16],soc_sensor_boot[16];
extern volatile unsigned socrates_springboard_ready;
uint64_t sheng_als_now_ms(void);
void sheng_als_notify_display(int);
void sheng_als_notify_manual(int32_t);
}
volatile uint64_t gRequest;
volatile uint64_t gLuxPending;
volatile unsigned gUiEpoch;
volatile uint32_t gDisplayBlanked;
bool mapWindow(Window &w, uint64_t base, uint64_t size) {
    const uint64_t pageMask = uint64_t(PAGE_SIZE) - 1u;
    const uint64_t offset = base & pageMask;
    const uint64_t span = (size + offset + pageMask) & ~pageMask;
    IODeviceMemory *memory = IODeviceMemory::withRange(base - offset, span);
    w.map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    if (memory) memory->release();
    w.va = w.map ? reinterpret_cast<volatile uint32_t *>(w.map->getVirtualAddress() + offset) : nullptr;
    return w.va != nullptr;
}
uint32_t rd(volatile uint32_t *base, uint32_t reg) {return base[reg / 4];}
void wr(volatile uint32_t *base, uint32_t reg, uint32_t value) {base[reg / 4] = value; __asm__ volatile("dsb sy" ::: "memory");}
void fail(int step, int error) {native_backlight_stats[9] = error; native_backlight_stats[0] = -step;}
void bump(int index) {native_backlight_stats[index] = native_backlight_stats[index] + 1;}

extern "C" volatile unsigned native_dpu_stats[20];
struct DsiWriter {
    bool ready() {
        if (native_dpu_stats[0]!=3 || native_dpu_stats[6]==native_dpu_stats[5]) return false;
        if (!(rd(gDisp.va,0x9000)&0x80000000u)) return false;
        const unsigned clocks[]={0x80a4,0x8004,0x8028,0x802c,0x8038};
        for (auto off: clocks) if (rd(gDisp.va,off)&0x80000000u) return false;
        native_backlight_stats[3]=(int)rd(gDsi.va,4);
        return true;
    }
    unsigned read(unsigned off) {return rd(gDsi.va,off);}
    void write(unsigned off,unsigned v) {wr(gDsi.va,off,v);}
    void delay(unsigned us) {IODelay(us);}
};
struct M11IO : DsiWriter {
    Window intf{};
    bool awake() {
        return !__atomic_load_n(&gDisplayBlanked,__ATOMIC_ACQUIRE) &&
               !__atomic_load_n(&native_legacy_panel_off,__ATOMIC_ACQUIRE);
    }
    bool ready() {return awake() && DsiWriter::ready();}
    bool live() {
        // Early DPU snapshot must be the known socrates split 720+720 by 3200
        // boot pipe, with only INTF1 active and external tear check enabled.
        if (!displayLive() || native_dpu_stats[0]!=3 || native_dpu_stats[1]!=0x90000000 ||
            native_dpu_pipes[0]!=0x0c8002d0 || native_dpu_pipes[4]!=0x0c8002d0 ||
            native_dpu_pipes[44]!=2 || native_dpu_more[27]!=1 ||
            native_dpu_more[28]!=0x80000001u || native_dpu_more[29] || !ready()) return false;
        return rd(intf.va,0x284)==1 && rd(intf.va,0x2b4)==0x80000001u;
    }
    unsigned frame() {return rd(intf.va,0xac);}
    unsigned line() {return rd(intf.va,0xb0)&0xffffu;}
    unsigned sync() {return rd(intf.va,0x288);}
    void setSync(unsigned cfg) {if (awake()) wr(intf.va,0x288,cfg);}
    uint64_t usec() {
        uint64_t ns=0;
        absolutetime_to_nanoseconds(mach_absolute_time(),&ns);
        return ns/1000;
    }
};
}  // namespace

extern "C" {
unsigned soc_saved_dbv, soc_user_dbv, soc_saved_off;
void proc_selfname(char *,int);
struct proc *current_proc(void);
struct vnode *proc_getexecutablevnode_noblock(struct proc *);
int vn_getpath(struct vnode *,char *,int *);
int vnode_put(struct vnode *);
}
static bool socBrightnessClient(bool prefs) {
    struct vnode *vp=proc_getexecutablevnode_noblock(current_proc());
    if(!vp) return false;
    char path[256]={};
    int n=sizeof path;
    const int rc=vn_getpath(vp,path,&n);
    vnode_put(vp);
    if(rc) return false;
    if(prefs) return !strcmp(path,"/Applications/Preferences.app/Preferences") ||
                     !strcmp(path,"/System/Applications/Preferences.app/Preferences");
    return !strcmp(path,"/usr/libexec/backboardd") ||
           !strcmp(path,"/private/var/ngpu/light/libexec/backboardd");
}
class ShengBacklight;
static ShengBacklight * volatile gBacklightInstance;
class ShengBacklight : public IOService {
    OSDeclareDefaultStructors(ShengBacklight)
    IOWorkLoop *loop = nullptr;
    IOTimerEventSource *request = nullptr;
    M11Panel panel;
    // This timer runs on the M11 work loop, not in the ADSP receive thread.
    // Only the regular request timer is allowed to program DSI.
    IOTimerEventSource *sensorTimer=nullptr;
    unsigned sensorLast[128]={};
    static void sensorFired(OSObject *owner,IOTimerEventSource *timer) {
        auto *self=static_cast<ShengBacklight *>(owner);
        const bool off=__atomic_load_n(&gDisplayBlanked,__ATOMIC_ACQUIRE);
        const uint64_t now=sheng_als_now_ms();
        if (!self->target || off || self->epoch!=__atomic_load_n(&gUiEpoch,__ATOMIC_ACQUIRE))
            self->service(now);
        self->publishAux(off,0,1);
        soc_aux_retry();
        self->publishAux(off,3,4);
        const bool active=&soc_voice_lease && &soc_voice_stats && soc_voice_lease()!=0;
        uint32_t head=__atomic_load_n(&soc_pick_seq,__ATOMIC_ACQUIRE);
        if(head!=self->pickHead){
            bool stable=true;
            for(unsigned i=0;i<32;i++){
                uint32_t *r=soc_pick_log[i];
                for(unsigned k=0;k<12;k++)self->pickRows[i][k]=__atomic_load_n(r+k,__ATOMIC_SEQ_CST);
                if(self->pickRows[i][0]!=__atomic_load_n(r,__ATOMIC_SEQ_CST))stable=false;
            }
            if(stable && head==__atomic_load_n(&soc_pick_seq,__ATOMIC_ACQUIRE) &&
               self->setProperty("SocPickupLog",self->pickRows,sizeof self->pickRows))self->pickHead=head;
        }
        uint32_t trace[2][12];
        for(unsigned i=0;i<2;i++)for(unsigned k=0;k<12;k++)
            trace[i][k]=__atomic_load_n(&soc_pick_trace[i][k],__ATOMIC_RELAXED);
        if(memcmp(self->prevTrace,trace,sizeof trace) && self->setProperty("SocPickupTrace",trace,sizeof trace))
            memcpy(self->prevTrace,trace,sizeof trace);
        uint32_t pick[12];
        for(unsigned j=0;j<12;j++)pick[j]=__atomic_load_n(&soc_pickup[j],__ATOMIC_RELAXED);
        if(memcmp(self->lastPick,pick,sizeof pick) && self->setProperty("SocPickup",pick,sizeof pick))
            memcpy(self->lastPick,pick,sizeof pick);
        uint32_t stamp=off && !active?soc_lift_stamp():0;
        if(off || self->liftPublished) {
            uint32_t diag[11]={(uint32_t)now,(uint32_t)off,(uint32_t)active};
            for(unsigned k=0;k<5;k++)diag[k+3]=__atomic_load_n(&soc_lift_diag[k],__ATOMIC_RELAXED);
            uint32_t v[7]={};
            if(soc_aux_read(0,v)>0)for(unsigned k=0;k<3;k++)diag[8+k]=v[3+k];
            self->setProperty("SocLiftDiag",(void*)diag,sizeof diag);
        }
        if(stamp && (uint32_t)now-stamp<1450u) {
            if(self->setProperty("SocLift",(void*)&stamp,sizeof stamp))self->liftPublished=true;
        } else if(self->liftPublished) {
            self->removeProperty("SocLift");self->liftPublished=false;
        }
        if(active) {
            uint32_t f[7]={};
            bool ok=soc_aux_read(3,f)>0 && f[2]==4 && f[3]<=1;
            const int32_t stage=__atomic_load_n(&soc_voice_stats[0],__ATOMIC_ACQUIRE);
            const int32_t speaker=__atomic_load_n(&soc_voice_stats[7],__ATOMIC_ACQUIRE);
            uint32_t data[]={(uint32_t)now,(uint32_t)off,f[0],f[3],(uint32_t)ok,
                             (uint32_t)stage,(uint32_t)speaker};
            if(self->setProperty("SocCallProximity",(void*)data,sizeof data)) self->callPublished=true;
        } else if(self->callPublished) {
            self->removeProperty("SocCallProximity");
            self->callPublished=false;
        }
        if(now-self->lastDiag<480 && !off) {timer->setTimeoutMS(100);return;}
        self->lastDiag=now;
        if(!off) self->refreshAlsService();
        self->publishAux(off,1,3);
        self->publishAux(off,4,5);
        uint32_t motion[18];
        for(unsigned i=0;i<3;i++)for(unsigned j=0;j<6;j++)
            motion[i*6+j]=__atomic_load_n(&soc_motion_stats[i][j],__ATOMIC_RELAXED);
        self->setProperty("SocMotionHIDJU",(void*)motion,sizeof motion);
        if (!off) {
            unsigned record[128]={};
            for(unsigned i=0;i<16;i++) {
                record[112+i]=__atomic_load_n(&soc_sensor_boot[i],__ATOMIC_RELAXED);
                record[96+i]=__atomic_load_n(&soc_sensor_fs[i],__ATOMIC_RELAXED);
                record[i]=unsigned(__atomic_load_n(&native_als_stats[i],__ATOMIC_RELAXED));
                record[16+i]=unsigned(__atomic_load_n(&native_fastrpc_stats[i],__ATOMIC_RELAXED));
                record[32+i]=unsigned(__atomic_load_n(&native_qrtr_stats[i],__ATOMIC_RELAXED));
            }
            for(unsigned i=0;i<5;i++)
                for(unsigned j=0;j<6;j++)
                    record[48+6*i+j]=unsigned(__atomic_load_n(&soc_sns_aux[i][j],__ATOMIC_RELAXED));
            record[78]=self->level;
            record[79]=self->appliedAls;
            for(unsigned i=0;i<8;i++) {
                record[80+i]=unsigned(__atomic_load_n(&native_als_ev_stats[i],__ATOMIC_RELAXED));
                record[88+i]=unsigned(__atomic_load_n(&native_tftp_stats[i],__ATOMIC_RELAXED));
            }
            if (memcmp(record,self->sensorLast,sizeof(record)) &&
                self->setProperty("SocratesSensors",record,sizeof(record)))
                memcpy(self->sensorLast,record,sizeof record);
        }
        timer->setTimeoutMS(off && !active ? 500 : 100);
    }
    void startSensorTimer() {
        unsigned mode=0;
        if (!PE_parse_boot_argn("als",&mode,sizeof mode) || !mode || mode>2) return;
        auto *event=IOTimerEventSource::timerEventSource(this,&ShengBacklight::liftFired);
        if(event){
            if(!loop->addEventSource(event))__atomic_store_n(&liftTimer,event,__ATOMIC_RELEASE);
            else event->release();
        }
        sensorTimer=IOTimerEventSource::timerEventSource(this,&ShengBacklight::sensorFired);
        if (sensorTimer && !loop->addEventSource(sensorTimer)) sensorTimer->setTimeoutMS(500);
    }
    M11Refresh rate;
    M11IO rateIO;
    IOTimerEventSource *rateTimer=nullptr;
    void publishRate() {
        unsigned values[]={unsigned(rate.phase),rate.before,rate.after,rate.current,
            rate.beforeLine,rate.afterLine,rate.frames,rate.elapsed,rate.sync0,rate.sync1,
            rate.writes,rate.rollbacks,unsigned(rate.error),unsigned(rate.rc),rate.first,rate.firstLine};
        static_assert(sizeof(values)==sizeof(soc_m11_rate),"telemetry layout");
        for (unsigned i=0;i<16;i++) __atomic_store_n(&soc_m11_rate[i],values[i],__ATOMIC_RELEASE);
        setProperty("M11Refresh",values,sizeof(values));
    }
    static void rateFired(OSObject *owner,IOTimerEventSource *timer) {
        auto *self=static_cast<ShengBacklight *>(owner);
        const auto old=self->rate.phase;
        unsigned ms=self->rate.tick(self->rateIO);
        if (old!=self->rate.phase || ms>=1000 || !ms) self->publishRate();
        if (ms) timer->setTimeoutMS(ms);
    }
    void startRate() {
        unsigned hz=0,dpu=0;
        if (!PE_parse_boot_argn("vsync",&hz,sizeof hz) || hz!=120 ||
            !PE_parse_boot_argn("dpu",&dpu,sizeof dpu) || dpu!=4) return;
        rateTimer=IOTimerEventSource::timerEventSource(this,&ShengBacklight::rateFired);
        if (!rateTimer || loop->addEventSource(rateTimer) ||
            !mapWindow(rateIO.intf,0xae01000ull+0x35000,0x1000)) {
            rate.fail(-21);
        }
        publishRate();
        if (!rate.disabled) rateTimer->setTimeoutMS(500);
    }
    #include "brightness/Driver.inc"
    void publish(uint32_t value) {
        OSDictionary *brightness = OSDictionary::withCapacity(3), *milliNits = OSDictionary::withCapacity(3), *parameters = OSDictionary::withCapacity(2);
        OSNumber *min = OSNumber::withNumber(0ULL, 32), *max = OSNumber::withNumber(kMaxLevel, 32), *current = OSNumber::withNumber(value, 32);
        OSNumber *minMilli = OSNumber::withNumber(kMinNits * 1000ULL, 32), *maxMilli = OSNumber::withNumber(kMaxNits * 1000ULL, 32);
        OSNumber *currentMilli = OSNumber::withNumber(value<=8 ? 2000ull : (uint64_t)value * kMaxNits * 1000 / kMaxLevel, 32);
        if (brightness && milliNits && parameters && min && max && current && minMilli && maxMilli && currentMilli) {
            brightness->setObject("min", min); brightness->setObject("max", max); brightness->setObject("value", current);
            milliNits->setObject("min", minMilli); milliNits->setObject("max", maxMilli); milliNits->setObject("value", currentMilli);
            parameters->setObject("brightness", brightness);
            // BrightnessControl takes the nits range and the current nits from here on iPadOS 27.
            parameters->setObject("BrightnessMilliNits", milliNits);
            setProperty("IODisplayParameters", parameters);
        }
        OSSafeReleaseNULL(min); OSSafeReleaseNULL(max); OSSafeReleaseNULL(current); OSSafeReleaseNULL(minMilli); OSSafeReleaseNULL(maxMilli);
        OSSafeReleaseNULL(currentMilli); OSSafeReleaseNULL(brightness); OSSafeReleaseNULL(milliNits); OSSafeReleaseNULL(parameters);
    }
    // CoreBrightness's Display.m fails without a marketing table (equally spaced slider samples, signed 16.16 nits), and without calibration
    // parameters it reads that table before loading it. Both describe the same range as BrightnessMilliNits. BrightnessControl takes the
    // product luminances from their own properties, not from the calibration dictionary: at zero the table rescales to infinity and every
    // slider position means the maximum.
    void publishCalibration() {
        int32_t table[9];
        for(unsigned i=0;i<9;i++) table[i]=int32_t(socNits[i]<<16);
        if (OSData *marketing = OSData::withBytes(table, sizeof table)) {
            setProperty("backlight-marketing-table", marketing);
            marketing->release();
        }
        // LmaxProduct is read as 4 bytes of 16.16. LmidProduct and LminProduct take a number as it is; as data they would be read as a float.
        if (OSData *value = OSData::withBytes(&table[8], sizeof table[8])) {
            setProperty("LmaxProduct", value);
            value->release();
        }
        const struct {const char *key; uint32_t nits;} products[] = {{"LminProduct", kMinNits}, {"LmidProduct", kMidNits}};
        for (const auto &product : products) {
            if (OSNumber *value = OSNumber::withNumber(product.nits, 32)) {
                setProperty(product.key, value);
                value->release();
            }
        }
        OSDictionary *calibration = OSDictionary::withCapacity(6);
        if (!calibration) return;
        const struct {const char *key; uint32_t nits;} fields[] = {{"lMinProduct", kMinNits}, {"lMidProduct", kMidNits}, {"lMaxProduct", kMaxNits},
                                                                   {"lMinPanel", kMinNits}, {"lMidPanel", kMidNits}, {"lMaxPanel", kMaxNits}};
        for (const auto &field : fields) {
            if (OSNumber *number = OSNumber::withNumber((uint64_t)field.nits << 16, 32)) {
                calibration->setObject(field.key, number);
                number->release();
            }
        }
        setProperty("backlight-calibration-parameters", calibration);
        calibration->release();
    }
    // The service presents itself as AppleARMBacklight (AppleARMPlatform's class, loaded but without a device on this board): its
    // vtable is copied and getMetaClass (slot 7) answers that metaclass. IOObjectConformsTo and the sandbox both go through it: the
    // sandbox decides iokit-set-properties by walking getMetaClass's superclass chain by name, and backboardd's profile lets it set
    // the brightness keys on AppleARMBacklight only (int-275: "deny iokit-set-properties iokit-class:ShengBacklight property:FadePeriod").
    // AppleARMBacklight and IOService stay in that chain, so OSDynamicCast to IOService works; to ShengBacklight it does not, which is
    // why the event source actions cast statically. No loaded kext looks this class up (AppleSPU, AppleEmbeddedLightSensor and
    // AppleM68Buttons do, and are not part of this kernel), and the service is never freed.
    static inline const OSMetaClass *gAppleClass = nullptr;
    static inline bool gImpersonating = false;
    static const OSMetaClass *appleMetaClass(const OSMetaClassBase *) {return gAppleClass;}
    bool impersonate() {
        enum {kSlots = 320, kGetMetaClass = 7};
        const OSSymbol *name = OSSymbol::withCString("AppleARMBacklight");
        gAppleClass = name ? OSMetaClass::getMetaClassWithName(name) : nullptr;
        OSSafeReleaseNULL(name);
        if (!gAppleClass) return false;
#if __has_feature(ptrauth_calls)
        // arm64e: the vtable pointer and its entries are signed, so a copied vtable would not authenticate. getMetaClass itself
        // answers the AppleARMBacklight metaclass once this flag is set (its definition below the class).
        __atomic_store_n(&gImpersonating, true, __ATOMIC_RELEASE);
        return true;
#endif
        uintptr_t *copy = static_cast<uintptr_t *>(IOMalloc(kSlots * sizeof(uintptr_t)));
        if (!copy) return false;
        memcpy(copy, *reinterpret_cast<uintptr_t **>(this), kSlots * sizeof(uintptr_t));
        copy[kGetMetaClass] = reinterpret_cast<uintptr_t>(&appleMetaClass);
        __asm__ volatile("dmb ish" ::: "memory");
        *reinterpret_cast<uintptr_t **>(this) = copy;
        return true;
    }
    #include "sensors/Publish.inc"
    #include "brightness/AlsService.inc"
    void publishFirst() {
        // CoreBrightness finds the backlight by backlight-control = true and takes it for the built-in display's only when
        // IOObjectConformsTo(service, "AppleARMBacklight") holds (CBDisplayContaineriOS findBacklight). Only for the built-in display
        // does CoreBrightness start the libEDR server (com.apple.libEDR.Notification) that QuartzCore's IOMFBServer sends to
        // synchronously once backlight-control makes CADeviceHasBacklight true. int-236 published backlight-control without the
        // conformance: the server never started, the send blocked with the display server lock held and the screen stopped updating.
        // backlight-control=0 leaves both out.
        uint32_t control = 1;
        PE_parse_boot_argn("backlight-control", &control, sizeof control);
        // backboardd's sandbox profile refuses FadePeriod on this service (int-276), and CoreBrightness sends it with every brightness;
        // on macOS WindowServer/corebrightnessd drive AppleARMBacklight instead of backboardd. The grant
        // (patches/xnu/zzwb-native-sandbox-grant-set-properties.patch) lets these processes set its properties, which setProperties checks itself.
        if (control == 1 && impersonate()) {
            setProperty("NativeSandboxGrantProcess", "backboardd,WindowServer,corebrightnessd,Preferences,SpringBoard");
            setProperty("backlight-control", true);
            // macOS BrightnessControl (BCAppleBacklightBrtControl setNits:error:) refuses direct AppleARMBacklight
            // writes unless dfr-brightness-control or force-brightness-control is present as a 1-byte non-zero OSData.
            const uint8_t force = 1;
            if (OSData *data = OSData::withBytes(&force, sizeof force)) {
                setProperty("force-brightness-control", data);
                data->release();
            }
        }
        const bool impersonated = control == 1 && gAppleClass;
        publishCalibration();
        publish(level);
        registerService();
        native_backlight_stats[0] = impersonated ? 4 : 3;
    }
public:
    bool startBacklight() {
        loop = IOWorkLoop::workLoop();
        request = IOTimerEventSource::timerEventSource(this,&ShengBacklight::requestFired);
        if (!loop || !request || loop->addEventSource(request)) return false;
        __atomic_store_n(&gBacklightInstance, this, __ATOMIC_RELEASE);
        unsigned saved=__atomic_load_n(&soc_saved_dbv,__ATOMIC_ACQUIRE);
        if(saved) level=saved;
        report(true);
        publishFirst();
        publishAlsService();
        if(saved) onDisplayWake();
        startRate();
        startSensorTimer();
        return true;
    }
    void onDisplayWake() {
        if(request) request->setTimeoutMS(30);
    }
    static uint32_t levelForNits(int32_t fixed) {return socLevel(fixed);}
    void signalLift(){
        auto *event=__atomic_load_n(&liftTimer,__ATOMIC_ACQUIRE);
        if(event)event->setTimeoutMS(1);
    }
    IOReturn setProperties(OSObject *properties) override {
        OSDictionary *dictionary = OSDynamicCast(OSDictionary, properties);
        if (!dictionary) return kIOReturnBadArgument;
        // iPadOS 27 sends signed 16.16 nits and ramps them itself (zero or less is the display going dark); iPadOS 17 sends a level and a
        // fade period in 16.16 seconds.
        uint32_t goal;
        uint64_t milliseconds = 0;
        char name[32]={};
        proc_selfname(name,sizeof name);
        if(OSObject *obj=dictionary->getObject("SocLiftEnabled")){
            OSNumber *v=OSDynamicCast(OSNumber,obj);
            if(!v || v->unsigned64BitValue()>1 || dictionary->getCount()!=1)return kIOReturnBadArgument;
            if(strcmp(name,"SpringBoard"))return kIOReturnNotPermitted;
            struct vnode *vp=proc_getexecutablevnode_noblock(current_proc());
            if(!vp)return kIOReturnNotPermitted;
            char path[256]={};int n=sizeof path;
            int rc=vn_getpath(vp,path,&n);vnode_put(vp);
            if(rc || strcmp(path,"/System/Library/CoreServices/SpringBoard.app/SpringBoard"))return kIOReturnNotPermitted;
            soc_lift_enable(v->unsigned32BitValue());
            return kIOReturnSuccess;
        }
        // SpringBoard may only change the single, validated lift preference above.
        if(!strcmp(name,"SpringBoard"))return kIOReturnNotPermitted;
        const bool prefs=!strcmp(name,"Preferences");
        if(prefs || dictionary->getObject("SocRestoreLevel") || dictionary->getObject("SocAutoBrightness") || dictionary->getObject("SocManualSlider") || dictionary->getObject("SocAlsMatch")) {
            if(dictionary->getCount()!=1 || (!prefs && strcmp(name,"backboardd")) ||
               !socBrightnessClient(prefs)) return kIOReturnNotPermitted;
            if(OSNumber *v=OSDynamicCast(OSNumber,dictionary->getObject("SocAutoBrightness"))) {
                if(v->unsigned64BitValue()>1) return kIOReturnBadArgument;
                __atomic_add_fetch(prefs ? &preferencesModes : &boardModes,1u,__ATOMIC_RELAXED);
                setAutomatic(v->unsigned32BitValue()!=0);
                return kIOReturnSuccess;
            }
            if(!prefs) {
                if(OSNumber *saved=OSDynamicCast(OSNumber,dictionary->getObject("SocRestoreLevel"))) {
                    if(saved->unsigned64BitValue()<SocMinVisible || saved->unsigned64BitValue()>2047)
                        return kIOReturnBadArgument;
                    __atomic_store_n(&restoreRequest,saved->unsigned32BitValue(),__ATOMIC_RELEASE);
                    request->setTimeoutMS(1);
                    return kIOReturnSuccess;
                }
                if(OSNumber *match=OSDynamicCast(OSNumber,dictionary->getObject("SocAlsMatch"))) {
                    if(match->unsigned64BitValue()>1) return kIOReturnBadArgument;
                    return setProperty("SocAlsMatch",match) ? kIOReturnSuccess : kIOReturnError;
                }
                OSNumber *v=OSDynamicCast(OSNumber,dictionary->getObject("SocManualSlider"));
                if(!v || v->unsigned64BitValue()>65536) return kIOReturnBadArgument;
                noteSlider(v->unsigned32BitValue(),sheng_als_now_ms());
                return kIOReturnSuccess;
            }
            return kIOReturnNotPermitted;
        }
        int32_t rawNits = -1;
        if (OSNumber *nits = OSDynamicCast(OSNumber, dictionary->getObject("brightness-nits"))) {
            rawNits = (int32_t)nits->unsigned32BitValue();
            goal = levelForNits(rawNits);
        } else if (OSNumber *brightness = OSDynamicCast(OSNumber, dictionary->getObject("brightness"))) {
            OSNumber *fadePeriod = OSDynamicCast(OSNumber, dictionary->getObject("FadePeriod"));
            const int32_t requested = (int32_t)brightness->unsigned32BitValue();
            goal = requested < 0 ? 0 : (uint32_t)requested > kMaxLevel ? kMaxLevel : (uint32_t)requested;
            milliseconds = fadePeriod ? ((uint64_t)fadePeriod->unsigned32BitValue() * 1000) >> 16 : 0;
            if (milliseconds > 5000) milliseconds = 5000;
        } else {
            return kIOReturnSuccess;
        }
        const unsigned seq=__atomic_load_n(&gUiEpoch,__ATOMIC_ACQUIRE);
        if (!goal || __atomic_load_n(&gDisplayBlanked,__ATOMIC_ACQUIRE)) return kIOReturnSuccess;
        goal=M11Panel::dbv(goal);
        bump(1);
        const int32_t reqNum = native_backlight_stats[1];
        if (reqNum <= 16 || goal == 0 || goal <= 100 || (reqNum % 10) == 0) {
            IOLog("m11-bl: req#%d rawNits=0x%x(%d.%02d) goal=%u fade=%llu blank=%u\n",
                  reqNum, (unsigned)rawNits, rawNits >> 16, ((rawNits & 0xffff) * 100) >> 16,
                  goal, milliseconds, __atomic_load_n(&gDisplayBlanked, __ATOMIC_ACQUIRE));
        }
        native_backlight_request[0] = (int32_t)goal;
        native_backlight_request[1] = (int32_t)milliseconds;
        // Handed to the work loop without waiting for it (a runAction here blocks backboardd's brightness thread on the work loop's
        // gate; int-277 got 53 requests in the first 41 s and none after): a newer request replaces one not yet taken. The request timer, not
        // the interrupt source, carries it: int-278 signalled the interrupt source for 345 requests and wrote none.
        const uint64_t fromNits=rawNits>0 ? (1ull<<62) : 0ull;
        const uint64_t narrow=compressedMilliNits(rawNits);
        __atomic_store_n(&gRequest,(1ull<<63)|fromNits|(narrow<<48)|(uint64_t(seq)<<16)|goal,__ATOMIC_RELEASE);
        request->setTimeoutMS(1);
        return kIOReturnSuccess;
    }
};
#if __has_feature(ptrauth_calls)
// OSDefineMetaClassAndStructors(ShengBacklight, IOService) with getMetaClass answering the AppleARMBacklight metaclass after impersonate().
ShengBacklight::MetaClass ShengBacklight::gMetaClass;
const OSMetaClass * const ShengBacklight::metaClass = &ShengBacklight::gMetaClass;
const OSMetaClass * const ShengBacklight::superClass = &IOService::gMetaClass;
ShengBacklight::ShengBacklight(const OSMetaClass *meta) : IOService(meta) {}
ShengBacklight::~ShengBacklight() {}
const OSMetaClass *ShengBacklight::getMetaClass() const
{
    return __atomic_load_n(&gImpersonating, __ATOMIC_ACQUIRE) && gAppleClass ? gAppleClass : &gMetaClass;
}
OSMetaClassConstructorInit(ShengBacklight, IOService, )
OSDefineDefaultStructors(ShengBacklight, IOService)
#else
OSDefineMetaClassAndStructors(ShengBacklight, IOService)
#endif

extern "C" void sheng_backlight_lid(bool) {}
extern "C" void sheng_backlight_start(void) {
    if (!mapWindow(gDisp,0xaf00000,0x10000) || !mapWindow(gDsi,0xae94000,0x1000)) {fail(1,-12);return;}
    native_backlight_stats[0]=1;
    ShengBacklight *backlight = OSTypeAlloc(ShengBacklight);
    if (!backlight || !backlight->init() || !backlight->attach(IOService::getPlatform()) || !backlight->startBacklight()) {
        if (backlight) backlight->release();
        fail(3, -19); return;
    }
    backlight->release();
}

// 16K board bridge stubs for socrates M11 OLED backlight
extern "C" {
volatile uint32_t native_backlight_bl_en;
void sheng_backlight_set_als(int32_t nits) {
    const unsigned epoch=__atomic_load_n(&gUiEpoch,__ATOMIC_ACQUIRE);
    if (nits>0 && !__atomic_load_n(&gDisplayBlanked,__ATOMIC_ACQUIRE))
        __atomic_store_n(&gLuxPending,(uint64_t(epoch)<<32)|unsigned(nits),__ATOMIC_RELEASE);
}
uint64_t sheng_als_now_ms(void) {
    uint64_t ns=0;
    absolutetime_to_nanoseconds(mach_absolute_time(),&ns);
    return ns/1000000;
}
int sheng_i2c_hub2_xfer(uint8_t, uint8_t, uint8_t *, int) { return -19; }
void sheng_backlight_policy_refresh(void) {}
void sheng_backlight_display(bool on) {
    const uint32_t prev = __atomic_exchange_n(&gDisplayBlanked, on ? 0u : 1u, __ATOMIC_ACQ_REL);
    sheng_als_notify_display(on ? 1 : 0);
    if (prev != (on ? 0u : 1u)) {
        __atomic_add_fetch(&gUiEpoch,1u,__ATOMIC_ACQ_REL);
        __atomic_store_n(&gLuxPending,0ull,__ATOMIC_RELEASE);
        IOLog("m11-bl: display on=%d prevBlank=%u\n", on ? 1 : 0, prev);
    }
    if (prev != (on ? 0u : 1u)) {
        if (ShengBacklight *bl = __atomic_load_n(&gBacklightInstance, __ATOMIC_ACQUIRE)) {
            bl->onDisplayWake();
        }
    }
}
}

extern "C" void soc_restore_dbv(unsigned packed) {
    const unsigned value=packed&2047u;
    if(value<8 || value>2047) return;
    __atomic_store_n(&soc_saved_off,unsigned((packed&SocOff)!=0),__ATOMIC_RELEASE);
    __atomic_store_n(&soc_saved_dbv,value,__ATOMIC_RELEASE);
    ShengBacklight *bl=__atomic_load_n(&gBacklightInstance,__ATOMIC_ACQUIRE);
    if(bl) bl->onDisplayWake();
}

extern "C" void soc_lift_signal(void);
extern "C" void soc_lift_signal(void){
    auto *bl=__atomic_load_n(&gBacklightInstance,__ATOMIC_ACQUIRE);
    if(bl)bl->signalLift();
}
