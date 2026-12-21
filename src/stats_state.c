#define _POSIX_C_SOURCE 200809L
#include "stats_state.h"

#include <ctype.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

const char *stats_interlock_str(StatsInterlockCode code) {
    switch (code) {
        case STATS_INTERLOCK_OK:              return "OK";
        case STATS_INTERLOCK_BAD_ECU:         return "BAD_ECU";
        case STATS_INTERLOCK_POLLING_OFF:     return "POLLING_DISABLED";
        case STATS_INTERLOCK_UNREADABLE:      return "INTERLOCK_UNREADABLE";
        case STATS_INTERLOCK_ENGINE_RUNNING:  return "ENGINE_RUNNING";
        case STATS_INTERLOCK_VEHICLE_MOVING:  return "VEHICLE_MOVING";
        case STATS_INTERLOCK_ECU_PROGRAMMING: return "ECU_PROGRAMMING";
        case STATS_INTERLOCK_NO_TOKEN:        return "NO_PENDING_TOKEN";
        case STATS_INTERLOCK_TOKEN_MISMATCH:  return "TOKEN_MISMATCH";
        case STATS_INTERLOCK_TOKEN_EXPIRED:   return "TOKEN_EXPIRED";
        default:                              return "UNKNOWN";
    }
}

void stats_state_init(StatsState *st) {
    int i;
    if (!st) return;
    memset(st, 0, sizeof(*st));
    st->polling_enabled = 1;
    st->active_page = STATS_PAGE_NONE;
    for (i = 0; i < STATS_ECU_COUNT; ++i) {
        const StatsEcuMeta *m = stats_ecu_meta(i);
        st->ecus[i].addr = m ? m->addr : 0u;
    }
    snprintf(st->dme_supplier, sizeof(st->dme_supplier), "--");
    snprintf(st->egs_supplier, sizeof(st->egs_supplier), "--");
    snprintf(st->egs_hw_id, sizeof(st->egs_hw_id), "--");
}

static void set_metric(StatsMetric *m, double v) {
    m->valid = 1;
    m->val = v;
    m->updated_ms = stats_mono_ms();
}

static void clear_metric(StatsMetric *m) {
    m->valid = 0;
    m->val = 0.0;
    m->updated_ms = 0;
}

static void update_latency(StatsState *st, unsigned ms) {
    if (ms == 0) ms = 1;
    if (st->avg_latency_ms == 0) {
        st->avg_latency_ms = ms;
    } else {
        st->avg_latency_ms = (st->avg_latency_ms * 3u + ms) / 4u;
    }
}

static int query_obd_pid(StatsState *st, const StatsTransport *tr,
                         uint8_t pid, int engine_running,
                         double *val_out, double *aux_out) {
    uint8_t req[2] = {0x01u, pid};
    uint8_t reply[64];
    uint8_t nrc = 0;
    unsigned ms = 0;
    int r;
    if (!tr || !tr->exchange) return 0;
    r = tr->exchange(tr->ctx, 0x12u, req, sizeof(req), 0,
                     reply, sizeof(reply), 1800u, &nrc, &ms);
    if (r > 2 && reply[0] == 0x41u && reply[1] == pid) {
        update_latency(st, ms);
        return stats_decode_obd_pid(pid, reply + 2, (size_t)(r - 2),
                                    engine_running, val_out, aux_out);
    }
    return 0;
}

static int query_bmw_did(StatsState *st, const StatsTransport *tr,
                         uint8_t ecu, uint16_t did, double *val_out) {
    uint8_t req[3] = {0x22u, (uint8_t)(did >> 8), (uint8_t)(did & 0xFFu)};
    uint8_t reply[64];
    uint8_t nrc = 0;
    unsigned ms = 0;
    int r;
    if (!tr || !tr->exchange) return 0;
    r = tr->exchange(tr->ctx, ecu, req, sizeof(req), 0,
                     reply, sizeof(reply), 1800u, &nrc, &ms);
    if (r > 3 && reply[0] == 0x62u &&
        reply[1] == req[1] && reply[2] == req[2]) {
        update_latency(st, ms);
        return stats_decode_bmw_did(ecu, did, reply + 3, (size_t)(r - 3), val_out);
    }
    return 0;
}

static void format_ascii_or_hex(const uint8_t *buf, size_t len, char *out, size_t cap) {
    size_t i;
    int printable = (len > 0);
    for (i = 0; i < len; ++i) {
        if (buf[i] < 0x20u || buf[i] > 0x7Eu) {
            printable = 0;
            break;
        }
    }
    if (printable) {
        size_t n = len < cap - 1u ? len : cap - 1u;
        memcpy(out, buf, n);
        out[n] = '\0';
        /* trim trailing spaces */
        while (n > 0 && out[n - 1u] == ' ') {
            out[--n] = '\0';
        }
        if (out[0] != '\0') return;
    }
    stats_format_hex(buf, len, out, cap);
}

static void load_static_ids(StatsState *st, const StatsTransport *tr) {
    uint8_t reply[64];
    uint8_t nrc = 0;
    unsigned ms = 0;
    int r;

    if (st->static_id_loaded || !tr || !tr->exchange) {
        return;
    }
    {
        uint8_t req[3] = {0x22u, 0xF1u, 0x8Au};
        r = tr->exchange(tr->ctx, 0x12u, req, sizeof(req), 0,
                         reply, sizeof(reply), 1800u, &nrc, &ms);
        if (r > 3 && reply[0] == 0x62u && reply[1] == 0xF1u && reply[2] == 0x8Au) {
            char tmp[24];
            format_ascii_or_hex(reply + 3, (size_t)(r - 3), tmp, sizeof(tmp));
            if (strcmp(tmp, "000008") == 0 || strcmp(tmp, "00 00 08") == 0) {
                snprintf(st->dme_supplier, sizeof(st->dme_supplier), "Bosch (000008)");
            } else {
                snprintf(st->dme_supplier, sizeof(st->dme_supplier), "%s", tmp);
            }
        }
    }
    {
        uint8_t req[3] = {0x22u, 0xF1u, 0x8Au};
        r = tr->exchange(tr->ctx, 0x18u, req, sizeof(req), 0,
                         reply, sizeof(reply), 1800u, &nrc, &ms);
        if (r > 3 && reply[0] == 0x62u && reply[1] == 0xF1u && reply[2] == 0x8Au) {
            char tmp[24];
            format_ascii_or_hex(reply + 3, (size_t)(r - 3), tmp, sizeof(tmp));
            if (strcmp(tmp, "000072") == 0 || strcmp(tmp, "00 00 72") == 0) {
                snprintf(st->egs_supplier, sizeof(st->egs_supplier), "Aisin 8AT (72)");
            } else {
                snprintf(st->egs_supplier, sizeof(st->egs_supplier), "%s", tmp);
            }
        }
    }
    {
        uint8_t req[3] = {0x22u, 0xF1u, 0x50u};
        r = tr->exchange(tr->ctx, 0x18u, req, sizeof(req), 0,
                         reply, sizeof(reply), 1800u, &nrc, &ms);
        if (r > 3 && reply[0] == 0x62u && reply[1] == 0xF1u && reply[2] == 0x50u) {
            stats_format_hex(reply + 3, (size_t)(r - 3), st->egs_hw_id, sizeof(st->egs_hw_id));
        }
    }
    st->static_id_loaded = 1;
}

int stats_poll_page1(StatsState *st, const StatsTransport *tr) {
    double v = 0.0;
    int ok_any = 0;
    int running = 0;
    int amb_fresh = 0, boost_fresh = 0;

    if (!st || !tr || !tr->exchange) return 0;

    /* 1. RPM & speed first so sentinel gating knows engine state */
    if (query_obd_pid(st, tr, 0x0Cu, 1, &v, NULL)) {
        set_metric(&st->rpm, v);
        running = (v > 50.0);
        ok_any++;
    } else {
        clear_metric(&st->rpm);
    }
    if (query_obd_pid(st, tr, 0x0Du, running, &v, NULL)) {
        set_metric(&st->speed_kmh, v);
        ok_any++;
    }

    /* 2. Boost (high-res BMW DID 4201 & 4205, fallback OBD 33 & 0B) */
    if (query_bmw_did(st, tr, 0x12u, 0x4201u, &v) ||
        query_obd_pid(st, tr, 0x33u, running, &v, NULL)) {
        set_metric(&st->amb_kpa, v);
        amb_fresh = 1;
        ok_any++;
    }
    if (query_bmw_did(st, tr, 0x12u, 0x4205u, &v) ||
        query_obd_pid(st, tr, 0x0Bu, running, &v, NULL)) {
        set_metric(&st->boost_abs_kpa, v);
        boost_fresh = 1;
        ok_any++;
    }
    if (amb_fresh && boost_fresh) {
        double rel = (st->boost_abs_kpa.val - st->amb_kpa.val) / 100.0;
        if (fabs(rel) < 0.005) rel = 0.0;
        set_metric(&st->boost_rel_bar, rel);
    } else {
        clear_metric(&st->boost_rel_bar);
    }

    /* 3. Primary left column: Oil Press, Fuel Rail, 12V Battery */
    if (query_bmw_did(st, tr, 0x12u, 0x586Fu, &v)) {
        set_metric(&st->oil_press_bar, v);
        ok_any++;
    }
    if (query_bmw_did(st, tr, 0x12u, 0x56D7u, &v) ||
        query_obd_pid(st, tr, 0x23u, running, &v, NULL)) {
        set_metric(&st->rail_press_bar, v);
        ok_any++;
    }
    if (query_obd_pid(st, tr, 0x42u, running, &v, NULL)) {
        set_metric(&st->battery_v, v);
        ok_any++;
    }

    /* 4. Right 2x4 grid: Oil Temp, AFR/Lambda, Coolant, Timing, IAT, STFT/LTFT, Cat, MAF/Load */
    if (query_obd_pid(st, tr, 0x5Cu, running, &v, NULL)) {
        set_metric(&st->oil_temp_c, v);
        ok_any++;
    }
    if (query_bmw_did(st, tr, 0x12u, 0x5889u, &v)) {
        set_metric(&st->lambda_actual, v);
        set_metric(&st->afr_actual, v * 14.7);
        ok_any++;
    } else {
        clear_metric(&st->lambda_actual);
        clear_metric(&st->afr_actual);
    }
    if (query_bmw_did(st, tr, 0x12u, 0x4300u, &v) ||
        query_obd_pid(st, tr, 0x05u, running, &v, NULL)) {
        set_metric(&st->coolant_c, v);
        ok_any++;
    }
    if (query_bmw_did(st, tr, 0x12u, 0x4A49u, &v) ||
        query_obd_pid(st, tr, 0x0Eu, running, &v, NULL)) {
        set_metric(&st->ign_timing_deg, v);
        ok_any++;
    } else {
        clear_metric(&st->ign_timing_deg);
    }
    if (query_bmw_did(st, tr, 0x12u, 0x580Fu, &v) ||
        query_obd_pid(st, tr, 0x0Fu, running, &v, NULL)) {
        set_metric(&st->iat_c, v);
        ok_any++;
    }
    if (query_obd_pid(st, tr, 0x06u, running, &v, NULL)) {
        set_metric(&st->stft_pct, v);
        ok_any++;
    }
    if (query_obd_pid(st, tr, 0x07u, running, &v, NULL)) {
        set_metric(&st->ltft_pct, v);
        ok_any++;
    } else {
        clear_metric(&st->ltft_pct);
    }
    if (query_obd_pid(st, tr, 0x3Cu, running, &v, NULL)) {
        set_metric(&st->cat_temp_c, v);
        ok_any++;
    }
    if (query_obd_pid(st, tr, 0x10u, running, &v, NULL)) {
        set_metric(&st->maf_gps, v);
        ok_any++;
    }
    if (query_obd_pid(st, tr, 0x04u, running, &v, NULL)) {
        set_metric(&st->load_pct, v);
        ok_any++;
    }
    if ((!st->fuel_ron.valid || stats_mono_ms() - st->fuel_ron.updated_ms > 60000u) &&
        query_bmw_did(st, tr, 0x12u, 0x5776u, &v)) {
        set_metric(&st->fuel_ron, v);
        ok_any++;
    }

    if (ok_any > 0 && tr->now_ms) {
        st->last_sample_ms = tr->now_ms(tr->ctx);
    }
    return ok_any > 0;
}

int stats_poll_page2(StatsState *st, const StatsTransport *tr) {
    double v = 0.0, aux = 0.0;
    int ok_any = 0;
    int running = 0;
    uint8_t req01[2] = {0x01u, 0x01u};
    uint8_t reply[64];
    uint8_t nrc = 0;
    unsigned ms = 0;
    int r;

    if (!st || !tr || !tr->exchange) return 0;

    /* Refresh RPM so top nav and sentinel masking remain accurate */
    if (query_obd_pid(st, tr, 0x0Cu, 1, &v, NULL)) {
        set_metric(&st->rpm, v);
        running = (v > 50.0);
        ok_any++;
    }
    if (query_obd_pid(st, tr, 0x0Du, running, &v, NULL)) {
        set_metric(&st->speed_kmh, v);
    }

    /* Readiness (01 01) */
    r = tr->exchange(tr->ctx, 0x12u, req01, sizeof(req01), 0,
                     reply, sizeof(reply), 1800u, &nrc, &ms);
    if (r >= 6 && reply[0] == 0x41u && reply[1] == 0x01u) {
        update_latency(st, ms);
        if (stats_decode_obd_readiness(reply + 2, (size_t)(r - 2),
                                       &st->mil_on, &st->obd_dtc_count,
                                       &st->readiness_supported,
                                       &st->readiness_ready)) {
            st->readiness_valid = 1;
            ok_any++;
        }
    }

    /* Extended fuel / O2 / throttle / torque */
    if (query_obd_pid(st, tr, 0x44u, running, &v, NULL)) set_metric(&st->cmd_lambda, v);
    else clear_metric(&st->cmd_lambda);

    if (query_obd_pid(st, tr, 0x34u, running, &v, &aux)) set_metric(&st->o2_front_ma, v);
    else clear_metric(&st->o2_front_ma);

    if (query_obd_pid(st, tr, 0x15u, running, &v, NULL)) set_metric(&st->o2_rear_v, v);
    else clear_metric(&st->o2_rear_v);

    if (query_obd_pid(st, tr, 0x9Du, running, &v, NULL)) {
        set_metric(&st->fuel_rate_gps, v);
        ok_any++;
    } else if (query_obd_pid(st, tr, 0x5Eu, running, &v, NULL)) {
        /* Fallback L/h -> approx g/s (gasoline ~740 g/L) */
        set_metric(&st->fuel_rate_gps, v * 740.0 / 3600.0);
        ok_any++;
    }

    if (query_obd_pid(st, tr, 0x9Eu, running, &v, NULL)) set_metric(&st->exh_flow_kgh, v);
    if (query_obd_pid(st, tr, 0x2Eu, running, &v, NULL)) set_metric(&st->evap_purge_pct, v);
    if (query_obd_pid(st, tr, 0x11u, running, &v, NULL)) set_metric(&st->tps_pct, v);
    if (query_obd_pid(st, tr, 0x49u, running, &v, NULL)) set_metric(&st->pedal_d_pct, v);
    if (query_obd_pid(st, tr, 0x4Au, running, &v, NULL)) set_metric(&st->pedal_e_pct, v);
    if (query_obd_pid(st, tr, 0x62u, running, &v, NULL)) set_metric(&st->actual_trq_pct, v);
    if (query_obd_pid(st, tr, 0x63u, running, &v, NULL)) set_metric(&st->ref_trq_nm, v);
    if (query_obd_pid(st, tr, 0x8Eu, running, &v, NULL)) set_metric(&st->fric_trq_pct, v);

    /* Archive counters */
    if (query_bmw_did(st, tr, 0x12u, 0x5776u, &v)) set_metric(&st->fuel_ron, v);
    if (query_obd_pid(st, tr, 0xA6u, running, &v, NULL)) set_metric(&st->ecu_odo_km, v);
    if (query_obd_pid(st, tr, 0x1Fu, running, &v, NULL)) set_metric(&st->run_time_s, v);
    if (query_obd_pid(st, tr, 0x31u, running, &v, NULL)) set_metric(&st->clr_dist_km, v);
    if (query_obd_pid(st, tr, 0x30u, running, &v, NULL)) set_metric(&st->clr_warmups, v);
    if (query_obd_pid(st, tr, 0x21u, running, &v, NULL)) set_metric(&st->mil_dist_km, v);

    load_static_ids(st, tr);

    if (ok_any > 0 && tr->now_ms) {
        st->last_sample_ms = tr->now_ms(tr->ctx);
    }
    return ok_any > 0;
}

int stats_scan_single_ecu(StatsState *st, const StatsTransport *tr, uint8_t ecu_addr) {
    int idx = stats_ecu_index_by_addr(ecu_addr);
    const StatsEcuMeta *meta;
    StatsEcuState *es;
    uint8_t req_sess[3] = {0x22u, 0xF1u, 0x86u};
    uint8_t req_dtc[3]  = {0x19u, 0x02u, 0xAFu};
    uint8_t reply[2048];
    uint8_t nrc = 0;
    unsigned ms1 = 0, ms2 = 0;
    int r1, r2;

    if (!st || !tr || !tr->exchange || idx < 0) return 0;
    meta = stats_ecu_meta(idx);
    es = &st->ecus[idx];
    es->addr = ecu_addr;
    es->online = 0;
    es->session = 0;
    es->scan_err = 0;
    es->scan_nrc = 0;

    r1 = tr->exchange(tr->ctx, ecu_addr, req_sess, sizeof(req_sess), 0,
                      reply, sizeof(reply), 2200u, &nrc, &ms1);
    if (r1 > 3 && reply[0] == 0x62u && reply[1] == 0xF1u && reply[2] == 0x86u) {
        es->online = 1;
        es->session = reply[3];
    } else if (r1 == STATS_ERR_NRC) {
        es->online = 1;
    }

    r2 = tr->exchange(tr->ctx, ecu_addr, req_dtc, sizeof(req_dtc), 0,
                      reply, sizeof(reply), meta->dtc_timeout_ms, &nrc, &ms2);
    es->resp_ms = ms2 ? ms2 : ms1;
    if (r2 > 0) {
        uint8_t avail = 0;
        size_t total = 0, active = 0;
        int stored = stats_parse_dtc_list(reply, (size_t)r2, &avail, &total, &active,
                                          es->dtcs, STATS_MAX_DTCS_PER_ECU);
        if (stored >= 0) {
            es->online = 1;
            es->avail_mask = avail;
            es->total_dtcs = total;
            es->active_dtcs = active;
            es->stored_dtcs = (size_t)stored;
            es->scan_err = 0;
            return 1;
        }
        es->scan_err = STATS_ERR_LINK;
        return 0;
    } else if (r2 == STATS_ERR_NRC) {
        es->online = 1;
        es->scan_err = STATS_ERR_NRC;
        es->scan_nrc = nrc;
        return 0;
    } else {
        es->scan_err = r2;
        return 0;
    }
}

int stats_scan_all_ecus(StatsState *st, const StatsTransport *tr) {
    uint64_t t0;
    int i;
    int ok_count = 0;

    if (!st || !tr || !tr->exchange) return 0;
    st->scan_in_progress = 1;
    t0 = tr->now_ms ? tr->now_ms(tr->ctx) : stats_mono_ms();

    for (i = 0; i < STATS_ECU_COUNT; ++i) {
        const StatsEcuMeta *m = stats_ecu_meta(i);
        if (stats_scan_single_ecu(st, tr, m->addr)) {
            ok_count++;
        }
    }

    {
        uint64_t t1 = tr->now_ms ? tr->now_ms(tr->ctx) : stats_mono_ms();
        st->last_scan_total_ms = (unsigned)(t1 >= t0 ? (t1 - t0) : 0u);
        st->last_scan_at_ms = t1;
    }
    st->scan_done = 1;
    st->scan_in_progress = 0;
    return ok_count;
}

static StatsInterlockCode verify_live_safety_interlocks(StatsState *st,
                                                        const StatsTransport *tr,
                                                        uint8_t ecu_addr,
                                                        int check_ecu_session) {
    double rpm = 0.0;
    double spd = 0.0;
    uint8_t req_sess[3] = {0x22u, 0xF1u, 0x86u};
    uint8_t reply[64];
    uint8_t nrc = 0;
    unsigned ms = 0;
    int r;

    if (!st || !tr || !tr->exchange) {
        return STATS_INTERLOCK_UNREADABLE;
    }
    if (stats_ecu_index_by_addr(ecu_addr) < 0) {
        return STATS_INTERLOCK_BAD_ECU;
    }
    if (!st->polling_enabled) {
        return STATS_INTERLOCK_POLLING_OFF;
    }

    /* Live-read DME 01 0C (RPM) and 01 0D (Speed): NEVER trust stale cache */
    if (!query_obd_pid(st, tr, 0x0Cu, 1, &rpm, NULL)) {
        return STATS_INTERLOCK_UNREADABLE;
    }
    set_metric(&st->rpm, rpm);
    if (rpm > 0.5) {
        return STATS_INTERLOCK_ENGINE_RUNNING;
    }

    if (!query_obd_pid(st, tr, 0x0Du, 0, &spd, NULL)) {
        return STATS_INTERLOCK_UNREADABLE;
    }
    set_metric(&st->speed_kmh, spd);
    if (spd > 0.5) {
        return STATS_INTERLOCK_VEHICLE_MOVING;
    }

    if (check_ecu_session) {
        r = tr->exchange(tr->ctx, ecu_addr, req_sess, sizeof(req_sess), 0,
                         reply, sizeof(reply), 2200u, &nrc, &ms);
        if (r > 3 && reply[0] == 0x62u && reply[1] == 0xF1u && reply[2] == 0x86u) {
            int idx = stats_ecu_index_by_addr(ecu_addr);
            st->ecus[idx].online = 1;
            st->ecus[idx].session = reply[3];
            if (reply[3] == 0x02u) {
                return STATS_INTERLOCK_ECU_PROGRAMMING;
            }
        } else if (r != STATS_ERR_NRC) {
            return STATS_INTERLOCK_UNREADABLE;
        }
    }

    return STATS_INTERLOCK_OK;
}

StatsInterlockCode stats_clear_prepare(StatsState *st, const StatsTransport *tr,
                                       uint8_t ecu_addr,
                                       char *token_out, size_t token_cap) {
    StatsInterlockCode chk;
    uint64_t now;
    uint32_t mix;

    if (token_out && token_cap > 0) token_out[0] = '\0';
    if (!st) return STATS_INTERLOCK_UNREADABLE;

    /* Any new prepare invalidates previous pending token */
    memset(&st->clear_pending, 0, sizeof(st->clear_pending));

    chk = verify_live_safety_interlocks(st, tr, ecu_addr, 1);
    if (chk != STATS_INTERLOCK_OK) {
        return chk;
    }

    now = tr->now_ms ? tr->now_ms(tr->ctx) : stats_mono_ms();
    st->token_seq++;
    mix = (uint32_t)((now * 2654435761u) ^ ((uint32_t)ecu_addr << 16) ^ (st->token_seq * 0x9E3779B9u));
    mix &= 0xFFFFFFu;
    if (mix == 0) mix = 0xA55A01u;

    st->clear_pending.active = 1;
    st->clear_pending.ecu_addr = ecu_addr;
    st->clear_pending.issued_ms = now;
    snprintf(st->clear_pending.token, sizeof(st->clear_pending.token), "%06X", mix);

    if (token_out && token_cap > 0) {
        snprintf(token_out, token_cap, "%s", st->clear_pending.token);
    }
    return STATS_INTERLOCK_OK;
}

static int send_clear_once(const StatsTransport *tr, uint8_t ecu_addr,
                           uint8_t *nrc_out, unsigned *elapsed_out) {
    static const uint8_t req_clr[4] = {0x14u, 0xFFu, 0xFFu, 0xFFu};
    uint8_t reply[64];
    uint8_t nrc = 0;
    unsigned attempt;
    unsigned total_ms = 0;

    for (attempt = 0; attempt <= STATS_CLEAR_BUSY_RETRIES; ++attempt) {
        unsigned ms = 0;
        int r = tr->exchange(tr->ctx, ecu_addr, req_clr, sizeof(req_clr), 1,
                             reply, sizeof(reply), 4000u, &nrc, &ms);
        total_ms += ms;
        if (r >= 1 && reply[0] == 0x54u) {
            if (nrc_out) *nrc_out = 0;
            if (elapsed_out) *elapsed_out = total_ms;
            return 1;
        }
        /* Retry ONLY on NRC 0x21 (busyRepeatRequest). NEVER blindly retry on timeout! */
        if ((r == STATS_ERR_BUSY || (r == STATS_ERR_NRC && nrc == 0x21u)) &&
            attempt < STATS_CLEAR_BUSY_RETRIES) {
            if (tr->sleep_ms) {
                tr->sleep_ms(tr->ctx, STATS_CLEAR_BUSY_BACKOFF_MS);
            }
            continue;
        }
        if (nrc_out) *nrc_out = nrc;
        if (elapsed_out) *elapsed_out = total_ms;
        return r;
    }
    if (nrc_out) *nrc_out = 0x21u;
    if (elapsed_out) *elapsed_out = total_ms;
    return STATS_ERR_BUSY;
}

StatsInterlockCode stats_clear_confirm(StatsState *st, const StatsTransport *tr,
                                       uint8_t ecu_addr, const char *token) {
    uint64_t now;
    uint64_t t0;
    StatsInterlockCode chk;
    int idx;
    const StatsEcuMeta *meta;
    size_t before_dtcs;
    int r;
    uint8_t nrc = 0;
    unsigned ms = 0;
    int used_ext = 0;
    int restored_def = 0;
    StatsClearReceipt rec;

    if (!st || !tr || !tr->exchange) {
        return STATS_INTERLOCK_UNREADABLE;
    }
    if (stats_ecu_index_by_addr(ecu_addr) < 0) {
        return STATS_INTERLOCK_BAD_ECU;
    }
    if (!st->clear_pending.active) {
        return STATS_INTERLOCK_NO_TOKEN;
    }

    now = tr->now_ms ? tr->now_ms(tr->ctx) : stats_mono_ms();
    if (now < st->clear_pending.issued_ms ||
        (now - st->clear_pending.issued_ms) > STATS_CLEAR_TOKEN_TTL_MS) {
        memset(&st->clear_pending, 0, sizeof(st->clear_pending));
        return STATS_INTERLOCK_TOKEN_EXPIRED;
    }
    if (st->clear_pending.ecu_addr != ecu_addr ||
        !token || strcmp(st->clear_pending.token, token) != 0) {
        /* Consume token on mismatch to prevent brute-force/replay */
        memset(&st->clear_pending, 0, sizeof(st->clear_pending));
        return STATS_INTERLOCK_TOKEN_MISMATCH;
    }

    /* Single-use token: consume immediately before bus traffic */
    memset(&st->clear_pending, 0, sizeof(st->clear_pending));

    /* Re-verify live RPM==0 & Speed==0 right before sending 0x14 */
    chk = verify_live_safety_interlocks(st, tr, ecu_addr, 1);
    if (chk != STATS_INTERLOCK_OK) {
        return chk;
    }

    idx = stats_ecu_index_by_addr(ecu_addr);
    meta = stats_ecu_meta(idx);
    before_dtcs = st->ecus[idx].total_dtcs;
    t0 = tr->now_ms ? tr->now_ms(tr->ctx) : stats_mono_ms();

    memset(&rec, 0, sizeof(rec));
    rec.has_record = 1;
    rec.ecu_addr = ecu_addr;
    rec.dtcs_before = before_dtcs;

    r = send_clear_once(tr, ecu_addr, &nrc, &ms);

    /* BMW UDS fallback: if NRC 0x22 (conditionsNotCorrect) or 0x7E (subFuncNotSupportedInActiveSession),
     * enter Extended Diagnostic Session (10 03), retry 14 FF FF FF once, and ALWAYS restore 10 01.
     */
    if (r == STATS_ERR_NRC && (nrc == 0x22u || nrc == 0x7Eu)) {
        static const uint8_t req_ext[2] = {0x10u, 0x03u};
        static const uint8_t req_def[2] = {0x10u, 0x01u};
        uint8_t srep[32];
        uint8_t snrc = 0;
        unsigned sms = 0;
        int sr = tr->exchange(tr->ctx, ecu_addr, req_ext, sizeof(req_ext), 1,
                              srep, sizeof(srep), 2000u, &snrc, &sms);
        if (sr >= 2 && srep[0] == 0x50u && srep[1] == 0x03u) {
            used_ext = 1;
            r = send_clear_once(tr, ecu_addr, &nrc, &ms);
            /* Mandatory finally: restore Default Session (10 01) regardless of outcome */
            {
                int dr = tr->exchange(tr->ctx, ecu_addr, req_def, sizeof(req_def), 1,
                                      srep, sizeof(srep), 2000u, &snrc, &sms);
                restored_def = (dr >= 2 && srep[0] == 0x50u && srep[1] == 0x01u) ? 1 : 0;
            }
        }
    }

    rec.used_ext_session = used_ext;
    rec.restored_default = restored_def;

    if (r == 1) {
        rec.success = 1;
        rec.err_code = 0;
        if (tr->sleep_ms) {
            tr->sleep_ms(tr->ctx, STATS_CLEAR_POST_WAIT_MS);
        }
        /* Mandatory post-clear verification read (19 02 AF) */
        stats_scan_single_ecu(st, tr, ecu_addr);
        rec.dtcs_after = st->ecus[idx].total_dtcs;
        snprintf(rec.summary, sizeof(rec.summary),
                 "%s(0x%02X) clear OK: %zu->%zu codes%s",
                 meta->short_name, ecu_addr,
                 rec.dtcs_before, rec.dtcs_after,
                 used_ext ? " (10 03->10 01)" : "");
    } else {
        rec.success = 0;
        rec.err_code = r;
        rec.nrc = nrc;
        rec.dtcs_after = st->ecus[idx].total_dtcs;
        if (r == STATS_ERR_NRC) {
            snprintf(rec.summary, sizeof(rec.summary),
                     "%s(0x%02X) clear denied NRC=0x%02X",
                     meta->short_name, ecu_addr, nrc);
        } else if (r == STATS_ERR_TIMEOUT) {
            snprintf(rec.summary, sizeof(rec.summary),
                     "%s(0x%02X) clear timed out (not retried)",
                     meta->short_name, ecu_addr);
        } else {
            snprintf(rec.summary, sizeof(rec.summary),
                     "%s(0x%02X) clear failed err=%d",
                     meta->short_name, ecu_addr, r);
        }
    }

    {
        uint64_t t1 = tr->now_ms ? tr->now_ms(tr->ctx) : stats_mono_ms();
        rec.elapsed_ms = (unsigned)(t1 >= t0 ? (t1 - t0) : 0u);
    }
    st->last_clear = rec;
    return STATS_INTERLOCK_OK;
}

void stats_state_load_mock(StatsState *st, const char *scene, uint64_t now_ms) {
    int is_boost = (scene && strcmp(scene, "boost") == 0);
    int is_off   = (scene && strcmp(scene, "ign_off") == 0);

    stats_state_init(st);
    st->mock_mode = 1;
    st->most_connected = 1;
    st->last_sample_ms = now_ms;
    st->last_scan_at_ms = now_ms;
    st->last_scan_total_ms = 4410u;
    st->scan_done = 1;
    st->static_id_loaded = 1;
    snprintf(st->dme_supplier, sizeof(st->dme_supplier), "Bosch (000008)");
    snprintf(st->egs_supplier, sizeof(st->egs_supplier), "Aisin 8AT (72)");
    snprintf(st->egs_hw_id, sizeof(st->egs_hw_id), "0F 23 A0");

    /* 6 ECUs from real car log 46/47 */
    st->ecus[0].online = 1; st->ecus[0].session = 0x01; st->ecus[0].resp_ms = 234;
    st->ecus[0].avail_mask = 0xFF; st->ecus[0].total_dtcs = 0; st->ecus[0].active_dtcs = 0; st->ecus[0].stored_dtcs = 0;

    st->ecus[1].online = 1; st->ecus[1].session = 0x01; st->ecus[1].resp_ms = 49;
    st->ecus[1].avail_mask = 0xFF; st->ecus[1].total_dtcs = 1; st->ecus[1].active_dtcs = 1; st->ecus[1].stored_dtcs = 1;
    st->ecus[1].dtcs[0].code = 0xCF3A51u; st->ecus[1].dtcs[0].status = 0x2Fu;

    st->ecus[2].online = 1; st->ecus[2].session = 0x01; st->ecus[2].resp_ms = 3475;
    st->ecus[2].avail_mask = 0x4F; st->ecus[2].total_dtcs = 1; st->ecus[2].active_dtcs = 0; st->ecus[2].stored_dtcs = 1;
    st->ecus[2].dtcs[0].code = 0x480ACFu; st->ecus[2].dtcs[0].status = 0x20u;

    st->ecus[3].online = 1; st->ecus[3].session = 0x01; st->ecus[3].resp_ms = 448;
    st->ecus[3].avail_mask = 0x4F; st->ecus[3].total_dtcs = 6; st->ecus[3].active_dtcs = 0; st->ecus[3].stored_dtcs = 6;
    st->ecus[3].dtcs[0].code = 0x804033u; st->ecus[3].dtcs[0].status = 0x0Cu;
    st->ecus[3].dtcs[1].code = 0x804080u; st->ecus[3].dtcs[1].status = 0x0Cu;
    st->ecus[3].dtcs[2].code = 0x8040B9u; st->ecus[3].dtcs[2].status = 0x0Cu;
    st->ecus[3].dtcs[3].code = 0x8040BBu; st->ecus[3].dtcs[3].status = 0x0Cu;
    st->ecus[3].dtcs[4].code = 0x8040BDu; st->ecus[3].dtcs[4].status = 0x4Cu;
    st->ecus[3].dtcs[5].code = 0x80434Au; st->ecus[3].dtcs[5].status = 0x4Cu;

    st->ecus[4].online = 1; st->ecus[4].session = 0x01; st->ecus[4].resp_ms = 91;
    st->ecus[4].avail_mask = 0x4D; st->ecus[4].total_dtcs = 1; st->ecus[4].active_dtcs = 0; st->ecus[4].stored_dtcs = 1;
    st->ecus[4].dtcs[0].code = 0xE114BCu; st->ecus[4].dtcs[0].status = 0x08u;

    st->ecus[5].online = 1; st->ecus[5].session = 0x01; st->ecus[5].resp_ms = 111;
    st->ecus[5].avail_mask = 0xFF; st->ecus[5].total_dtcs = 7; st->ecus[5].active_dtcs = 1; st->ecus[5].stored_dtcs = 7;
    st->ecus[5].dtcs[0].code = 0xB7F8E5u; st->ecus[5].dtcs[0].status = 0x2Fu;
    st->ecus[5].dtcs[1].code = 0xB7F85Au; st->ecus[5].dtcs[1].status = 0x28u;
    st->ecus[5].dtcs[2].code = 0xB7F89Cu; st->ecus[5].dtcs[2].status = 0x20u;
    st->ecus[5].dtcs[3].code = 0xB7F8CDu; st->ecus[5].dtcs[3].status = 0x28u;
    st->ecus[5].dtcs[4].code = 0xE1C440u; st->ecus[5].dtcs[4].status = 0x28u;
    st->ecus[5].dtcs[5].code = 0xE1C448u; st->ecus[5].dtcs[5].status = 0x78u;
    st->ecus[5].dtcs[6].code = 0xE1C603u; st->ecus[5].dtcs[6].status = 0x28u;

    st->readiness_valid = 1;
    st->mil_on = 0;
    st->obd_dtc_count = 0;
    st->readiness_supported = 0xFFu;
    st->readiness_ready = 0xFFu;
    set_metric(&st->fuel_ron, 98.0);
    set_metric(&st->ref_trq_nm, 320.0);
    set_metric(&st->ecu_odo_km, is_boost ? 48625.0 : 48620.0);
    set_metric(&st->clr_dist_km, is_boost ? 6417.0 : 6412.0);
    set_metric(&st->clr_warmups, 184.0);
    set_metric(&st->mil_dist_km, 0.0);

    if (is_off) {
        st->avg_latency_ms = 51;
        set_metric(&st->rpm, 0.0);
        set_metric(&st->speed_kmh, 0.0);
        set_metric(&st->amb_kpa, 100.9);
        set_metric(&st->boost_abs_kpa, 100.9);
        set_metric(&st->boost_rel_bar, 0.00);
        set_metric(&st->oil_press_bar, 1.02);
        set_metric(&st->rail_press_bar, 101.7);
        set_metric(&st->battery_v, 12.50);
        set_metric(&st->oil_temp_c, 63.0);
        set_metric(&st->coolant_c, 75.6);
        set_metric(&st->iat_c, 52.5);
        set_metric(&st->cat_temp_c, 131.0);
        clear_metric(&st->lambda_actual);
        clear_metric(&st->afr_actual);
        clear_metric(&st->ign_timing_deg);
        set_metric(&st->stft_pct, 0.0);
        clear_metric(&st->ltft_pct);
        set_metric(&st->maf_gps, 0.0);
        set_metric(&st->load_pct, 0.0);
        clear_metric(&st->cmd_lambda);
        clear_metric(&st->o2_front_ma);
        clear_metric(&st->o2_rear_v);
        set_metric(&st->fuel_rate_gps, 0.0);
        set_metric(&st->exh_flow_kgh, 0.0);
        set_metric(&st->evap_purge_pct, 0.0);
        set_metric(&st->tps_pct, 27.5);
        set_metric(&st->pedal_d_pct, 0.0);
        set_metric(&st->pedal_e_pct, 0.0);
        set_metric(&st->actual_trq_pct, 0.0);
        set_metric(&st->fric_trq_pct, 0.0);
        set_metric(&st->run_time_s, 0.0);
    } else if (is_boost) {
        st->avg_latency_ms = 58;
        set_metric(&st->rpm, 3420.0);
        set_metric(&st->speed_kmh, 86.0);
        set_metric(&st->amb_kpa, 101.0);
        set_metric(&st->boost_abs_kpa, 219.0);
        set_metric(&st->boost_rel_bar, 1.18);
        set_metric(&st->oil_press_bar, 4.25);
        set_metric(&st->rail_press_bar, 196.4);
        set_metric(&st->battery_v, 14.32);
        set_metric(&st->oil_temp_c, 108.0);
        set_metric(&st->coolant_c, 96.5);
        set_metric(&st->iat_c, 44.5);
        set_metric(&st->cat_temp_c, 685.0);
        set_metric(&st->lambda_actual, 0.874);
        set_metric(&st->afr_actual, 12.85);
        set_metric(&st->ign_timing_deg, 14.5);
        set_metric(&st->stft_pct, 2.3);
        set_metric(&st->ltft_pct, 4.7);
        set_metric(&st->maf_gps, 108.4);
        set_metric(&st->load_pct, 86.0);
        set_metric(&st->cmd_lambda, 0.870);
        set_metric(&st->o2_front_ma, -0.42);
        set_metric(&st->o2_rear_v, 0.78);
        set_metric(&st->fuel_rate_gps, 8.42);
        set_metric(&st->exh_flow_kgh, 418.0);
        set_metric(&st->evap_purge_pct, 0.0);
        set_metric(&st->tps_pct, 84.5);
        set_metric(&st->pedal_d_pct, 78.0);
        set_metric(&st->pedal_e_pct, 39.0);
        set_metric(&st->actual_trq_pct, 84.0);
        set_metric(&st->fric_trq_pct, 12.0);
        set_metric(&st->run_time_s, 1328.0);
    } else {
        st->avg_latency_ms = 56;
        set_metric(&st->rpm, 798.0);
        set_metric(&st->speed_kmh, 0.0);
        set_metric(&st->amb_kpa, 101.0);
        set_metric(&st->boost_abs_kpa, 101.4);
        set_metric(&st->boost_rel_bar, 0.00);
        set_metric(&st->oil_press_bar, 2.63);
        set_metric(&st->rail_press_bar, 137.8);
        set_metric(&st->battery_v, 14.18);
        set_metric(&st->oil_temp_c, 100.0);
        set_metric(&st->coolant_c, 94.2);
        set_metric(&st->iat_c, 60.0);
        set_metric(&st->cat_temp_c, 402.0);
        set_metric(&st->lambda_actual, 1.000);
        set_metric(&st->afr_actual, 14.70);
        set_metric(&st->ign_timing_deg, 8.4);
        set_metric(&st->stft_pct, -1.6);
        set_metric(&st->ltft_pct, 7.0);
        set_metric(&st->maf_gps, 2.52);
        set_metric(&st->load_pct, 21.0);
        set_metric(&st->cmd_lambda, 1.000);
        set_metric(&st->o2_front_ma, 0.01);
        set_metric(&st->o2_rear_v, 0.68);
        set_metric(&st->fuel_rate_gps, 0.18);
        set_metric(&st->exh_flow_kgh, 9.4);
        set_metric(&st->evap_purge_pct, 12.5);
        set_metric(&st->tps_pct, 14.1);
        set_metric(&st->pedal_d_pct, 0.0);
        set_metric(&st->pedal_e_pct, 0.0);
        set_metric(&st->actual_trq_pct, 14.0);
        set_metric(&st->fric_trq_pct, 9.0);
        set_metric(&st->run_time_s, 866.0);
    }
}

static int append_fmt(char *out, size_t cap, size_t *pos, const char *fmt, ...) {
    va_list ap;
    int n;
    if (*pos >= cap) return 0;
    va_start(ap, fmt);
    n = vsnprintf(out + *pos, cap - *pos, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= cap - *pos) {
        return 0;
    }
    *pos += (size_t)n;
    return 1;
}

static int append_metric(char *out, size_t cap, size_t *pos,
                         const char *key, const StatsMetric *m, int prec) {
    if (!m->valid) {
        return append_fmt(out, cap, pos, "%s=NA\n", key);
    }
    {
        double v = m->val;
        double eps = 0.5;
        int p;
        for (p = 0; p < prec; ++p) eps *= 0.1;
        if (v < 0.0 && -v < eps) v = 0.0;
        return append_fmt(out, cap, pos, "%s=%.*f\n", key, prec, v);
    }
}

size_t stats_serialize_snapshot(const StatsState *st, uint64_t now_ms,
                                char *out, size_t out_cap) {
    size_t pos = 0;
    int i;
    int can_clear;
    size_t j;
    unsigned online_ecus = 0, total_dtcs = 0, active_dtcs = 0;

    if (!st || !out || out_cap < 64u) return 0;

    for (i = 0; i < STATS_ECU_COUNT; ++i) {
        if (st->ecus[i].online) online_ecus++;
        total_dtcs += (unsigned)st->ecus[i].total_dtcs;
        active_dtcs += (unsigned)st->ecus[i].active_dtcs;
    }
    can_clear = (st->polling_enabled &&
                 st->rpm.valid && st->rpm.val <= 0.5 &&
                 st->speed_kmh.valid && st->speed_kmh.val <= 0.5) ? 1 : 0;

    if (!append_fmt(out, out_cap, &pos,
            "OK SNAPSHOT\n"
            "POLLING=%d\n"
            "PAGE=%d\n"
            "MOST_CONNECTED=%d\n"
            "MOCK=%d\n"
            "LATENCY_MS=%u\n"
            "SAMPLE_AGE_MS=%llu\n"
            "CAN_CLEAR=%d\n",
            st->polling_enabled,
            st->active_page,
            st->most_connected,
            st->mock_mode,
            st->avg_latency_ms,
            (unsigned long long)(st->last_sample_ms && now_ms >= st->last_sample_ms ? (now_ms - st->last_sample_ms) : 0u),
            can_clear)) return 0;

    if (!append_metric(out, out_cap, &pos, "RPM", &st->rpm, 0)) return 0;
    if (!append_metric(out, out_cap, &pos, "SPEED_KMH", &st->speed_kmh, 0)) return 0;
    if (!append_metric(out, out_cap, &pos, "AMB_KPA", &st->amb_kpa, 2)) return 0;
    if (!append_metric(out, out_cap, &pos, "BOOST_ABS_KPA", &st->boost_abs_kpa, 2)) return 0;
    if (!append_metric(out, out_cap, &pos, "BOOST_REL_BAR", &st->boost_rel_bar, 2)) return 0;
    if (!append_metric(out, out_cap, &pos, "OIL_PRESS_BAR", &st->oil_press_bar, 2)) return 0;
    if (!append_metric(out, out_cap, &pos, "RAIL_PRESS_BAR", &st->rail_press_bar, 1)) return 0;
    if (!append_metric(out, out_cap, &pos, "BATTERY_V", &st->battery_v, 2)) return 0;
    if (!append_metric(out, out_cap, &pos, "OIL_TEMP_C", &st->oil_temp_c, 0)) return 0;
    if (!append_metric(out, out_cap, &pos, "COOLANT_C", &st->coolant_c, 1)) return 0;
    if (!append_metric(out, out_cap, &pos, "IAT_C", &st->iat_c, 1)) return 0;
    if (!append_metric(out, out_cap, &pos, "CAT_TEMP_C", &st->cat_temp_c, 0)) return 0;
    if (!append_metric(out, out_cap, &pos, "LAMBDA_ACT", &st->lambda_actual, 3)) return 0;
    if (!append_metric(out, out_cap, &pos, "AFR_ACT", &st->afr_actual, 2)) return 0;
    if (!append_metric(out, out_cap, &pos, "IGN_TIMING_DEG", &st->ign_timing_deg, 1)) return 0;
    if (!append_metric(out, out_cap, &pos, "STFT_PCT", &st->stft_pct, 1)) return 0;
    if (!append_metric(out, out_cap, &pos, "LTFT_PCT", &st->ltft_pct, 1)) return 0;
    if (!append_metric(out, out_cap, &pos, "MAF_GPS", &st->maf_gps, 2)) return 0;
    if (!append_metric(out, out_cap, &pos, "LOAD_PCT", &st->load_pct, 0)) return 0;
    if (!append_metric(out, out_cap, &pos, "FUEL_RON", &st->fuel_ron, 1)) return 0;

    if (!append_metric(out, out_cap, &pos, "CMD_LAMBDA", &st->cmd_lambda, 3)) return 0;
    if (!append_metric(out, out_cap, &pos, "O2_FRONT_MA", &st->o2_front_ma, 2)) return 0;
    if (!append_metric(out, out_cap, &pos, "O2_REAR_V", &st->o2_rear_v, 2)) return 0;
    if (!append_metric(out, out_cap, &pos, "FUEL_RATE_GPS", &st->fuel_rate_gps, 2)) return 0;
    if (!append_metric(out, out_cap, &pos, "EXH_FLOW_KGH", &st->exh_flow_kgh, 1)) return 0;
    if (!append_metric(out, out_cap, &pos, "EVAP_PURGE_PCT", &st->evap_purge_pct, 1)) return 0;
    if (!append_metric(out, out_cap, &pos, "TPS_PCT", &st->tps_pct, 1)) return 0;
    if (!append_metric(out, out_cap, &pos, "PEDAL_D_PCT", &st->pedal_d_pct, 0)) return 0;
    if (!append_metric(out, out_cap, &pos, "PEDAL_E_PCT", &st->pedal_e_pct, 0)) return 0;
    if (!append_metric(out, out_cap, &pos, "ACTUAL_TRQ_PCT", &st->actual_trq_pct, 0)) return 0;
    if (!append_metric(out, out_cap, &pos, "REF_TRQ_NM", &st->ref_trq_nm, 0)) return 0;
    if (!append_metric(out, out_cap, &pos, "FRIC_TRQ_PCT", &st->fric_trq_pct, 0)) return 0;
    if (!append_metric(out, out_cap, &pos, "ECU_ODO_KM", &st->ecu_odo_km, 1)) return 0;
    if (!append_metric(out, out_cap, &pos, "RUN_TIME_S", &st->run_time_s, 0)) return 0;
    if (!append_metric(out, out_cap, &pos, "CLR_DIST_KM", &st->clr_dist_km, 0)) return 0;
    if (!append_metric(out, out_cap, &pos, "CLR_WARMUPS", &st->clr_warmups, 0)) return 0;
    if (!append_metric(out, out_cap, &pos, "MIL_DIST_KM", &st->mil_dist_km, 0)) return 0;

    if (!append_fmt(out, out_cap, &pos,
            "READINESS_VALID=%d\n"
            "MIL_ON=%d\n"
            "OBD_DTC_COUNT=%u\n"
            "READINESS_SUP=0x%02X\n"
            "READINESS_RDY=0x%02X\n"
            "DME_SUPPLIER=%s\n"
            "EGS_SUPPLIER=%s\n"
            "EGS_HW_ID=%s\n"
            "SCAN_DONE=%d\n"
            "SCAN_IN_PROGRESS=%d\n"
            "SCAN_TOTAL_MS=%u\n"
            "ECU_ONLINE=%u\n"
            "DTC_TOTAL=%u\n"
            "DTC_ACTIVE=%u\n",
            st->readiness_valid, st->mil_on, st->obd_dtc_count,
            st->readiness_supported, st->readiness_ready,
            st->dme_supplier, st->egs_supplier, st->egs_hw_id,
            st->scan_done, st->scan_in_progress, st->last_scan_total_ms,
            online_ecus, total_dtcs, active_dtcs)) return 0;

    for (i = 0; i < STATS_ECU_COUNT; ++i) {
        const StatsEcuState *e = &st->ecus[i];
        const StatsEcuMeta *m = stats_ecu_meta(i);
        if (!append_fmt(out, out_cap, &pos,
                "ECU.%d=0x%02X,%s,%d,0x%02X,%u,%zu,%zu,%d,0x%02X\n",
                i, e->addr, m->short_name, e->online, e->session,
                e->resp_ms, e->total_dtcs, e->active_dtcs,
                e->scan_err, e->scan_nrc)) return 0;
        for (j = 0; j < e->stored_dtcs; ++j) {
            if (!append_fmt(out, out_cap, &pos,
                    "DTC.%d.%zu=%06X:%02X\n",
                    i, j, e->dtcs[j].code, e->dtcs[j].status)) return 0;
        }
    }

    if (st->last_clear.has_record) {
        if (!append_fmt(out, out_cap, &pos,
                "LAST_CLEAR=0x%02X,%d,%zu,%zu,%u,%s\n",
                st->last_clear.ecu_addr,
                st->last_clear.success,
                st->last_clear.dtcs_before,
                st->last_clear.dtcs_after,
                st->last_clear.elapsed_ms,
                st->last_clear.summary)) return 0;
    } else {
        if (!append_fmt(out, out_cap, &pos, "LAST_CLEAR=NONE\n")) return 0;
    }

    if (!append_fmt(out, out_cap, &pos, "END\n")) return 0;
    return pos;
}

size_t stats_format_report(const StatsState *st, char *out, size_t out_cap) {
    size_t pos = 0;
    int i;
    size_t j;
    if (!st || !out || out_cap < 128u) return 0;

    if (!append_fmt(out, out_cap, &pos,
            "=== MINI Stats RAM Diagnostic Snapshot ===\n"
            "MOST: %s  AvgLatency: %u ms  Mock: %d\n"
            "Engine: RPM=%.0f (valid=%d)  Speed=%.0f km/h (valid=%d)\n"
            "BoostRel=%.2f bar (Abs=%.1f / Amb=%.1f kPa)  OilPress=%.2f bar  Rail=%.1f bar  Batt=%.2f V\n"
            "OilTemp=%.0f C  Coolant=%.1f C  IAT=%.1f C  Cat=%.0f C  AFR=%.2f (valid=%d)  Ign=%.1f deg (valid=%d)\n"
            "RON=%.1f  DME=%s  EGS=%s  EGS_HW=%s\n\n"
            "--- 6-ECU DTC Summary (scan_ms=%u) ---\n",
            st->most_connected ? "CONNECTED" : "IDLE",
            st->avg_latency_ms, st->mock_mode,
            st->rpm.val, st->rpm.valid, st->speed_kmh.val, st->speed_kmh.valid,
            st->boost_rel_bar.val, st->boost_abs_kpa.val, st->amb_kpa.val,
            st->oil_press_bar.val, st->rail_press_bar.val, st->battery_v.val,
            st->oil_temp_c.val, st->coolant_c.val, st->iat_c.val, st->cat_temp_c.val,
            st->afr_actual.val, st->afr_actual.valid, st->ign_timing_deg.val, st->ign_timing_deg.valid,
            st->fuel_ron.val, st->dme_supplier, st->egs_supplier, st->egs_hw_id,
            st->last_scan_total_ms)) return 0;

    for (i = 0; i < STATS_ECU_COUNT; ++i) {
        const StatsEcuState *e = &st->ecus[i];
        const StatsEcuMeta *m = stats_ecu_meta(i);
        if (!append_fmt(out, out_cap, &pos,
                "ECU 0x%02X %-5s online=%d sess=0x%02X resp=%ums dtcs=%zu active=%zu\n",
                e->addr, m->short_name, e->online, e->session, e->resp_ms,
                e->total_dtcs, e->active_dtcs)) return 0;
        for (j = 0; j < e->stored_dtcs; ++j) {
            uint8_t s = e->dtcs[j].status;
            if (!append_fmt(out, out_cap, &pos,
                    "  - %06X status=0x%02X [%s%s%s%s]\n",
                    e->dtcs[j].code, s,
                    (s & 0x01u) ? "ACTIVE " : "",
                    (s & 0x04u) ? "PENDING " : "",
                    (s & 0x08u) ? "CONFIRMED " : "",
                    (s & 0x80u) ? "MIL" : "")) return 0;
        }
    }

    if (st->last_clear.has_record) {
        if (!append_fmt(out, out_cap, &pos, "\nLastClear: %s\n", st->last_clear.summary)) return 0;
    }
    return pos;
}
