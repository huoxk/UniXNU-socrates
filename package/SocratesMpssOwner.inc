// SPDX-License-Identifier: BSD-2-Clause-Patent
// All callbacks run on the existing ADSP owner, which serializes MPSS access
// with the ADSP firmware reader and the shared hardware mutex and IPCC.
#include "QcomTftpQrtr.h"
extern "C" {
int sheng_modem_fat_read(const char *req_path, uint8_t **out_buf, uint32_t *out_len);
void sheng_modem_fat_free(uint8_t *buf);
volatile int32_t socrates_mpss_owner_status[5];
// Last startup step, PAS, SCM x0/x1, GLINK RX/TX, HELLO, remote count,
// service mask, malformed/unrouted QRTR packets, inbound IPA SMP2P.
volatile uint32_t socrates_mpss_trace[12];
volatile uint32_t socrates_mpss_table[5];
volatile uint32_t socrates_mpss_status[3][12];
volatile uint32_t socrates_mpss_sim[10];
volatile uint32_t socrates_mpss_trial[14];
// Per image: PAS, metadata PA, bytes, last PAS command, full x0 and x1.
volatile uint64_t socrates_mpss_pas[3][6];
volatile int32_t socrates_mpss_dsm_status;
/* IPA firmware phase/error, GSI status before and after, inbound IPA SMP2P,
 * followed by DMA table preparation, mapped pages, GSI plan, DDR and NoC votes. */
volatile int32_t socrates_mpss_ipa_stats[23];
volatile uint32_t socrates_mpss_ipa_qmi[14];
volatile uint64_t socrates_mpss_smmu_fault[3];
volatile uint32_t socrates_mpss_host_svc[11];
volatile char socrates_mpss_tftp_log[208];
extern volatile uint32_t socrates_mpss_bb[8] __attribute__((weak_import));
extern volatile int32_t native_ipa_init[20] __attribute__((weak_import));
extern volatile int32_t native_ipa_complete[20] __attribute__((weak_import));
extern volatile uint32_t native_xigua_wan[32] __attribute__((weak_import));
int coachz_baseband_enabled(void) __attribute__((weak_import));
void coachz_baseband_configure(void (*)(uint32_t, uint32_t, uint32_t, const void *, uint32_t),
                               void (*)(uint32_t)) __attribute__((weak_import));
void coachz_baseband_new_server(uint32_t, uint32_t, uint32_t, uint32_t) __attribute__((weak_import));
void coachz_baseband_del_server(uint32_t, uint32_t, uint32_t) __attribute__((weak_import));
void socrates_bb_deliver_ip(uint32_t, const uint8_t *, uint32_t, uint32_t) __attribute__((weak_import));
void socrates_cellular_service_start(void) __attribute__((weak_import));
int coachz_baseband_qrtr(uint32_t, uint32_t, uint32_t, const void *, uint32_t) __attribute__((weak_import));
void socrates_radio_sample(unsigned, const SocratesMpssQuery *, const uint8_t *, uint32_t) __attribute__((weak_import));
void socrates_cc_snapshot(void) __attribute__((weak_import));
void coachz_baseband_report(unsigned) __attribute__((weak_import));
void coachz_baseband_poll(void) __attribute__((weak_import));
void xigua_baseband_control_context(uint64_t, unsigned, uint64_t) __attribute__((weak_import));
int socrates_ipa_shared_noc_vote(bool enabled) __attribute__((weak_import));
/* Snapshot files loaded, service added, requests, errors, replies refused. */
volatile uint32_t socrates_mpss_rmtfs_stats[5];
// Write-once rows: first four requests, first error, first compatibility
// path, and the SMEM fatal reason. Readers must acquire the ready flag.
volatile uint32_t socrates_mpss_log_ready[7];
volatile char socrates_mpss_log_rows[7][208];
int native_ufs_part_find(const char *, uint32_t *, uint64_t *, uint64_t *) __attribute__((weak_import));
int native_ufs_part_read(uint32_t, uint64_t, uint32_t, void *) __attribute__((weak_import));
}

SocratesMpssBoot *gMpss;
SocratesMpssStatus gMpssStatus;
bool gMpssQuery, gMpssTrial;
#ifndef SOCRATES_MPSS_CONTROL_ONLY
bool gMpssCold;
uint32_t gMpssStatsPa;
int gMpssStatsRc = 1;
SocratesIpaQmi gMpssIpaQmi;
bool gMpssBbConfigured;
QcomQrtrServiceEvent gMpssIpaPrevServiceHook;
void *gMpssIpaPrevServiceCtx;

void mpssBbSend(uint32_t local_port, uint32_t node, uint32_t port, const void *msg, uint32_t len) {
    if (!gMpss || !msg || !len) return;
    if (!qcom_qrtr_send_data(&gMpss->link.qrtr, local_port, node, port,
                             static_cast<const uint8_t *>(msg), len)) {
        if (&socrates_mpss_bb) socrates_mpss_bb[5] = socrates_mpss_bb[5] + 1;
    }
}

void mpssBbDelClient(uint32_t) {}

void mpssBbServiceHook(void *ctx, QcomQrtr *q, uint32_t service, uint32_t instance,
                       uint32_t node, uint32_t port, int added) {
    (void)ctx;
    if (gMpssIpaPrevServiceHook)
        gMpssIpaPrevServiceHook(gMpssIpaPrevServiceCtx, q, service, instance, node, port, added);
    if (!gMpssBbConfigured) return;
    if (added) {
        if (&coachz_baseband_new_server) coachz_baseband_new_server(service, instance, node, port);
        if (&socrates_mpss_bb) socrates_mpss_bb[2] = socrates_mpss_bb[2] + 1;
    } else {
        if (&coachz_baseband_del_server) coachz_baseband_del_server(service, node, port);
        if (&socrates_mpss_bb) socrates_mpss_bb[3] = socrates_mpss_bb[3] + 1;
    }
}

void mpssEnsureBasebandBridge() {
    if (gMpssBbConfigured || !gMpss || !&coachz_baseband_enabled || !&coachz_baseband_configure)
        return;
    const bool en = coachz_baseband_enabled() != 0;
    if (&socrates_mpss_bb) socrates_mpss_bb[0] = en ? 1u : 0u;
    if (!en) return;
    // coachz_baseband.o is linked with its __mod_init_func intact.
    // XNU has already constructed and registered these classes at boot.
    if (&native_ipa_init) { native_ipa_init[0] = 5; native_ipa_init[17] = 1; }
    if (&native_ipa_complete) { native_ipa_complete[0] = 1; native_ipa_complete[17] = 1; }
    if (&native_xigua_wan && socrates_mpss_ipa_stats[18] == 1) {
        native_xigua_wan[1] = 5u; native_xigua_wan[2] = 0u; native_xigua_wan[3] = 18u;
        native_xigua_wan[7] = 2u; native_xigua_wan[8] = 2u;
    }
    coachz_baseband_configure(mpssBbSend, mpssBbDelClient);
    if (&socrates_cellular_service_start) socrates_cellular_service_start();
    gMpssBbConfigured = true;
    if (&socrates_mpss_bb) socrates_mpss_bb[1] = 1u;
    if (&xigua_baseband_control_context) xigua_baseband_control_context(1ull, 1u, 0ull);
    const auto &q = gMpss->link.qrtr;
    if (&coachz_baseband_new_server) {
        for (uint32_t i = 0; i < q.remote_count; ++i) {
            coachz_baseband_new_server(q.remote[i].service, q.remote[i].instance,
                                       q.remote[i].node, q.remote[i].port);
            if (&socrates_mpss_bb) socrates_mpss_bb[2] = socrates_mpss_bb[2] + 1;
        }
    }
}
#endif
constexpr uint32_t kMpssIpccClient = 2;

struct MpssImages {
    Image image[2];
    QcomMdtImage metadata[2];
};
MpssImages *gMpssImages;

void publishMpssRow(unsigned index, const char *text) {
    if (index >= 7 || __atomic_load_n(&socrates_mpss_log_ready[index], __ATOMIC_RELAXED)) return;
    auto *row = socrates_mpss_log_rows[index];
    size_t n = 0;
    for (; n + 1 < sizeof socrates_mpss_log_rows[index] && text[n]; ++n) row[n] = text[n];
    row[n] = 0;
    __atomic_store_n(&socrates_mpss_log_ready[index], 1u, __ATOMIC_RELEASE);
}

void reportMpss() {
    socrates_mpss_owner_status[0] = gMpss->phase;
    socrates_mpss_owner_status[1] = gMpss->error;
    socrates_mpss_owner_status[2] = gMpss->failed_at;
    socrates_mpss_owner_status[3] = gMpss->cleanup_error;
    socrates_mpss_owner_status[4] = static_cast<int32_t>(gMpss->slave);
    socrates_mpss_ipa_stats[4] = static_cast<int32_t>(gMpss->ipa_in);
    const auto &link = gMpss->link;
    const auto &q = link.qrtr;
    socrates_mpss_trace[4] = link.glink.rx_messages;
    socrates_mpss_trace[5] = link.glink.tx_messages;
    socrates_mpss_trace[6] = q.hello_received;
    socrates_mpss_trace[7] = q.remote_count;
    constexpr uint32_t services[] = {1, 2, 3, 0xb, 5, 0x31}; // WDS DMS NAS UIM WMS IPA
    uint32_t mask = 0;
    for (unsigned i = 0; i < sizeof(services) / sizeof(services[0]); ++i)
        if (qcom_qrtr_find_remote(&q, services[i]) >= 0) mask |= 1u << i;
    socrates_mpss_trace[8] = mask;
    socrates_mpss_trace[9] = q.rx_bad;
    socrates_mpss_trace[10] = q.rx_unrouted;
    socrates_mpss_trace[11] = gMpss->ipa_in;
    socrates_mpss_table[0] = QCOM_QRTR_MAX_REMOTE;
    socrates_mpss_table[1] = q.remote_added;
    socrates_mpss_table[2] = q.remote_removed;
    socrates_mpss_table[3] = q.remote_overflow;
    socrates_mpss_table[4] = gMpssStatus.session != nullptr;
    if (gMpssStatus.session) {
        const auto &a = gMpssStatus.trial;
        auto *trial = socrates_mpss_trial;
        trial[0] = a.enabled; trial[1] = a.healthy; trial[2] = a.gate; trial[3] = a.seen;
        trial[4] = a.online.state; trial[5] = a.online.error;
        trial[6] = a.bind.state; trial[7] = a.bind.error;
        trial[8] = a.online.refused; trial[9] = a.bind.refused;
        trial[10] = link.bind_queued; trial[11] = link.bind_again;
        trial[12] = link.bind_error; trial[13] = link.bind_sent;
        for (unsigned i = 0; i < MpssQueries; ++i) {
            const auto &t = gMpssStatus.query[i];
            auto *v = socrates_mpss_status[i];
            v[0] = t.state; v[1] = t.sent; v[2] = t.replies; v[3] = t.error;
            v[4] = t.timeouts; v[5] = t.ignored; v[6] = t.refused; v[7] = t.instance;
            if (i == MpssUim) {
                v[8] = gMpssStatus.cards; v[9] = gMpssStatus.card[0]; v[10] = gMpssStatus.card[1];
                const auto &sim = gMpssStatus.sim;
                for (unsigned slot = 0; slot < 2; ++slot) {
                    socrates_mpss_sim[slot] = sim.card_error[slot];
                    socrates_mpss_sim[slot + 2] = sim.apps[slot];
                    socrates_mpss_sim[slot + 4] = sim.usim[slot];
                }
                socrates_mpss_sim[6] = sim.primary; socrates_mpss_sim[7] = sim.secondary;
                socrates_mpss_sim[8] = sim.primary_type; socrates_mpss_sim[9] = sim.primary_state;
            } else if (i == MpssNas) {
                v[8] = gMpssStatus.registration; v[9] = gMpssStatus.cs;
                v[10] = gMpssStatus.ps; v[11] = gMpssStatus.radio;
            } else {
                v[8] = gMpssStatus.mode; v[9] = gMpssStatus.offline_reason;
                v[10] = gMpssStatus.restricted;
            }
        }
    }
    if (gMpss->slave & SocratesMpssFatal) {
        char row[208];
        snprintf(row, sizeof row, "[mpss-fatal] smem421=%d reason=%.127s", gMpss->fatal_status, gMpss->fatal_text);
        publishMpssRow(6, row);
    }
#ifndef SOCRATES_MPSS_CONTROL_ONLY
    if (gMpssCold) {
        const auto &a = gMpssIpaQmi;
        auto *v = socrates_mpss_ipa_qmi;
        v[0] = 1;
        v[1] = a.peer_seen;
        v[2] = !!a.indication_port;
        v[3] = a.sent;
        v[4] = a.modem_ready;
        v[5] = a.uc_ready;
        v[6] = a.indicated;
        v[7] = a.failed;
        v[8] = a.error;
        v[9] = a.other;
        v[10] = static_cast<uint32_t>(gMpssStatsRc);
        v[11] = a.filter_sent;
        v[12] = a.filter_acked;
        v[13] = a.filter_error;
    }
    socrates_mpss_host_svc[6] = q.resumes_sent;
    socrates_mpss_host_svc[7] = q.missed_lookup_count ? q.missed_lookups[q.missed_lookup_count - 1] : 0;
    socrates_mpss_ipa_stats[12] = static_cast<int32_t>(__atomic_load_n(&gIpaFaultStatus, __ATOMIC_RELAXED));
    socrates_mpss_smmu_fault[0] = __atomic_load_n(&gIpaFaultFar, __ATOMIC_RELAXED);
    socrates_mpss_smmu_fault[1] = __atomic_load_n(&gIpaFaultSyn, __ATOMIC_RELAXED);
    socrates_mpss_smmu_fault[2] = gIpaSmmu.va ? (((uint64_t)rd(gIpaSmmu, 0x54) << 32) | rd(gIpaSmmu, 0x48)) : 0;
#endif
}

int mpssAllocate(void *, const QcomSmemPartition *part, uint16_t id, uint32_t size) {
    if (id == SocratesMpssSmp2pOut) socrates_mpss_trace[0] = 8;
    if (!lockSmem()) return -EBUSY;
    const int rc = qcom_smem_alloc(&gSmem, part, id, size);
    unlockSmem();
    return rc == QcomSmemExists ? 0 : rc;
}

// Entries are single-use until reboot. Never write to a slot already
// submitted to secure firmware, including after an interrupted SCM call.
bool gMpssMetaReserved;
int stageMpssHeader(Image &image, uint32_t pas, unsigned slot, uint64_t phys) {
    if (!gMpssMetaReserved || slot >= 3 || socrates_mpss_pas[slot][0]) return -EBUSY;
    const auto &mdt = image.mdt;
    if (mdt.hash < 0 || static_cast<unsigned>(mdt.hash) >= mdt.count ||
        !mdt.header_size || mdt.header_size >= SocratesMpssMetaSlot ||
        !mdt.segment[mdt.hash].file_size ||
        mdt.segment[mdt.hash].file_size > SocratesMpssMetaSlot - mdt.header_size) return -EINVAL;
    const auto bytes = qcom_mdt_metadata_size(&mdt);
    auto *trace = socrates_mpss_pas[slot];
    trace[0] = pas;
    trace[1] = phys;
    trace[2] = bytes;
    auto *scratch = static_cast<uint8_t *>(IOMallocData(bytes));
    if (!scratch) return -ENOMEM;
    int rc = qcom_mdt_metadata(&mdt, fileRead, image.file, scratch, bytes) ? -EIO : 0;
    Window window = {};
    if (!rc && !mapWindow(window, phys, SocratesMpssMetaSlot, kIOMapWriteCombineCache)) rc = -ENOMEM;
    if (!rc) {
        // Ordinary volatile stores only. Avoid DC ZVA on a WC mapping.
        for (size_t i = 0; i < bytes; ++i) window.va[i] = scratch[i];
        for (size_t i = bytes; i < SocratesMpssMetaSlot; ++i) window.va[i] = 0;
        __asm__ volatile("dsb sy" ::: "memory");
    }
    unmap(window);
    IOFreeData(scratch, bytes);
    return rc;
}

int mpssStartImage(void *context, const SocratesMpssFirmware *region, const QcomMdtImage *mdt,
                   uint32_t pas, int *initialized) {
    auto &images = *static_cast<MpssImages *>(context);
    const unsigned i = pas == SocratesMpssPasDtb ? 0 : 1;
    if ((pas != SocratesMpssPasDtb && pas != SocratesMpssPasModem) ||
        mdt != &images.metadata[i]) return -EINVAL;
    Image &image = images.image[i];
    socrates_mpss_trace[1] = pas;
    socrates_mpss_trace[0] = 13;
    ScmResult last = {};
    const uint64_t phys = SOCRATES_MPSS_META_BASE + i * SocratesMpssMetaSlot;
    int rc = stageMpssHeader(image, pas, i, phys);
    if (rc) return rc;
    auto *trace = socrates_mpss_pas[i];
    trace[3] = QCOM_SCM_PAS_INIT_IMAGE;
    rc = initializePasHeader(image, pas, region->base, phys, initialized, &last);
    if (*initialized && image.mdt.relocatable) trace[3] = QCOM_SCM_PAS_MEM_SETUP;
    trace[4] = static_cast<uint64_t>(last.x0);
    trace[5] = last.x1;
    if (!rc) {
        socrates_mpss_trace[0] = 14;
        rc = loadSegments(image, region->base, region->size);
    }
    if (!rc) {
        socrates_mpss_trace[0] = 15;
        trace[3] = QCOM_SCM_PAS_AUTH_AND_RESET;
        last = scm(QCOM_SCM_PAS_AUTH_AND_RESET, qcom_scm_args(1, 0, 0, 0), pas, 0, 0);
        trace[4] = static_cast<uint64_t>(last.x0);
        trace[5] = last.x1;
        if (!scmOk(last)) rc = -EAUTH;
    }
    // Capture before shutdown can overwrite the last SCM result.
    socrates_mpss_trace[2] = static_cast<uint32_t>(last.x0);
    socrates_mpss_trace[3] = static_cast<uint32_t>(last.x1);
    if (last.x0 == QCOM_SCM_INTERRUPTED) {
        *initialized = SocratesMpssPasPending;
        return -ETIMEDOUT;
    }
    return rc;
}

int mpssShutdownImage(void *, uint32_t pas) {
    const unsigned attempts = pas == SocratesMpssPasModem ? 51 : 1;
    for (unsigned attempt = 0; attempt < attempts; ++attempt) {
        const auto result = scm(QCOM_SCM_PAS_SHUTDOWN, qcom_scm_args(1, 0, 0, 0), pas, 0, 0);
        if (scmOk(result)) return 0;
        if (result.x0 == QCOM_SCM_INTERRUPTED || attempt + 1 == attempts) break;
        service(waitEvents(100));
    }
    return -EIO;
}

void releaseMpssIfQuiesced() {
    if (gMpss && gMpss->cleanup_error) return;
    if (gMpssImages) {
        for (auto &image : gMpssImages->image) release(image);
        IOFreeData(gMpssImages, sizeof(MpssImages));
        gMpssImages = nullptr;
    }
    if (gMpss) {
        IOFreeData(gMpss, sizeof(SocratesMpssBoot));
        gMpss = nullptr;
    }
}

enum class MpssMemoryOwner { Apps, ModemAccess, Unknown };
struct MpssAssignment {
    MpssMemoryOwner owner;
    IOBufferMemoryDescriptor *pendingRequest;
};
MpssAssignment gMpssDsm, gMpssRmtfs;
Window gMpssRmtfsWindow;
uint64_t gMpssRmtfsPhys;
SocratesRmtfs gRmtfs;

int mpssReadNv() {
    if (!native_ufs_part_find || !native_ufs_part_read) return -ENXIO;
    constexpr uint32_t blockBytes = 4096;
    constexpr uint32_t maxBlocks = (16 * 1024 * 1024) / blockBytes;
    constexpr uint32_t readBlocks = 32;
    for (unsigned i = 0; i < SocratesRmtfsFiles; ++i) {
        const char *name = socrates_rmtfs_partitions[i];
        uint32_t lun = 0;
        uint64_t lba = 0, blocks = 0;
        if (!native_ufs_part_find(name, &lun, &lba, &blocks) || !blocks || blocks > maxBlocks ||
            lba > UINT64_MAX - blocks) {
            printf("socrates-mpss: RMTFS partition unavailable: %s\n", name);
            return -ENXIO;
        }
        auto &file = gRmtfs.files[i];
        file.bytes = static_cast<uint32_t>(blocks) * blockBytes;
        file.snapshot = static_cast<uint8_t *>(IOMallocData(file.bytes));
        if (!file.snapshot) return -ENOMEM;
        for (uint32_t at = 0; at < blocks;) {
            const uint32_t remaining = static_cast<uint32_t>(blocks) - at;
            const uint32_t count = remaining < readBlocks ? remaining : readBlocks;
            if (!native_ufs_part_read(lun, lba + at, count, file.snapshot + at * blockBytes)) {
                printf("socrates-mpss: RMTFS partition read failed: %s\n", name);
                return -EIO;
            }
            at += count;
        }
        socrates_mpss_rmtfs_stats[0] = i + 1;
    }
    return 0;
}

void mpssRmtfsReceive(void *context, QcomQrtr *router, uint32_t port, uint32_t node,
                     uint32_t from, const uint8_t *data, uint32_t length) {
    const auto &link = *static_cast<SocratesMpssLink *>(context);
    uint8_t reply[SocratesRmtfsReplyBytes];
    // Order the modem writes before the AP reads shared memory, and the
    // AP writes before queuing the QMI response.
    __asm__ volatile("dsb sy" ::: "memory");
    const uint32_t bytes = socrates_rmtfs_request(&gRmtfs, router, link.session, node, from, data, length, reply);
    __asm__ volatile("dsb sy" ::: "memory");
    socrates_mpss_rmtfs_stats[2] = socrates_mpss_rmtfs_stats[2] + 1;
    const bool failed = !bytes || reply[10];
    const bool dropped = bytes && qcom_qrtr_send_data(router, port, node, from, reply, bytes);
    if (failed) socrates_mpss_rmtfs_stats[3] = socrates_mpss_rmtfs_stats[3] + 1;
    if (dropped) socrates_mpss_rmtfs_stats[4] = socrates_mpss_rmtfs_stats[4] + 1;
    const uint32_t seq = socrates_mpss_rmtfs_stats[2];
    const auto &t = gRmtfs.trace;
    const bool compat = t.reused || t.implicit_sync || t.switched_port;
    if ((seq && seq <= 4) || ((failed || dropped) && !socrates_mpss_log_ready[4]) ||
        (compat && !socrates_mpss_log_ready[5])) {
        char row[208];
        snprintf(row, sizeof row, "[mpss-fs] seq=%u msg=%u file=%u why=%s drop=%d xport=%d len=%u tlv=%u/%u/%u/%u "
                 "rw=%u n=%u i=%u pa=%x sectors=%u win=%u reuse=%d nosync=%d",
                 seq, t.message, t.file, t.reason, dropped, t.switched_port, t.length,
                 t.fields[0], t.fields[1], t.fields[2], t.fields[3], t.direction,
                 t.count, t.index, t.address, t.sectors, t.window, t.reused, t.implicit_sync);
        if (seq && seq <= 4) publishMpssRow(seq - 1, row);
        if (failed || dropped) publishMpssRow(4, row);
        if (compat) publishMpssRow(5, row);
    }
}

QcomTftpServer gMpssTftp;
struct MpssTftpRamFile {
    char path[128];
    uint8_t *data;
    uint32_t len;
    uint32_t cap;
};
MpssTftpRamFile gMpssTftpRam[8];
uint32_t gMpssTftpLogPos;

void mpssTftpNote(const char *tag, const char *path) {
    if (!tag || !path) return;
    char entry[96];
    const int n = snprintf(entry, sizeof entry, "%s:%s ", tag, path);
    if (n <= 0) return;
    uint32_t pos = gMpssTftpLogPos;
    if (pos + (uint32_t)n >= sizeof socrates_mpss_tftp_log) return;
    for (int i = 0; i < n; ++i) socrates_mpss_tftp_log[pos + (uint32_t)i] = entry[i];
    pos += (uint32_t)n;
    socrates_mpss_tftp_log[pos] = 0;
    gMpssTftpLogPos = pos;
}

int mpssTftpWrite(void *, const char *req_path, const uint8_t *buf, uint32_t len) {
    if (!req_path) return -1;
    int slot = -1;
    for (int i = 0; i < 8; ++i) {
        if (gMpssTftpRam[i].path[0] && !strcmp(gMpssTftpRam[i].path, req_path)) { slot = i; break; }
        if (slot < 0 && !gMpssTftpRam[i].path[0]) slot = i;
    }
    if (slot < 0) return -1;
    auto &f = gMpssTftpRam[slot];
    if (!f.path[0]) {
        strlcpy(f.path, req_path, sizeof f.path);
        f.cap = 32768u;
        f.data = static_cast<uint8_t *>(IOMallocData(f.cap));
        if (!f.data) { f.path[0] = 0; f.cap = 0; return -1; }
        f.len = 0;
    }
    if (!buf) {
        f.len = 0;
        return 0;
    }
    if (f.len + len <= f.cap) {
        memcpy(f.data + f.len, buf, len);
        f.len += len;
    }
    return 0;
}

int mpssTftpRead(void *, const char *req_path, uint8_t **out_buf, uint32_t *out_len) {
    if (req_path && out_buf && out_len) {
        for (int i = 0; i < 8; ++i) {
            auto &f = gMpssTftpRam[i];
            if (f.path[0] && !strcmp(f.path, req_path) && f.data) {
                const uint32_t alloc_sz = 4u + (f.len ? f.len : 1u);
                auto *raw = static_cast<uint8_t *>(IOMallocData(alloc_sz));
                if (!raw) return -1;
                *(uint32_t *)raw = alloc_sz;
                if (f.len) memcpy(raw + 4, f.data, f.len);
                *out_buf = raw + 4;
                *out_len = f.len;
                return 0;
            }
        }
    }
    return sheng_modem_fat_read(req_path, out_buf, out_len);
}

void mpssTftpFree(void *, uint8_t *buf) {
    sheng_modem_fat_free(buf);
}

void mpssTftpLog(void *, const char *op, const char *path, uint32_t, uint32_t) {
    if (!op || !path) return;
    if (op[0] == 'R' && op[4] == 'M') mpssTftpNote("M", path);
    else if (op[0] == 'W') mpssTftpNote("W", path);
}

void mpssTftpRx(void *, QcomQrtr *, uint32_t port, uint32_t node, uint32_t from_port,
                const uint8_t *data, uint32_t length) {
#ifndef SOCRATES_MPSS_CONTROL_ONLY
    if (gMpssBbConfigured && port >= 0x4100u && port < 0x8000u && &coachz_baseband_qrtr) {
        if (&socrates_mpss_bb) socrates_mpss_bb[4] = socrates_mpss_bb[4] + 1;
        (void)coachz_baseband_qrtr(port, node, from_port, data, length);
        return;
    }
#endif
    if ((port >= QCOM_TFTP_LISTEN_PORT0 && port < QCOM_TFTP_PORT_MIN) ||
        (port >= QCOM_TFTP_PORT_MIN && port <= QCOM_TFTP_PORT_MAX)) {
        qcom_tftp_on_packet(&gMpssTftp, port, node, from_port, data, length);
        socrates_mpss_host_svc[2] = gMpssTftp.rrq_count;
        socrates_mpss_host_svc[3] = gMpssTftp.wrq_count;
        socrates_mpss_host_svc[4] = gMpssTftp.served_count;
        socrates_mpss_host_svc[5] = gMpssTftp.enoent_count;
    }
}

void mpssServlocReceive(void *, QcomQrtr *router, uint32_t port, uint32_t node,
                        uint32_t from, const uint8_t *data, uint32_t length) {
    static const char *const modemServices[] = {"gps/gps_service", nullptr};
    static const char *const audioServices[] = {"avtimer/avtimer", nullptr};
    static const QcomPdDomain domains[] = {
        {"msm/modem/root_pd", 180u, modemServices},
        {"msm/adsp/audio_pd", 74u, audioServices},
    };
    uint8_t out[512];
    const uint32_t n = qcom_servloc_answer(domains, 2, data, length, out, sizeof out);
    socrates_mpss_host_svc[0] = socrates_mpss_host_svc[0] + 1;
    if (n && !qcom_qrtr_send_data(router, port, node, from, out, n))
        socrates_mpss_host_svc[1] = socrates_mpss_host_svc[1] + 1;
}

struct MpssDhmsClient {
    uint32_t id, dtSize, size;
    uint64_t pa;
    IOBufferMemoryDescriptor *buf;
};
MpssDhmsClient gMpssDhms[4] = {
    {0, 0, 0, 0, nullptr},
    {2, 0, 0, 0, nullptr},
    {1, 0x500000u, 0, 0, nullptr},
    {5, 0x1000000u, 0, 0, nullptr},
};

bool mpssDhmsGrab(MpssDhmsClient &c, uint32_t bytes) {
    const uint64_t size = ((uint64_t)bytes + 0x3fffu) & ~uint64_t(0x3fffu);
    if (!size || size > 0x1000000u) return false;
    auto *mem = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task, static_cast<IOOptionBits>(kIODirectionInOut) | kIOMemoryHostPhysicallyContiguous,
        size, 0x00000000ffffc000ull);
    if (!mem) return false;
    if (mem->prepare() != kIOReturnSuccess) { mem->release(); return false; }
    const uint64_t pa = mem->getPhysicalSegment(0, nullptr, kIOMemoryMapperNone);
    if (!pa || (pa & 0x3fffu)) { mem->complete(); mem->release(); return false; }
    bzero(mem->getBytesNoCopy(), size);
    cleanToPoc(mem->getBytesNoCopy(), size);

    constexpr uint32_t kMemProtect = 0x0c, kAssign = 0x16;
    const uint32_t kArgInfo = qcom_scm_args(7, QCOM_SCM_RO, QCOM_SCM_VAL, QCOM_SCM_RO) | (QCOM_SCM_RO << 12);
    auto *req = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task, static_cast<IOOptionBits>(kIODirectionInOut) | kIOMemoryHostPhysicallyContiguous,
        SocratesMpssScmBytes, 0xfffffffffffff000ull);
    if (!req || req->prepare() != kIOReturnSuccess) {
        if (req) req->release();
        mem->complete(); mem->release(); return false;
    }
    const uint64_t rpa = req->getPhysicalSegment(0, nullptr, kIOMemoryMapperNone);
    bool ok = false;
    if (!socrates_mpss_share_request(req->getBytesNoCopy(), SocratesMpssScmBytes, rpa, pa, size, 0)) {
        cleanToPoc(req->getBytesNoCopy(), SocratesMpssScmBytes);
        const auto res = scmCall(qcom_scm_fn(kMemProtect, kAssign), kArgInfo, rpa, 16, rpa + 64, rpa + 192);
        ok = scmOk(res);
    }
    req->complete(); req->release();
    if (!ok) { mem->complete(); mem->release(); return false; }
    c.buf = mem; c.pa = pa; c.size = static_cast<uint32_t>(size);
    return true;
}

void mpssDhmsReceive(void *, QcomQrtr *router, uint32_t port, uint32_t node,
                     uint32_t from, const uint8_t *data, uint32_t length) {
    QcomQmiMessage m;
    if (qcom_qmi_parse(data, length, &m) || m.type != QCOM_QMI_REQUEST) return;
    socrates_mpss_host_svc[8] = socrates_mpss_host_svc[8] + 1;
    uint8_t out[64] = {0};
    out[0] = QCOM_QMI_RESPONSE;
    out[1] = static_cast<uint8_t>(m.transaction); out[2] = static_cast<uint8_t>(m.transaction >> 8);
    out[3] = static_cast<uint8_t>(m.message); out[4] = static_cast<uint8_t>(m.message >> 8);
    uint32_t at = 7;
    auto putTlv = [&](uint8_t t, const void *v, uint16_t n) {
        out[at++] = t; out[at++] = static_cast<uint8_t>(n); out[at++] = static_cast<uint8_t>(n >> 8);
        if (n) memcpy(out + at, v, n);
        at += n;
    };
    auto tlvU32 = [&](uint8_t t, uint32_t dflt) -> uint32_t {
        uint32_t sz = 0; const uint8_t *p = qcom_qmi_tlv(&m, t, &sz);
        if (!p || sz < 4) return dflt;
        return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
               (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
    };
    auto findC = [&](uint32_t id) -> MpssDhmsClient * {
        for (auto &c : gMpssDhms) if (c.id == id) return &c;
        return nullptr;
    };
    if (m.message == 0x22u) {
        const uint32_t bytes = tlvU32(1, 0), cid = tlvU32(2, ~0u), seq = tlvU32(4, 0);
        MpssDhmsClient *c = findC(cid);
        if (c && !c->pa && bytes) (void)mpssDhmsGrab(*c, bytes);
        const bool ok = c && c->pa;
        const uint8_t res[4] = {ok ? uint8_t(0) : uint8_t(1), 0, ok ? uint8_t(0) : uint8_t(2), 0};
        putTlv(2, res, 4);
        putTlv(0x10, &seq, 4);
        if (ok) {
            socrates_mpss_host_svc[9] = socrates_mpss_host_svc[9] + 1;
            uint8_t v[13] = {1};
            memcpy(v + 1, &c->pa, 8);
            memcpy(v + 9, &c->size, 4);
            putTlv(0x11, v, 13);
        }
    } else if (m.message == 0x23u) {
        const uint8_t res[4] = {0, 0, 0, 0};
        putTlv(2, res, 4);
    } else if (m.message == 0x24u) {
        MpssDhmsClient *c = findC(tlvU32(1, ~0u));
        const uint8_t res[4] = {c ? uint8_t(0) : uint8_t(1), 0, c ? uint8_t(0) : uint8_t(3), 0};
        putTlv(2, res, 4);
        if (c) {
            const uint32_t sz = c->size ? c->size : c->dtSize;
            putTlv(0x10, &sz, 4);
        }
    } else {
        const uint8_t res[4] = {1, 0, 0x5e, 0};
        putTlv(2, res, 4);
    }
    const uint16_t plen = static_cast<uint16_t>(at - 7);
    out[5] = static_cast<uint8_t>(plen); out[6] = static_cast<uint8_t>(plen >> 8);
    (void)qcom_qrtr_send_data(router, port, node, from, out, at);
}

void mpssSsreqReceive(void *, QcomQrtr *router, uint32_t port, uint32_t node,
                      uint32_t from, const uint8_t *data, uint32_t length) {
    QcomQmiMessage m;
    if (qcom_qmi_parse(data, length, &m) || m.type != QCOM_QMI_REQUEST) return;
    socrates_mpss_host_svc[10] = socrates_mpss_host_svc[10] + 1;
    uint8_t out[14] = {QCOM_QMI_RESPONSE, static_cast<uint8_t>(m.transaction),
                       static_cast<uint8_t>(m.transaction >> 8), static_cast<uint8_t>(m.message),
                       static_cast<uint8_t>(m.message >> 8), 7, 0, 2, 4, 0, 0, 0, 0, 0};
    (void)qcom_qrtr_send_data(router, port, node, from, out, sizeof out);
}

int mpssConfigureLink(void *, SocratesMpssLink *link) {
    constexpr uint32_t kServlocPort = 0x4001;
    constexpr uint32_t kRmtfsPort = 0x4002;
    constexpr uint32_t kDhmsPort = 0x4008;
    constexpr uint32_t kSsreqPort = 0x4009;
    (void)qcom_qrtr_add_service(&link->qrtr, QCOM_SERVLOC_SERVICE, QCOM_SERVLOC_INSTANCE,
                                kServlocPort, mpssServlocReceive, link);
    (void)qcom_qrtr_add_service(&link->qrtr, 0x34u, 0x101u, kDhmsPort, mpssDhmsReceive, link);
    (void)qcom_qrtr_add_service(&link->qrtr, 0x35u, 0x1001u, kSsreqPort, mpssSsreqReceive, link);
    const int rc = qcom_qrtr_add_service(&link->qrtr, SocratesRmtfsService, 1, kRmtfsPort,
                                        mpssRmtfsReceive, link);
    if (!rc) socrates_mpss_rmtfs_stats[1] = 1;
    if (!rc) {
        qcom_tftp_init(&gMpssTftp, &link->qrtr, mpssTftpRead, mpssTftpFree, mpssTftpLog, nullptr);
        qcom_tftp_set_write_cb(&gMpssTftp, mpssTftpWrite);
        (void)qcom_qrtr_add_service(&link->qrtr, QCOM_TFTP_SVC_ID, 0x0001u, QCOM_TFTP_LISTEN_PORT0, mpssTftpRx, nullptr);
        (void)qcom_qrtr_add_service(&link->qrtr, QCOM_TFTP_SVC_ID, 0x0000u, QCOM_TFTP_LISTEN_PORT0 + 1u, mpssTftpRx, nullptr);
        (void)qcom_qrtr_add_service(&link->qrtr, QCOM_TFTP_SVC_ID, 0x0301u, QCOM_TFTP_LISTEN_PORT0 + 2u, mpssTftpRx, nullptr);
        (void)qcom_qrtr_add_service(&link->qrtr, QCOM_TFTP_SVC_ID, 0x0003u, QCOM_TFTP_LISTEN_PORT0 + 3u, mpssTftpRx, nullptr);
        qcom_qrtr_set_data_hook(&link->qrtr, mpssTftpRx, nullptr);
    }
    if (!rc && gMpssQuery) {
        int status = socrates_mpss_status_attach(&gMpssStatus, &link->qrtr, &link->session);
        if (!status && &socrates_radio_sample) gMpssStatus.radio_sample = socrates_radio_sample;
#ifndef SOCRATES_MPSS_CONTROL_ONLY
        if (!status && gMpssCold) {
            gMpssStatus.trial.radio_only = 2;
            status = socrates_ipa_qmi_attach(&gMpssIpaQmi, &link->qrtr, &link->session);
            if (!status) {
                gMpssIpaQmi.stats_pa = gMpssStatsPa;
                gMpssIpaPrevServiceHook = link->qrtr.service_hook;
                gMpssIpaPrevServiceCtx = link->qrtr.service_hook_context;
                qcom_qrtr_set_service_hook(&link->qrtr, mpssBbServiceHook, nullptr);
            }
        }
#endif
        return status;
    }
    return rc;
}

int mpssAssign(MpssAssignment &assignment, bool reclaim, uint64_t sharedBase = 0) {
    constexpr uint32_t kMemProtect = 0x0c, kAssign = 0x16;
    const uint32_t kArgInfo = qcom_scm_args(7, QCOM_SCM_RO, QCOM_SCM_VAL, QCOM_SCM_RO) |
        (QCOM_SCM_RO << 12);
    if (assignment.owner != (reclaim ? MpssMemoryOwner::ModemAccess : MpssMemoryOwner::Apps) || assignment.pendingRequest)
        return -EBUSY;
    auto *buffer = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task, static_cast<IOOptionBits>(kIODirectionInOut) | kIOMemoryHostPhysicallyContiguous,
        SocratesMpssScmBytes, 0xfffffffffffff000ull);
    if (!buffer) return -ENOMEM;
    if (buffer->prepare() != kIOReturnSuccess) {
        buffer->release();
        return -ENOMEM;
    }
    auto *data = buffer->getBytesNoCopy();
    const uint64_t phys = buffer->getPhysicalSegment(0, nullptr, kIOMemoryMapperNone);
    const int request = sharedBase
        ? socrates_mpss_rmtfs_request(data, SocratesMpssScmBytes, phys, sharedBase, reclaim)
        : socrates_mpss_dsm_request(data, SocratesMpssScmBytes, phys, reclaim);
    int error = -EINVAL;
    if (!request) {
        cleanToPoc(data, SocratesMpssScmBytes);
        const auto result = scmCall(qcom_scm_fn(kMemProtect, kAssign), kArgInfo, phys, 16, phys + 64, phys + 192);
        if (!reclaim) {
            socrates_mpss_trace[2] = static_cast<uint32_t>(result.x0);
            socrates_mpss_trace[3] = static_cast<uint32_t>(result.x1);
        }
        if (result.x0 == QCOM_SCM_INTERRUPTED) {
            assignment.pendingRequest = buffer;
            assignment.owner = MpssMemoryOwner::Unknown;
            return -ETIMEDOUT;
        }
        error = -EIO;
        if (scmOk(result)) {
            assignment.owner = reclaim ? MpssMemoryOwner::Apps : MpssMemoryOwner::ModemAccess;
            error = 0;
        }
    }
    buffer->complete();
    buffer->release();
    return error;
}

int mpssPrepare(void *) {
    socrates_mpss_trace[0] = 4;
    int rc = mpssReadNv();
    if (rc) return rc;
    socrates_mpss_trace[0] = 5;
    // The 16 KiB XNU window may have no pages below 4 GiB. RMTFS IOVEC
    // addresses are 32-bit. Use only a run reported free by DarwinBoot and
    // explicitly withheld from both VM adoption and the Adreno pool.
    DTEntry chosen = nullptr;
    const void *outside = nullptr, *kept = nullptr;
    unsigned outsideBytes = 0, keptBytes = 0;
    if (SecureDTLookupEntry(nullptr, "/chosen", &chosen) != kSuccess ||
        SecureDTGetProperty(chosen, "darwinboot-memory-outside", &outside, &outsideBytes) != kSuccess ||
        SecureDTGetProperty(chosen, "darwinboot-memory-outside-kept", &kept, &keptBytes) != kSuccess)
        return -ENOENT;
    if (!socrates_mpss_rmtfs_valid(outside, outsideBytes, kept, keptBytes, gPhysBase)) return -ERANGE;
    gMpssMetaReserved = socrates_mpss_metadata_valid(outside, outsideBytes, kept, keptBytes, gPhysBase);
    if (!gMpssMetaReserved) return -ERANGE;
#ifndef SOCRATES_MPSS_CONTROL_ONLY
    if (gMpssCold && !socrates_mpss_ipa_valid(outside, outsideBytes, kept, keptBytes, gPhysBase)) return -ERANGE;
#endif
    constexpr uint64_t phys = SOCRATES_RMTFS_BASE;
    if (!mapWindow(gMpssRmtfsWindow, phys, SocratesMpssRmtfsBytes, kIOMapWriteCombineCache))
        return -ENOMEM;
    auto *data = const_cast<uint8_t *>(gMpssRmtfsWindow.va);
    gMpssRmtfsPhys = phys;
    bzero(data, SocratesMpssRmtfsBytes);
    __asm__ volatile("dsb sy" ::: "memory");
    socrates_mpss_trace[0] = 6;
    rc = mpssAssign(gMpssRmtfs, false, phys);
    if (rc) {
        printf("socrates-mpss: RMTFS share failed %d\n", rc);
        return rc;
    }
    gRmtfs.shared = static_cast<uint8_t *>(data);
    gRmtfs.base = static_cast<uint32_t>(phys);
    gRmtfs.bytes = SocratesMpssRmtfsBytes;
    socrates_mpss_trace[0] = 7;
    rc = mpssAssign(gMpssDsm, false);
    if (rc) printf("socrates-mpss: DSM assign failed %d\n", rc);
    return rc;
}

SocratesMpssIpaClock gMpssClock;
bool gMpssLoadStateRequested, gMpssClockConfirmed;
bool gMpssIpaRetentionRequested, gMpssIpaPasAttempted, gMpssIpaMemoryVote;
SocratesIpaNocPlan gMpssIpaNoc;
bool gMpssIpaNocRequested;
Image gMpssIpaFirmware;
#ifndef SOCRATES_MPSS_CONTROL_ONLY
bool gMpssIpaEnable;
#endif

int mpssQmp(const char *message, bool requested, bool &pending) {
    if (qcom_qmp_step(&gQmp) != QcomQmpOpen) return -EBUSY;
    if (qcom_qmp_send(&gQmp, message) != QcomQmpSending) return -EBUSY;
    if (requested) pending = true;
    if (!waitUntil(1000, [] {return qcom_qmp_step(&gQmp) == QcomQmpOpen;})) {
        qcom_qmp_abandon(&gQmp);
        return -ETIMEDOUT;
    }
    if (!requested) pending = false;
    return 0;
}

int mpssIpaRetention(bool on) {
    return mpssQmp(on ? "{ class: bcm, res: ipa_pc, val: 1 }"
                      : "{ class: bcm, res: ipa_pc, val: 0 }",
                    on, gMpssIpaRetentionRequested);
}

void mpssReleaseIpaMemoryVote() {
    if (!gMpssIpaMemoryVote) return;
    const int rc = socrates_ipa_shared_noc_vote(false);
    if (rc) printf("socrates-mpss: IPA shared memory vote release pending %d\n", rc);
    gMpssIpaMemoryVote = false;
}

#ifndef SOCRATES_MPSS_CONTROL_ONLY
int mpssIpaNocEnable() {
    auto *db = static_cast<uint8_t *>(IOMallocData(kCmdDbSize));
    if (!db) return -ENOMEM;
    const int rc = readCmdDb(db) ? socrates_ipa_noc_plan(db, kCmdDbSize, &gMpssIpaNoc) : -EIO;
    IOFreeData(db, kCmdDbSize);
    if (rc) return rc;
    for (uint32_t address : gMpssIpaNoc.address)
        if (address == gMpssClock.address || address == gLcx.address || address == gLmx.address)
            return -EBUSY;
    bool done = false;
    const int sent = submitRpmhVotes(gMpssIpaNoc.address, gMpssIpaNoc.enable, SocratesIpaNocVotes, &done);
    if (!sent) gMpssIpaNocRequested = true;
    return sent ? sent : (done ? 0 : -ETIMEDOUT);
}

void mpssIpaNocRelease() {
    if (!gMpssIpaNocRequested) return;
    bool done = false;
    const int rc = submitRpmhVotes(gMpssIpaNoc.address, gMpssIpaNoc.idle, SocratesIpaNocVotes, &done);
    if (!rc && done) gMpssIpaNocRequested = false;
    else printf("socrates-mpss: IPA interconnect release failed %d\n", rc ? rc : -ETIMEDOUT);
}

int mpssStartIpaFirmware() {
    constexpr uint64_t kGsiBase = 0x03e04000, kGsiSize = 0x000fc000;
    constexpr uint32_t kGsiStatus = 0x25000, kGsiEnabled = 1;
    if (!gMpssClockConfirmed) return -ENXIO;
    int rc = mpssIpaNocEnable();
    socrates_mpss_ipa_stats[9] = rc ? rc : 1;
    if (rc) return rc;
    rc = mpssIpaRetention(true);
    if (rc) return rc;

    Window gsi = {};
    if (!mapWindow(gsi, kGsiBase, kGsiSize)) return -ENOMEM;
    const uint32_t before = rd(gsi, kGsiStatus);
    socrates_mpss_ipa_stats[2] = static_cast<int32_t>(before);
    uint32_t after = before;
    if (before == UINT32_MAX) {
        rc = -EIO;
    } else if (gMpssCold && ((before & kGsiEnabled) || (gMpss->ipa_in & SocratesMpssIpaSetupReady))) {
        rc = -EBUSY;
    } else if (!(before & kGsiEnabled)) {
        const auto &firmware = socrates_mpss_firmware[SocratesMpssIpaImage];
        rc = openImage(gMpssIpaFirmware, firmware.path);
        if (!rc) rc = socrates_mpss_check_layout(&gMpssIpaFirmware.mdt, &firmware);
        if (!rc && gMpssCold) {
            socrates_mpss_trace[1] = SocratesMpssPasIpa;
            rc = stageMpssHeader(gMpssIpaFirmware, SocratesMpssPasIpa, 2, SOCRATES_IPA_LOW_BASE);
        }
        if (!rc) {
            // Once authentication begins the firmware or its descriptor
            // can remain owned by IPA or the secure world until platform reset.
            gMpssIpaPasAttempted = true;
            if (gMpssCold) {
                int initialized = 0;
                ScmResult last = {};
                rc = initializePasHeader(gMpssIpaFirmware, SocratesMpssPasIpa, firmware.base,
                                         SOCRATES_IPA_LOW_BASE, &initialized, &last);
                auto *trace = socrates_mpss_pas[2];
                trace[3] = initialized && gMpssIpaFirmware.mdt.relocatable ?
                    QCOM_SCM_PAS_MEM_SETUP : QCOM_SCM_PAS_INIT_IMAGE;
                trace[4] = static_cast<uint64_t>(last.x0);
                trace[5] = last.x1;
                if (last.x0 == QCOM_SCM_INTERRUPTED) rc = -ETIMEDOUT;
            } else rc = authenticateHeader(gMpssIpaFirmware, SocratesMpssPasIpa, firmware.base);
        }
        if (!rc) rc = loadSegments(gMpssIpaFirmware, firmware.base, firmware.size);
        if (!rc) {
            const auto last = scm(QCOM_SCM_PAS_AUTH_AND_RESET, qcom_scm_args(1, 0, 0, 0),
                                  SocratesMpssPasIpa, 0, 0);
            if (gMpssCold) {
                socrates_mpss_pas[2][3] = QCOM_SCM_PAS_AUTH_AND_RESET;
                socrates_mpss_pas[2][4] = static_cast<uint64_t>(last.x0);
                socrates_mpss_pas[2][5] = last.x1;
            }
            if (!scmOk(last)) rc = last.x0 == QCOM_SCM_INTERRUPTED ? -ETIMEDOUT : -EAUTH;
        }
        if (!rc) {
            uint64_t deadline;
            clock_interval_to_deadline(500, kMillisecondScale, &deadline);
            for (;;) {
                after = rd(gsi, kGsiStatus);
                if (after == UINT32_MAX) {rc = -EIO; break;}
                if (after & kGsiEnabled) break;
                if (mach_absolute_time() >= deadline) {rc = -ETIMEDOUT; break;}
                service(waitEvents(10));
            }
        }
        if (gMpssIpaFirmware.file) {
            sheng_fw_close(gMpssIpaFirmware.file);
            gMpssIpaFirmware.file = nullptr;
        }
    }
    socrates_mpss_ipa_stats[3] = static_cast<int32_t>(after);
    if (!rc) {
        int voteRc = -ENXIO;
        if (socrates_ipa_shared_noc_vote) {
            for (unsigned attempt = 0; attempt < 12; ++attempt) {
                voteRc = socrates_ipa_shared_noc_vote(true);
                if (voteRc == 0 || voteRc == -EBUSY) gMpssIpaMemoryVote = true;
                if (voteRc != -EBUSY && voteRc != -ENXIO) break;
                if (attempt + 1 < 12) service(waitEvents(10));
            }
        }
        socrates_mpss_ipa_stats[8] = voteRc ? voteRc : 1;
        const int dmaRc = voteRc ? voteRc : ipaDmaPrepare(gMpssCold, gMpssCold ? gMpssStatsPa : 0);
        socrates_mpss_ipa_stats[5] = dmaRc ? dmaRc : 1;
        socrates_mpss_ipa_stats[6] = static_cast<int32_t>(gIpaDma.translation.leaf_pages);
        if (dmaRc) {
            rc = dmaRc;
            mpssReleaseIpaMemoryVote();
        }
        else {
            const int planRc = ipaGsiPlan(gsi);
            socrates_mpss_ipa_stats[7] = planRc ? planRc : 1;
            int smmuRc = 0;
            if (!planRc) {
                smmuRc = ipaSmmuStart();
                socrates_mpss_ipa_stats[10] = smmuRc ? smmuRc : 1;
                if (!smmuRc) socrates_mpss_ipa_stats[11] = static_cast<int32_t>(gIpaDma.domain.bank);
            }
            int gsiRc = 0;
            int globalRc = 0;
            int endpointRc = 0;
            int tableRc = 0;
            if (!planRc && !smmuRc) {
                gsiRc = ipaGsiAllocate(gsi);
                socrates_mpss_ipa_stats[13] = gsiRc ? -gsiRc : 1;
                if (!gsiRc) {
                    const bool ownGlobals = !(before & kGsiEnabled) &&
                        !(gMpss->ipa_in & SocratesMpssIpaSetupReady);
                    globalRc = ipaConfigureGlobal(ownGlobals);
                    socrates_mpss_ipa_stats[15] = globalRc ? globalRc : ownGlobals ? 1 : 2;
                    if (!globalRc) {
                        endpointRc = ipaConfigureEndpoints();
                        socrates_mpss_ipa_stats[14] = endpointRc ? endpointRc : 1;
                        if (!endpointRc && ownGlobals) {
                            tableRc = ipaPrepareTables();
                            socrates_mpss_ipa_stats[16] = tableRc ? tableRc : 1;
                            if (!tableRc && !(gMpss->ipa_in & SocratesMpssIpaSetupReady)) {
                                tableRc = ipaSubmitTables();
                                socrates_mpss_ipa_stats[17] = tableRc ? tableRc : 1;
                                if (!tableRc) {
                                    tableRc = ipaStartRx(1);
                                    if (!tableRc) tableRc = ipaStartRx(3);
                                    if (!tableRc) tableRc = ipaStartTx();
                                    socrates_mpss_ipa_stats[18] = tableRc ? tableRc : 1;
                                    if (!tableRc && &native_xigua_wan) {
                                        native_xigua_wan[1] = 5u; native_xigua_wan[2] = 0u;
                                        native_xigua_wan[3] = 18u; native_xigua_wan[7] = 2u;
                                        native_xigua_wan[8] = 2u;
                                    }
                                }
                            }
                        }
                    }
                }
            }
            if (planRc) rc = planRc;
            else if (smmuRc) rc = smmuRc;
            else if (gsiRc) rc = -gsiRc;
            else if (globalRc) rc = globalRc;
            else if (endpointRc) rc = endpointRc;
            else if (tableRc) rc = tableRc;
            if (rc && !ipaDmaRelease()) mpssReleaseIpaMemoryVote();
        }
    }
    unmap(gsi);
    return rc;
}

int mpssRunIpa() {
    socrates_mpss_ipa_stats[0] = 1;
    const int ipaRc = mpssStartIpaFirmware();
    if (ipaRc && !gMpssIpaPasAttempted) mpssIpaNocRelease();
    socrates_mpss_ipa_stats[1] = ipaRc;
    socrates_mpss_ipa_stats[0] = ipaRc ? -1 : 2;
    return ipaRc;
}
#endif

int mpssLoadState(bool on) {
    return mpssQmp(on ? "{class: image, res: load_state, name: modem, val: on}"
                      : "{class: image, res: load_state, name: modem, val: off}",
                    on, gMpssLoadStateRequested);
}

int mpssPowerOn(void *) {
    auto *db = static_cast<uint8_t *>(IOMallocData(kCmdDbSize));
    if (!db) return -ENOMEM;
    uint32_t addresses[2], values[2];
    socrates_mpss_trace[0] = 9;
    SocratesMpssIpaClock clock = {};
    int rc = readCmdDb(db) ? socrates_mpss_power_plan(db, kCmdDbSize, addresses, values) : -EIO;
    if (!rc) rc = socrates_mpss_ipa_clock(db, kCmdDbSize, &clock);
    IOFreeData(db, kCmdDbSize);
    if (rc) {
        printf("socrates-mpss: RPMh plan failed %d\n", rc);
        return rc;
    }
    if (addresses[0] == gLcx.address || addresses[0] == gLmx.address ||
        addresses[1] == gLcx.address || addresses[1] == gLmx.address ||
        clock.address == addresses[0] || clock.address == addresses[1] ||
        clock.address == gLcx.address || clock.address == gLmx.address)
        return -EBUSY;
    if (qcom_qmp_step(&gQmp) != QcomQmpOpen) return -EBUSY;

    bool done = false;
    socrates_mpss_trace[0] = 10;
    rc = submitRpmhVotes(addresses, values, 2, &done);
    if (!rc && !done) rc = -ETIMEDOUT;
    if (rc) {
        printf("socrates-mpss: RPMh ARC vote failed %d\n", rc);
        return rc;
    }
    socrates_mpss_trace[0] = 11;
    rc = mpssLoadState(true);
    if (rc) {
        printf("socrates-mpss: AOP modem on failed %d\n", rc);
        return rc;
    }
    socrates_mpss_trace[0] = 12;
    rc = submitRpmhVotes(&clock.address, &clock.enable, 1, &done);
    if (!rc) {
        // A vote without a completion can still have reached the RSC.
        gMpssClock = clock;
        gMpssClockConfirmed = done;
        if (!done) rc = -ETIMEDOUT;
    }
    printf("socrates-mpss: IPA clock addr=%x vote=%x rc=%d\n", clock.address, clock.enable, rc);
#ifndef SOCRATES_MPSS_CONTROL_ONLY
    if (!rc && gMpssCold) {
        socrates_mpss_trace[0] = 16;
        if (lockSmem()) {
            gMpssStatsRc = socrates_mpss_ipa_stats_alloc(&gSmem, kSmem, &gMpssStatsPa);
            unlockSmem();
        } else gMpssStatsRc = -EBUSY;
        if (gMpssStatsRc && gMpssStatsRc != QcomSmemExists && gMpssStatsRc != QcomSmemNoSpace)
            return gMpssStatsRc;
        rc = mpssRunIpa();
        if (!rc && (socrates_mpss_ipa_stats[17] != 1 ||
                    __atomic_load_n(&gIpaFaultStatus, __ATOMIC_RELAXED))) rc = -EIO;
        if (!rc) {
            const uint32_t bits = SocratesMpssIpaClockValid | SocratesMpssIpaClockEnabled;
            if (qcom_smp2p_update(&gMpss->smp2p, gMpss->ipa_entry, bits, bits))
                gMpss->ops->kick_smp2p(gMpss->context);
        }
    }
#endif
    return rc;
}

void mpssFinish(void *, int quiesced) {
    if (!quiesced) return;
#ifdef SOCRATES_MPSS_CONTROL_ONLY
    constexpr int dmaRc = 0;
#else
    const int dmaRc = gMpssIpaEnable ? ipaDmaRelease() : 0;
    if (dmaRc) socrates_mpss_ipa_stats[10] = dmaRc;
    else mpssReleaseIpaMemoryVote();
    if (!dmaRc && !gMpssIpaPasAttempted) mpssIpaNocRelease();
#endif
    qcom_tftp_shutdown(&gMpssTftp);
    for (auto &file : gRmtfs.files) {
        if (file.snapshot) {
            bzero(file.snapshot, file.bytes);
            IOFreeData(file.snapshot, file.bytes);
        }
    }
    gRmtfs = {};
    if (gMpssLoadStateRequested) {
        const int rc = mpssLoadState(false);
        if (rc) printf("socrates-mpss: AOP modem off failed %d\n", rc);
    }
    // The IPA engine can outlive the modem. Leave its vote and retention in
    // place after an IPA PAS attempt until the platform is reset.
    if (!dmaRc && gMpssIpaRetentionRequested && !gMpssIpaPasAttempted) {
        const int rc = mpssIpaRetention(false);
        if (rc) printf("socrates-mpss: IPA retention release failed %d\n", rc);
    }
    if (!dmaRc && gMpssClock.address && !gMpssIpaPasAttempted) {
        bool done = false;
        const int rc = submitRpmhVotes(&gMpssClock.address, &gMpssClock.disable, 1, &done);
        if (rc || !done) printf("socrates-mpss: IPA clock release failed %d\n", rc ? rc : -ETIMEDOUT);
        else {
            gMpssClock = {};
            gMpssClockConfirmed = false;
        }
    }
    // The AP ARC requests can also supply other clients.
    if (gMpssDsm.owner == MpssMemoryOwner::ModemAccess) {
        const int rc = mpssAssign(gMpssDsm, true);
        if (rc) printf("socrates-mpss: DSM reclaim failed %d\n", rc);
    }
    if (gMpssRmtfs.owner == MpssMemoryOwner::ModemAccess) {
        const int rc = mpssAssign(gMpssRmtfs, true, gMpssRmtfsPhys);
        if (rc) printf("socrates-mpss: RMTFS reclaim failed %d\n", rc);
    }
    if (gMpssRmtfsWindow.map && gMpssRmtfs.owner == MpssMemoryOwner::Apps) {
        if (gMpssRmtfsWindow.va) {
            bzero(const_cast<uint8_t *>(gMpssRmtfsWindow.va), SocratesMpssRmtfsBytes);
            __asm__ volatile("dsb sy" ::: "memory");
        }
        unmap(gMpssRmtfsWindow);
        gMpssRmtfsPhys = 0;
    }
}

void inspectSocratesMpssDsm() {
    DTEntry chosen = nullptr;
    const void *record = nullptr;
    unsigned bytes = 0;
    const bool passed = SecureDTLookupEntry(nullptr, "/chosen", &chosen) == kSuccess &&
        SecureDTGetProperty(chosen, "socrates-mpss-dsm", &record, &bytes) == kSuccess &&
        socrates_mpss_dsm_valid(record, bytes);
    socrates_mpss_dsm_status = passed ? 1 : -1;
}

void startSocratesMpss() {
    unsigned enabled = 0;
    if (!PE_parse_boot_argn("mpss-start", &enabled, sizeof enabled) || enabled < 1 || enabled > 4) return;
#ifdef SOCRATES_MPSS_CONTROL_ONLY
    if (enabled == 4) return;
#else
    gMpssCold = enabled == 4;
#endif
    gMpssQuery = enabled >= 2;
    gMpssTrial = enabled >= 3;
    socrates_mpss_trace[0] = 1;
    if (socrates_mpss_dsm_status != 1) {
        socrates_mpss_owner_status[0] = -1;
        socrates_mpss_owner_status[1] = -ENXIO;
        return;
    }
#ifndef SOCRATES_MPSS_CONTROL_ONLY
    unsigned ipa = 0;
    gMpssIpaEnable = gMpssCold || (PE_parse_boot_argn("mpss-ipa", &ipa, sizeof ipa) && ipa == 1);
#endif
    static const SocratesMpssBootOps ops = {
        mpssPrepare,
        mpssAllocate,
        [](void *) {ring(kMpssIpccClient, QCOM_IPCC_SIGNAL_SMP2P);},
        [](void *) {ring(kMpssIpccClient, QCOM_IPCC_SIGNAL_GLINK_QMP);},
        mpssPowerOn,
        mpssStartImage, mpssShutdownImage,
        mpssFinish,
        mpssConfigureLink,
        [](void *) -> int {return gMpssClockConfirmed;},
    };
    auto *images = static_cast<MpssImages *>(IOMallocZeroData(sizeof(MpssImages)));
    gMpss = static_cast<SocratesMpssBoot *>(IOMallocZeroData(sizeof(SocratesMpssBoot)));
    int result = images && gMpss ? 0 : -ENOMEM;
    for (unsigned i = 0; !result && i < 2; ++i) {
        socrates_mpss_trace[0] = 2 + i;
        result = openImage(images->image[i], socrates_mpss_firmware[i].path);
        if (!result) images->metadata[i] = images->image[i].mdt;
    }
    if (!result) result = socrates_mpss_boot_start(gMpss, &ops, images, &gSmem, images->metadata);

    gMpssImages = images;
    if (images) {
        for (auto &image : images->image) {
            if (image.file) sheng_fw_close(image.file);
            image.file = nullptr;
        }
    }
    if (gMpss) reportMpss();
    if (result && (!gMpss || gMpss->phase == SocratesMpssIdle)) {
        socrates_mpss_owner_status[0] = -1;
        socrates_mpss_owner_status[1] = result;
    }
    if (result) releaseMpssIfQuiesced();
}

bool socratesMpssActive() {
    return gMpss && gMpss->phase >= SocratesMpssWaitReady && gMpss->phase < SocratesMpssFailed;
}

void pollSocratesMpss() {
    if (!socratesMpssActive()) return;
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    const int rc = socrates_mpss_boot_poll(gMpss, ns / 1000000);
    if (!rc && gMpssQuery && gMpssStatus.session) {
        bool pollBridge = false;
        auto &a = gMpssStatus.trial;
        a.enabled = gMpssTrial;
        const auto *fs = socrates_mpss_rmtfs_stats;
        a.healthy = gMpss->phase == SocratesMpssOnline && fs[0] == 4 && fs[1] && fs[2] && !fs[3] && !fs[4];
#ifndef SOCRATES_MPSS_CONTROL_ONLY
        if (gMpssCold && gMpss->phase == SocratesMpssOnline) {
            if (__atomic_load_n(&gIpaFaultStatus, __ATOMIC_RELAXED)) gMpssIpaQmi.failed = IpaQmiDmaFault;
            const int ready = socrates_ipa_qmi_poll(&gMpssIpaQmi, &gMpss->link.qrtr,
                                                    gIpaDma.packetContext, ns / 1000000);
            a.healthy = a.healthy && ready == 1;
            if (ready == 1) {
                mpssEnsureBasebandBridge();
                pollBridge = gMpssBbConfigured && &coachz_baseband_poll;
            }
        }
#else
        (void)pollBridge;
#endif
        // Poll before the bridge can refill the outgoing QRTR queue.
        socrates_mpss_status_poll(&gMpssStatus, &gMpss->link.qrtr, ns / 1000000);
#ifndef SOCRATES_MPSS_CONTROL_ONLY
        if (pollBridge) {
            coachz_baseband_poll();
            static unsigned lastSnapshot, lastReport;
            const unsigned second = (unsigned)(ns / 1000000000ull);
            if (&socrates_cc_snapshot && second != lastSnapshot) {
                lastSnapshot = second;
                socrates_cc_snapshot();
            }
            if (&coachz_baseband_report && (!lastReport || second - lastReport >= 10u)) {
                lastReport = second;
                coachz_baseband_report(second);
            }
            if (&socrates_mpss_bb) socrates_mpss_bb[7] = socrates_mpss_bb[7] + 1;
        }
#endif
    }
    reportMpss();
    if (rc) {
        releaseMpssIfQuiesced();
        return;
    }
#ifndef SOCRATES_MPSS_CONTROL_ONLY
    if (socrates_mpss_ipa_stats[18] == 1) {
        const auto count = [](void *cookie, const uint8_t *, unsigned) {
            ++*static_cast<unsigned *>(cookie);
        };
        struct WanCounts {unsigned buffers, packets, malformed;};
        const auto receive = [](void *cookie, const uint8_t *data, unsigned bytes) {
            auto &counts = *static_cast<WanCounts *>(cookie);
            ++counts.buffers;
            const auto packet = [](void *arg, uint8_t mux, const uint8_t *ip, unsigned len) {
                ++static_cast<WanCounts *>(arg)->packets;
                if (ip && len >= 20u) {
                    const uint32_t ver = ip[0] >> 4;
                    if ((ver == 4u || ver == 6u) && &socrates_bb_deliver_ip)
                        socrates_bb_deliver_ip(mux, ip, len, ver);
                }
            };
            if (socrates_ipa_qmap_receive(data, bytes, packet, cookie) < 0) ++counts.malformed;
        };
        unsigned lan = 0;
        WanCounts wan = {};
        int rxRc = ipaPollRx(1, count, &lan);
        if (!rxRc) rxRc = ipaPollRx(3, receive, &wan);
        if (!rxRc) rxRc = ipaPollTx();
        __atomic_fetch_add(&socrates_mpss_ipa_stats[19], static_cast<int32_t>(lan), __ATOMIC_RELAXED);
        __atomic_fetch_add(&socrates_mpss_ipa_stats[20], static_cast<int32_t>(wan.buffers), __ATOMIC_RELAXED);
        __atomic_fetch_add(&socrates_mpss_ipa_stats[21], static_cast<int32_t>(wan.packets), __ATOMIC_RELAXED);
        __atomic_fetch_add(&socrates_mpss_ipa_stats[22], static_cast<int32_t>(wan.malformed), __ATOMIC_RELAXED);
        if (rxRc) {
            socrates_mpss_ipa_stats[18] = rxRc;
            (void)ipaDmaRelease();
        }
    }
    if (!gMpssIpaEnable || gMpss->phase != SocratesMpssOnline || socrates_mpss_ipa_stats[0]) return;
    (void)mpssRunIpa();
#endif
}
