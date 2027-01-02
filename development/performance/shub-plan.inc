// DDRInfoDxe SMEM 603, GetSHUBFreqTable. Only inspect known table
// layouts, never follow any embedded physical addresses.
extern "C" volatile uint32_t socShubPlan[13];
static bool readShubTable(const volatile uint8_t *p,unsigned size,unsigned off,unsigned *out){
    if(off>size || size-off<68)return false;
    const unsigned count=p[off];
    if(!count || count>8)return false;
    unsigned tmp[8]={},mask=0,last=0;
    for(unsigned i=0;i<count;i++){
        const volatile uint8_t *row=p+off+4+8*i;
        if(row[0]>1)return false;
        const unsigned f=unsigned(row[4])|(unsigned(row[5])<<8)|(unsigned(row[6])<<16)|(unsigned(row[7])<<24);
        if(!row[0])continue;
        if(i==0 && !f)continue; // SMEM 603 level 0 is enabled with 0 kHz (XO/off) on socrates.
        if(f<10000 || f>3000000 || f<=last)return false;
        tmp[i]=last=f;
        mask|=1u<<i;
    }
    if(!mask || (mask&(mask-1))==0)return false;
    out[2]=off;out[3]=count;out[4]=mask;
    for(unsigned i=0;i<8;i++)out[5+i]=tmp[i];
    return true;
}
static void loadShubPlan(){
    QcomSmemPartition global;
    uint32_t at=0,bytes=0,plan[13]={};
    unsigned status=1;
    if(!qcom_smem_partition(&gSmem,QCOM_SMEM_HOST_GLOBAL,QCOM_SMEM_HOST_GLOBAL,&global) &&
       !qcom_smem_find(&gSmem,&global,603,&at,&bytes)){
        status=2;plan[1]=bytes;
        if(at<kSmemSize && bytes<=kSmemSize-at && bytes<=4096){
            const volatile uint8_t *p=gSmemW.va+at;
            status=(readShubTable(p,bytes,0x1a8,plan)||readShubTable(p,bytes,0x1f8,plan))?4:3;
        }
    }
    for(unsigned i=1;i<13;i++)__atomic_store_n(&socShubPlan[i],plan[i],__ATOMIC_RELAXED);
    __atomic_store_n(&socShubPlan[0],status,__ATOMIC_RELEASE);
}
