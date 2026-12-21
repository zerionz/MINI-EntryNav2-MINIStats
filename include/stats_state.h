#ifndef MINI_STATS_STATE_H
#define MINI_STATS_STATE_H

#include "stats_proto.h"
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define STATS_PAGE_NONE         (-1)
#define STATS_PAGE_ENGINE       0   /* 1 机舱核心 */
#define STATS_PAGE_FUEL_EMISS   1   /* 2 燃油 · 排放 */
#define STATS_PAGE_ECUS         2   /* 3 全车 6 ECU */
#define STATS_PAGE_CONTROL      3   /* 4 清码与控制 */

#define STATS_LEASE_TIMEOUT_MS  10000u
#define STATS_GAUGE_LEASE_MS     10000u
#define STATS_CLEAR_TOKEN_TTL_MS 15000u
#define STATS_CLEAR_BUSY_RETRIES 3u
#define STATS_CLEAR_BUSY_BACKOFF_MS 350u
#define STATS_CLEAR_POST_WAIT_MS 300u

typedef struct {
    int    valid;
    double val;
    uint64_t updated_ms;       /* per-value monotonic freshness for external consumers */
} StatsMetric;

typedef struct {
    uint8_t       addr;
    int           online;
    uint8_t       session;      /* 22 F1 86 active session byte (0x01=default, 0x02=prog, 0x03=ext) */
    unsigned      resp_ms;
    uint8_t       avail_mask;
    size_t        total_dtcs;
    size_t        active_dtcs;
    size_t        stored_dtcs;
    int           scan_err;     /* 0=ok, else STATS_ERR_* */
    uint8_t       scan_nrc;
    StatsDtcEntry dtcs[STATS_MAX_DTCS_PER_ECU];
} StatsEcuState;

typedef struct {
    int      active;
    uint8_t  ecu_addr;
    char     token[16];
    uint64_t issued_ms;
} StatsClearPending;

typedef struct {
    int      has_record;
    uint8_t  ecu_addr;
    int      success;
    int      used_ext_session;
    int      restored_default;
    int      err_code;
    uint8_t  nrc;
    size_t   dtcs_before;
    size_t   dtcs_after;
    unsigned elapsed_ms;
    char     summary[128];
} StatsClearReceipt;

typedef struct {
    /* Bus & lifecycle state */
    int      polling_enabled;   /* user master switch (default 1) */
    int      active_page;       /* -1=IDLE, 0..3 */
    uint64_t lease_until_ms;    /* monotonic deadline for active page focus */
    uint64_t gauge_lease_until_ms; /* independent, read-only Z JCW consumer */
    int      most_connected;
    int      mock_mode;
    unsigned avg_latency_ms;
    uint64_t last_sample_ms;

    /* Page 1: Core Engine Telemetry (DME 0x12) */
    StatsMetric rpm;            /* 01 0C */
    StatsMetric speed_kmh;      /* 01 0D */
    StatsMetric amb_kpa;        /* 22 4201 (fallback 01 33) */
    StatsMetric boost_abs_kpa;  /* 22 4205 (fallback 01 0B) */
    StatsMetric boost_rel_bar;  /* derived (boost_abs - amb) / 100 */
    StatsMetric oil_press_bar;  /* 22 586F */
    StatsMetric rail_press_bar; /* 22 56D7 (fallback 01 23) */
    StatsMetric battery_v;      /* 01 42 */
    StatsMetric oil_temp_c;     /* 01 5C */
    StatsMetric coolant_c;      /* 22 4300 (fallback 01 05) */
    StatsMetric iat_c;          /* 22 580F (fallback 01 0F) */
    StatsMetric cat_temp_c;     /* 01 3C */
    StatsMetric lambda_actual;  /* 22 5889 */
    StatsMetric afr_actual;     /* lambda_actual * 14.7 */
    StatsMetric ign_timing_deg; /* 22 4A49 (fallback 01 0E) */
    StatsMetric stft_pct;       /* 01 06 */
    StatsMetric ltft_pct;       /* 01 07 (masked when off/0xFF) */
    StatsMetric maf_gps;        /* 01 10 */
    StatsMetric load_pct;       /* 01 04 */
    StatsMetric fuel_ron;       /* 22 5776 */

    /* Page 2: Fuel, Emissions & Archive */
    StatsMetric cmd_lambda;     /* 01 44 */
    StatsMetric o2_front_ma;    /* 01 34 */
    StatsMetric o2_rear_v;      /* 01 15 */
    StatsMetric fuel_rate_gps;  /* 01 9D (fallback 01 5E) */
    StatsMetric exh_flow_kgh;   /* 01 9E */
    StatsMetric evap_purge_pct; /* 01 2E */
    StatsMetric tps_pct;        /* 01 11 */
    StatsMetric pedal_d_pct;    /* 01 49 */
    StatsMetric pedal_e_pct;    /* 01 4A */
    StatsMetric actual_trq_pct; /* 01 62 */
    StatsMetric ref_trq_nm;     /* 01 63 */
    StatsMetric fric_trq_pct;   /* 01 8E */
    StatsMetric ecu_odo_km;     /* 01 A6 */
    StatsMetric run_time_s;     /* 01 1F */
    StatsMetric clr_dist_km;    /* 01 31 */
    StatsMetric clr_warmups;    /* 01 30 */
    StatsMetric mil_dist_km;    /* 01 21 */

    int      readiness_valid;
    int      mil_on;
    uint8_t  obd_dtc_count;
    uint8_t  readiness_supported;
    uint8_t  readiness_ready;

    int      static_id_loaded;
    char     dme_supplier[32];  /* 22 F18A */
    char     egs_supplier[32];  /* 22 F18A */
    char     egs_hw_id[32];     /* 22 F150 */

    /* Page 3: 6-ECU DTC Scan */
    int           scan_done;
    int           scan_in_progress;
    unsigned      last_scan_total_ms;
    uint64_t      last_scan_at_ms;
    StatsEcuState ecus[STATS_ECU_COUNT];

    /* Page 4: Clear-DTC Interlock & Receipt */
    StatsClearPending clear_pending;
    StatsClearReceipt last_clear;
    uint32_t          token_seq;
} StatsState;

/* Abstract transport for unit testing & live MOST 0x06/0xF0 */
typedef struct StatsTransport {
    void *ctx;
    int (*exchange)(void *ctx, uint8_t ecu,
                    const uint8_t *req, size_t req_len,
                    int allow_clear_flow,
                    uint8_t *reply, size_t reply_cap,
                    unsigned timeout_ms,
                    uint8_t *nrc_out,
                    unsigned *elapsed_ms_out);
    uint64_t (*now_ms)(void *ctx);
    void (*sleep_ms)(void *ctx, unsigned ms);
} StatsTransport;

/* Clear-DTC interlock check result */
typedef enum {
    STATS_INTERLOCK_OK = 0,
    STATS_INTERLOCK_BAD_ECU,
    STATS_INTERLOCK_POLLING_OFF,
    STATS_INTERLOCK_UNREADABLE,
    STATS_INTERLOCK_ENGINE_RUNNING,
    STATS_INTERLOCK_VEHICLE_MOVING,
    STATS_INTERLOCK_ECU_PROGRAMMING,
    STATS_INTERLOCK_NO_TOKEN,
    STATS_INTERLOCK_TOKEN_MISMATCH,
    STATS_INTERLOCK_TOKEN_EXPIRED
} StatsInterlockCode;

const char *stats_interlock_str(StatsInterlockCode code);

/* Initialize state cleanly */
void stats_state_init(StatsState *st);

/* Populate realistic log-46/47 offline mock data ("idle", "boost", "ign_off") */
void stats_state_load_mock(StatsState *st, const char *scene, uint64_t now_ms);

/* Polling functions (each issues strictly read-only requests) */
int stats_poll_page1(StatsState *st, const StatsTransport *tr);
int stats_poll_page2(StatsState *st, const StatsTransport *tr);
int stats_scan_all_ecus(StatsState *st, const StatsTransport *tr);
int stats_scan_single_ecu(StatsState *st, const StatsTransport *tr, uint8_t ecu_addr);

/* Safety-interlocked two-step Clear-DTC state machine:
 *   1. stats_clear_prepare(): live-reads DME 01 0C (RPM==0), DME 01 0D (Speed==0),
 *      and target ECU 22 F1 86 (session != 0x02 Programming), then issues a 15 s
 *      single-use token bound to ecu_addr.
 *   2. stats_clear_confirm(): validates & consumes token, re-verifies live RPM==0
 *      and Speed==0, sends 14 FF FF FF (NRC 0x21 backoff 350ms x3; never resends on
 *      timeout; on NRC 0x22/0x7E enters 10 03 and ALWAYS restores 10 01), waits 300ms
 *      and re-scans target ECU with 19 02 AF.
 */
StatsInterlockCode stats_clear_prepare(StatsState *st, const StatsTransport *tr,
                                       uint8_t ecu_addr,
                                       char *token_out, size_t token_cap);

StatsInterlockCode stats_clear_confirm(StatsState *st, const StatsTransport *tr,
                                       uint8_t ecu_addr, const char *token);

/* Serialize full state snapshot to line-oriented KEY=VALUE text for Unix socket IPC.
 * Returns bytes written (excluding NUL), or 0 on overflow.
 */
size_t stats_serialize_snapshot(const StatsState *st, uint64_t now_ms,
                                char *out, size_t out_cap);

/* Format human-readable RAM diagnostic report for /tmp/mini_stats_last.txt */
size_t stats_format_report(const StatsState *st, char *out, size_t out_cap);

#ifdef __cplusplus
}
#endif

#endif /* MINI_STATS_STATE_H */
