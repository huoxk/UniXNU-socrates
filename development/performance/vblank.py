s=(kits/'ShengDisplayStandby.cpp').read_text()
s=once(s,'namespace {','extern "C" { volatile uint32_t socVb40[12]; uint64_t socGpuTeCache; }\nnamespace {')
s=once(s,'void mdssVblankIrq(void *ctx) {','''// SM8550 DPU 9, INTF1 TEAR RD_PTR (command-mode panel).

constexpr uint32_t kTeEn=0x35800u,kTeStatus=0x35804u,kTeBit=4u;
static uint32_t socTeFastRun;
static void socClearTeCache() {
    __atomic_store_n(&socGpuTeCache,0ull,__ATOMIC_RELEASE);
}
static void socTeMask(StandbyState *st,bool on) {
    __atomic_store_n(&socTeFastRun,0u,__ATOMIC_RELAXED);
    if(!socPanel.enabled) {
        socPanel.io.cookie=st;
        socPanel.io.rd_mdss=[](void *p,uint32_t off){return rd32(static_cast<StandbyState*>(p)->mdss.va,off);};
        socPanel.io.rd_mdp=[](void *p,uint32_t off){return rd32(static_cast<StandbyState*>(p)->mdp.va,off);};
        socPanel.io.wr_mdp=[](void *p,uint32_t off,uint32_t val){wr32(static_cast<StandbyState*>(p)->mdp.va,off,val);};
        socPanel.io.now_abs=[](void*) -> uint64_t {return mach_absolute_time();};
        socPanel.enabled=true;
    }
    vblank_apply_hw(&socPanel,on);
    socVb40[4]=rd32(st->mdp.va,kTeEn)&kTeBit;
}
void mdssVblankIrq(void *ctx) {''')
s=once(s,'    const uint32_t mdssSt = rd32(st->mdss.va, SHENG_DISP_MDSS_HW_INTR_STATUS);','''    __atomic_fetch_add(&socVb40[5],1u,__ATOMIC_RELAXED);
    const uint32_t mdssSt = rd32(st->mdss.va, SHENG_DISP_MDSS_HW_INTR_STATUS);''')
s=s.replace('__atomic_store_n(&st->vblankFaulted, 1u, __ATOMIC_RELEASE);','__atomic_store_n(&st->vblankFaulted, 1u, __ATOMIC_RELEASE); if(st->vblankEnabled)socTeMask(st,false); socClearTeCache(); socVb40[9]=1;')
a=s.index('    if (!intSusp && (mdpSt')
b=s.index('        __atomic_fetch_add(&st->vblankIrqs',a)
s=s[:a]+'''    if (!intSusp && st->vblankEnabled && (rd32(st->mdp.va,kTeStatus)&kTeBit)) {
        const uint64_t before=__atomic_load_n(&socPanel.irq_count,__ATOMIC_ACQUIRE);
        qcom_dpu9_cmd_vblank_isr(&socPanel);
        if(before==__atomic_load_n(&socPanel.irq_count,__ATOMIC_ACQUIRE))return;
        const uint64_t stamp=qcom_dpu9_cmd_vblank_last_abs(&socPanel);
        const uint64_t prev=__atomic_load_n(&st->lastVblankAbs,__ATOMIC_ACQUIRE);
        bool accept=true;
        if (prev && stamp>prev) {
            uint64_t span=0;
            absolutetime_to_nanoseconds(stamp-prev,&span);
            socVb40[7]=uint32_t(span/1000ull);
            if (span<4000000ull) {
                accept=false;
                handled=true;
                __atomic_fetch_add(&socVb40[8],1u,__ATOMIC_RELAXED);
                if (__atomic_add_fetch(&socTeFastRun,1u,__ATOMIC_RELAXED)>=256u) {
                    socTeMask(st,false);
                    __atomic_store_n(&st->vblankFaulted,1u,__ATOMIC_RELEASE);
                    socClearTeCache(); socVb40[9]=2;
                }
            }
        }
        if (accept) {
        __atomic_store_n(&socTeFastRun,0u,__ATOMIC_RELAXED);
        __atomic_fetch_add(&socVb40[6],1u,__ATOMIC_RELAXED);
        __atomic_store_n(&st->lastVblankAbs, stamp, __ATOMIC_RELEASE);
'''+s[b:]
s=once(s,'        if (cb) cb(cbCtx);','        if (cb) cb(cbCtx);\n        }')
a=s.index('    const uint32_t cur =',s.index('void vblankApplyHw('))
b=s.index('\n}',a)
s=s[:a]+'''    socVb40[3]=enable?1u:0u;
    socTeMask(st,enable);
    if(!enable) {
        const uint64_t last=__atomic_exchange_n(&st->lastVblankAbs,0ull,__ATOMIC_ACQ_REL);
        if(last) __atomic_store_n(&socGpuTeCache,last,__ATOMIC_RELEASE);
        if(__atomic_load_n(&st->vblankSuspended,__ATOMIC_ACQUIRE) ||
           __atomic_load_n(&st->vblankFaulted,__ATOMIC_ACQUIRE)) socClearTeCache();
    }'''+s[b:]
s=once(s,'        if (armcpu_spi_attach(SHENG_DISP_MDSS_GIC_INTID, false, mdssVblankIrq, st, nullptr, nullptr) == 0) {','''        if(vblankEn) socTeMask(st,false);
        const int rc=armcpu_spi_attach(SHENG_DISP_MDSS_GIC_INTID, false, mdssVblankIrq, st, nullptr, nullptr);
        socVb40[1]=uint32_t(rc);
        if (rc==0) {''')
s=once(s,'    if (!st || !st->vblankEnabled) return -1;', '''    socVb40[0]=st?uint32_t(st->audit.stage):0xffffffffu;
    if (!st || !st->vblankEnabled) return -1;
    socVb40[2]=1;''')


s=once(s,'    if ((mdssSt & SHENG_DISP_MDSS_INTR_MDP) == 0u) {','''    if ((mdssSt & SHENG_DISP_MDSS_INTR_MDP) == 0u) {
        __atomic_fetch_add(&socVb40[10],1u,__ATOMIC_RELAXED);''')
s=once(s,'    if (!handled && __atomic_fetch_add','    if (!handled) __atomic_fetch_add(&socVb40[11],1u,__ATOMIC_RELAXED);\n    if (!handled && __atomic_fetch_add')
for flag in ('1u','0u'):
    marker='    __atomic_store_n(&st->vblankSuspended, '+flag+', __ATOMIC_RELEASE);'
    s=once(s,marker,marker+'\n    socClearTeCache();')
# Keep the existing shared GIC owner, external DP, and board-specific TE programming.
q=(OUT/'upstream/QcomDpu9CmdVblank.c').read_text()
core=(OUT/'upstream/QcomDpu9CmdVblank.h').read_text()+'\n'
for begin,end in [('static inline uint32_t vb_rd_mdss','bool qcom_dpu9_cmd_te_compute'),('static void vblank_apply_hw','void qcom_dpu9_cmd_vblank_init'),('uint64_t qcom_dpu9_cmd_vblank_last_abs','void qcom_dpu9_cmd_vblank_set'),('void qcom_dpu9_cmd_vblank_isr','#if defined(KERNEL)')]:
    a=q.index(begin)
    core+=q[a:q.index(end,a)]
core+='static qcom_dpu9_cmd_vblank_t socPanel;\n'
s=core+s
(K/'ShengDisplayStandby.cpp').write_text(s)
compile_cpp(K/'ShengDisplayStandby.cpp',K/'ShengDisplayStandby.o',kits_flags)
sensor_objs.append('ShengDisplayStandby.o')
vb=K/'AppleARMBacklight.cpp'
b=once(vb.read_text(),'extern volatile uint32_t socPerfCpu[24]', 'extern volatile uint32_t socVb40[12];\nextern volatile uint32_t socPerfCpu[24]')
b=once(b,'self->setProperty("SocratesPerfDetail",(void*)detail,sizeof detail);','''self->setProperty("SocratesPerfDetail",(void*)detail,sizeof detail);
            uint32_t vb[14]={1u,seq};
            for(unsigned i=0;i<12;i++)vb[2+i]=__atomic_load_n(&socVb40[i],__ATOMIC_RELAXED);
            self->setProperty("SocratesVBlank",(void*)vb,sizeof vb);''')
vb.write_text(b)
