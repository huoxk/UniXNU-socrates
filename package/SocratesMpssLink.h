/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef SOCRATES_MPSS_LINK_H
#define SOCRATES_MPSS_LINK_H

#include "QcomGlink.h"
#include "QcomQrtr.h"
#include "QcomSmem.h"

#ifdef __cplusplus
extern "C" {
#endif

enum {
    SocratesMpssPid = 1,
    SocratesMpssSmp2pIn = 435,
    SocratesMpssSmp2pOut = 428,
    SocratesMpssGlinkDescriptor = 478,
    SocratesMpssGlinkTx = 479,
    SocratesMpssGlinkRx = 480,
    SocratesMpssFifoBytes = 16384,
    SocratesMpssReceiveBytes = 17408,
    SocratesMpssReceiveCount = 10,
    SocratesMpssQueueDepth = 64,
};

typedef struct {
    QcomSmem smem;
    QcomSmemPartition partition;
    QcomGlink glink;
    QcomQrtr qrtr;
    QcomGlinkChannel *channel;
    uint32_t tx_head, tx_count, session;
    uint32_t bind_queued, bind_again, bind_error, bind_sent;
    struct {
        uint32_t length;
        uint8_t data[QCOM_QRTR_TX_PACKET_BYTES];
    } tx[SocratesMpssQueueDepth];
    uint8_t rx[SocratesMpssReceiveBytes * SocratesMpssReceiveCount];
} SocratesMpssLink;

/* Cold boot, AP/MPSS hardware mutex held. Only export a new item. */
int socrates_mpss_ipa_stats_alloc(const QcomSmem *smem, uint64_t base, uint32_t *pa);

/* Call only from the MPSS owner, after it owns a fresh link and has allocated
 * items 478 (32 bytes) and 479 (16 KiB) under the SMEM hardware mutex.
 * SMEM, the kick callback and this storage remain valid until the link stops.
 * All calls and callbacks run serially on the MPSS owner thread. */
int socrates_mpss_link_start(SocratesMpssLink *link, const QcomSmem *smem,
                             void (*kick)(void *), void *kick_context);

/* Polls once after the doorbell or a timer. The modem can publish item 480
 * after the AP starts. Returns 0 or a terminal SMEM or GLINK failure. */
int socrates_mpss_link_poll(SocratesMpssLink *link);

#ifdef __cplusplus
}
#endif
#endif
