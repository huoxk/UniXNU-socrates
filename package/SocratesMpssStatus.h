/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef SOCRATES_MPSS_STATUS_H
#define SOCRATES_MPSS_STATUS_H
#include "QcomQrtr.h"
#ifdef __cplusplus
extern "C" {
#endif

enum { MpssUim, MpssNas, MpssDms, MpssQueries };
enum { MpssNoService, MpssPending, MpssValid, MpssQmiError, MpssTimeout, MpssInvalid, MpssBusy };
typedef struct {
    uint64_t next_ms;
    uint32_t node, port, instance, sent, replies, timeouts, ignored, refused;
    uint16_t transaction, error;
    uint8_t state;
} SocratesMpssQuery;

typedef struct {
    uint8_t card_error[2], apps[2], usim[2];
    /* GW indices are zero-based slot:application pairs. 0xffff means unset. */
    uint16_t primary, secondary;
    uint8_t primary_type, primary_state;
} SocratesMpssSim;

/* Mode 3 can issue both requests. Mode 4 only permits radio online after IPA. */
enum { TrialWait, TrialHealth, TrialCard, TrialMode, TrialOffline, TrialSet,
       TrialSettle, TrialMapping, TrialAid, TrialBind, TrialRestart, TrialEnd };
typedef struct {
    uint16_t transaction, error;
    uint8_t state, refused;
} SocratesMpssAction;

typedef struct {
    SocratesMpssAction online, bind;
    uint64_t deadline, online_since;
    uint16_t sample;
    uint8_t enabled, healthy, gate, seen, offline_count, settling, radio_only, online_tries;
    uint8_t aid_len, aid[32]; /* transient USIM application selector, never logged */
} SocratesMpssTrial;

typedef struct {
    SocratesMpssTrial trial;
    SocratesMpssQuery query[MpssQueries];
    /* Synchronous owner callback. Null payload invalidates a stale sample. */
    void (*radio_sample)(unsigned, const SocratesMpssQuery *, const uint8_t *, uint32_t);
    const uint32_t *session;
    uint32_t generation;
    uint16_t serial;
    uint8_t cards, card[2], registration, cs, ps, radio;
    SocratesMpssSim sim;
    uint8_t mode, restricted;
    uint32_t offline_reason; /* 0x10000 when the optional 16-bit TLV is absent */
} SocratesMpssStatus;

/* Attach once before the first HELLO. The owner serializes poll and receive. */
int socrates_mpss_status_attach(SocratesMpssStatus *, QcomQrtr *, const uint32_t *session);
void socrates_mpss_status_poll(SocratesMpssStatus *, QcomQrtr *, uint64_t now_ms);

#ifdef __cplusplus
}
#endif
#endif
