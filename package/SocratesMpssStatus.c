/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "SocratesMpssStatus.h"

/* UIM Get Card Status, NAS Get Serving System, DMS Get Operating Mode.
 * Read-only unless the owner explicitly selects the single-SIM trial. */
static const struct { uint16_t service, message, local; uint8_t tlv; } spec[MpssQueries] = {
    {0x0b, 0x2f, 0x4003, 0x10}, {0x03, 0x24, 0x4004, 0x01},
    {0x02, 0x2d, 0x4006, 0x01} /* 0x4005 is reserved for IPA */
};
enum { Unknown = 255, NoReason = 0x10000, TimeoutMs = 4000, IntervalMs = 10000, MaxAttempts = 8, TrialAttempts = 20 };
static const SocratesMpssSim empty_sim = {
    .card_error = {Unknown, Unknown}, .apps = {Unknown, Unknown}, .usim = {Unknown, Unknown},
    .primary = 0xffff, .secondary = 0xffff, .primary_type = Unknown, .primary_state = Unknown
};

static uint16_t word(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }

static void clear_aid(SocratesMpssTrial *a)
{
    a->aid_len = 0;
    for (unsigned j = 0; j < sizeof a->aid; ++j) a->aid[j] = 0;
}

static void clear_values(SocratesMpssStatus *s, unsigned i)
{
    if (i == MpssUim) {
        s->cards = s->card[0] = s->card[1] = Unknown;
        s->sim = empty_sim;
        clear_aid(&s->trial);
    } else if (i == MpssNas) {
        s->registration = s->cs = s->ps = s->radio = Unknown;
    } else {
        s->mode = s->restricted = Unknown;
        s->offline_reason = NoReason;
    }
}

/* Commit the slot-one selector only after checking the whole card array. */
static int cards(SocratesMpssStatus *s, const uint8_t *p, unsigned n)
{
    if (n < 9) return -1;
    unsigned count = p[8], at = 9, usims = 0, selector = 0;
    uint8_t states[2] = {Unknown, Unknown};
    SocratesMpssSim sim = empty_sim;
    sim.primary = word(p);
    sim.secondary = word(p + 4);
    for (unsigned slot = 0; slot < count; ++slot) {
        if (n - at < 6) return -1;
        unsigned apps = p[at + 5];
        if (slot < 2) {
            states[slot] = p[at];
            if (states[slot] == 2) sim.card_error[slot] = p[at + 4];
            sim.apps[slot] = (uint8_t)apps;
        }
        at += 6;
        for (unsigned a = 0; a < apps; ++a) {
            if (n - at < 14 || p[at + 6] > n - at - 14) return -1;
            if (slot < 2 && p[at] == 2 && sim.usim[slot] == Unknown)
                sim.usim[slot] = p[at + 1];
            if (!slot && p[at] == 2) {
                ++usims;
                selector = at + 6;
            }
            if (sim.primary == ((slot << 8) | a)) {
                sim.primary_type = p[at];
                sim.primary_state = p[at + 1];
            }
            at += 14 + p[at + 6];
        }
    }
    if (at != n) return -1;
    SocratesMpssTrial *a = &s->trial;
    // Re-arm only after a fresh, validated card snapshot. A locally refused
    // request never entered GLINK. Never replay a timeout or a modem response.
    if (a->enabled && a->gate != TrialRestart && a->bind.state == MpssBusy &&
        a->bind.refused < 3) a->bind.state = MpssNoService;
    if (a->enabled && a->radio_only != 1 && !a->bind.state && usims == 1 && sim.usim[0] == 1 &&
        sim.primary == 0xffff && sim.secondary == 0xffff && p[selector] <= sizeof a->aid) {
        a->aid_len = p[selector];
        for (unsigned j = 0; j < a->aid_len; ++j) a->aid[j] = p[selector + 1 + j];
    }
    s->sim = sim;
    s->cards = (uint8_t)count;
    s->card[0] = states[0];
    s->card[1] = states[1];
    return 0;
}

static uint8_t decode(SocratesMpssStatus *s, unsigned i, const QcomQmiMessage *m, uint16_t *error)
{
    const uint8_t *result = 0, *status = 0;
    uint32_t reason = NoReason;
    uint8_t restricted = Unknown;
    unsigned n = 0;
    for (unsigned at = 0; at < m->length;) {
        if (m->length - at < 3) return MpssInvalid;
        uint8_t type = m->tlvs[at];
        unsigned len = word(m->tlvs + at + 1);
        at += 3;
        if (len > m->length - at) return MpssInvalid;
        if (type == 2) {
            if (result || len != 4) return MpssInvalid;
            result = m->tlvs + at;
        } else if (i < MpssQueries && type == spec[i].tlv) {
            if (status) return MpssInvalid;
            status = m->tlvs + at;
            n = len;
        } else if (i == MpssDms && type == 0x10) {
            if (len != 2 || reason != NoReason) return MpssInvalid;
            reason = word(m->tlvs + at);
        } else if (i == MpssDms && type == 0x11) {
            if (len != 1 || restricted != Unknown || m->tlvs[at] > 1) return MpssInvalid;
            restricted = m->tlvs[at];
        }
        at += len;
    }
    if (!result) return MpssInvalid;
    *error = word(result + 2);
    if (word(result) == 1) return MpssQmiError;
    if (word(result) || *error) return MpssInvalid;
    if (i == MpssQueries) return MpssValid; /* SET acknowledgement only */
    if (!status) return MpssInvalid;
    if (i == MpssUim) return cards(s, status, n) ? MpssInvalid : MpssValid;
    if (i == MpssDms) {
        if (n != 1) return MpssInvalid;
        s->mode = status[0];
        s->restricted = restricted;
        if (s->mode == 3) s->offline_reason = reason;
        return MpssValid;
    }
    if (n < 5 || n != 5u + status[4]) return MpssInvalid;
    s->registration = status[0];
    s->cs = status[1];
    s->ps = status[2];
    s->radio = status[4] ? status[5] : Unknown;
    return MpssValid;
}

/* Prefer instance zero on the HELLO peer, fall back to its lowest instance. */
static int endpoint(const QcomQrtr *q, unsigned i)
{
    int best = -1;
    if (!q->hello_received) return best;
    for (unsigned k = 0; k < q->remote_count; ++k) {
        if (q->remote[k].service != spec[i].service || q->remote[k].node != q->remote_node ||
            !q->remote[k].port || q->remote[k].port >= QCOM_QRTR_PORT_CTRL) continue;
        if (best < 0 || q->remote[k].instance < q->remote[best].instance) best = (int)k;
    }
    return best;
}

static void receive(void *ctx, QcomQrtr *q, uint32_t local, uint32_t node,
                    uint32_t from, const uint8_t *data, uint32_t len)
{
    SocratesMpssStatus *s = ctx;
    unsigned i = 0;
    while (i < MpssQueries && local != spec[i].local) ++i;
    if (i == MpssQueries) return;
    SocratesMpssQuery *t = &s->query[i];
    QcomQmiMessage m;
    int index = endpoint(q, i);
    if (*s->session != s->generation || index < 0 ||
        node != t->node || from != t->port || q->remote[index].port != from ||
        q->remote[index].instance != t->instance || qcom_qmi_parse(data, len, &m) ||
        m.type != QCOM_QMI_RESPONSE) {
        ++t->ignored;
        return;
    }
    SocratesMpssAction *op = i == MpssDms ? &s->trial.online : &s->trial.bind;
    if (s->trial.enabled && op->state == MpssPending && m.transaction == op->transaction &&
        ((i == MpssDms && m.message == 0x2e) || (i == MpssUim && m.message == 0x38))) {
        op->state = m.length + QCOM_QMI_HEADER == len ?
            decode(s, MpssQueries, &m, &op->error) : MpssInvalid;
        return;
    }
    if (t->state != MpssPending || m.transaction != t->transaction || m.message != spec[i].message) {
        ++t->ignored;
        return;
    }
    ++t->replies;
    t->state = m.length + QCOM_QMI_HEADER == len ? decode(s, i, &m, &t->error) : MpssInvalid;
    if (s->radio_sample) s->radio_sample(i, t, data, len);
    t->next_ms += (i == MpssUim && s->sim.primary_state != 7) ? 1000 : (IntervalMs - TimeoutMs);
}

int socrates_mpss_status_attach(SocratesMpssStatus *s, QcomQrtr *q, const uint32_t *session)
{
    if (!session || q->local_count > QCOM_QRTR_MAX_LOCAL - MpssQueries) return -1;
    for (unsigned k = 0; k < q->local_count; ++k)
        for (unsigned i = 0; i < MpssQueries; ++i)
            if (q->local[k].port == spec[i].local) return -1;
    *s = (SocratesMpssStatus){.session = session, .generation = *session};
    for (unsigned i = 0; i < MpssQueries; ++i) {
        clear_values(s, i);
        if (qcom_qrtr_add_client(q, spec[i].local, receive, s)) return -1;
    }
    return 0;
}

static void request_once_mode(SocratesMpssStatus *s, QcomQrtr *q, unsigned i, uint64_t now, uint8_t dms_mode)
{
    SocratesMpssTrial *a = &s->trial;
    SocratesMpssAction *op = i == MpssDms ? &a->online : &a->bind;
    if (op->state) return;
    if (!++s->serial) ++s->serial;
    op->transaction = s->serial;
    uint8_t req[17 + sizeof a->aid] = {QCOM_QMI_REQUEST, (uint8_t)s->serial,
        (uint8_t)(s->serial >> 8), 0x2e,0,4,0, 1,1,0,dms_mode}; /* DMS SET_OPERATING_MODE */
    unsigned len = 11;
    if (i == MpssUim) {
        /* Primary GW activate. UIM request slots start at one, status indices at zero. */
        req[3] = 0x38; req[5] = 10 + a->aid_len;
        req[8] = 2; req[11] = 1;
        req[12] = 0x10; req[13] = 2 + a->aid_len;
        req[15] = 1; req[16] = a->aid_len;
        for (unsigned j = 0; j < a->aid_len; ++j) req[17 + j] = a->aid[j];
        len = 17 + a->aid_len;
    }
    const SocratesMpssQuery *t = &s->query[i];
    a->deadline = now + TimeoutMs;
    op->state = qcom_qrtr_send_data(q, spec[i].local, t->node, t->port, req, len) ?
        MpssBusy : MpssPending;
    if (op->state == MpssBusy) ++op->refused;
    if (i == MpssDms && op->state == MpssPending) ++a->online_tries;
}

static void request_once(SocratesMpssStatus *s, QcomQrtr *q, unsigned i, uint64_t now)
{
    request_once_mode(s, q, i, now, 0);
}

static int radio_card_ready(const SocratesMpssStatus *s)
{
    if (s->cards < 1 || s->cards > 2) return 0;
    int any_usim = 0;
    for (unsigned slot = 0; slot < s->cards; ++slot) {
        if (s->sim.usim[slot] == 2) return 0; /* PIN-locked USIM */
        if (s->card[slot] == 1 && (s->sim.usim[slot] == 1 || s->sim.usim[slot] == 7)) {
            any_usim = 1;
            continue;
        }
        if (s->card[slot] == 1 && !s->sim.apps[slot]) continue;
        if (!s->sim.apps[slot] && (s->card[slot] == 0 ||
            (s->card[slot] == 2 && s->sim.card_error[slot] == 3)))
            continue;
        return 0;
    }
    return any_usim;
}

/* Only act on fresh GETs from all three services. SET replies are never proof
 * of radio, provisioning or registration state. A new session disarms the trial. */
static uint8_t trial_sample(SocratesMpssStatus *s, QcomQrtr *q, uint64_t now)
{
    SocratesMpssTrial *a = &s->trial;
    if (!a->healthy || q->remote_overflow) {
        a->settling = a->offline_count = 0;
        return TrialHealth;
    }
    if (!s->mode) a->seen |= 1;
    if (s->sim.primary != 0xffff) a->seen |= 2;
    if (s->sim.primary_type == 2 && s->sim.primary_state == 7) a->seen |= 4;
    if (s->registration == 1) a->seen |= 8;
    const int cold_mode_ok = (a->radio_only == 2 && (s->mode == 1 || s->mode == 5));
    if (s->mode != 3 && !cold_mode_ok) a->offline_count = 0;
    if (s->mode) a->settling = 0;
    if (s->restricted == 1 || (s->offline_reason && s->offline_reason != NoReason) ||
        (s->mode != 0 && s->mode != 3 && !cold_mode_ok)) {
        a->settling = a->offline_count = 0;
        return TrialMode;
    }
    const int card_ok = a->radio_only
        ? radio_card_ready(s)
        : (s->card[0] == 1 && (s->cards == 1 || (s->cards == 2 && !s->sim.apps[1] &&
           (s->card[1] == 0 || (s->card[1] == 2 && s->sim.card_error[1] == 3)))) &&
           (s->sim.usim[0] == 1 || s->sim.usim[0] == 7));
    if (!card_ok) {
        a->settling = a->offline_count = 0;
        return TrialCard;
    }
    if (a->radio_only) {
        if (s->registration == 1 || (a->seen & 8)) return TrialMapping;
    } else if ((!a->bind.state && (s->sim.primary != 0xffff || s->sim.secondary != 0xffff || (a->seen & 2))) ||
               s->registration == 1 || (a->seen & 8)) {
        return TrialMapping;
    }
    if (s->query[MpssDms].sent >= TrialAttempts - 1) return TrialEnd;
    if (s->mode == 3 || cold_mode_ok) {
        if (a->seen & 1) return TrialMode;
        const unsigned max_tries = a->radio_only == 2 ? 6u : 3u;
        if (a->radio_only == 2 && (s->mode == 1 || s->mode == 3) && a->online.state == MpssValid &&
            a->online_tries < max_tries) {
            a->online.state = 0;
            a->online.error = 0;
            request_once_mode(s, q, MpssDms, now, 0u);
            return TrialSet;
        }
        if (a->radio_only && a->online.state == MpssQmiError &&
            a->online.error == 52 && a->online_tries < max_tries) {
            if (a->radio_only == 2 && !a->bind.state && a->aid_len) {
                request_once(s, q, MpssUim, now);
                return TrialBind;
            }
            a->online.state = 0;
            a->online.error = 0;
            a->offline_count = 1;
            return TrialOffline;
        }
        if (++a->offline_count < 2) return TrialOffline;
        const uint8_t target_mode = (a->radio_only == 2 && s->mode == 5) ? 1u : 0u;
        request_once_mode(s, q, MpssDms, now, target_mode);
        return TrialSet;
    }
    if (a->radio_only == 1) return TrialEnd;
    if (a->radio_only == 2 && s->sim.primary != 0xffff) return TrialEnd;
    if (!a->settling) {
        a->settling = 1;
        a->online_since = now;
    }
    if (now - a->online_since < 20000) return TrialSettle;
    if (a->bind.state) return TrialBind;
    if (!a->aid_len) return TrialAid;
    request_once(s, q, MpssUim, now);
    return TrialBind;
}

static void trial_poll(SocratesMpssStatus *s, QcomQrtr *q, uint64_t now)
{
    SocratesMpssTrial *a = &s->trial;
    if (a->gate == TrialRestart || now >= a->deadline) {
        uint8_t st = a->gate == TrialRestart ? MpssInvalid : MpssTimeout;
        if (a->online.state == MpssPending) a->online.state = st;
        if (a->bind.state == MpssPending) a->bind.state = st;
    }
    if (a->gate == TrialRestart) { clear_aid(a); return; }
    for (unsigned i = 0; i < MpssQueries; ++i) {
        const SocratesMpssQuery *t = &s->query[i];
        if (t->state != MpssValid || t->next_ms < now + IntervalMs - TimeoutMs) {
            if (t->state != MpssValid && t->state != MpssPending)
                a->settling = a->offline_count = 0;
            return;
        }
    }
    if (a->sample == s->query[MpssDms].transaction) return;
    if (a->online.state == MpssBusy && a->online.refused < 3)
        a->online.state = MpssNoService;
    a->sample = s->query[MpssDms].transaction;
    a->gate = trial_sample(s, q, now);
    clear_aid(a);
}

void socrates_mpss_status_poll(SocratesMpssStatus *s, QcomQrtr *q, uint64_t now)
{
    if (!s->session) return;
    for (unsigned i = 0; i < MpssQueries; ++i) {
        int k = endpoint(q, i);
        SocratesMpssQuery *t = &s->query[i];
        if (*s->session != s->generation || k < 0 || t->node != q->remote_node ||
            t->port != q->remote[k].port || t->instance != q->remote[k].instance) {
            if (s->trial.enabled && (t->port || *s->session != s->generation))
                s->trial.gate = TrialRestart;
            *t = (SocratesMpssQuery){0};
            if (s->radio_sample) s->radio_sample(i, t, 0, 0);
            clear_values(s, i);
            if (k < 0) continue;
            t->node = q->remote_node;
            t->port = q->remote[k].port;
            t->instance = q->remote[k].instance;
        }
        if (now < t->next_ms) continue;
        if (t->state == MpssPending) {
            t->state = MpssTimeout;
            ++t->timeouts;
            if (s->radio_sample) s->radio_sample(i, t, 0, 0);
            t->next_ms = now + IntervalMs - TimeoutMs;
            continue;
        }
        if (!s->radio_sample && t->sent + t->refused >= (s->trial.enabled ? TrialAttempts : MaxAttempts)) continue;
        clear_values(s, i);
        t->error = 0;
        if (!++s->serial) ++s->serial;
        t->transaction = s->serial;
        const uint8_t req[QCOM_QMI_HEADER] = {QCOM_QMI_REQUEST, (uint8_t)s->serial,
            (uint8_t)(s->serial >> 8), (uint8_t)spec[i].message, 0, 0, 0};
        if (qcom_qrtr_send_data(q, spec[i].local, t->node, t->port, req, sizeof req)) {
            ++t->refused;
            t->state = MpssBusy;
            if (s->radio_sample) s->radio_sample(i, t, 0, 0);
            t->next_ms = now + 1000;
        } else {
            ++t->sent;
            t->state = MpssPending;
            t->next_ms = now + TimeoutMs;
        }
    }
    if (s->trial.enabled) trial_poll(s, q, now);
    s->generation = *s->session;
}
