# Socrates graphics ABI. Load window from UniXNU/UniXNU-fuxi a2ae5f2.
assert 'vsync=120' in args.split() and 'vsync-fixed=1' in args.split()
h=(kits/'GpuDcvsPolicy.h').read_text()
h=once(h,'!active_gpu_render && thermal_level == 0u &&','thermal_level == 0u &&')
h=h.replace('1=desktop-only (!active_gpu_render)','1=interactive including active render').replace('ShengGpuDcvsConfig cfg = *base;', '(void)active_gpu_render; ShengGpuDcvsConfig cfg = *base;',1)
a=h.index('    const bool display_bound =',h.index('sheng_gpu_dcvs_decide('))
b=h.index('    if (out.want > top) {',a)
h=h[:a]+"""
    out.want = level;
    out.reason = level > in->cur ? 2u : 3u;
    if (!in->span_active && in->quiet_ns >= cfg->idle_ns) {
        out.want = cfg->floor;
        out.reason = 4u;
        out.rested = true;
    } else if (in->busy_active && out.want < cfg->active_floor) {
        out.want = cfg->active_floor;
        out.reason = 7u;
    }
    if (cfg->allow_boost && !out.rested) {
        unsigned floorMHz = in->wake_active || in->touch_active ? 578u : 0u;
        if (cfg->display_wake && boostMHz > floorMHz) floorMHz = boostMHz;
        if (floorMHz && out.want < sheng_gpu_level_for(floorMHz)) {
            out.want = sheng_gpu_level_for(floorMHz);
            out.display_boosted = cfg->display_wake && boostMHz >= floorMHz && in->cur < top;
            out.reason = out.display_boosted ? 1u : (in->touch_active ? 5u : 6u);
        }
    }
"""+h[b:]
h=once(h,'ShengGpuDcvsState *st)\n{','ShengGpuDcvsState *st, unsigned level, unsigned boostMHz)\n{')
h=once(h,'static inline ShengGpuDcvsDecision sheng_gpu_dcvs_decide(', (OUT/'devfreq.inc').read_text()+'\nstatic inline ShengGpuDcvsDecision sheng_gpu_dcvs_decide(')
(K/'GpuDcvsPolicy.h').write_text(h)
(OUT/'policy-test.h').write_text(h)
p=(kits/'GpuPowerProbe.cpp').read_text()
a=p.index('extern "C" void sheng_gpu_note_display_wait(void) {')
b=p.index('    uint64_t empty =',a)
p=p[:a]+'static void socWakeGovernor(uint64_t now) {\n'+p[b:]
p=once(p,'bool waitForGpuDemand(', (OUT/'deadline.inc').read_text()+'\nbool waitForGpuDemand(')
p=p.replace('gDcvsDisplayWake = cfg.display_wake;', '__atomic_store_n(&gDcvsDisplayWake,cfg.display_wake,__ATOMIC_RELAXED);').replace('!eligible || !gDcvsDisplayWake','!eligible || !__atomic_load_n(&gDcvsDisplayWake,__ATOMIC_RELAXED)')
p=once(p,'ShengGpuDcvsState dcvsState = {};','''ShengGpuDcvsState dcvsState = {};
    ShengGpuDevfreq loadWindow = {};
    unsigned demandLevel = cur;
    __atomic_store_n(&socDeadlineCall, thread_call_allocate(socDeadline, nullptr), __ATOMIC_RELEASE);''')
p=once(p,'sheng_gpu_sleep_quiesce();\n                cur','''soc_gpu_wait_end();
                __atomic_store_n(&socBoostEnd,0ull,__ATOMIC_RELEASE);
                loadWindow = {};
                demandLevel = 1;
                sheng_gpu_sleep_quiesce();
                cur''')
p=once(p,'const ShengGpuDcvsDecision dec = sheng_gpu_dcvs_decide(&cfg, &dcvsIn, &dcvsState);','''if (loadWindow.ns + ns >= SHENG_GPU_POLL_NS)
            demandLevel = sheng_gpu_devfreq_update(&loadWindow,cur,ns,busyNs);
        else
            (void)sheng_gpu_devfreq_update(&loadWindow,cur,ns,busyNs);
        const unsigned floorMHz = t < __atomic_load_n(&socBoostEnd,__ATOMIC_ACQUIRE) ?
            __atomic_load_n(&socBoostMHz,__ATOMIC_ACQUIRE) : 0u;
        const ShengGpuDcvsDecision dec = sheng_gpu_dcvs_decide(&cfg,&dcvsIn,&dcvsState,demandLevel,floorMHz);''')
exec((OUT/'gpu_stats.py').read_text(),globals())
(K/'GpuPowerProbe.cpp').write_text(p)
dirs=['drivers/Adreno740','kits/ArmSmmu4K','kits/AdrenoFirmware','kits/AdrenoPM4','kits/Sm8550Platform']
flags=tuple(x for d in dirs for x in ('-I',str(TREE/d)))
compile_cpp(K/'GpuPowerProbe.cpp',K/'GpuPowerProbe.o',extra=flags+('-iquote',str(kits)))
gop=TREE/'drivers/GopFramebuffer'
s=(gop/'NativeLegacyDisplay.cpp').read_text()
s=once(s,'extern "C" void sheng_gpu_note_display_wait','extern "C" void soc_gpu_wait_end(void);\nextern "C" void sheng_gpu_note_display_wait')
s=once(s,'void disarmFenceWatch() {','void disarmFenceWatch() {\n        soc_gpu_wait_end();')
s=once(s,'*outE1={};fenceFor=nullptr;', '*outE1={};soc_gpu_wait_end();fenceFor=nullptr;')
s=once(s,'extern "C" void soc_gpu_wait_end(void);','extern "C" { volatile uint64_t native_legacy_fence_wait[2]; void soc_gpu_wait_end(void); }')
hook='if(&sheng_gpu_note_display_wait)sheng_gpu_note_display_wait();'
assert s.count(hook)==2
s=s.replace(hook,'fenceWaitStarted(request);')
req=json.loads((OUT/'upstream/abi.json').read_text())
local=json.loads((TREE/'scripts/legacy-display-24A446-d94ap.json').read_text())['request']
offset=req.pop('swap_info_a')
assert local==req and 0<offset<req['masks']-8 and offset%8==0
hook_body=(OUT/'upstream/fence.inc').read_text().replace('static uint64_t serial;',f'static uint64_t serial; constexpr unsigned kRequestSwapInfoA={offset};')
s=once(s,'    void disarmFenceWatch() {',hook_body+'    void disarmFenceWatch() {')
(K/'NativeLegacyDisplay.cpp').write_text(s)
cmd=json.loads((TREE/'build/native-legacy-display/compile-command.json').read_text())
cmd[2]=str(K/'NativeLegacyDisplay.cpp')
cmd[cmd.index('-o')+1]=str(K/'NativeLegacyDisplay.o')
cmd.extend(['-iquote',str(gop)])
run(cmd,cwd=ns['r']['directory'])
run(['llvm-objcopy','--remove-section=__DATA,__mod_init_func','--globalize-symbol=__GLOBAL__sub_I_NativeLegacyDisplay.cpp',K/'NativeLegacyDisplay.o',K/'NativeLegacyDisplay.late.o'])
parts.extend(['GpuPowerProbe.o','NativeLegacyDisplay.late.o'])
print('PASS performance objects')
