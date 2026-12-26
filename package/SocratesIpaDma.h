/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef SOCRATES_IPA_DMA_H
#define SOCRATES_IPA_DMA_H

#include "ArmSmmu4K.h"
#include "QcomQrtr.h"

#ifdef __cplusplus
extern "C" {
#endif

enum {
    SocratesIpaImemBase = 0x146a8000,
    SocratesIpaImemBytes = 0x2000,
    SocratesIpaSmemBase = 0x81d00000,
    SocratesIpaSmemWindow = 0x200000,
    SocratesIpaSmemStatsBytes = 0xb000,
    SocratesIpaDmaBase = 0x20000000,
    SocratesIpaDmaBytes = 0x400000,
    SocratesIpaDmaGranule = 0x4000,
    SocratesIpaDmaTableBytes = 4 * SocratesIpaDmaGranule,
    SocratesIpaDmaTablePages = SocratesIpaDmaTableBytes / 4096,
    SocratesIpaGsiElementBytes = 16,
    SocratesIpaGsiChannels = 4,
};

typedef struct {
    uint32_t tre, event, payload;
    uint16_t entries, buffers, stride;
    uint8_t channel, endpoint, toward_ipa;
} SocratesIpaGsiRing;

typedef struct {
    SocratesIpaGsiRing rings[SocratesIpaGsiChannels];
    uint32_t zero, table;
    uint32_t used_bytes, mapped_bytes;
} SocratesIpaDmaLayout;

/* The ring/endpoint layout follows the stock Socrates non-coalesced WAN path.
 * All addresses are offsets in a dedicated DMA allocation. */
void socrates_ipa_dma_layout(SocratesIpaDmaLayout *layout);

/* Builds inactive, non-executable 4 KiB translations for SID 0x4a0 (ipa_smmu_ap):
 * stock OCIMEM additional-mapping (0x146a8000 + 0x2000), the contiguous 16 KiB-aligned
 * DMA allocation at 0x20000000, and optional SMEM item 497 (stats_pa, 0xb000 bytes). */
ArmSmmu4KStatus socrates_ipa_dma_tables(uint64_t pool_phys, uint64_t data_phys, uint32_t stats_pa,
                                      uint64_t *tables, ArmSmmu4KResult *result);

/* Translate a hardware transfer pointer into a slot. A foreign or
 * misaligned pointer must fail without advancing the software ring. */
int socrates_ipa_gsi_slot(const SocratesIpaGsiRing *ring, uint64_t pointer, uint32_t *slot);

/* Stock APPS SMMU context interrupt, as a GIC SPI number. */
unsigned socrates_ipa_smmu_spi(unsigned bank);

/* IPA v5.5, GSI v5 register format for the AP execution environment. */
typedef struct {
    uint32_t channel_reg, event_reg;
    uint32_t channel_config, channel_length, tre_iova, channel_qos, channel_scratch2;
    uint32_t event_config, event_length, event_iova, event_moderation;
} SocratesIpaGsiContext;

enum {
    SocratesIpaPlanOk, SocratesIpaPlanUnsupported, SocratesIpaPlanBusy,
    SocratesIpaPlanNoEvent, SocratesIpaPlanBadLayout,
};
/* Builds the complete tentative context plan. Leaves output unchanged if
 * any required channel is occupied or there are too few free event rings. */
int socrates_ipa_gsi_plan(const SocratesIpaDmaLayout *layout, unsigned channels, unsigned events,
                          uint32_t busy_channels, uint32_t busy_events,
                          SocratesIpaGsiContext plan[SocratesIpaGsiChannels]);

typedef struct {
    void *cookie;
    uint32_t (*read)(void *, uint32_t);
    void (*write)(void *, uint32_t, uint32_t);
    void (*wait)(void *);
} SocratesGsiIo;

typedef struct {
    uint8_t channels, events, started, uncertain;
} SocratesGsiLease;

enum {SocratesGsiOk, SocratesGsiBusy, SocratesGsiTimeout, SocratesGsiReadback};
/* Allocate idle channels without starting DMA. Keep rings and mappings if
 * ownership or teardown cannot be verified. The owner serializes all calls. */
int socrates_gsi_allocate(const SocratesGsiIo *, const SocratesIpaGsiContext *, SocratesGsiLease *);
int socrates_gsi_release(const SocratesGsiIo *, const SocratesIpaGsiContext *, SocratesGsiLease *);

enum {
    SocratesIpaEndpointRegisters = 38,
    SocratesIpaEndpointOk = 0,
    SocratesIpaEndpointUnavailable = 1,
    SocratesIpaEndpointReadback = 2,
    SocratesIpaEndpointBusy = 3,
};
typedef struct {
    uint32_t saved[SocratesIpaEndpointRegisters];
    unsigned written;
} SocratesIpaEndpointState;
/* Call only with the four AP channels allocated and stopped. Restore after
 * GSI has released all channels and before releasing the IPA clock vote. */
int socrates_ipa_configure_endpoints(const SocratesGsiIo *, SocratesIpaEndpointState *);
int socrates_ipa_restore_endpoints(const SocratesGsiIo *, SocratesIpaEndpointState *);

enum {SocratesIpaGlobalWrites = 36};
typedef struct {
    uint32_t saved[SocratesIpaGlobalWrites];
    unsigned written;
} SocratesIpaGlobalState;
/* If apply is zero, verify the live configuration without claiming it. */
int socrates_ipa_configure_global(const SocratesGsiIo *, SocratesIpaGlobalState *, int apply);
int socrates_ipa_restore_global(const SocratesGsiIo *, SocratesIpaGlobalState *);

enum {SocratesIpaHeaderCommands = 4, SocratesIpaTableCommands = 8};
/* The first and second command batches must be rung separately, with the
 * local packet context register written after the first completes. */
int socrates_ipa_prepare_tables(void *, size_t, uint32_t shared_mem_size, uint32_t *packet_context);
typedef struct {
    unsigned events, batches, submitted;
    uint32_t previous_context;
    int context_written;
} SocratesIpaTableRun;
/* Call after handing the command buffers to the device. Sync each event
 * for CPU access before inspecting it. */
int socrates_ipa_submit_tables(const SocratesGsiIo *, const SocratesGsiIo *, const SocratesIpaGsiContext *,
                               SocratesGsiLease *, const uint8_t *, void (*sync_event)(const void *, size_t),
                               uint32_t packet_context, SocratesIpaTableRun *);
int socrates_ipa_restore_packet_context(const SocratesGsiIo *, SocratesIpaTableRun *);

typedef struct {
    unsigned producer, consumer, event, buffer;
} SocratesIpaRxState;
typedef void (*SocratesIpaSync)(const void *, size_t);
typedef void (*SocratesIpaReceive)(void *, const uint8_t *, unsigned);
typedef void (*SocratesIpaIpReceive)(void *, uint8_t mux, const uint8_t *, unsigned);
/* Returns the IP packet count or -1 for a malformed aggregate. Packets
 * preceding a malformed frame may already have been delivered. */
int socrates_ipa_qmap_receive(const uint8_t *, size_t, SocratesIpaIpReceive, void *);
int socrates_ipa_rx_start(const SocratesGsiIo *, const SocratesIpaDmaLayout *,
                         const SocratesIpaGsiContext *, SocratesGsiLease *, unsigned index, uint8_t *,
                         SocratesIpaSync clean, SocratesIpaRxState *);
int socrates_ipa_rx_poll(const SocratesGsiIo *, const SocratesIpaGsiRing *, const SocratesIpaGsiContext *,
                        uint8_t *, SocratesIpaSync clean, SocratesIpaSync invalidate,
                        SocratesIpaRxState *, SocratesIpaReceive, void *);
typedef struct {
    unsigned producer, consumer;
} SocratesIpaTxState;
int socrates_ipa_tx_start(const SocratesGsiIo *, const SocratesIpaGsiContext *, SocratesGsiLease *, SocratesIpaTxState *);
int socrates_ipa_tx_poll(const SocratesGsiIo *, const SocratesIpaGsiRing *, const SocratesIpaGsiContext *,
                        const uint8_t *, SocratesIpaSync invalidate, SocratesIpaTxState *);
int socrates_ipa_tx_send(const SocratesGsiIo *, const SocratesIpaGsiRing *, const SocratesIpaGsiContext *,
                        uint8_t *, SocratesIpaSync clean, SocratesIpaTxState *,
                        uint8_t mux, const uint8_t *packet, unsigned length);

enum {SocratesIpaQmiService = 0x31, SocratesIpaQmiHost = 0x101, SocratesIpaQmiPort = 0x4005,
      SocratesIpaQmiClient = 0x4007};
enum { IpaQmiSessionLost = 1, IpaQmiPeerChanged, IpaQmiTimeout, IpaQmiRejected,
       IpaQmiBadContext, IpaQmiDmaFault };
typedef struct {
    uint32_t remote_node, remote_port, indication_node, indication_port;
    uint64_t deadline_ms;
    const uint32_t *session;
    uint32_t generation, stats_pa;
    uint16_t transaction, error, other;
    uint8_t peer_seen;
    uint8_t sent, modem_ready, uc_ready, indicated, failed;
    uint32_t filter_rules[64];
    uint8_t filter_count, filter_pending, filter_sent, filter_acked;
    uint16_t filter_error;
} SocratesIpaQmi;
int socrates_ipa_qmi_attach(SocratesIpaQmi *, QcomQrtr *, const uint32_t *session);
void socrates_ipa_qmi_receive(void *, QcomQrtr *, uint32_t, uint32_t, uint32_t, const uint8_t *, uint32_t);
/* Call on the QRTR owner thread after the local IPA table batches complete.
 * Returns 1 when ready, 0 while negotiating, or -1 on a terminal failure. */
int socrates_ipa_qmi_poll(SocratesIpaQmi *, QcomQrtr *, uint32_t packet_context, uint64_t now_ms);

#ifdef __cplusplus
}
#endif
#endif
