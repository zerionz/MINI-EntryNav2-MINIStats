#define _POSIX_C_SOURCE 200809L
#include "stats_ipc.h"
#include "stats_proto.h"
#include "stats_state.h"

#include <assert.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int near_d(double a, double b, double eps) {
    return fabs(a - b) <= eps;
}

/* ---------- 1. Policy & Framing Tests ---------- */
static void test_policy_and_framing(void) {
    uint8_t out[64];
    size_t n;

    /* Valid read-only requests */
    uint8_t r_obd[2] = {0x01u, 0x0Cu};
    uint8_t r_did[3] = {0x22u, 0x58u, 0x6Fu};
    uint8_t r_dtc1[3] = {0x19u, 0x01u, 0xAFu};
    uint8_t r_dtc2[3] = {0x19u, 0x02u, 0xAFu};

    assert(stats_is_readonly_req(r_obd, sizeof(r_obd)) == 1);
    assert(stats_is_readonly_req(r_did, sizeof(r_did)) == 1);
    assert(stats_is_readonly_req(r_dtc1, sizeof(r_dtc1)) == 1);
    assert(stats_is_readonly_req(r_dtc2, sizeof(r_dtc2)) == 1);

    /* Forbidden requests on read-only path */
    uint8_t r_clr[4]    = {0x14u, 0xFFu, 0xFFu, 0xFFu};
    uint8_t r_clr_bad[4]= {0x14u, 0x00u, 0x00u, 0x00u};
    uint8_t r_ext[2]    = {0x10u, 0x03u};
    uint8_t r_def[2]    = {0x10u, 0x01u};
    uint8_t r_prog[2]   = {0x10u, 0x02u};
    uint8_t r_sec[2]    = {0x27u, 0x05u};
    uint8_t r_write[4]  = {0x2Eu, 0xF1u, 0x90u, 0x00u};
    uint8_t r_dbg_off[4]= {0x31u, 0x01u, 0xA0u, 0xFCu}; /* NEVER allowed */
    uint8_t r_dl[3]     = {0x34u, 0x00u, 0x44u};

    assert(stats_is_readonly_req(r_clr, sizeof(r_clr)) == 0);
    assert(stats_is_readonly_req(r_ext, sizeof(r_ext)) == 0);
    assert(stats_is_readonly_req(r_prog, sizeof(r_prog)) == 0);
    assert(stats_is_readonly_req(r_sec, sizeof(r_sec)) == 0);
    assert(stats_is_readonly_req(r_write, sizeof(r_write)) == 0);
    assert(stats_is_readonly_req(r_dbg_off, sizeof(r_dbg_off)) == 0);
    assert(stats_is_readonly_req(r_dl, sizeof(r_dl)) == 0);

    /* Clear-flow allowlist ONLY permits 14 FF FF FF, 10 03, 10 01 */
    assert(stats_is_clear_flow_req(r_clr, sizeof(r_clr)) == 1);
    assert(stats_is_clear_flow_req(r_ext, sizeof(r_ext)) == 1);
    assert(stats_is_clear_flow_req(r_def, sizeof(r_def)) == 1);
    assert(stats_is_clear_flow_req(r_clr_bad, sizeof(r_clr_bad)) == 0);
    assert(stats_is_clear_flow_req(r_prog, sizeof(r_prog)) == 0);
    assert(stats_is_clear_flow_req(r_sec, sizeof(r_sec)) == 0);
    assert(stats_is_clear_flow_req(r_write, sizeof(r_write)) == 0);
    assert(stats_is_clear_flow_req(r_dbg_off, sizeof(r_dbg_off)) == 0);

    /* Framing rejects clear-flow when allow_clear_flow == 0 */
    assert(stats_most_frame(0x18u, r_clr, sizeof(r_clr), 0, out, sizeof(out)) == 0);
    /* Framing rejects non-whitelisted ECU (e.g. broadcast 0xDF) even when allow_clear_flow == 1 */
    assert(stats_most_frame(0xDFu, r_clr, sizeof(r_clr), 1, out, sizeof(out)) == 0);
    assert(stats_most_frame(0xDFu, r_obd, sizeof(r_obd), 0, out, sizeof(out)) == 0);
    /* Framing rejects dangerous commands even when allow_clear_flow == 1 */
    assert(stats_most_frame(0x63u, r_dbg_off, sizeof(r_dbg_off), 1, out, sizeof(out)) == 0);
    assert(stats_most_frame(0x12u, r_prog, sizeof(r_prog), 1, out, sizeof(out)) == 0);

    /* Valid MOST frame verification */
    n = stats_most_frame(0x12u, r_did, sizeof(r_did), 0, out, sizeof(out));
    assert(n == 12u);
    assert(out[0] == 0x63u && out[1] == 0xF0u && out[2] == 0x31u && out[3] == 0x01u);
    assert(out[4] == 0x0Fu && out[5] == 0x0Bu && out[6] == 0x12u);
    assert(out[7] == 0x00u && out[8] == 0x03u);
    assert(out[9] == 0x22u && out[10] == 0x58u && out[11] == 0x6Fu);

    /* Parse positive MOST reply */
    {
        uint8_t rx[14] = {0xF0u, 0x63u, 0x71u, 0x01u, 0x0Fu, 0x0Bu, 0x12u, 0x00u, 0x05u,
                          0x62u, 0x58u, 0x6Fu, 0x03u, 0xFCu};
        uint8_t ecu = 0, nrc = 0;
        const uint8_t *inner = NULL;
        size_t ilen = 0;
        assert(stats_most_parse(rx, sizeof(rx), &ecu, &inner, &ilen, &nrc) == 1);
        assert(ecu == 0x12u && ilen == 5u && inner[0] == 0x62u && inner[3] == 0x03u);
    }
    /* Parse tunnel negative response */
    {
        uint8_t rx_neg[5] = {0xF0u, 0x63u, 0x7Fu, 0x31u, 0x21u};
        uint8_t nrc = 0;
        assert(stats_most_parse(rx_neg, sizeof(rx_neg), NULL, NULL, NULL, &nrc) == STATS_ERR_NRC);
        assert(nrc == 0x21u);
    }
    printf("  [PASS] test_policy_and_framing\n");
}

/* ---------- 2. Real Log-46 B48 Decoders & Sentinel Masking ---------- */
static void test_decoders_and_sentinels(void) {
    double v = 0.0, aux = 0.0;

    /* Real car log 46 BMW DME DIDs */
    { uint8_t p[2] = {0x65u, 0x02u}; assert(stats_decode_bmw_did(0x12u, 0x4201u, p, 2, &v) && near_d(v, 101.01, 0.02)); }
    { uint8_t p[2] = {0x32u, 0x7Cu}; assert(stats_decode_bmw_did(0x12u, 0x4205u, p, 2, &v) && near_d(v, 100.97, 0.02)); }
    { uint8_t p[2] = {0x2Cu, 0x72u}; assert(stats_decode_bmw_did(0x12u, 0x56D7u, p, 2, &v) && near_d(v, 227.6, 0.1)); }
    { uint8_t p[2] = {0x03u, 0xFCu}; assert(stats_decode_bmw_did(0x12u, 0x586Fu, p, 2, &v) && near_d(v, 1.02, 0.01)); }
    { uint8_t p[2] = {0x0Eu, 0xB0u}; assert(stats_decode_bmw_did(0x12u, 0x4300u, p, 2, &v) && near_d(v, 102.9, 0.1)); }
    { uint8_t p[1] = {0x9Au};        assert(stats_decode_bmw_did(0x12u, 0x580Fu, p, 1, &v) && near_d(v, 67.5, 0.1)); }
    { uint8_t p[1] = {0x00u};        assert(stats_decode_bmw_did(0x12u, 0x5776u, p, 1, &v) && near_d(v, 98.0, 0.01)); }

    /* Off-engine sentinel masking */
    { uint8_t p[2] = {0xFFu, 0xFFu}; assert(stats_decode_bmw_did(0x12u, 0x5889u, p, 2, &v) == 0); }
    { uint8_t p[2] = {0xFFu, 0xFFu}; assert(stats_decode_bmw_did(0x12u, 0x4A49u, p, 2, &v) == 0); }
    { uint8_t p[1] = {0xFFu};        assert(stats_decode_bmw_did(0x12u, 0x580Fu, p, 1, &v) == 0); }
    { uint8_t p[1] = {0xFFu};        assert(stats_decode_obd_pid(0x07u, p, 1, 0, &v, NULL) == 0); } /* LTFT off sentinel */
    { uint8_t p[1] = {0x89u};        assert(stats_decode_obd_pid(0x07u, p, 1, 1, &v, NULL) == 1 && near_d(v, 7.03, 0.1)); }
    { uint8_t p[2] = {0xFFu, 0xFFu}; assert(stats_decode_obd_pid(0x44u, p, 2, 0, &v, NULL) == 0); }

    /* Extended Page 2 PIDs */
    { uint8_t p[4] = {0x80u, 0x00u, 0x80u, 0x03u}; assert(stats_decode_obd_pid(0x34u, p, 4, 1, &v, &aux) && near_d(aux, 1.0, 0.01) && near_d(v, 0.01, 0.01)); }
    { uint8_t p[2] = {0x88u, 0xFFu}; assert(stats_decode_obd_pid(0x15u, p, 2, 1, &v, NULL) && near_d(v, 0.68, 0.01)); }
    { uint8_t p[4] = {0x00u, 0x07u, 0x6Bu, 0x4Cu}; assert(stats_decode_obd_pid(0xA6u, p, 4, 1, &v, NULL) && near_d(v, 48622.0, 0.2)); }

    /* Readiness (01 01): MIL off, 8/8 supported & ready */
    {
        uint8_t p[4] = {0x00u, 0x07u, 0xE5u, 0x00u};
        int mil = 1;
        uint8_t cnt = 9, sup = 0, rdy = 0;
        assert(stats_decode_obd_readiness(p, 4, &mil, &cnt, &sup, &rdy) == 1);
        assert(mil == 0 && cnt == 0 && sup == 0xFFu && rdy == 0xFFu);
    }
    /* Readiness with MIL on & catalyst incomplete */
    {
        uint8_t p[4] = {0x82u, 0x07u, 0xE5u, 0x01u};
        int mil = 0;
        uint8_t cnt = 0, sup = 0, rdy = 0;
        assert(stats_decode_obd_readiness(p, 4, &mil, &cnt, &sup, &rdy) == 1);
        assert(mil == 1 && cnt == 2 && sup == 0xFFu && rdy == (uint8_t)(0xFFu ^ (1u << 3)));
    }
    printf("  [PASS] test_decoders_and_sentinels\n");
}

/* ---------- 3. Fake Transport for Interlock & Clear-DTC State Machine Tests ---------- */
typedef struct {
    uint64_t fake_now;
    unsigned slept_ms;
    double   rpm;
    double   speed;
    uint8_t  ecu_session;       /* 0x01=default, 0x02=programming, 0x03=extended */
    int      fail_dme_reads;
    int      busy_before_ok;    /* how many NRC 0x21 replies before positive 54 */
    int      require_ext_sess;  /* return NRC 0x22 in default session */
    int      timeout_on_clear;  /* return STATS_ERR_TIMEOUT on 14 FF FF FF */
    int      fail_after_ext;    /* return NRC 0x72 even in 10 03 */
    int      cleared;

    unsigned tx_14_count;
    unsigned tx_10_03_count;
    unsigned tx_10_01_count;
    unsigned tx_19_02_count;
    int      last_10_subfn;     /* tracks final session command sent */
} FakeBus;

static uint64_t fake_now_fn(void *v) {
    return ((FakeBus *)v)->fake_now;
}

static void fake_sleep_fn(void *v, unsigned ms) {
    FakeBus *fb = (FakeBus *)v;
    fb->slept_ms += ms;
    fb->fake_now += ms;
}

static int fake_exchange_fn(void *v, uint8_t ecu,
                            const uint8_t *req, size_t req_len,
                            int allow_clear_flow,
                            uint8_t *reply, size_t reply_cap,
                            unsigned timeout_ms,
                            uint8_t *nrc_out,
                            unsigned *elapsed_ms_out) {
    FakeBus *fb = (FakeBus *)v;
    uint8_t frame[64];
    (void)timeout_ms;
    if (nrc_out) *nrc_out = 0;
    if (elapsed_ms_out) *elapsed_ms_out = 50u;
    fb->fake_now += 50u;

    /* Always enforce production framing policy inside test bus too */
    assert(stats_most_frame(ecu, req, req_len, allow_clear_flow, frame, sizeof(frame)) > 0);
    assert(reply_cap >= 32u);

    if (req[0] == 0x01u && req_len == 2u && ecu == 0x12u) {
        if (fb->fail_dme_reads) return STATS_ERR_TIMEOUT;
        if (req[1] == 0x0Cu) {
            unsigned raw = (unsigned)(fb->rpm * 4.0);
            reply[0] = 0x41u; reply[1] = 0x0Cu;
            reply[2] = (uint8_t)(raw >> 8); reply[3] = (uint8_t)(raw & 0xFFu);
            return 4;
        }
        if (req[1] == 0x0Du) {
            reply[0] = 0x41u; reply[1] = 0x0Du; reply[2] = (uint8_t)fb->speed;
            return 3;
        }
    }
    if (req[0] == 0x22u && req_len == 3u && req[1] == 0xF1u && req[2] == 0x86u) {
        reply[0] = 0x62u; reply[1] = 0xF1u; reply[2] = 0x86u; reply[3] = fb->ecu_session;
        return 4;
    }
    if (req[0] == 0x10u && req_len == 2u) {
        if (req[1] == 0x03u) {
            fb->tx_10_03_count++;
            fb->ecu_session = 0x03u;
            fb->last_10_subfn = 0x03;
            reply[0] = 0x50u; reply[1] = 0x03u;
            return 2;
        }
        if (req[1] == 0x01u) {
            fb->tx_10_01_count++;
            fb->ecu_session = 0x01u;
            fb->last_10_subfn = 0x01;
            reply[0] = 0x50u; reply[1] = 0x01u;
            return 2;
        }
    }
    if (req[0] == 0x14u && req_len == 4u) {
        fb->tx_14_count++;
        if (fb->timeout_on_clear) {
            return STATS_ERR_TIMEOUT;
        }
        if (fb->busy_before_ok > 0) {
            fb->busy_before_ok--;
            if (nrc_out) *nrc_out = 0x21u;
            return STATS_ERR_BUSY;
        }
        if (fb->require_ext_sess && fb->ecu_session != 0x03u) {
            if (nrc_out) *nrc_out = 0x22u;
            return STATS_ERR_NRC;
        }
        if (fb->fail_after_ext && fb->ecu_session == 0x03u) {
            if (nrc_out) *nrc_out = 0x72u;
            return STATS_ERR_NRC;
        }
        fb->cleared = 1;
        reply[0] = 0x54u;
        return 1;
    }
    if (req[0] == 0x19u && req_len == 3u && req[1] == 0x02u) {
        fb->tx_19_02_count++;
        reply[0] = 0x59u; reply[1] = 0x02u; reply[2] = 0xFFu;
        if (fb->cleared) {
            return 3; /* 0 DTCs */
        }
        /* Return 1 active DTC CF3A51 (0x2F) */
        reply[3] = 0xCFu; reply[4] = 0x3Au; reply[5] = 0x51u; reply[6] = 0x2Fu;
        return 7;
    }
    if (nrc_out) *nrc_out = 0x31u;
    return STATS_ERR_NRC;
}

static void test_clear_interlocks_and_state_machine(void) {
    StatsState st;
    FakeBus fb;
    StatsTransport tr;
    char tok[16];

    memset(&tr, 0, sizeof(tr));
    tr.ctx = &fb;
    tr.exchange = fake_exchange_fn;
    tr.now_ms = fake_now_fn;
    tr.sleep_ms = fake_sleep_fn;

    /* Case A: Engine running -> rejected, zero 0x14 traffic */
    stats_state_init(&st);
    memset(&fb, 0, sizeof(fb));
    fb.fake_now = 1000; fb.rpm = 798.0; fb.speed = 0.0; fb.ecu_session = 0x01u;
    assert(stats_clear_prepare(&st, &tr, 0x18u, tok, sizeof(tok)) == STATS_INTERLOCK_ENGINE_RUNNING);
    assert(fb.tx_14_count == 0);

    /* Case B: Vehicle moving -> rejected */
    fb.rpm = 0.0; fb.speed = 12.0;
    assert(stats_clear_prepare(&st, &tr, 0x18u, tok, sizeof(tok)) == STATS_INTERLOCK_VEHICLE_MOVING);
    assert(fb.tx_14_count == 0);

    /* Case C: ECU in Programming session (0x02) -> rejected */
    fb.rpm = 0.0; fb.speed = 0.0; fb.ecu_session = 0x02u;
    assert(stats_clear_prepare(&st, &tr, 0x18u, tok, sizeof(tok)) == STATS_INTERLOCK_ECU_PROGRAMMING);
    assert(fb.tx_14_count == 0);

    /* Case D: Polling disabled -> rejected */
    fb.ecu_session = 0x01u;
    st.polling_enabled = 0;
    assert(stats_clear_prepare(&st, &tr, 0x18u, tok, sizeof(tok)) == STATS_INTERLOCK_POLLING_OFF);
    st.polling_enabled = 1;

    /* Case E: Broadcast / unknown ECU -> rejected */
    assert(stats_clear_prepare(&st, &tr, 0xDFu, tok, sizeof(tok)) == STATS_INTERLOCK_BAD_ECU);

    /* Case F: Token expired (>15s), wrong token, wrong ECU, replay -> all rejected */
    assert(stats_clear_prepare(&st, &tr, 0x18u, tok, sizeof(tok)) == STATS_INTERLOCK_OK);
    assert(strlen(tok) == 6u);
    fb.fake_now += STATS_CLEAR_TOKEN_TTL_MS + 1u;
    assert(stats_clear_confirm(&st, &tr, 0x18u, tok) == STATS_INTERLOCK_TOKEN_EXPIRED);
    assert(fb.tx_14_count == 0);

    assert(stats_clear_prepare(&st, &tr, 0x18u, tok, sizeof(tok)) == STATS_INTERLOCK_OK);
    assert(stats_clear_confirm(&st, &tr, 0x18u, "BADTOK") == STATS_INTERLOCK_TOKEN_MISMATCH);
    /* Token consumed on mismatch -> replay must fail with NO_TOKEN */
    assert(stats_clear_confirm(&st, &tr, 0x18u, tok) == STATS_INTERLOCK_NO_TOKEN);
    assert(fb.tx_14_count == 0);

    /* Case G: Engine starts between prepare and confirm -> live re-check blocks clear! */
    assert(stats_clear_prepare(&st, &tr, 0x18u, tok, sizeof(tok)) == STATS_INTERLOCK_OK);
    fb.rpm = 850.0;
    assert(stats_clear_confirm(&st, &tr, 0x18u, tok) == STATS_INTERLOCK_ENGINE_RUNNING);
    assert(fb.tx_14_count == 0);

    /* Case H: Timeout on 0x14 -> NEVER blindly resend (tx_14_count == 1) */
    stats_state_init(&st);
    memset(&fb, 0, sizeof(fb));
    fb.fake_now = 5000; fb.rpm = 0.0; fb.speed = 0.0; fb.ecu_session = 0x01u;
    fb.timeout_on_clear = 1;
    assert(stats_clear_prepare(&st, &tr, 0x18u, tok, sizeof(tok)) == STATS_INTERLOCK_OK);
    assert(stats_clear_confirm(&st, &tr, 0x18u, tok) == STATS_INTERLOCK_OK);
    assert(fb.tx_14_count == 1);
    assert(st.last_clear.has_record == 1 && st.last_clear.success == 0 &&
           st.last_clear.err_code == STATS_ERR_TIMEOUT);

    /* Case I: NRC 0x21 Busy backoff (2x 350ms) -> succeeds -> waits 300ms -> re-reads 19 02 AF */
    stats_state_init(&st);
    memset(&fb, 0, sizeof(fb));
    fb.fake_now = 10000; fb.rpm = 0.0; fb.speed = 0.0; fb.ecu_session = 0x01u;
    fb.busy_before_ok = 2;
    assert(stats_scan_single_ecu(&st, &tr, 0x18u) == 1);
    assert(st.ecus[STATS_ECU_EGS].total_dtcs == 1);
    fb.tx_19_02_count = 0;
    assert(stats_clear_prepare(&st, &tr, 0x18u, tok, sizeof(tok)) == STATS_INTERLOCK_OK);
    assert(stats_clear_confirm(&st, &tr, 0x18u, tok) == STATS_INTERLOCK_OK);
    assert(fb.tx_14_count == 3);
    assert(fb.slept_ms == (2u * STATS_CLEAR_BUSY_BACKOFF_MS + STATS_CLEAR_POST_WAIT_MS));
    assert(fb.tx_19_02_count == 1);
    assert(st.last_clear.success == 1 && st.last_clear.dtcs_before == 1 && st.last_clear.dtcs_after == 0);
    assert(st.ecus[STATS_ECU_EGS].total_dtcs == 0);

    /* Case J: NRC 0x22 -> 10 03 -> 14 FF FF FF -> mandatory 10 01 -> 19 02 AF */
    stats_state_init(&st);
    memset(&fb, 0, sizeof(fb));
    fb.fake_now = 20000; fb.rpm = 0.0; fb.speed = 0.0; fb.ecu_session = 0x01u;
    fb.require_ext_sess = 1;
    assert(stats_scan_single_ecu(&st, &tr, 0x18u) == 1);
    assert(stats_clear_prepare(&st, &tr, 0x18u, tok, sizeof(tok)) == STATS_INTERLOCK_OK);
    assert(stats_clear_confirm(&st, &tr, 0x18u, tok) == STATS_INTERLOCK_OK);
    assert(fb.tx_10_03_count == 1 && fb.tx_10_01_count == 1 && fb.last_10_subfn == 0x01);
    assert(st.last_clear.success == 1 && st.last_clear.used_ext_session == 1 &&
           st.last_clear.restored_default == 1 && st.last_clear.dtcs_after == 0);

    /* Case K: NRC 0x22 -> 10 03 -> clear FAILS (NRC 0x72) -> STILL unconditionally sends 10 01! */
    stats_state_init(&st);
    memset(&fb, 0, sizeof(fb));
    fb.fake_now = 30000; fb.rpm = 0.0; fb.speed = 0.0; fb.ecu_session = 0x01u;
    fb.require_ext_sess = 1;
    fb.fail_after_ext = 1;
    assert(stats_clear_prepare(&st, &tr, 0x18u, tok, sizeof(tok)) == STATS_INTERLOCK_OK);
    assert(stats_clear_confirm(&st, &tr, 0x18u, tok) == STATS_INTERLOCK_OK);
    assert(fb.tx_10_03_count == 1 && fb.tx_10_01_count == 1 && fb.last_10_subfn == 0x01);
    assert(st.last_clear.success == 0 && st.last_clear.nrc == 0x72u &&
           st.last_clear.restored_default == 1);

    printf("  [PASS] test_clear_interlocks_and_state_machine\n");
}

/* ---------- 4. End-to-End AF_UNIX IPC & RAM Export Test ---------- */
typedef struct {
    int listen_fd;
    StatsState *st;
    StatsIpcHooks *hooks;
    volatile int stop;
} IpcServerArgs;

static void *ipc_server_thread(void *arg) {
    IpcServerArgs *a = (IpcServerArgs *)arg;
    while (!a->stop) {
        stats_ipc_accept_once(a->listen_fd, a->st, a->hooks, stats_mono_ms());
        usleep(5000);
    }
    return NULL;
}

static void test_unix_socket_ipc(void) {
    char sock_path[96];
    char export_path[96];
    StatsState st;
    StatsIpcHooks hooks;
    IpcServerArgs args;
    pthread_t th;
    char resp[16384];
    int fd;

    snprintf(sock_path, sizeof(sock_path), "/tmp/test_mini_stats_%d.sock", (int)getpid());
    snprintf(export_path, sizeof(export_path), "/tmp/test_mini_stats_%d.txt", (int)getpid());

    stats_state_load_mock(&st, "ign_off", stats_mono_ms());
    memset(&hooks, 0, sizeof(hooks));
    hooks.export_path = export_path;

    fd = stats_ipc_listen(sock_path);
    assert(fd >= 0);

    args.listen_fd = fd;
    args.st = &st;
    args.hooks = &hooks;
    args.stop = 0;
    assert(pthread_create(&th, NULL, ipc_server_thread, &args) == 0);

    assert(stats_ipc_ctl(sock_path, "PING", resp, sizeof(resp), 1000u) > 0);
    assert(strcmp(resp, "PONG\n") == 0);

    assert(stats_ipc_ctl(sock_path, "SET_PAGE 0", resp, sizeof(resp), 1000u) > 0);
    assert(strcmp(resp, "OK PAGE=0\n") == 0);

    assert(stats_ipc_ctl(sock_path, "GET_SNAPSHOT", resp, sizeof(resp), 1000u) > 0);
    assert(strstr(resp, "OK SNAPSHOT\n") != NULL);
    assert(strstr(resp, "CAN_CLEAR=1\n") != NULL);
    assert(strstr(resp, "AFR_ACT=NA\n") != NULL); /* ign_off sentinel masked! */
    assert(strstr(resp, "DTC.1.0=CF3A51:2F\n") != NULL);
    assert(strstr(resp, "END\n") != NULL);

    assert(stats_ipc_ctl(sock_path, "EXPORT_RAM", resp, sizeof(resp), 1000u) > 0);
    assert(strstr(resp, "OK PATH=/tmp/test_mini_stats_") != NULL);
    assert(access(export_path, R_OK) == 0);

    /* Non-/tmp export path must be rejected */
    hooks.export_path = "/etc/should_never_write.txt";
    assert(stats_ipc_ctl(sock_path, "EXPORT_RAM", resp, sizeof(resp), 1000u) > 0);
    assert(strcmp(resp, "ERR EXPORT_FAILED\n") == 0);

    /* SET_PAGE NONE triggers MOST disconnect hook */
    hooks.want_disconnect_most = 0;
    assert(stats_ipc_ctl(sock_path, "SET_PAGE NONE", resp, sizeof(resp), 1000u) > 0);
    assert(strcmp(resp, "OK PAGE=NONE\n") == 0);
    assert(hooks.want_disconnect_most == 1);

    /* SET_POLLING 0 disables polling & triggers disconnect */
    hooks.want_disconnect_most = 0;
    assert(stats_ipc_ctl(sock_path, "SET_POLLING 0", resp, sizeof(resp), 1000u) > 0);
    assert(strcmp(resp, "OK POLLING=0\n") == 0);
    assert(hooks.want_disconnect_most == 1);
    assert(stats_ipc_ctl(sock_path, "SCAN_ALL", resp, sizeof(resp), 1000u) > 0);
    assert(strcmp(resp, "ERR POLLING_DISABLED\n") == 0);

    args.stop = 1;
    pthread_join(th, NULL);
    close(fd);
    unlink(sock_path);
    unlink(export_path);
    printf("  [PASS] test_unix_socket_ipc\n");
}

int main(void) {
    {
        StatsState feed;
        StatsIpcHooks hooks;
        char response[2048];
        uint64_t now = stats_mono_ms();
        stats_state_init(&feed);
        memset(&hooks, 0, sizeof(hooks));
        feed.most_connected = 1;
        feed.battery_v.valid = 1;
        feed.battery_v.val = 14.2;
        feed.battery_v.updated_ms = now - 250;
        assert(stats_ipc_dispatch(&feed, &hooks, "GET_ENGINE_FEED", now,
                                  response, sizeof(response)) > 0);
        assert(feed.active_page == STATS_PAGE_NONE);
        assert(feed.gauge_lease_until_ms == now + STATS_GAUGE_LEASE_MS);
        assert(strstr(response, "BATTERY_V=14.2000,250\n") != NULL);
        assert(strstr(response, "IAT_C=--\n") != NULL);
        assert(stats_ipc_dispatch(&feed, &hooks, "SET_POLLING 0", now,
                                  response, sizeof(response)) > 0);
        assert(feed.gauge_lease_until_ms == 0);
    }
    printf("=== Running mini_stats_worker host unit tests ===\n");
    test_policy_and_framing();
    test_decoders_and_sentinels();
    test_clear_interlocks_and_state_machine();
    test_unix_socket_ipc();
    printf("=== ALL mini_stats_worker host unit tests PASSED ===\n");
    return 0;
}
