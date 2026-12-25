/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "SocratesMpssPlatform.h"

int socrates_mpss_ipa_clock(const uint8_t *db, size_t bytes, SocratesMpssIpaClock *clock)
{
    if (!clock) return QcomRpmhArgument;
    SocratesMpssIpaClock plan;
    int rc = qcom_cmd_db_clock_vote(db, bytes, "IP0", SocratesMpssIpaClockKhz, &plan.address, &plan.enable);
    if (rc) return rc;
    rc = qcom_cmd_db_clock_vote(db, bytes, "IP0", 0, &plan.address, &plan.disable);
    if (rc) return rc;
    *clock = plan;
    return QcomRpmhOk;
}

static uint32_t bandwidth_vote(const QcomRpmhBcm *bcm, uint32_t kbps)
{
    /* Both SN0 and SN3 cover a single 16-byte path. */
    const uint64_t scaled = (uint64_t)kbps * 1000u * bcm->width;
    const uint64_t divisor = (uint64_t)bcm->unit * 16u;
    const uint64_t vote = (scaled + divisor - 1u) / divisor;
    return vote > 0x3fff ? 0x3fff : (uint32_t)vote;
}

int socrates_ipa_noc_plan(const uint8_t *db, size_t bytes, SocratesIpaNocPlan *out)
{
    static const char *const names[] = {"SN3", "SN0", "SH1", "CN0"};
    typedef struct {
        QcomRpmhBcm bcm;
        uint32_t enable, idle;
    } Vote;
    Vote votes[SocratesIpaNocVotes];
    if (!out) return QcomRpmhArgument;
    for (unsigned i = 0; i < SocratesIpaNocVotes; ++i) {
        Vote vote = {0};
        const int rc = qcom_cmd_db_bcm(db, bytes, names[i], &vote.bcm);
        if (rc) return rc;
        if (i < 2) {
            if (!vote.bcm.width) return QcomRpmhCorrupt;
            const uint32_t avg = bandwidth_vote(&vote.bcm, 600000);
            const uint32_t peak = bandwidth_vote(&vote.bcm, 1900000);
            vote.enable = (1u << 29) | (avg << 14) | peak;
            /* SN0 is a keepalive BCM even without this client. */
            if (i == 1) vote.idle = (1u << 29) | (1u << 14) | 1u;
        } else {
            vote.enable = (1u << 29) | 1u;
            /* SH1 spans the CPU/config path as well as IPA. Preserve its
             * enable bit on exit, along with CN0's keepalive. */
            if (i == 3) vote.enable |= 1u << 14;
            vote.idle = vote.enable;
        }
        for (unsigned j = 0; j < i; ++j)
            if (votes[j].bcm.address == vote.bcm.address) return QcomRpmhCorrupt;
        unsigned j = i;
        while (j && votes[j - 1].bcm.vcd > vote.bcm.vcd) {
            votes[j] = votes[j - 1];
            --j;
        }
        votes[j] = vote;
    }
    for (unsigned i = 0; i < SocratesIpaNocVotes; ++i) {
        const uint32_t commit = (i + 1 == SocratesIpaNocVotes || votes[i].bcm.vcd != votes[i + 1].bcm.vcd)
            ? 1u << 30 : 0;
        out->address[i] = votes[i].bcm.address;
        out->enable[i] = votes[i].enable | commit;
        out->idle[i] = votes[i].idle | commit;
    }
    return QcomRpmhOk;
}

int socrates_mpss_power_plan(const uint8_t *db, size_t bytes, uint32_t addresses[2], uint32_t values[2])
{
    static const char *const names[] = {"cx.lvl", "mss.lvl"};
    static const uint16_t levels[] = {0x180, 0x140};
    QcomRpmhResource resources[2];
    uint32_t indices[2];
    if (!addresses || !values) return QcomRpmhArgument;
    for (unsigned i = 0; i < 2; ++i) {
        int rc = qcom_cmd_db_find(db, bytes, names[i], &resources[i]);
        if (rc) return rc;
        /* The AP vote can be shared. Keep the highest supported level,
         * as in the Xigua MPSS backend, and verify the stock minimum. */
        rc = qcom_rpmh_level_index(&resources[i], UINT32_MAX, &indices[i]);
        if (rc || !indices[i] || resources[i].levels[indices[i]] < levels[i])
            return QcomRpmhNoLevel;
    }
    if (resources[0].address == resources[1].address) return QcomRpmhCorrupt;
    for (unsigned i = 0; i < 2; ++i) {
        addresses[i] = resources[i].address;
        values[i] = indices[i];
    }
    return 0;
}

#define SOCRATES_DSM_BASE UINT64_C(0xd4d00000)
#define SOCRATES_DSM_SIZE UINT64_C(0x03300000)

static uint64_t read_le64(const uint8_t *bytes)
{
    uint64_t value = 0;
    for (unsigned i = 0; i < 8; ++i) value |= (uint64_t)bytes[i] << (8 * i);
    return value;
}

static void write_le64(uint8_t *bytes, uint64_t value)
{
    for (unsigned i = 0; i < 8; ++i) bytes[i] = (uint8_t)(value >> (8 * i));
}

int socrates_mpss_dsm_valid(const void *record, size_t bytes)
{
    if (!record || bytes != 16) return 0;
    const uint8_t *value = record;
    return read_le64(value) == SOCRATES_DSM_BASE && read_le64(value + 8) == SOCRATES_DSM_SIZE;
}

static int reserved_run_valid(const void *outside, size_t outside_bytes,
                              const void *kept, size_t kept_bytes, uint64_t window_base,
                              uint64_t base, uint64_t end)
{
    if (!outside || !kept || !outside_bytes || !kept_bytes ||
        (outside_bytes | kept_bytes) % 16 || outside_bytes > 64 * 16 ||
        kept_bytes > 64 * 16 || window_base < end) return 0;
    // Require exactly one covering free run and an explicit, exact reservation.
    // Reject overlapping records, even if the first record looked sufficient.
    for (unsigned table = 0; table < 2; ++table) {
        const uint8_t *data = table ? kept : outside;
        const size_t size = table ? kept_bytes : outside_bytes;
        int found = 0;
        for (size_t at = 0; at < size; at += 16) {
            const uint64_t start = read_le64(data + at);
            const uint64_t length = read_le64(data + at + 8);
            if (!start && !length) continue;
            if (!length || length > UINT64_MAX - start || ((start | length) & 4095)) return 0;
            if (start >= end || start + length <= base) continue;
            if (found || start > base || start + length < end) return 0;
            if (table && (start != base || start + length != end)) return 0;
            found = 1;
        }
        if (!found) return 0;
    }
    return 1;
}

int socrates_mpss_rmtfs_valid(const void *outside, size_t outside_bytes,
                              const void *kept, size_t kept_bytes, uint64_t window_base)
{
    return reserved_run_valid(outside, outside_bytes, kept, kept_bytes, window_base,
                              SOCRATES_RMTFS_BASE, SOCRATES_RMTFS_BASE + SocratesMpssRmtfsBytes);
}

int socrates_mpss_ipa_valid(const void *outside, size_t outside_bytes,
                            const void *kept, size_t kept_bytes, uint64_t window_base)
{
    _Static_assert(SOCRATES_IPA_LOW_BASE >= SOCRATES_MPSS_META_BASE + SocratesMpssMetaBytes &&
                   SOCRATES_IPA_LOW_BASE + SocratesIpaLowBytes <= UINT64_C(0xd4d00000) &&
                   !((SOCRATES_IPA_LOW_BASE | SocratesIpaLowBytes) & 0xffff),
                   "IPA pages must be aligned between MPSS metadata and DSM");
    return reserved_run_valid(outside, outside_bytes, kept, kept_bytes, window_base,
                              SOCRATES_IPA_LOW_BASE, SOCRATES_IPA_LOW_BASE + SocratesIpaLowBytes);
}

int socrates_mpss_metadata_valid(const void *outside, size_t outside_bytes,
                                 const void *kept, size_t kept_bytes, uint64_t window_base)
{
    _Static_assert(SOCRATES_MPSS_META_BASE >= SOCRATES_RMTFS_BASE + SocratesMpssRmtfsBytes &&
                   SOCRATES_MPSS_META_BASE + SocratesMpssMetaBytes <= UINT64_C(0xd4d00000) &&
                   !((SOCRATES_MPSS_META_BASE | SocratesMpssMetaSlot) & 0xffff),
                   "PAS slots must be aligned between RMTFS and DSM");
    return reserved_run_valid(outside, outside_bytes, kept, kept_bytes, window_base,
                              SOCRATES_MPSS_META_BASE, SOCRATES_MPSS_META_BASE + SocratesMpssMetaBytes);
}

static int mpss_scm_request(void *buffer, size_t bytes, uint64_t phys, uint64_t base, uint64_t size,
                             int share, int reclaim)
{
    if (!buffer || bytes < SocratesMpssScmBytes || !phys || (phys & 63) ||
        phys > UINT64_MAX - SocratesMpssScmBytes || (reclaim != 0 && reclaim != 1) ||
        (phys < base + size && phys + SocratesMpssScmBytes > base))
        return -1;

    enum {Hlos = 3, ModemMsa = 15, ReadWrite = 6};
    uint8_t *data = buffer;
    for (unsigned i = 0; i < SocratesMpssScmBytes; ++i) data[i] = 0;
    write_le64(data, base);
    write_le64(data + 8, size);
    uint64_t sources = reclaim ? ModemMsa : Hlos;
    if (share && reclaim) sources = Hlos | (uint64_t)ModemMsa << 32;
    write_le64(data + 64, sources);
    write_le64(data + 128, ((reclaim || share) ? Hlos : ModemMsa) | (uint64_t)ReadWrite << 32);
    if (share && !reclaim)
        write_le64(data + 152, ModemMsa | (uint64_t)ReadWrite << 32);

    /* Arguments 3 through 6 are passed via the extended arguments pointer. */
    write_le64(data + 192, share && reclaim ? 8 : 4);
    write_le64(data + 200, phys + 128);
    write_le64(data + 208, share && !reclaim ? 48 : 24);
    return 0;
}

int socrates_mpss_dsm_request(void *buffer, size_t bytes, uint64_t phys, int reclaim)
{
    return mpss_scm_request(buffer, bytes, phys, SOCRATES_DSM_BASE, SOCRATES_DSM_SIZE, 0, reclaim);
}

int socrates_mpss_rmtfs_request(void *buffer, size_t bytes, uint64_t phys, uint64_t base, int reclaim)
{
    /* The firmware RMTFS IOVEC physical address is 32-bit. Use complete
     * 16 KiB pages so no adjacent XNU allocation can become shared. */
    if (!base || (base & 0x3fffu) || base > (UINT64_C(1) << 32) - SocratesMpssRmtfsBytes)
        return -1;
    return mpss_scm_request(buffer, bytes, phys, base, SocratesMpssRmtfsBytes, 1, reclaim);
}

int socrates_mpss_share_request(void *buffer, size_t bytes, uint64_t phys, uint64_t base, uint64_t size, int reclaim)
{
    if (!base || !size || ((base | size) & 0x3fffu) || size > UINT64_MAX - base)
        return -1;
    return mpss_scm_request(buffer, bytes, phys, base, size, 1, reclaim);
}
