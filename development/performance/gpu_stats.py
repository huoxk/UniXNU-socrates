p=once(p,'volatile uint32_t native_gpu_dcvs[15];','''volatile uint32_t native_gpu_dcvs[15];
volatile uint32_t socPerfGpu[16];''')
p=once(p,'    thread_call_enter_delayed(call, due > sample ? due : sample);','''    __atomic_fetch_add(&socPerfGpu[0],1u,__ATOMIC_RELAXED);
    thread_call_enter_delayed(call, due > sample ? due : sample);''')
p=once(p,'    socWakeGovernor(now);\n}', '''    __atomic_fetch_add(&socPerfGpu[1],1u,__ATOMIC_RELAXED);
    socWakeGovernor(now);
}''')
p=once(p,'        const unsigned floorMHz = t <', '''        if (!loadWindow.ns) {
            __atomic_fetch_add(&socPerfGpu[2],1u,__ATOMIC_RELAXED);
            __atomic_store_n(&socPerfGpu[3],demandLevel,__ATOMIC_RELAXED);
            __atomic_store_n(&socPerfGpu[4],loadWindow.busy_pm,__ATOMIC_RELAXED);
        }
        const unsigned floorMHz = t <''')
p=once(p,'            const bool voted = gpuVote(want);','''            const bool voted = gpuVote(want);
            if (reason==1u && want>cur && dec.display_boosted)
                __atomic_fetch_add(&socPerfGpu[voted ? 5 : 6],1u,__ATOMIC_RELAXED);''')
p=once(p,'    __atomic_store_n(&socDeadlineCall, thread_call_allocate(socDeadline, nullptr), __ATOMIC_RELEASE);','''    __atomic_store_n(&socDeadlineCall, thread_call_allocate(socDeadline, nullptr), __ATOMIC_RELEASE);
    __atomic_store_n(&socPerfGpu[7],__atomic_load_n(&socDeadlineCall,__ATOMIC_ACQUIRE) ? 1u : 0u,__ATOMIC_RELAXED);''')
# Permit rendering clients to arm deadlines while preserving the policy's thermal, power and screen gates.
