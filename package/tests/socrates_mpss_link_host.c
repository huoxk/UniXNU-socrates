/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../SocratesMpssLink.h"

static _Alignas(8) uint8_t memory[0x20000];
static SocratesMpssLink ap;
static QcomGlink modem;
static QcomGlinkChannel *peer;
static uint8_t peer_storage[512];
static unsigned kicks, messages, removals;

enum {PeerFifoBytes = 4096};

static void kick(void *context)
{
    (void)context;
    ++kicks;
}

static void receive(void *context, QcomGlinkChannel *channel, const uint8_t *data, uint32_t length)
{
    (void)context;
    assert(channel == peer && length >= QCOM_QRTR_HEADER);
    assert(data[4] == (messages ? QCOM_QRTR_DATA : QCOM_QRTR_HELLO));
    ++messages;
}

static void service(void *context, QcomQrtr *router, uint32_t id, uint32_t instance,
                    uint32_t node, uint32_t port, int added)
{
    (void)context;
    (void)router;
    assert(id == 2 && instance == 1 && node == 3 && port == 88);
    if (!added) ++removals;
}

static void pump(void)
{
    for (unsigned i = 0; i < SocratesMpssQueueDepth + 2; ++i) {
        assert(qcom_glink_poll(&modem) >= 0);
        assert(socrates_mpss_link_poll(&ap) == 0);
    }
}

static uint32_t item(const QcomSmem *smem, const QcomSmemPartition *part, uint16_t id, uint32_t size)
{
    uint32_t at, bytes;
    assert(qcom_smem_alloc(smem, part, id, size) == 0);
    assert(qcom_smem_find(smem, part, id, &at, &bytes) == 0 && bytes == size);
    return at;
}

int main(void)
{
    const QcomSmem smem = {memory, sizeof memory};
    const uint32_t toc = smem.size - 0x1000;
    const uint32_t base = 0x1000, size = 0x10000, hosts = SocratesMpssPid << 16;
    qcom_smem_write32(&smem, toc, 0x434f5424);
    qcom_smem_write32(&smem, toc + 4, 1);
    qcom_smem_write32(&smem, toc + 8, 1);
    qcom_smem_write32(&smem, toc + 32, base);
    qcom_smem_write32(&smem, toc + 36, size);
    qcom_smem_write32(&smem, toc + 44, hosts);
    qcom_smem_write32(&smem, base, 0x54525024);
    qcom_smem_write32(&smem, base + 4, hosts);
    qcom_smem_write32(&smem, base + 8, size);
    qcom_smem_write32(&smem, base + 12, 32);
    qcom_smem_write32(&smem, base + 16, size);
    QcomSmemPartition part;
    assert(qcom_smem_partition(&smem, 0, SocratesMpssPid, &part) == 0);
    assert(socrates_mpss_link_start(&ap, &smem, kick, NULL) == QcomSmemMissing);

    uint32_t pa = 1;
    assert(socrates_mpss_ipa_stats_alloc(&smem,0x81d00000,&pa)==QcomSmemNoSpace && !pa);
    assert(qcom_smem_read32(&smem,base+12)==32);
    const uint32_t large=0x1e000;
    qcom_smem_write32(&smem,toc+36,large);
    qcom_smem_write32(&smem,base+8,large);
    qcom_smem_write32(&smem,base+16,large);
    assert(socrates_mpss_ipa_stats_alloc(&smem,0xffff0000,&pa)==QcomSmemCorrupt && !pa);
    assert(!socrates_mpss_ipa_stats_alloc(&smem,0x81d00000,&pa));
    const uint32_t stats=base+48;
    assert(pa==0x81d00000+stats && qcom_smem_read32(&smem,stats+4)==12);
    assert(qcom_smem_read32(&smem,stats+8)==0x40000 && qcom_smem_read32(&smem,stats+96)==0x40013);
    qcom_smem_write32(&smem,stats+4,99);
    assert(socrates_mpss_ipa_stats_alloc(&smem,0x81d00000,&pa)==QcomSmemExists && !pa);
    assert(qcom_smem_read32(&smem,stats+4)==99);
    assert(!qcom_smem_partition(&smem,0,SocratesMpssPid,&part));
    puts("PASS new SMEM 497, GLINK reserve, 32-bit bounds and existing item preserved");
    const uint32_t desc = item(&smem, &part, SocratesMpssGlinkDescriptor, 32);
    const uint32_t ap_tx = item(&smem, &part, SocratesMpssGlinkTx, SocratesMpssFifoBytes);
    assert(socrates_mpss_link_start(&ap, &smem, kick, NULL) == 0);
    assert(socrates_mpss_link_poll(&ap) == 0 && kicks == 1 && !ap.glink.rx.data);
    qcom_qrtr_set_service_hook(&ap.qrtr, service, NULL);

    const uint32_t modem_tx = item(&smem, &part, SocratesMpssGlinkRx, PeerFifoBytes);
    volatile uint32_t *indices = (volatile uint32_t *)(memory + desc);
    const QcomGlinkFifo tx = {&indices[3], &indices[2], memory + modem_tx, PeerFifoBytes};
    const QcomGlinkFifo rx = {&indices[1], &indices[0], memory + ap_tx, SocratesMpssFifoBytes};
    const QcomGlinkClient client = {NULL, receive};
    qcom_glink_init(&modem, tx, rx, NULL, NULL);
    peer = qcom_glink_channel(&modem, "IPCRTR", sizeof peer_storage, 1, peer_storage, &client, NULL, 1);
    assert(peer);
    pump();
    assert(ap.channel->up && peer->up && messages == 1);

    const uint32_t hello[] = {1, QCOM_QRTR_HELLO, 3, QCOM_QRTR_PORT_CTRL, 0, 20, 1, QCOM_QRTR_PORT_CTRL, QCOM_QRTR_HELLO, 0, 0, 0, 0};
    const uint32_t server[] = {1, QCOM_QRTR_NEW_SERVER, 3, QCOM_QRTR_PORT_CTRL, 0, 20, 1, QCOM_QRTR_PORT_CTRL, QCOM_QRTR_NEW_SERVER, 2, 1, 3, 88};
    assert(qcom_glink_send(&modem, peer, hello, sizeof hello) == 0);
    assert(qcom_glink_send(&modem, peer, server, sizeof server) == 0);
    pump();
    assert(ap.qrtr.hello_received && ap.qrtr.remote_node == 3 && qcom_qrtr_find_remote(&ap.qrtr, 2) == 0);

    const uint8_t query[] = {0, 1, 0, 0x2d, 0, 0, 0};
    assert(qcom_qrtr_send_data(&ap.qrtr, 0x4000, 3, 88, query, UINT32_MAX) == -1);
    for (unsigned i = 0; i < SocratesMpssQueueDepth; ++i)
        assert(qcom_qrtr_send_data(&ap.qrtr, 0x4000, 3, 88, query, sizeof query) == 0);
    assert(qcom_qrtr_send_data(&ap.qrtr, 0x4000, 3, 88, query, sizeof query) == -1);
    assert(socrates_mpss_link_poll(&ap) == 0 && ap.tx_count == SocratesMpssQueueDepth - 1);
    pump();
    assert(messages == 1 + SocratesMpssQueueDepth && !ap.tx_count);

    assert(qcom_qrtr_send_data(&ap.qrtr, 0x4000, 3, 88, query, sizeof query) == 0);
    const uint8_t online[] = {0, 2, 0, 0x2e, 0, 4, 0, 1, 1, 0, 0};
    const uint8_t bind[] = {0, 3, 0, 0x38, 0, 12, 0, 1, 2, 0, 0, 1, 16, 4, 0, 1, 2, 0xaa, 0xbb};
    assert(qcom_qrtr_send_data(&ap.qrtr, 0x4006, 3, 88, online, sizeof online) == -1);
    assert(qcom_qrtr_send_data(&ap.qrtr, 0x4003, 3, 95, bind, sizeof bind) != 0);
    assert(ap.tx_count == 1 && ap.bind_queued == 1 && !ap.bind_sent);
    pump();
    assert(!qcom_qrtr_send_data(&ap.qrtr, 0x4006, 3, 88, online, sizeof online));
    assert(qcom_qrtr_send_data(&ap.qrtr, 0x4003, 3, 95, bind, sizeof bind) != 0);
    assert(!ap.tx_count && ap.bind_again == 1 && !ap.bind_sent);
    pump();
    assert(!qcom_qrtr_send_data(&ap.qrtr, 0x4003, 3, 95, bind, sizeof bind));
    assert(!ap.tx_count);
    pump();
    assert(ap.bind_sent == 1 && !ap.bind_error);
    assert(messages == 4 + SocratesMpssQueueDepth);
    const uint8_t init[178] = {0,1,0,0x21,0,171,0};
    const uint8_t ind[14] = {4,0,0,0x22,0,7,0,2,4};
    assert(!qcom_qrtr_send_data(&ap.qrtr,0x4007,3,90,init,sizeof init));
    assert(qcom_qrtr_send_data(&ap.qrtr,0x4005,3,91,ind,sizeof ind) && !ap.tx_count);
    pump();
    assert(!qcom_qrtr_send_data(&ap.qrtr,0x4005,3,91,ind,sizeof ind));
    assert(!ap.tx_count);
    pump();
    puts("PASS one-shot SETs go straight to GLINK or fail closed under backpressure");
    assert(qcom_qrtr_send_data(&ap.qrtr, 0x4000, 3, 88, query, sizeof query) == 0);
    const uint32_t head = *tx.head;
    const uint8_t close[8] = {QCOM_GLINK_CLOSE, 0, (uint8_t)peer->lcid};
    assert(head + sizeof close < tx.length);
    memcpy(memory + modem_tx + head, close, sizeof close);
    *tx.head += sizeof close;
    assert(socrates_mpss_link_poll(&ap) == 0);
    assert(!ap.channel->up && !ap.tx_count && !ap.qrtr.hello_received && removals == 1);
    assert(qcom_qrtr_find_remote(&ap.qrtr, 2) == -1);
    puts("PASS Socrates MPSS SMEM, GLINK IPCRTR, QRTR discovery, backpressure and close");
    return 0;
}
