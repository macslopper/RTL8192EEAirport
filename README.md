# RTL8192EEAirport

Open-source native macOS `IO80211Family` (`IO80211Controller`) Wi-Fi driver (`RTL8192EEAirport.kext`, `v1.0.0`) for the **Realtek RTL8192EE** (`10EC:818B`) 802.11n PCIe wireless adapter.

Integrates directly with macOS Wi-Fi (`airportd`, System Settings, menu bar icon, Keychain, auto-join, and DHCP).

---

## Supported Hardware & Platform

- **Chipset:** Realtek RTL8192EE 2T2R 2.4 GHz 802.11n PCIe (`PCI 10EC:818B`)
- **Platform:** `x86_64` macOS 26 (Tahoe) Hackintosh
- **Security modes:** Open and WPA2-PSK (AES/CCMP)

## Prerequisites

- Xcode Command Line Tools (`clang++`, `codesign`, `kmutil`, `dwarfdump`)
- `Python 3`
- [`MacKernelSDK`](https://github.com/acidanthera/MacKernelSDK) (automatically discovered from `$MACKERNELSDK`, `./MacKernelSDK`, `../MacKernelSDK`, or `~/Desktop/MacKernelSDK`, or cloned automatically via `./build.sh --fetch-sdk`)
- SIP kext-signing / AuxKC restrictions relaxed as required on Hackintosh systems for ad-hoc signed third-party kexts (`kmutil load -z`)

---

## Quick Build

```bash
./build.sh
```

Or if you do not already have `MacKernelSDK` locally:

```bash
./build.sh --fetch-sdk
```

Output bundle: `build/RTL8192EEAirport.kext`.

Options:
- `./build.sh --debug` — enable verbose per-packet diagnostic logging (`-DRTL8192EE_DEBUG`)
- `./build.sh --fetch-sdk` — clone `acidanthera/MacKernelSDK` into `./MacKernelSDK` if missing, then build
- `./build.sh --clean` — remove `build/`
- `./build.sh --help` — show build usage

`build.sh` embeds `firmware/rtl8192eefw.bin`, validates `native/Info.plist`, and runs `tools/check-kext-libs.sh` to verify that every external symbol is declared in `OSBundleLibraries` with zero weak references.

---

## Installing & Loading

Because macOS loads third-party kexts from the Auxiliary Kernel Collection (`AuxKC`), staging a new or updated bundle requires one reboot before it can be activated:

1. **Stage and ad-hoc sign `build/RTL8192EEAirport.kext` into the AuxKC:**
   ```bash
   sudo ./install.sh stage
   ```
   (`kmutil load -p` returning exit code `28` means staging succeeded and a reboot is required.)

2. **Reboot macOS.**

3. **Preload `corecapture`/`IO80211Family` and load `RTL8192EEAirport`:**
   ```bash
   sudo ./install.sh load
   ```

Additional commands:
- `./install.sh status` — show `kextstat`, AuxKC UUID, `IO80211Controller`, and `networksetup` Wi-Fi port state
- `sudo ./install.sh unload` — unload `com.macslopper.RTL8192EEAirport`

---

## Validation & Diagnostics

Diagnostic scripts are located in `tools/`:

- `tools/check-kext-libs.sh <kext>` — verify Mach-O weak references and `OSBundleLibraries` coverage
- `tools/native-validate.sh [--data]` — inspect `kextstat`, `ioreg`, `networksetup`, `ifconfig`, and optionally run ICMP/HTTP checks
- `tools/native-soak.sh [--minutes 30]` — sustained link, ARP/ICMP/HTTP, and counter soak test
- `tools/native-throughput.sh` — TCP throughput benchmark (`iperf3`, `networkQuality`, or `curl`)
- `tools/rtl8192ee-status.c` — userspace diagnostic tool for querying driver/hardware counters (`clang tools/rtl8192ee-status.c -framework IOKit -framework CoreFoundation -o tools/rtl8192ee-status`)

---

## Known Limitations

- **2.4 GHz 802.11n only:** RTL8192EE is a 2.4 GHz-only hardware radio (channels 1–13).
- **Security:** Supports Open and WPA2-PSK (CCMP). WPA3-SAE and WPA2-Enterprise (802.1X) are not implemented.
- **Apple Continuity features:** AirDrop, AWDL, Handoff, and Universal Control are not supported.
- **Cold-boot/AuxKC loading:** Unsigned/ad-hoc signed builds require `sudo ./install.sh load` after boot unless your bootloader/KC policy auto-loads the staged bundle.

---

## Repository Layout

```
.
├── RTL8192EE.h / .cpp             # Core PCI/DMA, PHY/RF bring-up, RX/TX data path, MLME
├── RTL8192EE_regs.h               # Register definitions
├── RTL8192EE_tables.cpp / _gen.h  # MAC/BB/RF initialization tables
├── RTL8192EE_wpa.cpp              # Software 4-way handshake / CCMP helpers
├── RTL8192EEUserClient.h / .cpp   # IOKit user-client diagnostic interface
├── build.sh                       # Single-command build script (outputs build/RTL8192EEAirport.kext)
├── install.sh                     # Stage/load/unload/status helper for AuxKC
├── firmware/rtl8192eefw.bin       # Realtek RTL8192EE firmware blob
├── native/                        # macOS 26 IO80211Controller / WCL / Skywalk integration
│   ├── RTL8192EEAirport.cpp
│   ├── RTL8192EEAirportInterface.hpp
│   ├── RTL8192EEAirportPrefix.h
│   ├── Info.plist
│   ├── README.md
│   └── include/Airport/           # Reverse-engineered macOS 26 IO80211 headers (AirportItlwm)
└── tools/                         # Build check, validation, soak, and throughput scripts
```

---

## License & Credits

- Firmware (`firmware/rtl8192eefw.bin`) and hardware initialization sequences/tables are derived from the Linux `rtlwifi` / `rtl8192ee` driver (**GPL-2.0**, Realtek / Larry Finger et al.).
- macOS 26 `IO80211Family` / Skywalk / `airportd` interface headers in `native/include/Airport/` are from the **AirportItlwm** project (`qcwap` / OpenIntelWireless, **GPL-2.0**).
- Driver implementation is licensed under **GPL-2.0**.
