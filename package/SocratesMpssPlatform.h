/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef SOCRATES_MPSS_PLATFORM_H
#define SOCRATES_MPSS_PLATFORM_H

#include "QcomRpmh.h"

#ifdef __cplusplus
extern "C" {
#endif

enum {SocratesMpssIpaClockKhz = 120000};
typedef struct {
    uint32_t address, enable, disable;
} SocratesMpssIpaClock;

int socrates_mpss_ipa_clock(const uint8_t *db, size_t bytes, SocratesMpssIpaClock *clock);

enum {SocratesIpaNocVotes = 4};
typedef struct {
    uint32_t address[SocratesIpaNocVotes], enable[SocratesIpaNocVotes], idle[SocratesIpaNocVotes];
} SocratesIpaNocPlan;

/* BCMs for IPA memory/config paths other than the CPU-owned DDR votes. */
int socrates_ipa_noc_plan(const uint8_t *db, size_t bytes, SocratesIpaNocPlan *out);

enum {SocratesMpssScmBytes = 256, SocratesMpssRmtfsBytes = 0x280000};

#define SOCRATES_RMTFS_BASE UINT64_C(0xd1000000)

/* One dedicated 64 KiB slot per PAS image. Never assign these pages to RMTFS. */
#define SOCRATES_MPSS_META_BASE UINT64_C(0xd1280000)
enum {SocratesMpssMetaSlot = 0x10000, SocratesMpssMetaBytes = 2 * SocratesMpssMetaSlot};

/* Cold IPA only. PAS 15, translation tables and DMA pages never overlap. */
#define SOCRATES_IPA_LOW_BASE UINT64_C(0xd12a0000)
enum {SocratesIpaLowBytes = 0x300000};
int socrates_mpss_ipa_valid(const void *outside, size_t outside_bytes,
                            const void *kept, size_t kept_bytes, uint64_t window_base);

int socrates_mpss_metadata_valid(const void *outside, size_t outside_bytes,
                                 const void *kept, size_t kept_bytes, uint64_t window_base);

/* Both tables contain little-endian pairs of physical base and length. */
int socrates_mpss_rmtfs_valid(const void *outside, size_t outside_bytes,
                              const void *kept, size_t kept_bytes, uint64_t window_base);

/* Build a Qualcomm SCM memory assignment for the fixed DSM carveout. The
 * caller supplies one physically contiguous buffer and its physical address. */
int socrates_mpss_dsm_request(void *buffer, size_t bytes, uint64_t phys, int reclaim);

/* RMTFS uses the same SCM ABI and retains HLOS access while the modem runs.
 * 'base' is the physical address of the owner's contiguous RMTFS allocation. */
int socrates_mpss_rmtfs_request(void *buffer, size_t bytes, uint64_t phys, uint64_t base, int reclaim);
int socrates_mpss_share_request(void *buffer, size_t bytes, uint64_t phys, uint64_t base, uint64_t size, int reclaim);

/* Validate the exact reserved span reported by the loader. */
int socrates_mpss_dsm_valid(const void *record, size_t bytes);

/* Build the MPSS ARC vote pair from cmd-db and the stock DT level requests.
 * Output arrays are populated only when both resources are usable. */
int socrates_mpss_power_plan(const uint8_t *db, size_t bytes, uint32_t addresses[2], uint32_t values[2]);

#ifdef __cplusplus
}
#endif
#endif
