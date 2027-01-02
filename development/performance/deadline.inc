static inline uint64_t socFrameDue(uint64_t now,uint64_t last,uint64_t period,uint64_t margin,uint64_t wanted=0) {
    if(!last || last>now || now-last>3*period)return now+period-margin;
    uint64_t refresh=(now-last)/period+1u;
    if(wanted>now && wanted-now<period*8u) {
        const uint64_t w=(wanted-last+period/2u)/period;
        if(w>refresh) refresh=w;
    }
    return last+refresh*period-margin;
}
static inline bool socTeFresh(uint64_t now,uint64_t stamp,uint64_t period) {
    return stamp && stamp<=now && now-stamp<=3*period;
}
extern "C" uint64_t socGpuTeCache;
extern "C" uint64_t sheng_dpu_vblank_last_abs(void) __attribute__((weak_import));
static thread_call_t socDeadlineCall;
extern "C" volatile uint64_t native_legacy_fence_wait[2];
static uint64_t socDue, socBoostEnd, socDeadlineFrame;
static unsigned socBoostMHz;
extern "C" void soc_gpu_wait_end(void) {
    __atomic_store_n(&native_legacy_fence_wait[0],0ull,__ATOMIC_RELEASE);
    if (__atomic_exchange_n(&socDue,0ull,__ATOMIC_ACQ_REL))
        __atomic_fetch_add(&socPerfGpu[13],1u,__ATOMIC_RELAXED);
}
static void socDeadline(thread_call_param_t, thread_call_param_t) {
    const uint64_t frame=__atomic_load_n(&socDeadlineFrame,__ATOMIC_ACQUIRE);
    uint64_t due = __atomic_load_n(&socDue, __ATOMIC_ACQUIRE);
    const uint64_t now = mach_absolute_time();
    if (!due || now < due || !__atomic_compare_exchange_n(&socDue, &due, 0ull, false,
            __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) return;
    if (!frame || __atomic_load_n(&native_legacy_fence_wait[0],__ATOMIC_ACQUIRE)!=frame) return;
    uint64_t hold = 0;
    nanoseconds_to_absolutetime(50000000ull, &hold);
    const unsigned level = native_gpu_dcvs[1];
    __atomic_store_n(&socBoostMHz, 2u * kGpuMHz[level <= kGpuTop ? level : kGpuTop], __ATOMIC_RELEASE);
    __atomic_store_n(&socBoostEnd, now + hold, __ATOMIC_RELEASE);
    socWakeGovernor(now);
}
extern "C" void sheng_gpu_note_display_wait(void) {
    const uint64_t now = mach_absolute_time();
    __atomic_store_n(&gDcvsLastDisplayWait, now, __ATOMIC_RELAXED);
    socWakeGovernor(now);
    thread_call_t call = __atomic_load_n(&socDeadlineCall, __ATOMIC_ACQUIRE);
    if (!call) {__atomic_fetch_add(&socPerfGpu[8],1u,__ATOMIC_RELAXED);return;}
    if (!__atomic_load_n(&gDcvsDisplayWake,__ATOMIC_RELAXED)) {
        __atomic_fetch_add(&socPerfGpu[9],1u,__ATOMIC_RELAXED);return;
    }
    uint64_t period = 0, margin = 0;
    nanoseconds_to_absolutetime(8333333ull, &period);
    nanoseconds_to_absolutetime(3000000ull, &margin);
    if (!period || margin>=period) return;
    const uint64_t frame=__atomic_load_n(&native_legacy_fence_wait[0],__ATOMIC_ACQUIRE);
    if(!frame)return;
    uint64_t last = &sheng_dpu_vblank_last_abs ? sheng_dpu_vblank_last_abs() : 0;
    const bool idle = !last;
    if (idle) last=__atomic_load_n(&socGpuTeCache,__ATOMIC_ACQUIRE);
    const uint64_t sample=mach_absolute_time();
    const bool fresh=socTeFresh(sample,last,period);
    if (idle && fresh) __atomic_fetch_add(&socPerfGpu[15],1u,__ATOMIC_RELAXED);
    __atomic_fetch_add(&socPerfGpu[fresh?12:(!last?10:11)],1u,__ATOMIC_RELAXED);
    // When the panel IRQ was idle, budget a full refresh from the first wait.
    const uint64_t due = socFrameDue(sample,last,period,margin,native_legacy_fence_wait[1]);
    __atomic_store_n(&socDeadlineFrame,frame,__ATOMIC_RELEASE);
    if (due<=sample) __atomic_fetch_add(&socPerfGpu[14],1u,__ATOMIC_RELAXED);
    __atomic_store_n(&socDue, due, __ATOMIC_RELEASE);
    thread_call_enter_delayed(call, due > sample ? due : sample);
}
