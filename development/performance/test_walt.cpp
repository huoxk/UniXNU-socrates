#include "upstream/FuxiCpuDcvs.h"
#include <cassert>
#include "memlat.inc"
int main(){
 assert(socUseL3(true,false,false,false));
 assert(!socUseL3(false,false,false,false));
 assert(!socUseL3(true,true,false,false));
 assert(!socUseL3(true,false,true,false));
 assert(!socUseL3(true,false,false,true));
 assert(socFuxiFloor(1,true,false)==1000000);
 assert(socFuxiFloor(2,true,true)==2476800);
 assert(socFuxiFloor(2,false,false)==748800);
 uint32_t lut[]={307200,499200,940800,1804800};
 assert(socL3Candidate(0x1005e,lut,4)==1804800);
 assert(!socL3Candidate(0,lut,4) && !socL3Candidate(100,lut,4));
 assert(socCycleRate(31872000u,10000000ull,3187200u)==3187200);
 assert(socCycleRate(uint32_t(31871999u-0xffffffffu),10000000ull,3187200u)==3187200);
 assert(!socCycleRate(50000000u,10000000ull,3187200u));
 assert(!socCycleRate(1,0,3187200u) && !socCycleRate(1,50000001ull,3187200u));
 assert(socReserveGold(649,800,0,true,47999999));
 assert(!socReserveGold(650,800,0,true,0) && !socReserveGold(0,799,0,true,0));
 assert(!socReserveGold(0,800,0,false,0) && !socReserveGold(0,800,0,true,48000000));
 assert(!socReserveGold(0,800,1,true,0));
 assert(socL3Index(lut,3,0,true)==2 && socL3Index(lut,1,1804800,true)==1);
 assert(socL3Index(lut,0,1804800,false)==0 && socL3Index(lut,3,499200,false)==1);
 assert(!socTurboDemand(3200000,2956800,false,true));
 assert(!socTurboDemand(3200000,2956800,true,false));
 assert(socTurboDemand(3200000,2956800,true,true));
 fuxi_mem_request m={}; fuxi_memlat_add(&m,2,3187200);fuxi_memlat_add(&m,0,0);
 assert(m.l3_khz==1804800 && m.ddr_khz==4224000);
 fuxi_walt_cpu hist[8]={};
 assert(fuxi_walt_demand(&hist[7],1000,2500000)==2500000);
 assert(fuxi_walt_demand(&hist[6],0,2500000)==0);
 for(unsigned i=0;i<4;i++)assert(fuxi_walt_demand(&hist[7],0,2500000)==500000);
 assert(!fuxi_walt_demand(&hist[7],0,2500000));
 for(unsigned d=0;d<3;d++){
  assert(fuxi_walt_next_khz(d,0,900,0)==fuxi_walt_hispeed_khz[d]);
  assert(fuxi_walt_next_khz(d,0,0,1)==fuxi_walt_rtg_khz[d]);
  assert(fuxi_walt_next_khz(d,1600000,500,0)==2000000);
 }
}
