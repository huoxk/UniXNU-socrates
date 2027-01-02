// Fuxi a2ae5f28 worker pattern, single fixed request. Only the outer ADSP
// event loop owns the mailbox. Never send inside a nested MPSS waitUntil().
extern "C" volatile uint32_t socDdrRequest;
static void serviceDdrRequest(){
    unsigned st=__atomic_load_n(&socDdrRequest,__ATOMIC_ACQUIRE);
    if(st==1){
        if(!__atomic_compare_exchange_n(&socDdrRequest,&st,2u,false,__ATOMIC_ACQ_REL,__ATOMIC_RELAXED))return;
        const bool available=gMpss && gMpss->phase==SocratesMpssOnline &&
            (!gMpssIpaEnable || socrates_mpss_ipa_stats[0]==2) &&
            gQmp.state==QcomQmpOpen;
        const unsigned next=available && qcom_qmp_send(&gQmp,"{class: ddr, action: freqsync}")==QcomQmpSending ? 3u:5u;
        st=2;
        __atomic_compare_exchange_n(&socDdrRequest,&st,next,false,__ATOMIC_RELEASE,__ATOMIC_RELAXED);
    } else if(st==3){
        int result=qcom_qmp_step(&gQmp);
        if(result==QcomQmpSending)return;
        __atomic_compare_exchange_n(&socDdrRequest,&st,result==QcomQmpOpen?4u:6u,false,__ATOMIC_RELEASE,__ATOMIC_RELAXED);
    }
}
