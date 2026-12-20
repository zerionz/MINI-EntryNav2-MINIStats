// RHMI IDs for MiniStatsApp (EntryNav2 PluginApp).
// Allocated slot: pluginAppConnector=214, entryButtonFocusID=32755, weight=220, img=58001 (OnlineServices).
#ifndef MINI_STATS_IDS_HPP
#define MINI_STATS_IDS_HPP

namespace mstats {

enum StateId {
    kStateMain       = 10, // 原生左侧旋钮图标栏 (<toolbarHmiState>) + 1280x480 单画布四页切换
    kStateControl    = 14, // 原生 RHMI 旋钮操作台 (扫描/选模块/明细入口/清码触发/轮询开关/导出)
    kStateConfirmClr = 15, // 二级清码确认弹窗页 (单模块确认，仅经 focusEvent 95 进入)
    kStateDtcDetail  = 16  // 原生 HeaderAndDetail 滚动故障码明细页 (LT_Button_A4A_2Row_3Text_CurDyn)
};

enum ActionId {
    // HMI state transitions (reusable across menus)
    kHmiGoMain       = 100,
    kHmiGoControl    = 104,
    kHmiGoDtcDetail  = 106,

    // Interactive RA actions (STRICT 1:1 binding per component!)
    kActOptScan      = 201, // OPTION on Main -> scan all 6 ECUs
    kActCtrlScan     = 210, // Control page -> scan all 6 ECUs
    kActCtrlCycleEcu = 211, // Control page -> cycle target ECU (DME/EGS/DSC/BDC/KOMBI/HU)
    kActCtrlPrepare  = 212, // Control page -> CLEAR_PREPARE (interlock check + jump State 15 if OK)
    kActCtrlPolling  = 213, // Control page -> checkbox MOST auto polling
    kActCtrlExport   = 214, // Control page -> EXPORT_RAM (/tmp/mini_stats_last.txt)
    kActDtcClearPrep = 215, // DTC Detail page -> CLEAR_PREPARE for current ECU (return to State 16)
    kActDtcRefresh   = 216, // DTC Detail OPTION -> scan all 6 ECUs (19 02 AF)
    kActDtcNextEcu   = 217, // DTC Detail OPTION -> switch to next ECU
    kActConfExecute  = 220, // Confirm page -> CLEAR_CONFIRM <ecu> <token>
    kActConfCancel   = 221, // Confirm page -> cancel & return to caller state (14 or 16)

    // Toolbar button selectActions (fire immediately on iDrive rotary wheel highlight!)
    kActTbSelPage1   = 231,
    kActTbSelPage2   = 232,
    kActTbSelPage3   = 233,
    kActTbSelPage4   = 234,

    // Toolbar button press/touch actions (knob click or touchscreen tap on rail icon)
    kActTbGoPage1    = 241,
    kActTbGoPage2    = 242,
    kActTbGoPage3    = 243,
    kActTbGoPage4    = 244,

    // OPTION menu page-switch fallback actions (strict 1:1 binding)
    kActOptGoPage1   = 251,
    kActOptGoPage2   = 252,
    kActOptGoPage3   = 253,
    kActOptGoPage4   = 254
};

enum EventId {
    kEvFocusMain      = 90,
    kEvFocusControl   = 94,
    kEvFocusConfirm   = 95,
    kEvFocusDtcDetail = 96
};

enum ModelId {
    // Entry icon & preview
    kModEntryImage   = 4,
    kModPreview      = 22,

    // Native left controlbar monochrome 63x54 icon models (58011..58015)
    kModTbImgEngine  = 51,
    kModTbImgFuel    = 52,
    kModTbImgEcu     = 53,
    kModTbImgClear   = 54,
    kModTbImgConsole = 55,

    // Single 1280x480 software-rendered canvas model (renders activeCanvasPage 0..3)
    kModImgCanvas    = 109,

    // Boolean model for MOST polling checkbox
    kModBoolPolling  = 301,

    // Static TextID models
    kModTxtApp        = 400,
    kModTxtPage1      = 401,
    kModTxtPage2      = 402,
    kModTxtPage3      = 403,
    kModTxtPage4      = 404,
    kModTxtControl    = 405,
    kModTxtScan       = 406,
    kModTxtPolling    = 407,
    kModTxtExport     = 408,
    kModTxtConfirm    = 409,
    kModTxtCancel     = 410,
    kModTxtConfTitle  = 412,
    kModTxtBackMain   = 413,
    kModTxtDtcTitle   = 414,
    kModTxtDtcRefresh = 415,
    kModTxtDtcNextEcu = 416,

    // Dynamic UTF-16 data models (Control, Confirm, and DTC Detail states)
    kModDynTargetEcu   = 501, // "目标模块：EGS (0x18) · 1 活跃 / 共 1 码"
    kModDynClearBtn    = 502, // "清除 EGS (0x18) 故障码 (14 FF FF FF)…"
    kModDynInterlock   = 503, // "安全互锁：0 km/h · 0 RPM · 已解锁允许清码"
    kModDynReceipt     = 504, // "回执：..."
    kModDynConfWarn    = 505, // "确认清除 EGS (0x18) 全部故障码？"
    kModDynConfHint    = 506, // "要求：挂 P 挡 + 熄火通电 (0 RPM) · 令牌 15 秒有效"
    kModDynViewDtcBtn  = 507, // "查看 EGS (0x18) 故障码明细 (1 条) →"
    kModDynDtcClearBtn = 508, // "清除 EGS (0x18) 全部故障码 (1 条 · 14 FF FF FF)…"

    // Native HeaderAndDetail 3-column list model (LT_Button_A4A_2Row_3Text_CurDyn)
    kModListDtc        = 550
};

} // namespace mstats

#endif // MINI_STATS_IDS_HPP
