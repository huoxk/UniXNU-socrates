/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "SocratesIpaDma.h"

enum {IpaCommandTx = 14, IpaLanRx = 17, IpaWanTx = 2, IpaWanRx = 24, IpaModemRx = 22};

void socrates_ipa_dma_layout(SocratesIpaDmaLayout *layout)
{
    /* Use aligned power-of-two rings so their address range cannot wrap
     * or cross a ring-size boundary. The GSI leaves one TRE unused. */
    static const SocratesIpaGsiRing defaults[SocratesIpaGsiChannels] = {
        {.entries = 64, .buffers = 32, .stride = 64, .channel = 12, .endpoint = IpaCommandTx, .toward_ipa = 1},
        {.entries = 64, .buffers = 16, .stride = 8192, .channel = 14, .endpoint = IpaLanRx},
        {.entries = 256, .buffers = 256, .stride = 2048, .channel = 11, .endpoint = IpaWanTx, .toward_ipa = 1},
        {.entries = 256, .buffers = 240, .stride = 8192, .channel = 1, .endpoint = IpaWanRx},
    };
    uint32_t cursor = 0;
    for (unsigned i = 0; i < SocratesIpaGsiChannels; ++i) {
        SocratesIpaGsiRing ring = defaults[i];
        const uint32_t ring_bytes = ring.entries * SocratesIpaGsiElementBytes;
        cursor = (cursor + ring_bytes - 1) & ~(ring_bytes - 1);
        ring.tre = cursor;
        ring.event = cursor + ring_bytes;
        ring.payload = cursor + 2 * ring_bytes;
        cursor = ring.payload + ring.stride * ring.buffers;
        layout->rings[i] = ring;
    }
    layout->zero = (cursor + 0xfffu) & ~0xfffu;
    layout->table = layout->zero + 0x1000u;
    cursor = layout->table + 0x1000u;
    layout->used_bytes = cursor;
    const uint32_t page_mask = SocratesIpaDmaGranule - 1u;
    layout->mapped_bytes = (cursor + page_mask) & ~page_mask;
}

ArmSmmu4KStatus socrates_ipa_dma_tables(uint64_t pool_phys, uint64_t data_phys, uint32_t stats_pa,
                                      uint64_t *tables, ArmSmmu4KResult *result)
{
    if (!result) return ArmSmmu4KArgument;
    *result = (ArmSmmu4KResult){0};
    SocratesIpaDmaLayout layout;
    socrates_ipa_dma_layout(&layout);
    if (!pool_phys || !data_phys || ((pool_phys | data_phys) & (SocratesIpaDmaGranule - 1)) ||
        layout.mapped_bytes > SocratesIpaDmaBytes)
        return ArmSmmu4KBadRange;
    if ((data_phys < (uint64_t)SocratesIpaSmemBase + SocratesIpaSmemWindow &&
         data_phys + layout.mapped_bytes > SocratesIpaSmemBase) ||
        (data_phys < (uint64_t)SocratesIpaImemBase + SocratesIpaImemBytes &&
         data_phys + layout.mapped_bytes > SocratesIpaImemBase))
        return ArmSmmu4KBadRange;
    const unsigned rw = ArmSmmu4KRead | ArmSmmu4KWrite;
    ArmSmmu4KRange ranges[3] = {
        {SocratesIpaImemBase, SocratesIpaImemBase, SocratesIpaImemBytes, rw, 0, 2},
        {SocratesIpaDmaBase, data_phys, layout.mapped_bytes, rw, 1, 3},
    };
    size_t range_count = 2;
    if (stats_pa) {
        if ((stats_pa & 7u) || stats_pa < SocratesIpaSmemBase ||
            stats_pa > SocratesIpaSmemBase + SocratesIpaSmemWindow - SocratesIpaSmemStatsBytes)
            return ArmSmmu4KBadRange;
        const uint32_t smem_base = stats_pa & ~0xfffu;
        const uint32_t smem_span = ((stats_pa & 0xfffu) + SocratesIpaSmemStatsBytes + 0xfffu) & ~0xfffu;
        ranges[range_count++] = (ArmSmmu4KRange){smem_base, smem_base, smem_span, rw, 0, 2};
    }
    const ArmSmmu4KConfig config = {32, 32, pool_phys, SocratesIpaDmaBytes / 4096};
    return ArmSmmu4KBuild(&config, ranges, range_count, tables, SocratesIpaDmaTablePages, result);
}

int socrates_ipa_gsi_slot(const SocratesIpaGsiRing *ring, uint64_t pointer, uint32_t *slot)
{
    if (!ring || !slot) return 0;
    const uint64_t base = (uint64_t)SocratesIpaDmaBase + ring->tre;
    if (pointer < base) return 0;
    const uint64_t delta = pointer - base;
    if (delta >= ring->entries * SocratesIpaGsiElementBytes || delta % SocratesIpaGsiElementBytes) return 0;
    *slot = (uint32_t)(delta / SocratesIpaGsiElementBytes);
    return 1;
}

static int gsi_context(const SocratesIpaGsiRing *ring, unsigned index, unsigned event,
                             SocratesIpaGsiContext *context)
{
    static const uint8_t tlv_counts[] = {20, 9, 25, 9};
    if (!ring || !context || index >= SocratesIpaGsiChannels || event >= 31 ||
        ring->channel >= 32 || ring->toward_ipa > 1 ||
        !ring->entries || (ring->entries & (ring->entries - 1u))) return 0;

    const uint32_t bytes = ring->entries * SocratesIpaGsiElementBytes;
    if (ring->tre % bytes || ring->event % bytes ||
        ring->tre > SocratesIpaDmaBytes - bytes || ring->event > SocratesIpaDmaBytes - bytes ||
        ring->event == ring->tre) return 0;

    const uint32_t protocol = 2;
    const int command = index == 0;
    *context = (SocratesIpaGsiContext){
        .channel_reg = 0x14000u + 0x80u * ring->channel,
        .event_reg = 0x1c000u + 0x80u * event,
        .channel_config = protocol | ((uint32_t)ring->toward_ipa << 7) | (16u << 24),
        .channel_length = bytes | ((uint32_t)event << 24),
        .tre_iova = SocratesIpaDmaBase + ring->tre,
        .channel_qos = (1u << 24) | (1u << 10) | (command ? 15u : 1u),
        .channel_scratch2 = ((tlv_counts[index] - 1u) * SocratesIpaGsiElementBytes) << 16,
        .event_config = protocol | (1u << 7) | (16u << 24),
        .event_length = bytes,
        .event_iova = SocratesIpaDmaBase + ring->event,
        .event_moderation = 32u | (1u << 16),
    };
    return 1;
}

int socrates_ipa_gsi_plan(const SocratesIpaDmaLayout *layout, unsigned channels, unsigned events,
                          uint32_t busy_channels, uint32_t busy_events,
                          SocratesIpaGsiContext plan[SocratesIpaGsiChannels])
{
    if (!layout || !plan || !channels || channels > 32 || !events || events > 31)
        return SocratesIpaPlanUnsupported;
    /* MHI owns event IDs 10 through 16. Existing allocations remain owned
     * by whichever firmware or driver set them up. */
    busy_events |= 0x1fc00u;
    SocratesIpaGsiContext next[SocratesIpaGsiChannels];
    unsigned event = 0;
    for (unsigned i = 0; i < SocratesIpaGsiChannels; ++i) {
        const SocratesIpaGsiRing *ring = &layout->rings[i];
        if (ring->channel >= channels) return SocratesIpaPlanUnsupported;
        if (busy_channels & (1u << ring->channel)) return SocratesIpaPlanBusy;
        busy_channels |= 1u << ring->channel;
        while (event < events && (busy_events & (1u << event))) ++event;
        if (event == events) return SocratesIpaPlanNoEvent;
        if (!gsi_context(ring, i, event++, &next[i]))
            return SocratesIpaPlanBadLayout;
    }
    for (unsigned i = 0; i < SocratesIpaGsiChannels; ++i) plan[i] = next[i];
    return SocratesIpaPlanOk;
}

unsigned socrates_ipa_smmu_spi(unsigned bank)
{
    /* APPS SMMU DT interrupt order after the one global interrupt. */
    static const uint16_t spi[] = {
        97, 98, 99, 100, 101, 102, 103, 104, 105, 106, 107, 108, 109, 110, 111, 112,
        113, 114, 115, 116, 117, 118, 181, 182, 183, 184, 185, 186, 187, 188, 189, 190,
        191, 192, 315, 316, 317, 318, 319, 320, 321, 322, 323, 324, 325, 326, 327, 328,
        329, 330, 331, 332, 333, 334, 335, 336, 337, 338, 339, 340, 341, 342, 343, 344,
        345, 395, 396, 397, 398, 399, 400, 401, 402, 403, 404, 405, 406, 407, 408, 409,
        418, 419, 412, 421, 706, 423, 424, 425, 689, 690, 691, 692, 693, 694, 695, 696,
    };
    return bank < sizeof spi / sizeof spi[0] ? spi[bank] : 0;
}

enum {
    GsiChBase = 0x14000, GsiEvBase = 0x1c000, GsiStride = 0x80,
    GsiChCommand = 0x25008, GsiEvCommand = 0x25010,
    GsiChannelClear = 0x25098, GsiEventClear = 0x250a4,
    GsiAllocated = 1, GsiStarted = 2, GsiStopped = 3, GsiStopInProgress = 4, GsiError = 15,
    GsiStart = 1, GsiStop = 2, GsiReset = 9, GsiDeallocate = 10,
};

static uint32_t gsi_state(const SocratesGsiIo *io, uint32_t context)
{
    return (io->read(io->cookie, context) >> 20) & 15u;
}

static int gsi_command(const SocratesGsiIo *io, uint32_t context, int event, unsigned opcode,
                       uint32_t initial, uint32_t target)
{
    const uint32_t base = event ? GsiEvBase : GsiChBase;
    const uint32_t command = event ? GsiEvCommand : GsiChCommand;
    const uint32_t id = (context - base) / GsiStride;
    const uint32_t clear = event ? GsiEventClear : GsiChannelClear;
    if (gsi_state(io, context) != initial) return SocratesGsiBusy;
    io->write(io->cookie, clear, 1u << id);
    io->write(io->cookie, command, id | ((uint32_t)opcode << 24));
    for (unsigned i = 0; i <= 50; ++i) {
        if (gsi_state(io, context) == target) {
            io->write(io->cookie, clear, 1u << id);
            return SocratesGsiOk;
        }
        if (i == 50) break;
        io->wait(io->cookie);
    }
    return SocratesGsiTimeout;
}

static int gsi_program(const SocratesGsiIo *io, uint32_t base, uint32_t offset, uint32_t value, uint32_t mask)
{
    io->write(io->cookie, base + offset, value);
    return (io->read(io->cookie, base + offset) & mask) == (value & mask);
}

int socrates_gsi_allocate(const SocratesGsiIo *io, const SocratesIpaGsiContext *plan, SocratesGsiLease *lease)
{
    if (lease->channels || lease->events || lease->uncertain) return SocratesGsiBusy;
    for (unsigned i = 0; i < SocratesIpaGsiChannels; ++i)
        if (gsi_state(io, plan[i].event_reg) || gsi_state(io, plan[i].channel_reg))
            return SocratesGsiBusy;

    /* Polled EE0 setup: mask all GSI IRQ sources and switch INTSET from reset-default
     * MSI (0) to IRQ (1) so GSI never emits an MSI write to an uninitialized address. */
    io->write(io->cookie, 0x25088u, 0u);
    io->write(io->cookie, 0x25094u, 0u);
    io->write(io->cookie, 0x250a0u, 0u);
    io->write(io->cookie, 0x250acu, 0u);
    io->write(io->cookie, 0x25204u, 0u);
    io->write(io->cookie, 0x25210u, 0u);
    io->write(io->cookie, 0x25220u, 1u);

    for (unsigned i = 0; i < SocratesIpaGsiChannels; ++i) {
        const SocratesIpaGsiContext *c = &plan[i];
        int rc = gsi_command(io, c->event_reg, 1, 0, 0, GsiAllocated);
        if (rc) {
            if (rc == SocratesGsiTimeout) lease->uncertain = 1;
            return rc;
        }
        lease->events |= (uint8_t)(1u << i);
        if (!gsi_program(io, c->event_reg, 0, c->event_config, 0xff0000ffu) ||
            !gsi_program(io, c->event_reg, 4, c->event_length, 0xffffffu) ||
            !gsi_program(io, c->event_reg, 8, c->event_iova, UINT32_MAX) ||
            !gsi_program(io, c->event_reg, 12, 0, UINT32_MAX) ||
            !gsi_program(io, c->event_reg, 0x20, c->event_moderation, 0xffffffu))
            return SocratesGsiReadback;
        for (uint32_t off = 0x24u; off <= 0x34u; off += 4u)
            io->write(io->cookie, c->event_reg + off, 0u);

        rc = gsi_command(io, c->channel_reg, 0, 0, 0, GsiAllocated);
        if (rc) {
            if (rc == SocratesGsiTimeout) lease->uncertain = 1;
            return rc;
        }
        lease->channels |= (uint8_t)(1u << i);
        if (!gsi_program(io, c->channel_reg, 0, c->channel_config, 0xff0000ffu) ||
            !gsi_program(io, c->channel_reg, 4, c->channel_length, UINT32_MAX) ||
            !gsi_program(io, c->channel_reg, 8, c->tre_iova, UINT32_MAX) ||
            !gsi_program(io, c->channel_reg, 12, 0, UINT32_MAX) ||
            !gsi_program(io, c->channel_reg, 0x48, c->channel_qos, 0x01003f0fu) ||
            !gsi_program(io, c->channel_reg, 0x4c, 0, UINT32_MAX) ||
            !gsi_program(io, c->channel_reg, 0x50, 0, UINT32_MAX) ||
            !gsi_program(io, c->channel_reg, 0x54, c->channel_scratch2, UINT32_MAX))
            return SocratesGsiReadback;
    }
    return SocratesGsiOk;
}

static int gsi_stop(const SocratesGsiIo *io, uint32_t reg)
{
    uint32_t state = gsi_state(io, reg);
    if (state == GsiStarted || state == GsiStopInProgress) {
        const int rc = gsi_command(io, reg, 0, GsiStop, state, GsiStopped);
        if (rc && gsi_state(io, reg) != GsiError) return rc;
        state = gsi_state(io, reg);
    }
    if (state == GsiStopped || state == GsiError) {
        io->wait(io->cookie);
        io->wait(io->cookie);
        return gsi_command(io, reg, 0, GsiReset, state, GsiAllocated);
    }
    return state == GsiAllocated ? SocratesGsiOk : SocratesGsiBusy;
}

int socrates_gsi_release(const SocratesGsiIo *io, const SocratesIpaGsiContext *plan, SocratesGsiLease *lease)
{
    if (lease->uncertain) return SocratesGsiTimeout;
    for (unsigned i = SocratesIpaGsiChannels; i > 0; --i) {
        const unsigned index = i - 1;
        const uint8_t bit = (uint8_t)(1u << index);
        if (lease->channels & bit) {
            const uint32_t reg = plan[index].channel_reg;
            int rc = lease->started & bit ? gsi_stop(io, reg) : SocratesGsiOk;
            if (!rc) rc = gsi_command(io, reg, 0, GsiDeallocate, GsiAllocated, 0);
            if (rc) {
                lease->uncertain = 1;
                return rc;
            }
            lease->channels &= (uint8_t)~bit;
            lease->started &= (uint8_t)~bit;
        }
        if (lease->events & bit) {
            const int rc = gsi_command(io, plan[index].event_reg, 1, GsiDeallocate, GsiAllocated, 0);
            if (rc) {
                lease->uncertain = 1;
                return rc;
            }
            lease->events &= (uint8_t)~bit;
        }
    }
    return SocratesGsiOk;
}

enum {
    IpaEndpointBase = 0x1000, IpaEndpointStride = 0x80, IpaAggregation = 0x24,
    IpaForceClose = 1u << 24,
    IpaAggregationFields = 0x1cfff7ff,
    IpaInlineChecksum = 1u << 1,
    IpaQmapHeader = 8u | (1u << 6),
    IpaGenericAggregation = 1u | (4u << 2) | (6u << 5) | (5u << 12),
};

typedef struct {
    uint8_t endpoint, offset;
    uint32_t mask, value;
} IpaEndpointRegister;

/* Non-coalesced Socrates map. Configure consumers before their producers.
 * Aggregation uses five ticks of Qtime pulse generator 0 (100 us per tick). */
static const IpaEndpointRegister ipa_endpoint_registers[] = {
    {IpaLanRx, 0x08, 0x37f, 0},
    {IpaLanRx, 0x10, 0xfbffffff, 0},
    {IpaLanRx, 0x14, 0xff7f3fff, 2u << 10},
    {IpaLanRx, 0x18, UINT32_MAX, 0},
    {IpaLanRx, IpaAggregation, IpaAggregationFields, IpaGenericAggregation},
    {IpaLanRx, 0x2c, 1, 0},
    {IpaLanRx, 0x38, 7, 0},
    {IpaLanRx, 0x40, 0x3ff, 1},

    {IpaWanRx, 0x08, 0x37f, IpaInlineChecksum},
    {IpaWanRx, 0x10, 0xfbffffff, IpaQmapHeader | (1u << 7) | (1u << 19) | (2u << 20)},
    {IpaWanRx, 0x14, 0xff7f3fff, (1u << 0) | (1u << 1) | (1u << 3)},
    {IpaWanRx, 0x18, UINT32_MAX, 0xff000000},
    {IpaWanRx, IpaAggregation, IpaAggregationFields, IpaGenericAggregation | (1u << 23)},
    {IpaWanRx, 0x2c, 1, 0},
    {IpaWanRx, 0x38, 7, 1},
    {IpaWanRx, 0x40, 0x3ff, 0},

    {IpaCommandTx, 0x08, 0x37f, 0},
    {IpaCommandTx, 0x0c, 3, 0},
    {IpaCommandTx, 0x10, 0xfbffffff, 0},
    {IpaCommandTx, 0x14, 0xff7f3fff, 0},
    {IpaCommandTx, 0x20, 0x6fffffff, 3u | (IpaLanRx << 4)},
    {IpaCommandTx, IpaAggregation, IpaAggregationFields, 0},
    {IpaCommandTx, 0x34, 0xffff7fff, 0},
    {IpaCommandTx, 0x38, 7, 0},
    {IpaCommandTx, 0x3c, 0xff, 0},
    {IpaCommandTx, 0x40, 0x3ff, 0},

    {IpaWanTx, 0x08, 0x37f, IpaInlineChecksum | (1u << 3)},
    {IpaWanTx, 0x0c, 3, 0},
    {IpaWanTx, 0x10, 0xfbffffff, IpaQmapHeader},
    {IpaWanTx, 0x14, 0xff7f3fff, 1},
    {IpaWanTx, 0x20, 0x6fffffff, 0},
    {IpaWanTx, IpaAggregation, IpaAggregationFields, 0},
    {IpaWanTx, 0x34, 0xffff7fff, 0},
    {IpaWanTx, 0x38, 7, 0},
    {IpaWanTx, 0x3c, 0xff, 4},
    {IpaWanTx, 0x40, 0x3ff, 1u | (IpaModemRx << 1)},
};
_Static_assert(sizeof ipa_endpoint_registers / sizeof ipa_endpoint_registers[0] ==
               SocratesIpaEndpointRegisters, "IPA endpoint snapshot size");

static uint32_t ipa_endpoint_offset(const IpaEndpointRegister *reg)
{
    return IpaEndpointBase + IpaEndpointStride * (uint32_t)reg->endpoint + reg->offset;
}

static int ipa_endpoint_write(const SocratesGsiIo *io, const IpaEndpointRegister *reg,
                              uint32_t previous, uint32_t fields)
{
    const uint32_t offset = ipa_endpoint_offset(reg);
    uint32_t value = (previous & ~reg->mask) | (fields & reg->mask);
    if (reg->offset == IpaAggregation) value &= ~(uint32_t)IpaForceClose;
    io->write(io->cookie, offset, value);
    const uint32_t observed = io->read(io->cookie, offset);
    if (observed == UINT32_MAX && (value != UINT32_MAX || io->read(io->cookie, 0) == UINT32_MAX))
        return 0;
    return (observed & reg->mask) == (value & reg->mask);
}

int socrates_ipa_configure_endpoints(const SocratesGsiIo *io, SocratesIpaEndpointState *state)
{
    if (state->written) return SocratesIpaEndpointBusy;
    const uint32_t flavor = io->read(io->cookie, 0);
    const unsigned tx_count = (flavor >> 8) & 0xffu;
    const unsigned rx_count = (flavor >> 16) & 0xffu;
    const unsigned rx_base = flavor >> 24;
    if (flavor == UINT32_MAX || tx_count <= IpaCommandTx || tx_count > rx_base ||
        rx_base > IpaLanRx || rx_base + rx_count <= IpaWanRx)
        return SocratesIpaEndpointUnavailable;

    for (unsigned i = 0; i < SocratesIpaEndpointRegisters; ++i) {
        const IpaEndpointRegister *reg = &ipa_endpoint_registers[i];
        state->saved[i] = io->read(io->cookie, ipa_endpoint_offset(reg));
        if (state->saved[i] == UINT32_MAX && reg->mask != UINT32_MAX)
            return SocratesIpaEndpointUnavailable;
    }
    for (unsigned i = 0; i < SocratesIpaEndpointRegisters; ++i) {
        const IpaEndpointRegister *reg = &ipa_endpoint_registers[i];
        state->written = i + 1;
        if (!ipa_endpoint_write(io, reg, state->saved[i], reg->value))
            return SocratesIpaEndpointReadback;
    }
    return SocratesIpaEndpointOk;
}

int socrates_ipa_restore_endpoints(const SocratesGsiIo *io, SocratesIpaEndpointState *state)
{
    while (state->written) {
        const unsigned i = state->written - 1;
        const IpaEndpointRegister *reg = &ipa_endpoint_registers[i];
        const uint32_t previous = io->read(io->cookie, ipa_endpoint_offset(reg));
        if (previous == UINT32_MAX && reg->mask != UINT32_MAX)
            return SocratesIpaEndpointReadback;
        if (!ipa_endpoint_write(io, reg, previous, state->saved[i]))
            return SocratesIpaEndpointReadback;
        state->written = i;
    }
    return SocratesIpaEndpointOk;
}

typedef struct {
    uint32_t offset, mask, value;
} IpaGlobalRegister;

#define IPA_GROUP_LIMITS(a, b, c, d) ((a) | ((b) << 8) | ((c) << 16) | ((d) << 24))
#define IPA_GROUP(offset, a, b, c, d) {offset, 0x3f3f3f3f, IPA_GROUP_LIMITS(a, b, c, d)}
enum {IpaXoDivider = 0x4b0};
static const IpaGlobalRegister ipa_global_registers[] = {
    {0x48, 0x180, 0x180},              /* GSI in-order restrictions */
    {0x70, 0xff, 0},                  /* QMB write limits */
    {0x74, 0xffff00ff, 0x8c},         /* QMB read limits */
    {0x4a8, 0x1ffff, 256},            /* Idle debounce */
    {IpaXoDivider, 0x800001ff, 0},    /* Disable before changing Qtime */
    {0x4ac, 0x1f1f00, (14u << 8) | (24u << 16)},
    {0x4b4, 0xfff, 3u | (4u << 3) | (5u << 6) | (5u << 9)},
    {IpaXoDivider, 0x800001ff, 191},  /* 19.2 MHz / 192 */
    {IpaXoDivider, 0x800001ff, 0x800000bf},

    /* Source groups 01, 23 and 45, by resource type. */
    IPA_GROUP(0x500, 3, 9, 4, 10),    IPA_GROUP(0x504, 0, 0, 0, 0), IPA_GROUP(0x508, 1, 63, 0, 63),
    IPA_GROUP(0x520, 9, 9, 12, 12),   IPA_GROUP(0x524, 0, 0, 0, 0), IPA_GROUP(0x528, 10, 10, 0, 0),
    IPA_GROUP(0x540, 9, 9, 24, 24),   IPA_GROUP(0x544, 0, 0, 0, 0), IPA_GROUP(0x548, 20, 20, 0, 0),
    IPA_GROUP(0x560, 0, 63, 0, 63),   IPA_GROUP(0x564, 0, 0, 0, 0), IPA_GROUP(0x568, 1, 63, 0, 63),
    IPA_GROUP(0x580, 22, 22, 16, 16), IPA_GROUP(0x584, 0, 0, 0, 0), IPA_GROUP(0x588, 16, 16, 0, 0),

    /* Destination groups 01, 23, 45 and 67. */
    IPA_GROUP(0x600, 6, 6, 5, 5),   IPA_GROUP(0x604, 0, 0, 0, 0),
    IPA_GROUP(0x608, 0, 0, 0, 0),   IPA_GROUP(0x60c, 39, 39, 0, 0),
    IPA_GROUP(0x620, 0, 3, 0, 3),   IPA_GROUP(0x624, 0, 0, 0, 0),
    IPA_GROUP(0x628, 0, 0, 0, 0),   IPA_GROUP(0x62c, 0, 0, 0, 0),
    IPA_GROUP(0x640, 0, 63, 0, 63), IPA_GROUP(0x644, 0, 0, 0, 0),
    IPA_GROUP(0x648, 0, 0, 0, 0),   IPA_GROUP(0x64c, 0, 0, 0, 0),
};
#undef IPA_GROUP
#undef IPA_GROUP_LIMITS
_Static_assert(sizeof ipa_global_registers / sizeof ipa_global_registers[0] ==
               SocratesIpaGlobalWrites, "IPA global snapshot size");

static int ipa_global_write(const SocratesGsiIo *io, const IpaGlobalRegister *reg,
                            uint32_t previous, uint32_t fields)
{
    io->write(io->cookie, reg->offset, (previous & ~reg->mask) | (fields & reg->mask));
    const uint32_t observed = io->read(io->cookie, reg->offset);
    return observed != UINT32_MAX && (observed & reg->mask) == (fields & reg->mask);
}

int socrates_ipa_configure_global(const SocratesGsiIo *io, SocratesIpaGlobalState *state, int apply)
{
    if (state->written) return SocratesIpaEndpointBusy;
    const uint32_t flavor = io->read(io->cookie, 0);
    if (!flavor || flavor == UINT32_MAX) return SocratesIpaEndpointUnavailable;

    for (unsigned i = 0; i < SocratesIpaGlobalWrites; ++i) {
        const IpaGlobalRegister *reg = &ipa_global_registers[i];
        /* The intermediate divider steps are only valid while applying. */
        if (!apply && reg->offset == IpaXoDivider && !(reg->value & 0x80000000u)) continue;
        const uint32_t previous = io->read(io->cookie, reg->offset);
        if (previous == UINT32_MAX) return SocratesIpaEndpointUnavailable;
        if (!apply) {
            if ((previous & reg->mask) != reg->value) return SocratesIpaEndpointReadback;
            continue;
        }
        state->saved[i] = previous;
        state->written = i + 1;
        if (!ipa_global_write(io, reg, previous, reg->value))
            return SocratesIpaEndpointReadback;
    }
    return SocratesIpaEndpointOk;
}

int socrates_ipa_restore_global(const SocratesGsiIo *io, SocratesIpaGlobalState *state)
{
    while (state->written) {
        const unsigned i = state->written - 1;
        const IpaGlobalRegister *reg = &ipa_global_registers[i];
        const uint32_t previous = io->read(io->cookie, reg->offset);
        if (previous == UINT32_MAX || !ipa_global_write(io, reg, previous, state->saved[i]))
            return SocratesIpaEndpointReadback;
        state->written = i;
    }
    return SocratesIpaEndpointOk;
}

enum {
    IpaLocalWindow = 0x5000,
    IpaHeaderInit = 0x09, IpaSharedCopy = 0x13,
    IpaV4RouteInit = 0x07, IpaV6RouteInit = 0x08,
    IpaV4FilterInit = 0x03, IpaV6FilterInit = 0x04,
    IpaRouteBytes = 19 * 8, IpaFilterBytes = 5 * 8, IpaFilterRegionBytes = 15 * 8,
    IpaHeader = 0x1708, IpaHeaderBytes = 0x420,
    IpaModemContext = 0x1b40, IpaModemContextBytes = 0xb20,
    IpaApContext = 0x2660, IpaApContextBytes = 0x200,
    IpaModemMemory = 0x3898, IpaModemMemoryBytes = 0xd48,
};

static void ipa_put_le(uint8_t *out, uint64_t value, unsigned bytes)
{
    for (unsigned i = 0; i < bytes; ++i) {
        out[i] = (uint8_t)value;
        value >>= 8;
    }
}

static uint8_t *ipa_command(uint8_t *dma, const SocratesIpaGsiRing *ring,
                           unsigned slot, unsigned opcode, int last)
{
    const uint32_t payload = ring->payload + slot * ring->stride;
    uint8_t *tre = dma + ring->tre + slot * SocratesIpaGsiElementBytes;
    ipa_put_le(tre, SocratesIpaDmaBase + payload, 8);
    ipa_put_le(tre + 8, opcode, 4);
    ipa_put_le(tre + 12, (3u << 16) | (last ? (1u << 9) : 1u), 4);
    for (unsigned i = 0; i < ring->stride; ++i) dma[payload + i] = 0;
    return dma + payload;
}

static void ipa_zero_command(uint8_t *payload, uint32_t offset, unsigned size, uint32_t zero)
{
    ipa_put_le(payload + 2, size, 2);
    ipa_put_le(payload + 4, offset, 2);
    ipa_put_le(payload + 8, zero, 8);
}

static void ipa_table_command(uint8_t *payload, uint32_t hash, uint32_t linear, unsigned bytes, uint32_t source)
{
    const uint64_t fields = bytes | ((uint64_t)hash << 12) |
        ((uint64_t)bytes << 28) | ((uint64_t)linear << 40);
    ipa_put_le(payload, source, 8);
    ipa_put_le(payload + 8, fields, 8);
    ipa_put_le(payload + 16, source, 8);
}

int socrates_ipa_prepare_tables(void *memory, size_t bytes, uint32_t shared_mem_size, uint32_t *packet_context)
{
    SocratesIpaDmaLayout layout;
    socrates_ipa_dma_layout(&layout);
    const uint32_t base = (shared_mem_size >> 16) * 8;
    const uint32_t size = (shared_mem_size & 0xffffu) * 8;
    const uint32_t end = IpaModemMemory + IpaModemMemoryBytes;
    if (!memory || !packet_context || base > IpaLocalWindow - end ||
        size < end || bytes < layout.mapped_bytes)
        return 0;

    uint8_t *dma = memory;
    const SocratesIpaGsiRing *ring = &layout.rings[0];
    const uint32_t zero = SocratesIpaDmaBase + layout.zero;
    const uint32_t table = SocratesIpaDmaBase + layout.table;
    for (unsigned i = 0; i < 0x1000; ++i) dma[layout.zero + i] = 0;
    ipa_put_le(dma + layout.table, 0, 8);
    ipa_put_le(dma + layout.table + 8, (1u << IpaWanTx) | (1u << 5) | (1u << 12) | (1u << 15), 8);
    for (unsigned i = 0; i < IpaRouteBytes / 8; ++i)
        ipa_put_le(dma + layout.table + 16 + i * 8, table, 8);

    uint8_t *header = ipa_command(dma, ring, 0, IpaHeaderInit, 0);
    ipa_put_le(header, zero, 8);
    ipa_put_le(header + 8, IpaHeaderBytes | ((base + IpaHeader) << 12), 4);
    ipa_zero_command(ipa_command(dma, ring, 1, IpaSharedCopy, 0), base + IpaModemContext, IpaModemContextBytes, zero);
    ipa_zero_command(ipa_command(dma, ring, 2, IpaSharedCopy, 0), base + IpaApContext, IpaApContextBytes, zero);
    ipa_zero_command(ipa_command(dma, ring, 3, IpaSharedCopy, 1), base + IpaModemMemory, IpaModemMemoryBytes, zero);

    ipa_table_command(ipa_command(dma, ring, 4, IpaV4RouteInit, 0), base + 0x1488, base + 0x1528, IpaRouteBytes, table + 16);
    ipa_table_command(ipa_command(dma, ring, 5, IpaV6RouteInit, 0), base + 0x15c8, base + 0x1668, IpaRouteBytes, table + 16);
    for (unsigned family = 0; family < 2; ++family) {
        const uint32_t hash = base + 0x1288u + family * 0x100u;
        const uint32_t linear = hash + 0x80u;
        const unsigned slot = 6 + family * 3;
        ipa_table_command(ipa_command(dma, ring, slot, family ? IpaV6FilterInit : IpaV4FilterInit, 0),
                          hash, linear, IpaFilterBytes, table + 8);
        ipa_zero_command(ipa_command(dma, ring, slot + 1, IpaSharedCopy, 0),
                         linear + IpaFilterBytes, IpaFilterRegionBytes - IpaFilterBytes, zero);
        ipa_zero_command(ipa_command(dma, ring, slot + 2, IpaSharedCopy, family != 0),
                         hash + IpaFilterBytes, IpaFilterRegionBytes - IpaFilterBytes, zero);
    }
    *packet_context = base + IpaModemContext;
    return 1;
}

enum {
    GsiChannelDb = 0x24000, GsiEventDb = 0x24800, GsiEventProducer = 0x10,
    GsiEventEot = 2, IpaPacketContext = 0x478, IpaPacketContextMask = 0x3ffff,
};

static int ipa_submit_batch(const SocratesGsiIo *io, const SocratesIpaGsiContext *cmd,
                            const uint8_t *ring, void (*sync_event)(const void *, size_t),
                            unsigned end, SocratesIpaTableRun *run)
{
    const unsigned channel = (cmd->channel_reg - GsiChBase) / GsiStride;
    const unsigned event = (cmd->event_reg - GsiEvBase) / GsiStride;
    const unsigned bytes = SocratesIpaGsiElementBytes;
    const uint32_t event_db = GsiEventDb + 8 * event;
    const uint32_t producer_reg = cmd->event_reg + GsiEventProducer;
    const uint32_t producer = cmd->event_iova + bytes * run->events;
    if (io->read(io->cookie, producer_reg) != producer) return SocratesGsiReadback;

    ++run->submitted;
    io->write(io->cookie, GsiChannelDb + 8 * channel + 4, 0u);
    io->write(io->cookie, GsiChannelDb + 8 * channel, cmd->tre_iova + bytes * end);
    for (unsigned i = 0; i <= 500; ++i) {
        const uint32_t next = io->read(io->cookie, producer_reg);
        if (next == producer + bytes) {
            const uint8_t *entry = ring + bytes * run->events;
            sync_event(entry, bytes);
            const uint64_t expected = cmd->tre_iova + bytes * (end - 1);
            uint64_t pointer = 0;
            for (unsigned b = 0; b < 8; ++b) pointer |= (uint64_t)entry[b] << (b * 8);
            if (pointer != expected || entry[11] != GsiEventEot || entry[15] != channel)
                return SocratesGsiReadback;
            ++run->events;
            ++run->batches;
            io->write(io->cookie, event_db + 4, 0u);
            io->write(io->cookie, event_db, producer);
            return SocratesGsiOk;
        }
        if (next != producer || gsi_state(io, cmd->channel_reg) != GsiStarted) return SocratesGsiReadback;
        if (i == 500) break;
        io->wait(io->cookie);
    }
    return SocratesGsiTimeout;
}

int socrates_ipa_submit_tables(const SocratesGsiIo *io, const SocratesGsiIo *ipa, const SocratesIpaGsiContext *cmd,
                               SocratesGsiLease *lease, const uint8_t *ring, void (*sync_event)(const void *, size_t),
                               uint32_t packet_context, SocratesIpaTableRun *run)
{
    if (lease->uncertain || lease->started || !(lease->channels & lease->events & 1u) ||
        run->submitted || run->context_written) return SocratesGsiBusy;
    const unsigned event = (cmd->event_reg - GsiEvBase) / GsiStride;
    io->write(io->cookie, GsiEventDb + 8 * event + 4, 0u);
    io->write(io->cookie, GsiEventDb + 8 * event,
              cmd->event_iova + cmd->event_length - SocratesIpaGsiElementBytes);
    int rc = gsi_command(io, cmd->channel_reg, 0, GsiStart, GsiAllocated, GsiStarted);
    if (rc) {
        if (rc == SocratesGsiTimeout) lease->uncertain = 1;
        return rc;
    }
    lease->started |= 1u;
    rc = ipa_submit_batch(io, cmd, ring, sync_event, SocratesIpaHeaderCommands, run);
    if (rc) return rc;

    const uint32_t previous = ipa->read(ipa->cookie, IpaPacketContext);
    if (previous == UINT32_MAX) return SocratesGsiReadback;
    run->previous_context = previous;
    run->context_written = 1;
    if (!gsi_program(ipa, 0, IpaPacketContext,
                     (previous & ~(uint32_t)IpaPacketContextMask) | packet_context, IpaPacketContextMask))
        return SocratesGsiReadback;

    return ipa_submit_batch(io, cmd, ring, sync_event, SocratesIpaHeaderCommands + SocratesIpaTableCommands, run);
}

int socrates_ipa_restore_packet_context(const SocratesGsiIo *io, SocratesIpaTableRun *run)
{
    if (!run->context_written) return SocratesGsiOk;
    const uint32_t previous = io->read(io->cookie, IpaPacketContext);
    if (previous == UINT32_MAX || !gsi_program(io, 0, IpaPacketContext,
        (previous & ~(uint32_t)IpaPacketContextMask) | (run->previous_context & IpaPacketContextMask),
        IpaPacketContextMask)) return SocratesGsiReadback;
    run->context_written = 0;
    return SocratesGsiOk;
}

static void ipa_rx_post(const SocratesIpaGsiRing *ring, uint8_t *dma, SocratesIpaSync clean,
                        SocratesIpaRxState *rx)
{
    uint8_t *tre = dma + ring->tre + SocratesIpaGsiElementBytes * rx->producer;
    const uint32_t addr = SocratesIpaDmaBase + ring->payload + ring->stride * rx->buffer;
    ipa_put_le(tre, addr, 8);
    ipa_put_le(tre + 8, ring->stride, 4);
    ipa_put_le(tre + 12, (2u << 16) | (1u << 9), 4);
    clean(tre, SocratesIpaGsiElementBytes);
    rx->producer = (rx->producer + 1) % ring->entries;
    rx->buffer = (rx->buffer + 1) % ring->buffers;
}

static uint32_t gsi_event_db(const SocratesIpaGsiContext *context)
{
    return GsiEventDb + 8 * ((context->event_reg - GsiEvBase) / GsiStride);
}

static void gsi_data_kick(const SocratesGsiIo *io, const SocratesIpaGsiRing *ring,
                         const SocratesIpaGsiContext *context, unsigned producer)
{
    io->write(io->cookie, GsiChannelDb + 8u * ring->channel + 4u, 0u);
    io->write(io->cookie, GsiChannelDb + 8u * ring->channel,
              context->tre_iova + SocratesIpaGsiElementBytes * producer);
}

static int gsi_data_start(const SocratesGsiIo *io, const SocratesIpaGsiContext *context,
                          SocratesGsiLease *lease, unsigned index)
{
    const uint8_t bit = (uint8_t)(1u << index);
    if (lease->uncertain || !(lease->channels & lease->events & bit) || (lease->started & bit))
        return SocratesGsiBusy;
    io->write(io->cookie, gsi_event_db(context) + 4u, 0u);
    io->write(io->cookie, gsi_event_db(context),
              context->event_iova + context->event_length - SocratesIpaGsiElementBytes);
    const int rc = gsi_command(io, context->channel_reg, 0, GsiStart, GsiAllocated, GsiStarted);
    if (rc) {
        if (rc == SocratesGsiTimeout) lease->uncertain = 1;
        return rc;
    }
    lease->started |= bit;
    return SocratesGsiOk;
}

int socrates_ipa_rx_start(const SocratesGsiIo *io, const SocratesIpaDmaLayout *layout,
                         const SocratesIpaGsiContext *plan, SocratesGsiLease *lease, unsigned index,
                         uint8_t *dma, SocratesIpaSync clean, SocratesIpaRxState *rx)
{
    if (index != 1 && index != 3) return SocratesGsiBusy;
    const SocratesIpaGsiRing *ring = &layout->rings[index];
    const SocratesIpaGsiContext *context = &plan[index];
    const int rc = gsi_data_start(io, context, lease, index);
    if (rc) return rc;
    *rx = (SocratesIpaRxState){0};
    for (unsigned i = 0; i < ring->buffers; ++i) ipa_rx_post(ring, dma, clean, rx);
    gsi_data_kick(io, ring, context, rx->producer);
    return SocratesGsiOk;
}

static int gsi_event_index(const SocratesGsiIo *io, const SocratesIpaGsiContext *context, unsigned *index)
{
    if (gsi_state(io, context->channel_reg) != GsiStarted) return 0;
    const uint32_t producer = io->read(io->cookie, context->event_reg + GsiEventProducer);
    if (producer < context->event_iova) return 0;
    const uint32_t delta = producer - context->event_iova;
    if (delta >= context->event_length || delta % SocratesIpaGsiElementBytes) return 0;
    *index = delta / SocratesIpaGsiElementBytes;
    return 1;
}

static int gsi_data_completion(const uint8_t *entry, uint32_t expected, unsigned channel)
{
    uint64_t pointer = 0;
    for (unsigned b = 0; b < 8; ++b) pointer |= (uint64_t)entry[b] << (8 * b);
    return pointer == expected && entry[15] == channel && entry[11] == GsiEventEot;
}

static void gsi_ack_data(const SocratesGsiIo *io, const SocratesIpaGsiContext *context, unsigned next, unsigned entries)
{
    const unsigned ack = (next + entries - 1) % entries;
    io->write(io->cookie, gsi_event_db(context) + 4u, 0u);
    io->write(io->cookie, gsi_event_db(context), context->event_iova + SocratesIpaGsiElementBytes * ack);
}

int socrates_ipa_rx_poll(const SocratesGsiIo *io, const SocratesIpaGsiRing *ring, const SocratesIpaGsiContext *context,
                        uint8_t *dma, SocratesIpaSync clean, SocratesIpaSync invalidate,
                        SocratesIpaRxState *rx, SocratesIpaReceive receive, void *cookie)
{
    unsigned next;
    if (!gsi_event_index(io, context, &next)) return SocratesGsiReadback;
    const unsigned pending = (next + ring->entries - rx->event) % ring->entries;
    if (pending > ring->buffers) return SocratesGsiReadback;
    for (unsigned i = 0; i < pending; ++i) {
        const unsigned bytes = SocratesIpaGsiElementBytes;
        const uint8_t *entry = dma + ring->event + bytes * rx->event;
        invalidate(entry, bytes);
        const unsigned length = (unsigned)entry[8] | ((unsigned)entry[9] << 8);
        if (!gsi_data_completion(entry, context->tre_iova + bytes * rx->consumer, ring->channel) ||
            length > ring->stride) return SocratesGsiReadback;
        if (length) {
            const uint8_t *payload = dma + ring->payload + ring->stride * rx->buffer;
            invalidate(payload, length);
            receive(cookie, payload, length);
        }
        ipa_rx_post(ring, dma, clean, rx);
        rx->consumer = (rx->consumer + 1) % ring->entries;
        rx->event = (rx->event + 1) % ring->entries;
    }
    if (pending) {
        gsi_ack_data(io, context, next, ring->entries);
        gsi_data_kick(io, ring, context, rx->producer);
    }
    return SocratesGsiOk;
}

enum {
    QmapHeaderBytes = 4, QmapV5HeaderBytes = 8, QmapNextHeader = 0x40,
    QmapControl = 0x80, QmapPadMask = 0x3f, QmapChecksumHeader = 4,
};

static unsigned ipa_be16(const uint8_t *p)
{
    return ((unsigned)p[0] << 8) | p[1];
}

static int ipa_ip_length_valid(const uint8_t *data, unsigned length)
{
    if (length < 20) return 0;
    const unsigned version = data[0] >> 4;
    if (version == 4) {
        const unsigned header = (data[0] & 15u) * 4;
        return header >= 20 && header <= length && ipa_be16(data + 2) == length;
    }
    return version == 6 && length >= 40 && ipa_be16(data + 4) == length - 40;
}

int socrates_ipa_qmap_receive(const uint8_t *frame, size_t bytes, SocratesIpaIpReceive receive, void *cookie)
{
    int packets = 0;
    while (bytes) {
        if (bytes < QmapHeaderBytes) return -1;
        const unsigned flags = frame[0];
        const unsigned payload = ipa_be16(frame + 2);
        const unsigned padding = flags & QmapPadMask;
        unsigned header = QmapHeaderBytes;
        if (flags & QmapNextHeader) {
            if (bytes < QmapV5HeaderBytes || frame[4] != QmapChecksumHeader) return -1;
            header = QmapV5HeaderBytes;
        }
        if (payload > bytes - header || padding > payload) return -1;
        if (!(flags & QmapControl)) {
            const unsigned length = payload - padding;
            if (!ipa_ip_length_valid(frame + header, length)) return -1;
            receive(cookie, frame[1], frame + header, length);
            ++packets;
        }
        frame += header + payload;
        bytes -= header + payload;
    }
    return packets;
}

int socrates_ipa_tx_start(const SocratesGsiIo *io, const SocratesIpaGsiContext *context,
                         SocratesGsiLease *lease, SocratesIpaTxState *tx)
{
    const int rc = gsi_data_start(io, context, lease, 2);
    if (!rc) *tx = (SocratesIpaTxState){0};
    return rc;
}

int socrates_ipa_tx_poll(const SocratesGsiIo *io, const SocratesIpaGsiRing *ring, const SocratesIpaGsiContext *context,
                        const uint8_t *dma, SocratesIpaSync invalidate, SocratesIpaTxState *tx)
{
    unsigned next;
    if (!gsi_event_index(io, context, &next)) return SocratesGsiReadback;
    const unsigned pending = (next + ring->entries - tx->consumer) % ring->entries;
    const unsigned outstanding = (tx->producer + ring->entries - tx->consumer) % ring->entries;
    if (pending > outstanding) return SocratesGsiReadback;
    for (unsigned i = 0; i < pending; ++i) {
        const unsigned slot = (tx->consumer + i) % ring->entries;
        const unsigned bytes = SocratesIpaGsiElementBytes;
        const uint8_t *entry = dma + ring->event + bytes * slot;
        invalidate(entry, bytes);
        if (!gsi_data_completion(entry, context->tre_iova + bytes * slot, ring->channel))
            return SocratesGsiReadback;
    }
    if (pending) {
        tx->consumer = next;
        gsi_ack_data(io, context, next, ring->entries);
    }
    return SocratesGsiOk;
}

int socrates_ipa_tx_send(const SocratesGsiIo *io, const SocratesIpaGsiRing *ring, const SocratesIpaGsiContext *context,
                        uint8_t *dma, SocratesIpaSync clean, SocratesIpaTxState *tx,
                        uint8_t mux, const uint8_t *packet, unsigned length)
{
    if (gsi_state(io, context->channel_reg) != GsiStarted) return SocratesGsiReadback;
    const unsigned next = (tx->producer + 1) % ring->entries;
    if (next == tx->consumer) return SocratesGsiBusy;
    if (!packet || length > ring->stride - (unsigned)QmapV5HeaderBytes ||
        !ipa_ip_length_valid(packet, length)) return SocratesGsiReadback;

    const unsigned bytes = SocratesIpaGsiElementBytes;
    const unsigned offset = ring->payload + tx->producer * ring->stride;
    uint8_t *frame = dma + offset;
    frame[0] = QmapNextHeader;
    frame[1] = mux;
    frame[2] = (uint8_t)(length >> 8);
    frame[3] = (uint8_t)length;
    ipa_put_le(frame + QmapHeaderBytes, QmapChecksumHeader, 4);
    for (unsigned i = 0; i < length; ++i) frame[QmapV5HeaderBytes + i] = packet[i];
    const unsigned frame_bytes = QmapV5HeaderBytes + length;
    clean(frame, frame_bytes);

    uint8_t *tre = dma + ring->tre + bytes * tx->producer;
    ipa_put_le(tre, SocratesIpaDmaBase + offset, 8);
    ipa_put_le(tre + 8, frame_bytes, 4);
    ipa_put_le(tre + 12, (2u << 16) | (1u << 9), 4);
    clean(tre, bytes);
    tx->producer = next;
    gsi_data_kick(io, ring, context, next);
    return SocratesGsiOk;
}

enum {
    IpaQmiRegister = 0x20, IpaQmiInitDriver = 0x21, IpaQmiInitIndication = 0x22,
    IpaQmiInstallFilter = 0x23, IpaQmiConfigReq = 0x27,
    IpaQmiDriverReady = 0x35, IpaQmiModemInstance = 0x201, IpaQmiTimeoutMs = 60000,
    IpaFilterSpecExBytes = 173, IpaFilterMaxRules = 64,
};

static void ipa_qmi_header(uint8_t *out, uint8_t type, uint16_t txn, uint16_t message, unsigned size)
{
    out[0] = type;
    ipa_put_le(out + 1, txn, 2);
    ipa_put_le(out + 3, message, 2);
    ipa_put_le(out + 5, size - QCOM_QMI_HEADER, 2);
}

static int ipa_qmi_result(QcomQrtr *router, uint32_t node, uint32_t port, uint8_t type,
                           uint16_t txn, uint16_t message)
{
    uint8_t data[14] = {0};
    ipa_qmi_header(data, type, txn, message, sizeof data);
    data[7] = 2;
    data[8] = 4;
    return qcom_qrtr_send_data(router, SocratesIpaQmiPort, node, port, data, sizeof data);
}

/* Attach before HELLO. The modem calls our server from a different port
 * than the one it advertises for the INIT_DRIVER request. */
static void ipa_peer_event(void *owner, QcomQrtr *q, uint32_t service, uint32_t instance,
                           uint32_t node, uint32_t port, int added)
{
    (void)q;
    SocratesIpaQmi *a = owner;
    if (a->failed || !a->peer_seen || node != a->remote_node) return;
    int match = service == SocratesIpaQmiService && instance == IpaQmiModemInstance;
    if ((port == a->remote_port && (!added || !match)) ||
        (port != a->remote_port && added && match)) a->failed = IpaQmiPeerChanged;
}

int socrates_ipa_qmi_attach(SocratesIpaQmi *a, QcomQrtr *q, const uint32_t *session)
{
    if (!a || !q || !session || q->hello_sent || q->hello_received || q->service_hook ||
        q->local_count > QCOM_QRTR_MAX_LOCAL - 2) return -1;
    for (unsigned i = 0; i < q->local_count; ++i)
        if (q->local[i].port == SocratesIpaQmiPort || q->local[i].port == SocratesIpaQmiClient) return -1;
    *a = (SocratesIpaQmi){.session = session, .generation = *session};
    if (qcom_qrtr_add_client(q, SocratesIpaQmiClient, socrates_ipa_qmi_receive, a) ||
        qcom_qrtr_add_service(q, SocratesIpaQmiService, SocratesIpaQmiHost, SocratesIpaQmiPort,
                              socrates_ipa_qmi_receive, a)) return -1;
    qcom_qrtr_set_service_hook(q, ipa_peer_event, a);
    return 0;
}

/* Reject truncated TLVs and ambiguous result codes, including trailing junk. */
static int ipa_qmi_fields(const QcomQmiMessage *m, const uint8_t **result)
{
    unsigned at = 0;
    while (at < m->length) {
        const uint8_t *v = m->tlvs + at;
        if (m->length - at < 3) return 0;
        const unsigned n = v[1] | ((unsigned)v[2] << 8);
        at += 3;
        if (n > m->length - at) return 0;
        if (m->type == QCOM_QMI_RESPONSE && v[0] == 2) {
            if (*result || n != 4) return 0;
            *result = v + 3;
        }
        at += n;
    }
    return 1;
}

void socrates_ipa_qmi_receive(void *owner, QcomQrtr *router, uint32_t port, uint32_t node,
                             uint32_t from, const uint8_t *data, uint32_t size)
{
    SocratesIpaQmi *qmi = owner;
    QcomQmiMessage m;
    const uint8_t *result = 0;
    if (!qmi->session || *qmi->session != qmi->generation || qmi->failed || !router->hello_received ||
        node != router->remote_node || !from || from >= QCOM_QRTR_PORT_CTRL ||
        qcom_qmi_parse(data, size, &m) || m.length != size - QCOM_QMI_HEADER ||
        !ipa_qmi_fields(&m, &result)) return;
    if (m.type == QCOM_QMI_REQUEST && port == SocratesIpaQmiPort) {
        if (m.message == IpaQmiConfigReq && qmi->indication_port == from) {
            qmi->other = m.message;
            (void)ipa_qmi_result(router, node, from, QCOM_QMI_RESPONSE, m.transaction, m.message);
            return;
        }
        if (m.message == IpaQmiInstallFilter && qmi->indication_port == from) {
            qmi->other = m.message;
            uint32_t spec_len = 0;
            const uint8_t *spec = qcom_qmi_tlv(&m, 0x15, &spec_len);
            uint8_t count = 0;
            if (spec) {
                if (!spec_len || spec[0] > IpaFilterMaxRules ||
                    spec_len != 1u + (uint32_t)spec[0] * IpaFilterSpecExBytes)
                    return;
                count = spec[0];
            }
            uint8_t reply[18 + 4 * IpaFilterMaxRules] = {0};
            const unsigned total = 18u + 4u * count;
            ipa_qmi_header(reply, QCOM_QMI_RESPONSE, m.transaction, m.message, total);
            reply[7] = 2;
            reply[8] = 4;
            reply[14] = 0x11;
            ipa_put_le(reply + 15, 1u + 4u * count, 2);
            reply[17] = count;
            for (unsigned i = 0; i < count; ++i) {
                const uint8_t *rule = spec + 1u + i * IpaFilterSpecExBytes;
                uint32_t rid = 0;
                for (unsigned b = 0; b < 4; ++b) {
                    reply[18u + 4u * i + b] = rule[168u + b];
                    rid |= (uint32_t)rule[168u + b] << (8u * b);
                }
                qmi->filter_rules[i] = rid;
            }
            qmi->filter_count = count;
            if (count) {
                qmi->filter_pending = 1;
                qmi->filter_sent = 0;
                qmi->filter_acked = 0;
                qmi->filter_error = 0;
            }
            (void)qcom_qrtr_send_data(router, SocratesIpaQmiPort, node, from, reply, total);
            return;
        }
        if (m.message != IpaQmiRegister && m.message != IpaQmiDriverReady) {
            qmi->other = m.message;
            return;
        }
        if (m.message == IpaQmiRegister && qmi->indication_port && qmi->indication_port != from) {
            qmi->failed = IpaQmiPeerChanged;
            return;
        }

        if (ipa_qmi_result(router, node, from, QCOM_QMI_RESPONSE, m.transaction, m.message)) return;
        if (m.message == IpaQmiRegister) {
            qmi->indication_node = node;
            qmi->indication_port = from;
        } else {
            qmi->uc_ready = 1;
        }
    } else if (port == SocratesIpaQmiClient && m.type == QCOM_QMI_RESPONSE && m.message == IpaQmiInitDriver && qmi->sent &&
               !qmi->modem_ready && !qmi->failed && m.transaction == qmi->transaction &&
               node == qmi->remote_node && from == qmi->remote_port) {
        if (!result) return;
        qmi->error = (uint16_t)(result[2] | (result[3] << 8));
        if (result[0] || result[1] || qmi->error) qmi->failed = IpaQmiRejected;
        else qmi->modem_ready = 1;
    } else if (port == SocratesIpaQmiClient && m.type == QCOM_QMI_RESPONSE && m.message == 0x24u && qmi->filter_sent &&
               !qmi->filter_acked && !qmi->failed && m.transaction == 2u &&
               node == qmi->remote_node && from == qmi->remote_port) {
        if (!result) return;
        qmi->filter_error = (uint16_t)(result[2] | (result[3] << 8));
        if (!result[0] && !result[1] && !qmi->filter_error) qmi->filter_acked = 1;
    }
}

static unsigned ipa_qmi_init_request(uint8_t *data, uint32_t base, uint16_t txn, uint32_t stats_pa)
{
    const struct {uint8_t type, bytes; uint32_t first, second;} fields[] = {
        {0x10, 4, 3, 0},                                         /* AP platform */
        {0x11, 8, base + IpaHeader, base + IpaHeader + 0x23f},    /* Modem header range */
        {0x12, 8, base + 0x1528, 10}, {0x13, 8, base + 0x1668, 10},
        {0x14, 4, base + 0x1308, 0}, {0x15, 4, base + 0x1408, 0},
        {0x16, 8, base + IpaModemMemory, IpaModemMemoryBytes},
        {0x17, 4, IpaWanRx, 0},
        {0x19, 8, base + IpaModemContext, base + IpaApContext - 1},
        {0x1b, 8, base + 0x1488, 10}, {0x1c, 8, base + 0x15c8, 10},
        {0x1d, 4, base + 0x1288, 0}, {0x1e, 4, base + 0x1388, 0},
        {0x1f, 4, base + 0x2868, 0}, {0x20, 4, 0x60, 0},
        {0x21, 4, base + 0x3870, 0}, {0x22, 4, 0x20, 0},
        {0x23, 10, base + 0x2cd0, 0x340}, /* hardware filter stats */
        {0x24, 8, 0, 0xb000}, /* socrates ipa-q6-smem-size */
        {0x25, 8, stats_pa, 0x800},
    };
    unsigned at = QCOM_QMI_HEADER;
    for (unsigned i = 0; i < sizeof fields / sizeof fields[0]; ++i) {
        if (fields[i].type == 0x25 && !stats_pa) continue;
        const unsigned count = fields[i].bytes;
        data[at] = fields[i].type;
        ipa_put_le(data + at + 1, count, 2);
        ipa_put_le(data + at + 3, fields[i].first, 4);
        if (count >= 8) ipa_put_le(data + at + 7, fields[i].second, 4);
        if (count == 10) {data[at + 11] = 0x80; data[at + 12] = 0xb3;}
        at += 3 + count;
    }
    ipa_qmi_header(data, QCOM_QMI_REQUEST, txn, IpaQmiInitDriver, at);
    return at;
}

int socrates_ipa_qmi_poll(SocratesIpaQmi *qmi, QcomQrtr *router, uint32_t packet_context, uint64_t now_ms)
{
    if (!qmi->session || *qmi->session != qmi->generation || !router->hello_received || router->remote_overflow) {
        if (!qmi->failed || qmi->failed == IpaQmiPeerChanged) qmi->failed = IpaQmiSessionLost;
        return -1;
    }
    if (qmi->failed) return -1;
    if (packet_context < IpaModemContext || (packet_context & 7) ||
             packet_context - IpaModemContext > IpaLocalWindow - IpaModemMemory - IpaModemMemoryBytes)
        qmi->failed = IpaQmiBadContext;
    else if (!qmi->indicated && qmi->deadline_ms && now_ms >= qmi->deadline_ms)
        qmi->failed = IpaQmiTimeout;
    if (qmi->failed) return -1;
    if (!qmi->deadline_ms) qmi->deadline_ms = now_ms + IpaQmiTimeoutMs;

    uint32_t peer = 0;
    const uint32_t node = router->remote_node;
    for (unsigned i = 0; i < router->remote_count; ++i) {
        const uint32_t port = router->remote[i].port;
        if (router->remote[i].service != SocratesIpaQmiService ||
            router->remote[i].instance != IpaQmiModemInstance ||
            router->remote[i].node != node || !port || port >= QCOM_QRTR_PORT_CTRL) continue;
        if (peer && peer != port) qmi->failed = IpaQmiPeerChanged;
        peer = port;
    }
    if (qmi->peer_seen && (peer != qmi->remote_port || node != qmi->remote_node))
        qmi->failed = IpaQmiPeerChanged;
    if (qmi->failed) return -1;
    if (!peer) return 0;
    qmi->remote_node = node;
    qmi->remote_port = peer;
    qmi->peer_seen = 1;
    if (!qmi->indication_port) return 0;
    if (!qmi->sent) {
        uint8_t data[256];
        qmi->transaction = 1;
        const unsigned bytes = ipa_qmi_init_request(data, packet_context - IpaModemContext, qmi->transaction, qmi->stats_pa);
        if (!qcom_qrtr_send_data(router, SocratesIpaQmiClient, node, peer, data, bytes)) qmi->sent = 1;
    }
    if (!qmi->indicated && qmi->modem_ready && qmi->uc_ready &&
        !ipa_qmi_result(router, node, qmi->indication_port, QCOM_QMI_INDICATION, 0, IpaQmiInitIndication))
        qmi->indicated = 1;
    if (qmi->indicated && qmi->filter_pending && !qmi->filter_sent && qmi->filter_count &&
        qmi->filter_count <= IpaFilterMaxRules) {
        uint8_t notif[27 + 4 * IpaFilterMaxRules] = {0};
        const unsigned count = qmi->filter_count;
        const unsigned total = 27u + 4u * count;
        ipa_qmi_header(notif, QCOM_QMI_REQUEST, 2u, 0x24u, total);
        notif[7] = 1; notif[8] = 4; ipa_put_le(notif + 10, 2u, 4);
        notif[14] = 2; notif[15] = 2; ipa_put_le(notif + 17, 0u, 2);
        notif[19] = 3; notif[20] = 1; notif[22] = 0;
        notif[23] = 0x17; ipa_put_le(notif + 24, 1u + 4u * count, 2);
        notif[26] = (uint8_t)count;
        for (unsigned i = 0; i < count; ++i) ipa_put_le(notif + 27u + 4u * i, qmi->filter_rules[i], 4);
        if (!qcom_qrtr_send_data(router, SocratesIpaQmiClient, node, peer, notif, total))
            qmi->filter_sent = 1;
    }
    return qmi->indicated;
}
