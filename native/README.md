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

`IO80211Controller::start()` builds its controller monitor, reporter legend,
command gate and timer factory before the driver's own `super::start()`
returns. It requires `getLogger()` and `getWorkQueue()` to be non-null at that
point: a null logger makes `IO80211ControllerMonitor` fail, and a null
`IO80211WorkQueue` makes `addReporterLegend()` fail with
`kIOReturnNotReady` and logs `removeReporterFromLegend(...) failed`. The
native start path therefore creates an `IO80211WorkQueue` and a corecapture
log pipe/stream before `super::start()`, exactly like the reference driver,
and declares `com.apple.driver.corecapture` in `OSBundleLibraries`.

`start()` also calls `findAndAttachToFaultReporter()`, which panics when
`getFaultReporterFromDriver()` returns null (`"No ivars->_faultReporter" @
IO80211Controller.cpp:0xB3D`). The native path builds the same corecapture
chain as the reference — a `StateSnapshots` pipe, a `CCDataStream`, a
`CCFaultReporter` on the IO80211 work queue, and
`IO80211FaultReporter::allocWithParams()` — and returns that object.
`getLogPipes()` publishes the log, datapath and snapshot pipes.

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

## 2026-10-30 control-plane hardening (still not loaded on hardware)

Static review against the upstream macOS 26 WCL implementation found and
fixed several bring-up blockers that would have failed the first live join:

* **PMK was destroyed before use.** `connectSsidInternal()` calls
  `clearWpaState()`, which zeroes `fPmk`, on every connect. A WCL join had
  already received the PMK from airportd, so every native WPA2 join would
  have failed `BadArgument`. `setPmk()` now keeps a native copy and the
  connect path restores it before the 4-way handshake.
* **Open networks ran the WPA2 supplicant.** The join thread always passed a
  non-null passphrase, which selects the RSNA path. It now passes `nullptr`
  unless the join is PMK-based.
* **No data path after a successful WCL join.** The join completion now sets
  `fAssociated`, the AP BSSID/channel, opens the proven MGNT-ring data mode
  (`setDataMode(2)`, not the historically unstable BE ring), and only then
  reports the link up.
* **Link-up side effects were missing.** `nativeLinkUp()` now starts the
  macOS 26 BSD output thread, sets `IFF_UP|IFF_RUNNING` on the BSD ifnet
  under the driver command gate, publishes the AP address and running state,
  and posts a WCL link-down event on transition.
* **BSD interface was registered too early.** It is now attached with
  `register=false` and registered after the skywalk `start()`, matching the
  reference. `prepareBSDInterface()` runs through the command gate.
* **Interface enable/disable** overrides on the skywalk interface now run
  the hardware/output-queue enable before airportd's first scan.
* **WCL queries implemented**: `getWCL_CHANNELS_INFO`, `getWCL_VALID_CHANNEL_COUNT`,
  `getWCL_TRAFFIC_COUNTERS`, a fully populated `getWCL_EXTENDED_BSS_INFO`
  (rates/MCS/VHT/HE/RSN), `getCHANNELS_INFO`, and low-latency info.
  `setWCL_UPDATE_FAST_LANE` now succeeds instead of making WCL tear the link
  down, and `setWCL_LINK_STATE_UPDATE` delegates to the base parser.
* **Requested BSSID is honored** when it is present in the fresh scan cache,
  instead of always selecting the loudest BSSID with the same SSID.
* **Detach order**: the BSD interface is detached before the skywalk object
  it reports from `getProvider()`, avoiding a use-after-free.
* **WCL gate placement**: a private `IOCommandGate` is added to
  IO80211Controller's work queue for `prepareBSDInterface()` and link-state
  updates, matching the upstream driver instead of using the data-path
  workloop gate.

## Known gaps (not claimed working)

* **WPA2-Enterprise / WPA3-SAE / PMF**: the join decoder rejects anything
  other than open or WPA2-PSK/CCMP with a 32-byte PMK. Enterprise needs a
  802.1X supplicant and SAE needs the SAE state machine; neither exists yet.
  EAPOL is consumed by the in-kext PSK supplicant, so an enterprise handshake
  cannot be delegated to the OS yet.
* **Roaming**: no `setWCL_REASSOC`/roam handling; only a fresh join.
* **Background scan / LQM**: `setWCL_CONFIG_BGSCAN` and LQM updates remain
  stubs. airportd may keep the link up without them, but they are not
  implemented.
* **802.11n rate adaptation / A-MPDU**: TX is fixed-rate single-frame on the
  MGNT ring; no rate control or block-ack aggregation yet. `nativeLinkUp()`
  therefore publishes a 144 Mbps medium for the UI, which is a placeholder,
  not a measured rate.
* **Scan RSSI is a placeholder**: scan results report -55 dBm/-95 dBm noise
  because the RX path does not decode per-frame PHY status yet. airportd can
  still rank and join, but signal bars and RSSI-based roaming decisions are
  not meaningful until the RX descriptor's PHY-status fields are decoded.
* **Soak**: no >=30 minute native run has been performed; the procedure and
  pass criteria are in "Data validation" below.
* The WCL bridge has **never been loaded on hardware**. It compiles, links
  with 0 unresolved IO80211 symbols, and is ABI-consistent, but no live
  scan/join has been observed. Treat it as bring-up code, not a validated
  feature.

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
match `10EC:818B`. It tees the whole run to `build-native/install-native.log`
and stops with the signature check, `kmutil print-diagnostics`, the
kernelmanagerd bind report and the `OSBundleRequired` value when
`kmutil load -p` does not add the bundle to the AuxKC.

After a load, the script waits for a live `IO80211Controller` and, when none
appears, prints the kernel `IO80211Controller::start()` failure line, the
IO80211Controller ioreg subtree, the interface list and the last two minutes
of `airportd` IO80211 logging. `sudo ./install_native.sh diag` prints the same
evidence read-only, so a boot can be diagnosed without staging anything again.

`sudo ./install_native.sh probe` runs the same load from the same AuxKC build
and keeps two things on disk in `/private/var/tmp/rtl8192ee-probe/` while
`kmutil` runs. `logd.log` is a live `log stream` for `process == "kernel"`
piped through a helper that writes and `fsync`s every line as it arrives —
`log stream` block-buffers its stdout when that stdout is a pipe, which is how
an earlier probe lost every line of a load that reset. `kernel.log` copies the
kernel message buffer every half second and `sync`s it, and holds the messages
that do go there (matching, PCI, corecapture). A stage that resets the machine
leaves no panic report and no `panic-info`, and `logd` itself stops with
userspace, so neither file can be written by `logd` after the fact: what is on
disk is what the helper had already synced.

The buffer is *not* a channel for the driver's own breadcrumbs on this kernel.
Disassembling `/System/Library/Kernels/kernel` shows `IOLog` calling
`os_log_with_args` and then `console_write`, never `kern.msgbuf`, and
`kprintf` going to the serial console only. So `dmesg` can never carry an
`RTL8192EE` line, and `probe` still refuses to start if the buffer cannot be
read because that failure also blinds the matching and PCI messages.

## 2026-10-31 work-loop unification (likely instant-panic fix)

Comparing this driver with the upstream macOS 26 WCL controller
(`laobamac/itlwm` main branch, whose headers are byte-identical to
`native/include/Airport/macOS26`) found one structural difference that can
panic the machine during `IO80211Controller::start()`:

* Upstream overrides `getWorkLoop()` to return the `IO80211WorkQueue` it
  created earlier, and `createWorkQueue()` to answer with that same object.
  The base WCL code calls `commandSleep`, `commandWakeup`,
  `enableAllInterrupts` and `disableAllInterrupts` through `getWorkLoop()`;
  those are vtable slots that exist only on `IO80211WorkQueue`.
* This driver returned the plain `IOWorkLoop` used by the Ethernet
  personality. Those calls then dispatched into unrelated `IOWorkLoop`
  slots, which is exactly the kind of fault that reboots the machine with
  no panic report.

The native build now creates one `IO80211WorkQueue` in `createWorkLoop()`,
returns it from both `getWorkLoop()` and `getWorkQueue()`, and answers
`createWorkQueue()` with it. `nativeInitLogs()` reuses that queue instead of
making a second one, and the data path (interrupt source, output queue,
beacon timer) runs on it as upstream does.

## 2026-10-31 load hang: no panic, so breadcrumbs instead of guesses

`sudo ./install_native.sh load` with 0.12.2 made the machine restart, but
nothing was recorded: `/Library/Logs/DiagnosticReports` has no
`panic-full-*` report, NVRAM has no `aapl,panic-info`, and DumpPanic logged
`found previous shutdown cause 5` followed by `no core file data found` and
`DumpPanic processed 0 files`. A panic that leaves no report on this
Hackintosh is indistinguishable from a hang, so the next build writes
numbered `IOLog` breadcrumbs at every phase of `start()` and of the
corecapture/Skywalk setup:

    start:1 begin
    logs:a work queue ... logs:h snapshot reporter ok
    start:2 logs ready
    start:3 super::start ok
    start:4 checkpoint (trace already open)
    start:5 pciInit ok
    start:6/7 hwBringUp
    start:8 gate ready
    start:9/10 attach skywalk   (sky:1..5 inside)
    start:11 registered

On this machine the breadcrumbs are not enough on their own: a native load
that faults reboots the box with no panic report. `IOLog` does reach the
unified log — the Ethernet personality's lines are there — but the kernel
mirror lags and the last second before a hard reset is lost, so `IOLog` is
evidence for a boot that survives, not for a crash.

Versions 0.12.6 through 0.12.9 tried to fix that by writing every breadcrumb
to a file that survives the crash:

    /private/var/tmp/rtl8192ee-native.log

That design was wrong, and the file is gone since 0.12.10 (see below). A
native load is now bisected with two things that cannot be lost: whether the
machine survived the load, and the attempt file `install_native.sh` writes
and fsyncs, whose `gate=N` line names the stage that ran. Nothing on the load
path touches the VFS.

The bisect stage is fixed at build time, `-DRTL_NATIVE_STAGE=N`:

    ./build-native.sh --stage 6          # or: tools/native-stage.sh 6
    sudo ./install_native.sh stage       # stages it; exit 28 means "reboot"
    # reboot
    sudo ./install_native.sh load

    ./build-native.sh --stage 13         # full bring-up
    ./build-native.sh --stage 0          # load only (the default)
    tools/native-stage.sh status         # built stage and last attempt

The stage is stamped into the built bundle's `Info.plist` as `RTLNativeStage`, so `install_native.sh` reports the build it is about to load instead of guessing. It is deliberately not a runtime knob: NVRAM and `boot-args` on this machine belong to OpenCore, and 0.12.6 lost `rtlstage` from NVRAM across a crash reboot, which is exactly the kind of silent change that makes a crash hard to read. A build nobody prepared defaults to stage 0 and stops before the hardware, and an out-of-range value is treated the same way rather than clamped up to the full bring-up.

Stage N stops after checkpoint N:

     0 load/link only, init() returns false before IO80211Controller::init()
     1 IO80211Controller::init() ok, then start() refuses at its entry
     2 start:1 (stage gate + IOLog only)  3 corecapture pipes/reporter
     4 super::start() with getLogger() null (must refuse)
     5 super::start() with the real logger, then teardown
     6 PCI bring-up (pciInit)        7 radio bring-up (hwBringUp)
     8 WCL command gate              9 sky:1 attach
    10 sky:2 IO80211 attachInterface 11 sky:3 BSD attach
    12 sky:5 skywalk start           13 full bring-up

Because the stage is compiled in, a stage change costs one rebuild, one restage and one reboot. No stage writes a trace file; the load path has no VFS call at all since 0.12.10.

Stage 4 is now the first bisect inside `IO80211Controller::start()`. The keeper build (the old stage 4) reset the machine with the controller kept and no teardown, and the probe proved the reset is synchronous with the load: no `IOLog` line of the driver survived, not in the unified log and not in `kern.msgbuf` (on this kernel `IOLog` is `os_log` plus the console, never the message buffer; `kprintf` goes to the serial console only). Stage 4 therefore hands the base a null `getLogger()`: `IO80211ControllerMonitor` cannot be built, `createIOReporters()` returns `0xe00002bc`, and `start()` returns false before the command gate, the reporter timers, the RNG agent and the frame pool. If that load survives, the prologue of `start()` and the monitor's null-logger check are innocent and the reset is in what follows; if it resets, it is before the first reporter. Stage 5 keeps a real logger, holds for two seconds after `super::start()` returns, and then runs the teardown, so a surviving load separates "start() itself resets the machine" from "the teardown resets it".

## 0.12.10: the trace write was the crash

Stage 1 (0.12.9, UUID `E6E33648`) loaded at 15:38:47 and the machine survived:
`init()`, `probe()`, `attach()`, the entry of `start()`, the failed-start
detach/free and the later `kmutil unload` are all safe. Stage 2 differed from
it by exactly one call, `RTL8192EENativeTraceEnable()` at the top of `start()`,
and every stage-2 load reset the machine — 0.12.9 at 15:44, then 0.12.8 and
0.12.9 at stage 13.

The last attempt (16:12:27, UUID `B5EADD1C`) also ran the identical
open/write/fsync/close from `kmod_start`, before any `IOService` existed, and
added `os_log` markers plus a 15 s `IOSleep` before the write in `start()`. It
left no trace file, no `os_log` entry and no panic report, and the machine
reset again.

So the write itself is the fault, not the checkpoint it was meant to record:
a blocking VFS write from the IOKit matching thread during service start, on a
load path that is otherwise proven safe. 0.12.10 removes it. `NTRACE` is
`IOLog` only, `kmod_start` emits one `IOLog` line with no allocation, and the
`sys/vnode.h`/`sys/vnode_if.h`/`sys/uio.h`/`sys/fcntl.h`/`sys/mount.h`/
`sys/proc.h`/`os/log.h` includes are gone with it. The built binary imports no
`vnode_open`, `vn_rdwr`, `vfs_context_*`, `VNOP_FSYNC` or `os_log` symbol.

A crash is bisected from here with binary survival plus the synced attempt
file, whose `gate=N` line names the stage that ran.

## 0.12.9: the 12:35 full load died before start:4

*Superseded by 0.12.10: the trace write this section moved to the top of `start()` turned out to be the crash. Kept as the record of how the bisect narrowed.*

The first 0.12.8 load was built at stage 13 and ran `sudo ./install_native.sh load` at 12:34:56. The machine rebooted immediately, and afterwards there was no trace file, no attempt file and no panic report. The staged kext and the AuxKC both reported 0.12.8 / stage 13, so the load was the one we meant to run.

Two things follow from that. The trace write is fsynced, so a missing trace is not a lost write: the crash happened at or before `start:4`, i.e. in `init()`, `probe()`, `attach()`, `start:1`, `nativeInitLogs()` or `super::start()`. And the attempt file did not survive because it is a plain shell redirect without fsync — `install_native.sh` now calls `sync` after writing it, so the next crash cannot erase the fact that the load started.

Stages 0 and 1 were already cleared (0.12.6 loaded both), but everything between the start of `start()` and `start:4` had no evidence at all. 0.12.9 moves `RTL8192EENativeTraceEnable()` to the first statement of `start()`: `init()` and the matching path stay VFS-free, stage 1 still returns before the write, and a crash from `start:1` on now leaves a file whose last line names the checkpoint. If the next full load leaves no file again, the fault is the write itself or in `probe()`/`attach()`.

## 0.12.8: the stage is compiled in, no runtime gate

OpenCore owns `boot-args` and NVRAM on this machine, and 0.12.6 lost `rtlstage` from NVRAM across the 01:10 crash reboot while every other variable survived. A gate that can disappear between two loads is worse than no gate: it makes a crash ambiguous, and it was the reason the gate-1 result had to be reconstructed from the attempt file at all.

0.12.8 removes the runtime gate. `nativeStageLimit()` returns `RTL_NATIVE_STAGE`, a build-time constant (default 0, 13 = full); the `/options` reader and its ASCII/big-endian parser are gone, and so is `tools/native-bisect.sh`, whose premise was unload-and-reload in one boot. `build-native.sh --stage N` compiles the stage and stamps `RTLNativeStage` into the bundle's `Info.plist`; `tools/native-stage.sh N` wraps it and `tools/native-stage.sh status` shows the built stage and the last attempt.

The unload fault described below is unaffected by this: stage 1 still refuses in `start()`, not in `init()`.

## 0.12.7: live results, and the unload fault

Live on 0.12.6, 2026-11-01:

* Stage 0 loaded twice (00:36 and 00:41) and the machine survived: the gate lookup, the bundle load and a `false` from `init()` before `super::init()` are harmless.
* Stage 1 loaded at 00:56 and the machine ran for 14 minutes with the gate read from `/options` (`rtlstage=1`): `IO80211Controller::init()` is not the fault, and the NVRAM gate works.
* The stage-4 attempt never started. The machine rebooted at 01:10 while the gate-1 bundle was being **unloaded**: the attempt file still ended with the 00:56 line and no 01:10 line ever appeared.

So the fault was the unload, not the load. Returning `false` from `init()` after `IO80211Controller::init()` succeeded leaves the family's half-built controller behind — the instance never goes through `terminate()`/`free()` — and destroying our kext's classes at unload trips over it. The same shape explains why gate 0 was safe to unload: `super::init()` never ran there.

0.12.7 removes that shape: `init()` never fails after `super::init()`. Stage 1 sets `fNativeStopBeforeStart` and refuses at the entry of `start()`, the ordinary failed-start path that ends in `terminate()`/`free()`.

Two evidence fixes came out of this:

* `install_native.sh` appends an unload marker to the attempt file before every unload, so an unload crash can no longer look like a load crash.
* `rtlstage` disappeared from NVRAM across the 01:10 reboot while every other variable survived. That is the reason 0.12.8 drops the NVRAM gate instead of re-setting it on every run.

Superseded by 0.12.8 for the gate; the unload fix stands.

## 0.12.6: the stage-1 crash, and no VFS before start:4

The last live attempt was 0.12.4 — the build still in the AuxKC; 0.12.5 was
committed but never staged. At phase 1 it rebooted the machine and left no
trace. In 0.12.4 `init()` wrote the trace to `/var/tmp/rtl8192ee-native.log`
and `start()` read the gate from `/var/tmp/rtl8192ee-stage`, so that one gate
contained three suspects at once: the trace write, the gate read and
`IO80211Controller::init()`. A load that leaves no file cannot exclude any of
them, and 0.12.5 would have made it worse by reading the gate file inside
`init()` itself.

0.12.6 separates them:

* **No VFS before start:4.** `init()` reads the gate from NVRAM through the
  device tree `/options` node (an IORegistry lookup, no vnode), and the trace
  buffer stays in memory until `start:4` opens the file. A crash in
  `init()`/probe/early `start()` can therefore no longer be the driver's own
  trace or gate I/O.
* **start:4 is the first VFS call, at its own checkpoint.** If the machine
  dies there, the file write is the fault, not the superclass init or the
  hardware.
* **Stages renumbered 0..13** to make room for that checkpoint. Stage 0 is
  now the gate lookup alone, stage 1 adds `IO80211Controller::init()`. The
  gate was `nvram rtlstage=N` (ASCII or big-endian integer, OSData or
  OSString); 0.12.8 replaced it with the build-time `RTL_NATIVE_STAGE`, so the
  paragraphs below describe the 0.12.6 mechanism, not the current one.
* The gate is resolved with `IORegistryEntry::fromPath("/options",
  gIODTPlane)`. The pexpert `DTLookupEntry()` call used in the first draft of
  this revision links but does not resolve: kmutil lists it as unexported, so
  the load would have failed with "could not find a kext which exports this
  symbol".
* The `kmod_start` marker is IOLog-only again: `IOLog` is not persisted on
  this machine, so a missing trace no longer distinguishes "never loaded"
  from "crashed before start:4". The attempt file that
  `install_native.sh load` writes *before* loading covers that gap.

What the stage loads prove, one stage at a time: stage 0 that the bundle load is
harmless; stage 1 that `IO80211Controller::init()` survives; stage 2 that the
entry of `start()` and its `IOLog` breadcrumbs are harmless. Since 0.12.10 the
evidence is `/private/var/tmp/rtl8192ee-attempt.txt` (its `gate=N` line names
the stage that ran) plus the machine surviving; nothing on the load path writes
a file.

## 0.12.5: the 12:23 crash left no trace at all

The 0.12.4 load in the 12:23–12:28 session ended in a reboot, and neither
`/var/tmp/rtl8192ee-native.log`, the gate file, nor the bisect load log
existed afterwards, although `/var/tmp` itself had older files. `init()`
writes the trace header as its first action, so one of three things happened:
the bundle never loaded, the crash was before `init()`, or the write never
resolved. The unified log cannot settle it: this machine's log store is
flooded by NVRM messages and had rotated past 12:28 within 20 minutes.

0.12.5 makes that question answerable and the next attempt harmless:

* the bundle's `kmod_start` writes a first line before any IOService instance
  exists, so a trace containing only that line means "linked and loaded, but
  `init()` never ran";
* both paths are spelled `/private/var/tmp/...` (no `/var` symlink to follow);
* a missing gate file is stage 0, not the full bring-up;
* `install_native.sh load` records the attempt, the gate and the `kmutil`
  exit code in `/private/var/tmp/rtl8192ee-attempt.txt` *before* loading, so a
  crash cannot erase the fact that the load ran.

0.12.5 must be staged and rebooted once before it can be loaded. After that
first load, the gate changes need no reboot: unload, set the gate, load.

If staging fails, `kmutil log show` is readable without root and contains the
real reason. The first assisted attempt failed there with
`Failed to bind '__ZN11IOPCIDevice9metaClassE' ... could not find a kext which
exports this symbol`, because `OSBundleLibraries` omitted
`com.apple.iokit.IOPCIFamily`; `tools/check-kext-libs.sh <kext>` now checks
that every library kmutil needs is declared, and both build scripts run it.

The second attempt failed with `Could not use
'com.macslopper.RTL8192EEAirport' because: Has weak references but does not
test for them`. `nm -m` showed a single weak external, `____chkstk_darwin`,
imported because `nativeInitLogs()` kept five `CCPipeOptions`/`CCStreamOptions`
structures (about 0x350 bytes each) in one frame and crossed the 4 KB x86_64
stack-probe threshold. The log setup is now split into three helpers with one
options structure each, and `check-kext-libs.sh` fails the build if any weak
external reappears.

To restore the proven path:

```sh
sudo kmutil unload -b com.macslopper.RTL8192EEAirport
sudo ./install_test.sh load
```

## Diagnostics

```sh
tools/native-validate.sh          # read-only snapshot + PASS/FAIL checklist
tools/native-validate.sh --data   # add gateway/ICMP/HTTP through the interface
kextstat | grep -i rtl8192ee
log show --last 2m --predicate 'process == "kernel"' | grep RTL8192EEAirport
/usr/sbin/networksetup -listallhardwareports
ioreg -r -c IO80211Controller -l | grep -i -E 'IOClass|BSD Name'
tools/rtl8192ee-status          # read-only status; matches either personality
```

`tools/rtl8192ee-status` falls back to `RTL8192EEAirport` when the Ethernet
personality is not loaded. Use only its read-only selectors while airportd
owns the interface; `sweep`/`connect`/`setdata` belong to the lab path.
`tools/native-validate.sh` never changes configuration and never reads a
passphrase; `--data` only pings the gateway/1.1.1.1 and fetches one HTTP URL
through the detected BSD interface.

The first live test should confirm, in order: personality match, `enX`
creation, airportd `DriverAvailable`, a non-empty scan list, WPA2 join, PTK/GTK
installation, DHCP, ICMP, HTTP.

## Data validation

Both tools only generate traffic; neither changes configuration, writes to
the AP, nor reads a passphrase.

```sh
tools/native-soak.sh --minutes 30            # 30 min, 10 s samples
tools/native-soak.sh --minutes 2 --interval 5  # quick smoke run
tools/native-throughput.sh --mode iperf3 --iperf3-host <LAN host>
tools/native-throughput.sh --mode curl       # no extra software (WAN-limited)
tools/native-throughput.sh --mode nq         # networkQuality bound to the iface
```

`native-soak.sh` samples every interval: kernel boot time (panic/reboot),
`IFF_UP`/`status: active`, the DHCP address, the gateway's ARP entry, ICMP to
gateway and 1.1.1.1, one HTTP fetch, a coarse throughput sample, and the
driver's `txData`/`rxData`/`txThrottled`/`drops`/`resyncs`/`rokStalls`
counters from `tools/rtl8192ee-status`. A run passes only when, for the whole
duration, the machine never rebooted, the link never dropped, DHCP/ARP/ICMP/
HTTP never failed, TX and RX kept advancing, and drops/resyncs/stalls and
`txThrottled` did not grow every sample. Gateway checks are skipped when the
tested interface is not the default route, so a multi-homed host does not
produce false failures.

`native-throughput.sh` reports the median of `--runs` measurements against
`--baseline-mbps` (default 6, the fixed single-frame baseline). A PASS only
means the number is above the baseline: a LAN `iperf3` server is what
isolates the 802.11n path, while a WAN/Cloudflare/networkQuality measurement
also includes the internet uplink. Record which server was used.

## Static evidence collected (no hardware run yet)

* `./build.sh` and `./build-native.sh` both succeed; no unresolved own-class
  symbols.
* `kmutil libraries -p` resolves all 875 undefined symbols of the native
  bundle against the installed boot KC: 213 from IO80211Family 1200.13.1,
  79 from IOSkywalkFamily, 214 from IONetworkingFamily, 2 from IOPCIFamily,
  the rest from the KPI libraries. `tools/check-kext-libs.sh` additionally
  verifies that every one of those libraries is declared in
  `OSBundleLibraries`, which is what AuxKC collection building needs.
* No `__cxa_pure_virtual` in the native binary, i.e. every pure virtual of
  `IO80211Controller`/`IO80211InfraInterface`/`IO80211InfraProtocol` has an
  override, so class instantiation cannot fall into a pure-virtual trap.
* `plutil -lint` clean; ad-hoc signing only at stage time.

None of this substitutes for the live run; the WCL path is still unvalidated.

## Licensing

`include/Airport/` and the `macOS26` subset are from the GPL-2.0
AirportItlwm project (qcwap / 钟先耀, laobamac fork). They are declarations of
Apple's private ABI. The implementation in `RTL8192EEAirport.cpp` is written
for this driver; the native WCL wire layouts follow the same public
interface definitions.
