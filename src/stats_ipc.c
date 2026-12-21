#define _POSIX_C_SOURCE 200809L
#include "stats_ipc.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

/* Versioned, bounded read-only feed. Each value is VALUE,AGE_MS or --.
 * The Gauge rejects values older than its own per-field threshold. */
static size_t engine_feed(const StatsState *st, uint64_t now, char *out, size_t cap) {
    struct FeedField { const char *key; const StatsMetric *metric; };
    const struct FeedField fields[] = {
        {"BOOST_BAR", &st->boost_rel_bar}, {"IAT_C", &st->iat_c},
        {"OIL_PRESS_BAR", &st->oil_press_bar}, {"BATTERY_V", &st->battery_v},
        {"RAIL_BAR", &st->rail_press_bar}, {"LAMBDA", &st->lambda_actual},
        {"AFR", &st->afr_actual}, {"TIMING_DEG", &st->ign_timing_deg},
        {"STFT_PCT", &st->stft_pct}, {"LTFT_PCT", &st->ltft_pct},
        {"MAF_GPS", &st->maf_gps}, {"LOAD_PCT", &st->load_pct},
        {"RON", &st->fuel_ron}
    };
    size_t i, used = 0;
    int n = snprintf(out, cap, "OK ENGINE_FEED V=1 POLLING=%d MOCK=%d MOST=%d\n",
                     st->polling_enabled, st->mock_mode, st->most_connected);
    if (n < 0 || (size_t)n >= cap) return 0;
    used = (size_t)n;
    for (i = 0; i < sizeof(fields)/sizeof(fields[0]); ++i) {
        const StatsMetric *m = fields[i].metric;
        if (m->valid && m->updated_ms && now >= m->updated_ms && isfinite(m->val))
            n = snprintf(out + used, cap - used, "%s=%.4f,%llu\n", fields[i].key,
                         m->val, (unsigned long long)(now - m->updated_ms));
        else n = snprintf(out + used, cap - used, "%s=--\n", fields[i].key);
        if (n < 0 || (size_t)n >= cap - used) return 0;
        used += (size_t)n;
    }
    return used;
}

static int write_all_fd(int fd, const char *buf, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = write(fd, buf + sent, len - sent);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) return -1;
        sent += (size_t)n;
    }
    return 0;
}

static int export_ram_report(const StatsState *st, const char *path) {
    char report[8192];
    char tmp_path[256];
    size_t n;
    int fd;

    if (!path || strncmp(path, "/tmp/", 5) != 0) {
        return -1; /* Strict RAM-only safety: never write outside /tmp/ */
    }
    n = stats_format_report(st, report, sizeof(report));
    if (n == 0) {
        return -1;
    }
    if (snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", path) >= (int)sizeof(tmp_path)) {
        return -1;
    }
    fd = open(tmp_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) {
        return -1;
    }
    if (write_all_fd(fd, report, n) != 0) {
        close(fd);
        unlink(tmp_path);
        return -1;
    }
    close(fd);
    if (rename(tmp_path, path) != 0) {
        unlink(tmp_path);
        return -1;
    }
    return 0;
}

static int parse_ecu_hex(const char *s, uint8_t *ecu_out) {
    char *end = NULL;
    unsigned long v;
    if (!s || !*s) return 0;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        s += 2;
    }
    if (!isxdigit((unsigned char)s[0])) return 0;
    v = strtoul(s, &end, 16);
    if (!end || (*end != '\0' && !isspace((unsigned char)*end)) || v > 0xFFul) {
        return 0;
    }
    if (ecu_out) *ecu_out = (uint8_t)v;
    return 1;
}

int stats_ipc_listen(const char *sock_path) {
    struct sockaddr_un addr;
    int fd;

    if (!sock_path || !sock_path[0] || strlen(sock_path) >= sizeof(addr.sun_path)) {
        return -1;
    }
    fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;

    if (fcntl(fd, F_SETFL, O_NONBLOCK) != 0) {
        close(fd);
        return -1;
    }
    unlink(sock_path);
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, sock_path, sizeof(addr.sun_path) - 1u);

    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0 ||
        listen(fd, 8) != 0) {
        close(fd);
        return -1;
    }
    chmod(sock_path, 0666);
    return fd;
}

int stats_ipc_ctl(const char *sock_path, const char *cmd,
                  char *out, size_t out_cap, unsigned timeout_ms) {
    struct sockaddr_un addr;
    struct timeval tv;
    int fd;
    char req[256];
    int rlen;
    size_t total = 0;

    if (!sock_path || !cmd || !out || out_cap < 2u ||
        strlen(sock_path) >= sizeof(addr.sun_path)) {
        return -1;
    }
    out[0] = '\0';

    fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;

    if (timeout_ms == 0) timeout_ms = 500u;
    tv.tv_sec = (time_t)(timeout_ms / 1000u);
    tv.tv_usec = (suseconds_t)((timeout_ms % 1000u) * 1000u);
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, sock_path, sizeof(addr.sun_path) - 1u);

    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(fd);
        return -1;
    }

    rlen = snprintf(req, sizeof(req), "%s\n", cmd);
    if (rlen <= 0 || rlen >= (int)sizeof(req)) {
        close(fd);
        return -1;
    }
    {
        size_t sent = 0;
        while (sent < (size_t)rlen) {
            ssize_t n = send(fd, req + sent, (size_t)rlen - sent, MSG_NOSIGNAL);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) {
                close(fd);
                return -1;
            }
            sent += (size_t)n;
        }
    }

    while (total + 1u < out_cap) {
        ssize_t n = recv(fd, out + total, out_cap - 1u - total, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        total += (size_t)n;
    }
    out[total] = '\0';
    close(fd);
    return (int)total;
}

size_t stats_ipc_dispatch(StatsState *st, StatsIpcHooks *hooks,
                          const char *line, uint64_t now_ms,
                          char *out, size_t out_cap) {
    char buf[256];
    size_t len;

    if (!st || !line || !out || out_cap < 32u) return 0;

    strncpy(buf, line, sizeof(buf) - 1u);
    buf[sizeof(buf) - 1u] = '\0';
    len = strlen(buf);
    while (len > 0 && (buf[len - 1u] == '\r' || buf[len - 1u] == '\n' || buf[len - 1u] == ' ')) {
        buf[--len] = '\0';
    }

    if (strcmp(buf, "PING") == 0) {
        return (size_t)snprintf(out, out_cap, "PONG\n");
    }

    if (strcmp(buf, "GET_SNAPSHOT") == 0) {
        if (st->active_page >= STATS_PAGE_ENGINE && st->active_page <= STATS_PAGE_CONTROL) {
            st->lease_until_ms = now_ms + STATS_LEASE_TIMEOUT_MS;
        }
        len = stats_serialize_snapshot(st, now_ms, out, out_cap);
        if (len == 0) {
            return (size_t)snprintf(out, out_cap, "ERR SNAPSHOT_OVERFLOW\n");
        }
        return len;
    }

    if (strcmp(buf, "GET_ENGINE_FEED") == 0) {
        /* Never change MINI Stats' active page or its polling master switch. */
        if (st->polling_enabled) st->gauge_lease_until_ms = now_ms + STATS_GAUGE_LEASE_MS;
        len = engine_feed(st, now_ms, out, out_cap);
        return len ? len : (size_t)snprintf(out, out_cap, "ERR FEED_OVERFLOW\n");
    }
    if (strcmp(buf, "RELEASE_ENGINE_FEED") == 0) {
        st->gauge_lease_until_ms = 0;
        return (size_t)snprintf(out, out_cap, "OK RELEASED\n");
    }

    if (strncmp(buf, "SET_PAGE ", 9) == 0) {
        const char *arg = buf + 9;
        while (*arg == ' ') arg++;
        if (strcmp(arg, "NONE") == 0 || strcmp(arg, "-1") == 0) {
            st->active_page = STATS_PAGE_NONE;
            st->lease_until_ms = 0;
            if (hooks) hooks->want_disconnect_most = 1;
            return (size_t)snprintf(out, out_cap, "OK PAGE=NONE\n");
        } else if (arg[0] >= '0' && arg[0] <= '3' && arg[1] == '\0') {
            int pg = arg[0] - '0';
            st->active_page = pg;
            st->lease_until_ms = now_ms + STATS_LEASE_TIMEOUT_MS;
            if (hooks) hooks->want_disconnect_most = 0;
            return (size_t)snprintf(out, out_cap, "OK PAGE=%d\n", pg);
        }
        return (size_t)snprintf(out, out_cap, "ERR BAD_PAGE\n");
    }

    if (strncmp(buf, "SET_POLLING ", 12) == 0) {
        const char *arg = buf + 12;
        while (*arg == ' ') arg++;
        if (strcmp(arg, "0") == 0) {
            st->polling_enabled = 0;
            st->gauge_lease_until_ms = 0;
            memset(&st->clear_pending, 0, sizeof(st->clear_pending));
            if (hooks) hooks->want_disconnect_most = 1;
            return (size_t)snprintf(out, out_cap, "OK POLLING=0\n");
        } else if (strcmp(arg, "1") == 0) {
            st->polling_enabled = 1;
            if (st->active_page >= STATS_PAGE_ENGINE && st->active_page <= STATS_PAGE_CONTROL) {
                st->lease_until_ms = now_ms + STATS_LEASE_TIMEOUT_MS;
            }
            if (hooks) hooks->want_disconnect_most = 0;
            return (size_t)snprintf(out, out_cap, "OK POLLING=1\n");
        }
        return (size_t)snprintf(out, out_cap, "ERR BAD_POLLING\n");
    }

    if (strcmp(buf, "SCAN_ALL") == 0) {
        if (!st->polling_enabled) {
            return (size_t)snprintf(out, out_cap, "ERR POLLING_DISABLED\n");
        }
        st->lease_until_ms = now_ms + STATS_LEASE_TIMEOUT_MS;
        if (hooks) hooks->want_scan_all = 1;
        return (size_t)snprintf(out, out_cap, "OK SCAN_QUEUED\n");
    }

    if (strncmp(buf, "CLEAR_PREPARE ", 14) == 0) {
        uint8_t ecu = 0;
        char token[16];
        StatsInterlockCode code;
        if (!parse_ecu_hex(buf + 14, &ecu)) {
            return (size_t)snprintf(out, out_cap, "ERR BAD_ECU\n");
        }
        if (!st->polling_enabled) {
            return (size_t)snprintf(out, out_cap, "ERR POLLING_DISABLED\n");
        }
        if (hooks && hooks->ensure_most_open && !hooks->ensure_most_open(hooks->user)) {
            return (size_t)snprintf(out, out_cap, "ERR MOST_UNAVAILABLE\n");
        }
        st->lease_until_ms = now_ms + STATS_LEASE_TIMEOUT_MS + STATS_CLEAR_TOKEN_TTL_MS;
        code = stats_clear_prepare(st, hooks ? hooks->tr : NULL, ecu, token, sizeof(token));
        if (code != STATS_INTERLOCK_OK) {
            return (size_t)snprintf(out, out_cap, "ERR %s\n", stats_interlock_str(code));
        }
        return (size_t)snprintf(out, out_cap, "OK TOKEN=%s ECU=0x%02X TTL=%u\n",
                                token, ecu, STATS_CLEAR_TOKEN_TTL_MS);
    }

    if (strncmp(buf, "CLEAR_CONFIRM ", 14) == 0) {
        uint8_t ecu = 0;
        const char *p = buf + 14;
        const char *tok;
        StatsInterlockCode code;
        while (*p == ' ') p++;
        if (!parse_ecu_hex(p, &ecu)) {
            return (size_t)snprintf(out, out_cap, "ERR BAD_ECU\n");
        }
        while (*p && !isspace((unsigned char)*p)) p++;
        while (*p == ' ') p++;
        tok = p;
        if (!*tok) {
            return (size_t)snprintf(out, out_cap, "ERR MISSING_TOKEN\n");
        }
        if (hooks && hooks->ensure_most_open && !hooks->ensure_most_open(hooks->user)) {
            return (size_t)snprintf(out, out_cap, "ERR MOST_UNAVAILABLE\n");
        }
        st->lease_until_ms = now_ms + STATS_LEASE_TIMEOUT_MS;
        code = stats_clear_confirm(st, hooks ? hooks->tr : NULL, ecu, tok);
        if (code != STATS_INTERLOCK_OK) {
            return (size_t)snprintf(out, out_cap, "ERR %s\n", stats_interlock_str(code));
        }
        if (st->last_clear.success) {
            return (size_t)snprintf(out, out_cap, "OK CLEARED ECU=0x%02X BEFORE=%zu AFTER=%zu EXT=%d\n",
                                    ecu, st->last_clear.dtcs_before, st->last_clear.dtcs_after,
                                    st->last_clear.used_ext_session);
        }
        return (size_t)snprintf(out, out_cap, "ERR CLEAR_FAILED ECU=0x%02X CODE=%d NRC=0x%02X\n",
                                ecu, st->last_clear.err_code, st->last_clear.nrc);
    }

    if (strcmp(buf, "EXPORT_RAM") == 0) {
        const char *path = (hooks && hooks->export_path) ? hooks->export_path : STATS_DEFAULT_EXPORT_PATH;
        if (export_ram_report(st, path) == 0) {
            return (size_t)snprintf(out, out_cap, "OK PATH=%s\n", path);
        }
        return (size_t)snprintf(out, out_cap, "ERR EXPORT_FAILED\n");
    }

    return (size_t)snprintf(out, out_cap, "ERR UNKNOWN_CMD\n");
}

int stats_ipc_accept_once(int listen_fd, StatsState *st,
                          StatsIpcHooks *hooks, uint64_t now_ms) {
    int cfd;
    struct timeval tv;
    char req[256];
    char resp[16384];
    size_t got = 0;
    size_t rlen;

    if (listen_fd < 0) return -1;
    cfd = accept(listen_fd, NULL, NULL);
    if (cfd < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
            return 0;
        }
        return -1;
    }

    tv.tv_sec = 0;
    tv.tv_usec = 200000;
    setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(cfd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    while (got + 1u < sizeof(req)) {
        ssize_t n = recv(cfd, req + got, sizeof(req) - 1u - got, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        got += (size_t)n;
        req[got] = '\0';
        if (strchr(req, '\n') != NULL) break;
    }
    req[got] = '\0';

    rlen = stats_ipc_dispatch(st, hooks, req, now_ms, resp, sizeof(resp));
    if (rlen > 0) {
        size_t sent = 0;
        while (sent < rlen) {
            ssize_t n = send(cfd, resp + sent, rlen - sent, MSG_NOSIGNAL);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
            sent += (size_t)n;
        }
    }
    close(cfd);
    return 1;
}
