#include <cassert>
#include <cstdint>
#include <array>
#define MEM_READ_TEST
std::array<unsigned,16384> bank{};
int mode,reads,writes,offsetReads;
unsigned rd32(uintptr_t,unsigned r){
 if(r==0x1c && mode==5 && ++offsetReads==2)return 0xb8;
 assert(r<65536 && r%4==0);
 if(r==0x204c){
   if(mode==1)return 0;
   if(!reads++ && mode!=2)return 0;
   return (1<<25) | ((bank[0x2048/4]&0xfffff)==1024?64217:256217);
 }
 return bank[r/4];
}
void wr32(uintptr_t,unsigned r,unsigned v){
 ++writes;
 assert(r==0x2024||r==0x2000||r==0x2004||r==0x2008||r==0x2048);
 if(r==0x2048 && (v&0x100000))reads=0;
 if(mode==3 && r==0x2000 && (v&15)==1)return;
 if(mode==4 && r==0x2024 && !(v&1023))return;
 bank[r/4]=v;
}
void IODelay(unsigned){}
#include "mem-read.inc"
#ifndef DDR_OWNER_TEST
volatile uint32_t socDdrRequest=0;
void soc_aux_wake(){assert(false);}
#endif
int main(){
 MemRead::Snapshot idle{}; MemRead::syncDdr(idle,false);assert(idle.attempts==0);
 MemRead::Snapshot s{};
 assert(MemRead::residency(0,s)==1);
 bank[7]=0xf00b8;
 bank[0xb8/4]=0xa1157a75;
 bank[0xbc/4]=1;
 bank[0xc0/4]=(1555u<<16)|0x101;
 bank[0xc4/4]=2;
 bank[0xc8/4]=12345;
 assert(!MemRead::residency(0,s)&&s.count==1&&s.offset==0xf00b8&&s.rows[2]==12345);
 mode=5;assert(MemRead::residency(0,s)==4 && !s.count);mode=0;
 bank[7]=0xb8;assert(!MemRead::residency(0,s));
 bank[7]=0x1000b8;assert(MemRead::residency(0,s)==1);
 bank[7]=0xf00b9;assert(MemRead::residency(0,s)==1);
 bank[7]=0xff00;assert(MemRead::residency(0,s)==1);
 bank[7]=0xfc00;assert(MemRead::residency(0,s)==2);
 bank[0xfc00/4]=0xa1157a75;
 bank[0xfc04/4]=21;assert(MemRead::residency(0,s)==3);
 bank[0xfc04/4]=20;assert(!MemRead::residency(0,s)&&s.count==20);
 bank[0x2004/4]=1;assert(MemRead::memnoc(0,s)==2&&!writes);
 bank[0x2004/4]=0x80000000;
 bank[0x2048/4]=0x12345;
 const auto old=bank;
 unsigned expected[]={0,5,4,3,6};
 for(mode=0;mode<5;mode++){
   assert(MemRead::memnoc(0,s)==expected[mode]);
   if(!mode)assert(s.khz>599990&&s.khz<600010);
   else assert(!s.khz);
   if(mode!=4)assert(old==bank);
 }
 assert(s.good==1);
 return 0;
}
