/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "../SocratesIpaDma.h"
#include "../SocratesMpssStatus.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static QcomQrtr q;
static SocratesIpaQmi a;
static SocratesMpssStatus status;
static unsigned tx, ind, ack, servers, busy;
static uint32_t session;
enum { Server = SocratesIpaQmiPort, Client = SocratesIpaQmiClient };

static int send_packet(void *owner, const uint8_t *p, uint32_t bytes)
{
    (void)owner;
    uint32_t h[8];
    assert(bytes >= sizeof h);
    memcpy(h, p, sizeof h);
    if (h[1] == QCOM_QRTR_HELLO) return 0;
    if (h[1] == QCOM_QRTR_NEW_SERVER) {
        uint32_t w[5];
        assert(bytes == 52);
        memcpy(w, p+32, sizeof w);
        assert(w[4] == 0x4002 || (w[1] == 0x31 && w[2] == 0x101 && w[4] == Server));
        ++servers;
        return 0;
    }
    assert(h[1] == 1 && h[6] == 3 && bytes >= 46);
    if (busy) return -1;
    if (h[3] == Client) {
        assert(h[7] == 90 && p[32] == 0 && p[35] == 0x21 && h[5] == 178);
        assert(a.indication_port && a.peer_seen);
        ++tx;
    } else {
        assert(h[3] == Server && h[7] == 91 && h[5] >= 14);
        if (p[32] == 4) {
            assert(a.uc_ready && a.modem_ready && !p[33] && !p[34] && p[35] == 0x22);
            ++ind;
        } else {
            assert(p[32] == 2 && (p[35] == 0x20 || p[35] == 0x23 || p[35] == 0x27 || p[35] == 0x35));
            ++ack;
        }
    }
    return 0;
}
static void ctrl(unsigned cmd, unsigned instance, unsigned port)
{
    const uint32_t w[] = {1,cmd,3,QCOM_QRTR_PORT_CTRL,0,20,1,QCOM_QRTR_PORT_CTRL,cmd,0x31,instance,3,port};
    assert(!qcom_qrtr_receive(&q,(const uint8_t *)w,sizeof w));
}
static void deliver(unsigned src, unsigned dst, const uint8_t *p, unsigned n)
{
    uint32_t w[16] = {1,1,3,src,0,n,1,dst};
    assert(n <= 32);
    memcpy(w+8,p,n);
    assert(!qcom_qrtr_receive(&q,(const uint8_t *)w,32+n));
}
static void request(uint8_t msg)
{
    uint8_t m[]={0,7,0,msg,0,0,0};
    deliver(91, Server, m, sizeof m);
}
static void setup(void)
{
    tx=ind=ack=servers=busy=0;
    qcom_qrtr_init(&q,1,send_packet,NULL);
    assert(!qcom_qrtr_add_service(&q,14,1,0x4002,NULL,NULL));
    assert(!socrates_mpss_status_attach(&status,&q,&session));
    assert(!socrates_ipa_qmi_attach(&a,&q,&session));
    assert(q.local_count==6 && socrates_ipa_qmi_attach(&a,&q,&session)<0);
    request(0x20);
    assert(!ack);
    ctrl(2,0,0);
    assert(servers==2);
}
static int poll_at(uint64_t ms) {return socrates_ipa_qmi_poll(&a,&q,0x1b40,ms);}
static void initiate(void)
{
    setup();
    ctrl(4,0x201,90);
    assert(!poll_at(1) && !tx);
    request(0x20);
    assert(!poll_at(2) && tx==1);
}
int main(void)
{
    const uint8_t ok[]={2,1,0,0x21,0,7,0,2,4,0,0,0,0,0};
    const uint8_t dup[]={2,1,0,0x21,0,14,0,2,4,0,0,0,0,0,2,4,0,0,0,0,0};
    const uint8_t bad[]={2,1,0,0x21,0,7,0,2,4,0,1,0,52,0};
    const uint8_t reg[]={0,1,0,0x20,0,0,0};
    setup();
    ctrl(4,0x101,90);
    request(0x20);
    assert(!poll_at(1) && !tx);
    ctrl(4,0x201,90);
    busy=1;
    assert(!poll_at(2) && !a.sent);
    busy=0;
    assert(!poll_at(3) && tx==1);
    deliver(90,Server,ok,sizeof ok);
    deliver(90,Client,dup,sizeof dup);
    deliver(90,Client,ok,sizeof ok-1);
    deliver(91,Client,ok,sizeof ok);
    uint8_t stale[sizeof ok];
    memcpy(stale,ok,sizeof ok);
    stale[1]=2;
    deliver(90,Client,stale,sizeof stale);
    assert(!a.modem_ready);
    request(0x35);
    assert(!poll_at(4) && !ind && tx==1);
    deliver(90,Client,ok,sizeof ok);
    busy=1;
    assert(!poll_at(5) && !ind);
    busy=0;
    assert(poll_at(6)==1 && ind==1 && ack==2);
    request(0x20);
    request(0x35);
    assert(poll_at(70000)==1 && ind==1 && tx==1);
    ctrl(5,0x201,90);
    ctrl(4,0x201,90);
    assert(poll_at(70001)<0 && a.failed==IpaQmiPeerChanged);
    initiate();
    deliver(90,Client,bad,sizeof bad);
    assert(poll_at(3)<0 && a.failed==IpaQmiRejected && a.error==52 && !ind);
    initiate();
    deliver(90,Client,ok,sizeof ok);
    assert(!poll_at(3) && !ind);
    request(0x35);
    assert(poll_at(60001)<0 && !ind && a.failed==IpaQmiTimeout);
    initiate();
    ++session;
    request(0x35);
    assert(poll_at(3)<0 && !a.uc_ready && a.failed==IpaQmiSessionLost);
    initiate();
    deliver(92,Server,reg,sizeof reg);
    assert(poll_at(3)<0 && a.failed==IpaQmiPeerChanged);
    initiate();
    ctrl(4,0x201,93);
    assert(poll_at(3)<0 && a.failed==IpaQmiPeerChanged);
    initiate();
    ctrl(3,0,0);
    assert(poll_at(3)<0 && a.failed==IpaQmiSessionLost);
    setup();
    assert(socrates_ipa_qmi_poll(&a,&q,0x1b41,1)<0 && a.failed==IpaQmiBadContext);
    setup();
    assert(socrates_ipa_qmi_poll(&a,&q,0x5000,1)<0 && a.failed==IpaQmiBadContext);
    initiate();
    request(0x27);
    request(0x23);
    assert(ack==3 && a.other==0x23);
    puts("PASS six ports, IPA registration, INIT, ready, 0x23/0x27 replies, backpressure, malformed/duplicate, refusal, timeout, session loss");
}
