// Comprehensive C++98 host test suite for MiniStatsApp Controller, renderer, PNG encoder, and live AF_UNIX IPC.
#define MSTATS_HOST_TEST 1
#include "mini_stats_app.cpp"

#include <assert.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

using namespace mstats;

struct MockSinkState {
    int imgCalls;
    unsigned lastImgModel;
    unsigned lastImgSize;
    unsigned char lastPngHead[24];
    int boolCalls;
    bool lastBoolVal;
    int dataCalls;
    char lastData[8][160];
    int listCalls;
    unsigned lastListModel;
    unsigned lastListCount;
    DtcListRow lastListRows[kMaxDtcListRows];
    int eventCalls;
    unsigned lastEventId;

    MockSinkState() { reset(); }
    void reset() {
        imgCalls = 0;
        lastImgModel = 0;
        lastImgSize = 0;
        memset(lastPngHead, 0, sizeof(lastPngHead));
        boolCalls = 0;
        lastBoolVal = false;
        dataCalls = 0;
        memset(lastData, 0, sizeof(lastData));
        listCalls = 0;
        lastListModel = 0;
        lastListCount = 0;
        memset(lastListRows, 0, sizeof(lastListRows));
        eventCalls = 0;
        lastEventId = 0;
    }
};

static void mockSetImage(void* ctx, unsigned modelId, const unsigned char* png, unsigned size) {
    MockSinkState* st = static_cast<MockSinkState*>(ctx);
    ++st->imgCalls;
    st->lastImgModel = modelId;
    st->lastImgSize = size;
    if (png && size >= 24) memcpy(st->lastPngHead, png, 24);
}

static void mockSetBool(void* ctx, unsigned modelId, bool v) {
    MockSinkState* st = static_cast<MockSinkState*>(ctx);
    assert(modelId == kModBoolPolling);
    ++st->boolCalls;
    st->lastBoolVal = v;
}

static void mockSetData(void* ctx, unsigned modelId, const char* text) {
    MockSinkState* st = static_cast<MockSinkState*>(ctx);
    ++st->dataCalls;
    if (modelId >= kModDynTargetEcu && modelId <= kModDynDtcClearBtn) {
        snprintf(st->lastData[modelId - kModDynTargetEcu], 160, "%s", text ? text : "");
    }
}

static void mockSetList(void* ctx, unsigned modelId, const DtcListRow* rows, unsigned count) {
    MockSinkState* st = static_cast<MockSinkState*>(ctx);
    ++st->listCalls;
    st->lastListModel = modelId;
    st->lastListCount = count;
    if (rows && count > 0) {
        unsigned n = (count > static_cast<unsigned>(kMaxDtcListRows))
                     ? static_cast<unsigned>(kMaxDtcListRows) : count;
        memcpy(st->lastListRows, rows, n * sizeof(DtcListRow));
    }
}

static void mockTriggerEvent(void* ctx, unsigned eventId) {
    MockSinkState* st = static_cast<MockSinkState*>(ctx);
    ++st->eventCalls;
    st->lastEventId = eventId;
}

static ModelSink makeMockSink(MockSinkState& st) {
    ModelSink s;
    s.ctx = &st;
    s.setImage = &mockSetImage;
    s.setBool = &mockSetBool;
    s.setData = &mockSetData;
    s.setList = &mockSetList;
    s.triggerEvent = &mockTriggerEvent;
    return s;
}

static pid_t spawnMockWorker(const char* workerBin, const char* scene,
                             const char* sockPath, const char* exportPath) {
    unlink(sockPath);
    unlink(exportPath);
    pid_t pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        execl(workerBin, workerBin,
              "--mock", scene,
              "--socket", sockPath,
              "--export", exportPath,
              static_cast<char*>(NULL));
        _exit(127);
    }
    // Wait up to 2s for socket to come up
    for (int i = 0; i < 100; ++i) {
        char resp[64];
        if (sendWorkerCmd(sockPath, "PING\n", resp, sizeof(resp), 50) &&
            strncmp(resp, "PONG", 4) == 0) {
            return pid;
        }
        usleep(20000);
    }
    kill(pid, SIGTERM);
    waitpid(pid, NULL, 0);
    fprintf(stderr, "FAIL: mock worker (%s) did not start on %s\n", scene, sockPath);
    exit(1);
}

static void stopWorker(pid_t pid, const char* sockPath) {
    if (pid > 0) {
        kill(pid, SIGTERM);
        waitpid(pid, NULL, 0);
    }
    unlink(sockPath);
}

static void testUtf8ToUtf16() {
    unsigned short out[32];
    size_t n = utf8ToUtf16("MINI 机舱 λ°", out, 32);
    assert(n > 6);
    assert(out[0] == 'M');
    assert(out[5] == 0x673A); // 机
    assert(out[6] == 0x8231); // 舱
    assert(out[n] == 0);
    printf("[PASS] testUtf8ToUtf16\n");
}

static void testTranslateWorkerErrorExactStrings() {
    char buf[140];
    translateWorkerError("ERR ENGINE_RUNNING RPM=800\n", buf, sizeof(buf));
    assert(strstr(buf, "stop engine") != NULL);

    translateWorkerError("ERR VEHICLE_MOVING SPD=12\n", buf, sizeof(buf));
    assert(strstr(buf, "stop vehicle") != NULL);

    translateWorkerError("ERR ECU_PROGRAMMING\n", buf, sizeof(buf));
    assert(strstr(buf, "programming session") != NULL);

    translateWorkerError("ERR INTERLOCK_UNREADABLE\n", buf, sizeof(buf));
    assert(strstr(buf, "interlock check failed") != NULL);

    translateWorkerError("ERR NO_PENDING_TOKEN\n", buf, sizeof(buf));
    assert(strstr(buf, "invalid token") != NULL);

    translateWorkerError("ERR POLLING_DISABLED\n", buf, sizeof(buf));
    assert(strstr(buf, "enable MOST polling") != NULL);

    translateWorkerError("ERR CLEAR_FAILED ECU=0x18 NRC=0x22\n", buf, sizeof(buf));
    assert(strstr(buf, "NRC 0x22") != NULL);

    translateWorkerError("ERR CLEAR_FAILED ECU=0x18 NRC=0x00\n", buf, sizeof(buf));
    assert(strstr(buf, "ECU timeout") != NULL);

    printf("[PASS] testTranslateWorkerErrorExactStrings\n");
}

static void testOfflineAndBounding() {
    Controller ctl;
    ctl.resetPaths("/tmp/mstats_test_data", "/tmp/mstats_nonexistent_test.sock");
    MockSinkState ms;
    ModelSink sink = makeMockSink(ms);

    assert(ctl.nextTimerDelayMs() == 0);
    resetMissingGlyphCount();

    // Prime once via onInitialSync while unfocused; entering kStateMain MUST still force fresh upload!
    ctl.onInitialSync(sink);
    assert(ms.imgCalls == 1);
    assert(ms.lastImgModel == kModImgCanvas);
    assert(ms.lastImgSize > 100 && ms.lastImgSize < 300000); // strict <300KB guard (EntryNav2 1MiB ceiling!)

    uint64_t t0 = monoMsNow();
    ctl.onStateFocus(kStateMain, true, sink);
    assert(ms.imgCalls == 2); // MUST invalidate boot-time cache on entering kStateMain!
    assert(ms.lastImgSize > 100 && ms.lastImgSize < 300000);

    static const unsigned kSelActs[4] = {
        kActTbSelPage1, kActTbSelPage2, kActTbSelPage3, kActTbSelPage4
    };
    for (int p = 0; p < 4; ++p) {
        assert(ctl.handleAction(kSelActs[p], sink));
        assert(ctl.activeCanvasPage == p);
        assert(ms.lastImgModel == kModImgCanvas);
        assert(ms.lastImgSize > 100 && ms.lastImgSize < 300000);
        // Verify PNG magic + IHDR 1280x480
        assert(memcmp(ms.lastPngHead, "\x89PNG\r\n\x1a\n", 8) == 0);
        assert(ms.lastPngHead[16] == 0x00 && ms.lastPngHead[17] == 0x00 &&
               ms.lastPngHead[18] == 0x05 && ms.lastPngHead[19] == 0x00); // 1280
        assert(ms.lastPngHead[20] == 0x00 && ms.lastPngHead[21] == 0x00 &&
               ms.lastPngHead[22] == 0x01 && ms.lastPngHead[23] == 0xE0); // 480
    }
    ctl.onStateFocus(kStateMain, false, sink);
    assert(ctl.unfocusPending);
    assert(ctl.nextTimerDelayMs() == 350);
    ctl.flushPendingUnfocus(true);
    assert(!ctl.unfocusPending);
    assert(ctl.nextTimerDelayMs() == 0);

    uint64_t dt = monoMsNow() - t0;
    assert(dt < 2000); // offline fail-fast never blocks
    assert(missingGlyphCount() == 0);
    printf("[PASS] testOfflineAndBounding (4 pages offline PNG <300KB + focus cache invalidation + 0 missing glyphs, %llu ms)\n",
           static_cast<unsigned long long>(dt));
}

static void testIdleInterlockAndDirtyDiff(const char* workerBin) {
    const char* sock = "/tmp/mstats_host_idle.sock";
    const char* exp  = "/tmp/mstats_host_idle_exp.txt";
    pid_t pid = spawnMockWorker(workerBin, "idle", sock, exp);

    Controller ctl;
    ctl.resetPaths("/tmp/mstats_test_data", sock);
    ctl.syncAsyncForTest = true;
    MockSinkState ms;
    ModelSink sink = makeMockSink(ms);

    resetMissingGlyphCount();

    // Focus Main toolbarHmiState -> renders Page 0 & uploads once (<300KB!)
    ctl.onStateFocus(kStateMain, true, sink);
    assert(ctl.snap.workerOnline);
    assert(ctl.snap.rpm.valid && ctl.snap.rpm.val > 700.0);
    assert(ctl.activeCanvasPage == 0);
    assert(ctl.nextTimerDelayMs() == 500);
    assert(ms.imgCalls == 1);
    assert(ms.lastImgModel == kModImgCanvas);
    assert(ms.lastImgSize < 300000);

    // Dirty-diff check: identical snapshot tick must emit 0 extra PNG uploads!
    ctl.onWorkTick(sink);
    assert(ms.imgCalls == 1);

    // Rotary wheel switching via toolbar selectAction (232..234) + click/OPTION actions
    assert(ctl.handleAction(kActTbSelPage2, sink));
    assert(ctl.activeCanvasPage == 1);
    assert(ctl.nextTimerDelayMs() == 1000);
    assert(ms.lastImgModel == kModImgCanvas);
    assert(ms.lastImgSize < 300000);
    assert(ms.imgCalls == 2);

    assert(ctl.handleAction(kActTbGoPage3, sink));
    assert(ctl.activeCanvasPage == 2);
    assert(ms.lastImgSize < 300000);
    assert(ms.imgCalls == 3);

    assert(ctl.handleAction(kActOptGoPage4, sink));
    assert(ctl.activeCanvasPage == 3);
    assert(ms.lastImgSize < 300000);
    assert(ms.imgCalls == 4);

    // Intra-app transition: Main unfocused -> Control focused within debounce MUST NOT drop MOST
    ctl.onStateFocus(kStateMain, false, sink);
    assert(ctl.unfocusPending);
    assert(ctl.nextTimerDelayMs() == 350);
    {
        char repMid[2048];
        assert(sendWorkerCmd(sock, "GET_SNAPSHOT\n", repMid, sizeof(repMid), 200));
        assert(strstr(repMid, "PAGE=3") != NULL);
    }
    assert(missingGlyphCount() == 0);

    // Control state: CLEAR_PREPARE MUST BE REJECTED while engine running (798 RPM)!
    ctl.onStateFocus(kStateControl, true, sink);
    assert(ms.eventCalls == 0);
    assert(ctl.handleAction(kActCtrlPrepare, sink));
    assert(ms.eventCalls == 0); // MUST NOT jump to State 15!
    assert(ctl.pendingToken[0] == '\0');
    assert(strstr(ctl.receiptMsg, "stop engine") != NULL);

    // Genuine app exit -> waits 300ms debounce, then sends SET_PAGE NONE, worker drops MOST, timer stops
    ctl.onStateFocus(kStateControl, false, sink);
    assert(ctl.unfocusPending);
    assert(ctl.nextTimerDelayMs() == 350);
    usleep(330000);
    ctl.onWorkTick(sink);
    assert(!ctl.unfocusPending);
    assert(ctl.nextTimerDelayMs() == 0);
    char rep[2048];
    assert(sendWorkerCmd(sock, "GET_SNAPSHOT\n", rep, sizeof(rep), 200));
    assert(strstr(rep, "PAGE=-1") != NULL);

    stopWorker(pid, sock);
    unlink(exp);
    printf("[PASS] testIdleInterlockAndDirtyDiff\n");
}

static void testIgnOffTwoStepClearAndControls(const char* workerBin) {
    const char* sock = "/tmp/mstats_host_ignoff.sock";
    const char* exp  = "/tmp/mstats_host_ignoff_exp.txt";
    pid_t pid = spawnMockWorker(workerBin, "ign_off", sock, exp);

    Controller ctl;
    ctl.resetPaths("/tmp/mstats_test_data", sock);
    ctl.syncAsyncForTest = true;
    MockSinkState ms;
    ModelSink sink = makeMockSink(ms);

    resetMissingGlyphCount();

    // Render all 4 pages in ign_off scene -> verify <300KB & 0 missing glyphs
    ctl.onStateFocus(kStateMain, true, sink);
    assert(ms.lastImgSize < 300000);
    assert(ctl.handleAction(kActTbSelPage2, sink) && ms.lastImgSize < 300000);
    assert(ctl.handleAction(kActTbSelPage3, sink) && ms.lastImgSize < 300000);
    assert(ctl.handleAction(kActTbSelPage4, sink) && ms.lastImgSize < 300000);
    assert(missingGlyphCount() == 0);

    // Enter Control state -> default target ECU is EGS (0x18), which has 1 active DTC
    ctl.onStateFocus(kStateControl, true, sink);
    assert(ctl.snap.selectedEcuIdx == 1);
    assert(ctl.snap.ecus[1].totalDtcs == 1);

    // Cycle ECU full roundtrip (6 clicks returns to EGS idx=1)
    for (int i = 0; i < 6; ++i) {
        assert(ctl.handleAction(kActCtrlCycleEcu, sink));
    }
    assert(ctl.snap.selectedEcuIdx == 1);

    // Step 1: CLEAR_PREPARE on EGS (0x18) in ign_off -> interlock passes, jumps to State 15!
    assert(ctl.handleAction(kActCtrlPrepare, sink));
    assert(ctl.pendingToken[0] != '\0');
    assert(ctl.pendingEcuAddr == 0x18);
    assert(ms.lastEventId == kEvFocusConfirm);
    assert(strstr(ms.lastData[4], "EGS (0x18)") != NULL);

    // Cancel flow -> clears token & returns to State 14
    ctl.onStateFocus(kStateConfirmClr, true, sink);
    assert(ctl.handleAction(kActConfCancel, sink));
    assert(ctl.pendingToken[0] == '\0');
    assert(ms.lastEventId == kEvFocusControl);

    // Re-prepare & execute real CLEAR_CONFIRM
    ctl.onStateFocus(kStateControl, true, sink);
    assert(ctl.handleAction(kActCtrlPrepare, sink));
    assert(ctl.pendingToken[0] != '\0');
    assert(ms.lastEventId == kEvFocusConfirm);

    ctl.onStateFocus(kStateConfirmClr, true, sink);
    assert(ctl.handleAction(kActConfExecute, sink));
    assert(ctl.pendingToken[0] == '\0');
    assert(ms.lastEventId == kEvFocusControl);
    assert(strstr(ctl.receiptMsg, "Clear OK") != NULL);
    assert(ctl.snap.ecus[1].totalDtcs == 0); // Verified re-read 1 -> 0!

    // Export RAM report
    assert(ctl.handleAction(kActCtrlExport, sink));
    struct stat stbuf;
    assert(stat(exp, &stbuf) == 0 && stbuf.st_size > 100);

    // Toggle polling off -> interlock must lock & Page 1/4 must render with 0 missing glyphs
    assert(ctl.snap.pollingEnabled);
    assert(ctl.handleAction(kActCtrlPolling, sink));
    assert(!ctl.snap.pollingEnabled);
    assert(ms.lastBoolVal == false);
    assert(strstr(ms.lastData[2], "MOST polling off") != NULL);
    ctl.onStateFocus(kStateMain, true, sink);
    assert(ctl.handleAction(kActTbSelPage1, sink) && ms.lastImgSize < 300000);
    assert(ctl.handleAction(kActTbSelPage4, sink) && ms.lastImgSize < 300000);
    assert(missingGlyphCount() == 0);
    ctl.onStateFocus(kStateControl, true, sink);
    // Toggle polling back on -> resumes cleanly
    assert(ctl.handleAction(kActCtrlPolling, sink));
    assert(ctl.snap.pollingEnabled);
    assert(ms.lastBoolVal == true);

    // Verify onWorkTick and action double-click guard while async op is running
    ctl.asyncRunning = true;
    ctl.snap.workerOnline = true;
    ctl.missStreak = 0;
    snprintf(ctl.pendingToken, sizeof(ctl.pendingToken), "TESTTOK");
    ctl.pendingExpireMs = 1; // already past deadline, must NOT expire while async in flight
    ctl.focusedState = kStateConfirmClr;
    ms.eventCalls = 0;
    ctl.onWorkTick(sink);
    assert(ctl.snap.workerOnline);
    assert(ctl.missStreak == 0);
    assert(strcmp(ctl.pendingToken, "TESTTOK") == 0);
    assert(ms.eventCalls == 0);
    // Double-click guard must ignore concurrent prepare/execute/cancel
    snprintf(ctl.receiptMsg, sizeof(ctl.receiptMsg), "KEEP_ME");
    assert(ctl.handleAction(kActCtrlPrepare, sink));
    assert(ctl.handleAction(kActConfExecute, sink));
    assert(ctl.handleAction(kActConfCancel, sink));
    assert(strcmp(ctl.receiptMsg, "KEEP_ME") == 0);
    ctl.asyncRunning = false;
    ctl.clearPendingToken();
    ctl.focusedState = kStateControl;

    // Test real pthread async path (syncAsyncForTest = false)
    ctl.syncAsyncForTest = false;
    assert(ctl.handleAction(kActCtrlPrepare, sink));
    for (int i = 0; i < 100 && ctl.isAsyncBusy(); ++i) {
        usleep(10000);
        ctl.pollAsyncCompletion(sink);
    }
    assert(!ctl.isAsyncBusy());
    assert(ctl.asyncJoined); // helper pthread immediately reclaimed on completion
    assert(ctl.pendingToken[0] != '\0');
    assert(ms.lastEventId == kEvFocusConfirm);

    ctl.onStateFocus(kStateControl, false, sink);
    ctl.flushPendingUnfocus(true);
    stopWorker(pid, sock);
    unlink(exp);
    printf("[PASS] testIgnOffTwoStepClearAndControls (including real pthread async path)\n");
}

static void testDtcDictionaryAnd32DtcSnapshot() {
    size_t count = 0;
    const DtcDictEntry* tbl = dtcDictTable(&count);
    assert(tbl != NULL && count >= 100);
    for (size_t i = 1; i < count; ++i) {
        assert(tbl[i - 1].code < tbl[i].code); // strictly ascending, zero duplicates
        assert(tbl[i].descCn != NULL && tbl[i].descCn[0] != '\0');
    }
    // Verify ALL 16 real-car Log 50 DTCs resolve cleanly
    static const uint32_t kRealCar16[16] = {
        0x480ACFu, 0x804033u, 0x804080u, 0x8040B9u,
        0x8040BBu, 0x8040BDu, 0x80434Au, 0xB7F85Au,
        0xB7F89Cu, 0xB7F8CDu, 0xB7F8E5u, 0xCF3A51u,
        0xE114BCu, 0xE1C440u, 0xE1C448u, 0xE1C603u
    };
    for (int i = 0; i < 16; ++i) {
        const char* cn = lookupDtcCn(kRealCar16[i]);
        assert(cn != NULL && cn[0] != '\0');
    }
    // Unlisted code must return NULL (never fabricate!)
    assert(lookupDtcCn(0xABCDEFu) == NULL);

    // Verify 32-DTC snapshot parsing capacity (up from 16)
    char snapText[4096];
    size_t pos = static_cast<size_t>(snprintf(
        snapText, sizeof(snapText),
        "OK SNAPSHOT\nSCAN_DONE=1\nECU.5=63,HU,1,01,15,32,2,0,00\n"));
    for (int i = 0; i < 32; ++i) {
        pos += static_cast<size_t>(snprintf(
            snapText + pos, sizeof(snapText) - pos,
            "DTC.5.%d=%06X:%02X\n", i, 0xB7F800u + static_cast<unsigned>(i),
            (i < 2) ? 0x2Fu : 0x28u));
    }
    snprintf(snapText + pos, sizeof(snapText) - pos, "END\n");
    StatsSnapshot parsed;
    assert(parseSnapshotText(snapText, parsed));
    assert(parsed.ecus[5].storedDtcs == 32);
    assert(parsed.ecus[5].dtcs[0].code == 0xB7F800u && parsed.ecus[5].dtcs[0].status == 0x2Fu);
    assert(parsed.ecus[5].dtcs[31].code == 0xB7F81Fu && parsed.ecus[5].dtcs[31].status == 0x28u);
    printf("[PASS] testDtcDictionaryAnd32DtcSnapshot (%zu curated codes, 16/16 real-car Log 50 verified, 32-DTC parse ok)\n", count);
}

static void testDtcDetailNativeListFlow(const char* workerBin) {
    // 1. Offline State 16 renders a single informative card
    {
        Controller ctl;
        ctl.resetPaths("/tmp/mstats_test_data", "/tmp/mstats_nonexistent_dtc.sock");
        MockSinkState ms;
        ModelSink sink = makeMockSink(ms);
        ctl.onStateFocus(kStateDtcDetail, true, sink);
        assert(ms.listCalls == 1);
        assert(ms.lastListModel == kModListDtc);
        assert(ms.lastListCount == 1);
        assert(strstr(ms.lastListRows[0].col0, "Worker disconnected") != NULL);
        assert(strstr(ms.lastData[7], "Worker disconnected") != NULL);
    }

    // 2. Live mock worker (ign_off): EGS 1 active DTC + cycle ECUs + dirty-diff + clear return to State 16
    {
        const char* sock = "/tmp/mstats_host_dtcdetail.sock";
        const char* exp  = "/tmp/mstats_host_dtcdetail_exp.txt";
        pid_t pid = spawnMockWorker(workerBin, "ign_off", sock, exp);

        Controller ctl;
        ctl.resetPaths("/tmp/mstats_test_data", sock);
        ctl.syncAsyncForTest = true;
        MockSinkState ms;
        ModelSink sink = makeMockSink(ms);

        // State 14 shows DTC detail entry button with count for EGS (1)
        ctl.onStateFocus(kStateControl, true, sink);
        assert(strstr(ms.lastData[6], "View EGS (0x18) DTCs (1 codes)") != NULL);

        // Enter State 16 -> renders EGS DTC list (1 row: CF3A51, 当前, English description)
        ctl.onStateFocus(kStateDtcDetail, true, sink);
        assert(ms.listCalls == 1);
        assert(ms.lastListModel == kModListDtc);
        assert(ms.lastListCount == 1);
        assert(strstr(ms.lastListRows[0].col0, "01 · CF3A51") != NULL);
        assert(strstr(ms.lastListRows[0].col1, "Current / 0x2F") != NULL);
        assert(strstr(ms.lastListRows[0].col2, "DME") != NULL);
        assert(strstr(ms.lastData[7], "Clear all EGS (0x18) DTCs (1 codes") != NULL);

        // Dirty-diff check: identical onWorkTick MUST emit 0 extra list updates (preserves scroll position!)
        ctl.onWorkTick(sink);
        assert(ms.listCalls == 1);

        // OPTION switch ECU -> cycles to DSC, BDC, KOMBI, HU, DME, back to EGS
        assert(ctl.handleAction(kActDtcNextEcu, sink)); // idx 2 = DSC
        assert(ctl.snap.selectedEcuIdx == 2);
        assert(ms.listCalls == 2);
        for (int i = 0; i < 4; ++i) {
            assert(ctl.handleAction(kActDtcNextEcu, sink));
        }
        assert(ctl.snap.selectedEcuIdx == 0); // DME (0 DTCs -> "No fault codes" / "Normal")
        assert(ms.lastListCount == 1);
        assert(strstr(ms.lastListRows[0].col0, "no DTCs") != NULL);
        assert(strstr(ms.lastListRows[0].col1, "Normal") != NULL);

        // Switch back to EGS (idx 1)
        assert(ctl.handleAction(kActDtcNextEcu, sink));
        assert(ctl.snap.selectedEcuIdx == 1);
        assert(strstr(ms.lastListRows[0].col0, "CF3A51") != NULL);

        // Clear from State 16 -> jumps to State 15 -> Cancel returns to State 16!
        assert(ctl.handleAction(kActDtcClearPrep, sink));
        assert(ms.lastEventId == kEvFocusConfirm);
        ctl.onStateFocus(kStateConfirmClr, true, sink);
        assert(ctl.handleAction(kActConfCancel, sink));
        assert(ms.lastEventId == kEvFocusDtcDetail);

        // Clear from State 16 -> Confirm -> clears EGS 1 -> 0 and returns to State 16 with updated list!
        ctl.onStateFocus(kStateDtcDetail, true, sink);
        assert(ctl.handleAction(kActDtcClearPrep, sink));
        assert(ms.lastEventId == kEvFocusConfirm);
        ctl.onStateFocus(kStateConfirmClr, true, sink);
        assert(ctl.handleAction(kActConfExecute, sink));
        assert(ms.lastEventId == kEvFocusDtcDetail);
        assert(ctl.snap.ecus[1].totalDtcs == 0);
        assert(ms.lastListCount == 1);
        assert(strstr(ms.lastListRows[0].col0, "no DTCs") != NULL);
        assert(strstr(ms.lastData[7], "Clear OK") != NULL);

        // Verify unknown code fallback formatting directly
        ctl.snap.ecus[1].totalDtcs = 1;
        ctl.snap.ecus[1].storedDtcs = 1;
        ctl.snap.ecus[1].dtcs[0].code = 0xABCDEFu;
        ctl.snap.ecus[1].dtcs[0].status = 0x89u;
        ctl.listCacheValid = false;
        ctl.pushDtcDetailModels(sink);
        assert(ms.lastListCount == 1);
        assert(strstr(ms.lastListRows[0].col0, "01 · ABCDEF") != NULL);
        assert(strstr(ms.lastListRows[0].col1, "MIL ON / 0x89") != NULL);
        assert(strstr(ms.lastListRows[0].col2, "Unlisted OEM code") != NULL);

        ctl.onStateFocus(kStateDtcDetail, false, sink);
        ctl.flushPendingUnfocus(true);
        stopWorker(pid, sock);
        unlink(exp);
    }

    // 3. Engine running (idle) interlock rejection on State 16 must show receipt in top button 508!
    {
        const char* sock = "/tmp/mstats_host_dtcidle.sock";
        const char* exp  = "/tmp/mstats_host_dtcidle_exp.txt";
        pid_t pid = spawnMockWorker(workerBin, "idle", sock, exp);

        Controller ctl;
        ctl.resetPaths("/tmp/mstats_test_data", sock);
        ctl.syncAsyncForTest = true;
        MockSinkState ms;
        ModelSink sink = makeMockSink(ms);

        ctl.onStateFocus(kStateDtcDetail, true, sink);
        ms.eventCalls = 0;
        assert(ctl.handleAction(kActDtcClearPrep, sink));
        assert(ms.eventCalls == 0); // MUST stay on State 16!
        assert(strstr(ms.lastData[7], "stop engine") != NULL);

        ctl.onStateFocus(kStateDtcDetail, false, sink);
        ctl.flushPendingUnfocus(true);
        stopWorker(pid, sock);
        unlink(exp);
    }
    printf("[PASS] testDtcDetailNativeListFlow (offline, HeaderAndDetail cards, dirty-diff, clear return to State 16, interlock feedback)\n");
}

int main(int argc, char** argv) {
    const char* workerBin = (argc > 1) ? argv[1] : "./build/mini_stats_worker_host";
    testUtf8ToUtf16();
    testTranslateWorkerErrorExactStrings();
    testDtcDictionaryAnd32DtcSnapshot();
    testOfflineAndBounding();
    testIdleInterlockAndDirtyDiff(workerBin);
    testIgnOffTwoStepClearAndControls(workerBin);
    testDtcDetailNativeListFlow(workerBin);
    printf("ALL HOST PLUGINAPP TESTS PASSED\n");
    return 0;
}
