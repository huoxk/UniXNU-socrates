// SPDX-License-Identifier: BSD-2-Clause-Patent
// Minimal board-side glue linking QcomSdx70Baseband/commcenter/coachz_baseband.cpp
// into the Socrates 16 KiB SM8550 kernel.
#include <stdint.h>
#include <stddef.h>
#include <sys/errno.h>
#include <sys/kauth.h>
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
volatile int32_t native_xigua_ims[36] = { 0 };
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
volatile uint64_t native_xigua_socket_cookie[2];
volatile uint64_t native_xigua_confirmed_empty[2];
volatile uint32_t native_xigua_timers[16] = { 0 };
volatile int32_t native_xigua_uim[12];
volatile int32_t native_xigua_voice[40] = { 0 };
volatile int32_t native_xigua_voice2[40] = { 0 };
volatile uint32_t native_xigua_voice_events[12];
volatile uint32_t native_xigua_voice_events2[12];
volatile uint32_t native_xigua_wan[32] = { 1 };
volatile int32_t native_xigua_wds[32] = { 1 };
volatile int32_t native_radio_status[4][8];

static void socrates_set_nas_route(unsigned sub, uint32_t route, bool confirmed_empty)
{
    if (sub >= 2u) return;
    volatile uint64_t *word = native_xigua_socket_cookie + sub;
    const uint64_t old = __atomic_load_n(word, __ATOMIC_RELAXED);
    const uint32_t prior = (uint32_t)old;
    uint64_t cookie = old;
    if (route != prior) {
        cookie = (((old >> 32) + 1ull) << 32) | (uint64_t)route;
        __atomic_store_n(word, cookie, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&native_xigua_nas_routes[sub][0], (int32_t)route, __ATOMIC_RELEASE);
    __atomic_store_n(native_xigua_confirmed_empty + sub,
                     (!route && confirmed_empty) ? cookie : 0ull, __ATOMIC_RELEASE);
}

extern volatile uint32_t native_xigua_carrier[16];

static void socrates_update_sim_routes(const uint8_t *data, uint32_t len)
{
    native_xigua_carrier[0] = 1u;
    uint32_t route[2] = { 0, 0 };
    bool empty[2] = { false, false };
    if (data && len >= 7u && data[0] == 2u &&
        (uint16_t)(data[3] | ((uint16_t)data[4] << 8)) == 0x2fu) {
        const uint8_t *p = nullptr;
        uint32_t n = 0;
        for (uint32_t off = 7u; off + 3u <= len;) {
            const uint8_t t = data[off];
            const uint32_t sz = (uint32_t)data[off + 1u] | ((uint32_t)data[off + 2u] << 8);
            off += 3u;
            if (sz > len - off) { p = nullptr; break; }
            if (t == 0x10u) { p = data + off; n = sz; break; }
            off += sz;
        }
        if (p && n >= 9u) {
            const uint16_t primary = (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
            const uint16_t secondary = (uint16_t)(p[4] | ((uint16_t)p[5] << 8));
            const uint32_t count = p[8];
            uint32_t at = 9u;
            bool ok = true;
            for (uint32_t slot = 0; slot < count; ++slot) {
                if (n - at < 6u) { ok = false; break; }
                const uint8_t st = p[at];
                const uint32_t apps = p[at + 5u];
                if (slot < 2u && st == 0u) empty[slot] = true;
                at += 6u;
                for (uint32_t a = 0; a < apps; ++a) {
                    if (n - at < 14u || p[at + 6u] > n - at - 14u) { ok = false; break; }
                    if (st == 1u && p[at] == 2u && p[at + 1u] == 7u && slot < 2u) {
                        const uint16_t id = (uint16_t)((slot << 8) | a);
                        const uint32_t r = ((slot + 1u) << 8) | (slot + 1u);
                        if (primary == id) route[0] = r;
                        if (secondary == id) route[1] = r;
                    }
                    at += 14u + p[at + 6u];
                }
                if (!ok) break;
            }
            if (!ok || at != n) { route[0] = route[1] = 0; empty[0] = empty[1] = false; }
        }
    }
    socrates_set_nas_route(0u, route[0], empty[0]);
    socrates_set_nas_route(1u, route[1], empty[1]);
    native_xigua_uim[0] = 1;
    native_xigua_uim[2] = (route[0] || route[1]) ? 1 : 0;
    native_xigua_uim[3] = route[0] ? 1 : 0;
    native_xigua_uim[4] = route[1] ? 1 : 0;
    native_xigua_uim[5] = route[0] ? 1 : 0;
    native_xigua_uim[6] = route[0] ? 2 : 0;
    native_xigua_uim[7] = route[0] ? 7 : 0;
    native_xigua_uim[8] = route[1] ? 1 : 0;
    native_xigua_uim[9] = route[1] ? 2 : 0;
    native_xigua_uim[10] = route[1] ? 7 : 0;
    __atomic_store_n(&native_xigua_nas_starting, 0u, __ATOMIC_RELEASE);
}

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
    if (!rc && !native_radio_status[3][1]) {
        native_radio_status[3][0] = 1;
        native_radio_status[3][2] = 0;
        native_radio_status[3][3] = 1;
        __atomic_store_n(&native_radio_status[3][1], 1, __ATOMIC_RELEASE);
    }
    if (i == MpssUim) socrates_update_sim_routes(!rc ? data : nullptr, !rc ? len : 0u);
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

extern unsigned socrates_ipa_wan_capacity(void);
extern int socrates_ipa_wan_send(uint8_t mux, const uint8_t *packet, unsigned length);

struct socrates_tx_packet {
    const uint8_t *data;
    uint32_t length;
};

int coachz_modem_data_send(uint32_t mux, const uint8_t *ip, uint32_t length)
{
    const int rc = socrates_ipa_wan_send((uint8_t)mux, ip, length);
    if (!rc) __atomic_fetch_add(&native_xigua_wan[16], 1u, __ATOMIC_RELAXED);
    return rc;
}

void xigua_baseband_tx_kick(void) {}
unsigned xigua_baseband_tx_capacity(void) {
    const unsigned cap = socrates_ipa_wan_capacity();
    return cap > 8u ? 8u : cap;
}
int xigua_baseband_tx_batch(uint32_t mux, const void *packets, unsigned count)
{
    if (!packets || !count) return EINVAL;
    if (socrates_ipa_wan_capacity() < count) return EBUSY;
    const auto *pkts = static_cast<const socrates_tx_packet *>(packets);
    for (unsigned i = 0; i < count; ++i) {
        const int rc = socrates_ipa_wan_send((uint8_t)mux, pkts[i].data, pkts[i].length);
        if (rc) return rc;
        __atomic_fetch_add(&native_xigua_wan[16], 1u, __ATOMIC_RELAXED);
    }
    return 0;
}

void marble_uim_changed(const uint8_t *, unsigned) {}
void marble_voice_demand(uint64_t) {}
void marble_voice_occupied(bool) {}

void marble_wan_publication(unsigned active)
{
    const uint32_t pub = (active && gSocratesDataRx) ? 1u : 0u;
    socrates_mpss_bb[6] = pub;
    native_xigua_wan[28] = pub;
}

void socrates_bb_deliver_ip(uint32_t mux, const uint8_t *ip, uint32_t length, uint32_t ip_version)
{
    __atomic_fetch_add(&native_xigua_wan[14], 1u, __ATOMIC_RELAXED);
    if (gSocratesDataRx) gSocratesDataRx(mux, ip, length, ip_version);
}

} // extern "C"

#include "MarbleCellularService.inc"

extern "C" void socrates_cellular_service_start(void)
{
    startMarbleCell();
}
