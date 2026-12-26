"""Run the board actuator against simulated SPMI registers and a deterministic timer."""
from pathlib import Path
import os
import subprocess
import tempfile

package = Path(__file__).resolve().parents[1]
src = (package / 'AudioProbe.cpp').read_text()
model=src.split('struct SocratesActuator {',1)[1].split('SocratesActuator actuator;',1)[0]
touch = (package / 'GoodixTouchProbe.cpp').read_text()
timing = touch[touch.index('extern "C" { volatile uint32_t soc_tap'):touch.index('void publishContacts(')]
assert 'socContactChange(n);\n    native_touch_contacts = n;' in touch
pre=r'''
#include <cassert>
#include <initializer_list>
#include "NativeIOA2Core.h"
#include <cerrno>
#include <cstdint>
#include <cstdio>
struct Region {uintptr_t va=0;};
using IOLock=int;
using thread_call_t=int*;
using thread_call_param_t=void*;
constexpr unsigned kMillisecondScale=1;
#include "BootResetCore.h"
#include "BoardClock.h"
uint32_t core[0x3000/4]{}, owners[0x4000/4]{};
uint8_t regs[2][256]{};
volatile int32_t native_buttons_stats[10]{};
volatile uint32_t native_touch_contacts{};
bool unstable=false; unsigned cfgReads=0;
unsigned failAt=0, failCount=0, failureCode=0, readStep=0;
volatile uint32_t native_haptics_stats[20]{};
bool failPlay=false, failStop=false, failDisable=false;
unsigned writes=0, clears=0; bool stuck=false, failClear=false;
uint64_t now=0, deadline=0;
uint64_t nowMs(){return now;}
uint64_t mach_absolute_time(){return now*1000000;}
void absolutetime_to_nanoseconds(uint64_t t, uint64_t *out){*out=t;}
''' + timing + r'''
bool mapRegion(uintptr_t addr,unsigned,Region &r){
    r.va=addr==0xc400000 ? reinterpret_cast<uintptr_t>(core) :
         addr==0xc42d000 ? reinterpret_cast<uintptr_t>(owners) : 1;
    return true;
}
IOLock lock{};
IOLock* IOLockAlloc(){return &lock;}
void IOLockFree(IOLock*){}
void IOLockLock(IOLock*){}
void IOLockUnlock(IOLock*){}

void clock_interval_to_deadline(unsigned ms,unsigned,uint64_t *value){*value=now+ms;}
void (*callback)(void*,void*)=nullptr;
void *cookie=nullptr;
thread_call_t thread_call_allocate(void(*cb)(void*,void*),void*arg){callback=cb; cookie=arg; return &lock;}
void IOSleep(unsigned ms){
    const auto end=now+ms;
    while(deadline && deadline<=end){
        now=deadline;
        deadline=0;
        callback(cookie,nullptr);
    }
    now=end;
}
void thread_call_enter_delayed(thread_call_t,uint64_t value){deadline=value;}
#define IOLog(...) (void)0
int mockRead(volatile uint32_t*,const br_arbiter*,int apid,uint8_t reg,uint8_t *value){
    if (reg==1 && apid==0) readStep=0;
    ++readStep;
    if (readStep==failAt && failCount) {
        --failCount;
        return failureCode;
    }
    *value=regs[apid][reg];
    if(apid==0 && reg==13 && unstable && !cfgReads++) *value=3;
    return 0;
}
int mockWrite(volatile uint32_t*,int apid,uint8_t reg,uint8_t value){
    ++writes;
    if(apid==0 && reg==0x48) assert(value==28 || value==43);
    if(apid==0 && reg==0x4c && (value&128)) {
        assert(value==0x89 && regs[0][0x48]==(regs[0][0x0d]==16 && !unstable ? 43:28));
    }

    if(apid==0 && reg==0x66) {
        ++clears;
        assert(value==2 && regs[0][12]==2 && !(regs[0][0x4c]&128));
        if(failClear)return 1;
        if(!stuck)regs[0][12]=0;
        return 0;
    }
    if(apid==0 && ((reg==0x4c && value==9 && failStop) ||
                   (reg==0x46 && value==0 && failDisable)))return 1;
    regs[apid][reg]=value;
    return apid==0 && reg==0x4c && value==0x89 && failPlay;
}
#define br_read8 mockRead
#define br_write8 mockWrite
'''
post=r'''
int main(){
    using A=SocratesActuator;
    NativeIOA2Timebase tb{};
    assert(native_ioa2_timebase_init(48000, 125, 3, &tb)); // 24 MHz
    assert(tb.ticks_num==500 && tb.ticks_den==1);
    assert(native_ioa2_timebase_init(48000, 625, 12, &tb)); // 19.2 MHz
    assert(tb.ticks_num==400 && tb.ticks_den==1);
    socContactChange(0);
    static_assert(A::kTimeoutMs==30 && A::kTapMs==40);
    assert(A::directCode(0)==0 && A::directCode(127)==255);
    for(unsigned i=1;i<=127;++i) assert(A::directCode(i)>A::directCode(i-1));
    A a;
    core[0]=0x70000000;
    core[BR_FEATURES/4]=2;
    core[BR_APID_MAP/4]=0x7f0<<8;
    core[BR_APID_MAP/4+1]=0x7f1<<8;
    owners[1]=1;
    assert(A::start(&a)==ENXIO && writes==0);
    owners[1]=0;
    assert(A::start(&a)==ENXIO && writes==0);
    assert(!writes && !a.watchdog && soc_probe[0]==8 && soc_probe[1]==3 &&
           soc_probe[2]==ENXIO && !soc_probe[5] && now==254);
    now=0;
    regs[0][A::kRevision]=regs[1][A::kRevision]=4;
    regs[0][A::kHardwareConfig]=3;
    regs[0][A::kPower]=3;
    regs[0][A::kSwr]=0xe1;
#if SOCRATES_HAPTICS_SELFTEST
    assert(A::start(&a)==0 && !a.playing && !a.armed);
    assert(native_haptics_stats[17]==3 && native_haptics_stats[16]==2);
    assert(native_haptics_stats[3]==2 && native_haptics_stats[4]==2 && native_haptics_stats[15]==48);
    assert(now==246);
    puts("PASS: 2 boot taps of 48ms, 150ms apart, HPWR read twice, disarmed");
#else
    assert(A::start(&a)==0 && a.vmaxCode==28 && writes==0);
    A::arm(&a);
    regs[0][A::kFaultStatus]=1;
    A::submitAmplitude(&a,96);
    assert(!a.playing && writes==0);
    regs[0][A::kFaultStatus]=0;
    A::arm(&a);
    A::submitAmplitude(&a,2);
    A::submitAmplitude(&a,0);
    assert(a.playing && deadline==8 && regs[0][A::kVmax]==28 &&
        regs[0][A::kPeriodHigh]==4 && regs[0][A::kPeriodLow]==118 &&
        regs[1][A::kAmplitude]==193 && regs[0][A::kPlay]==0x89);
    assert(regs[0][A::kSwr]==1 && regs[0][A::kPriority]==0x10);
    IOSleep(39);
    assert(a.playing && deadline==40 && native_haptics_stats[16]==1);
    IOSleep(1);
    assert(!a.playing && regs[0][A::kPlay]==9 && regs[1][A::kAmplitude]==0);
    A::submitAmplitude(&a,127);
    IOSleep(10);
    A::submitAmplitude(&a,0);
    IOSleep(3);
    A::submitAmplitude(&a,64);
    assert(regs[1][A::kAmplitude]==255);
    IOSleep(28);
    A::submitAmplitude(&a,64);
    assert(a.playing && regs[1][A::kAmplitude]==129);
    IOSleep(29);
    assert(a.playing);
    IOSleep(1);
    assert(!a.playing);
    A::submitAmplitude(&a,64);
    A::cancel(&a);
    assert(!a.playing && regs[0][A::kPlay]==9);
    failPlay=true;
    A::arm(&a);
    A::submitAmplitude(&a,64);
    assert(!a.playing && !a.armed && regs[0][A::kPlay]==9);
    failPlay=false;
    A::arm(&a);
    A::submitAmplitude(&a,64);
    failStop=failDisable=true;
    A::cancel(&a);
    assert(a.playing && !a.armed && regs[1][A::kAmplitude]==0);
    IOSleep(8);
    assert(a.playing && deadline==now+30);
    failStop=failDisable=false;
    IOSleep(30);
    assert(!a.playing && regs[0][A::kPlay]==9);
    A::arm(&a);
    A::submitAmplitude(&a,100);
    regs[0][A::kFaultStatus]=4;
    IOSleep(8);
    assert(!a.playing && !a.armed && native_haptics_stats[6]==4);
    for (int f=1;f<=7;f++) {
        if(f==2)continue;
        regs[0][12]=f;
        A::arm(&a); A::submitAmplitude(&a,60);
        assert(!a.playing && !clears);
    }
    regs[0][12]=2;
    failClear=true;
    A::arm(&a); A::submitAmplitude(&a,60);
    assert(!a.playing && !a.armed && clears==1);
    failClear=false;stuck=true;
    A::arm(&a); A::submitAmplitude(&a,60);
    assert(!a.playing && !a.armed && clears==2);
    stuck=false;
    A::arm(&a);
    for(unsigned i=0;i<10;i++) {
        regs[0][12]=2;
        A::submitAmplitude(&a,60);
        assert(a.playing && !regs[0][12] && clears==3+i);
        A::submitAmplitude(&a,0);IOSleep(45);
        assert(!a.playing);
    }
    A::submitAmplitude(&a,60);
    regs[0][12]=2; IOSleep(8);
    assert(!a.playing && clears==12);
    puts("PASS: only idle AUTO_RES recovery, stuck latch, failed clear, 10 taps, live fault");
    regs[0][12]=0;
    auto contact=[](unsigned n){socContactChange(n);native_touch_contacts=n;};
    auto down=[&](unsigned age){contact(0);IOSleep(160);contact(1);IOSleep(age);};
    auto sample=[&](unsigned x){A::submitAmplitude(&a,x);};
    auto finish=[&](){sample(0);IOSleep(41);assert(!a.playing && !a.attack && regs[1][0x26]==0);};
    constexpr uint32_t size=NATIVE_IOA2_RING_FRAMES;
    constexpr uint32_t bucket=NATIVE_IOA2_DEFAULT_ACTUATOR_BUCKET_FRAMES;
    for (unsigned config : {0x10u,0x03u}) {
        a=A{};
        regs[0][A::kHardwareConfig]=config;
        assert(A::start(&a)==0 && a.stable && a.hw==config);
        assert(soc_drive[0]==0x10101u*config && soc_drive[1]);
        assert(a.vmaxCode==(config==3?28:43));
        A::arm(&a);
        const uint8_t plain=config==3?193:96;
        const auto starts=native_haptics_stats[3];
        down(300);contact(0);sample(0);IOSleep(200);
        assert(!a.playing && native_haptics_stats[3]==starts);
        for (unsigned age : {0u,55u,179u,180u,425u,6000u,6001u}) {
            for (unsigned delay : {0u,50u,120u,121u}) {
                down(age);
                if(delay){contact(0);IOSleep(delay);}
                auto before=soc_drive[7];
                auto expected=delay>120 || age>6000 ? plain : age>=180?225:201;
                sample(18);
                assert(a.playing && regs[0][0x4c]==0x89 && regs[1][0x26]==expected);
                IOSleep(8);
                assert(soc_drive[7]-before==unsigned(expected!=plain));
                sample(0);IOSleep(31);assert(a.playing);
                IOSleep(1);assert(!a.playing);
            }
        }
        down(500);sample(98);assert(regs[1][0x26]==225);
        IOSleep(7);sample(127);assert(regs[1][0x26]==255);
        IOSleep(8);sample(2);assert(regs[1][0x26]==255);
        IOSleep(24);assert(regs[1][0x26]==255);
        IOSleep(1);assert(regs[1][0x26]==(config==3?4:2));
        IOSleep(5);assert(!a.playing);
        down(420);sample(80);
        for(unsigned i=0;i<20;i++){
            IOSleep(8);sample(50);
            assert(regs[1][0x26]==(i<4?225:config==3?100:50));
        }
        finish();
        down(60);sample(20);A::cancel(&a);assert(!a.playing && !a.attack);
        A::arm(&a);
        down(512);native_buttons_stats[3]=1;sample(70);
        assert(regs[1][0x26]==plain);finish();native_buttons_stats[3]=0;
        down(425);contact(2);contact(1);sample(42);
        assert(regs[1][0x26]==plain);finish();
        down(70);sample(61);assert(regs[1][0x26]==201);
        native_buttons_stats[3]=2;sample(61);assert(regs[1][0x26]==plain);
        native_buttons_stats[3]=0;sample(61);assert(regs[1][0x26]==plain);finish();
        down(225);sample(70);regs[0][12]=4;IOSleep(8);
        assert(!a.playing && !a.armed && !a.attack);
        regs[0][12]=0;A::arm(&a);
        auto verified=soc_drive[7];down(500);sample(127);
        regs[1][0x26]=10;IOSleep(8);assert(soc_drive[7]==verified);finish();
        printf("PASS: HW=%02x, direct taps/holds 201/225, expiry, no synthetic pulse, keys, multi, cancel, plateau, stall, fault, audit\n",config);
        // E16HY captured UI peaks near 61 and 98, spanning 2 or 3 buckets.
        for(unsigned held=0;held<2;held++) {
            const auto before=soc_drive[held?3:2];
            for (unsigned step : {48u,192u,480u,1152u}) {
                for(unsigned phase=0; phase<bucket; ++phase) {
                    down(held?425:55);if(!held)contact(0);
                    int16_t ring[size]{};
                    uint8_t emit[16]{};
                    NativeIOA2ActuatorState st{};
                    const uint64_t origin=size-bucket;
                    st.read_pos=origin;
                    const int16_t magnitude=held?25332:15739;
                    for(unsigned f=0; f<bucket+bucket/2; ++f)
                        ring[(origin+phase+f)%size]=(f&1)?-magnitude:magnitude;
                    for(unsigned pos=step;pos<4*bucket+step;pos+=step) {
                        IOSleep(step/48);
                        uint32_t n=native_ioa2_actuator_consume(&st,ring,size,origin+pos,bucket,
                            NATIVE_IOA2_DEFAULT_ACTUATOR_NOISE_FLOOR,emit,16,nullptr,nullptr);
                        for(unsigned i=0;i<n;++i) {
                            sample(emit[i]);
                            if(emit[i])assert(regs[1][0x26]==(held?225:201));
                        }
                    }
                    IOSleep(40);
                    assert(!a.playing && !a.attack && regs[0][0x48]==a.vmaxCode);
                }
            }
            assert(soc_drive[held?3:2]-before==4*bucket);
        }
        printf("PASS: HW=%02x %u IOA2 tap/hold ring phases, one start each\n",config,8*bucket);
    }
    for (bool mismatch : {false,true}) {
        unstable=mismatch;
        cfgReads=0;
        a=A{};
        regs[0][A::kHardwareConfig]=unstable?16:2;
        assert(A::start(&a)==0 && a.stable!=unstable && a.vmaxCode==28);
        down(520);A::arm(&a);sample(61);assert(regs[1][0x26]==96);finish();
    }
    puts("PASS: unknown and inconsistent configuration keep reduced direct output");
    unstable=false;contact(0);IOSleep(200);
    regs[0][A::kHardwareConfig]=0x10;
    // Mock br_read8 timeout and error at each position in the probe.
    for(unsigned reason : {1u,2u}) {
        for(unsigned at=1;at<=5;at++) {
            for(unsigned misses=0;misses<=8;misses++) {
                a=A{};
                failAt=at;failCount=misses;failureCode=reason;
                const auto before=now;
                const auto writesBefore=writes;
                const auto errorsBefore=native_haptics_stats[18];
                const auto startsBefore=native_haptics_stats[3];
                const int rc=A::start(&a);
                assert(writesBefore==writes && !a.playing && !a.armed);
                assert(!failCount && native_haptics_stats[18]==errorsBefore+misses);
                assert(soc_probe[0]==(misses==8?8:misses+1));
                assert(soc_probe[1]==(misses?(at<3?at:at+1):0));
                assert(soc_probe[2]==(misses?reason:0));
                assert(now-before==((2u<<(misses==8?7:misses))-2));
                assert(now-before==soc_probe[4]);
                if(misses==8) {
                    assert(rc==ENXIO && !a.watchdog && !soc_probe[5] && native_haptics_stats[0]==1);
                    continue;
                }
                assert(rc==0 && a.watchdog && soc_probe[5] && native_haptics_stats[0]==2);
                assert(a.hw==0x10 && a.vmaxCode==43 && a.stable && soc_probe[3]==0x404);
                A::arm(&a);down(500);sample(98);
                assert(a.playing && regs[1][0x26]==225);
                finish();
                down(55);sample(61);assert(a.playing && regs[1][0x26]==201);
                finish();
                assert(native_haptics_stats[3]-startsBefore==2);
            }
        }
    }
    puts("PASS: 90 probe cases: timeout/error at all 5 reads, eventual hold/tap playback or bounded refusal, no probe writes");
    puts("PASS: ownership, revision, fault refusal, routing, short tap, peak hold, watchdog, cancel, stop retry, mid-pulse fault");
#endif
}
'''
core = Path(os.environ.get('UNIXNU_ROOT', package.parents[1] / 'UniXNU'))
drv = core / 'drivers/NativeIOA2Audio'
if not (drv / 'src/NativeIOA2Core.c').is_file():
    raise SystemExit('Set UNIXNU_ROOT to a UniXNU checkout with NativeIOA2Audio initialized')

with tempfile.TemporaryDirectory() as d:
    p = Path(d) / 'test.cpp'
    p.write_text(pre + '\nstruct SocratesActuator {' + model + post)
    out = Path(d) / 'test'
    obj = Path(d) / 'native.o'
    flags = ['-fsanitize=address,undefined', '-I', drv / 'include']
    subprocess.run([os.environ.get('CC', 'cc'), '-std=c11', *flags,
                    '-c', drv / 'src/NativeIOA2Core.c', '-o', obj], check=True)
    for boot in ('0', '1'):
        subprocess.run([os.environ.get('CXX', 'c++'), '-DSOCRATES_HAPTICS_SELFTEST=' + boot,
                        '-std=c++17', '-Wall', '-Wextra', '-Werror', *flags, '-I', package,
                        p, obj, '-o', out], check=True)
        subprocess.run([out], check=True)
