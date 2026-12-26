/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "../SocratesMpssStatus.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static QcomQrtr router;
static SocratesMpssStatus status;
static uint32_t session, tx, busy, online_tx, bind_tx;

static int send_packet(void *unused, const uint8_t *packet, uint32_t n)
{
    (void)unused;
    uint32_t h[8];
    memcpy(h, packet, sizeof h);
    assert(h[1] != QCOM_QRTR_NEW_SERVER);
    if (h[1] == QCOM_QRTR_HELLO) return 0;
    assert(h[1] == 1 && h[6] == 3 && n >= 40);
    if (packet[35] == 0x2e || packet[35] == 0x38) {
        assert(status.trial.enabled && !packet[32] && !packet[36]);
        if (packet[35] == 0x2e) {
            const uint8_t b[]={4,0,1,1,0,0};
            assert(h[3]==0x4006 && h[7]==94 && h[5]==11 && !memcmp(packet+37,b,sizeof b));
            ++online_tx;
        } else {
            const uint8_t b[]={12,0,1,2,0,0,1,16,4,0,1,2,0xaa,0xbb};
            assert(h[3]==0x4003 && h[7]==95 && h[5]==19 && !memcmp(packet+37,b,sizeof b));
            ++bind_tx;
        }
        return busy ? -1 : 0;
    }
    assert(h[5] == 7 && n == 40);
    assert((h[3] == 0x4003 && h[7] == 95 && packet[35] == 0x2f) ||
           (h[3] == 0x4004 && h[7] == 96 && packet[35] == 0x24) ||
           (h[3] == 0x4006 && h[7] == 94 && packet[35] == 0x2d));
    assert(!packet[32] && !packet[36] && !packet[37] && !packet[38]);
    if (busy) return -1;
    ++tx;
    return 0;
}

static void ctrl(unsigned cmd, unsigned service, unsigned port)
{
    const uint32_t p[] = {1,cmd,3,QCOM_QRTR_PORT_CTRL,0,20,1,QCOM_QRTR_PORT_CTRL,cmd,service,1,3,port};
    assert(!qcom_qrtr_receive(&router,(const uint8_t *)p,sizeof p));
}

static void respond(unsigned i, uint8_t msg, uint16_t id, unsigned port, const uint8_t *tlvs, unsigned size)
{
    uint32_t packet[64] = {1,1,3,port,0,7+size,1,i == MpssDms ? 0x4006 : 0x4003+i};
    uint8_t header[] = {2,(uint8_t)id,(uint8_t)(id >> 8),msg,0,(uint8_t)size,0};
    memcpy(packet+8,header,7);
    memcpy((uint8_t *)packet+39,tlvs,size);
    assert(!qcom_qrtr_receive(&router,(const uint8_t *)packet,39+size));
}

static void reply(unsigned i, uint16_t id, unsigned port, const uint8_t *tlvs, unsigned size)
{
    const uint8_t messages[] = {0x2f,0x24,0x2d};
    respond(i,messages[i],id,port,tlvs,size);
}

static void poll_at(uint64_t now) {socrates_mpss_status_poll(&status,&router,now);}

static const uint8_t ok[]={2,4,0,0,0,0,0};
static void setup(void)
{
    online_tx=bind_tx=busy=0;
    qcom_qrtr_init(&router,1,send_packet,NULL);
    assert(!socrates_mpss_status_attach(&status,&router,&session));
    status.trial.enabled=status.trial.healthy=1;
    ctrl(QCOM_QRTR_HELLO,0,0);
    ctrl(4,2,94); ctrl(4,11,95); ctrl(4,3,96);
}

enum { Single, Bound, Dual, Locked, Restricted, NoAid, Reason, Registered, Absent, Refused };
static void sample(unsigned tick, uint8_t mode, unsigned scenario)
{
    uint64_t now=tick*10000;
    uint8_t dms[]={2,4,0,0,0,0,0,1,1,0,mode,17,1,0,1,0};
    uint8_t nas[]={2,4,0,0,0,0,0,1,6,0,0,2,2,2,1,0};
    uint8_t uim[]={2,4,0,0,0,0,0,16,37,0,
        255,255,255,255,255,255,255,255,2, 1,0,0,0,0,1,
        2,1,0,0,0,0,2,0xaa,0xbb,0,0,0,0,0,0,0, 2,0,0,0,3,0};
    unsigned len=sizeof uim;
    if (scenario==Reason) {dms[11]=16;dms[12]=2;}
    if (scenario==Dual) uim[41]=1;
    if (scenario==Locked) uim[26]=2;
    if (scenario==Absent) uim[19]=0;
    if (scenario==NoAid) {uim[31]=0;uim[8]-=2;memmove(uim+32,uim+34,len-34);len-=2;}
    if (scenario==Bound || scenario==Registered) {uim[10]=uim[11]=0;uim[26]=7;}
    if (scenario==Registered) nas[10]=1;
    poll_at(now);
    reply(0,status.query[0].transaction,95,uim,len);
    reply(1,status.query[1].transaction,96,nas,sizeof nas);
    reply(2,status.query[2].transaction,94,dms,scenario==Reason?16:scenario==Restricted?15:11);
    for (unsigned k=0;k<3;++k) assert(status.query[k].state==MpssValid);
    busy=scenario==Refused;
    poll_at(now+10);
    busy=0;
    poll_at(now+20);
    assert(!status.trial.aid_len);
}

static void single_sim_trial(void)
{
    SocratesMpssTrial *a=&status.trial;
    setup();
    a->radio_only=1;
    a->healthy=0;
    sample(0,3,Single); sample(1,3,Single);
    assert(!online_tx && !bind_tx && a->gate==TrialHealth);
    a->healthy=1;
    sample(2,3,Single); sample(3,3,Single);
    assert(online_tx==1);
    respond(2,0x2e,a->online.transaction,94,ok,sizeof ok);
    sample(4,0,Single); sample(5,0,Single); sample(6,0,Single);
    assert(online_tx==1 && !bind_tx && !a->aid_len && a->gate==TrialEnd);
    setup();
    sample(0,5,Absent); sample(1,3,Single);
    assert(a->gate==TrialOffline && !online_tx);
    sample(2,3,Single);
    assert(online_tx==1 && a->online.state==MpssPending);
    uint16_t id=a->online.transaction;
    respond(2,0x2e,id+1,94,ok,sizeof ok);
    respond(2,0x2e,id,96,ok,sizeof ok);
    assert(a->online.state==MpssPending);
    respond(2,0x2e,id,94,ok,sizeof ok);
    assert(a->online.state==MpssValid && !a->seen && status.mode==3);
    sample(3,3,Single); sample(4,0,Single); sample(5,0,Single);
    assert(a->seen==1 && !bind_tx && online_tx==1);
    sample(6,0,Single);
    assert(bind_tx==1 && a->bind.state==MpssPending);
    respond(0,0x38,a->bind.transaction,95,ok,sizeof ok);
    assert(a->bind.state==MpssValid && a->seen==1);
    sample(7,0,Single); sample(8,0,Registered);
    assert(a->seen==15 && bind_tx==1 && online_tx==1);
    puts("PASS offline to online, 20s grace, exact UIM payload, independent GET proof, no duplicate SET");

    for (unsigned k=0;k<10;++k) {
        setup();
        if (k==0) a->enabled=0;
        if (k==1) a->healthy=0;
        if (k==2) ++session;
        if (k==3) router.remote_overflow=1;
        const unsigned cases[]={Single,Single,Single,Single,Bound,Dual,Locked,Restricted,Absent,Single};
        for (unsigned j=0;j<6;++j) sample(j,k==9?1:j<2?3:0,cases[k]);
        assert(!online_tx && !bind_tx);
    }
    setup();sample(0,3,Reason);sample(1,3,Reason);assert(!online_tx);
    setup();sample(0,0,Single);sample(1,0,Single);sample(2,0,Bound);sample(3,0,Single);
    assert(!online_tx && !bind_tx && a->seen==7);
    setup();sample(0,0,NoAid);sample(1,0,NoAid);sample(2,0,NoAid);
    assert(!bind_tx && a->gate==TrialAid);
    setup();sample(0,3,Single);sample(1,3,Single);
    ctrl(3,0,0); ++session; poll_at(10100);
    assert(a->gate==TrialRestart && a->online.state==MpssInvalid);
    puts("PASS opt-in, RMTFS health, BYE, auto-binding, no AID, restricted, low power, dual SIM, PIN");

    for (unsigned k=0;k<4;++k) {
        setup();sample(0,3,Single);sample(1,3,k==3?Refused:Single);
        const uint8_t err[]={2,4,0,1,0,52,0};
        const uint8_t bad[]={2,4,0,0,0,0,0,2,4,0,0,0,0,0};
        if (k==0) respond(2,0x2e,a->online.transaction,94,err,sizeof err);
        if (k==1) respond(2,0x2e,a->online.transaction,94,bad,sizeof bad);
        poll_at(14020);
        respond(2,0x2e,a->online.transaction,94,ok,sizeof ok);
        const unsigned expected[]={MpssQmiError,MpssInvalid,MpssTimeout,MpssBusy};
        assert(a->online.state==expected[k] && a->online.error==(k==0?52:0));
        sample(2,3,Single);sample(3,3,Single);
        if (k==3) {
            /* Only a locally refused SET can be retried after fresh GETs. */
            assert(online_tx==2 && a->online.refused==1 && a->online_tries==1);
        } else assert(online_tx==1);
        assert(!bind_tx);
    }
    setup(); for (unsigned j=0;j<6;++j) sample(j,0,Single);
    assert(!online_tx && bind_tx==1 && a->bind.state==MpssTimeout);

    /* radio_only (mode 4): retry QMI error 52 up to 3 attempts total and accept dual SIM */
    setup();
    a->radio_only=1;
    const uint8_t err52[]={2,4,0,1,0,52,0};
    sample(0,3,Dual); sample(1,3,Dual);
    assert(online_tx==1 && a->online_tries==1);
    respond(2,0x2e,a->online.transaction,94,err52,sizeof err52);
    sample(2,3,Dual); sample(3,3,Dual);
    assert(online_tx==2 && a->online_tries==2);
    respond(2,0x2e,a->online.transaction,94,err52,sizeof err52);
    sample(4,3,Dual); sample(5,3,Dual);
    assert(online_tx==3 && a->online_tries==3);
    respond(2,0x2e,a->online.transaction,94,err52,sizeof err52);
    sample(6,3,Dual); sample(7,3,Dual);
    assert(online_tx==3 && a->online_tries==3);
    puts("PASS rejection, duplicate result, timeout, stale ACK, busy, mode-4 error-52 bounded retry & dual-SIM");
}

int main(void)
{
    qcom_qrtr_init(&router,1,send_packet,NULL);
    assert(!socrates_mpss_status_attach(&status,&router,&session));
    assert(socrates_mpss_status_attach(&status,&router,&session));
    ctrl(QCOM_QRTR_HELLO,0,0);
    poll_at(0);
    assert(!tx);
    for (unsigned i=0; i<32; ++i) ctrl(4,100+i,10+i);
    ctrl(4,1,93); ctrl(4,2,94); ctrl(4,11,95); ctrl(4,3,96);
    assert(qcom_qrtr_find_remote(&router,1)==32 && qcom_qrtr_find_remote(&router,2)==33);
    for (unsigned i=36; i<128; ++i) ctrl(4,100+i,200+i);
    ctrl(4,3,96);
    assert(router.remote_count==128 && router.remote_added==128 && !router.remote_overflow);
    ctrl(4,555,444);
    assert(router.remote_overflow==1 && qcom_qrtr_find_remote(&router,555)<0);
    ctrl(5,100,10); ctrl(4,555,444);
    assert(router.remote_removed==1 && router.remote_added==129 && router.remote_count==128);
    poll_at(20);
    assert(tx==3);
    SocratesMpssQuery *d=&status.query[MpssDms];
    const uint8_t offline[]={2,4,0,0,0,0,0,1,1,0,3,16,2,0,2,1,17,1,0,1};
    reply(MpssDms,d->transaction,94,offline,sizeof offline);
    assert(d->state==MpssValid && status.mode==3 && status.offline_reason==0x102 && status.restricted==1);
    SocratesMpssQuery *u=&status.query[MpssUim], *n=&status.query[MpssNas];
    const uint8_t nas[]={2,4,0,0,0,0,0,1,6,0,1,2,1,2,1,8};
    uint8_t uim[]={2,4,0,0,0,0,0,16,37,0,
                   0,0,0,0,255,255,0,0,2, 1,0,0,0,0,1,
                   2,7,0,0,0,0,2,0xaa,0xbb,0,0,0,0,0,0,0, 2,0,0,0,3,0};
    reply(0,u->transaction,94,uim,sizeof uim);
    reply(0,u->transaction+1,95,uim,sizeof uim);
    assert(u->ignored==2 && !u->replies && u->state==MpssPending);
    reply(0,u->transaction,95,uim,sizeof uim);
    reply(1,n->transaction,96,nas,sizeof nas);
    assert(u->state==MpssValid && status.cards==2 && status.card[0]==1 && status.card[1]==2);
    assert(status.sim.card_error[0]==255 && status.sim.card_error[1]==3);
    assert(status.sim.apps[0]==1 && status.sim.apps[1]==0 && status.sim.usim[0]==7 && status.sim.usim[1]==255);
    assert(status.sim.primary==0 && status.sim.secondary==0xffff);
    assert(status.sim.primary_type==2 && status.sim.primary_state==7);
    assert(n->state==MpssValid && status.registration==1 && status.ps==1 && status.cs==2 && status.radio==8);
    poll_at(10019);assert(tx==3);
    poll_at(10020);assert(tx==6);
    const uint8_t online[]={2,4,0,0,0,0,0,1,1,0,0};
    reply(MpssDms,d->transaction,94,online,sizeof online);
    assert(d->state==MpssValid && !status.mode && status.offline_reason==65536 && status.restricted==255);
    uim[31]=255;
    reply(0,u->transaction,95,uim,sizeof uim);
    assert(u->state==MpssInvalid && status.cards==255 && status.sim.primary==0xffff && status.sim.usim[0]==255);
    poll_at(14020);
    assert(n->state==MpssTimeout && n->timeouts==1 && status.registration==255);
    reply(1,n->transaction,96,nas,sizeof nas);
    assert(n->ignored==1 && n->state==MpssTimeout);
    busy=1;poll_at(20020);busy=0;
    assert(n->state==MpssBusy && n->refused==1);
    poll_at(21020);
    const uint8_t err[]={2,4,0,1,0,42,0};
    reply(1,n->transaction,96,err,sizeof err);
    assert(n->state==MpssQmiError && n->error==42);
    ++session;
    uint16_t stale=u->transaction;
    reply(0,stale,95,err,sizeof err);
    assert(u->state==MpssPending);
    poll_at(22000);
    assert(u->transaction!=stale && !u->replies);
    reply(0,stale,95,err,sizeof err);
    assert(u->ignored==1 && u->state==MpssPending);
    for (unsigned tick=0; tick<200; ++tick) poll_at(22000+1000*tick);
    assert(u->sent==8 && n->sent==8 && n->timeouts==8 && u->timeouts==8);
    for (unsigned cut=0;cut<sizeof nas;++cut) {
        ++session;
        poll_at(230000+cut);
        reply(1,n->transaction,96,nas,cut);
        assert(n->state==MpssInvalid && status.registration==255);
    }
    for (unsigned cut=0;cut<sizeof uim;++cut) {
        ++session;
        poll_at(231000+cut);
        reply(0,u->transaction,95,uim,cut);
        assert(u->state==MpssInvalid && status.cards==255);
    }
    for (unsigned cut=0;cut<sizeof offline;++cut) {
        ++session;
        poll_at(232000+cut);
        reply(MpssDms,d->transaction,94,offline,cut);
        assert(d->state==((cut==11 || cut==16) ? MpssValid : MpssInvalid));
    }
    ++session;poll_at(233000);
    const uint8_t duplicate[]={2,4,0,0,0,0,0,1,1,0,1,17,1,0,0,17,1,0,0};
    reply(MpssDms,d->transaction,94,duplicate,sizeof duplicate);
    assert(d->state==MpssInvalid && status.mode==255);
    const uint8_t sim2[]={2,4,0,0,0,0,0,16,49,0,
        1,1,0,0,255,255,0,0,2, 0,0,0,0,0,0, 1,0,0,0,0,2,
        5,7,0,0,0,0,0,0,0,0,0,0,0,0,
        2,2,0,0,0,0,0,0,0,0,0,0,0,0};
    reply(MpssUim,u->transaction,95,sim2,sizeof sim2);
    assert(u->state==MpssValid && status.sim.primary==0x101 && status.sim.primary_type==2);
    assert(status.sim.primary_state==2 && status.sim.usim[1]==2 && status.sim.usim[0]==255);
    ++session;poll_at(234000);
    uim[31]=2; uim[10]=uim[11]=255;
    reply(MpssUim,u->transaction,95,uim,sizeof uim);
    assert(u->state==MpssValid && status.sim.primary==0xffff && status.sim.primary_state==255 && status.sim.usim[0]==7);
    const uint8_t low[]={1,1,0,1,2,4,0,0,0,0,0};
    reply(MpssDms,d->transaction,94,low,sizeof low);
    assert(d->state==MpssValid && status.mode==1);
    ctrl(3,0,0);++session;poll_at(250000);
    assert(!d->state && status.mode==255 && status.sim.primary_type==255);
    puts("PASS DMS online, offline, low power, optional TLVs, USIM selection, missing GW mapping, slot errors");
    assert(!router.remote_count && !u->state && !n->state && status.registration==255);
    single_sim_trial();
    puts("PASS 128 endpoints, overflow, client ports, UIM/NAS, malformed AID, retries, stale replies, BYE");
}
