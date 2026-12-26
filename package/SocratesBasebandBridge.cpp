// SPDX-License-Identifier: BSD-2-Clause-Patent
// Minimal board-side glue linking QcomSdx70Baseband/commcenter/coachz_baseband.cpp
// into the Socrates 16 KiB SM8550 kernel.
#include <stdint.h>
#include <stddef.h>
#include <sys/errno.h>
#include <IOKit/IOLib.h>
#include "QcomBaseband.h"
#include "SocratesMpssStatus.h"
#include "MarbleRadioStatus.h"

extern "C" {

// Shared C-linkage telemetry & state arrays expected by coachz_baseband.cpp
volatile uint32_t native_xigua_abp[24] = { 1 };
volatile int32_t native_xigua_auto[8] = { 1 };
volatile uint32_t native_xigua_data[24] = { 1 };
volatile uint32_t native_xigua_dds[24] = { 1 };
volatile int32_t native_xigua_ims[36] = { 1 };
volatile int32_t native_xigua_ims2[36] = { 0 };
volatile int32_t native_xigua_link[32] = { 1 };
volatile int32_t native_xigua_lte[8];
volatile int32_t native_xigua_nas[16] = { 1 };
volatile int32_t native_xigua_nas2[16] = { 1 };
volatile int32_t native_xigua_nas_routes[2][12];
volatile uint32_t native_xigua_nas_starting;
volatile int32_t native_xigua_packets[20] = { 1 };
volatile int32_t native_xigua_pref[8];
volatile int32_t native_xigua_recheck[20] = { 1 };
volatile int32_t native_xigua_reinsert[20];
volatile int32_t native_xigua_service[28];
volatile uint64_t native_xigua_socket_cookie[2];
volatile uint64_t native_xigua_confirmed_empty[2];
volatile uint32_t native_xigua_timers[16] = { 1 };
volatile int32_t native_xigua_uim[12];
volatile int32_t native_xigua_voice[40] = { 1 };
volatile int32_t native_xigua_voice2[40] = { 1 };
volatile uint32_t native_xigua_voice_events[12];
volatile uint32_t native_xigua_voice_events2[12];
volatile uint32_t native_xigua_wan[32] = { 1 };
volatile int32_t native_xigua_wds[32] = { 1 };
volatile int32_t native_xigua_bbfw[8];
volatile int32_t native_radio_status[4][8];

// Reuse verified replies on the MPSS owner. Leave WDS to its own transport.
void socrates_radio_sample(unsigned i, const SocratesMpssQuery *q, const uint8_t *data, uint32_t len)
{
    if (i >= MpssQueries) return;
    const unsigned index = i == MpssDms ? 0u : i == MpssUim ? 1u : 2u;
    volatile int32_t *row = native_radio_status[index];
    uint32_t values[5] = {};
    int rc = q->state == MpssTimeout ? -3 : q->state == MpssBusy ? -4 : -1;
    if (data && q->state == MpssValid)
        rc = marble_radio_decode(index, q->transaction, data, len, values);
    else if (q->state == MpssQmiError && q->error) rc = q->error;
    row[0] = (int32_t)q->sent;
    for (unsigned j = 0; j < 5; ++j) row[3+j] = rc ? -1 : (int32_t)values[j];
    row[2] = rc;
    __atomic_store_n(&row[1], (int32_t)q->replies, __ATOMIC_RELEASE);
}
volatile int32_t native_ipa_init[20];
volatile int32_t native_ipa_complete[20];
volatile uint64_t marble_system_sleep[24];

// Board-side summary row for BootLog.c
// [0]=enabled [1]=configured [2]=srv_added [3]=srv_del [4]=qrtr_in [5]=qrtr_out [6]=wan_pub [7]=polls
volatile uint32_t socrates_mpss_bb[8];

static void (*gSocratesDataRx)(uint32_t mux, const uint8_t *ip, uint32_t length, uint32_t ip_version);

void coachz_modem_data_receiver(void (*receiver)(uint32_t mux, const uint8_t *ip, uint32_t length, uint32_t ip_version))
{
    gSocratesDataRx = receiver;
}

int coachz_modem_data_send(uint32_t, const uint8_t *, uint32_t)
{
    return EBUSY;
}

void xigua_baseband_tx_kick(void) {}
unsigned xigua_baseband_tx_capacity(void) { return 0; }
int xigua_baseband_tx_batch(uint32_t, const void *, unsigned) { return EBUSY; }

void marble_cell_config_set(const void *) {}
void marble_uim_changed(const uint8_t *, unsigned) {}
void marble_voice_demand(uint64_t) {}
void marble_voice_occupied(bool) {}

void marble_wan_publication(unsigned active)
{
    socrates_mpss_bb[6] = active ? 1u : 0u;
}

void socrates_bb_deliver_ip(uint32_t mux, const uint8_t *ip, uint32_t length, uint32_t ip_version)
{
    if (gSocratesDataRx) gSocratesDataRx(mux, ip, length, ip_version);
}

} // extern "C"
