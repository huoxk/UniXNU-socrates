# Observe the previous vote before the next transition, never override LMh.
c=once(c,'        bool d2ClippedNow = false;', '''        static uint64_t socPrimeMissNs=0;
        bool socPrimeMiss=false;
        bool d2ClippedNow = false;''')
c=once(c,'                const uint32_t d2Ref =', '''                const Levels &prime=gLevels[2];
                if (prime.hasBoost && gDomain[2].voted==prime.boostIndex && pState) {
                    const unsigned reg=rd32(gDomain[2].va,kRegPerfState)&255u;
                    __atomic_store_n(&socPerfCpu[16],unsigned(prime.boostIndex),__ATOMIC_RELAXED);
                    __atomic_store_n(&socPerfCpu[17],reg,__ATOMIC_RELAXED);
                    __atomic_fetch_add(&socPerfCpu[reg==prime.boostIndex?18:19],1u,__ATOMIC_RELAXED);
                    if (pState>socPerfCpu[20]) __atomic_store_n(&socPerfCpu[20],pState,__ATOMIC_RELAXED);
                    if (pState>=prime.boostKHz) __atomic_fetch_add(&socPerfCpu[21],1u,__ATOMIC_RELAXED);
                    else if (reg==prime.boostIndex && pState>=nonTurbo && busy[2]>=750u)
                        socPrimeMiss=true;
                }
                const uint32_t d2Ref =''')
c=once(c,'        if (d2ClippedNow) d1ClipHoldNs', '''        socPrimeMissNs=socPrimeMiss ? socPrimeMissNs+ns : 0;
        if (d2ClippedNow) d1ClipHoldNs''')
c=once(c,'                const uint32_t d1Cap = sheng_d1_lmh_cap_khz(', '                uint32_t d1Cap = sheng_d1_lmh_cap_khz(')
c=once(c,'                if (d1Cap < l.khz[nonTurboMax]) {','''                // Briefly free shared power headroom only while Gold has spare capacity.
                if (socPrimeMissNs>=16000000ull && socPrimeMissNs<96000000ull &&
                    d1HotCores==0 && busy[1]<500u && !panelOff && !pLmhActive &&
                    !d2Clipped && tsnapFresh && !effPressure && policy.allow_turbo &&
                    gD1LmhCapKHz<d1Cap) {
                    d1Cap=gD1LmhCapKHz;
                    __atomic_fetch_add(&socPerfCpu[22],1u,__ATOMIC_RELAXED);
                }
                if (d1Cap < l.khz[nonTurboMax]) {''')
c=once(c,'            if (boostAllowed && busy[d] >= boostBusyMin)','''            if (d==2 && boostAllowed && busy[d]>=boostBusyMin)
                __atomic_fetch_add(&socPerfCpu[23],1u,__ATOMIC_RELAXED);
            if (boostAllowed && busy[d] >= boostBusyMin)''')
# Use fuxi's integer demand estimator only. Retain socrates thermal and LUT limits.
c=(OUT/'upstream/FuxiCpuDcvs.h').read_text()+'\n'+c
c=once(c,'    uint64_t lastIdle[kCpus]', '    fuxi_walt_cpu socWalt[kCpus] = {};\n    uint64_t lastIdle[kCpus]')
c=once(c,'            panelOffQuietNs = 0ull;\n            haveSubmit', '            panelOffQuietNs = 0ull;\n            for(auto &walt : socWalt) walt={};\n            haveSubmit')
a=c.index('            unsigned want = effMax;\n            if (busy[d] < 700)')
b=c.index('            if (busy[d] >= 500 && cur[d]',a)
c=c[:a]+'''            uint32_t need=0;
            for (unsigned core=0;core<kCpus;core++) {
                if (unsigned(kCpuDomain[core])!=d) continue;
                const uint32_t load=fuxi_walt_demand(&socWalt[core],cpuBusy[core],curKHz);
                const uint32_t next=fuxi_walt_next_khz(d,load,cpuBusy[core],framing && !panelOff);
                if(next>need) need=next;
            }
            unsigned want=0;
            while(want<effMax && l.khz[want]<need) ++want;
'''+c[b:]
c=once(c,'        const uint32_t effEFloorKHz =','''        fuxi_mem_request memWant={};
        const bool socInteractive=!panelOff && powerMode==SHENG_PM_AUTO && !effPressure &&
            !pLmhActive && !d2Clipped && !gameKneeActive && !antiLmhActive && !brightQuiet;
        const uint32_t effEFloorKHz =''')
c=once(c,'                const uint32_t load=fuxi_walt_demand','''                fuxi_memlat_add(&memWant,d,uint32_t(uint64_t(curKHz)*cpuBusy[core]/1000u));
                const uint32_t load=fuxi_walt_demand''')
c=once(c,'            if (d==2 && boostAllowed && busy[d]>=boostBusyMin)', '''            const bool waltTurbo=d==2 && effMax==nonTurboMax && tsnapFresh &&
                socTurboDemand(need,l.khz[nonTurboMax],boostAllowed,socInteractive);
            if(d==2){
                __atomic_store_n(&socMem[0],need,__ATOMIC_RELAXED);
                if(waltTurbo)__atomic_fetch_add(&socMem[1],1u,__ATOMIC_RELAXED);
            }
            if (d==2 && boostAllowed && (busy[d]>=boostBusyMin || waltTurbo))''')
c=once(c,'            if (boostAllowed && busy[d] >= boostBusyMin)\n                want = l.count;', '''            if (boostAllowed && (busy[d] >= boostBusyMin || waltTurbo))
                want = l.count;''')
c=once(c,'                if (wantL3 > l3Cur) {','''                if(socUseL3(socAuto,policy.l3_mode==SHENG_CPUFREQ_L3_MIN,l3IdleQuiet || brightQuiet,effPressure || gMemThermalActive)) {
                    const unsigned next=socL3Index(gL3Levels.khz,maxL3,memWant.l3_khz,socTouch);
                    if(next!=wantL3)__atomic_fetch_add(&socMem[5],1u,__ATOMIC_RELAXED);
                    wantL3=next;
                    __atomic_fetch_add(&socMem[6],1u,__ATOMIC_RELAXED);
                }
                __atomic_store_n(&socMem[2],memWant.l3_khz,__ATOMIC_RELAXED);
                __atomic_store_n(&socMem[3],memWant.llcc_khz,__ATOMIC_RELAXED);
                __atomic_store_n(&socMem[4],memWant.ddr_khz,__ATOMIC_RELAXED);
                __atomic_store_n(&socMem[7],gL3Levels.khz[wantL3],__ATOMIC_RELAXED);
                if (wantL3 > l3Cur) {''')
c=once(c,'volatile uint32_t socPerfCpu[24];','volatile uint32_t socPerfCpu[24]; volatile uint32_t socMem[8], socRail[12];')
c=once(c,'void governorThread(void *, wait_result_t) {', '''static void socRaiseL3(uint32_t cpuKHz) {
    if (!gL3.va || gL3.voted < 0 || !gL3Levels.count) return;
    const uint32_t khz = FUXI_MEMLAT(fuxi_memlat_l3_gold, cpuKHz);
    if (khz <= gL3.votedKHz) return;
    unsigned at = 0;
    while (at + 1 < gL3Levels.count && gL3Levels.khz[at] < khz) ++at;
    setL3Level(at);
}
void governorThread(void *, wait_result_t) {''')
c=once(c,'            if (want > cur[d]) {', '''            if (want > cur[d]) {
                if (d == 2u) {
                    const uint32_t primeKHz = want < l.count ? l.khz[want] : l.boostKHz;
                    socRaiseL3(primeKHz);
                }''')
c=once(c,'#include <IOKit/IOService.h>',(OUT/'memlat.inc').read_text()+'\n#include <IOKit/IOService.h>')
# Separate the short fuxi touch floor from the existing HID power/idle policy.
c=once(c,'    uint32_t hidCount = hidActivity();','''    uint32_t hidCount = hidActivity();
    uint64_t touchUntil=0,wakeUntil=0,touchTicks=0,wakeTicks=0;
    nanoseconds_to_absolutetime(uint64_t(FUXI_TOUCH_BOOST_MS)*1000000ull,&touchTicks);
    nanoseconds_to_absolutetime(uint64_t(FUXI_WAKE_BOOST_MS)*1000000ull,&wakeTicks);
    bool wasOff=false;''')
c=once(c,'        if (nowHid != hidCount) {','''        if(panelOff) touchUntil=wakeUntil=0;
        else {
            if(wasOff) wakeUntil=t+wakeTicks;
            if(nowHid!=hidCount) touchUntil=t+touchTicks;
        }
        wasOff=panelOff;
        const bool socAuto=!panelOff && powerMode==SHENG_PM_AUTO;
        const bool socTouch=socAuto && t<touchUntil && policy.hid_boost_mode==SHENG_CPUFREQ_HID_FULL;
        if (nowHid != hidCount) {''')
c=once(c,'            if (framing && (d > 0 || gThermalLegacy)) {','''            const bool fuxiP=socAuto && d>0 && !effPressure && !gThermalLegacy && tsnapFresh;
            if(fuxiP) {
                const unsigned floor=socFuxiFloor(d,socTouch,t<wakeUntil);
                while(want<effMax && l.khz[want]<floor) ++want;
            }
            if (!fuxiP && framing && (d > 0 || gThermalLegacy)) {''')
c=once(c,'                if (boost && policy.hid_boost_mode == SHENG_CPUFREQ_HID_FULL) {','''                if (fuxiP) {
                    // Per-core WALT and bounded touch/wake floors were applied above.
                } else if (boost && policy.hid_boost_mode == SHENG_CPUFREQ_HID_FULL) {''')
c=once(c,'            if (want > cur[d]) {','''            if(d==2 && l.hasBoost) {
                if(w.voted==int(l.boostIndex)){
                    const unsigned k=stateKHz>=l.boostKHz ? 4u : (stateKHz>=l.khz[nonTurboMax]?5u:6u);
                    __atomic_fetch_add(&socRail[k],1u,__ATOMIC_RELAXED);
                    if(stateKHz>socRail[7]) __atomic_store_n(&socRail[7],stateKHz,__ATOMIC_RELAXED);
                    if(d1HotCores==0)__atomic_fetch_add(&socRail[8],1u,__ATOMIC_RELAXED);
                    if(tsnapFresh && tsnap.lmh_pending[2]==1u)__atomic_fetch_add(&socRail[9],1u,__ATOMIC_RELAXED);
                }
                if(want==l.count)__atomic_fetch_add(&socRail[10],1u,__ATOMIC_RELAXED);
                if(fuxiP)__atomic_fetch_add(&socRail[11],1u,__ATOMIC_RELAXED);
            }
            if (want > cur[d]) {''')
c=once(c,'                if (forceDrop || downNs[d] >= downHoldNs) {','''                if (forceDrop || fuxiP || downNs[d] >= downHoldNs) {''')
c=c.replace('        snapshotL3();\n        snapshotMemBcm();','''        if(l3Ready && gL3Levels.count && gL3.va && gL3.voted>=0 && (rd32(gL3.va,kRegEnable)&1u)){
            __atomic_store_n(&socRail[0],gL3.votedKHz,__ATOMIC_RELAXED);
            __atomic_store_n(&socRail[1],uint32_t(gL3.voted),__ATOMIC_RELAXED);
            if(gL3.votedKHz<gL3Levels.khz[gL3Levels.count-1])
                __atomic_fetch_add(&socRail[2],1u,__ATOMIC_RELAXED);
            if(l3DownNs>0)__atomic_fetch_add(&socRail[3],1u,__ATOMIC_RELAXED);
        }
        snapshotL3();
        snapshotMemBcm();''',1)
# Keep the separate boost row in the socrates LUT. Select it like fuxi only
# when the WALT target actually exceeds the fastest normal row.
c=once(c,'socMem[8], socRail[12];','socMem[8], socRail[12], socClock[16];')
c=once(c,'    bool wasOff=false;', '''    bool wasOff=false;
    uint64_t reserveNs=0,prevCycleT=0;
    uint32_t prevCycles=0;''')
c=once(c,'        const uint32_t effEFloorKHz =','''        const bool reserveEligible=socInteractive && !gThermalLegacy && tsnapFresh &&
            policy.allow_turbo && gBoostEnabled && ready[2] && gLevels[2].hasBoost &&
            gDomain[2].votedKHz>=gLevels[2].khz[gLevels[2].count-1] &&
            tsnap.lmh_pending[2]==0 && !gMemThermalActive && !tsnap.over_any &&
            tsnap.cpu_mc[2]!=kThermalNone && tsnap.cpu_mc[2]<gBoostMaxMc;
        if(!reserveEligible || busy[2]<800u || busy[1]>=650u) reserveNs=0;
        const bool reserve=socReserveGold(busy[1],busy[2],d1HotCores,reserveEligible,reserveNs);
        if(reserve) reserveNs+=ns;
        const uint32_t effEFloorKHz =''')
c=once(c,'                if (socPrimeMissNs>=16000000ull', '''                if(reserve && gD1LmhCapKHz<d1Cap) {
                    d1Cap=gD1LmhCapKHz;
                    __atomic_fetch_add(&socClock[12],1u,__ATOMIC_RELAXED);
                }
                if (socPrimeMissNs>=16000000ull''')
c=once(c,'            if (d==2 && boostAllowed && (busy[d]>=boostBusyMin || waltTurbo))','''            const bool turboPick=(d==2 && fuxiP) ? waltTurbo :
                (boostAllowed && (busy[d]>=boostBusyMin || waltTurbo));
            if(d==2 && fuxiP && boostAllowed && busy[d]>=boostBusyMin && !waltTurbo)
                __atomic_fetch_add(&socClock[13],1u,__ATOMIC_RELAXED);
            if (d==2 && turboPick)''')
c=once(c,'            if (boostAllowed && (busy[d] >= boostBusyMin || waltTurbo))','            if (turboPick)')
c=once(c,'                if(w.voted==int(l.boostIndex)){','''                // EPSS single-core domain, first per-core counter after aggregate.
                if(panelOff) prevCycleT=0;
                else {
                    const uint32_t cycles=rd32(w.va,0x3c8);
                    const uint64_t stamp=mach_absolute_time();
                    uint64_t delta=0;
                    if(prevCycleT && stamp>prevCycleT) absolutetime_to_nanoseconds(stamp-prevCycleT,&delta);
                    const unsigned rate=socCycleRate(cycles-prevCycles,delta,l.boostKHz);
                    prevCycles=cycles; prevCycleT=stamp;
                    __atomic_store_n(&socClock[8],rate,__ATOMIC_RELAXED);
                    if(rate && w.voted==int(l.boostIndex)){
                        __atomic_fetch_add(&socClock[9],1u,__ATOMIC_RELAXED);
                        if(rate>socClock[10])__atomic_store_n(&socClock[10],rate,__ATOMIC_RELAXED);
                        if(rate>l.khz[nonTurboMax]+19200u)__atomic_fetch_add(&socClock[11],1u,__ATOMIC_RELAXED);
                    }
                }
                if(w.voted==int(l.boostIndex)){
                    if(reserve)__atomic_fetch_add(&socClock[14],1u,__ATOMIC_RELAXED);
                    if(reserve && stateKHz>=l.boostKHz)__atomic_fetch_add(&socClock[15],1u,__ATOMIC_RELAXED);''')
c=once(c,'                unsigned wantL3 = sheng_cpufreq_l3_target_index_ex(','''                // Sample the previous window BEFORE changing its vote.
                // L3 +0x20 is a candidate EPSS status, not a control input.
                if(!panelOff && gL3.voted>=0){
                    const unsigned raw=rd32(gL3.va,kRegDomainState);
                    const unsigned khz=socL3Candidate(raw,gL3Levels.khz,gL3Levels.count);
                    __atomic_store_n(&socClock[0],raw,__ATOMIC_RELAXED);
                    __atomic_store_n(&socClock[1],khz,__ATOMIC_RELAXED);
                    __atomic_store_n(&socClock[2],gL3.votedKHz,__ATOMIC_RELAXED);
                    __atomic_fetch_add(&socClock[khz?3:4],1u,__ATOMIC_RELAXED);
                    if(khz){
                        if(khz!=gL3.votedKHz)__atomic_fetch_add(&socClock[5],1u,__ATOMIC_RELAXED);
                        if(!socClock[6] || khz<socClock[6])__atomic_store_n(&socClock[6],khz,__ATOMIC_RELAXED);
                        if(khz>socClock[7])__atomic_store_n(&socClock[7],khz,__ATOMIC_RELAXED);
                    }
                }
                unsigned wantL3 = sheng_cpufreq_l3_target_index_ex(''')
c=once(c,'volatile uint32_t socMem[8], socRail[12], socClock[16];','volatile uint32_t socMem[8], socRail[12], socClock[16], socTasks[12];')
c=once(c,'#include <IOKit/IOService.h>', '''extern "C" uint32_t sheng_walt_cpu_scale[8];
extern "C" uint32_t sheng_walt_cpu_task_demand(unsigned);
#include <IOKit/IOService.h>''')
c=once(c,'    w.votedKHz = levelKHz(gLevels[d], at);','''    w.votedKHz = levelKHz(gLevels[d], at);
    const Levels &levels=gLevels[d];
    unsigned top=levels.hasBoost && gBoostEnabled ? levels.boostKHz : levels.khz[levels.count-1];
    if(top) for(unsigned core=0;core<kCpus;++core) if(unsigned(kCpuDomain[core])==d)
        __atomic_store_n(&sheng_walt_cpu_scale[core],uint32_t(uint64_t(fuxi_cpu_capacity[d])*w.votedKHz/top),__ATOMIC_RELAXED);''')
c=once(c,'            uint32_t need=0;', '''            uint32_t need=0,baseNeed=0,maxTask=0;
            const unsigned taskTop=l.hasBoost && gBoostEnabled ? l.boostKHz : l.khz[nonTurboMax];''')
c=once(c,'                const uint32_t next=fuxi_walt_next_khz(d,load,cpuBusy[core],framing && !panelOff);','''                const unsigned task=socAuto && !effPressure && tsnapFresh && !gThermalLegacy ?
                    sheng_walt_cpu_task_demand(core) : 0;
                if(task>maxTask)maxTask=task;
                const uint32_t tk=fuxi_walt_task_khz(d,task,taskTop);
                const uint32_t prior=fuxi_walt_next_khz(d,load,cpuBusy[core],framing && !panelOff);
                if(prior>baseNeed)baseNeed=prior;
                const uint32_t next=tk>load?fuxi_walt_next_khz(d,tk,cpuBusy[core],framing && !panelOff):prior;''')
c=once(c,'            while(want<effMax && l.khz[want]<need) ++want;', '''            while(want<effMax && l.khz[want]<need) ++want;
            if(maxTask)__atomic_fetch_add(&socTasks[d],1u,__ATOMIC_RELAXED);
            if(need>baseNeed)__atomic_fetch_add(&socTasks[3+d],1u,__ATOMIC_RELAXED);
            if(maxTask>socTasks[6+d])__atomic_store_n(&socTasks[6+d],maxTask,__ATOMIC_RELAXED);
            if(d==2 && maxTask)__atomic_store_n(&socTasks[11],maxTask,__ATOMIC_RELAXED);''')
c=once(c,'                if(want==l.count)__atomic_fetch_add(&socRail[10],1u,__ATOMIC_RELAXED);','''                if(want==l.count){
                    __atomic_fetch_add(&socRail[10],1u,__ATOMIC_RELAXED);
                    if(fuxiP && baseNeed<=l.khz[nonTurboMax] && waltTurbo)
                        __atomic_fetch_add(&socTasks[9],1u,__ATOMIC_RELAXED);
                    if(d1HotCores==0)__atomic_fetch_add(&socTasks[10],1u,__ATOMIC_RELAXED);
                }''')
c=once(c,'socClock[16], socTasks[12];','socClock[16], socTasks[12], socEpss[32];')
c=once(c,'    uint32_t prevCycles=0;', '''    uint32_t prevCycles=0,epA=0,epB=0;
    uint64_t epStamp=0,epRun=0;
    bool epInit=false;''')
c=once(c,'        fuxi_mem_request memWant={};',(OUT/'epss.inc').read_text()+'\n        fuxi_mem_request memWant={};')
c=once(c,'struct MemBcmState {',(OUT/'memory.inc').read_text()+'''
struct MemBcmState {
    SocMemory applied, pending;
    uint32_t transitions, windows, merged;''')
c=once(c,'socTasks[12], socEpss[32];','socTasks[12], socEpss[32], socBcm[20];')
c=once(c,'    gMemBcm.tier = gMemBcm.pendingTier;', '''    if(socChanged(gMemBcm.applied,gMemBcm.pending)) ++gMemBcm.transitions;
    gMemBcm.applied=gMemBcm.pending;
    gMemBcm.tier = gMemBcm.pendingTier;''')
c=once(c,'bool sendMemBcmTier(uint32_t tier)', 'bool sendMemBcmTier(uint32_t tier, SocMemory cpu)')
c=once(c,'    gMemBcm.pendingTier = tier;', '    gMemBcm.pending=cpu;\n    gMemBcm.pendingTier = tier;')
c=once(c,'bool applyMemBcmTier(uint32_t tier) {\n    if (sendMemBcmTier(tier))', 'bool applyMemBcmTier(uint32_t tier, SocMemory cpu={}) {\n    if (sendMemBcmTier(tier,cpu))')
for path,key in [('mc0','ddr'),('sh0','llcc')]:
    anchor=f'        voteY[count] = {path}Vote;'
    c=once(c,anchor,anchor+f'''
        const uint32_t peakCpu=socPeak(cpu.{key},gMemBcm.{path}.width,gMemBcm.{path}.unit);
        if(peakCpu>voteY[count]) voteY[count]={path}Vote=peakCpu;''')
c=once(c,'tier >= 2 || ipa ?', 'tier >= 2 || cpu.ddr || ipa ?')
# The X votes depend only on tier and IPA. Skip an identical command set.
c=once(c,'    if (!count) return false;\n    for (unsigned j', '''    if (!count) return false;
    if (gMemBcm.sends && tier==gMemBcm.tier && ipa==gMemBcm.ipaApplied &&
        mc0Vote==gMemBcm.mc0Vote && sh0Vote==gMemBcm.sh0Vote && acvVote==gMemBcm.acvVote) {
        gMemBcm.applied=cpu;
        ++gMemBcm.merged;
        return true;
    }
    for (unsigned j''')
assert c.count('gMemBcm.tier != 0')==2
c=c.replace('gMemBcm.tier != 0','(gMemBcm.tier != 0 || gMemBcm.applied.ddr || gMemBcm.applied.llcc)')
c=once(c,'    uint64_t memDownNs = 0;', '    uint64_t memDownNs = 0, ddrDown=0, llccDown=0;')
c=once(c,'            memDownNs = 0;\n            d1ClipHoldNs','            memDownNs = ddrDown = llccDown = 0;\n            d1ClipHoldNs')
a=c.index('            gMemBcm.wantTier = wantTier;')
b=c.index('            unlockMemBcm();',a)
c=c[:a]+(OUT/'memory-loop.inc').read_text()+c[b:]
c=once(c,'applyMemBcmTier(gMemBcm.tier) ? 0', 'applyMemBcmTier(gMemBcm.tier,gMemBcm.applied) ? 0')
