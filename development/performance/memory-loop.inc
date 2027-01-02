            auto &m=gMemBcm;
            const bool valid=m.mc0.found && m.sh0.found && m.acv.found &&
                m.mc0.width && m.sh0.width && m.mc0.unit && m.sh0.unit;
            const bool dynamic=valid && socAuto && maxMemTier==2 && !effPressure &&
                !gMemThermalActive && tsnapFresh && !gThermalLegacy && !brightQuiet &&
                memWant.ddr_khz && memWant.llcc_khz;
            if(dynamic) {
                ++m.windows;
                // Retain the render floor; replace coarse CPU-only votes.
                if(!framing && !hasGpuRender && !renderFraming) wantTier=0;
                memDownHoldNs=FUXI_MEM_DOWN_HOLD_NS;
            }
            m.wantTier=wantTier;
            m.capTier=maxMemTier;
            if(wantTier>maxMemTier){wantTier=maxMemTier; ++m.clamps;}
            if(wantTier<memTier && memTier<=maxMemTier) {
                memDownNs+=ns;
                if(memDownNs<memDownHoldNs) wantTier=memTier;
            } else memDownNs=0;
            const SocMemory next={
                socHold(memWant.ddr_khz,m.applied.ddr,ddrDown,ns,dynamic),
                socHold(memWant.llcc_khz,m.applied.llcc,llccDown,ns,dynamic)};
            if(!m.inFlight && (wantTier!=memTier || socChanged(next,m.applied) ||
                               m.ipaRequested!=m.ipaApplied)) {
                if(applyMemBcmTier(wantTier,next) && wantTier!=memTier) memDownNs=0;
            }
            const uint32_t report[20]={unsigned(valid),unsigned(dynamic),m.windows,
                next.ddr,next.llcc,m.applied.ddr,m.applied.llcc,m.mc0Vote,m.sh0Vote,
                m.acvVote,m.tier,maxMemTier,unsigned(m.ipaApplied),m.sends,m.fails,
                m.transitions,m.merged,unsigned(m.inFlight),m.mc0.unit,m.sh0.unit};
            for(unsigned i=0;i<20;i++) __atomic_store_n(&socBcm[i],report[i],__ATOMIC_RELAXED);
