#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "ShengQrtr.c"
static int enable=1;
static unsigned count,fail_at;
static uint32_t frames[32][13];
static uint8_t identity;
uint64_t sheng_als_now_ms(void){return 1250;}
int sheng_als_enabled(void){return enable;}
void sheng_fastrpc_start(void){}
// The router test must not read or write any files during service discovery.
int sheng_sns_host_read(const char *p,uint8_t **out,uint32_t *n) {
    (void)p;(void)out;(void)n;assert(0);return -1;
}
int sheng_sns_host_write(const char *p,const uint8_t *buf,uint32_t n) {
    (void)p;(void)buf;(void)n;assert(0);return -1;
}
void sheng_sns_host_free(uint8_t *buf) {(void)buf;assert(0);}
void sheng_als_attach(void) {
    assert(!sheng_qrtr_register_port(0,0,0x4001,locator,NULL));
}
ShengAdspChannel *sheng_adsp_channel(const char *name,uint32_t size,uint32_t n,int init,
                                     const ShengAdspClient *client,void *ctx) {
    assert(!strcmp(name,"IPCRTR") && size==1200 && n==8 && !init && !ctx);
    assert(client->state==linkState && client->receive==linkReceive);
    return (ShengAdspChannel *)&identity;
}
int sheng_adsp_send(ShengAdspChannel *c,const void *p,uint32_t n) {
    assert(c==gChannel && n<=52 && count<32);
    memcpy(frames[count++],p,n);
    return count==fail_at ? -1 : 0;
}
int main(void){
    const uint32_t ctrl=QCOM_QRTR_PORT_CTRL;
    sheng_qrtr_start();
    assert(gQrtr.local_count==9 && gQrtr.client_mask==4);
    linkState(NULL,1);
    uint32_t msg[13]={1,2,5,ctrl,0,20,1,ctrl,2,0,0,0,0};
    linkReceive(NULL,(uint8_t*)msg,52);
    assert(count==16 && soc_sensor_boot[0]==7 && !soc_sensor_boot[1]);
    // SERVREG uses one unicast frame between the locator and TFTP pairs.
    assert(frames[3][6]==5 && frames[3][9]==0x42 && frames[3][12]==0x400d);
    for(unsigned i=1;i<16;i+=(i==1?3:2)) {
        assert(frames[i][6]==5 && frames[i+1][6]==QCOM_QRTR_NODE_BROADCAST);
        assert(frames[i][1]==4 && frames[i][9]==(i==1?64:4096) && frames[i][12]!=0x4001);
        for (unsigned j=0;j<13;j++) if(j!=6) assert(frames[i][j]==frames[i+1][j]);
    }
    msg[1]=msg[8]=4;msg[9]=400;msg[10]=1;msg[11]=5;msg[12]=16;
    linkReceive(NULL,(uint8_t*)msg,52);
    linkReceive(NULL,(uint8_t*)msg,52);
    assert(soc_sensor_boot[2]==1 && soc_sensor_boot[4]);
    msg[1]=msg[8]=5;
    linkReceive(NULL,(uint8_t*)msg,52);
    assert(soc_sensor_boot[3]==1 && !soc_sensor_boot[4]);
    assert(!sheng_qrtr_send_data(0x4001,5,16,(uint8_t*)msg,20));
    assert(count==17 && frames[16][1]==QCOM_QRTR_DATA);
    assert(!send(NULL,(uint8_t*)frames[2],52) && count==18);
    assert(!send(NULL,(uint8_t*)frames[1],51) && count==19);
    fail_at=20;
    assert(send(NULL,(uint8_t*)frames[1],52)==-1 && count==20);
    fail_at=22;
    assert(!send(NULL,(uint8_t*)frames[1],52) && count==22 && soc_sensor_boot[1]==1);
    enable=0;
    assert(!send(NULL,(uint8_t*)frames[1],52) && count==23);
    puts("PASS QRTR actual locator + six TFTP announcements, client isolation, svc400 add/remove and queue errors");
}
