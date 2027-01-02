#define DDR_OWNER_TEST
#include <cassert>
#include <cstring>
#include "QcomQmp.h"
#define main testRegisters
#include "test-mem-read.cpp"
#undef main
volatile uint32_t socDdrRequest=0;
unsigned wakes;
void soc_aux_wake(){++wakes;}
unsigned ram[256];
QcomQmp gQmp={ram,1024,64,104,QcomQmpOpen,nullptr,nullptr};
enum { SocratesMpssOnline=4 };
struct Modem {int phase;} modem={4},*gMpss=&modem;
bool gMpssIpaEnable=true;
int socrates_mpss_ipa_stats[]={2};
#include "ddr-owner.inc"
int main(){
 using namespace MemRead;
 Snapshot s{};
 s.samples=20;
 syncDdr(s,true); assert(!wakes);
 s.count=19; syncDdr(s,false);assert(!wakes);
 syncDdr(s,true);assert(wakes==1&&socDdrRequest==1);
 serviceDdrRequest();assert(socDdrRequest==3&&ram[16]==100);
 assert(!strcmp((char*)&ram[17],"{class: ddr, action: freqsync}"));
 serviceDdrRequest();assert(socDdrRequest==3);
 ram[16]=0; serviceDdrRequest(); assert(socDdrRequest==4);
 ++s.samples;syncDdr(s,true);assert(s.acks==1&&wakes==1);
 for(int i=0;i<3;i++){
   s.samples+=3;syncDdr(s,true);
   modem.phase=i==0?1:4;
   socrates_mpss_ipa_stats[0]=i==1?1:2;
   ram[16]=i==2?44:0;
   serviceDdrRequest();assert(socDdrRequest==5&&ram[16]==(i==2?44u:0u));
   ++s.samples;syncDdr(s,true);
 }
 assert(s.busy==3);
 ram[16]=0;s.samples+=3;syncDdr(s,true);serviceDdrRequest();
 assert(socDdrRequest==3);
 s.samples+=2;syncDdr(s,true);assert(socDdrRequest==7&&ram[16]==100);
 ram[16]=0;serviceDdrRequest();s.samples+=4;syncDdr(s,true);assert(socDdrRequest==7&&wakes==5);
}
