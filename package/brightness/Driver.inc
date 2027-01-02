    #include "SliderRecovery.inc"
    SocChoice choice;
    SocRamp ramp;
    SocAmbient ambient;
    SocFirstRise firstRise;
    unsigned earlyReplays=0, requestCount=0, peakRaw=0, peakApplied=0;
    void reportRequests() {
        unsigned data[]={requestCount,peakRaw,peakApplied,earlyReplays,firstRise.blocked,
                         firstRise.discarded,firstRise.accepted,firstRise.raw,unsigned(firstRise.settled)};
        setProperty("SocBrightnessRequests",data,sizeof data);
    }
    bool enabled=true;
    unsigned modeReq=0;  // zero=idle, one=disable, two=enable
    unsigned transitions=0,preferencesModes=0,boardModes=0;
    void reportBridge() {
        unsigned b[]={__atomic_load_n(&preferencesModes,__ATOMIC_RELAXED),
                      __atomic_load_n(&boardModes,__ATOMIC_RELAXED),
                      __atomic_load_n(&hintCount,__ATOMIC_RELAXED),assists};
        setProperty("SocBrightnessBridge",b,sizeof b);
        unsigned matched[]={pairedNits,skippedNarrow,rawTimeouts};
        setProperty("SocSliderRecovery",matched,sizeof matched);
    }
    uint64_t lastStep=0;
    void setAutomatic(bool on) {
        __atomic_store_n(&modeReq,on?2u:1u,__ATOMIC_RELEASE);
        request->setTimeoutMS(1);
    }
    unsigned level=kMaxLevel/2, target=0, retries=0, kind=0, appliedAls=0;
    unsigned lastWake=0, wakes=0, restores=0, writes=0, error=0;
    uint64_t repeatAt=0, desktop=0, lastPublish=0, lastDiag=0;
    unsigned repeats=0, epoch=0;
    bool bootRestored=false, bootAutoOff=false, userChanged=false;
    unsigned lastRaw=0, manualCount=0, resumed=0;
    static int32_t lightSample() {
        if(__atomic_load_n(&native_als_stats[0],__ATOMIC_ACQUIRE)!=2 ||
           __atomic_load_n(&native_als_stats[6],__ATOMIC_ACQUIRE)<=0) return -1;
        return __atomic_load_n(&native_als_stats[8],__ATOMIC_ACQUIRE);
    }
    unsigned bootSource=0, restoreRequest=0;
    unsigned dual[3]={};
    int32_t controlLux() {
        uint32_t rear[7]={};
        const int32_t front=lightSample();
        const bool valid=soc_aux_read(4,rear)>0;
        const int32_t effective=socDualLux(front,valid?rear:nullptr);
        dual[0]=unsigned(front); dual[1]=valid?rear[3]:~0u; dual[2]=unsigned(effective);
        return effective;
    }
    void report(bool force) {
        uint64_t now=sheng_als_now_ms();
        if (!force && lastPublish && now-lastPublish<66) return;
        lastPublish=now;
        const bool blank=__atomic_load_n(&gDisplayBlanked,__ATOMIC_ACQUIRE)!=0;
        SocBrightness b={SOC_BL_MAGIC,level,target,socSlider(level),
                         unsigned(choice.automatic && kind!=SocManual),unsigned(blank),
                         choice.preferred,__atomic_load_n(&soc_saved_dbv,__ATOMIC_ACQUIRE),
                         wakes,restores,writes,error,unsigned(enabled)};
        setProperty("SocratesBrightness",&b,sizeof b);
        unsigned detail[]={lastRaw,manualCount,unsigned(choice.anchor),unsigned(choice.holding),resumed};
        setProperty("SocManualBrightness",detail,sizeof detail);
        unsigned filter[]={ambient.fast,ambient.slow,unsigned(ambient.pending),transitions,
                           unsigned(now<choice.allowAls?choice.allowAls-now:0)};
        setProperty("SocAmbientFilter",filter,sizeof filter);
        setProperty("SocDualLight",dual,sizeof dual);
        unsigned boot[]={unsigned(bootRestored),unsigned(bootAutoOff),unsigned(userChanged),b.saved,earlyReplays,bootSource};
        setProperty("SocBootBrightness",boot,sizeof boot);
        reportRequests();
        reportBridge();
        if (!blank && writes) publish(level);
    }
    void save() {
        // One override policy here. Do not also bias the ALS controller or
        // start its separate five-minute manual timer.
        if(choice.preferred)
            __atomic_store_n(&soc_user_dbv,choice.preferred|(enabled?0u:SocOff),__ATOMIC_RELEASE);
    }
    void restore(unsigned v,uint64_t now) {
        kind=SocRestore; target=v; retries=0;
        repeatAt=now+300; repeats=2;
        epoch=__atomic_load_n(&gUiEpoch,__ATOMIC_ACQUIRE);
    }
    void service(uint64_t now) {
        unsigned gen=__atomic_load_n(&gUiEpoch,__ATOMIC_ACQUIRE);
        const unsigned command=__atomic_exchange_n(&modeReq,0u,__ATOMIC_ACQ_REL);
        if(command) reportBridge();
        // Backboard can replay the saved off preference before SpringBoard.
        // A startup default of "on" must not erase an explicit off preference.
        if(!desktop && command==1) {
            bootAutoOff=true;
            enabled=false;
            save();
            report(true);
        }
        if(command && desktop) bootAutoOff=false;
        if(command && desktop && (command==2)!=enabled) {
            cancelNarrow();
            firstRise.cancel();
            enabled=(command==2);
            ambient.reset();
            __atomic_store_n(&gLuxPending,0ull,__ATOMIC_RELEASE);
            if(kind==SocAuto) {kind=0;target=0;retries=0;}
            // Freeze the applied level, including in the middle of a ramp.
            if(!choice.candidate) {
                choice.automatic=false;
                choice.stable=choice.preferred=level;
                choice.holding=false; choice.anchor=-1;
                choice.allowAls=now;
            }
            save(); report(true);
        }
        if (__atomic_load_n(&gDisplayBlanked,__ATOMIC_ACQUIRE)) {
            if(lastWake!=gen) {
                firstRise.cancel();
                lastWake=gen; cancelNarrow(); ambient.reset();
                choice.commit(now);
                choice.blank(); save();
                target=0; repeats=0; kind=0;
                report(true);
            }
            return;
        }
        if(!displayLive()) {request->setTimeoutMS(100);return;}
        // Only accept one restore per boot. A later backboardd restart must not
        // overwrite a live manual adjustment or an ALS transition.
        unsigned saved=__atomic_load_n(&soc_saved_dbv,__ATOMIC_ACQUIRE);
        const unsigned cached=__atomic_exchange_n(&restoreRequest,0u,__ATOMIC_ACQ_REL);
        if(!saved && !bootRestored && !userChanged && cached>=SocMinVisible && cached<=2047) {
            saved=cached;
            bootSource=2;
            __atomic_store_n(&soc_saved_dbv,saved,__ATOMIC_RELEASE);
        }
        if(saved && !bootSource) bootSource=1;
        if(saved && !bootRestored) {
            bootRestored=true;
            if(!userChanged) {
                choice.candidate=0;
                if(bootSource==1) enabled=!bootAutoOff && !__atomic_load_n(&soc_saved_off,__ATOMIC_ACQUIRE);
                choice=SocChoice{}; ambient.reset(); firstRise.cancel(); choice.saved(saved,now);
                if(enabled && bootSource==2) {choice.holding=false; choice.allowAls=now+3000;}
                save(); restore(saved,now);
            }
        }
        if(lastWake!=gen) {
            firstRise.cancel();
            lastWake=gen; cancelNarrow(); ++wakes; ambient.reset();
            choice.commit(now);
            const unsigned goal=choice.wake(now,level);
            save(); restore(goal,now);
        }
        if(!desktop && __atomic_load_n(&socrates_springboard_ready,__ATOMIC_ACQUIRE)) {
            desktop=now;
            if(choice.preferred && !choice.candidate) restore(choice.preferred,now);
        }
        const uint64_t m=__atomic_exchange_n(&gRequest,0ull,__ATOMIC_ACQUIRE);
        bool fresh=(m>>63) && unsigned((m>>16)&0xffffffffu)==gen;
        bool nits=!fresh || (m&(1ull<<62));
        unsigned input=fresh?unsigned(m&0xffffu):0;
        if(fresh) {
            ++requestCount;
            if(input>peakRaw) peakRaw=input;
        }
        const bool initial=!desktop || now-desktop<1500;
        if(initial || now<choice.guardUntil || repeats) cancelNarrow();
        else if(fresh || narrowNits) {
            fresh=pairNarrow(fresh,unsigned((m>>48)&0xfffu),gen,now,nits,input);
            if(!fresh) input=0;
        }
        if (fresh || (firstRise.raw && !narrowNits)) {
            if(!nits || initial || now<choice.guardUntil || !writes || target || repeats) {
                firstRise.cancel();
            } else if(!firstRise.settled) {
                input=firstRise.filter(input,level,now);
                if(firstRise.raw) request->setTimeoutMS(unsigned(firstRise.deadline-now));
                if(!input) reportRequests();
            }
            const unsigned v=nits?socManual(input):input;
            // Do not let a blanking fade or stale wake value replace a saved user choice.
            if (choice.allow(v,now)) {
                if(!initial || !saved) {
                    if(!initial) {firstRise.settled=true; userChanged=true;}
                    repeats=0;
                    kind=SocManual; epoch=gen; target=v; retries=0;
                    ramp.beginManual(level,v); lastStep=now;
                    __atomic_store_n(&gLuxPending,0ull,__ATOMIC_RELEASE);
                    lastRaw=input; ++manualCount; ambient.reset();
                    choice.manual(v,now,controlLux(),!initial || v==2047);
                    save();
                } else {
                    ++earlyReplays;
                    reportRequests();
                }
            }
        }
        if(choice.commit(now)) {save();report(true);}
        if(repeats && now>=repeatAt && !target) {
            --repeats; repeatAt=now+600;
            target=choice.stable?choice.stable:level; kind=SocRestore; retries=0; epoch=gen;
        }
        // Consume raw sensor data even in manual hold. Never replay a queued
        // pre-hold target or use the old single-sample path after handoff.
        if(enabled && desktop && now>=desktop+1500 && !choice.candidate && !repeats) {
            const int32_t sampleLux=controlLux();
            if(choice.holding && choice.anchor<0 && sampleLux>=0) choice.anchor=sampleLux;
            ambient.sample(sampleLux,choice.anchor,choice.holding,now);
            if(now>=desktop+4500 && !target && !narrowNits && !firstRise.raw && choice.autoReady(now) &&
               ambient.eligible(choice.anchor,choice.holding,now)) {
                pairedNits=0;
                const unsigned goal=ambient.goal();
                const unsigned distance=goal>level?goal-level:level-goal;
                const bool handoff=choice.holding;
                if(handoff) ++resumed;
                choice.holding=false; choice.anchor=int32_t(ambient.fast);
                ambient.pending=0;
                // Screen-level hysteresis is independent of lux hysteresis.
                if(!writes || (distance>=12 && distance*100>=level*8) ||
                   (goal!=level && (goal==SocMinVisible || goal==2047))) {
                    epoch=gen; kind=SocAuto; target=goal; retries=0;
                    ramp.begin(level,goal); lastStep=now; ++transitions;
                } else {
                    choice.acceptAuto(level); report(true);
                }
            }
        }
        if(!target || panel.failed) return;
        if (epoch!=__atomic_load_n(&gUiEpoch,__ATOMIC_ACQUIRE)) {target=0;return;}
        if (__atomic_load_n(&gDisplayBlanked,__ATOMIC_ACQUIRE) ||
            __atomic_load_n(&native_legacy_panel_off,__ATOMIC_ACQUIRE)) {
            request->setTimeoutMS(50);return;
        }
        if((kind==SocAuto || (kind==SocManual && ramp.active)) && __atomic_load_n(&gRequest,__ATOMIC_ACQUIRE)) {
            request->setTimeoutMS(1);return;
        }
        // A busy DSI host can miss a 16 ms tick. Catch up by at most one step so
        // perceptual transitions never jump across visible brightness stairs.
        const bool ramping=(kind==SocAuto) || (kind==SocManual && ramp.active);
        SocRamp trial=ramp;
        if(ramping && now>=lastStep+32 && trial.pos+1<trial.steps) {
            trial.advance();
        }
        const unsigned next=ramping?trial.next():target;
        const bool skip=ramping && next==level && writes;
        DsiWriter io;
        const int rc=skip?0:panel.send(io,next);
        native_backlight_stats[9]=rc;
        if(rc) {
            error=unsigned(rc);
            if((rc==1 || rc==-2 || rc==-3) && retries++<180) {request->setTimeoutMS(3);return;}
            bump(5);target=0;kind=0;ramp.active=false;report(true);return;
        }
        error=0; retries=0; level=next;
        if(!firstRise.settled && level>peakApplied) peakApplied=level;
        native_backlight_stats[2]=(int32_t)next;
        if(!skip) {++writes; bump(15);}
        if(kind==SocRestore) ++restores;
        bool again=false;
        if(ramping) {
            if(kind==SocAuto) {
                if(!skip) ++appliedAls;
                choice.acceptAuto(level);
            }
            ramp=trial; lastStep=now; again=ramp.advance();
        }
        if(!again) {
            target=0;
            if(!repeats) kind=0;
        }
        report(!again && (repeats || !choice.candidate));
        if(again) request->setTimeoutMS(8);
    }
    static void requestFired(OSObject *owner,IOTimerEventSource *) {
        static_cast<ShengBacklight *>(owner)->service(sheng_als_now_ms());
    }
