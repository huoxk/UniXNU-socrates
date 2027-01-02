// Capture previous vote, both clocks, and raw IRQ before any per-domain changes.
if(panelOff || !ready[2] || !gDomain[2].va || !gLevels[2].hasBoost ||
    !(rd32(gDomain[2].va,kRegEnable)&1u)){
    epStamp=epRun=0;
} else {
    const Window &pw=gDomain[2];
    const Levels &pl=gLevels[2];
    const bool requested=pw.voted==int(pl.boostIndex);
    const uint32_t primary=rd32(pw.va,0x3c4);
    const uint32_t secondary=rd32(pw.va,0x3c8);
    const uint64_t tick=mach_absolute_time();
    uint64_t span=0;
    if(epStamp && tick>epStamp)absolutetime_to_nanoseconds(tick-epStamp,&span);
    const unsigned a=socCycleRate(primary-epA,span,pl.boostKHz);
    const unsigned b=socCycleRate(secondary-epB,span,pl.boostKHz);
    epA=primary; epB=secondary; epStamp=tick;
    const unsigned irq=rd32(pw.va,0x30c);
    const bool limit=(irq&kIntrClrLmh)!=0;
    auto put=[](unsigned i,unsigned v){__atomic_store_n(&socEpss[i],v,__ATOMIC_RELAXED);};
    auto count=[](unsigned i){__atomic_fetch_add(&socEpss[i],1u,__ATOMIC_RELAXED);};
    auto peak=[&](unsigned i,unsigned v){if(v>__atomic_load_n(&socEpss[i],__ATOMIC_RELAXED))put(i,v);};
    if(!epInit){
        const unsigned top=pl.boostIndex, normal=pl.index[pl.count-1];
        put(0,normal); put(1,top);
        put(2,rd32(pw.va,kRegFreqLut+normal*4));
        put(3,rd32(pw.va,kRegFreqLut+top*4));
        put(4,rd32(pw.va,0x200+normal*4)&4095u);
        put(5,rd32(pw.va,0x200+top*4)&4095u);
        put(6,rd32(pw.va,kRegDcvsCtrl));
        epInit=true;
    }
    put(7,a);put(8,b);
    if(!requested){
        epRun=0;
        if(limit)count(9);
    } else {
        count(10);
        const unsigned perf=rd32(pw.va,kRegPerfState);
        const unsigned raw=rd32(pw.va,kRegDomainState);
        const unsigned khz=(raw&255u)*kXoKHz;
        put(11,perf);put(12,raw);put(13,irq);
        if(limit)count(14);
        if((perf&255u)!=pl.boostIndex)count(15);
        if(a){count(16);peak(17,a);}
        else count(18);
        if(b)peak(19,b);
        if(a && b && (a>b?a-b:b-a)>kXoKHz)count(20);
        if(a>pl.khz[pl.count-1]+kXoKHz)count(21);
        peak(22,khz);
        epRun=span>=1000000ull && span<=50000000ull ? epRun+span:0;
        peak(23,unsigned(epRun/1000ull));
        if(epRun>=16000000ull && busy[2]>=900u){
            count(24); peak(25,khz); peak(26,a);
            if(limit)count(27);
            if(ready[1] && gDomain[1].va && (rd32(gDomain[1].va,kRegEnable)&1u)){
                const unsigned gold=(rd32(gDomain[1].va,kRegDomainState)&255u)*kXoKHz;
                if(gold && gold<=2323200u && d1SumBusy<500u){
                    count(28);peak(29,khz);peak(30,a);
                }
            }
        }
        if(tsnapFresh && tsnap.cpu_mc[2]!=kThermalNone)put(31,unsigned(tsnap.cpu_mc[2]));
    }
}
