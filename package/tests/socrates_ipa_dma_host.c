/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <assert.h>
#include <stdio.h>
#include "../SocratesIpaDma.h"

static uint64_t tables[SocratesIpaDmaTableBytes / sizeof(uint64_t)];
static const uint64_t table_base = 0x90000000, data_base = 0x92000000;
static const uint64_t phys_mask = UINT64_C(0x0000fffffffff000);

static uint64_t lookup(uint64_t iova, const ArmSmmu4KResult *result)
{
    size_t table = 0;
    for (unsigned level = result->start_level; level <= 3; ++level) {
        const uint64_t entry = tables[table * 512 + ((iova >> (39 - 9 * level)) & 511)];
        if (!entry) return 0;
        assert((entry & 3) == 3);
        if (level == 3) return entry;
        assert((entry & phys_mask) >= table_base);
        table = ((entry & phys_mask) - table_base) / 4096;
        assert(table < result->table_pages);
    }
    return 0;
}

typedef struct {
    uint32_t regs[0x26000 / 4];
    uint32_t fail_command, fail_readback, commands;
    const SocratesIpaGsiContext *command;
    uint8_t completion[32];
    unsigned submitted, corrupt, acked, timeout_batch;
} GsiFixture;

static GsiFixture gsi;

static uint32_t gsi_read(void *context, uint32_t reg)
{
    GsiFixture *f = context;
    return f->regs[reg / 4];
}

static void gsi_write(void *context, uint32_t reg, uint32_t value)
{
    GsiFixture *f = context;
    if (f->command && reg == 0x24060) {
        const unsigned index = f->submitted++;
        assert(index < 2);
        assert(value == f->command->tre_iova + (index ? 192u : 64u));
        if (f->timeout_batch == index + 1) return;
        const uint32_t ptr = value - 16 + (f->corrupt ? 16u : 0u);
        for (unsigned i = 0; i < 4; ++i) f->completion[index * 16 + i] = (uint8_t)(ptr >> (8 * i));
        f->completion[index * 16 + 11] = 2;
        f->completion[index * 16 + 15] = 12;
        f->regs[(f->command->event_reg + 0x10) / 4] += 16;
        return;
    }
    if (f->command && reg == 0x24800 + 8 * ((f->command->event_reg - 0x1c000) / 0x80)) {
        const uint32_t expected = f->acked
            ? f->command->event_iova + 16 * (f->acked - 1)
            : f->command->event_iova + f->command->event_length - 16;
        assert(value == expected);
        ++f->acked;
        return;
    }
    if (reg == 0x25008 || reg == 0x25010) {
        const uint32_t id = value & 0xffu;
        const uint32_t base = reg == 0x25008 ? 0x14000u : 0x1c000u;
        const unsigned states[] = {[0] = 1, [1] = 2, [2] = 3, [9] = 1, [10] = 0};
        assert((value >> 24) <= 10);
        if (++f->commands != f->fail_command)
            f->regs[(base + id * 0x80u) / 4] = states[value >> 24] << 20;
        return;
    }
    if (reg == f->fail_readback) return;
    const uint32_t state = f->regs[reg / 4] & 0xf00000u;
    f->regs[reg / 4] = reg % 0x80u == 0 ? state | value : value;
}

static void gsi_wait(void *context) {(void)context;}

static void check_leases(const SocratesIpaGsiContext *plan)
{
    const SocratesGsiIo io = {&gsi, gsi_read, gsi_write, gsi_wait};
    SocratesGsiLease lease = {0};
    gsi.regs[plan[2].channel_reg / 4] = 1u << 20;
    assert(socrates_gsi_allocate(&io, plan, &lease) == SocratesGsiBusy && !gsi.commands);
    gsi.regs[plan[2].channel_reg / 4] = 0;
    assert(socrates_gsi_allocate(&io, plan, &lease) == SocratesGsiOk);
    assert(lease.channels == 15 && lease.events == 15 && gsi.commands == 8);
    assert(socrates_gsi_release(&io, plan, &lease) == SocratesGsiOk);
    assert(!lease.channels && !lease.events && gsi.commands == 16);

    gsi.fail_readback = plan[1].channel_reg + 8;
    gsi.regs[gsi.fail_readback / 4] = 0;
    assert(socrates_gsi_allocate(&io, plan, &lease) == SocratesGsiReadback);
    assert(lease.channels == 3 && lease.events == 3 && !lease.uncertain);
    assert(socrates_gsi_release(&io, plan, &lease) == SocratesGsiOk);
    gsi.fail_readback = 0;

    gsi.fail_command = gsi.commands + 2;
    assert(socrates_gsi_allocate(&io, plan, &lease) == SocratesGsiTimeout);
    assert(lease.events == 1 && !lease.channels && lease.uncertain);
    const unsigned commands = gsi.commands;
    assert(socrates_gsi_release(&io, plan, &lease) == SocratesGsiTimeout);
    assert(gsi.commands == commands);
}

typedef struct {
    uint32_t regs[0x2000 / 4];
    uint32_t fail, writes;
    uint32_t xo_values[8];
    unsigned xo_writes;
} IpaFixture;

static uint32_t endpoint_read(void *cookie, uint32_t reg)
{
    IpaFixture *f = cookie;
    return f->regs[reg / 4];
}

static void endpoint_write(void *cookie, uint32_t reg, uint32_t value)
{
    IpaFixture *f = cookie;
    const uint32_t endpoint = (reg - 0x1000u) / 0x80u;
    assert(endpoint == 2 || endpoint == 14 || endpoint == 17 || endpoint == 24);
    if (reg % 0x80u == 0x24u) assert(!(value & (1u << 24)));
    ++f->writes;
    if (reg != f->fail) f->regs[reg / 4] = value;
}

static void check_endpoints(void)
{
    IpaFixture f = {0};
    const SocratesGsiIo io = {&f, endpoint_read, endpoint_write, NULL};
    SocratesIpaEndpointState state = {0};
    assert(socrates_ipa_configure_endpoints(&io, &state) == SocratesIpaEndpointUnavailable);
    assert(!f.writes);
    f.regs[0] = 0x100f1020;
    const uint32_t lan = 0x1880, cmd = 0x1700, tx = 0x1100, rx = 0x1c00;
    f.regs[(tx + 8) / 4] = 0x80000100;
    f.regs[(rx + 0x24) / 4] = 1u << 24;
    f.regs[(rx + 0x18) / 4] = UINT32_MAX;
    assert(socrates_ipa_configure_endpoints(&io, &state) == SocratesIpaEndpointOk);
    assert(state.written == SocratesIpaEndpointRegisters);
    assert(socrates_ipa_configure_endpoints(&io, &state) == SocratesIpaEndpointBusy);
    assert(endpoint_read(&f, lan + 0x14) == 0x800 && endpoint_read(&f, lan + 0x40) == 1);
    assert(endpoint_read(&f, cmd + 0x20) == 0x113);
    assert(endpoint_read(&f, tx + 8) == 0x8000000a && endpoint_read(&f, tx + 0x40) == 45);
    assert(endpoint_read(&f, rx + 0x10) == 0x2800c8 && endpoint_read(&f, rx + 0x24) == 0x8050d1);
    assert(socrates_ipa_restore_endpoints(&io, &state) == SocratesIpaEndpointOk);
    assert(!state.written && endpoint_read(&f, tx + 8) == 0x80000100);
    assert(!endpoint_read(&f, rx + 0x24));
    assert(endpoint_read(&f, rx + 0x18) == UINT32_MAX);

    f.fail = rx + 0x10;
    assert(socrates_ipa_configure_endpoints(&io, &state) == SocratesIpaEndpointReadback);
    assert(state.written == 10 && !endpoint_read(&f, cmd + 0x20));
    assert(socrates_ipa_restore_endpoints(&io, &state) == SocratesIpaEndpointOk);
    assert(!state.written && !endpoint_read(&f, lan + 0x40));

    f.fail = 0;
    assert(socrates_ipa_configure_endpoints(&io, &state) == SocratesIpaEndpointOk);
    f.fail = tx + 0x40;
    assert(socrates_ipa_restore_endpoints(&io, &state) == SocratesIpaEndpointReadback);
    assert(state.written == SocratesIpaEndpointRegisters);
    f.fail = 0;
    assert(socrates_ipa_restore_endpoints(&io, &state) == SocratesIpaEndpointOk && !state.written);
}

static void global_write(void *cookie, uint32_t reg, uint32_t value)
{
    IpaFixture *f = cookie;
    assert(reg < 0x1000 && reg >= 0x48);
    if (reg == 0x4ac || reg == 0x4b4) assert(!(f->regs[0x4b0 / 4] & 0x80000000u));
    if (reg == 0x4b0) {
        assert(f->xo_writes < sizeof f->xo_values / sizeof f->xo_values[0]);
        f->xo_values[f->xo_writes++] = value;
    }
    ++f->writes;
    if (reg != f->fail) f->regs[reg / 4] = value;
}

static void check_global(void)
{
    IpaFixture f = {0};
    const SocratesGsiIo io = {&f, endpoint_read, global_write, NULL};
    SocratesIpaGlobalState state = {0}, observer = {0};
    assert(socrates_ipa_configure_global(&io, &state, 1) == SocratesIpaEndpointUnavailable);
    f.regs[0] = 0x100f1020;
    f.regs[0x4b0 / 4] = 0x80100042;
    f.regs[0x500 / 4] = 0x80000000;
    assert(socrates_ipa_configure_global(&io, &observer, 0) == SocratesIpaEndpointReadback);
    assert(!f.writes && !observer.written);
    assert(socrates_ipa_configure_global(&io, &state, 1) == SocratesIpaEndpointOk);
    assert(f.xo_writes == 3);
    assert(f.xo_values[0] == 0x00100000 && f.xo_values[1] == 0x001000bf &&
           f.xo_values[2] == 0x801000bf);
    assert(endpoint_read(&f, 0x500) == 0x8a040903 && endpoint_read(&f, 0x60c) == 0x2727);
    assert(socrates_ipa_configure_global(&io, &observer, 0) == SocratesIpaEndpointOk);
    assert(f.writes == SocratesIpaGlobalWrites && !observer.written);

    f.fail = 0x500;
    assert(socrates_ipa_restore_global(&io, &state) == SocratesIpaEndpointReadback);
    assert(state.written == 10 && f.xo_writes == 3);
    f.fail = 0;
    assert(socrates_ipa_restore_global(&io, &state) == SocratesIpaEndpointOk);
    assert(!state.written && endpoint_read(&f, 0x4b0) == 0x80100042);
    assert(endpoint_read(&f, 0x500) == 0x80000000);
    assert(f.xo_values[3] == 0x001000bf && f.xo_values[4] == 0x00100000 &&
           f.xo_values[5] == 0x80100042);

    f.fail = 0x4ac;
    f.xo_writes = 0;
    assert(socrates_ipa_configure_global(&io, &state, 1) == SocratesIpaEndpointReadback);
    assert(state.written == 6 && f.xo_writes == 1);
    assert(socrates_ipa_restore_global(&io, &state) == SocratesIpaEndpointOk);
    assert(!state.written && endpoint_read(&f, 0x4b0) == 0x80100042);
}

static uint8_t table_dma[SocratesIpaDmaBytes];

static uint64_t read_le(const uint8_t *p, unsigned bytes)
{
    uint64_t value = 0;
    for (unsigned i = 0; i < bytes; ++i) value |= (uint64_t)p[i] << (8 * i);
    return value;
}

static void rx_sync(const void *data, size_t bytes)
{
    const uint8_t *p = data;
    assert(p >= table_dma && p + bytes <= table_dma + sizeof table_dma);
}

static void rx_count(void *cookie, const uint8_t *data, unsigned bytes)
{
    unsigned *count = cookie;
    assert(bytes == 1 && data[0] == (uint8_t)*count);
    ++*count;
}

static void qmap_count(void *cookie, uint8_t mux, const uint8_t *data, unsigned bytes)
{
    unsigned *count = cookie;
    assert(mux == 7 && bytes == 20 && data[0] == 0x45);
    ++*count;
}

static void check_tx(const SocratesIpaDmaLayout *layout, const SocratesIpaGsiContext *plan)
{
    gsi = (GsiFixture){0};
    const SocratesGsiIo io = {&gsi, gsi_read, gsi_write, gsi_wait};
    SocratesGsiLease lease = {0};
    SocratesIpaTxState tx = {0};
    const SocratesIpaGsiRing *ring = &layout->rings[2];
    const SocratesIpaGsiContext *context = &plan[2];
    const uint8_t ip[20] = {0x45, 0, 0, 20};
    assert(socrates_gsi_allocate(&io, plan, &lease) == SocratesGsiOk);
    assert(socrates_ipa_tx_start(&io, context, &lease, &tx) == SocratesGsiOk);
    for (unsigned i = 0; i + 1 < ring->entries; ++i)
        assert(socrates_ipa_tx_send(&io, ring, context, table_dma, rx_sync, &tx, 7, ip, sizeof ip) == SocratesGsiOk);
    const uint32_t doorbell = gsi_read(&gsi, 0x24058);
    assert(socrates_ipa_tx_send(&io, ring, context, table_dma, rx_sync, &tx, 7, ip, sizeof ip) == SocratesGsiBusy);
    assert(gsi_read(&gsi, 0x24058) == doorbell);
    const uint8_t *frame = table_dma + ring->payload;
    assert(read_le(frame, 8) == UINT64_C(0x0414000740));
    unsigned received = 0;
    assert(socrates_ipa_qmap_receive(frame, 28, qmap_count, &received) == 1 && received == 1);
    assert(socrates_ipa_qmap_receive(frame, 27, qmap_count, &received) == -1 && received == 1);

    uint8_t *entry = table_dma + ring->event;
    for (unsigned i = 0; i < 16; ++i) entry[i] = 0;
    for (unsigned i = 0; i < 4; ++i) entry[i] = (uint8_t)(context->tre_iova >> (8 * i));
    entry[11] = 2;
    entry[15] = ring->channel;
    gsi.regs[(context->event_reg + 0x10) / 4] = context->event_iova + 16;
    assert(socrates_ipa_tx_poll(&io, ring, context, table_dma, rx_sync, &tx) == SocratesGsiOk);
    assert(tx.consumer == 1);
    assert(socrates_ipa_tx_send(&io, ring, context, table_dma, rx_sync, &tx, 7, ip, sizeof ip) == SocratesGsiOk);
    assert(tx.producer == 0 && gsi_read(&gsi, 0x24058) == context->tre_iova);
    assert(read_le(table_dma + ring->tre + 16u * (ring->entries - 1u), 8) ==
           SocratesIpaDmaBase + ring->payload + (ring->entries - 1u) * ring->stride);
    assert(socrates_gsi_release(&io, plan, &lease) == SocratesGsiOk);
}

static void check_rx(const SocratesIpaDmaLayout *layout, const SocratesIpaGsiContext *plan, unsigned index)
{
    gsi = (GsiFixture){0};
    const SocratesGsiIo io = {&gsi, gsi_read, gsi_write, gsi_wait};
    SocratesGsiLease lease = {0};
    SocratesIpaRxState rx = {0};
    assert(socrates_gsi_allocate(&io, plan, &lease) == SocratesGsiOk);
    assert(socrates_ipa_rx_start(&io, layout, plan, &lease, 2, table_dma, rx_sync, &rx) == SocratesGsiBusy);
    const SocratesIpaGsiRing *ring = &layout->rings[index];
    const SocratesIpaGsiContext *context = &plan[index];
    const uint32_t ch_db = 0x24000 + 8u * ring->channel;
    const uint32_t ev_db = 0x24800 + 8 * ((context->event_reg - 0x1c000) / 0x80);
    const uint32_t rp = context->event_reg + 0x10;
    assert(socrates_ipa_rx_start(&io, layout, plan, &lease, index, table_dma, rx_sync, &rx) == SocratesGsiOk);
    assert(lease.started == (1u << index) && rx.producer == ring->buffers);
    assert(gsi_read(&gsi, ch_db) == context->tre_iova + 16u * ring->buffers);
    assert(gsi_read(&gsi, ev_db) == context->event_iova + context->event_length - 16);

    unsigned seen = 0;
    for (unsigned i = 0; i < 2u * ring->entries + 1; ++i) {
        const unsigned slot = i % ring->entries;
        const unsigned buffer = i % ring->buffers;
        const uint32_t tre = context->tre_iova + 16 * slot;
        uint8_t *entry = table_dma + ring->event + 16 * slot;
        for (unsigned b = 0; b < 16; ++b) entry[b] = 0;
        for (unsigned b = 0; b < 4; ++b) entry[b] = (uint8_t)(tre >> (8 * b));
        entry[8] = 1;
        entry[11] = 2;
        entry[15] = ring->channel;
        table_dma[ring->payload + ring->stride * buffer] = (uint8_t)i;
        gsi.regs[rp / 4] = context->event_iova + 16 * ((slot + 1) % ring->entries);
        const unsigned repost = rx.producer;
        assert(socrates_ipa_rx_poll(&io, ring, context, table_dma, rx_sync, rx_sync, &rx, rx_count, &seen) == SocratesGsiOk);
        assert(seen == i + 1 && rx.event == rx.consumer && rx.event == (slot + 1) % ring->entries);
        assert(read_le(table_dma + ring->tre + 16 * repost, 8) ==
               SocratesIpaDmaBase + ring->payload + ring->stride * buffer);
        assert(gsi_read(&gsi, ev_db) == context->event_iova + 16 * slot);
        assert(gsi_read(&gsi, ch_db) == context->tre_iova + 16 * rx.producer);
    }

    gsi.regs[rp / 4] = context->event_iova + 1;
    assert(socrates_ipa_rx_poll(&io, ring, context, table_dma, rx_sync, rx_sync, &rx, rx_count, &seen) == SocratesGsiReadback);
    const uint32_t doorbell = gsi_read(&gsi, ev_db);
    gsi.regs[rp / 4] = context->event_iova + 16 * (rx.event + 1);
    uint8_t *entry = table_dma + ring->event + 16 * rx.event;
    entry[15] = 12;
    assert(socrates_ipa_rx_poll(&io, ring, context, table_dma, rx_sync, rx_sync, &rx, rx_count, &seen) == SocratesGsiReadback);
    assert(seen == 2u * ring->entries + 1 && gsi_read(&gsi, ev_db) == doorbell);
    assert(socrates_gsi_release(&io, plan, &lease) == SocratesGsiOk);
}

static void sync_completion(const void *data, size_t size)
{
    assert((data == gsi.completion || data == gsi.completion + 16) && size == 16);
}

static void packet_context_write(void *context, uint32_t reg, uint32_t value)
{
    IpaFixture *f = context;
    assert(reg == 0x478 && (gsi.submitted == 1 || gsi.submitted == 2));
    f->regs[reg / 4] = value;
}

static void check_table_submission(const SocratesIpaGsiContext *plan, unsigned scenario)
{
    gsi = (GsiFixture){0};
    IpaFixture f = {0};
    const SocratesGsiIo io = {&gsi, gsi_read, gsi_write, gsi_wait};
    const SocratesGsiIo ipa = {&f, endpoint_read, packet_context_write, NULL};
    SocratesGsiLease lease = {0};
    SocratesIpaTableRun run = {0};
    f.regs[0x478 / 4] = 0x80001234;
    assert(socrates_gsi_allocate(&io, plan, &lease) == SocratesGsiOk);
    gsi.command = plan;
    gsi.regs[(plan->event_reg + 0x10) / 4] = plan->event_iova;
    gsi.corrupt = scenario == 1;
    gsi.timeout_batch = scenario == 2 ? 2u : 0u;
    if (scenario == 3) gsi.fail_command = gsi.commands + 1;
    const int rc = socrates_ipa_submit_tables(&io, &ipa, plan, &lease, gsi.completion,
                                               sync_completion, 0x1c40, &run);
    if (scenario == 3) {
        assert(rc == SocratesGsiTimeout && !run.submitted && lease.uncertain);
        assert(socrates_gsi_release(&io, plan, &lease) == SocratesGsiTimeout);
        return;
    }
    const unsigned completed[] = {2, 0, 1};
    const int expected[] = {SocratesGsiOk, SocratesGsiReadback, SocratesGsiTimeout};
    assert(rc == expected[scenario] && run.batches == completed[scenario] && lease.started == 1);
    assert(run.submitted == (scenario == 1 ? 1u : 2u));
    assert(gsi.acked == completed[scenario] + 1);
    assert(endpoint_read(&f, 0x478) == (scenario == 1 ? 0x80001234u : 0x80001c40u));
    assert(socrates_gsi_release(&io, plan, &lease) == SocratesGsiOk);
    assert(!lease.started && !lease.channels && !lease.events && !lease.uncertain && gsi.commands == 19);
    assert(socrates_ipa_restore_packet_context(&ipa, &run) == SocratesGsiOk);
    assert(endpoint_read(&f, 0x478) == 0x80001234);
}

static void check_table_commands(const SocratesIpaDmaLayout *layout)
{
    const SocratesIpaGsiRing *ring = &layout->rings[0];
    const uint32_t base = 0x100;
    const uint32_t shared = ((base / 8) << 16) | (0x4900 / 8);
    uint32_t context = 0;
    assert(!socrates_ipa_prepare_tables(table_dma, layout->mapped_bytes - 1, shared, &context));
    assert(!socrates_ipa_prepare_tables(table_dma, sizeof table_dma, shared - 0x100, &context));
    assert(!socrates_ipa_prepare_tables(table_dma, sizeof table_dma, shared | (0x200 << 16), &context));
    assert(!socrates_ipa_prepare_tables(table_dma, sizeof table_dma, UINT32_MAX, &context));
    assert(!context && !read_le(table_dma + ring->tre, 8));
    assert(socrates_ipa_prepare_tables(table_dma, sizeof table_dma, shared, &context));
    assert(context == 0x1c40);
    assert(read_le(table_dma + layout->table, 8) == 0);
    assert(read_le(table_dma + layout->table + 8, 8) == 0x9024);
    for (unsigned i = 0; i < 19; ++i)
        assert(read_le(table_dma + layout->table + 16 + 8 * i, 8) == SocratesIpaDmaBase + layout->table);

    static const uint8_t opcodes[] = {9, 19, 19, 19, 7, 8, 3, 19, 19, 4, 19, 19};
    static const uint16_t sizes[] = {0x420, 0xb20, 0x200, 0xd48, 0x98, 0x98, 0x28, 0x50, 0x50, 0x28, 0x50, 0x50};
    static const uint16_t offsets[] = {0x1708, 0x1b40, 0x2660, 0x3898, 0x1488, 0x15c8, 0x1288, 0x1330, 0x12b0, 0x1388, 0x1430, 0x13b0};
    for (unsigned i = 0; i < sizeof opcodes; ++i) {
        const uint8_t *tre = table_dma + ring->tre + 16 * i;
        const uint8_t *payload = table_dma + ring->payload + ring->stride * i;
        assert(read_le(tre, 8) == SocratesIpaDmaBase + ring->payload + ring->stride * i);
        assert(read_le(tre + 8, 4) == opcodes[i]);
        assert(read_le(tre + 12, 4) == ((i == 3 || i == 11) ? 0x30200u : 0x30001u));
        if (opcodes[i] == 19) {
            assert(read_le(payload, 2) == 0 && read_le(payload + 6, 2) == 0);
            assert(read_le(payload + 2, 2) == sizes[i] && read_le(payload + 4, 2) == base + offsets[i]);
            assert(read_le(payload + 8, 8) == SocratesIpaDmaBase + layout->zero);
        } else {
            const uint64_t flags = read_le(payload + 8, 8);
            assert((flags & 0xfff) == sizes[i] && ((flags >> 12) & 0xffff) == base + offsets[i]);
            if (i) {
                const uint32_t source = SocratesIpaDmaBase + layout->table + (i < 6 ? 16u : 8u);
                const unsigned delta = i < 6 ? 0xa0u : 0x80u;
                assert(((flags >> 28) & 0xfff) == sizes[i]);
                assert(((flags >> 40) & 0xffff) == base + offsets[i] + delta);
                assert(read_le(payload, 8) == source && read_le(payload + 16, 8) == source);
            } else {
                assert(read_le(payload, 8) == SocratesIpaDmaBase + layout->zero);
                assert(flags >> 28 == 0);
            }
        }
    }
    assert(!read_le(table_dma + ring->tre + 16 * sizeof opcodes, 8));
}

int main(void)
{
    assert(socrates_ipa_smmu_spi(0) == 97 && socrates_ipa_smmu_spi(22) == 181);
    assert(socrates_ipa_smmu_spi(84) == 706 && socrates_ipa_smmu_spi(95) == 696);
    assert(!socrates_ipa_smmu_spi(96));
    SocratesIpaDmaLayout layout;
    socrates_ipa_dma_layout(&layout);
    assert(layout.used_bytes <= layout.mapped_bytes && layout.mapped_bytes <= SocratesIpaDmaBytes);
    assert(layout.mapped_bytes % SocratesIpaDmaGranule == 0);
    uint32_t end = 0;
    for (unsigned i = 0; i < SocratesIpaGsiChannels; ++i) {
        const SocratesIpaGsiRing *ring = &layout.rings[i];
        const unsigned ring_bytes = ring->entries * SocratesIpaGsiElementBytes;
        assert(ring->buffers <= ring->entries && ring->tre >= end);
        if (i != 2) assert(ring->buffers < ring->entries);
        assert(ring->tre % ring_bytes == 0 && ring->event == ring->tre + ring_bytes);
        assert(ring->payload == ring->event + ring_bytes);
        end = ring->payload + ring->buffers * ring->stride;
        const uint64_t start = SocratesIpaDmaBase + ring->tre;
        uint32_t slot = UINT32_MAX;
        assert(socrates_ipa_gsi_slot(ring, start, &slot) && slot == 0);
        assert(socrates_ipa_gsi_slot(ring, start + ring_bytes - 16, &slot) && slot == ring->entries - 1u);
        assert(!socrates_ipa_gsi_slot(ring, start - 16, &slot));
        assert(!socrates_ipa_gsi_slot(ring, start + 1, &slot));
        assert(!socrates_ipa_gsi_slot(ring, start + ring_bytes, &slot));
        assert(slot == ring->entries - 1u);
    }
    assert(end <= layout.zero && layout.zero % 4096 == 0);
    assert(layout.table == layout.zero + 4096 && layout.used_bytes == layout.table + 4096);
    SocratesIpaGsiContext plan[SocratesIpaGsiChannels];
    assert(socrates_ipa_gsi_plan(&layout, 32, 31, 0, 0x1ffu, plan) == SocratesIpaPlanOk);
    assert(plan[0].channel_reg == 0x14600 && plan[0].event_reg == 0x1c480);
    assert(plan[0].channel_config == 0x10000082 && plan[0].channel_length == 0x09000400);
    assert(plan[0].event_config == 0x10000082 && plan[0].event_length == 1024);
    assert(plan[0].channel_qos == 0x0100040f && plan[0].channel_scratch2 == 0x01300000);
    assert(plan[1].event_reg == 0x1c880 && plan[1].channel_config == 0x10000002);
    assert(plan[3].event_iova == SocratesIpaDmaBase + layout.rings[3].event);
    assert(socrates_ipa_gsi_plan(&layout, 32, 31, 1u << 11, 0, plan) == SocratesIpaPlanBusy);
    assert(socrates_ipa_gsi_plan(&layout, 14, 31, 0, 0, plan) == SocratesIpaPlanUnsupported);
    assert(socrates_ipa_gsi_plan(&layout, 32, 17, 0, 0x1ffu, plan) == SocratesIpaPlanNoEvent);
    assert(plan[0].channel_length == 0x09000400 && plan[1].event_reg == 0x1c880);
    check_leases(plan);
    check_endpoints();
    check_global();
    check_table_commands(&layout);
    for (unsigned i = 0; i < 4; ++i) check_table_submission(plan, i);
    check_rx(&layout, plan, 1);
    check_rx(&layout, plan, 3);
    check_tx(&layout, plan);
    ArmSmmu4KResult result;
    const uint32_t stats_pa = 0x81d01030u;
    assert(socrates_ipa_dma_tables(table_base, data_base, 0, tables, &result) == ArmSmmu4KSuccess);
    assert(result.leaf_pages == (layout.mapped_bytes + SocratesIpaImemBytes) / 4096);
    assert((lookup(SocratesIpaImemBase, &result) & phys_mask) == SocratesIpaImemBase);
    assert((lookup(SocratesIpaImemBase + 4096, &result) & phys_mask) == SocratesIpaImemBase + 4096);
    assert(!lookup(SocratesIpaImemBase - 4096, &result) && !lookup(SocratesIpaImemBase + SocratesIpaImemBytes, &result));
    assert(!lookup(SocratesIpaDmaBase - 4096, &result));
    assert(!lookup(SocratesIpaDmaBase + layout.mapped_bytes, &result));
    for (uint32_t at = 0; at < layout.mapped_bytes; at += 4096) {
        const uint64_t leaf = lookup(SocratesIpaDmaBase + at, &result);
        assert((leaf & phys_mask) == data_base + at);
        assert((leaf >> 53 & 3) == 3);
    }
    assert(socrates_ipa_dma_tables(table_base, data_base, stats_pa, tables, &result) == ArmSmmu4KSuccess);
    assert((lookup(0x81d01000u, &result) & phys_mask) == 0x81d01000u);
    assert((lookup(0x81d0c000u, &result) & phys_mask) == 0x81d0c000u);
    assert(!lookup(0x81d00000u, &result) && !lookup(0x81d0d000u, &result));
    assert(socrates_ipa_dma_tables(table_base, data_base, 0x81cffff8u, tables, &result) == ArmSmmu4KBadRange);
    assert(socrates_ipa_dma_tables(table_base, data_base, 0x81d01001u, tables, &result) == ArmSmmu4KBadRange);
    assert(socrates_ipa_dma_tables(table_base, table_base, 0, tables, &result) == ArmSmmu4KOverlap);
    assert(socrates_ipa_dma_tables(table_base, data_base + 4096, 0, tables, &result) == ArmSmmu4KBadRange);
    assert(socrates_ipa_dma_tables(table_base, 0x100000000, 0, tables, &result) == ArmSmmu4KBadRange);
    puts("PASS Socrates IPA DMA, GSI commands and RX ring completion and recycle");
}
