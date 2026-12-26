/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "SocratesMpssLink.h"

static int find_item(const QcomSmem *smem, const QcomSmemPartition *part,
                     uint16_t id, uint32_t minimum, volatile uint8_t **item,
                     uint32_t *length)
{
    uint32_t at, bytes;
    const int result = qcom_smem_find(smem, part, id, &at, &bytes);
    if (result) return result;
    if ((at & 7) || bytes < minimum || (bytes & 7) || at > smem->size || bytes > smem->size - at)
        return QcomSmemCorrupt;
    *item = smem->base + at;
    if (length) *length = bytes;
    return 0;
}

int socrates_mpss_ipa_stats_alloc(const QcomSmem *smem, uint64_t base, uint32_t *pa)
{
    enum { Item = 497, Bytes = 0xb000, Spare = 2 * SocratesMpssFifoBytes + 4096 };
    static const uint8_t ids[] = {0,1,2,7,8,9,10,11,12,13,17,19};
    QcomSmemPartition part;
    if (!pa) return QcomSmemCorrupt;
    *pa = 0;
    int rc = qcom_smem_partition(smem, QCOM_SMEM_HOST_APPS, SocratesMpssPid, &part);
    if (rc) return rc;
    if (!base || (base & 7) || base > UINT32_MAX - smem->size) return QcomSmemCorrupt;
    uint32_t at, bytes;
    const uint32_t lo = qcom_smem_read32(smem, part.offset + 12);
    const uint32_t hi = qcom_smem_read32(smem, part.offset + 16);
    if ((lo | hi) & 7) return QcomSmemCorrupt;
    rc = qcom_smem_find(smem, &part, Item, &at, &bytes);
    if (rc != QcomSmemMissing) return rc ? rc : QcomSmemExists;
    if (hi < lo || hi - lo < Bytes + 16 + Spare) return QcomSmemNoSpace;
    rc = qcom_smem_alloc(smem, &part, Item, Bytes);
    if (rc) return rc;
    if (qcom_smem_find(smem, &part, Item, &at, &bytes) || bytes != Bytes ||
        at != part.offset + lo + 16 || at > smem->size || bytes > smem->size - at)
        return QcomSmemCorrupt;
    /* qcom_smem_alloc already cleared the entire new item. */
    qcom_smem_write32(smem, at + 4, sizeof ids);
    for (unsigned i = 0; i < sizeof ids; ++i)
        qcom_smem_write32(smem, at + 8 + 8*i, 0x40000u | ids[i]);
    *pa = (uint32_t)base + at;
    return 0;
}

static int enqueue(void *context, const uint8_t *packet, uint32_t length)
{
    SocratesMpssLink *link = context;
    if (!link->channel || !link->channel->up || length > QCOM_QRTR_TX_PACKET_BYTES)
        return -1;
    /* The owner sends IPA and radio/provisioning requests after polling GLINK. Never
     * leave one in the retry queue beyond a timeout, BYE or service change.
     * This callback receives QRTR v1 packets built locally by emit(). */
    if (length >= QCOM_QRTR_HEADER + QCOM_QMI_HEADER && packet[4] == QCOM_QRTR_DATA) {
        const unsigned port = packet[12] | ((unsigned)packet[13] << 8);
        const uint8_t *msg = packet + QCOM_QRTR_HEADER + 3;
        if (!packet[14] && !packet[15] && !msg[1] &&
            ((packet[QCOM_QRTR_HEADER] == QCOM_QMI_REQUEST &&
              ((port == 0x4006 && msg[0] == 0x2e) || (port == 0x4003 && msg[0] == 0x38) ||
               (port == 0x4007 && msg[0] == 0x21))) ||
             (packet[QCOM_QRTR_HEADER] == QCOM_QMI_INDICATION && port == 0x4005 && msg[0] == 0x22))) {
            if (port == 0x4003) {
                if (link->tx_count) { ++link->bind_queued; return -1; }
                const int rc = qcom_glink_send(&link->glink, link->channel, packet, length);
                if (rc == QcomGlinkAgain) ++link->bind_again;
                else if (rc) ++link->bind_error;
                else ++link->bind_sent;
                return rc;
            }
            if (link->tx_count) return -1;
            return qcom_glink_send(&link->glink, link->channel, packet, length);
        }
    }
    if (link->tx_count >= SocratesMpssQueueDepth) return -1;
    const uint32_t slot = (link->tx_head + link->tx_count) % SocratesMpssQueueDepth;
    link->tx[slot].length = length;
    for (uint32_t i = 0; i < length; ++i) link->tx[slot].data[i] = packet[i];
    ++link->tx_count;
    return 0;
}

static void state(void *context, QcomGlinkChannel *channel, int up)
{
    (void)channel;
    SocratesMpssLink *link = context;
    QcomQrtr *router = &link->qrtr;
    if (up) {
        qcom_qrtr_start(router);
        return;
    }
    link->tx_count = 0;
    ++link->session;
    router->hello_sent = 0;
    router->hello_received = 0;
    router->remote_node = QCOM_QRTR_NODE_BROADCAST;
    router->remote_removed += router->remote_count;
    while (router->remote_count) {
        const uint32_t i = --router->remote_count;
        if (router->service_hook)
            router->service_hook(router->service_hook_context, router, router->remote[i].service,
                                 router->remote[i].instance, router->remote[i].node, router->remote[i].port, 0);
    }
}

static void receive(void *context, QcomGlinkChannel *channel,
                    const uint8_t *packet, uint32_t length)
{
    (void)channel;
    SocratesMpssLink *link = context;
    const uint32_t old_node = link->qrtr.remote_node;
    const int had_hello = link->qrtr.hello_received;
    qcom_qrtr_receive(&link->qrtr, packet, length);
    if (had_hello && (!link->qrtr.hello_received || old_node != link->qrtr.remote_node)) {
        if (!link->qrtr.hello_received) link->tx_count = 0;
        ++link->session;
    }
}

int socrates_mpss_link_start(SocratesMpssLink *link, const QcomSmem *smem,
                             void (*kick)(void *), void *kick_context)
{
    if (!link || !smem || !kick) return QcomGlinkArgument;
    link->channel = 0;
    const int result = qcom_smem_partition(smem, QCOM_SMEM_HOST_APPS, SocratesMpssPid, &link->partition);
    if (result) return result;
    volatile uint8_t *descriptor, *tx_fifo;
    uint32_t tx_length;
    int rc = find_item(smem, &link->partition, SocratesMpssGlinkDescriptor, 32, &descriptor, 0);
    if (rc) return rc;
    rc = find_item(smem, &link->partition, SocratesMpssGlinkTx, SocratesMpssFifoBytes, &tx_fifo, &tx_length);
    if (rc) return rc;

    volatile uint32_t *indices = (volatile uint32_t *)descriptor;
    const QcomGlinkFifo tx = {&indices[1], &indices[0], tx_fifo, tx_length};
    const QcomGlinkFifo rx = {&indices[3], &indices[2], 0, 0};
    static const QcomGlinkClient client = {state, receive};
    link->smem = *smem;
    link->tx_head = link->tx_count = link->session = 0;
    link->bind_queued = link->bind_again = link->bind_error = link->bind_sent = 0;
    qcom_qrtr_init(&link->qrtr, 1, enqueue, link);
    qcom_glink_init(&link->glink, tx, rx, kick, kick_context);
    link->channel = qcom_glink_channel(&link->glink, "IPCRTR", SocratesMpssReceiveBytes,
                                       SocratesMpssReceiveCount, link->rx, &client, link, 0);
    return link->channel ? 0 : QcomGlinkFull;
}

int socrates_mpss_link_poll(SocratesMpssLink *link)
{
    if (!link || !link->channel) return QcomGlinkNotOpen;
    if (!link->glink.rx.data) {
        volatile uint8_t *rx_fifo;
        uint32_t rx_length;
        const int rc = find_item(&link->smem, &link->partition, SocratesMpssGlinkRx,
                                 64, &rx_fifo, &rx_length);
        if (rc && rc != QcomSmemMissing) return rc;
        if (!rc) qcom_glink_set_rx(&link->glink, rx_fifo, rx_length);
    }
    const int result = qcom_glink_poll(&link->glink);
    if (result < 0) return result;
    while (link->tx_count) {
        const uint32_t head = link->tx_head;
        const int rc = qcom_glink_send(&link->glink, link->channel, link->tx[head].data, link->tx[head].length);
        if (rc == QcomGlinkAgain) break;
        if (rc) return rc;
        link->tx_head = (head + 1) % SocratesMpssQueueDepth;
        --link->tx_count;
    }
    return 0;
}
