// SM8550 socrates-t-oss: soc_sleep_stats.c, debugcc-kalama.c, clk-debug.c.
// Separate worker, no traffic through ADSP, QMP, RPMh or LLCC perfmon.
extern "C" void soc_aux_wake(void);
extern "C" volatile uint32_t socDdrRequest;
namespace MemRead {
struct Snapshot {
    uint32_t stage, samples, ddrError, offset, count, gccError, tries, good;
    uint32_t shortCount, fullCount, khz, min, max, rows[80];
    uint32_t syncState, attempts, acks, busy, last;
};
static_assert(sizeof(Snapshot)==98*4,"snapshot layout");

constexpr unsigned aopBase=0x0c3f0000u;
static unsigned residency(uintptr_t a, Snapshot &s) {
    s.count=0;
    // soc_sleep_stats_probe uses base | raw. Preserve the firmware word for USB.
    const unsigned raw=s.offset=rd32(a,0x1c);
    const unsigned off=(aopBase|raw)-aopBase;
    if (raw>0xfffffu || off<0x20 || off>0xfc00 || (off&3)) return 1;
    if (rd32(a,off)!=0xa1157a75u) return 2;
    unsigned n=rd32(a,off+4);
    if (!n || n>20) return 3;
    for(unsigned i=0;i<4*n;i++) s.rows[i]=rd32(a,off+8+i*4);
    __sync_synchronize();
    for(unsigned i=0;i<4*n;i++) if(s.rows[i]!=rd32(a,off+8+i*4)) return 4;
    if(rd32(a,off+4)!=n || rd32(a,off)!=0xa1157a75u || rd32(a,0x1c)!=raw) return 4;
    s.count=n;
    return 0;
}
static bool setBits(uintptr_t g,unsigned reg,unsigned mask,unsigned value) {
    wr32(g,reg,(rd32(g,reg)&~mask)|(value&mask));
    __sync_synchronize();
    return ((rd32(g,reg)^value)&mask)==0;
}
static unsigned measure(uintptr_t g,unsigned ticks,unsigned &result) {
    constexpr unsigned control=0x2048, status=0x204c, done=1u<<25;
    if(!setBits(g,control,0x300000,0x200000)) return 3;
    IODelay(2);
    if(!setBits(g,control,0x3fffff,ticks)) return 3;
    if(!setBits(g,control,0x100000,0x100000)) return 3;
    IODelay(2);
    if(rd32(g,status)&done) return 4;
    for(unsigned i=0;i<160;i++){
        IODelay(10);
        if(rd32(g,status)&done){
            if(!setBits(g,control,0x100000,0)) return 3;
            result=rd32(g,status)&0x1ffffff;
            return 0;
        }
    }
    return 5;
}
static unsigned memnoc(uintptr_t g,Snapshot &s){
    const unsigned regs[]={0x2024,0x2000,0x2004,0x2008,0x2048};
    const unsigned masks[]={1023,15,1,1,0x3fffff};
    const unsigned values[]={0xf7,1,1,1};
    unsigned saved[5], changed=0, error=0;
    s.khz=s.shortCount=s.fullCount=0;
    for(unsigned i=0;i<5;i++) saved[i]=rd32(g,regs[i]);
    if((saved[4]&0x300000) || (saved[2]&1)) return 2;
    while(changed<4){
        unsigned i=changed++;
        if(!setBits(g,regs[i],masks[i],values[i])) {error=3;break;}
    }
    if(!error){
        changed=5;
        error=measure(g,1024,s.shortCount);
        if(!error) error=measure(g,4096,s.fullCount);
    }
    while(changed){
        unsigned i=--changed;
        if(!setBits(g,regs[i],masks[i],saved[i])) error=6;
    }
    if(error) return error;
    if(!s.shortCount || s.fullCount<=s.shortCount || s.fullCount>=0x1ffffff) return 7;
    // 19.2 MHz XO / 4 reference, GCC debug output divided by two.
    unsigned rate=(uint64_t(s.fullCount*10+15)*9600)/(40960+35);
    if(rate<10000 || rate>3000000) return 7;
    s.khz=rate;
    if(!s.good || rate<s.min) s.min=rate;
    if(rate>s.max) s.max=rate;
    ++s.good;
    return 0;
}
#include "ddr-sync.inc"
#ifndef MEM_READ_TEST
static void publish(const Snapshot &s){
    uint32_t words[98];
    __builtin_memcpy(words,&s,sizeof s);
    __atomic_fetch_add(&socRead[0],1u,__ATOMIC_SEQ_CST);
    for(unsigned i=0;i<98;i++) __atomic_store_n(&socRead[i+1],words[i],__ATOMIC_RELAXED);
    __atomic_fetch_add(&socRead[0],1u,__ATOMIC_RELEASE);
}
static uintptr_t window(IOMemoryMap *&m,unsigned pa,unsigned len,bool ro){
    IODeviceMemory *d=IODeviceMemory::withRange(pa,len);
    if(!d) return 0;
    m=d->map(kIOMapAnywhere|kIOMapInhibitCache|(ro?kIOMapReadOnly:0));
    d->release();
    return m ? m->getVirtualAddress() : 0;
}
static bool asleep(){
    return (&sheng_system_sleeping && __atomic_load_n(&sheng_system_sleeping,__ATOMIC_ACQUIRE)) ||
           (&native_legacy_panel_off && __atomic_load_n(&native_legacy_panel_off,__ATOMIC_ACQUIRE));
}
static void worker(void *,wait_result_t){
    Snapshot s={};
    IOMemoryMap *aMap=nullptr,*gMap=nullptr;
    s.stage=1; publish(s);
    IOSleep(45000);
    uintptr_t a=window(aMap,aopBase,65536,true),g=0;
    for(unsigned n=0;n<240;n++){
        if(asleep()){syncDdr(s,false);s.stage=2;publish(s);IOSleep(5000);continue;}
        s.ddrError=a?residency(a,s):8;
        ++s.samples;
        s.stage=3;
        if(s.samples>=16 && s.gccError!=6 && s.gccError!=5 && s.gccError!=3 && s.gccError!=4){
            if(s.samples==16){
                s.stage=4;publish(s);IOSleep(2000);
                g=window(gMap,0x160000,16384,false);
            }
            if(!asleep()){
                ++s.tries;
                s.gccError=g?memnoc(g,s):1;
            }
        }
        syncDdr(s,!asleep() && n<237);
        publish(s);
        IOSleep(1000);
    }
    syncDdr(s,false);s.stage=5;publish(s);
    if(gMap) gMap->release();
    if(aMap) aMap->release();
    thread_terminate(current_thread());
}
#endif
}
