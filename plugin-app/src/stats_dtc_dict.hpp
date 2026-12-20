// Compact, verified MINI F56 / BMW UKL1 (B38/B48, Aisin 8AT, DSC, BDC, KOMBI, EntryNav2 HU)
// Chinese DTC lookup table (C++98, static .rodata, O(log N) binary search, zero heap).
// Unlisted codes return NULL so UI displays the raw hex code + status byte without guessing.
#ifndef MINI_STATS_DTC_DICT_HPP
#define MINI_STATS_DTC_DICT_HPP

#include <stddef.h>
#include <stdint.h>

namespace mstats {

struct DtcDictEntry {
    uint32_t    code;
    const char* descCn;
};

inline const DtcDictEntry* dtcDictTable(size_t* outCount) {
    static const DtcDictEntry kTable[] = {
        { 0x101F01u, "Implausible intake manifold pressure / air mass calculation (intake leak common)" },
        { 0x102001u, "Air mass flow too high (intake duct or air flow meter fault)" },
        { 0x102002u, "Air mass flow too low (intake leak or air flow meter fault)" },
        { 0x102A22u, "Air flow meter (HFM): signal fault or out of range" },
        { 0x104B01u, "Post-boost intake temperature sensor: signal fault" },
        { 0x108A10u, "Pre-throttle intake temperature sensor: short to positive or open circuit" },
        { 0x10B101u, "Coolant temperature sensor: signal fault or implausible rate of change" },
        { 0x110001u, "Cylinder injection shutoff: misfire or low oil pressure protection triggered" },
        { 0x118001u, "Mixture control: too lean" },
        { 0x118002u, "Mixture control: too rich" },
        { 0x118401u, "Mixture control: long-term lean (deviation limit exceeded)" },
        { 0x118402u, "Mixture control: long-term rich (deviation limit exceeded)" },
        { 0x119001u, "High-pressure fuel rail sensor: signal fault" },
        { 0x11A002u, "High-pressure fuel system: pressure too low at injection start" },
        { 0x11A401u, "High-pressure fuel system: pressure builds too slowly during cold start" },
        { 0x11B401u, "High-pressure fuel system: rail pressure below target" },
        { 0x120308u, "Boost pressure control: boost too low (pipe or diverter valve leak)" },
        { 0x120408u, "Boost pressure control: boost disabled (reduced-power protection)" },
        { 0x120908u, "Boost pressure control: boost too high" },
        { 0x121001u, "Boost pressure sensor: short to positive" },
        { 0x121002u, "Boost pressure sensor: short to ground" },
        { 0x123401u, "Electric wastegate: limit position learning incomplete" },
        { 0x123431u, "Electric wastegate: mechanical sticking or position deviation" },
        { 0x123432u, "Electric wastegate: excessive closed-position deviation" },
        { 0x12B101u, "Upstream O2 sensor heater: short to positive" },
        { 0x12B102u, "Upstream O2 sensor heater: short to ground" },
        { 0x12B104u, "Upstream O2 sensor heater: open circuit" },
        { 0x12B301u, "Downstream O2 sensor heater: short to positive" },
        { 0x12B302u, "Downstream O2 sensor heater: short to ground" },
        { 0x12B304u, "Downstream O2 sensor heater: open circuit" },
        { 0x12C101u, "Upstream wideband O2 sensor: signal fault or aging" },
        { 0x12CF01u, "Post-catalyst O2 sensor: signal fault" },
        { 0x130104u, "Intake VANOS solenoid: sticking or target phase not reached" },
        { 0x130108u, "Intake VANOS: position deviation or control fault" },
        { 0x130304u, "Exhaust VANOS solenoid: sticking or target phase not reached" },
        { 0x130308u, "Exhaust VANOS: position deviation or control fault" },
        { 0x130E20u, "Intake camshaft/crankshaft phase deviation (timing mechanism fault)" },
        { 0x130F20u, "Exhaust camshaft/crankshaft phase deviation (timing mechanism fault)" },
        { 0x133011u, "Valvetronic: supply voltage fault" },
        { 0x133E10u, "Valvetronic disabled (servo motor / eccentric shaft fault)" },
        { 0x134F04u, "Valvetronic eccentric shaft sensor: signal fault" },
        { 0x135808u, "Valvetronic servo motor: position sensor fault or mechanical sticking" },
        { 0x140001u, "Multiple-cylinder misfire (fuel shutoff protection triggered)" },
        { 0x140002u, "Multiple-cylinder misfire affecting emissions" },
        { 0x140010u, "Random / multiple-cylinder combustion misfire" },
        { 0x140101u, "Cylinder 1 misfire (fuel shutoff protection triggered)" },
        { 0x140102u, "Cylinder 1 misfire affecting emissions" },
        { 0x140110u, "Cylinder 1 misfire (spark plug / coil / injector common)" },
        { 0x140201u, "Cylinder 2 misfire (fuel shutoff protection triggered)" },
        { 0x140202u, "Cylinder 2 misfire affecting emissions" },
        { 0x140210u, "Cylinder 2 misfire (spark plug / coil / injector common)" },
        { 0x140301u, "Cylinder 3 misfire (fuel shutoff protection triggered)" },
        { 0x140302u, "Cylinder 3 misfire affecting emissions" },
        { 0x140310u, "Cylinder 3 misfire (spark plug / coil / injector common)" },
        { 0x140401u, "Cylinder 4 misfire (fuel shutoff protection triggered)" },
        { 0x140402u, "Cylinder 4 misfire affecting emissions" },
        { 0x140410u, "Cylinder 4 misfire (spark plug / coil / injector common)" },
        { 0x150302u, "Cylinder 1 ignition coil: primary circuit short or open" },
        { 0x150402u, "Cylinder 2 ignition coil: primary circuit short or open" },
        { 0x150502u, "Cylinder 3 ignition coil: primary circuit short or open" },
        { 0x150602u, "Cylinder 4 ignition coil: primary circuit short or open" },
        { 0x160001u, "Crankshaft position sensor: signal lost or synchronization fault" },
        { 0x160501u, "Intake camshaft position sensor: signal fault" },
        { 0x160601u, "Exhaust camshaft position sensor: signal fault" },
        { 0x180001u, "Catalyst efficiency below threshold (modified downpipe or aging common)" },
        { 0x190302u, "EVAP ventilation system: leak detection fault" },
        { 0x191C02u, "EVAP purge valve: stuck open (common on B48)" },
        { 0x1A2008u, "Electric cooling fan: control signal fault or fan not turning" },
        { 0x1A2108u, "Main coolant pump / thermal management: control or speed fault" },
        { 0x1B0A21u, "Oil level sensor: measurement or communication fault" },
        { 0x1C0101u, "Oil pressure control: static pressure too low" },
        { 0x1C0102u, "Oil pressure control: dynamic pressure too low" },
        { 0x1C2002u, "Oil pump pressure control valve: pressure too high or mechanical sticking" },
        { 0x1D2008u, "Map-controlled thermostat / thermal management: stuck open (coolant too cold)" },
        { 0x1D2404u, "Map-controlled thermostat heater: open circuit" },
        { 0x1F0514u, "DME immobilizer (EWS): tamper protection or start authorization failed" },
        { 0x1F2108u, "DME coding / power-class mismatch (common after ECU programming)" },
        { 0x21A02Du, "Combustion control: unstable idle or injection correction limit exceeded" },
        { 0x21A02Fu, "Combustion control: rough cold-start idle or mixture correction limit exceeded" },
        { 0x420106u, "Transmission Park microswitch fault (F56 roll-away warning common)" },
        { 0x420261u, "Transmission oil temperature sensor: out of range or temperature too high" },
        { 0x420311u, "Torque converter lockup clutch (TCC): slip limit exceeded" },
        { 0x420641u, "Gear selector (GWS): position signal or communication fault" },
        { 0x48002Cu, "Tire pressure monitoring (RDC): low pressure or pressure loss warning" },
        { 0x480115u, "Tire pressure monitoring (RDC): sensor signal lost or battery depleted" },
        { 0x480686u, "Front-left wheel speed sensor: signal fault or open circuit" },
        { 0x480687u, "Front-right wheel speed sensor: signal fault or open circuit" },
        { 0x480688u, "Rear-left wheel speed sensor: signal fault or open circuit" },
        { 0x480689u, "Rear-right wheel speed sensor: signal fault or open circuit" },
        { 0x48070Eu, "DSC supply voltage too low (weak battery common)" },
        { 0x480710u, "DSC supply voltage too high" },
        { 0x4809ABu, "DSC system supply too low (undervoltage protection)" },
        { 0x480A11u, "Front brake pad wear sensor: replacement threshold reached or open circuit" },
        { 0x480A12u, "Rear brake pad wear sensor: replacement threshold reached or open circuit" },
        { 0x480ACFu, "Wheel-hop / drivetrain anti-judder function triggered (information record)" },
        { 0x480AF0u, "Steering angle sensor (SZL): not initialized or signal fault" },
        { 0x48279Bu, "Electric power steering (EPS): supply voltage low" },
        { 0x804011u, "BDC supply voltage too low (battery undervoltage)" },
        { 0x804029u, "Power management: excessive battery sleep current warning" },
        { 0x80402Fu, "Power management: battery deep-discharge protection triggered" },
        { 0x804033u, "Wake-up protection: wake input inhibited" },
        { 0x804080u, "Ignition on, engine off: low battery starting capability warning" },
        { 0x804081u, "Power management: severely discharged or aging battery (test/replacement advised)" },
        { 0x8040B9u, "Terminal 30B switched off: starting capability protection threshold reached" },
        { 0x8040BBu, "Terminal 30B active too long or battery charge at lower limit" },
        { 0x8040BDu, "Terminal 30F reset or protective power cutoff" },
        { 0x8040C1u, "Terminal 30F switched off: sustained excessive sleep current" },
        { 0x8041A8u, "Left low beam / LED headlight module: fault or open circuit" },
        { 0x8041A9u, "Right low beam / LED headlight module: fault or open circuit" },
        { 0x8041B6u, "Headlight leveling (LWR): level sensor fault" },
        { 0x8041F5u, "Left daytime running / position light: fault or open circuit" },
        { 0x8041F6u, "Right daytime running / position light: fault or open circuit" },
        { 0x804201u, "Remote key / comfort access: interior antenna circuit fault" },
        { 0x80434Au, "Rear window heater relay: open circuit or short to positive" },
        { 0x804415u, "Intelligent battery sensor (IBS): LIN bus communication fault" },
        { 0x804882u, "Left rear tail / brake light: open circuit or fault" },
        { 0x804883u, "Right rear tail / brake light: open circuit or fault" },
        { 0xB7F805u, "Head unit to microphone 1: open circuit" },
        { 0xB7F80Fu, "Head unit to reversing camera: communication interrupted" },
        { 0xB7F81Au, "Head unit internal cooling fan: speed fault or stalled" },
        { 0xB7F85Au, "Head unit to antenna amplifier: FM1 antenna open circuit" },
        { 0xB7F86Bu, "Head unit to USB port: supply short or overcurrent protection" },
        { 0xB7F87Au, "Head unit overtemperature protection: internal temperature above threshold" },
        { 0xB7F89Cu, "No GPS satellite signal received in the last 40 km" },
        { 0xB7F8C3u, "Head unit to center display (CID): APIX video communication interrupted" },
        { 0xB7F8C6u, "Head unit to center display (CID): handshake or resolution fault" },
        { 0xB7F8CDu, "Head unit to antenna amplifier: FM2 antenna open circuit" },
        { 0xB7F8E5u, "Head unit console / SSH debugging enabled (common in engineering mode)" },
        { 0xB7F8F7u, "Head unit software and vehicle configuration mismatch (information record)" },
        { 0xCF2101u, "EGS communication: engine message from DME not received" },
        { 0xCF2501u, "EGS communication: wheel/vehicle speed message from DSC not received" },
        { 0xCF3A51u, "Invalid combined signal from DME (common persistent F56 8AT stock-software code)" },
        { 0xE1145Cu, "Instrument cluster: BDC bus message not received" },
        { 0xE1147Au, "Instrument cluster: DSC speed/chassis message not received" },
        { 0xE114BCu, "Instrument cluster: MOST optical bus communication fault" },
        { 0xE12C1Cu, "Instrument cluster: head-up display (HUD) interface communication fault" },
        { 0xE1C440u, "Head unit reset recorded" },
        { 0xE1C448u, "MOST bus actual node configuration incomplete" },
        { 0xE1C603u, "Head unit Ethernet reset (ENET connection/disconnection common)" },
    };
    if (outCount) *outCount = sizeof(kTable) / sizeof(kTable[0]);
    return kTable;
}

inline const char* lookupDtcCn(uint32_t code) {
    size_t n = 0;
    const DtcDictEntry* tbl = dtcDictTable(&n);
    size_t lo = 0;
    size_t hi = n;
    while (lo < hi) {
        size_t mid = lo + ((hi - lo) >> 1);
        if (tbl[mid].code < code) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    if (lo < n && tbl[lo].code == code) {
        return tbl[lo].descCn;
    }
    return NULL;
}

} // namespace mstats

#endif // MINI_STATS_DTC_DICT_HPP
