/*
 * mini_stats_worker - Isolated MOST 0x06/0xF0 diagnostic & telemetry daemon
 * for 2021 MINI F56 JCW (EntryNav2 ARMv7 Linux 3.12.25).
 *
 * Bus & Safety Hygiene:
 *   - Starts IDLE (0 MOST frames, shadow NOT registered until foregrounded).
 *   - Automatically disconnects MOST 0x06/0xF0 when page == NONE, polling == 0,
 *     or 10 s focus lease expires (zero 12V drain, zero ISTA/HUD interference).
 *   - Never touches rootfs (/); RAM-only socket (/tmp/mini_stats.sock) and
 *     explicit RAM report (/tmp/mini_stats_last.txt).
 *   - Never enables vmost debug-filter hooks.
 *   - Supports --ctl <CMD> POSIX AF_UNIX client fast-path (no BusyBox nc -U).
 *   - Supports --mock <idle|boost|ign_off> for offline development/testing.
 */
#define _POSIX_C_SOURCE 200809L
#include "stats_ipc.h"
#include "stats_proto.h"
#include "stats_state.h"
#ifndef STATS_NO_VMOST
#include "vmost_api.h"
#endif

#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static volatile sig_atomic_t g_running = 1;

static void on_sig(int sig) {
    (void)sig;
    g_running = 0;
}

static void worker_sleep_ms(void *ctx, unsigned ms) {
    (void)ctx;
    while (g_running && poll(NULL, 0, (int)ms) < 0 && errno == EINTR) {
    }
}

static uint64_t worker_now_ms(void *ctx) {
    (void)ctx;
    return stats_mono_ms();
}

/* ---------- Live MOST 0x06/0xF0 Transport ---------- */
typedef struct {
    int connected;
    int shadow_ok;
    int fd;
    uint8_t want_ecu;
    const uint8_t *want;
    size_t want_len;
    uint8_t got[4096];
    int got_len;       /* >0 reply, -2 NRC, -4 busy, 0 none */
    uint8_t got_nrc;
} MostWorkerCtx;

#ifndef STATS_NO_VMOST
static void most_on_msg(const VMost_Msg_t *msg, void *user_data) {
    MostWorkerCtx *ctx = (MostWorkerCtx *)user_data;
    const uint8_t *inner = NULL;
    size_t inner_len = 0;
    uint8_t ecu_rx = 0;
    uint8_t nrc = 0;
    int pr;
    size_t echo;

    if (!ctx || !msg || !ctx->want || msg->fblock_id != STATS_MOST_FBLOCK ||
        msg->func_id != STATS_MOST_FKT || !msg->data || msg->data_len == 0) {
        return;
    }
    pr = stats_most_parse(msg->data, msg->data_len, &ecu_rx, &inner, &inner_len, &nrc);
    if (pr == STATS_ERR_NRC) {
        if (nrc == 0x78u) return;
        ctx->got_nrc = nrc;
        ctx->got_len = (nrc == 0x21u) ? STATS_ERR_BUSY : STATS_ERR_NRC;
        return;
    }
    if (pr != 1 || inner_len < 1u) {
        return;
    }
    if (ecu_rx != ctx->want_ecu) {
        return;
    }
    if (inner_len >= 3u && inner[0] == 0x7Fu && inner[1] == ctx->want[0]) {
        if (inner[2] == 0x78u) return;
        ctx->got_nrc = inner[2];
        ctx->got_len = (inner[2] == 0x21u) ? STATS_ERR_BUSY : STATS_ERR_NRC;
        return;
    }
    if (ctx->want[0] == 0x14u) {
        echo = 0u;
    } else if (ctx->want[0] == 0x19u) {
        echo = 1u;
    } else {
        echo = ctx->want_len - 1u;
    }
    if (inner[0] != (uint8_t)(ctx->want[0] + 0x40u) || inner_len < 1u + echo ||
        (echo > 0u && memcmp(inner + 1, ctx->want + 1, echo) != 0) ||
        inner_len > sizeof(ctx->got)) {
        return;
    }
    memcpy(ctx->got, inner, inner_len);
    ctx->got_len = (int)inner_len;
}

static int most_open_ctx(MostWorkerCtx *ctx) {
    int rc;
    if (ctx->shadow_ok) return 1;
    memset(ctx, 0, sizeof(*ctx));
    ctx->fd = -1;

    rc = vmostConnect(most_on_msg, ctx, 0);
    if (rc != 0) {
        fprintf(stderr, "[mini_stats_worker] vmostConnect failed: %d (%s)\n",
                rc, vmostErrToString(rc));
        return 0;
    }
    ctx->connected = 1;
    if (vmostFileDescriptorGet(&ctx->fd) != 0 || ctx->fd < 0) {
        vmostDisconnect();
        ctx->connected = 0;
        return 0;
    }
    rc = vmostFblockShadowRegister((uint8_t)STATS_MOST_FBLOCK, (uint8_t)STATS_MOST_INST);
    if (rc != 0) {
        fprintf(stderr, "[mini_stats_worker] shadowRegister(06.F0) failed: %d (%s)\n",
                rc, vmostErrToString(rc));
        vmostDisconnect();
        ctx->connected = 0;
        ctx->fd = -1;
        return 0;
    }
    ctx->shadow_ok = 1;
    return 1;
}

static void most_close_ctx(MostWorkerCtx *ctx) {
    if (!ctx) return;
    if (ctx->shadow_ok) {
        vmostFblockShadowDeregister((uint8_t)STATS_MOST_FBLOCK, (uint8_t)STATS_MOST_INST);
        ctx->shadow_ok = 0;
    }
    if (ctx->connected) {
        vmostDisconnect();
        ctx->connected = 0;
    }
    ctx->fd = -1;
}

static int most_transport_exchange(void *vctx, uint8_t ecu,
                                   const uint8_t *req, size_t req_len,
                                   int allow_clear_flow,
                                   uint8_t *reply, size_t reply_cap,
                                   unsigned timeout_ms,
                                   uint8_t *nrc_out,
                                   unsigned *elapsed_ms_out) {
    MostWorkerCtx *ctx = (MostWorkerCtx *)vctx;
    uint8_t frame[64];
    size_t flen;
    VMost_Msg_t msg;
    uint64_t t0 = stats_mono_ms();
    uint64_t end;
    uint64_t resend_at = 0;

    if (nrc_out) *nrc_out = 0;
    if (elapsed_ms_out) *elapsed_ms_out = 0;
    if (!ctx || !ctx->shadow_ok) return STATS_ERR_LINK;

    flen = stats_most_frame(ecu, req, req_len, allow_clear_flow, frame, sizeof(frame));
    if (flen == 0) {
        return STATS_ERR_LINK;
    }

    ctx->want_ecu = ecu;
    ctx->want = req;
    ctx->want_len = req_len;
    ctx->got_len = 0;
    ctx->got_nrc = 0;

    memset(&msg, 0, sizeof(msg));
    msg.dev_addr = 0xFFFFu;
    msg.fblock_id = (uint8_t)STATS_MOST_FBLOCK;
    msg.inst_id = (uint8_t)STATS_MOST_INST;
    msg.func_id = (uint16_t)STATS_MOST_FKT;
    msg.op_type = STATS_MOST_OP_START;
    msg.data_len = (uint16_t)flen;
    msg.data = frame;
    msg.reserved_14 = 0;

    end = t0 + (timeout_ms ? timeout_ms : 2000u);
    if (vmostMostMsgSend(&msg) != 0) {
        ctx->want = NULL;
        return STATS_ERR_LINK;
    }

    while ((ctx->got_len == 0 || ctx->got_len == STATS_ERR_BUSY) && g_running) {
        uint64_t now = stats_mono_ms();
        uint64_t until;
        struct pollfd pfd;
        if (now >= end) break;

        if (ctx->got_len == STATS_ERR_BUSY) {
            if (req[0] == 0x14u) {
                break;
            }
            if (resend_at == 0) {
                resend_at = now + 60u;
            }
        }
        if (resend_at != 0 && now >= resend_at) {
            resend_at = 0;
            ctx->got_len = 0;
            if (vmostMostMsgSend(&msg) != 0) {
                ctx->want = NULL;
                return STATS_ERR_LINK;
            }
            continue;
        }
        until = (resend_at != 0 && resend_at < end) ? resend_at : end;
        pfd.fd = ctx->fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        if (poll(&pfd, 1, (int)(until - now)) > 0) {
            vmostProcessMessages();
        }
    }

    ctx->want = NULL;
    if (elapsed_ms_out) {
        uint64_t dt = stats_mono_ms() - t0;
        *elapsed_ms_out = (unsigned)dt;
    }
    if (ctx->got_len == STATS_ERR_BUSY) {
        if (nrc_out) *nrc_out = 0x21u;
        return STATS_ERR_BUSY;
    }
    if (ctx->got_len == STATS_ERR_NRC) {
        if (nrc_out) *nrc_out = ctx->got_nrc;
        return STATS_ERR_NRC;
    }
    if (ctx->got_len <= 0) {
        return STATS_ERR_TIMEOUT;
    }
    if ((size_t)ctx->got_len > reply_cap) {
        return STATS_ERR_LINK;
    }
    memcpy(reply, ctx->got, (size_t)ctx->got_len);
    return ctx->got_len;
}
#endif

/* ---------- Offline Mock Transport (--mock <idle|boost|ign_off>) ---------- */
typedef struct {
    StatsState *st;
    int         engine_running;
    uint8_t     cleared_mask;
} MockTransportCtx;

static int mock_transport_exchange(void *vctx, uint8_t ecu,
                                   const uint8_t *req, size_t req_len,
                                   int allow_clear_flow,
                                   uint8_t *reply, size_t reply_cap,
                                   unsigned timeout_ms,
                                   uint8_t *nrc_out,
                                   unsigned *elapsed_ms_out) {
    MockTransportCtx *m = (MockTransportCtx *)vctx;
    uint8_t dummy_frame[64];
    int idx = stats_ecu_index_by_addr(ecu);
    (void)timeout_ms;

    if (nrc_out) *nrc_out = 0;
    if (elapsed_ms_out) *elapsed_ms_out = 45u;
    if (!m || idx < 0 || reply_cap < 16u) return STATS_ERR_LINK;

    if (stats_most_frame(ecu, req, req_len, allow_clear_flow, dummy_frame, sizeof(dummy_frame)) == 0) {
        return STATS_ERR_LINK;
    }

    if (req[0] == 0x01u && req_len == 2u) {
        if (req[1] == 0x0Cu) {
            unsigned raw = m->engine_running ? (unsigned)(m->st->rpm.val * 4.0) : 0u;
            reply[0] = 0x41u; reply[1] = 0x0Cu;
            reply[2] = (uint8_t)(raw >> 8); reply[3] = (uint8_t)(raw & 0xFFu);
            return 4;
        }
        if (req[1] == 0x0Du) {
            unsigned spd = m->engine_running ? (unsigned)m->st->speed_kmh.val : 0u;
            reply[0] = 0x41u; reply[1] = 0x0Du; reply[2] = (uint8_t)spd;
            return 3;
        }
        return STATS_ERR_NRC;
    }
    if (req[0] == 0x22u && req_len == 3u && req[1] == 0xF1u && req[2] == 0x86u) {
        reply[0] = 0x62u; reply[1] = 0xF1u; reply[2] = 0x86u; reply[3] = 0x01u;
        return 4;
    }
    if (req[0] == 0x14u && req_len == 4u) {
        m->cleared_mask |= (uint8_t)(1u << idx);
        reply[0] = 0x54u;
        return 1;
    }
    if (req[0] == 0x19u && req_len == 3u && req[1] == 0x02u) {
        reply[0] = 0x59u; reply[1] = 0x02u; reply[2] = 0xFFu;
        if (m->cleared_mask & (1u << idx)) {
            return 3;
        }
        {
            const StatsEcuState *es = &m->st->ecus[idx];
            size_t pos = 3u, k;
            for (k = 0; k < es->stored_dtcs && pos + 4u <= reply_cap; ++k) {
                reply[pos++] = (uint8_t)((es->dtcs[k].code >> 16) & 0xFFu);
                reply[pos++] = (uint8_t)((es->dtcs[k].code >> 8) & 0xFFu);
                reply[pos++] = (uint8_t)(es->dtcs[k].code & 0xFFu);
                reply[pos++] = es->dtcs[k].status;
            }
            return (int)pos;
        }
    }
    if (nrc_out) *nrc_out = 0x31u;
    return STATS_ERR_NRC;
}

typedef struct {
    StatsState    *st;
    int            mock_mode;
    MostWorkerCtx *most;
} WorkerRuntime;

static int rt_ensure_most_open(void *user) {
    WorkerRuntime *rt = (WorkerRuntime *)user;
    if (rt->mock_mode) {
        rt->st->most_connected = 1;
        return 1;
    }
#ifndef STATS_NO_VMOST
    if (most_open_ctx(rt->most)) {
        rt->st->most_connected = 1;
        return 1;
    }
#endif
    rt->st->most_connected = 0;
    return 0;
}

static void rt_close_most(void *user) {
    WorkerRuntime *rt = (WorkerRuntime *)user;
    if (!rt->mock_mode) {
#ifndef STATS_NO_VMOST
        most_close_ctx(rt->most);
#endif
    }
    rt->st->most_connected = 0;
}

static void print_usage(void) {
    printf("Usage: mini_stats_worker [options]\n"
           "  --socket <path>       Unix socket path (default %s)\n"
           "  --export <path>       RAM export path under /tmp/ (default %s)\n"
           "  --mock <scene>        Run offline mock mode (idle|boost|ign_off)\n"
           "  --ctl <CMD>           Send single command to running worker and print reply\n"
           "  --help                Show this help\n",
           STATS_DEFAULT_SOCK_PATH, STATS_DEFAULT_EXPORT_PATH);
}

int main(int argc, char **argv) {
    const char *sock_path = STATS_DEFAULT_SOCK_PATH;
    const char *export_path = STATS_DEFAULT_EXPORT_PATH;
    const char *mock_scene = NULL;
    const char *ctl_cmd = NULL;
    int i;
    int listen_fd;
    StatsState st;
    MostWorkerCtx most_ctx;
    MockTransportCtx mock_ctx;
    WorkerRuntime rt;
    StatsTransport tr;
    StatsIpcHooks hooks;
    uint64_t next_poll_ms = 0;
    int page1_polled_once = 0;

    for (i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            print_usage();
            return 0;
        } else if (strcmp(argv[i], "--socket") == 0 && i + 1 < argc) {
            sock_path = argv[++i];
        } else if (strcmp(argv[i], "--export") == 0 && i + 1 < argc) {
            export_path = argv[++i];
        } else if (strcmp(argv[i], "--mock") == 0 && i + 1 < argc) {
            mock_scene = argv[++i];
        } else if (strcmp(argv[i], "--ctl") == 0 && i + 1 < argc) {
            ctl_cmd = argv[++i];
        }
    }

    /* Fast-path --ctl client (executes before any vmost/daemon setup) */
    if (ctl_cmd) {
        char resp[16384];
        int n = stats_ipc_ctl(sock_path, ctl_cmd, resp, sizeof(resp), 2000u);
        if (n < 0) {
            fprintf(stderr, "ERR CTL_CONNECT_FAILED sock=%s\n", sock_path);
            return 1;
        }
        fwrite(resp, 1, (size_t)n, stdout);
        return 0;
    }

    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);
    signal(SIGPIPE, SIG_IGN);
    setvbuf(stdout, NULL, _IOLBF, 0);

    memset(&most_ctx, 0, sizeof(most_ctx));
    most_ctx.fd = -1;
    memset(&mock_ctx, 0, sizeof(mock_ctx));

    if (mock_scene) {
        stats_state_load_mock(&st, mock_scene, stats_mono_ms());
        st.most_connected = 0; /* Start IDLE until foregrounded! */
        mock_ctx.st = &st;
        mock_ctx.engine_running = (strcmp(mock_scene, "ign_off") != 0);
    } else {
        stats_state_init(&st);
    }

    rt.st = &st;
    rt.mock_mode = (mock_scene != NULL);
    rt.most = &most_ctx;

    memset(&tr, 0, sizeof(tr));
    tr.now_ms = worker_now_ms;
    tr.sleep_ms = worker_sleep_ms;
    if (mock_scene) {
        tr.ctx = &mock_ctx;
        tr.exchange = mock_transport_exchange;
    } else {
#ifndef STATS_NO_VMOST
        tr.ctx = &most_ctx;
        tr.exchange = most_transport_exchange;
#else
        fprintf(stderr, "ERROR: built with STATS_NO_VMOST; pass --mock <scene>\n");
        return 1;
#endif
    }

    memset(&hooks, 0, sizeof(hooks));
    hooks.ensure_most_open = rt_ensure_most_open;
    hooks.close_most = rt_close_most;
    hooks.user = &rt;
    hooks.tr = &tr;
    hooks.export_path = export_path;

    listen_fd = stats_ipc_listen(sock_path);
    if (listen_fd < 0) {
        fprintf(stderr, "[mini_stats_worker] Failed to listen on %s: %s\n",
                sock_path, strerror(errno));
        return 1;
    }

    printf("[mini_stats_worker] ready sock=%s mode=%s (IDLE, 0 MOST tx)\n",
           sock_path, mock_scene ? mock_scene : "live-most");

    while (g_running) {
        struct pollfd pfd;
        uint64_t now = stats_mono_ms();
        int timeout_ms = 200;

        if (st.active_page != STATS_PAGE_NONE && now >= st.lease_until_ms) {
            st.active_page = STATS_PAGE_NONE;
            hooks.want_disconnect_most = 1;
        }
        if (!st.polling_enabled ||
            (st.active_page == STATS_PAGE_NONE && now >= st.gauge_lease_until_ms)) {
            hooks.want_disconnect_most = 0;
            if (st.most_connected) {
                rt_close_most(&rt);
            }
        }

        pfd.fd = listen_fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        if (poll(&pfd, 1, timeout_ms) > 0 && (pfd.revents & POLLIN)) {
            while (stats_ipc_accept_once(listen_fd, &st, &hooks, stats_mono_ms()) > 0) {
            }
        }

        now = stats_mono_ms();

        if (hooks.want_scan_all && st.polling_enabled) {
            hooks.want_scan_all = 0;
            if (rt_ensure_most_open(&rt)) {
                stats_scan_all_ecus(&st, &tr);
            }
            next_poll_ms = stats_mono_ms() + 500u;
            continue;
        }

        if (!st.polling_enabled ||
            (st.active_page == STATS_PAGE_NONE && now >= st.gauge_lease_until_ms)) {
            continue;
        }
        if (now < next_poll_ms) {
            continue;
        }
        if (!rt_ensure_most_open(&rt)) {
            next_poll_ms = now + 2000u;
            continue;
        }

        if (mock_scene) {
            st.last_sample_ms = now;
            next_poll_ms = now + 500u;
            continue;
        }

        if (st.active_page == STATS_PAGE_ENGINE ||
            (st.active_page == STATS_PAGE_NONE && now < st.gauge_lease_until_ms)) {
            /* Poll live Page 1 metrics FIRST so the UI gets RPM/Boost/Oil/Rail/Battery in <0.5s
             * instead of waiting 4.4s behind the initial 6-ECU scan on cold focus. */
            if (st.active_page == STATS_PAGE_ENGINE && !st.scan_done && page1_polled_once) {
                stats_scan_all_ecus(&st, &tr);
            }
            stats_poll_page1(&st, &tr);
            page1_polled_once = 1;
            next_poll_ms = stats_mono_ms() + 450u;
        } else if (st.active_page == STATS_PAGE_FUEL_EMISS) {
            stats_poll_page2(&st, &tr);
            next_poll_ms = stats_mono_ms() + 950u;
        } else if (st.active_page == STATS_PAGE_ECUS) {
            if (!st.scan_done) {
                stats_scan_all_ecus(&st, &tr);
            }
            next_poll_ms = stats_mono_ms() + 1500u;
        } else if (st.active_page == STATS_PAGE_CONTROL) {
            uint8_t r_rpm[2] = {0x01u, 0x0Cu};
            uint8_t r_spd[2] = {0x01u, 0x0Du};
            uint8_t rep[32];
            uint8_t nrc = 0;
            unsigned ms = 0;
            double v = 0.0;
            int r = tr.exchange(tr.ctx, 0x12u, r_rpm, sizeof(r_rpm), 0, rep, sizeof(rep), 1500u, &nrc, &ms);
            if (r > 2 && rep[0] == 0x41u && rep[1] == 0x0Cu &&
                stats_decode_obd_pid(0x0Cu, rep + 2, (size_t)(r - 2), 1, &v, NULL)) {
                st.rpm.valid = 1; st.rpm.val = v;
                if (ms > 0) st.avg_latency_ms = st.avg_latency_ms ? (st.avg_latency_ms * 3u + ms) / 4u : ms;
            }
            r = tr.exchange(tr.ctx, 0x12u, r_spd, sizeof(r_spd), 0, rep, sizeof(rep), 1500u, &nrc, &ms);
            if (r > 2 && rep[0] == 0x41u && rep[1] == 0x0Du &&
                stats_decode_obd_pid(0x0Du, rep + 2, (size_t)(r - 2), 0, &v, NULL)) {
                st.speed_kmh.valid = 1; st.speed_kmh.val = v;
                if (ms > 0) st.avg_latency_ms = st.avg_latency_ms ? (st.avg_latency_ms * 3u + ms) / 4u : ms;
            }
            st.last_sample_ms = stats_mono_ms();
            next_poll_ms = st.last_sample_ms + 950u;
        }
    }

    rt_close_most(&rt);
    close(listen_fd);
    unlink(sock_path);
    printf("[mini_stats_worker] exited cleanly\n");
    return 0;
}
