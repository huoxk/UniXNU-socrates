#include <cassert>
#include "policy-test.h"
int main(){
    ShengGpuDevfreq d{};
    assert(sheng_gpu_devfreq_update(&d,3,49000000,49000000)==3);
    assert(sheng_gpu_devfreq_update(&d,3,1000000,0)==8);
    assert(sheng_gpu_devfreq_update(&d,4,50000000,22500000)==4);
    assert(sheng_gpu_devfreq_update(&d,8,50000000,0)==1);
    auto cfg=sheng_gpu_dcvs_make_config(1,1,80,true,95,5);
    ShengGpuDcvsInput i{}; i.cur=2; i.active=i.busy_active=true; i.span_active=1;
    ShengGpuDcvsState state{};
    auto vote=[&](unsigned mhz){ return sheng_gpu_dcvs_decide(&cfg,&i,&state,2,mhz); };
    assert(vote(0).want==2);
    assert(vote(590).want==7 && vote(590).display_boosted);
    cfg.max_level=4;
    assert(vote(1000).want==4);
    cfg.display_wake=false;
    assert(vote(1000).want==2);
    cfg.display_wake=true;
    i.gpu_mc=96000;
    assert(vote(1000).want==1 && state.cooling);
    i.gpu_mc=92000;
    assert(vote(1000).want==1);
    i.gpu_mc=60000;
    i.active=i.busy_active=false; i.span_active=0; i.quiet_ns=100000000;
    assert(vote(0).rested && vote(0).want==1 && !vote(1000).rested && vote(1000).want==4);
}
