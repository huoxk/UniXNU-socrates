#include <cassert>
#include <cstdint>
#include <cstring>
struct QcomSmemPartition {};
constexpr unsigned kSmemSize=1024,QCOM_SMEM_HOST_GLOBAL=0;
int gSmem;
uint8_t block[kSmemSize];
struct {volatile uint8_t *va;} gSmemW={block};
unsigned start=0, len=536;
int qcom_smem_partition(int*,int,int,QcomSmemPartition*){return 0;}
int qcom_smem_find(int*,QcomSmemPartition*,int id,unsigned *off,unsigned *size){
 assert(id==603);*off=start;*size=len;return 0;
}
#include "shub-plan.inc"
volatile uint32_t socShubPlan[13];
int main(){
 unsigned out[13]={};
 for(unsigned off=0x1a8;off<=0x1f8;off+=80){
    memset(block,0,sizeof block);
    len=off+112;
    loadShubPlan();assert(socShubPlan[0]==3);
    block[off]=3;
    block[off+4]=block[off+20]=1;
    unsigned low=300000,high=1066000;
    memcpy(block+off+8,&low,4);memcpy(block+off+24,&high,4);
    assert(!readShubTable(block,off+67,off,out));
    loadShubPlan();
    assert(socShubPlan[0]==4 && socShubPlan[2]==off && socShubPlan[4]==5 &&
           socShubPlan[5]==low && !socShubPlan[6] && socShubPlan[7]==high);
    block[off]=9;assert(!readShubTable(block,len,off,out));
    block[off]=3;memcpy(block+off+24,&low,4);assert(!readShubTable(block,len,off,out));
 }
 start=900;loadShubPlan();assert(socShubPlan[0]==2);
}
