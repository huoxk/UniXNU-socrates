cpu=K/'CpuFreqProbe.cpp'
c=once(cpu.read_text(),'volatile uint32_t native_cpufreq_stage;', 'volatile uint32_t native_cpufreq_stage;\nvolatile uint32_t socPerfCpu[24];')
c=once(c,'    s.busyPm = busyPm;', '''    s.busyPm = busyPm;
    __atomic_store_n(&socPerfCpu[0], unsigned(gBoostEnabled), __ATOMIC_RELAXED);
    __atomic_store_n(&socPerfCpu[1+d], s.boostKHz, __ATOMIC_RELAXED);
    __atomic_store_n(&socPerfCpu[4+d], s.boostActive ? 1u : 0u, __ATOMIC_RELAXED);
    if (s.boostActive) __atomic_fetch_add(&socPerfCpu[7+d], 1u, __ATOMIC_RELAXED);''')
c=once(c,'    s.voteValid = w.voted >= 0;', '''    __atomic_store_n(&socPerfCpu[10+d], s.stateKHz, __ATOMIC_RELAXED);
    if (s.boostKHz && s.stateKHz >= s.boostKHz)
        __atomic_fetch_add(&socPerfCpu[13+d], 1u, __ATOMIC_RELAXED);
    s.voteValid = w.voted >= 0;''')
exec((OUT/'cpu_dcvs.py').read_text(),globals())
cpu.write_text(c)
blfile=K/'AppleARMBacklight.cpp'
b=once(blfile.read_text(),'extern volatile int32_t soc_sns_aux[5][6];','''extern volatile int32_t soc_sns_aux[5][6];
extern volatile uint32_t socPerfCpu[24], socPerfGpu[16], native_gpu_dcvs[15], native_gpu_dcvs_extra[5];
extern volatile uint32_t native_adreno_owned_coherent, native_adreno_io_coherent, native_adreno_coherent_skips[4];
extern volatile uint32_t socrates_layers[5], socrates_ml[13], sheng_gpu_busy_pm;''')
b=once(b,'    self->publishAux(off,4,5);','''    self->publishAux(off,4,5);
    // Reuse the panel workloop. No new timer, MMIO reads or IORegistry writes during blanking.
    if (!off) {
        static uint32_t lastPerfMs=0, seq=0;
        const uint32_t ms=uint32_t(now);
        if (!seq || ms-lastPerfMs>=1000u) {
            uint32_t r[52]={1u,++seq,ms};
            lastPerfMs=ms;
            for(unsigned i=0;i<16;i++)r[3+i]=__atomic_load_n(&socPerfCpu[i],__ATOMIC_RELAXED);
            for(unsigned i=0;i<8;i++)r[19+i]=__atomic_load_n(&socPerfGpu[i],__ATOMIC_RELAXED);
            for(unsigned i=0;i<4;i++)r[27+i]=__atomic_load_n(&native_gpu_dcvs[i],__ATOMIC_RELAXED);
            r[31]=__atomic_load_n(&sheng_gpu_busy_pm,__ATOMIC_RELAXED);
            r[32]=__atomic_load_n(&native_adreno_owned_coherent,__ATOMIC_RELAXED);
            r[33]=__atomic_load_n(&native_adreno_io_coherent,__ATOMIC_RELAXED);
            for(unsigned i=0;i<4;i++){
                r[34+i]=__atomic_load_n(&native_adreno_coherent_skips[i],__ATOMIC_RELAXED);
                r[38+i]=__atomic_load_n(&socrates_layers[i+1],__ATOMIC_RELAXED);
            }
            for(unsigned i=0;i<5;i++)r[42+i]=__atomic_load_n(&native_gpu_dcvs_extra[i],__ATOMIC_RELAXED);
            for(unsigned i=0;i<5;i++)r[47+i]=__atomic_load_n(&socrates_ml[i],__ATOMIC_RELAXED);
            self->setProperty("SocratesPerfV1",(void*)r,sizeof r);
            uint32_t detail[18]={1u,seq};
            for(unsigned i=0;i<8;i++){
                detail[2+i]=__atomic_load_n(&socPerfCpu[16+i],__ATOMIC_RELAXED);
                detail[10+i]=__atomic_load_n(&socPerfGpu[8+i],__ATOMIC_RELAXED);
            }
            self->setProperty("SocratesPerfDetail",(void*)detail,sizeof detail);
        }
    }''')
blfile.write_text(b)
b=once(b,'extern volatile uint32_t socPerfCpu[24]', 'extern volatile uint32_t socMem[8];\nextern volatile uint32_t socPerfCpu[24]')
b=once(b,'            uint32_t detail[18]', '''            uint32_t mem[10]={1u,seq};
            for(unsigned i=0;i<8;i++)mem[i+2]=__atomic_load_n(&socMem[i],__ATOMIC_RELAXED);
            self->setProperty("SocratesMemlat",(void*)mem,sizeof mem);
            uint32_t detail[18]''')
blfile.write_text(b)
b=once(b,'extern volatile uint32_t socMem[8];','extern volatile uint32_t socMem[8],socRail[12];')
b=once(b,'            uint32_t mem[10]', '''            uint32_t rail[14]={1u,seq};
            for(unsigned i=0;i<12;i++)rail[i+2]=__atomic_load_n(&socRail[i],__ATOMIC_RELAXED);
            self->setProperty("SocratesRail",(void*)rail,sizeof rail);
            uint32_t mem[10]''')
blfile.write_text(b)
b=once(b,'socMem[8],socRail[12];','socMem[8],socRail[12],socClock[16];')
b=once(b,'            uint32_t rail[14]', '''            uint32_t clocks[18]={1u,seq};
            for(unsigned i=0;i<16;i++)clocks[i+2]=__atomic_load_n(&socClock[i],__ATOMIC_RELAXED);
            self->setProperty("SocratesClocks",(void*)clocks,sizeof clocks);
            uint32_t rail[14]''')
blfile.write_text(b)
b=once(b,'socRail[12],socClock[16];','socRail[12],socClock[16],socTasks[12];')
b=once(b,'            uint32_t clocks[18]', '''            uint32_t tasks[14]={1u,seq};
            for(unsigned i=0;i<12;i++)tasks[i+2]=__atomic_load_n(&socTasks[i],__ATOMIC_RELAXED);
            self->setProperty("SocratesTasks",(void*)tasks,sizeof tasks);
            uint32_t clocks[18]''')
blfile.write_text(b)
b=once(b,'socClock[16],socTasks[12];','socClock[16],socTasks[12],socEpss[32];')
b=once(b,'            uint32_t tasks[14]', '''            uint32_t epss[34]={1u,seq};
            for(unsigned i=0;i<32;i++)epss[i+2]=__atomic_load_n(&socEpss[i],__ATOMIC_RELAXED);
            self->setProperty("SocratesEPSS",(void*)epss,sizeof epss);
            uint32_t tasks[14]''')
blfile.write_text(b)
b=once(b,'socTasks[12],socEpss[32];','socTasks[12],socEpss[32],socBcm[20];')
b=once(b,'            uint32_t epss[34]', '''            uint32_t bcm[22]={1u,seq};
            for(unsigned i=0;i<20;i++)bcm[i+2]=__atomic_load_n(&socBcm[i],__ATOMIC_RELAXED);
            self->setProperty("SocratesMemoryBCM",(void*)bcm,sizeof bcm);
            uint32_t epss[34]''')
blfile.write_text(b)
c=once(c,'socBcm[20];','socBcm[20], socRead[99], socDdrRequest, socShubPlan[13];')
hook='void governorThread(void *, wait_result_t) {'
c=once(c,hook,(OUT/'mem-read.inc').read_text().replace('#include "ddr-sync.inc"',(OUT/'ddr-sync.inc').read_text())+hook)
hook='if (kernel_thread_start(governorThread, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);'
c=once(c,hook,hook+'''
        thread_t reader=nullptr;
        if(kernel_thread_start(MemRead::worker,nullptr,&reader)==KERN_SUCCESS) thread_deallocate(reader);''')
cpu.write_text(c)
b=once(b,'socBcm[20];','socBcm[20],socRead[99],socShubPlan[13];')
b=once(b,'            uint32_t bcm[22]', '''            uint32_t memread[113]={3u,seq};
            memread[100]=__atomic_load_n(&socShubPlan[0],__ATOMIC_ACQUIRE);
            if(memread[100])for(unsigned i=1;i<13;i++)memread[100+i]=__atomic_load_n(&socShubPlan[i],__ATOMIC_RELAXED);
            unsigned stamp=__atomic_load_n(&socRead[0],__ATOMIC_ACQUIRE);
            if(stamp && !(stamp&1)){
                for(unsigned i=0;i<98;i++) memread[i+2]=__atomic_load_n(&socRead[i+1],__ATOMIC_RELAXED);
                __atomic_thread_fence(__ATOMIC_ACQUIRE);
                if(stamp==__atomic_load_n(&socRead[0],__ATOMIC_RELAXED))
                    self->setProperty("SocratesMemRead",(void*)memread,sizeof memread);
            }
            uint32_t bcm[22]''')
blfile.write_text(b)
