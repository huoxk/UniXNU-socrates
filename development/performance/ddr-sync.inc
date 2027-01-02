// One request at most every three active samples. A mailbox ACK indicates
// consumption only. Never clear, reset or reopen the shared mailbox.
static void syncDdr(Snapshot &s,bool permit){
    unsigned st=__atomic_load_n(&socDdrRequest,__ATOMIC_ACQUIRE);
    if(st>=1 && st<=3 && (s.samples-s.last>=2 || !permit)){
        unsigned expected=st;
        if(__atomic_compare_exchange_n(&socDdrRequest,&expected,7u,false,__ATOMIC_ACQ_REL,__ATOMIC_RELAXED))st=7;
        else st=expected;
    }
    if(st==4 || st==5){
        if(st==4)++s.acks;
        else ++s.busy;
        __atomic_store_n(&socDdrRequest,0u,__ATOMIC_RELEASE);
    }
    s.syncState=st;
    if(!st && permit && !s.ddrError && s.count && s.samples>=20 &&
       s.samples-s.last>=3 && s.samples<235 && s.attempts<64){
        ++s.attempts;
        s.last=s.samples;
        s.syncState=1;
        __atomic_store_n(&socDdrRequest,1u,__ATOMIC_RELEASE);
        soc_aux_wake();
    }
}
