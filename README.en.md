> **English UI fork:** All four dashboards, OPTION/console/settings menus, DTC details, confirmation dialogs, worker results and the 139-entry DTC dictionary use English. The visible author credit has been removed; licensing and source attribution remain intact. Build a new ARM package before installing; upstream releases do not include these changes.

# MINI EntryNav2 Native Telemetry & 6-ECU Diagnostics Suite (`MINI-EntryNav2-MINIStats`)

**Language / 语言:** [简体中文](README.md) | [English](README.en.md)

> **If you find this project useful or inspiring, please consider giving it a Star ⭐!**
>
> **Sister Projects (all three native plugins co-exist stably on a 2021 MINI F56 JCW):**
> - **[MINI EntryNav2 CarPlay → OEM Optical MOST HUD (`mini-entrynav2-carplay-hud`)](https://github.com/cerary/mini-entrynav2-carplay-hud)**: Projects real-time iPhone CarPlay vector turn-by-turn guidance onto the factory optical windshield MOST HUD.
> - **[MINI EntryNav2 JCW Concentric Sport Gauge (`MINI-EntryNav2-JCW-Gauge`)](https://github.com/cerary/MINI-EntryNav2-JCW-Gauge)**: Native 1280×480 concentric JCW sport instrument PluginApp reading 26+ live CDS vehicle metrics.
>
> **Original Authorship & Noncommercial License**: All C / C++98 source code in this repository (`mini_stats_worker` daemon, `libMiniStatsApp.so` native EntryNav2 PluginApp, 1280×480 software renderer, native `HeaderAndDetail` scrollable DTC list integration, curated F56 Chinese DTC dictionary, and host test suite) was **written from scratch by the author** and is licensed under the **[PolyForm Noncommercial License 1.0.0](LICENSE)** — strictly for personal study, research, and noncommercial personal use (**commercial use is strictly prohibited**).

A pure in-car **MOST bus real-time telemetry and multi-ECU diagnostics suite** built specifically for the **MINI F56 JCW (EntryNav2 ARMv7 Linux 3.12.25, 1280×480 display)**. Zero external OBD dongles, zero extra wiring, and zero OBD-II port occupation — mounted natively inside the factory **MINI Connected / OnlineServices** menu with full iDrive rotary knob, touchscreen, and `OPTION` key control.

> **🚗 Vehicle Compatibility & Prerequisites (Read First):**
> - All UDS / OBD-II DID definitions, B48 + Aisin 8AT calibrations, `<toolbarHmiState>` curved-rail safe bounds (`x = 4..1100`), native `HeaderAndDetail` scrollable DTC cards, and the 139-entry F56 DTC dictionary were developed and verified on a **2021 MINI F56 JCW (EntryNav2 firmware `202005181837`, `eglibc 2.15`)**.
> - Extracting OEM libraries for linking and deploying to the head unit **requires existing `root` SSH access to your EntryNav2 unit**. **For OEM copyright, safety, and compliance reasons, this repository does NOT provide any head-unit unlock methods, root keys, or flashing guides.**
> - This repository contains source code, monochrome icons, offline build/audit scripts, unit tests, and deployment templates only — **no OEM proprietary binaries (`runtime.tar` / `libvmost*` / `libAppFramework.A.so` / `libCoreFramework.A.so`) or private companion APKs are included**.

---

## 1. Real-Car On-Unit Photos (2021 MINI F56 JCW · EntryNav2)

> Captured directly on the factory **2021 MINI F56 JCW EntryNav2** circular center display running pure MOST (`0x06/0xF0`) live telemetry with zero external OBD dongles.

<p align="center">
  <img src="docs/images/real_01_engine_overview.jpg" alt="Real-car photo 01 - Engine Core Overview" width="46%" /><br/>
  <sub><b>View 1 · Engine Core Overview</b>: B48 @ 1001 RPM · Oil Pressure 2.47 bar · Fuel Rail 350.0 bar · 12V 13.90 V · 6/6 ECUs Online</sub>
</p>

| View 2 · Fuel, O2 & 8/8 OBD Emission Readiness | View 3 · Full 6-ECU UDS Health Check (4.69s) |
| :---: | :---: |
| ![Real-car photo 02 - Fuel and Emissions](docs/images/real_02_fuel_emissions.jpg) | ![Real-car photo 03 - 6-ECU UDS Scan](docs/images/real_03_ecu_health.jpg) |

<p align="center">
  <img src="docs/images/real_04_interlock_console.jpg" alt="Real-car photo 04 - Clear Interlock Console" width="52%" /><br/>
  <sub><b>View 4 · Rotary Control Console & Live Safety Interlock</b>: Automatically locks out DTC clearing at 706 RPM idle (requires 0 km/h &amp; 0 RPM ignition-on)</sub>
</p>

---

## 2. Visual Feature Showcase (3:4 Code-Rendered Posters)

| 01 · Overview & Architecture | 02 · Live Telemetry: Engine Core & Fuel/Emissions |
| :---: | :---: |
| ![P01 Cover](docs/images/poster_01_cover.png) | ![P02 Telemetry](docs/images/poster_02_telemetry.png) |

| 03 · 6-ECU UDS Scan & Interlock Dashboard | 04 · Native Console & Two-Step Clear Confirmation |
| :---: | :---: |
| ![P03 6-ECU & Interlock](docs/images/poster_03_ecu_interlock.png) | ![P04 Console & Confirm](docs/images/poster_04_console_confirm.png) |

<p align="center">
  <img src="docs/images/poster_05_dtc_detail_flow.png" alt="P05 Native Scrollable DTC Detail & Flow" width="52%" />
</p>

---

## 3. Key Architecture & Automotive Safety Highlights

- **Strict Process Isolation (`mini_stats_worker` + `MiniStatsApp`)**: `libMiniStatsApp.so` inside `HmiMain3D` has **zero `libvmostclient` / `libcds` linkage** and communicates exclusively via bounded non-blocking `AF_UNIX` IPC (`/tmp/mini_stats.sock`, `≤ 25 ms`). Heavy clear-interlock and clear-confirm operations run on a dedicated helper pthread so `HmiMain3D` never blocks.
- **Zero Idle Bus Traffic**: Leaving the app triggers `SET_PAGE NONE` after a 350 ms intra-app debounce, dropping MOST polling to **0 tx / 0 CPU**. A one-click `MOST Auto Polling` toggle on the console also silences all diagnostic traffic before visiting a dealer (ISTA).
- **4 Live Canvas Views (`State 10 · <toolbarHmiState>`)**: Native left curved icon rail (`selectAction` zero-flicker switching + FNV-1a dirty-diff caching + reusable `zlib` stream):
  1. **Engine Core (`2 Hz`)**: Relative boost, oil pressure, high-pressure rail, 12V battery (20-segment LED bars), central F56 thermal ring + 6-ECU badges, and 2×4 thermal/AFR/ignition/ST·LT trim/MAF grid.
  2. **Fuel, Emissions & Torque (`1 Hz`)**: Target λ, front/rear O2, fuel rate, exhaust flow, EVAP purge, throttle/dual pedal D·E, actual/friction torque, **8-item Mode 01 OBD Readiness**, RON adaptation, ECU odometer, post-clear distance/warmups, and DME/8AT HW IDs.
  3. **6-ECU UDS Health Check**: Whitelisted `UDS 19 02 AF` batch scan (`DME 0x12 / EGS 0x18 / DSC 0x29 / BDC 0x40 / KOMBI 0x60 / HU 0x63`, ~4.4s) with green/amber/red severity grading and latency readouts.
  4. **Clear Interlock Dashboard**: Live speed (`0 km/h`), RPM (`0 RPM`), MOST channel readiness, and last clear verification receipt.
- **3 Native EntryNav2 RHMI Screens (`States 14 / 15 / 16`)**:
  - **`State 14` Console**: Native vertical list for full-car scan, ECU cycling, jumping to DTC details, single-ECU clear trigger, MOST polling toggle, and RAM-only snapshot export (`/tmp/mini_stats_last.txt`).
  - **`State 15` Two-Step Clear Confirmation**: Only reachable via `focusEvent 95` after real-time `0 km/h` + `0 RPM` + non-`0x02` programming-session verification; issues a 15-second single-use token, sends single-ECU `14 FF FF FF` only (broadcast `0xDF` and write services strictly forbidden), and re-reads DTCs afterward.
  - **`State 16` Native Scrollable DTC Details**: Invokes EntryNav2's native `<raListModel modelType="HeaderAndDetail"/>` (`LT_Button_A4A_2Row_3Text_CurDyn`, **no Speedlock truncation**) with up to **32 DTCs per ECU**, a read-only `.rodata` 139-entry F56 Chinese DTC dictionary (unknown codes shown verbatim without guessing), and **zero plugin/IPC load during rotary scrolling**.
- **Anti-Brick Crash Guard**: Automatic 120-second crash-loop circuit breaker (`app-guard`) plus `/var/local/data/MiniStatsApp/app.disable` kill switch.

---

## 4. Offline Cross-Compilation (macOS / Linux + Zig)

Requires `zig` (`arm-linux-gnueabihf.2.15`, `-mcpu=cortex_a15+neon`), `llvm-readelf`, `llvm-ifs`, `python3` + `Pillow`, and your own extracted EntryNav2 `runtime.tar` / `libvmost*.so.1.6.0`:

```bash
export RUNTIME_TAR=/path/to/your/runtime.tar
export RUNTIME_LIB=/path/to/your/runtime/usr/local/lib

bash build.sh
```

`build.sh` runs all 7 stages: C worker host tests, mock daemon end-to-end two-step clear smoke test, ARMv7 `mini_stats_worker` cross-compile + safety audit, local atlas/topview generation (`build/gen/`), C++98 PluginApp host tests, ARMv7 `libMiniStatsApp.so` cross-compile + 85-symbol offline link verification against `runtime.tar`, and RHMI XML / fake-root install roundtrip tests.

---

## 5. Head-Unit Deployment (RAM-First)

```sh
# 1. RAM-only worker trial (zero flash writes; reverts completely on reboot)
cd /tmp/mini-stats
sh deploy/try-ram.sh

# 2. Persistent install (worker + MiniStatsApp.tar; syncs and restores / to ro)
sh deploy/install.sh
grep ' / ' /proc/mounts   # verify rootfs is ro before rebooting

# 3. Clean uninstall
sh deploy/uninstall.sh [--purge]
```

---

## 6. License

`Copyright (c) 2026 cerary. All rights reserved.`

Licensed under the **[PolyForm Noncommercial License 1.0.0](LICENSE)** — permitted for personal study, research, and noncommercial personal use; **strictly prohibited for any commercial use**.
