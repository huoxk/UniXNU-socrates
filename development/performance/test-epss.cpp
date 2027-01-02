#include "upstream/FuxiCpuDcvs.h"
#include "memlat.inc"
#include <cassert>
#include <cstdint>
struct Window{unsigned va;int voted;} gDomain[]={{0,0},{1,0},{2,19}};
struct Levels{bool hasBoost=true;unsigned boostIndex=20,count=1,index[1]={19},khz[1]={2956800},boostKHz=3187200;}gLevels[3];
uint32_t socEpss[32]={},bank[3][256]={};
unsigned reads=0;
uint32_t rd32(unsigned v,unsigned off){assert(v && v<3 && off%4==0 && off<1024);++reads;return bank[v][off/4];}
uint64_t now=1;
uint64_t mach_absolute_time(){return now;}
void absolutetime_to_nanoseconds(uint64_t d,uint64_t *n){*n=d;}
struct {int cpu_mc[3]={0,0,45000};}tsnap;
bool tsnapFresh=true,panelOff=false,ready[]={true,true,true},epInit=false;
uint64_t epStamp=0,epRun=0;
unsigned epA=0,epB=0,busy[3]={0,0,950},d1SumBusy=300;
constexpr unsigned kRegEnable=0,kRegFreqLut=0x100,kRegDcvsCtrl=0xb0,kRegPerfState=0x320,kRegDomainState=0x20,kXoKHz=19200,kIntrClrLmh=4;
constexpr int kThermalNone=-999;
void sample(){
#include "epss.inc"
}
void advance(uint32_t freq,uint32_t second){
 now+=8000000;
 bank[2][0x3c4/4]+=freq*8;
 bank[2][0x3c8/4]+=second*8;
 sample();
}
int main(){
 sample();assert(reads==1 && !epInit);
 bank[1][0]=bank[2][0]=1; bank[1][8]=121;bank[2][8]=154;
 bank[2][0x3c4/4]=0xffffff00u;bank[2][0x3c8/4]=0xffffff00u;
 bank[2][0x320/4]=20;
 bank[2][0x200/4+20]=0x43e8;
 sample();assert(epInit && socEpss[5]==1000);
 gDomain[2].voted=20;
 advance(2956800,2956800);assert(socEpss[17]==2956800 && !socEpss[24]);
 bank[2][0x30c/4]=4;
 advance(2956800,2956800);assert(socEpss[24]==1 && socEpss[27]==1 && socEpss[28]==1);
 bank[2][0x30c/4]=0;bank[2][8]=166;d1SumBusy=500;
 advance(3187200,2956800);
 assert(socEpss[21]==1 && socEpss[20]==1 && socEpss[26]==3187200 && socEpss[30]==2956800);
 panelOff=true;unsigned old=reads;sample();assert(!epStamp && !epRun && reads==old);
 panelOff=false;advance(3187200,3187200);assert(!epRun && socEpss[18]==1);
 gDomain[2].voted=19;advance(2956800,2956800);assert(!epRun && socEpss[10]==4);
}
