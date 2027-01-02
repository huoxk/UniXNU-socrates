from pathlib import Path
import tempfile,subprocess,struct
from perf_decode import vblank,show_vblank
r=struct.pack('<14I',1,44,2,0,1,1,4,100,99,8333,0,0,1,0)
assert not vblank(r,42) and '8333us' in show_vblank(vblank(r,44))
src=Path('vblank.py').read_text()
OUT=Path.cwd()
code="#include <cassert>\n#include <cstdint>\nstruct StandbyState"
# Compile the actual generated handler against a fake register bank.
import os
kits=Path(os.environ["TREE"])/"kits/sheng"
def once(s,a,b):
 assert s.count(a)==1,a
 return s.replace(a,b)
exec(src.split("(K/'ShengDisplayStandby.cpp').write_text")[0])
handler=core+s[s.index('constexpr uint32_t kTeEn'):s.index('void restoreDsiVideoRegs(')]
fixture=code.split("struct StandbyState")[0]+"""
struct StandbyState {
 struct {uintptr_t va=4;} mdss,mdp;
 bool clocksGated=false,vblankEnabled=true;
 uint32_t vblankWanted=1,vblankSuspended=0,vblankFaulted=0,extVblankWanted=0,vblankSpurious=0,extVblankCount=0,extUnderrunCount=0;
 uint64_t lastVblankAbs=0,lastExtVblankAbs=0,vblankIrqs=0;
 void (*vblankCb)(void*)=nullptr;
 void (*extVblankCb)(uint64_t,uint64_t,void*)=nullptr;
 void *vblankCtx=nullptr,*extVblankCtx=nullptr;
};
uint64_t now=10000000;
uint64_t mach_absolute_time(){return now;}
uint64_t mach_continuous_time(){return now;}
void absolutetime_to_nanoseconds(uint64_t t,uint64_t* v){*v=t;}
uint64_t socGpuTeCache; uint32_t socVb40[12],regs[0x36000/4];
uint32_t rd32(uintptr_t va,unsigned off){return va==8?1:regs[off/4];}
void wr32(uintptr_t,unsigned off,uint32_t v){
 if(off==0x35808)regs[0x35804/4]&=~v;
 regs[off/4]=v;
}
"""+'\n'.join(line for line in (kits/'ShengDisplayStandby.h').read_text().splitlines() if line.startswith(('#define SHENG_DISP_MDP_', '#define SHENG_DISP_MDSS_')))+'\n'+handler+"""
int main(){
 StandbyState st{}; st.mdss.va=8;
 regs[kTeEn/4]=0xa1; vblankApplyHw(&st,true);assert(regs[kTeEn/4]==0xa5);
 auto tick=[&](uint64_t d){now+=d;regs[kTeStatus/4]=4;mdssVblankIrq(&st);assert(regs[kTeStatus/4]==0);};
 tick(8333333);
 for(int i=0;i<400;i++){tick(100);tick(8333233);}
 assert(st.vblankIrqs==401 && !st.vblankFaulted && socVb40[7]==8333);
 mdssVblankIrq(&st);assert(st.vblankIrqs==401);
 vblankApplyHw(&st,false);assert(st.lastVblankAbs==0 && socGpuTeCache==now);
 assert(regs[kTeEn/4]==0xa1); vblankSuspend(&st);assert(!socGpuTeCache && st.vblankSuspended);
 socGpuTeCache=now;
 vblankResume(&st);assert(!socGpuTeCache && !st.vblankSuspended);
 tick(100);
 for(int i=0;i<256;i++)tick(100);
 assert(!socGpuTeCache && st.vblankFaulted && socVb40[9]==2 && !(regs[kTeEn/4]&4));
}
"""
with tempfile.TemporaryDirectory() as td:
 subprocess.run(['xcrun','clang++','-std=c++17','-xc++','-','-o',td+'/test'],input=fixture.encode(),check=True)
 subprocess.run([td+'/test'],check=True)
print('PASS handler: 120 Hz, duplicate suppression, rearm and storm shutdown')

# Exercise the real GPU selection and deadline accounting path.
deadline=Path('deadline.inc').read_text()
gpu="""
#include <cassert>
#include <cstdint>
uint64_t socGpuTeCacheStub=0, active, sampled, gDcvsLastDisplayWait, scheduled;
using thread_call_param_t=void*;
unsigned kGpuMHz[]={100},kGpuTop=0,native_gpu_dcvs[2];
uint32_t socPerfGpu[16],gDcvsDisplayWake=1;
using thread_call_t=void*;
uint64_t mach_absolute_time(){return sampled;}
void nanoseconds_to_absolutetime(uint64_t n,uint64_t *out){*out=n;}
void socWakeGovernor(uint64_t){}
void thread_call_enter_delayed(thread_call_t,uint64_t t){scheduled=t;}
"""+deadline.replace('__attribute__((weak_import))','')+"""
volatile uint64_t native_legacy_fence_wait[2]={1,0};
uint64_t socGpuTeCache;
uint64_t sheng_dpu_vblank_last_abs(){return active;}
int main(){
 sampled=100000000;
 socDeadlineCall=&active;
 sheng_gpu_note_display_wait();
 assert(scheduled==105333333 && socPerfGpu[10]==1);
 socGpuTeCache=sampled-2000000;
 sheng_gpu_note_display_wait();
 assert(scheduled==103333333 && socPerfGpu[12]==1 && socPerfGpu[15]==1);
 active=sampled-6000000;
 sheng_gpu_note_display_wait();
 assert(scheduled==sampled && socPerfGpu[14]==1 && socPerfGpu[12]==2 && socPerfGpu[15]==1);
 active=0;
 socGpuTeCache=sampled-25000000;
 sheng_gpu_note_display_wait();
 assert(scheduled==105333333 && socPerfGpu[11]==1 && socPerfGpu[15]==1);
 active=sampled-1000000;
 native_legacy_fence_wait[1]=active+3*8333333;
 sheng_gpu_note_display_wait();
 assert(scheduled==active+3*8333333-3000000);
 sampled=scheduled;
 native_legacy_fence_wait[0]=2;
 socDeadline(nullptr,nullptr);assert(!socBoostEnd);
 sheng_gpu_note_display_wait();sampled=scheduled;
 socDeadline(nullptr,nullptr);assert(socBoostEnd==sampled+50000000);
 soc_gpu_wait_end();assert(!native_legacy_fence_wait[0]);
}
"""
with tempfile.TemporaryDirectory() as td:
 subprocess.run(['xcrun','clang++','-std=c++17','-Wno-pointer-bool-conversion','-xc++','-','-o',td+'/test'],input=gpu.encode(),check=True)
 subprocess.run([td+'/test'],check=True)
print('PASS GPU: direct TE priority, cache deadline, missing and expired fallback')
