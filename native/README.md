# RTL8192EEAirport.kext — native IO80211Family path (macOS 26)

This directory holds the native Wi-Fi target: the same RTL8192EE hardware and
MLME code as the validated Ethernet-mode kext, but hosted on
`IO80211Controller` so the device enumerates as a real airport interface.

The proven Ethernet path (`./build.sh`, bundle `com.hackintosh.RTL8192EE`) is
unchanged and still builds. The two bundles share sources:

| Target | Base class | Bundle / class |
|---|---|---|
| `./build.sh` | `IOEthernetController` | `com.hackintosh.RTL8192EE` / `RTL8192EE` |
| `./build-native.sh` | `IO80211Controller` | `com.macslopper.RTL8192EEAirport` / `RTL8192EEAirport` |

`RTL8192EE.cpp` selects the base with `-DRTL8192EE_NATIVE`; the native build
also renames the class (`-DRTL8192EE=RTL8192EEAirport`) so both can sit in the
AuxKC without an OSMetaClass collision.

## ABI status (verified 2026-10-30)

macOS 26.7.1 ships IO80211Family **1200.13.1**. The private class layouts in
`include/Airport/macOS26/` (GPL-2.0, laobamac/AirportItlwm) were validated
against that exact binary:

* `setLinkState` is 5-argument (`...jbjj`), `inputPacket` takes
  `(packet, info, hdr, bool*, bool)`, `getWorkQueue()` is `const`.
* `apple80211SkywalkRequest` no longer exists; the legacy control surface
  (`getSSID`, `setASSOCIATE`, …) is not part of `IO80211InfraProtocol` on 26.
* **295 undefined IO80211/Skywalk symbols; 0 unresolved** against
  `/System/Library/Extensions/IO80211Family.kext` +
  `IOSkywalkFamily.kext`.

An earlier header set (from the kgp-macPro fork) produced 40 mismatched
symbols — that is why the `macOS26` set is used. Do not mix the two sets.

## What is implemented

* Controller: `isCommandProhibited`, `handleCardSpecific`, `enableFeature`,
  driver/hardware version, card capabilities, power, country code, debug info,
  `getLogger`, `getFaultReporterFromDriver`, `getPrimarySkywalkInterface`,
  `createInterface`, `configureInterface`, `getHardwareAddress`.
* Skywalk interface: init/attach, link state, interface enable, all pure
  virtuals of the macOS 26 `IO80211InfraProtocol` (unsupported ones return
  `kIOReturnUnsupported`).
* Scan: `setWCL_SCAN_REQ` decodes the native request by offset, runs the
  existing `sweepChannels()`, emits one `ScanResult` (201) per cached BSS and
  `ScanDone` (237).
* Join: `setWCL_ASSOCIATE` decodes the native request (SSID/BSSID/channel/RSN
  IE/PMK), injects the BSS into the scan cache, and runs the existing open
  auth/assoc + in-kext WPA2 4-way handshake using the **PMK supplied by
  airportd**. Emits `AssocComplete` (211), `LinkStatus` (216),
  `FirstBeacon` (212), `ConnectComplete` (213).
* Leave/abort: `setWCL_LEAVE_NETWORK`, `setWCL_SCAN_ABORT`,
  `setWCL_JOIN_ABORT`, `setWCL_LINK_UP_DONE`.
* Driver availability handshake: `ResetInterface` (49) and
  `DriverAvailable` (55) on interface enable and after wake.
* BSD attach: Wi-Fi subtype 3, `prepareBSDInterface`, `deferBSDAttach`,
  registration-info expansion slots, and the `getProvider` override that
  keeps SkywalkFamily from casting the Ethernet wrapper (mirrors the upstream
  attach sequence).
* Post-join reporting: `getWCL_BSS_INFO` returns the joined BSS metadata plus
  its RSN IE; `getWCL_EXTENDED_BSS_INFO` returns a zeroed rate block instead
  of an error, so WCL does not tear the link down after link-up.
* Sleep/wake: `setPowerState` quiesces the MAC on sleep and re-runs
  `reinitHardware()` + `DriverAvailable` on wake.
* Reconnect: a 2 s watchdog watches beacons from the joined BSSID; after
  ~12 s of silence it clears keys and reports link down, so airportd
  rescans/re-joins (covers AP reboot with a new BSSID/channel).
* Data path: the BSD interface is the same `IOEthernetInterface`-based wrapper
  used by the validated path; RX/TX continue through `RTL8192EE.cpp`.

## Known gaps (not claimed working)

* **WPA2-Enterprise / WPA3-SAE / PMF**: the join decoder rejects anything
  other than open or WPA2-PSK/CCMP with a 32-byte PMK. Enterprise needs a
  802.1X supplicant and SAE needs the SAE state machine; neither exists yet.
* **Roaming**: no `setWCL_REASSOC`/roam handling; only a fresh join.
* **Background scan / LQM**: `setWCL_CONFIG_BGSCAN`, `getWCL_CHANNELS_INFO`
  and LQM updates are stubs. airportd may keep the link up without them, but
  they are not implemented.
* **Scan result IEs**: scan results carry no IE blob yet (`ieLength = 0`), so
  the Wi-Fi UI may show less detail (security/RSN) until IE passthrough from
  the beacon cache is added.
* The WCL bridge has **never been loaded on hardware**. It compiles and is
  ABI-consistent, but no live scan/join has been observed. Treat it as
  bring-up code, not a validated feature.

## Build

```sh
./build-native.sh          # -> build-native/RTL8192EEAirport.kext
./build-native.sh --clean
./build.sh                 # Ethernet target, unchanged
```

Both must stay green. `build-native.sh` compiles the shared sources with
`-DRTL8192EE_NATIVE`, links `kmod_info` for the native bundle id, and copies
the firmware.

## Staging (requires root + one reboot)

New-version AuxKC rule, same as the Ethernet path:

```sh
sudo ./install_native.sh          # stage; first run ends with "reboot required"
sudo reboot
sudo ./install_native.sh load     # load from AuxKC
```

The script unloads `com.hackintosh.RTL8192EE` first, because both personalities
match `10EC:818B`. To restore the proven path:

```sh
sudo kmutil unload -b com.macslopper.RTL8192EEAirport
sudo ./install_test.sh load
```

## Diagnostics

```sh
kextstat | grep -i rtl8192ee
log show --last 2m --predicate 'process == "kernel"' | grep RTL8192EEAirport
/usr/sbin/networksetup -listallhardwareports
ioreg -r -c IO80211Controller -l | grep -i -E 'IOClass|BSD Name'
tools/rtl8192ee-status          # read-only status; matches either personality
```

`tools/rtl8192ee-status` falls back to `RTL8192EEAirport` when the Ethernet
personality is not loaded. Use only its read-only selectors while airportd
owns the interface; `sweep`/`connect`/`setdata` belong to the lab path.

The first live test should confirm, in order: personality match, `enX`
creation, airportd `DriverAvailable`, a non-empty scan list, WPA2 join, PTK/GTK
installation, DHCP, ICMP, HTTP.

## Licensing

`include/Airport/` and the `macOS26` subset are from the GPL-2.0
AirportItlwm project (qcwap / 钟先耀, laobamac fork). They are declarations of
Apple's private ABI. The implementation in `RTL8192EEAirport.cpp` is written
for this driver; the native WCL wire layouts follow the same public
interface definitions.
