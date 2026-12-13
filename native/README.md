# Native `IO80211Family` Architecture (`RTL8192EEAirport.kext`)

This directory adapts the `RTL8192EE` hardware/MLME core into a native macOS 26 (Tahoe) `IO80211Controller` driver (`RTL8192EEAirport.kext`) that integrates with `airportd`, `WCL` (Wireless Control Layer), Skywalk, and macOS Wi-Fi settings.

---

## Core Components

`build.sh` compiles the hardware core and native control plane with `-DRTL8192EE_NATIVE` (`RTL8192EEAirport` / `RTL8192EEAirportUserClient`).

- **`RTL8192EEAirportInterface`** (`native/RTL8192EEAirportInterface.hpp`, `native/RTL8192EEAirport.cpp`): Subclasses `IO80211InfraProtocol` / `IO80211SkywalkInterface` to expose `apple80211_*` legacy and macOS 26 WCL ioctls/getters/setters.
- **`RTL8192EEAirportEthInterface`**: Wraps `IOEthernetInterface`, configures BSD interface subtype `3` (`airport`), publishes `IOInterfaceName` / `built-in` on the Skywalk object, and executes `prepareBSDInterface()` via the IO80211 work-queue gate.

---

## Key macOS 26 (Tahoe) Integration Details

1. **Workloop vs. `IO80211WorkQueue` Separation**
   - `IONetworkController` requires a standard `IOWorkLoop` (`fWorkLoop`) with an active thread for `IOGatedOutputQueue`.
   - `IO80211Controller` requires a separate `IO80211WorkQueue` (`fNativeWorkQueue`) returned via `createWorkQueue()` / `getWorkQueue()`.
   - Gate operations for WCL (`wclPost` / `prepareBSDInterface`) run through `fNativeGate` attached to `fNativeWorkQueue`.

2. **CoreCapture Pipes & Fault Reporter**
   - `nativeInitLogs()` creates `fWorkLoop`, `fNativeWorkQueue`, three `CCPipe` streams (`DriverLogs`, `DatapathEvents`, `StateSnapshots`), `CCLogStream`, `CCFaultReporter`, and `IO80211FaultReporter` before calling `IO80211Controller::start()`.
   - `nativeCreateLogPipe()`, `nativeCreateDataPathPipe()`, and `nativeCreateSnapshotReporter()` are kept as separate out-of-line helpers so no single stack frame approaches 4 KB (`____chkstk_darwin` weak reference avoidance).

3. **WCL Scan, Association, and LQM Watchdog**
   - `setWCL_SCAN_REQ` / `setWCL_ASSOCIATE` dispatch hardware channel sweeps, 802.11 auth/assoc, and RSNA setup onto worker threads, posting `kWclMsgScanComplete` / `kWclMsgConnectComplete` back into WCL.
   - `setCIPHER_KEY` installs hardware/software CCMP keys handed down by `airportd`.
   - `getOP_MODE()` returns `APPLE80211_M_STA` (`1`) when associated (preventing Ad-Hoc/IBSS menu bar icon confusion).
   - `beaconWatchdog()` monitors beacon reception and posts `kWclMsgLqmEvent` updates via `nativePostLqmUpdate()` so macOS WCL does not treat idle links as a 60-second `BeaconLoss`.

4. **Clean Shutdown & PCI Handover**
   - `armSkipRematchReset()` sets `pci-skip-rematch-reset` on the `IOPCIDevice` nub so unloading and reloading the driver does not trigger a PCIe hot reset.
   - `willTerminate()` signals `nativePostDriverAvailable(false)` before child interfaces tear down.
   - `stop()` waits for worker threads, masks interrupts, quiesces hardware, detaches Skywalk/BSD interfaces, frees DMA rings, and calls `super::stop()`. `free()` releases `corecapture` pipes and `fWorkLoop` only after `super::free()`.

5. **AuxKC Load Order**
   - `install.sh load` preloads `com.apple.driver.corecapture` and `com.apple.iokit.IO80211Family` before running `kmutil load -z --load-style start-and-match -b com.macslopper.RTL8192EEAirport`.
