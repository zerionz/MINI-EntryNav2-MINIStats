// libMiniStatsApp.so - Native EntryNav2 RHMI PluginApp for MINI Stats (2021 MINI F56 JCW).
//
// Architecture & Safety Invariants:
//   1. Pure MOST architecture (zero CDS subscription, zero MOST I/O inside HmiMain3D).
//   2. Strictly bounded non-blocking AF_UNIX IPC (<= 25 ms on HmiMain3D thread);
//      live clear-interlock / clear-confirm IPC runs on a dedicated helper pthread and
//      hands results back to the HmiMain3D dispatcher thread (never calls bmw::PluginApp
//      off the dispatcher thread).
//   3. Zero background wakeups & zero MOST frames when unfocused (sends SET_PAGE NONE).
//   4. Dirty-diff PNG & list caching (FNV-1a hashes) skips redundant renders & Etch RPCs.
//   5. No synchronous updateModel() inside onInit(); deferred +1500 ms Runnable + 120 s crash-guard.
#include <dlfcn.h>
#include <new>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "bmw_framework.hpp"
#include "stats_client.hpp"
#include "stats_draw.hpp"
#include "stats_dtc_dict.hpp"
#include "stats_ids.hpp"
#include "stats_png.hpp"
#include "stats_storage.hpp"

#define MSTATS_APP_VERSION "0.3.0 EntryNav2"

namespace mstats {

// Compile-time check for EntryNav2 bmw::Image placement storage (28 bytes actual, 64 bytes reserved).
typedef char mstats_check_image_size[
    (sizeof(bmw::Image) >= 28 && sizeof(bmw::Image) <= 16 * sizeof(void*)) ? 1 : -1
];

// UTF-8 -> NUL-terminated UTF-16LE (BMP) for bmw::BasicString<unsigned short>.
inline size_t utf8ToUtf16(const char* src, unsigned short* dst, size_t cap) {
    if (!dst || cap == 0) return 0;
    size_t out = 0;
    if (!src) {
        dst[0] = 0;
        return 0;
    }
    const unsigned char* p = reinterpret_cast<const unsigned char*>(src);
    while (*p && out + 1 < cap) {
        unsigned cp = 0;
        if (*p < 0x80) {
            cp = *p++;
        } else if ((*p & 0xE0) == 0xC0 && p[1]) {
            cp = (static_cast<unsigned>(p[0] & 0x1F) << 6) |
                 static_cast<unsigned>(p[1] & 0x3F);
            p += 2;
        } else if ((*p & 0xF0) == 0xE0 && p[1] && p[2]) {
            cp = (static_cast<unsigned>(p[0] & 0x0F) << 12) |
                 (static_cast<unsigned>(p[1] & 0x3F) << 6) |
                 static_cast<unsigned>(p[2] & 0x3F);
            p += 3;
        } else if ((*p & 0xF8) == 0xF0 && p[1] && p[2] && p[3]) {
            cp = '?';
            p += 4;
        } else {
            cp = '?';
            p += 1;
        }
        dst[out++] = static_cast<unsigned short>(cp <= 0xFFFF ? cp : '?');
    }
    dst[out] = 0;
    return out;
}

enum { kMaxDtcListRows = kMaxDtcsPerEcu + 1 };

struct DtcListRow {
    char col0[64];  // HeaderAndDetail Text1 (left bold): index + 6-hex code
    char col1[48];  // HeaderAndDetail Text2 (right tag): status badge + hex status
    char col2[160]; // HeaderAndDetail Text3 (row 2):     verified Chinese description or fallback
};

struct ModelSink {
    void* ctx;
    void (*setImage)(void* ctx, unsigned modelId, const unsigned char* png, unsigned size);
    void (*setBool)(void* ctx, unsigned modelId, bool value);
    void (*setData)(void* ctx, unsigned modelId, const char* text);
    void (*setList)(void* ctx, unsigned modelId, const DtcListRow* rows, unsigned count);
    void (*triggerEvent)(void* ctx, unsigned eventId);
};

inline void translateWorkerError(const char* resp, char* out, size_t cap) {
    if (!resp || !resp[0]) {
        snprintf(out, cap, "Failed: diagnostic worker not responding");
    } else if (strstr(resp, "ENGINE_RUNNING") != NULL) {
        snprintf(out, cap, "Clear denied: stop engine, leave ignition on (0 RPM)");
    } else if (strstr(resp, "VEHICLE_MOVING") != NULL) {
        snprintf(out, cap, "Clear denied: stop vehicle and select Park");
    } else if (strstr(resp, "ECU_PROGRAMMING") != NULL || strstr(resp, "PROGRAMMING_SESSION") != NULL) {
        snprintf(out, cap, "Clear denied: ECU in programming session (0x02)");
    } else if (strstr(resp, "POLLING_DISABLED") != NULL) {
        snprintf(out, cap, "Denied: enable MOST polling first");
    } else if (strstr(resp, "TOKEN_EXPIRED") != NULL) {
        snprintf(out, cap, "Clear cancelled: token expired (15s); start again");
    } else if (strstr(resp, "TOKEN_MISMATCH") != NULL || strstr(resp, "MISSING_TOKEN") != NULL ||
               strstr(resp, "NO_PENDING_TOKEN") != NULL) {
        snprintf(out, cap, "Clear cancelled: invalid token; start again");
    } else if (strstr(resp, "MOST_UNAVAILABLE") != NULL) {
        snprintf(out, cap, "Clear failed: MOST diagnostics unavailable");
    } else if (strstr(resp, "INTERLOCK_UNREADABLE") != NULL || strstr(resp, "LIVE_READ_FAIL") != NULL) {
        snprintf(out, cap, "Clear denied: live RPM/speed interlock check failed");
    } else if (strstr(resp, "CLEAR_FAILED") != NULL) {
        const char* pn = strstr(resp, "NRC=");
        if (pn) {
            char nrcStr[12];
            snprintf(nrcStr, sizeof(nrcStr), "%.6s", pn + 4);
            size_t nl = strlen(nrcStr);
            while (nl > 0 && (nrcStr[nl - 1] == '\r' || nrcStr[nl - 1] == '\n' || nrcStr[nl - 1] == ' ')) {
                nrcStr[--nl] = '\0';
            }
            if (strcmp(nrcStr, "0x00") != 0) {
                snprintf(out, cap, "Clear denied by ECU (NRC %s)", nrcStr);
            } else {
                snprintf(out, cap, "Clear failed: ECU timeout (not blindly retried)");
            }
        } else {
            snprintf(out, cap, "Clear failed: ECU communication error (not retried)");
        }
    } else {
        // Strip trailing CR/LF
        char clean[96];
        snprintf(clean, sizeof(clean), "%s", resp);
        size_t n = strlen(clean);
        while (n > 0 && (clean[n - 1] == '\r' || clean[n - 1] == '\n')) clean[--n] = '\0';
        snprintf(out, cap, "Operation incomplete: %s", clean);
    }
}

enum AsyncOpKind {
    kAsyncNone = 0,
    kAsyncClearPrepare = 1,
    kAsyncClearConfirm = 2
};

// Reusable render scratch buffers (allocated lazily on first frame, freed on finalize).
struct RenderBuffers {
    unsigned char* rgba;
    unsigned char* png;
    PngEncoder     encoder;

    RenderBuffers() : rgba(NULL), png(NULL) {}
    ~RenderBuffers() { release(); }

    bool ensure() {
        if (!rgba) {
            rgba = static_cast<unsigned char*>(malloc(static_cast<size_t>(kCanvasW) * kCanvasH * 4u));
        }
        if (!png) {
            png = static_cast<unsigned char*>(malloc(static_cast<size_t>(kMaxPng)));
        }
        return rgba != NULL && png != NULL;
    }

    void release() {
        encoder.release();
        if (rgba) { free(rgba); rgba = NULL; }
        if (png)  { free(png);  png  = NULL; }
    }
};

// Pure UI/controller logic separated from bmw::PluginApp for full C++98 host testing.
class Controller {
public:
    enum { kDynSlotCount = 8 };

    StatsSnapshot snap;
    unsigned      focusedState;     // 0 = background; 10 = toolbar canvas; 14/15/16 = Control/Confirm/DtcDetail
    int           activeCanvasPage; // 0..3 selected via left curved icon rail or OPTION menu
    long          initAtSec;
    bool          stableMarked;
    char          dataDir[192];
    char          sockPath[128];

    // Snapshot / offline grace & unfocus debounce state
    int           missStreak;
    uint64_t      scanGraceUntilMs;
    bool          unfocusPending;
    uint64_t      unfocusAtMs;

    // Dirty-diff model caches
    bool          imgValid;
    int           imgLastPage;
    uint32_t      imgHash;
    bool          boolCacheValid;
    bool          cachedPolling;
    bool          forcePollingBool;
    char          cachedDyn[kDynSlotCount][160];
    bool          dynValid[kDynSlotCount];
    bool          listCacheValid;
    uint32_t      listCacheHash;

    // Two-step Clear-DTC state
    char          pendingToken[24];
    uint8_t       pendingEcuAddr;
    uint64_t      pendingExpireMs;
    unsigned      clearReturnEvent;
    char          receiptMsg[140];
    char          dtcNote[140];
    bool          dtcScanNotePending;

    // Async clear IPC (helper pthread, NEVER touches bmw::PluginApp)
    pthread_mutex_t asyncMu;
    bool            asyncRunning;
    bool            asyncDone;
    bool            asyncJoined;
    pthread_t       asyncThread;
    AsyncOpKind     asyncOp;
    uint8_t         asyncEcu;
    char            asyncCmd[96];
    char            asyncResp[512];
    bool            asyncOk;
    bool            syncAsyncForTest; // host tests may execute async ops inline deterministically

    RenderBuffers   rbuf;

    Controller() {
        pthread_mutex_init(&asyncMu, NULL);
        resetPaths(MSTATS_DATA_DIR, kStatsSockPath);
        focusedState = 0;
        activeCanvasPage = 0;
        initAtSec = -1;
        stableMarked = false;
        missStreak = 0;
        scanGraceUntilMs = 0;
        unfocusPending = false;
        unfocusAtMs = 0;
        pendingToken[0] = '\0';
        pendingEcuAddr = 0;
        pendingExpireMs = 0;
        clearReturnEvent = kEvFocusControl;
        snprintf(receiptMsg, sizeof(receiptMsg), "No clear this ignition cycle / single ECU, two-step confirmation");
        dtcNote[0] = '\0';
        dtcScanNotePending = false;
        asyncRunning = false;
        asyncDone = false;
        asyncJoined = true;
        asyncOp = kAsyncNone;
        asyncEcu = 0;
        asyncCmd[0] = '\0';
        asyncResp[0] = '\0';
        asyncOk = false;
        syncAsyncForTest = false;
        invalidateCaches();
    }

    ~Controller() {
        joinAsyncIfNeeded();
        rbuf.release();
        pthread_mutex_destroy(&asyncMu);
    }

    void resetPaths(const char* dir, const char* sock) {
        snprintf(dataDir, sizeof(dataDir), "%s", dir ? dir : MSTATS_DATA_DIR);
        snprintf(sockPath, sizeof(sockPath), "%s", sock ? sock : kStatsSockPath);
    }

    void invalidateCaches() {
        imgValid = false;
        imgLastPage = -1;
        imgHash = 0;
        boolCacheValid = false;
        cachedPolling = true;
        forcePollingBool = false;
        for (int i = 0; i < kDynSlotCount; ++i) {
            dynValid[i] = false;
            cachedDyn[i][0] = '\0';
        }
        listCacheValid = false;
        listCacheHash = 0;
    }

    void onInitDone() {
        initAtSec = monoSec();
        stableMarked = false;
        invalidateCaches();
    }

    void markStableIfDue() {
        if (stableMarked || initAtSec < 0) return;
        if (monoSec() - initAtSec >= kStableAfterS) {
            crashGuardClear(dataDir);
            stableMarked = true;
            mlog(dataDir, "marked stable after %lds uptime", kStableAfterS);
        }
    }

    int stateToWorkerPage(unsigned stateId) const {
        switch (stateId) {
        case kStateMain:       return (activeCanvasPage >= 0 && activeCanvasPage <= 3) ? activeCanvasPage : 0;
        case kStateControl:    return 3;
        case kStateConfirmClr: return 3;
        case kStateDtcDetail:  return 3;
        default:               return -1;
        }
    }

    bool isAsyncBusy() {
        pthread_mutex_lock(&asyncMu);
        bool busy = asyncRunning || asyncDone;
        pthread_mutex_unlock(&asyncMu);
        return busy;
    }

    unsigned nextTimerDelayMs() {
        if (isAsyncBusy()) return 150;
        if (focusedState == 0) {
            return unfocusPending ? 350 : 0; // 350ms intra-app debounce, then ZERO background polling!
        }
        if (focusedState == kStateMain && activeCanvasPage == 0) return 500;
        return 1000;
    }

    void clearPendingToken() {
        pendingToken[0] = '\0';
        pendingEcuAddr = 0;
        pendingExpireMs = 0;
    }

    unsigned effectiveReturnEvent() const {
        return (clearReturnEvent == kEvFocusDtcDetail) ? kEvFocusDtcDetail : kEvFocusControl;
    }

    bool sendQuick(const char* cmd, char* resp, size_t cap) {
        return sendWorkerCmd(sockPath, cmd, resp, cap, 25);
    }

    void sendSetPage(int workerPage) {
        char cmd[32];
        char resp[128];
        if (workerPage < 0) snprintf(cmd, sizeof(cmd), "SET_PAGE NONE\n");
        else snprintf(cmd, sizeof(cmd), "SET_PAGE %d\n", workerPage);
        sendQuick(cmd, resp, sizeof(resp));
    }

    void refreshSnapshot() {
        char resp[16384];
        if (sendQuick("GET_SNAPSHOT\n", resp, sizeof(resp))) {
            StatsSnapshot parsed;
            parsed.selectedEcuIdx = snap.selectedEcuIdx;
            if (parseSnapshotText(resp, parsed)) {
                snap = parsed;
                missStreak = 0;
                if (!snap.scanInProgress) {
                    scanGraceUntilMs = 0;
                }
                return;
            }
        }
        ++missStreak;
        uint64_t now = monoMsNow();
        if (now < scanGraceUntilMs && snap.workerOnline) {
            // Worker is busy in 4.4s 6-ECU scan; keep last good snapshot & show scanning state
            snap.scanInProgress = true;
            return;
        }
        if (missStreak >= 3 || !snap.workerOnline) {
            int sel = snap.selectedEcuIdx;
            snap.clear();
            snap.selectedEcuIdx = sel;
            snap.workerOnline = false;
        }
    }

    static void* asyncThreadMain(void* arg) {
        Controller* self = static_cast<Controller*>(arg);
        char cmd[96];
        char sock[128];
        AsyncOpKind op = kAsyncNone;
        pthread_mutex_lock(&self->asyncMu);
        snprintf(cmd, sizeof(cmd), "%s", self->asyncCmd);
        snprintf(sock, sizeof(sock), "%s", self->sockPath);
        op = self->asyncOp;
        pthread_mutex_unlock(&self->asyncMu);

        int timeoutMs = (op == kAsyncClearConfirm) ? 12000 : 6000;
        char resp[512];
        bool ok = sendWorkerCmd(sock, cmd, resp, sizeof(resp), timeoutMs);

        pthread_mutex_lock(&self->asyncMu);
        self->asyncOk = ok;
        snprintf(self->asyncResp, sizeof(self->asyncResp), "%s", ok ? resp : "");
        self->asyncRunning = false;
        self->asyncDone = true;
        pthread_mutex_unlock(&self->asyncMu);
        return NULL;
    }

    void joinAsyncIfNeeded() {
        pthread_t th;
        bool needJoin = false;
        pthread_mutex_lock(&asyncMu);
        if (!asyncJoined) {
            th = asyncThread;
            asyncJoined = true;
            needJoin = true;
        }
        pthread_mutex_unlock(&asyncMu);
        if (needJoin) {
            pthread_join(th, NULL);
        }
    }

    bool startAsyncOp(AsyncOpKind op, uint8_t ecu, const char* cmd, const ModelSink& sink) {
        pthread_mutex_lock(&asyncMu);
        if (asyncRunning) {
            pthread_mutex_unlock(&asyncMu);
            return false;
        }
        if (!asyncJoined) {
            pthread_t prev = asyncThread;
            asyncJoined = true;
            pthread_mutex_unlock(&asyncMu);
            pthread_join(prev, NULL);
            pthread_mutex_lock(&asyncMu);
        }
        asyncOp = op;
        asyncEcu = ecu;
        snprintf(asyncCmd, sizeof(asyncCmd), "%s", cmd);
        asyncResp[0] = '\0';
        asyncOk = false;
        asyncDone = false;

        if (syncAsyncForTest) {
            asyncRunning = true;
            pthread_mutex_unlock(&asyncMu);
            asyncThreadMain(this);
            pollAsyncCompletion(sink);
            return true;
        }

        asyncRunning = true;
        if (pthread_create(&asyncThread, NULL, &Controller::asyncThreadMain, this) != 0) {
            asyncRunning = false;
            pthread_mutex_unlock(&asyncMu);
            snprintf(receiptMsg, sizeof(receiptMsg), "Failed: cannot start verification thread");
            if (effectiveReturnEvent() == kEvFocusDtcDetail) {
                snprintf(dtcNote, sizeof(dtcNote), "%s", receiptMsg);
                pushDtcDetailModels(sink);
            }
            pushControlModels(sink);
            return false;
        }
        asyncJoined = false;
        pthread_mutex_unlock(&asyncMu);
        return true;
    }

    void pollAsyncCompletion(const ModelSink& sink) {
        AsyncOpKind op = kAsyncNone;
        uint8_t ecu = 0;
        bool ok = false;
        char resp[512];
        resp[0] = '\0';

        pthread_mutex_lock(&asyncMu);
        if (!asyncDone) {
            pthread_mutex_unlock(&asyncMu);
            return;
        }
        op = asyncOp;
        ecu = asyncEcu;
        ok = asyncOk;
        snprintf(resp, sizeof(resp), "%s", asyncResp);
        asyncDone = false;
        asyncOp = kAsyncNone;
        pthread_mutex_unlock(&asyncMu);

        // Reclaim finished helper pthread stack immediately instead of waiting for next op
        joinAsyncIfNeeded();

        if (op == kAsyncClearPrepare) {
            const char* tokPos = ok ? strstr(resp, "OK TOKEN=") : NULL;
            if (tokPos) {
                tokPos += 9;
                size_t k = 0;
                while (tokPos[k] && tokPos[k] != ' ' && tokPos[k] != '\r' &&
                       tokPos[k] != '\n' && k + 1 < sizeof(pendingToken)) {
                    pendingToken[k] = tokPos[k];
                    ++k;
                }
                pendingToken[k] = '\0';
                pendingEcuAddr = ecu;
                pendingExpireMs = monoMsNow() + 14500ULL;
                snprintf(receiptMsg, sizeof(receiptMsg), "Interlock passed: confirm clear within 15 seconds");
                dtcNote[0] = '\0';
                pushControlModels(sink);
                if (sink.triggerEvent) sink.triggerEvent(sink.ctx, kEvFocusConfirm);
            } else {
                clearPendingToken();
                translateWorkerError(ok ? resp : "", receiptMsg, sizeof(receiptMsg));
                if (effectiveReturnEvent() == kEvFocusDtcDetail) {
                    snprintf(dtcNote, sizeof(dtcNote), "%s", receiptMsg);
                    pushDtcDetailModels(sink);
                }
                pushControlModels(sink);
            }
        } else if (op == kAsyncClearConfirm) {
            clearPendingToken();
            if (ok && strncmp(resp, "OK CLEARED", 10) == 0) {
                unsigned before = 0, after = 0;
                const char* pb = strstr(resp, "BEFORE=");
                const char* pa = strstr(resp, "AFTER=");
                if (pb) before = static_cast<unsigned>(strtoul(pb + 7, NULL, 10));
                if (pa) after = static_cast<unsigned>(strtoul(pa + 6, NULL, 10));
                int idx = ecuIndexByAddr(ecu);
                const char* nm = (idx >= 0) ? snap.ecus[idx].name : "ECU";
                snprintf(receiptMsg, sizeof(receiptMsg),
                         "Clear OK: %s (0x%02X) %u -> %u codes (reread verified)",
                         nm, ecu, before, after);
            } else {
                translateWorkerError(ok ? resp : "", receiptMsg, sizeof(receiptMsg));
            }
            unsigned retEv = effectiveReturnEvent();
            if (retEv == kEvFocusDtcDetail) {
                snprintf(dtcNote, sizeof(dtcNote), "%s", receiptMsg);
                dtcScanNotePending = false;
            }
            listCacheValid = false;
            refreshSnapshot();
            pushControlModels(sink);
            if (retEv == kEvFocusDtcDetail) {
                pushDtcDetailModels(sink);
            } else {
                pushVisibleModels(sink);
            }
            if (sink.triggerEvent) sink.triggerEvent(sink.ctx, retEv);
        }
    }

    static int ecuIndexByAddr(uint8_t addr) {
        static const uint8_t kAddrs[6] = {0x12, 0x18, 0x29, 0x40, 0x60, 0x63};
        for (int i = 0; i < 6; ++i) {
            if (kAddrs[i] == addr) return i;
        }
        return -1;
    }

    void emitData(const ModelSink& sink, unsigned modelId, int slot, const char* text) {
        if (!sink.setData || slot < 0 || slot >= kDynSlotCount) return;
        if (!dynValid[slot] || strcmp(cachedDyn[slot], text) != 0) {
            snprintf(cachedDyn[slot], sizeof(cachedDyn[slot]), "%s", text);
            dynValid[slot] = true;
            sink.setData(sink.ctx, modelId, text);
        }
    }

    void emitPollingBool(const ModelSink& sink, bool v) {
        if (!sink.setBool) return;
        if (!boolCacheValid || cachedPolling != v || forcePollingBool) {
            cachedPolling = v;
            boolCacheValid = true;
            forcePollingBool = false;
            sink.setBool(sink.ctx, kModBoolPolling, v);
        }
    }

    static void fnvMix(uint32_t& h, const void* data, size_t len) {
        const unsigned char* p = static_cast<const unsigned char*>(data);
        for (size_t i = 0; i < len; ++i) {
            h ^= p[i];
            h *= 16777619u;
        }
    }

    uint32_t computeDtcListHash(int selIdx) const {
        const EcuInfo& sel = snap.ecus[selIdx];
        uint32_t h = 2166136261u;
        unsigned char flags = static_cast<unsigned char>(
            (snap.workerOnline ? 1u : 0u) |
            (snap.scanDone ? 2u : 0u) |
            (snap.scanInProgress ? 4u : 0u) |
            (sel.online ? 8u : 0u)
        );
        fnvMix(h, &flags, sizeof(flags));
        fnvMix(h, &selIdx, sizeof(selIdx));
        fnvMix(h, &sel.addr, sizeof(sel.addr));
        fnvMix(h, &sel.totalDtcs, sizeof(sel.totalDtcs));
        fnvMix(h, &sel.storedDtcs, sizeof(sel.storedDtcs));
        unsigned n = sel.storedDtcs;
        if (n > static_cast<unsigned>(kMaxDtcsPerEcu)) n = static_cast<unsigned>(kMaxDtcsPerEcu);
        if (n > 0) {
            fnvMix(h, sel.dtcs, n * sizeof(DtcItem));
        }
        return h;
    }

    void pushDtcDetailModels(const ModelSink& sink) {
        int selIdx = (snap.selectedEcuIdx >= 0 && snap.selectedEcuIdx < 6) ? snap.selectedEcuIdx : 1;
        const EcuInfo& sel = snap.ecus[selIdx];

        if (dtcScanNotePending && !snap.scanInProgress && snap.scanDone) {
            dtcScanNotePending = false;
            dtcNote[0] = '\0';
        }

        char buf[160];
        if (dtcNote[0] != '\0') {
            snprintf(buf, sizeof(buf), "%s", dtcNote);
        } else if (!snap.workerOnline) {
            snprintf(buf, sizeof(buf), "Worker disconnected / cannot clear");
        } else if (snap.scanDone && sel.online && sel.totalDtcs > 0) {
            snprintf(buf, sizeof(buf), "Clear all %s (0x%02X) DTCs (%u codes / 14 FF FF FF)...",
                     sel.name, sel.addr, sel.totalDtcs);
        } else if (snap.scanDone && sel.online) {
            snprintf(buf, sizeof(buf), "%s (0x%02X): no DTCs / select to clear and verify...",
                     sel.name, sel.addr);
        } else {
            snprintf(buf, sizeof(buf), "Clear all %s (0x%02X) DTCs (14 FF FF FF)...",
                     sel.name, sel.addr);
        }
        emitData(sink, kModDynDtcClearBtn, 7, buf);

        if (!sink.setList) return;
        uint32_t h = computeDtcListHash(selIdx);
        if (listCacheValid && listCacheHash == h) {
            return; // Dirty-diff hit: zero Etch traffic & preserves native scroll position!
        }

        DtcListRow rows[kMaxDtcListRows];
        unsigned rowCount = 0;

        if (!snap.workerOnline) {
            snprintf(rows[0].col0, sizeof(rows[0].col0), "Worker disconnected");
            snprintf(rows[0].col1, sizeof(rows[0].col1), "Offline");
            snprintf(rows[0].col2, sizeof(rows[0].col2), "Start mini_stats_worker, then refresh");
            rowCount = 1;
        } else if (snap.scanInProgress && sel.storedDtcs == 0) {
            snprintf(rows[0].col0, sizeof(rows[0].col0), "%s (0x%02X) / scanning", sel.name, sel.addr);
            snprintf(rows[0].col1, sizeof(rows[0].col1), "Reading");
            snprintf(rows[0].col2, sizeof(rows[0].col2), "Reading 6 ECUs via MOST 0x06/0xF0 (about 4.4 seconds)...");
            rowCount = 1;
        } else if (!snap.scanDone && sel.storedDtcs == 0 && sel.totalDtcs == 0) {
            snprintf(rows[0].col0, sizeof(rows[0].col0), "%s (0x%02X) / not scanned", sel.name, sel.addr);
            snprintf(rows[0].col1, sizeof(rows[0].col1), "Scan pending");
            snprintf(rows[0].col2, sizeof(rows[0].col2), "OPTION: Refresh all DTCs, or scan from console");
            rowCount = 1;
        } else if (snap.scanDone && !sel.online) {
            snprintf(rows[0].col0, sizeof(rows[0].col0), "%s (0x%02X) / no response", sel.name, sel.addr);
            snprintf(rows[0].col1, sizeof(rows[0].col1), "Offline");
            snprintf(rows[0].col2, sizeof(rows[0].col2), "ECU offline or timed out; check ignition, then retry");
            rowCount = 1;
        } else if (sel.storedDtcs == 0 && sel.totalDtcs == 0) {
            snprintf(rows[0].col0, sizeof(rows[0].col0), "%s (0x%02X) / no DTCs", sel.name, sel.addr);
            snprintf(rows[0].col1, sizeof(rows[0].col1), "Normal");
            snprintf(rows[0].col2, sizeof(rows[0].col2), "No stored or current faults found in this ECU");
            rowCount = 1;
        } else if (sel.storedDtcs > 0) {
            unsigned n = sel.storedDtcs;
            if (n > static_cast<unsigned>(kMaxDtcsPerEcu)) n = static_cast<unsigned>(kMaxDtcsPerEcu);
            for (unsigned i = 0; i < n; ++i) {
                uint32_t code = sel.dtcs[i].code & 0xFFFFFFu;
                uint8_t st = sel.dtcs[i].status;
                snprintf(rows[rowCount].col0, sizeof(rows[rowCount].col0), "%02u · %06X", i + 1u, code);
                if ((st & 0x80u) != 0) {
                    snprintf(rows[rowCount].col1, sizeof(rows[rowCount].col1), "MIL ON / 0x%02X", st);
                } else if ((st & 0x01u) != 0) {
                    snprintf(rows[rowCount].col1, sizeof(rows[rowCount].col1), "Current / 0x%02X", st);
                } else {
                    snprintf(rows[rowCount].col1, sizeof(rows[rowCount].col1), "History / 0x%02X", st);
                }
                const char* cn = lookupDtcCn(code);
                if (cn) {
                    snprintf(rows[rowCount].col2, sizeof(rows[rowCount].col2), "%s", cn);
                } else {
                    snprintf(rows[rowCount].col2, sizeof(rows[rowCount].col2),
                             "Unlisted OEM code / 0x%06X / status 0x%02X", code, st);
                }
                ++rowCount;
            }
            if (sel.totalDtcs > n && rowCount < static_cast<unsigned>(kMaxDtcListRows)) {
                snprintf(rows[rowCount].col0, sizeof(rows[rowCount].col0), "More fault codes available");
                snprintf(rows[rowCount].col1, sizeof(rows[rowCount].col1), "%u total", sel.totalDtcs);
                snprintf(rows[rowCount].col2, sizeof(rows[rowCount].col2),
                         "Showing first %u; export snapshot for full list", n);
                ++rowCount;
            }
        } else {
            snprintf(rows[0].col0, sizeof(rows[0].col0), "%s (0x%02X) / %u total",
                     sel.name, sel.addr, sel.totalDtcs);
            snprintf(rows[0].col1, sizeof(rows[0].col1), "Refresh pending");
            snprintf(rows[0].col2, sizeof(rows[0].col2), "OPTION: refresh detailed fault list");
            rowCount = 1;
        }

        listCacheValid = true;
        listCacheHash = h;
        sink.setList(sink.ctx, kModListDtc, rows, rowCount);
    }

    void pushControlModels(const ModelSink& sink) {
        int selIdx = (snap.selectedEcuIdx >= 0 && snap.selectedEcuIdx < 6) ? snap.selectedEcuIdx : 1;
        const EcuInfo& sel = snap.ecus[selIdx];

        emitPollingBool(sink, snap.pollingEnabled);

        char buf[160];
        if (!snap.workerOnline) {
            snprintf(buf, sizeof(buf), "Target: %s (0x%02X) / worker offline (select to change)",
                     sel.name, sel.addr);
        } else if (snap.scanDone && sel.online) {
            snprintf(buf, sizeof(buf), "Target: %s (0x%02X) / %u active / %u total (select to change)",
                     sel.name, sel.addr, sel.activeDtcs, sel.totalDtcs);
        } else {
            snprintf(buf, sizeof(buf), "Target: %s (0x%02X) / scan pending (select to change)",
                     sel.name, sel.addr);
        }
        emitData(sink, kModDynTargetEcu, 0, buf);

        if (!snap.workerOnline) {
            snprintf(buf, sizeof(buf), "View %s (0x%02X) DTCs (worker offline) >", sel.name, sel.addr);
        } else if (snap.scanDone && sel.online) {
            snprintf(buf, sizeof(buf), "View %s (0x%02X) DTCs (%u codes) >",
                     sel.name, sel.addr, sel.totalDtcs);
        } else if (snap.scanDone && !sel.online) {
            snprintf(buf, sizeof(buf), "View %s (0x%02X) DTCs (no response) >", sel.name, sel.addr);
        } else {
            snprintf(buf, sizeof(buf), "View %s (0x%02X) DTCs (scan pending) >", sel.name, sel.addr);
        }
        emitData(sink, kModDynViewDtcBtn, 6, buf);

        bool spdOk = (snap.workerOnline && snap.pollingEnabled && snap.speedKmh.valid && snap.speedKmh.val <= 0.5);
        bool rpmOk = (snap.workerOnline && snap.pollingEnabled && snap.rpm.valid && snap.rpm.val <= 0.5);
        bool canClr = (snap.workerOnline && snap.pollingEnabled && snap.canClear && spdOk && rpmOk);

        snprintf(buf, sizeof(buf), "Clear %s (0x%02X) DTCs (14 FF FF FF)...", sel.name, sel.addr);
        emitData(sink, kModDynClearBtn, 1, buf);

        if (!snap.workerOnline) {
            snprintf(buf, sizeof(buf), "Interlock: worker offline; clear blocked");
        } else if (!snap.pollingEnabled) {
            snprintf(buf, sizeof(buf), "Interlock: MOST polling off / clear blocked");
        } else if (canClr) {
            snprintf(buf, sizeof(buf), "Interlock: 0 km/h / 0 RPM / clear allowed");
        } else {
            double spd = snap.speedKmh.valid ? snap.speedKmh.val : -1.0;
            double rpm = snap.rpm.valid ? snap.rpm.val : -1.0;
            if (spd >= 0.0 && rpm >= 0.0) {
                snprintf(buf, sizeof(buf), "Interlock: %.0f km/h / %.0f RPM / locked (%s)",
                         spd, rpm, spd > 0.5 ? "Stop vehicle and engine" : "Engine off, ignition on required");
            } else {
                snprintf(buf, sizeof(buf), "Interlock: waiting for live speed/RPM / locked");
            }
        }
        emitData(sink, kModDynInterlock, 2, buf);

        snprintf(buf, sizeof(buf), "Result: %s",
                 receiptMsg[0] ? receiptMsg : (snap.hasLastClear ? snap.lastClearSummary : "None"));
        emitData(sink, kModDynReceipt, 3, buf);

        // Confirm state (State 15) dynamic texts
        int confIdx = ecuIndexByAddr(pendingEcuAddr);
        const EcuInfo& confEcu = (confIdx >= 0) ? snap.ecus[confIdx] : sel;
        snprintf(buf, sizeof(buf), "Confirm clearing all %s (0x%02X) DTCs?", confEcu.name, confEcu.addr);
        emitData(sink, kModDynConfWarn, 4, buf);

        if (confEcu.addr == 0x12) {
            snprintf(buf, sizeof(buf), "Warning: DME clear resets emissions readiness / token valid 15s");
        } else {
            snprintf(buf, sizeof(buf), "Required: Park + engine off, ignition on (0 RPM) / token valid 15s");
        }
        emitData(sink, kModDynConfHint, 5, buf);
    }

    void pushCanvasPage(int pageIdx, const ModelSink& sink) {
        if (pageIdx < 0 || pageIdx > 3 || !sink.setImage) return;
        uint32_t h = snap.contentHash();
        if (imgValid && imgLastPage == pageIdx && imgHash == h) {
            return; // Dirty-diff hit: skip software render, PNG deflate, and Etch updateModel
        }
        if (!rbuf.ensure()) return;
        drawPage(pageIdx, snap, rbuf.rgba);
        unsigned pngLen = rbuf.encoder.encode(rbuf.rgba, rbuf.png);
        if (pngLen > 0) {
            imgValid = true;
            imgLastPage = pageIdx;
            imgHash = h;
            sink.setImage(sink.ctx, kModImgCanvas, rbuf.png, pngLen);
        }
    }

    void pushVisibleModels(const ModelSink& sink) {
        if (focusedState == kStateMain) {
            pushCanvasPage(activeCanvasPage, sink);
        } else if (focusedState == kStateControl || focusedState == kStateConfirmClr) {
            pushControlModels(sink);
        } else if (focusedState == kStateDtcDetail) {
            pushDtcDetailModels(sink);
        }
    }

    void switchCanvasPage(int pageIdx, const ModelSink& sink) {
        if (pageIdx < 0) pageIdx = 0;
        if (pageIdx > 3) pageIdx = 3;
        bool changed = (activeCanvasPage != pageIdx);
        activeCanvasPage = pageIdx;
        if (changed) {
            imgValid = false;
        }
        if (focusedState == kStateMain) {
            sendSetPage(activeCanvasPage);
            refreshSnapshot();
            pushCanvasPage(activeCanvasPage, sink);
        } else if (changed) {
            // Pre-prime single canvas if selectAction arrives right before State 10 focus callback
            pushCanvasPage(activeCanvasPage, sink);
        }
    }

    void onInitialSync(const ModelSink& sink) {
        // Defer first lightweight push (+1500 ms after onInit). Does NOT start MOST polling
        // while unfocused; simply primes active canvas & Control models if unfocused or refreshes focused page.
        if (focusedState == 0) {
            refreshSnapshot();
            pushCanvasPage(activeCanvasPage, sink);
            pushControlModels(sink);
        } else {
            refreshSnapshot();
            pushVisibleModels(sink);
        }
    }

    void flushPendingUnfocus(bool forceNow) {
        if (!unfocusPending) return;
        if (focusedState != 0) {
            unfocusPending = false;
            return;
        }
        if (!forceNow && isAsyncBusy()) return;
        if (forceNow || monoMsNow() >= unfocusAtMs + 300ULL) {
            unfocusPending = false;
            sendSetPage(-1); // Release MOST 0x06/0xF0 after debounce confirms app exit
        }
    }

    void onStateFocus(unsigned stateId, bool focused, const ModelSink& sink) {
        if (focused) {
            unfocusPending = false;
            focusedState = stateId;
            if (stateId == kStateMain) {
                // Always upload a fresh PNG on entering State 10 so boot-time onInitialSync
                // cache hits can never suppress the first paint on the real head unit.
                imgValid = false;
            } else if (stateId == kStateDtcDetail) {
                // Always upload a fresh list on entering State 16 (zero stale/empty first paint).
                listCacheValid = false;
            }
            int wp = stateToWorkerPage(stateId);
            if (wp >= 0) sendSetPage(wp);
            refreshSnapshot();
            pushVisibleModels(sink);
        } else if (focusedState == stateId) {
            if (stateId == kStateConfirmClr) {
                clearPendingToken();
            } else if (stateId == kStateDtcDetail) {
                dtcNote[0] = '\0';
                dtcScanNotePending = false;
            }
            focusedState = 0;
            // Defer SET_PAGE NONE by ~350 ms so intra-app state switches (Main->Control->DtcDetail->Confirm)
            // do not tear down & reconnect MOST 0x06/0xF0 unnecessarily.
            unfocusPending = true;
            unfocusAtMs = monoMsNow();
        }
    }

    void onWorkTick(const ModelSink& sink) {
        pollAsyncCompletion(sink);
        if (isAsyncBusy()) {
            // Single-threaded worker is serving our off-thread CLEAR_PREPARE/CLEAR_CONFIRM;
            // skip GET_SNAPSHOT polling and token expiry until it completes.
            return;
        }
        if (focusedState == 0) {
            flushPendingUnfocus(false);
            return;
        }
        // Expire stale confirm token automatically
        if (pendingToken[0] && monoMsNow() >= pendingExpireMs) {
            clearPendingToken();
            snprintf(receiptMsg, sizeof(receiptMsg), "Token expired (15s); automatically cancelled");
            if (focusedState == kStateConfirmClr) {
                unsigned retEv = effectiveReturnEvent();
                if (retEv == kEvFocusDtcDetail) {
                    snprintf(dtcNote, sizeof(dtcNote), "%s", receiptMsg);
                    pushDtcDetailModels(sink);
                }
                pushControlModels(sink);
                if (sink.triggerEvent) sink.triggerEvent(sink.ctx, retEv);
                return;
            }
        }
        refreshSnapshot();
        pushVisibleModels(sink);
    }

    bool handleAction(unsigned actionId, const ModelSink& sink) {
        char resp[256];
        switch (actionId) {
        case kActTbSelPage1:
        case kActTbGoPage1:
        case kActOptGoPage1:
            switchCanvasPage(0, sink);
            return true;

        case kActTbSelPage2:
        case kActTbGoPage2:
        case kActOptGoPage2:
            switchCanvasPage(1, sink);
            return true;

        case kActTbSelPage3:
        case kActTbGoPage3:
        case kActOptGoPage3:
            switchCanvasPage(2, sink);
            return true;

        case kActTbSelPage4:
        case kActTbGoPage4:
        case kActOptGoPage4:
            switchCanvasPage(3, sink);
            return true;

        case kActOptScan:
        case kActCtrlScan:
        case kActDtcRefresh:
            if (sendQuick("SCAN_ALL\n", resp, sizeof(resp))) {
                if (strncmp(resp, "OK", 2) == 0) {
                    snap.scanInProgress = true;
                    scanGraceUntilMs = monoMsNow() + 9000ULL;
                    snprintf(receiptMsg, sizeof(receiptMsg), "6-ECU scan started (about 4.4 seconds)...");
                    if (actionId == kActDtcRefresh) {
                        snprintf(dtcNote, sizeof(dtcNote), "%s", receiptMsg);
                        dtcScanNotePending = true;
                        listCacheValid = false;
                    }
                } else {
                    translateWorkerError(resp, receiptMsg, sizeof(receiptMsg));
                    if (actionId == kActDtcRefresh) {
                        snprintf(dtcNote, sizeof(dtcNote), "%s", receiptMsg);
                        dtcScanNotePending = false;
                    }
                }
            } else {
                snprintf(receiptMsg, sizeof(receiptMsg), "Scan failed: worker disconnected");
                if (actionId == kActDtcRefresh) {
                    snprintf(dtcNote, sizeof(dtcNote), "%s", receiptMsg);
                    dtcScanNotePending = false;
                }
            }
            pushVisibleModels(sink);
            return true;

        case kActCtrlCycleEcu:
            snap.selectedEcuIdx = (snap.selectedEcuIdx + 1) % 6;
            clearPendingToken();
            dtcNote[0] = '\0';
            dtcScanNotePending = false;
            listCacheValid = false;
            pushControlModels(sink);
            return true;

        case kActDtcNextEcu:
            snap.selectedEcuIdx = (snap.selectedEcuIdx + 1) % 6;
            clearPendingToken();
            dtcNote[0] = '\0';
            dtcScanNotePending = false;
            listCacheValid = false;
            pushControlModels(sink);
            pushDtcDetailModels(sink);
            return true;

        case kActCtrlPrepare:
        case kActDtcClearPrep: {
            if (isAsyncBusy()) return true;
            int selIdx = (snap.selectedEcuIdx >= 0 && snap.selectedEcuIdx < 6) ? snap.selectedEcuIdx : 1;
            uint8_t addr = snap.ecus[selIdx].addr;
            char cmd[64];
            snprintf(cmd, sizeof(cmd), "CLEAR_PREPARE 0x%02X\n", addr);
            snprintf(receiptMsg, sizeof(receiptMsg), "Checking %s (0x%02X) live safety interlock...",
                     snap.ecus[selIdx].name, addr);
            if (actionId == kActDtcClearPrep) {
                clearReturnEvent = kEvFocusDtcDetail;
                snprintf(dtcNote, sizeof(dtcNote), "%s", receiptMsg);
                dtcScanNotePending = false;
                pushDtcDetailModels(sink);
            } else {
                clearReturnEvent = kEvFocusControl;
            }
            pushControlModels(sink);
            startAsyncOp(kAsyncClearPrepare, addr, cmd, sink);
            return true;
        }

        case kActConfExecute: {
            if (isAsyncBusy()) return true;
            unsigned retEv = effectiveReturnEvent();
            if (!pendingToken[0] || monoMsNow() >= pendingExpireMs) {
                clearPendingToken();
                snprintf(receiptMsg, sizeof(receiptMsg), "Clear cancelled: token expired; start again");
                if (retEv == kEvFocusDtcDetail) {
                    snprintf(dtcNote, sizeof(dtcNote), "%s", receiptMsg);
                    pushDtcDetailModels(sink);
                }
                pushControlModels(sink);
                if (sink.triggerEvent) sink.triggerEvent(sink.ctx, retEv);
                return true;
            }
            char cmd[96];
            snprintf(cmd, sizeof(cmd), "CLEAR_CONFIRM 0x%02X %s\n", pendingEcuAddr, pendingToken);
            uint8_t addr = pendingEcuAddr;
            snprintf(receiptMsg, sizeof(receiptMsg), "Clearing 0x%02X and rereading to verify...", addr);
            if (retEv == kEvFocusDtcDetail) {
                snprintf(dtcNote, sizeof(dtcNote), "%s", receiptMsg);
            }
            pushControlModels(sink);
            startAsyncOp(kAsyncClearConfirm, addr, cmd, sink);
            return true;
        }

        case kActConfCancel: {
            if (isAsyncBusy()) return true;
            unsigned retEv = effectiveReturnEvent();
            clearPendingToken();
            snprintf(receiptMsg, sizeof(receiptMsg), "DTC clear cancelled");
            if (retEv == kEvFocusDtcDetail) {
                dtcNote[0] = '\0';
                dtcScanNotePending = false;
                pushDtcDetailModels(sink);
            }
            pushControlModels(sink);
            if (sink.triggerEvent) sink.triggerEvent(sink.ctx, retEv);
            return true;
        }

        case kActCtrlPolling: {
            bool want = !snap.pollingEnabled;
            char cmd[32];
            snprintf(cmd, sizeof(cmd), "SET_POLLING %d\n", want ? 1 : 0);
            forcePollingBool = true;
            if (sendQuick(cmd, resp, sizeof(resp)) && strncmp(resp, "OK", 2) == 0) {
                snap.pollingEnabled = want;
                snprintf(receiptMsg, sizeof(receiptMsg), "%s",
                         want ? "MOST polling enabled" : "MOST polling off (0 packets; ready for dealer/ISTA)");
            } else {
                snprintf(receiptMsg, sizeof(receiptMsg), "Polling change failed: worker disconnected");
            }
            pushControlModels(sink);
            return true;
        }

        case kActCtrlExport:
            if (sendQuick("EXPORT_RAM\n", resp, sizeof(resp)) && strncmp(resp, "OK", 2) == 0) {
                snprintf(receiptMsg, sizeof(receiptMsg), "Exported to /tmp/mini_stats_last.txt (RAM)");
            } else {
                snprintf(receiptMsg, sizeof(receiptMsg), "Export failed: worker disconnected");
            }
            pushControlModels(sink);
            return true;

        default:
            return false;
        }
    }
};

#ifndef MSTATS_HOST_TEST
namespace {

pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
bmw::PluginApp* g_app = NULL;
Controller      g_ctl;
bool            g_workArmed = false;
bool            g_initSynced = false;

struct StandInRunnable { void** vptr; };
void runnableNoop(void*) {}

void initRunnable(StandInRunnable& r, void** vtbl, void (*run)(void*)) {
    void** base = reinterpret_cast<void**>(dlsym(RTLD_DEFAULT, "_ZTVN3bmw8RunnableE"));
    if (base) memcpy(vtbl, base, 5 * sizeof(void*));
    else { vtbl[0] = NULL; vtbl[1] = NULL; }
    vtbl[2] = reinterpret_cast<void*>(&runnableNoop);
    vtbl[3] = reinterpret_cast<void*>(&runnableNoop);
    vtbl[4] = reinterpret_cast<void*>(run);
    r.vptr = vtbl + 2;
}

StandInRunnable g_workRunnable;
void* g_workVtbl[5];
StandInRunnable g_stableRunnable;
void* g_stableVtbl[5];
void* g_vtbl[2 + kVtblSlots];

void sinkSetImage(void* ctx, unsigned modelId, const unsigned char* png, unsigned size) {
    bmw::PluginApp* app = static_cast<bmw::PluginApp*>(ctx);
    void* mem[16];
    memset(mem, 0, sizeof(mem));
    bmw::Image* img = new (mem) bmw::Image(png, size);
    app->updateModel(modelId, *img);
    // EntryNav2 bmw::Image has no exported ~Image(); destroy both members explicitly.
    reinterpret_cast<bmw::BufferStream*>(reinterpret_cast<char*>(mem) + sizeof(void*))->~BufferStream();
    reinterpret_cast<bmw::BasicString<char>*>(mem)->~BasicString();
}

void sinkSetBool(void* ctx, unsigned modelId, bool v) {
    static_cast<bmw::PluginApp*>(ctx)->updateModel(modelId, v);
}

void sinkSetData(void* ctx, unsigned modelId, const char* text) {
    unsigned short u16[160];
    utf8ToUtf16(text ? text : "", u16, sizeof(u16) / sizeof(u16[0]));
    bmw::BasicString<unsigned short> ws(u16);
    static_cast<bmw::PluginApp*>(ctx)->updateModel(modelId, ws);
}

void sinkSetList(void* ctx, unsigned modelId, const DtcListRow* rows, unsigned count) {
    bmw::PluginApp* app = static_cast<bmw::PluginApp*>(ctx);
    if (!app || !rows || count == 0) return;
    if (count > static_cast<unsigned>(kMaxDtcListRows)) {
        count = static_cast<unsigned>(kMaxDtcListRows);
    }
    bmw::Map<unsigned int, bmw::Variant> cols[3];
    unsigned short u16[160];
    for (unsigned r = 0; r < count; ++r) {
        const char* cells[3] = { rows[r].col0, rows[r].col1, rows[r].col2 };
        for (unsigned c = 0; c < 3; ++c) {
            utf8ToUtf16(cells[c], u16, sizeof(u16) / sizeof(u16[0]));
            bmw::Variant v(new bmw::WStringContainer(u16));
            cols[c][r] = v;
        }
    }
    bmw::DataTableBase table(cols, 3u);
    app->updateModel(modelId, table);
    table.clear();
}

void sinkTriggerEvent(void* ctx, unsigned eventId) {
    static_cast<bmw::PluginApp*>(ctx)->triggerEvent(eventId);
}

ModelSink makePluginSink(bmw::PluginApp* app) {
    ModelSink s;
    s.ctx = app;
    s.setImage = &sinkSetImage;
    s.setBool = &sinkSetBool;
    s.setData = &sinkSetData;
    s.setList = &sinkSetList;
    s.triggerEvent = &sinkTriggerEvent;
    return s;
}

void armWorkLocked(bmw::PluginApp* app, unsigned delayMs) {
    if (!app || delayMs == 0 || g_workArmed) return;
    g_workArmed = true;
    app->post(reinterpret_cast<bmw::Runnable*>(&g_workRunnable), delayMs);
}

void stableRun(void*) {
    if (!g_app) return;
    pthread_mutex_lock(&g_mu);
    g_ctl.markStableIfDue();
    pthread_mutex_unlock(&g_mu);
}

void workRun(void*) {
    bmw::PluginApp* app = g_app;
    if (!app) return;
    pthread_mutex_lock(&g_mu);
    g_workArmed = false;
    ModelSink sink = makePluginSink(app);
    if (!g_initSynced) {
        g_initSynced = true;
        g_ctl.onInitialSync(sink);
    } else {
        g_ctl.onWorkTick(sink);
    }
    unsigned nextDelayMs = g_ctl.nextTimerDelayMs();
    if (nextDelayMs > 0) {
        armWorkLocked(app, nextDelayMs);
    }
    pthread_mutex_unlock(&g_mu);
}

template <unsigned ActionId>
bool onAction(void* ctx, const bmw::Parcel&) {
    bmw::PluginApp* app = static_cast<bmw::PluginApp*>(ctx);
    if (!app) return false;
    pthread_mutex_lock(&g_mu);
    bool ok = g_ctl.handleAction(ActionId, makePluginSink(app));
    unsigned nextDelayMs = g_ctl.nextTimerDelayMs();
    if (nextDelayMs > 0) {
        armWorkLocked(app, nextDelayMs);
    }
    pthread_mutex_unlock(&g_mu);
    return ok;
}

template <unsigned StateId>
bool onStateFocus(void* ctx, const bmw::Parcel& parcel) {
    bmw::PluginApp* app = static_cast<bmw::PluginApp*>(ctx);
    if (!app) return false;
    bool focused = false;
    parcel.readBool(focused);
    pthread_mutex_lock(&g_mu);
    g_ctl.onStateFocus(StateId, focused, makePluginSink(app));
    unsigned nextDelayMs = g_ctl.nextTimerDelayMs();
    if (nextDelayMs > 0) {
        armWorkLocked(app, nextDelayMs);
    }
    pthread_mutex_unlock(&g_mu);
    return true;
}

typedef bool (*ActionStub)(void*, const bmw::Parcel&);
void regAction(bmw::PluginApp* app, unsigned actionId, ActionStub stub) {
    bmw::ActionDelegate d;
    d.object = app;
    d.stub = stub;
    app->addHandler(actionId, d);
}
void regStateFocus(bmw::PluginApp* app, unsigned stateId, ActionStub stub) {
    bmw::ActionDelegate d;
    d.object = app;
    d.stub = stub;
    app->addHandler(stateId, 1, d); // eventId=1: RHMI state focus
}

bool appOnInit(bmw::PluginApp* self) {
    g_app = self;
    // Register all action & focus handlers BEFORE base PluginApp::onInit().
    regAction(self, kActOptScan,      &onAction<kActOptScan>);
    regAction(self, kActCtrlScan,     &onAction<kActCtrlScan>);
    regAction(self, kActCtrlCycleEcu, &onAction<kActCtrlCycleEcu>);
    regAction(self, kActCtrlPrepare,  &onAction<kActCtrlPrepare>);
    regAction(self, kActCtrlPolling,  &onAction<kActCtrlPolling>);
    regAction(self, kActCtrlExport,   &onAction<kActCtrlExport>);
    regAction(self, kActDtcClearPrep, &onAction<kActDtcClearPrep>);
    regAction(self, kActDtcRefresh,   &onAction<kActDtcRefresh>);
    regAction(self, kActDtcNextEcu,   &onAction<kActDtcNextEcu>);
    regAction(self, kActConfExecute,  &onAction<kActConfExecute>);
    regAction(self, kActConfCancel,   &onAction<kActConfCancel>);
    regAction(self, kActTbSelPage1,   &onAction<kActTbSelPage1>);
    regAction(self, kActTbSelPage2,   &onAction<kActTbSelPage2>);
    regAction(self, kActTbSelPage3,   &onAction<kActTbSelPage3>);
    regAction(self, kActTbSelPage4,   &onAction<kActTbSelPage4>);
    regAction(self, kActTbGoPage1,    &onAction<kActTbGoPage1>);
    regAction(self, kActTbGoPage2,    &onAction<kActTbGoPage2>);
    regAction(self, kActTbGoPage3,    &onAction<kActTbGoPage3>);
    regAction(self, kActTbGoPage4,    &onAction<kActTbGoPage4>);
    regAction(self, kActOptGoPage1,   &onAction<kActOptGoPage1>);
    regAction(self, kActOptGoPage2,   &onAction<kActOptGoPage2>);
    regAction(self, kActOptGoPage3,   &onAction<kActOptGoPage3>);
    regAction(self, kActOptGoPage4,   &onAction<kActOptGoPage4>);

    regStateFocus(self, kStateMain,       &onStateFocus<kStateMain>);
    regStateFocus(self, kStateControl,    &onStateFocus<kStateControl>);
    regStateFocus(self, kStateConfirmClr, &onStateFocus<kStateConfirmClr>);
    regStateFocus(self, kStateDtcDetail,  &onStateFocus<kStateDtcDetail>);

    bool ok = self->onInit();
    // Never call updateModel() synchronously inside onInit(); defer initial sync +1500 ms.
    pthread_mutex_lock(&g_mu);
    g_ctl.onInitDone();
    g_workArmed = false;
    g_initSynced = false;
    initRunnable(g_workRunnable, g_workVtbl, &workRun);
    initRunnable(g_stableRunnable, g_stableVtbl, &stableRun);
    armWorkLocked(self, 1500);
    self->post(reinterpret_cast<bmw::Runnable*>(&g_stableRunnable),
               static_cast<unsigned>(kStableAfterS * 1000L));
    pthread_mutex_unlock(&g_mu);

    mlog(MSTATS_DATA_DIR, "onInit ok=%d v=%s", static_cast<int>(ok), MSTATS_APP_VERSION);
    return ok;
}

void appOnError(bmw::PluginApp*, unsigned code, const bmw::BasicString<char>& text) {
    const char* s = text.raw();
    mlog(MSTATS_DATA_DIR, "onError %u: %s", code, s ? s : "(null)");
}

void appOnFinalize(bmw::PluginApp* self) {
    mlog(MSTATS_DATA_DIR, "onFinalize");
    g_app = NULL;
    pthread_mutex_lock(&g_mu);
    g_workArmed = false;
    g_ctl.unfocusPending = false;
    g_ctl.joinAsyncIfNeeded();
    g_ctl.sendSetPage(-1);
    g_ctl.rbuf.release();
    pthread_mutex_unlock(&g_mu);
    self->onFinalize();
}

bmw::PluginApp* createApp(bmw::IDispatcher& dispatcher, const char* name,
                          const bmw::Bundle& params, const bmw::Bundle& config) {
    ensureDir(MSTATS_DATA_DIR);
    mlog(MSTATS_DATA_DIR, "create(name=%s) %s", name ? name : "(null)", MSTATS_APP_VERSION);
    if (fileExists(MSTATS_DATA_DIR "/app.disable") || fileExists(MSTATS_PLUGIN_DIR "/app.disable")) {
        mlog(MSTATS_DATA_DIR, "disabled by app.disable");
        return NULL;
    }
    if (g_app) {
        mlog(MSTATS_DATA_DIR, "create: already created");
        return NULL;
    }
    if (!crashGuardAllows(MSTATS_DATA_DIR)) return NULL;

    void* mem = ::operator new(bmw::kPluginAppStorage);
    memset(mem, 0, bmw::kPluginAppStorage);
    bmw::PluginApp* app = new (mem) bmw::PluginApp(
        dispatcher, bmw::BasicString<char>(name ? name : "MiniStatsApp"),
        1, 0, bmw::RHMI_INTERFACE_VERSION_1, params, config);

    void** base = *reinterpret_cast<void***>(app);
    memcpy(g_vtbl, base - 2, sizeof(g_vtbl));
    g_vtbl[2 + kSlotOnInit]     = reinterpret_cast<void*>(&appOnInit);
    g_vtbl[2 + kSlotOnError]    = reinterpret_cast<void*>(&appOnError);
    g_vtbl[2 + kSlotOnFinalize] = reinterpret_cast<void*>(&appOnFinalize);
    *reinterpret_cast<void***>(app) = g_vtbl + 2;

    g_app = app;
    return app;
}

void destroyApp(void* app) {
    mlog(MSTATS_DATA_DIR, "destroy(%p)", app);
    if (!app) return;
    if (app == g_app) g_app = NULL;
    void** vt = *reinterpret_cast<void***>(app);
    reinterpret_cast<void (*)(void*)>(vt[1])(app);
}

} // namespace
#endif // MSTATS_HOST_TEST

} // namespace mstats

#ifndef MSTATS_HOST_TEST
extern "C" {
struct StatsPluginAppInfo {
    uint16_t versionMajor;
    uint16_t versionMinor;
    const char* name;
    const char* vendor;
    uint32_t rhmiInterfaceVersion;
    bmw::PluginApp* (*create)(bmw::IDispatcher&, const char*, const bmw::Bundle&, const bmw::Bundle&);
    void (*destroy)(void*);
};
__attribute__((visibility("default"))) StatsPluginAppInfo pluginAppInfo = {
    1, 0, "MINI STATS", "MINI-HUD", 1, &mstats::createApp, &mstats::destroyApp
};
}
#endif
