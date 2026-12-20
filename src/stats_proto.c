#define _POSIX_C_SOURCE 200809L
#include "stats_proto.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

static const StatsEcuMeta k_ecu_meta[STATS_ECU_COUNT] = {
    {0x12u, "DME",   "Engine control",   2500u},
    {0x18u, "EGS",   "Aisin 8AT",     2500u},
    {0x29u, "DSC",   "Stability control", 5500u}, /* Verified ~3.48 s on F56 JCW */
    {0x40u, "BDC",   "Body domain controller", 3500u},
    {0x60u, "KOMBI", "Instrument cluster",     2500u},
    {0x63u, "HU",    "Head unit",     2500u},
};

int stats_ecu_index_by_addr(uint8_t addr) {
    int i;
    for (i = 0; i < STATS_ECU_COUNT; ++i) {
        if (k_ecu_meta[i].addr == addr) {
            return i;
        }
    }
    return -1;
}

const StatsEcuMeta *stats_ecu_meta(int idx) {
    if (idx < 0 || idx >= STATS_ECU_COUNT) {
        return NULL;
    }
    return &k_ecu_meta[idx];
}

int stats_is_readonly_req(const uint8_t *req, size_t len) {
    if (!req || len < 2u) {
        return 0;
    }
    /* OBD-II Mode 01 Current Data */
    if (req[0] == 0x01u && len == 2u) {
        return 1;
    }
    /* UDS ReadDataByIdentifier (0x22) */
    if (req[0] == 0x22u && len == 3u) {
        return 1;
    }
    /* UDS ReadDTCInformation (0x19): subfunction 0x01 or 0x02 only */
    if (req[0] == 0x19u && len == 3u && (req[1] == 0x01u || req[1] == 0x02u)) {
        return 1;
    }
    return 0;
}

int stats_is_clear_flow_req(const uint8_t *req, size_t len) {
    if (!req) {
        return 0;
    }
    /* ClearDiagnosticInformation (0x14 FF FF FF) */
    if (len == 4u && req[0] == 0x14u &&
        req[1] == 0xFFu && req[2] == 0xFFu && req[3] == 0xFFu) {
        return 1;
    }
    /* DiagnosticSessionControl: ONLY Default (0x01) or Extended (0x03).
     * Programming (0x02) and everything else are strictly forbidden.
     */
    if (len == 2u && req[0] == 0x10u && (req[1] == 0x01u || req[1] == 0x03u)) {
        return 1;
    }
    return 0;
}

uint64_t stats_mono_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

void stats_format_hex(const uint8_t *buf, size_t len, char *out, size_t out_cap) {
    static const char hex[] = "0123456789ABCDEF";
    size_t pos = 0;
    size_t i;
    if (!out || out_cap == 0) {
        return;
    }
    out[0] = '\0';
    if (!buf || len == 0) {
        return;
    }
    for (i = 0; i < len; ++i) {
        size_t need = (i > 0 ? 3u : 2u) + 1u;
        if (pos + need > out_cap) {
            if (pos + 4u <= out_cap) {
                memcpy(out + pos, "...", 4);
            }
            break;
        }
        if (i > 0) {
            out[pos++] = ' ';
        }
        out[pos++] = hex[(buf[i] >> 4) & 0x0Fu];
        out[pos++] = hex[buf[i] & 0x0Fu];
        out[pos] = '\0';
    }
}

size_t stats_most_frame(uint8_t ecu, const uint8_t *req, size_t req_len,
                        int allow_clear_flow, uint8_t *out, size_t out_cap) {
    int ok;
    if (stats_ecu_index_by_addr(ecu) < 0) {
        return 0;
    }
    ok = stats_is_readonly_req(req, req_len) ||
         (allow_clear_flow && stats_is_clear_flow_req(req, req_len));
    if (!ok || !out || 9u + req_len > out_cap || req_len > 0xFFFFu) {
        return 0;
    }
    out[0] = (uint8_t)STATS_MOST_SOURCE_HU;
    out[1] = (uint8_t)STATS_MOST_INST;
    out[2] = 0x31u;
    out[3] = 0x01u;
    out[4] = (uint8_t)(STATS_MOST_ROUTINE_DIAG >> 8);
    out[5] = (uint8_t)(STATS_MOST_ROUTINE_DIAG & 0xFFu);
    out[6] = ecu;
    out[7] = (uint8_t)(req_len >> 8);
    out[8] = (uint8_t)(req_len & 0xFFu);
    memcpy(out + 9, req, req_len);
    return 9u + req_len;
}

int stats_most_parse(const uint8_t *msg, size_t msg_len,
                     uint8_t *ecu_out,
                     const uint8_t **inner_out, size_t *inner_len_out,
                     uint8_t *nrc_out) {
    size_t inner_len;
    if (!msg) {
        return 0;
    }
    if (msg_len >= 5u && msg[2] == 0x7Fu && msg[3] == 0x31u) {
        if (nrc_out) {
            *nrc_out = msg[4];
        }
        return STATS_ERR_NRC;
    }
    if (msg_len < 9u || msg[2] != 0x71u || msg[3] != 0x01u ||
        msg[4] != (uint8_t)(STATS_MOST_ROUTINE_DIAG >> 8) ||
        msg[5] != (uint8_t)(STATS_MOST_ROUTINE_DIAG & 0xFFu)) {
        return 0;
    }
    inner_len = ((size_t)msg[7] << 8) | (size_t)msg[8];
    if (inner_len > msg_len - 9u) {
        return 0;
    }
    if (ecu_out) {
        *ecu_out = msg[6];
    }
    if (inner_out) {
        *inner_out = msg + 9;
    }
    if (inner_len_out) {
        *inner_len_out = inner_len;
    }
    return 1;
}

int stats_parse_dtc_list(const uint8_t *reply, size_t reply_len,
                         uint8_t *avail_mask_out,
                         size_t *total_count_out,
                         size_t *active_count_out,
                         StatsDtcEntry *entries, size_t max_entries) {
    size_t pos;
    size_t total = 0;
    size_t active = 0;
    size_t stored = 0;

    if (!reply || reply_len < 3u || reply[0] != 0x59u || reply[1] != 0x02u) {
        return -1;
    }
    if (avail_mask_out) {
        *avail_mask_out = reply[2];
    }
    for (pos = 3u; pos + 4u <= reply_len; pos += 4u) {
        uint32_t code = ((uint32_t)reply[pos] << 16) |
                        ((uint32_t)reply[pos + 1u] << 8) |
                        (uint32_t)reply[pos + 2u];
        uint8_t status = reply[pos + 3u];
        if ((status & 0x01u) != 0u) {
            active++;
        }
        if (entries && stored < max_entries) {
            entries[stored].code = code;
            entries[stored].status = status;
            stored++;
        }
        total++;
    }
    if (total_count_out) {
        *total_count_out = total;
    }
    if (active_count_out) {
        *active_count_out = active;
    }
    return (int)stored;
}

int stats_decode_bmw_did(uint8_t ecu, uint16_t did,
                         const uint8_t *payload, size_t payload_len,
                         double *val_out) {
    double v = 0.0;
    int ok = 0;
    if (!payload || payload_len == 0) {
        return 0;
    }
    if (ecu == 0x12u) {
        switch (did) {
            case 0x4201u: /* Ambient pressure (kPa) */
                if (payload_len == 2u) {
                    unsigned r = ((unsigned)payload[0] << 8) | payload[1];
                    if (r != 0xFFFFu) {
                        v = r / 256.0;
                        if (v >= 40.0 && v <= 115.0) ok = 1;
                    }
                }
                break;
            case 0x4205u: /* Boost absolute (kPa) */
                if (payload_len == 2u) {
                    unsigned r = ((unsigned)payload[0] << 8) | payload[1];
                    if (r != 0xFFFFu) {
                        v = r / 128.0;
                        if (v >= 20.0 && v <= 450.0) ok = 1;
                    }
                }
                break;
            case 0x5889u: /* Actual Lambda (0xFFFF = sentinel when off) */
                if (payload_len == 2u) {
                    unsigned r = ((unsigned)payload[0] << 8) | payload[1];
                    if (r != 0xFFFFu) {
                        v = r * 16.0 / 65535.0;
                        if (v >= 0.5 && v <= 2.5) ok = 1;
                    }
                }
                break;
            case 0x4A49u: /* Ignition timing (deg, 0xFFFF = sentinel when off) */
                if (payload_len == 2u) {
                    unsigned r = ((unsigned)payload[0] << 8) | payload[1];
                    if (r != 0xFFFFu) {
                        int16_t s = (int16_t)r;
                        v = s / 10.0;
                        if (v >= -64.0 && v <= 64.0) ok = 1;
                    }
                }
                break;
            case 0x580Fu: /* Intake air temperature (C, 0xFF = sentinel) */
                if (payload_len == 1u && payload[0] != 0xFFu) {
                    v = payload[0] * 0.75 - 48.0;
                    if (v >= -48.0 && v <= 145.0) ok = 1;
                }
                break;
            case 0x56D7u: /* High-pressure fuel rail (bar) */
                if (payload_len == 2u) {
                    unsigned r = ((unsigned)payload[0] << 8) | payload[1];
                    if (r != 0xFFFFu) {
                        v = r / 50.0;
                        if (v >= 0.0 && v <= 500.0) ok = 1;
                    }
                }
                break;
            case 0x586Fu: /* Engine oil pressure (bar) */
                if (payload_len == 2u) {
                    unsigned r = ((unsigned)payload[0] << 8) | payload[1];
                    if (r != 0xFFFFu) {
                        v = r / 1000.0;
                        if (v >= 0.0 && v <= 20.0) ok = 1;
                    }
                }
                break;
            case 0x4300u: /* Coolant temperature (C) */
                if (payload_len == 2u) {
                    unsigned r = ((unsigned)payload[0] << 8) | payload[1];
                    if (r != 0xFFFFu) {
                        v = r / 10.0 - 273.15;
                        if (v >= -48.0 && v <= 150.0) ok = 1;
                    }
                }
                break;
            case 0x5776u: /* Adapted fuel quality (RON) */
                if (payload_len == 1u) {
                    v = 98.0 - 7.0 * (payload[0] / 256.0);
                    ok = 1;
                }
                break;
            default:
                break;
        }
    }
    if (ok && val_out) {
        *val_out = v;
    }
    return ok;
}

int stats_decode_obd_pid(uint8_t pid,
                         const uint8_t *payload, size_t payload_len,
                         int engine_running,
                         double *val_out, double *aux_out) {
    double v = 0.0;
    double aux = 0.0;
    int ok = 0;
    unsigned a, b, c, d;

    if (!payload || payload_len == 0) {
        return 0;
    }
    a = payload[0];
    b = (payload_len >= 2u) ? payload[1] : 0u;
    c = (payload_len >= 3u) ? payload[2] : 0u;
    d = (payload_len >= 4u) ? payload[3] : 0u;

    switch (pid) {
        case 0x04u: /* Calculated engine load (%) */
            v = a * 100.0 / 255.0;
            ok = 1;
            break;
        case 0x05u: /* Coolant temp (C) */
            v = (double)a - 40.0;
            ok = 1;
            break;
        case 0x06u: /* STFT Bank 1 (%) */
            v = a * (100.0 / 128.0) - 100.0;
            ok = 1;
            break;
        case 0x07u: /* LTFT Bank 1 (%) - 0xFF when engine off is observed B48 sentinel */
            if (!engine_running && a == 0xFFu) {
                return 0;
            }
            v = a * (100.0 / 128.0) - 100.0;
            ok = 1;
            break;
        case 0x0Bu: /* Intake MAP (kPa) */
            v = (double)a;
            ok = 1;
            break;
        case 0x0Cu: /* Engine RPM */
            if (payload_len >= 2u) {
                v = ((a << 8) | b) * 0.25;
                ok = 1;
            }
            break;
        case 0x0Du: /* Vehicle speed (km/h) */
            v = (double)a;
            ok = 1;
            break;
        case 0x0Eu: /* Timing advance (deg) */
            if (!engine_running && a == 0x80u) {
                return 0;
            }
            v = a * 0.5 - 64.0;
            ok = 1;
            break;
        case 0x0Fu: /* Intake air temp (C) */
            v = (double)a - 40.0;
            ok = 1;
            break;
        case 0x10u: /* MAF (g/s) */
            if (payload_len >= 2u) {
                v = ((a << 8) | b) * 0.01;
                ok = 1;
            }
            break;
        case 0x11u: /* Throttle position (%) */
            v = a * 100.0 / 255.0;
            ok = 1;
            break;
        case 0x15u: /* Rear O2 B1S2 voltage (V) */
            if (payload_len >= 2u && a != 0xFFu && (engine_running || a != 0x00u)) {
                v = a / 200.0;
                aux = (b != 0xFFu) ? (b * (100.0 / 128.0) - 100.0) : 0.0;
                ok = 1;
            }
            break;
        case 0x1Fu: /* Run time since engine start (s) */
            if (payload_len >= 2u) {
                v = (double)((a << 8) | b);
                ok = 1;
            }
            break;
        case 0x21u: /* Distance traveled with MIL on (km) */
            if (payload_len >= 2u) {
                v = (double)((a << 8) | b);
                ok = 1;
            }
            break;
        case 0x23u: /* Fuel rail gauge pressure (bar) */
            if (payload_len >= 2u) {
                v = ((a << 8) | b) * 0.1;
                ok = 1;
            }
            break;
        case 0x2Eu: /* Commanded EVAP purge (%) */
            v = a * 100.0 / 255.0;
            ok = 1;
            break;
        case 0x30u: /* Warm-ups since codes cleared */
            v = (double)a;
            ok = 1;
            break;
        case 0x31u: /* Distance since codes cleared (km) */
            if (payload_len >= 2u) {
                v = (double)((a << 8) | b);
                ok = 1;
            }
            break;
        case 0x33u: /* Barometric pressure (kPa) */
            v = (double)a;
            ok = 1;
            break;
        case 0x34u: /* Wideband O2 B1S1: val=current (mA), aux=lambda */
            if (payload_len >= 4u) {
                unsigned raw_l = (a << 8) | b;
                unsigned raw_i = (c << 8) | d;
                if (raw_l == 0xFFFFu && raw_i == 0xFFFFu) {
                    return 0;
                }
                if (!engine_running && raw_l == 0xFFFFu) {
                    return 0;
                }
                aux = raw_l * (2.0 / 65536.0);
                v = (double)raw_i / 256.0 - 128.0;
                ok = 1;
            }
            break;
        case 0x3Cu: /* Catalyst temp B1S1 (C) */
            if (payload_len >= 2u) {
                unsigned raw = (a << 8) | b;
                if (raw != 0xFFFFu) {
                    v = raw * 0.1 - 40.0;
                    ok = 1;
                }
            }
            break;
        case 0x42u: /* Control module voltage (V) */
            if (payload_len >= 2u) {
                v = ((a << 8) | b) * 0.001;
                ok = 1;
            }
            break;
        case 0x44u: /* Commanded equivalence ratio (lambda) */
            if (payload_len >= 2u) {
                unsigned raw = (a << 8) | b;
                if (raw == 0xFFFFu) {
                    return 0;
                }
                v = raw * (2.0 / 65536.0);
                ok = 1;
            }
            break;
        case 0x49u: /* Accelerator pedal D (%) */
        case 0x4Au: /* Accelerator pedal E (%) */
            v = a * 100.0 / 255.0;
            ok = 1;
            break;
        case 0x5Cu: /* Oil temp (C) */
            v = (double)a - 40.0;
            ok = 1;
            break;
        case 0x5Eu: /* Engine fuel rate (L/h) */
            if (payload_len >= 2u) {
                v = ((a << 8) | b) * 0.05;
                ok = 1;
            }
            break;
        case 0x62u: /* Actual engine percent torque (%) */
        case 0x8Eu: /* Engine friction percent torque (%) */
            v = (double)a - 125.0;
            ok = 1;
            break;
        case 0x63u: /* Engine reference torque (Nm) */
            if (payload_len >= 2u) {
                v = (double)((a << 8) | b);
                ok = 1;
            }
            break;
        case 0x9Du: /* Engine fuel rate (g/s) */
            if (payload_len >= 2u) {
                unsigned raw = (a << 8) | b;
                if (raw != 0xFFFFu) {
                    v = raw * 0.02;
                    ok = 1;
                }
            }
            break;
        case 0x9Eu: /* Exhaust gas mass flow (kg/h) */
            if (payload_len >= 2u) {
                unsigned raw = (a << 8) | b;
                if (raw != 0xFFFFu) {
                    v = raw * 0.2;
                    ok = 1;
                }
            }
            break;
        case 0xA6u: /* Odometer (km) */
            if (payload_len >= 4u) {
                uint32_t raw = ((uint32_t)a << 24) | ((uint32_t)b << 16) |
                               ((uint32_t)c << 8) | (uint32_t)d;
                if (raw != 0xFFFFFFFFu) {
                    v = raw * 0.1;
                    ok = 1;
                }
            }
            break;
        default:
            break;
    }

    if (ok) {
        if (val_out) *val_out = v;
        if (aux_out) *aux_out = aux;
    }
    return ok;
}

int stats_decode_obd_readiness(const uint8_t *payload, size_t payload_len,
                               int *mil_on_out,
                               uint8_t *obd_dtc_count_out,
                               uint8_t *supported_mask_out,
                               uint8_t *ready_mask_out) {
    uint8_t a, b, c, d;
    uint8_t sup = 0;
    uint8_t rdy = 0;

    if (!payload || payload_len < 4u) {
        return 0;
    }
    a = payload[0];
    b = payload[1];
    c = payload[2];
    d = payload[3];

    if (mil_on_out) *mil_on_out = (a & 0x80u) ? 1 : 0;
    if (obd_dtc_count_out) *obd_dtc_count_out = (uint8_t)(a & 0x7Fu);

    /* Continuous monitors (Byte B: bits 0..2 supported, bits 4..6 incomplete) */
    if (b & 0x01u) { sup |= (1u << 0); if (!(b & 0x10u)) rdy |= (1u << 0); }
    if (b & 0x02u) { sup |= (1u << 1); if (!(b & 0x20u)) rdy |= (1u << 1); }
    if (b & 0x04u) { sup |= (1u << 2); if (!(b & 0x40u)) rdy |= (1u << 2); }

    /* Non-continuous spark-ignition monitors (Byte C supported, Byte D incomplete) */
    if (c & 0x01u) { sup |= (1u << 3); if (!(d & 0x01u)) rdy |= (1u << 3); } /* Catalyst */
    if (c & 0x20u) { sup |= (1u << 4); if (!(d & 0x20u)) rdy |= (1u << 4); } /* O2 sensor */
    if (c & 0x40u) { sup |= (1u << 5); if (!(d & 0x40u)) rdy |= (1u << 5); } /* O2 heater */
    if (c & 0x04u) { sup |= (1u << 6); if (!(d & 0x04u)) rdy |= (1u << 6); } /* EVAP */
    if (c & 0x80u) { sup |= (1u << 7); if (!(d & 0x80u)) rdy |= (1u << 7); } /* VVT/EGR */

    if (supported_mask_out) *supported_mask_out = sup;
    if (ready_mask_out) *ready_mask_out = rdy;
    return 1;
}
