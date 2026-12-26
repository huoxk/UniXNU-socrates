// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included by the MPSS owner after the I/O helpers. The inactive tables use
// separate wired pages and expose only the GSI allocation in the IPA aperture.
struct IpaDma {
    SocratesIpaDmaLayout layout;
    IOBufferMemoryDescriptor *buffer, *table;
    Window low;
    uint8_t *bytes;
    ArmSmmu4KResult translation;
    SocratesIpaGsiContext contexts[SocratesIpaGsiChannels];
    ArmSmmu4KConfig tableConfig;
    ArmSmmu4KContextConfig context;
    sm8550_apps_smmu_domain domain;
    bool contextEnabled, retain;
    SocratesGsiLease gsiLease;
    SocratesIpaEndpointState endpoints;
    SocratesIpaGlobalState global;
    uint32_t packetContext;
    SocratesIpaTableRun tableRun;
    SocratesIpaRxState rx[SocratesIpaGsiChannels];
    SocratesIpaTxState tx;
};

IpaDma gIpaDma;
Window gIpaGsi;
Window gIpaRegisters;
Window gIpaSmmu;  // Kept mapped until reset because the SPI API has no detach.
uint32_t gIpaFaultOffset, gIpaFaultStatus, gIpaFaultSyn, gIpaFaultIntid;
uint64_t gIpaFaultFar;
extern "C" int armcpu_spi_mask(uint32_t, bool) __attribute__((weak_import));

void ipaSmmuFault(void *) {
    const uint32_t offset = __atomic_load_n(&gIpaFaultOffset, __ATOMIC_ACQUIRE);
    if (!offset) return;
    const uint32_t status = rd(gIpaSmmu, offset + 0x58) & 0xc00001feu;
    if (!status) return;
    const uint64_t far = (uint64_t)rd(gIpaSmmu, offset + 0x60) |
                         ((uint64_t)rd(gIpaSmmu, offset + 0x64) << 32);
    const uint32_t syn = rd(gIpaSmmu, offset + 0x68);
    uint64_t expected = 0;
    __atomic_compare_exchange_n(&gIpaFaultFar, &expected, far, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED);
    uint32_t expSyn = 0;
    __atomic_compare_exchange_n(&gIpaFaultSyn, &expSyn, syn, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED);
    __atomic_fetch_or(&gIpaFaultStatus, status, __ATOMIC_RELAXED);
    if (gIpaFaultIntid && armcpu_spi_mask) (void)armcpu_spi_mask(gIpaFaultIntid, true);
    wr(gIpaSmmu, offset + 0x58, status);
}

const sm8550_apps_smmu_io kIpaSmmuRouteIo = {
    nullptr,
    [](void *, uint32_t offset) {return rd(gIpaSmmu, offset);},
    [](void *, uint32_t offset, uint32_t value) {wr(gIpaSmmu, offset, value);},
};

ArmSmmu4KMmio gIpaSmmuMmio;
ArmSmmu4KIo gIpaSmmuContextIo;

int ipaSmmuDisable() {
    auto &dma = gIpaDma;
    if (!dma.contextEnabled) return dma.retain ? -EIO : 0;
    AppsSmmuLock guard;
    if (!guard.ready()) return -EBUSY;
    // GSI leases were released before disabling their translation context.
    sm8550_apps_smmu_unroute(&kIpaSmmuRouteIo, &dma.domain);
    for (unsigned i = 0; i < dma.domain.count; ++i) {
        const unsigned slot = dma.domain.slots[i];
        if (rd(gIpaSmmu, 0x800u + 4u * slot) || rd(gIpaSmmu, 0xc00u + 4u * slot) != (2u << 16))
            return -EIO;
    }
    ArmSmmu4KProgramResult result = {};
    const auto rc = ArmSmmu4KDisableOwnedContext(&gIpaSmmuContextIo, dma.domain.bank, &dma.context, 10000, &result);
    if (rc != ArmSmmu4KSuccess || !result.disabled_verified || result.must_retain_tables) return -EIO;
    dma.contextEnabled = false;
    dma.retain = false;
    // Keep the MMIO mapping and disabled bank reservation until reset.
    __atomic_store_n(&gIpaFaultOffset, 0, __ATOMIC_RELEASE);
    return 0;
}

int ipaSmmuStart() {
    auto &dma = gIpaDma;
    if (!armcpu_spi_attach || !sm8550_apps_smmu_lock || !sm8550_apps_smmu_unlock) return -ENXIO;
    if (!gIpaSmmu.va && !mapWindow(gIpaSmmu, SM8550_APPS_SMMU_BASE, SM8550_APPS_SMMU_SIZE))
        return -ENOMEM;
    gIpaSmmuMmio = {gIpaSmmu.va, SM8550_APPS_SMMU_SIZE};
    if (ArmSmmu4KBindMmio(&gIpaSmmuMmio, &gIpaSmmuContextIo) != ArmSmmu4KSuccess) return -EIO;
    AppsSmmuLock guard;
    if (!guard.ready()) return -EBUSY;
    // Route SID 0x4a0 (ipa_smmu_ap) ONLY. Never route IPA uC stream 0x4a2
    // into the AP context bank (matches QcomIpaSmmu.c on SM8550).
    static constexpr uint16_t streams[] = {0x4a0};
    const int picked = sm8550_apps_smmu_pick(&kIpaSmmuRouteIo, streams, 1, &dma.domain);
    if (picked) return picked;
    const unsigned spi = socrates_ipa_smmu_spi(dma.domain.bank);
    if (!spi) return -ENOTSUP;

    const uint32_t cb = (dma.domain.pages + dma.domain.bank) * 4096u;
    gIpaFaultIntid = 32u + spi;
    __atomic_store_n(&gIpaFaultOffset, cb, __ATOMIC_RELEASE);
    if (armcpu_spi_attach(gIpaFaultIntid, false, ipaSmmuFault, nullptr, nullptr, nullptr)) {
        __atomic_store_n(&gIpaFaultOffset, 0, __ATOMIC_RELEASE);
        return -EBUSY;
    }
    dma.context = {};
    dma.context.lower = &dma.tableConfig;
    dma.context.lower_tables = &dma.translation;
    dma.context.asid = dma.domain.asid;
    dma.context.coherent_walk = 1;
    ArmSmmu4KProgramResult result = {};
    const auto status = ArmSmmu4KProgramDisabledContext(&gIpaSmmuContextIo, dma.domain.bank,
                                                       &dma.context, 10000, &result);
    dma.retain = result.must_retain_tables;
    if (status != ArmSmmu4KSuccess) {
        if (!dma.retain) __atomic_store_n(&gIpaFaultOffset, 0, __ATOMIC_RELEASE);
        return -EIO;
    }
    dma.contextEnabled = true;
    return sm8550_apps_smmu_route(&kIpaSmmuRouteIo, &dma.domain);
}

IOBufferMemoryDescriptor *ipaDmaAllocate(IOByteCount bytes, uint64_t &physical) {
    constexpr auto options = static_cast<IOOptionBits>(kIODirectionInOut) | kIOMemoryHostPhysicallyContiguous;
    auto *buffer = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task, options, bytes, UINT64_C(0xffffc000));
    if (!buffer) return nullptr;
    if (buffer->prepare() != kIOReturnSuccess) {
        buffer->release();
        return nullptr;
    }
    IOByteCount length = 0;
    physical = buffer->getPhysicalSegment(0, &length, kIOMemoryMapperNone);
    auto *data = buffer->getBytesNoCopy();
    if (!data || !physical || (physical & (SocratesIpaDmaGranule - 1)) ||
        physical > (UINT64_C(1) << 32) - bytes || length < bytes) {
        buffer->complete();
        buffer->release();
        return nullptr;
    }
    bzero(data, bytes);
    cleanToPoc(data, bytes);
    return buffer;
}

const SocratesGsiIo kIpaGsiIo = {
    &gIpaGsi,
    [](void *context, uint32_t offset) {return rd(*static_cast<Window *>(context), offset);},
    [](void *context, uint32_t offset, uint32_t value) {wr(*static_cast<Window *>(context), offset, value);},
    [](void *) {service(waitEvents(1));},
};

int ipaGsiAllocate(Window &gsi) {
    gIpaGsi = gsi;
    gsi = {};
    return socrates_gsi_allocate(&kIpaGsiIo, gIpaDma.contexts, &gIpaDma.gsiLease);
}

const SocratesGsiIo kIpaEndpointIo = {
    &gIpaRegisters,
    kIpaGsiIo.read,
    kIpaGsiIo.write,
    nullptr,
};

int ipaConfigureGlobal(bool owned) {
    // Stock ipa-base plus its qcom,ipa-cfg-offset (0x140000).
    if (!mapWindow(gIpaRegisters, 0x03f40000, 0x4000)) return -ENOMEM;
    const int status = socrates_ipa_configure_global(&kIpaEndpointIo, &gIpaDma.global, owned);
    return status ? -status : 0;
}

int ipaConfigureEndpoints() {
    const int status = socrates_ipa_configure_endpoints(&kIpaEndpointIo, &gIpaDma.endpoints);
    return status ? -status : 0;
}

int ipaPrepareTables() {
    auto *memory = gIpaDma.bytes;
    const uint32_t shared = rd(gIpaRegisters, 0x5c);
    if (!socrates_ipa_prepare_tables(memory, gIpaDma.layout.mapped_bytes, shared, &gIpaDma.packetContext))
        return -EINVAL;
    const auto &command = gIpaDma.layout.rings[0];
    const auto *bytes = static_cast<const uint8_t *>(memory);
    constexpr unsigned count = SocratesIpaHeaderCommands + SocratesIpaTableCommands;
    cleanToPoc(bytes + command.tre, count * SocratesIpaGsiElementBytes);
    cleanToPoc(bytes + command.payload, count * command.stride);
    cleanToPoc(bytes + gIpaDma.layout.zero, gIpaDma.layout.used_bytes - gIpaDma.layout.zero);
    return 0;
}

void ipaInvalidateDma(const void *start, size_t length) {
    uint64_t ctr;
    __asm__ volatile("dsb sy; mrs %0, ctr_el0" : "=r"(ctr) :: "memory");
    const uintptr_t line = static_cast<uintptr_t>(4) << ((ctr >> 16) & 15);
    const uintptr_t address = reinterpret_cast<uintptr_t>(start);
    for (uintptr_t at = address & ~(line - 1); at < address + length; at += line)
        __asm__ volatile("dc ivac, %0" :: "r"(at) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
}

int ipaSubmitTables() {
    const auto *memory = static_cast<const uint8_t *>(gIpaDma.bytes);
    const int status = socrates_ipa_submit_tables(&kIpaGsiIo, &kIpaEndpointIo, gIpaDma.contexts,
        &gIpaDma.gsiLease, memory + gIpaDma.layout.rings[0].event, ipaInvalidateDma,
        gIpaDma.packetContext, &gIpaDma.tableRun);
    if (status && !__atomic_load_n(&gIpaFaultStatus, __ATOMIC_RELAXED) && gIpaGsi.va) {
        const auto &c = gIpaDma.contexts[0];
        gIpaFaultFar = ((uint64_t)rd(gIpaGsi, c.channel_reg + 0x10u) << 32) | rd(gIpaGsi, c.event_reg + 0x10u);
        gIpaFaultSyn = rd(gIpaGsi, 0x25240u);
    }
    return status ? -status : 0;
}

int ipaStartRx(unsigned index) {
    auto *memory = static_cast<uint8_t *>(gIpaDma.bytes);
    const int status = socrates_ipa_rx_start(&kIpaGsiIo, &gIpaDma.layout, gIpaDma.contexts,
        &gIpaDma.gsiLease, index, memory, cleanToPoc, &gIpaDma.rx[index]);
    return status ? -status : 0;
}

int ipaPollRx(unsigned index, SocratesIpaReceive receive, void *cookie) {
    auto *memory = static_cast<uint8_t *>(gIpaDma.bytes);
    const int status = socrates_ipa_rx_poll(&kIpaGsiIo, &gIpaDma.layout.rings[index],
        &gIpaDma.contexts[index], memory, cleanToPoc, ipaInvalidateDma, &gIpaDma.rx[index], receive, cookie);
    return status ? -status : 0;
}

extern "C" volatile int32_t socrates_mpss_ipa_stats[23];
static IOLock *gIpaTxLock;

int ipaStartTx() {
    if (!gIpaTxLock) gIpaTxLock = IOLockAlloc();
    if (!gIpaTxLock) return -ENOMEM;
    const int status = socrates_ipa_tx_start(&kIpaGsiIo, &gIpaDma.contexts[2], &gIpaDma.gsiLease, &gIpaDma.tx);
    return status ? -status : 0;
}

int ipaPollTx() {
    if (!gIpaTxLock) return 0;
    IOLockLock(gIpaTxLock);
    const auto *memory = static_cast<const uint8_t *>(gIpaDma.bytes);
    const int status = socrates_ipa_tx_poll(&kIpaGsiIo, &gIpaDma.layout.rings[2], &gIpaDma.contexts[2],
        memory, ipaInvalidateDma, &gIpaDma.tx);
    IOLockUnlock(gIpaTxLock);
    return status ? -status : 0;
}

extern "C" unsigned socrates_ipa_wan_capacity(void) {
    if (!gIpaTxLock || __atomic_load_n(&socrates_mpss_ipa_stats[18], __ATOMIC_ACQUIRE) != 1)
        return 0u;
    IOLockLock(gIpaTxLock);
    const unsigned cap = gIpaDma.layout.rings[2].entries;
    const unsigned used = cap ? ((gIpaDma.tx.producer + cap - gIpaDma.tx.consumer) % cap) : 0u;
    const unsigned avail = (cap > 1u && used < cap - 1u) ? (cap - 1u - used) : 0u;
    IOLockUnlock(gIpaTxLock);
    return avail;
}

extern "C" int socrates_ipa_wan_send(uint8_t mux, const uint8_t *packet, unsigned length) {
    if (!gIpaTxLock || __atomic_load_n(&socrates_mpss_ipa_stats[18], __ATOMIC_ACQUIRE) != 1 ||
        !gIpaDma.bytes || !packet || !length)
        return EBUSY;
    IOLockLock(gIpaTxLock);
    auto *memory = static_cast<uint8_t *>(gIpaDma.bytes);
    const int status = socrates_ipa_tx_send(&kIpaGsiIo, &gIpaDma.layout.rings[2], &gIpaDma.contexts[2],
        memory, cleanToPoc, &gIpaDma.tx, mux, packet, length);
    IOLockUnlock(gIpaTxLock);
    if (status == SocratesGsiOk) return 0;
    return status == SocratesGsiBusy ? EBUSY : EIO;
}

int ipaDmaRelease() {
    if (gIpaGsi.va) {
        const int released = socrates_gsi_release(&kIpaGsiIo, gIpaDma.contexts, &gIpaDma.gsiLease);
        if (released != SocratesGsiOk) return -EIO;
        unmap(gIpaGsi);
    }
    // IPA local tables can retain DMA rule pointers even after GSI stops.
    if (gIpaDma.tableRun.submitted) return -EBUSY;
    if (gIpaRegisters.va) {
        if (socrates_ipa_restore_packet_context(&kIpaEndpointIo, &gIpaDma.tableRun) != SocratesGsiOk)
            return -EIO;
        const int restored = socrates_ipa_restore_endpoints(&kIpaEndpointIo, &gIpaDma.endpoints);
        if (restored != SocratesIpaEndpointOk) return -EIO;
        if (socrates_ipa_restore_global(&kIpaEndpointIo, &gIpaDma.global) != SocratesIpaEndpointOk)
            return -EIO;
        unmap(gIpaRegisters);
    }
    const int rc = ipaSmmuDisable();
    if (rc) return rc;
    if (gIpaDma.table) {
        gIpaDma.table->complete();
        gIpaDma.table->release();
    }
    if (gIpaDma.buffer) {
        gIpaDma.buffer->complete();
        gIpaDma.buffer->release();
    }
    unmap(gIpaDma.low);
    gIpaDma = {};
    return 0;
}

int ipaDmaPrepare(bool reserved, uint32_t statsPa = 0) {
    socrates_ipa_dma_layout(&gIpaDma.layout);
    uint64_t tablePa = 0, bufferPa = 0;
    uint64_t *pages = nullptr;
    if (reserved) {
        // mpssPrepare verified this exact reservation before either PAS or DMA.
        // Keep the first 64 KiB for PAS 15, followed by 64 KiB (16 x 4K pages) for SMMU tables.
        constexpr unsigned offset = static_cast<unsigned>(SocratesMpssMetaSlot) + SocratesIpaDmaTableBytes;
        const uint32_t size = gIpaDma.layout.mapped_bytes;
        if (!size || size > SocratesIpaLowBytes - offset) return -ERANGE;
        tablePa = SOCRATES_IPA_LOW_BASE + SocratesMpssMetaSlot;
        bufferPa = SOCRATES_IPA_LOW_BASE + offset;
        if (!mapWindow(gIpaDma.low, tablePa, SocratesIpaDmaTableBytes + size, kIOMapCopybackCache))
            return -ENOMEM;
        auto *base = const_cast<uint8_t *>(gIpaDma.low.va);
        pages = reinterpret_cast<uint64_t *>(base);
        gIpaDma.bytes = base + SocratesIpaDmaTableBytes;
        bzero(pages, SocratesIpaDmaTableBytes);
        bzero(gIpaDma.bytes, size);
        cleanToPoc(gIpaDma.bytes, size);
    } else {
        gIpaDma.buffer = ipaDmaAllocate(gIpaDma.layout.mapped_bytes, bufferPa);
        if (!gIpaDma.buffer) return -ENOMEM;
        gIpaDma.bytes = static_cast<uint8_t *>(gIpaDma.buffer->getBytesNoCopy());
        gIpaDma.table = ipaDmaAllocate(SocratesIpaDmaTableBytes, tablePa);
        if (!gIpaDma.table) {
            ipaDmaRelease();
            return -ENOMEM;
        }
        pages = static_cast<uint64_t *>(gIpaDma.table->getBytesNoCopy());
    }
    const auto result = socrates_ipa_dma_tables(tablePa, bufferPa, statsPa, pages, &gIpaDma.translation);
    if (result != ArmSmmu4KSuccess) {
        ipaDmaRelease();
        return -EINVAL;
    }
    gIpaDma.tableConfig = {32, 32, tablePa, SocratesIpaDmaBytes / 4096};
    cleanToPoc(pages, SocratesIpaDmaTableBytes);
    return 0;
}

int ipaGsiPlan(const Window &gsi) {
    constexpr uint32_t kChannelCount = 0x25040, kEventCount = 0x25050;
    constexpr uint32_t kStateMask = 0xfu << 20;
    const uint32_t channels = rd(gsi, kChannelCount) & 0xffu;
    const uint32_t events = rd(gsi, kEventCount) & 0xffu;
    if (!channels || channels > 32 || !events || events > 31) return -ENOTSUP;

    uint32_t busyChannels = 0, busyEvents = 0;
    for (unsigned i = 0; i < channels; ++i)
        if (rd(gsi, 0x14000u + 0x80u * i) & kStateMask) busyChannels |= 1u << i;
    for (unsigned i = 0; i < events; ++i)
        if (rd(gsi, 0x1c000u + 0x80u * i) & kStateMask) busyEvents |= 1u << i;
    const int status = socrates_ipa_gsi_plan(&gIpaDma.layout, channels, events, busyChannels, busyEvents,
                                            gIpaDma.contexts);
    switch (status) {
    case SocratesIpaPlanOk: return 0;
    case SocratesIpaPlanUnsupported: return -ENOTSUP;
    case SocratesIpaPlanBusy: return -EBUSY;
    case SocratesIpaPlanNoEvent: return -ENOSPC;
    default: return -EINVAL;
    }
}
