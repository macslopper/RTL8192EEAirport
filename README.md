# RTL8192EEAirport — Native Realtek RTL8192EE Wi-Fi Driver (Kext) for macOS

[![Latest Release](https://img.shields.io/github/v/release/macslopper/RTL8192EEAirport)](https://github.com/macslopper/RTL8192EEAirport/releases/latest)
[![License: GPL-2.0](https://img.shields.io/badge/License-GPL--2.0-blue.svg)](LICENSE)
[![Platform: macOS 26 (Tahoe) x86_64](https://img.shields.io/badge/macOS-26%20Tahoe%20(x86__64)-lightgrey.svg)](#supported-hardware--pci-ids)
[![PCI ID: 10EC:818B](https://img.shields.io/badge/PCI%20ID-10EC%3A818B-informational.svg)](#supported-hardware--pci-ids)

**RTL8192EEAirport** (`RTL8192EEAirport.kext`, `v1.0.0`) is an open-source native macOS `IO80211Family` (`IO80211Controller`) Wi-Fi kernel extension for the **Realtek RTL8192EE** (`10EC:818B` / `pci10ec,818b` / `PCI\VEN_10EC&DEV_818B`) 802.11n PCIe wireless network adapter on **macOS 26 (Tahoe) `x86_64` Hackintosh** systems.

Because it implements Apple's native `IO80211Controller` / Skywalk / `airportd` interface, your Realtek RTL8192EE Wi-Fi card works directly with **macOS System Settings**, the **menu bar Wi-Fi icon**, **Keychain**, **auto-join**, and **DHCP**—without needing HeliPort or any third-party connection utility.

---

## Supported Hardware & PCI IDs

| Property | Value |
| :--- | :--- |
| **Chipset** | Realtek RTL8192EE 2T2R 2.4 GHz 802.11n PCIe |
| **PCI Vendor:Device ID** | `10EC:818B` |
| **macOS IOKit Match** | `pci10ec,818b` / `0x818B10EC` |
| **Windows Hardware ID** | `PCI\VEN_10EC&DEV_818B` |
| **Linux Driver Equivalent** | `rtl8192ee` (`rtlwifi`) |
| **Target Platform** | `x86_64` macOS 26 (Tahoe) Hackintosh (OpenCore / AuxKC) |
| **Wi-Fi Security Modes** | Open and WPA2-PSK (AES/CCMP) |

### Common Retail & OEM Cards Using RTL8192EE (`10EC:818B`)

Depending on hardware revision, the RTL8192EE (`10EC:818B`) chipset is found on several desktop PCIe and OEM wireless adapters, including **TP-Link TL-WN881ND (V2 and later revisions)** as well as select **OEM Lenovo and HP RTL8192EE** PCIe/mini-PCIe cards. Because manufacturers often change Wi-Fi silicon across hardware revisions of the same model name, always verify your card's PCI ID before installing:

- **macOS:** `ioreg -l | grep -i 818b`
- **Linux:** `lspci -nn | grep -i 10ec:818b`
- **Windows:** Device Manager → Network adapters → Properties → Details → Hardware Ids (`PCI\VEN_10EC&DEV_818B`)

---

## Features

- **Native macOS Wi-Fi integration:** Subclasses `IO80211Controller` / `IO80211InfraProtocol` / `IO80211SkywalkInterface` (`airportd`, WCL, Skywalk) for native menu bar Wi-Fi, System Settings, Keychain password storage, auto-join, and DHCP—no HeliPort required.
- **Embedded firmware:** Compiles Realtek `rtl8192eefw.bin` directly into `RTL8192EEAirport.kext`.
- **WPA2-PSK & Open networks:** Supports WPA2-PSK (AES/CCMP) and Open wireless networks on 2.4 GHz 802.11n (channels 1–13).
- **Automated Release & Debug builds:** GitHub Actions produces signed release and debug `.kext` archives with SHA-256 checksums on `macos-26-intel`.

---

## Download Prebuilt Kext

Prebuilt `RTL8192EEAirport.kext` binaries are published on the [GitHub Releases](https://github.com/macslopper/RTL8192EEAirport/releases/latest) page:

- **`RTL8192EEAirport-<version>-Release.zip`** — Recommended production build.
- **`RTL8192EEAirport-<version>-Debug.zip`** — Built with `-DRTL8192EE_DEBUG` for verbose TX/RX and WCL diagnostic logging.
- **`SHA256SUMS.txt`** — SHA-256 checksums for both archives.

### Installing a Prebuilt Release (macOS AuxKC)

If you downloaded a release archive instead of building from source:

1. Unzip `RTL8192EEAirport.kext`, set ownership/permissions, and stage it into the Auxiliary Kernel Collection (`AuxKC`):
   ```bash
   sudo chown -R root:wheel RTL8192EEAirport.kext
   sudo chmod -R 755 RTL8192EEAirport.kext
   sudo kmutil load -z -p RTL8192EEAirport.kext
   ```
   (`kmutil` returning exit code `28` means staging succeeded and a reboot is required.)
2. **Reboot macOS.**
3. Preload Apple's Wi-Fi dependencies and load `RTL8192EEAirport` from the AuxKC:
   ```bash
   sudo kmutil load -z -b com.apple.driver.corecapture
   sudo kmutil load -z -b com.apple.iokit.IO80211Family
   sudo kmutil load -z --load-style start-and-match -b com.macslopper.RTL8192EEAirport
   ```

---

## Building from Source

### Prerequisites

- Xcode Command Line Tools (`clang++`, `codesign`, `kmutil`, `dwarfdump`)
- `Python 3`
- [`MacKernelSDK`](https://github.com/acidanthera/MacKernelSDK) (automatically discovered from `$MACKERNELSDK`, `./MacKernelSDK`, `../MacKernelSDK`, or `~/Desktop/MacKernelSDK`, or cloned automatically via `./build.sh --fetch-sdk`)
- SIP kext-signing / AuxKC restrictions relaxed as required on Hackintosh systems for ad-hoc signed third-party kexts (`kmutil load -z`)

### Quick Build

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

## Installing & Loading (AuxKC)

Because macOS loads third-party kexts from the Auxiliary Kernel Collection (`AuxKC`), staging a newly built or updated bundle requires one reboot before it can be activated:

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

## Troubleshooting & FAQ

- **How do I know if my Realtek Wi-Fi card is supported?**
  Your adapter must report PCI Vendor:Device ID `10EC:818B` (`Realtek RTL8192EE`). Other Realtek PCIe Wi-Fi chips (such as RTL8821CE, RTL8822CE, RTL8852BE, or USB Realtek dongles) use different hardware and are not supported by this kext.
- **Do I need HeliPort or a companion menu bar app?**
  No. `RTL8192EEAirport.kext` integrates directly with macOS `IO80211Family` (`IO80211Controller` / `airportd`), so Wi-Fi scanning, connection, Keychain credentials, and DHCP work natively in macOS.
- **Why did `sudo ./install.sh stage` (or `kmutil load -z -p`) exit with code `28`?**
  Exit code `28` is expected: it indicates `kmutil` staged the kext into the AuxKC and macOS must be rebooted before `sudo ./install.sh load` can activate it.
- **Does it support 5 GHz, WPA3, or Apple Continuity (AirDrop / Handoff)?**
  No. The Realtek RTL8192EE radio is 2.4 GHz 802.11n only, security is Open and WPA2-PSK (AES/CCMP), and Apple Continuity/AWDL features are not implemented.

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
├── LICENSE                          # GNU General Public License v2.0 (GPL-2.0)
├── SECURITY.md                      # Security policy and vulnerability reporting
├── RTL8192EE.h / .cpp               # Core PCI/DMA, PHY/RF bring-up, RX/TX data path, MLME
├── RTL8192EE_regs.h                 # Register definitions
├── RTL8192EE_tables.cpp / _gen.h    # MAC/BB/RF initialization tables
├── RTL8192EE_wpa.cpp                # Software 4-way handshake / CCMP helpers
├── RTL8192EEUserClient.h / .cpp     # IOKit user-client diagnostic interface
├── build.sh                         # Single-command build script (outputs build/RTL8192EEAirport.kext)
├── install.sh                       # Stage/load/unload/status helper for AuxKC
├── firmware/
│   ├── LICENCE.rtlwifi_firmware.txt # Realtek redistributable firmware license
│   ├── README.md                    # Firmware notes
│   └── rtl8192eefw.bin              # Realtek RTL8192EE firmware blob
├── native/                          # macOS 26 IO80211Controller / WCL / Skywalk integration
│   ├── RTL8192EEAirport.cpp
│   ├── RTL8192EEAirportInterface.hpp
│   ├── RTL8192EEAirportPrefix.h
│   ├── Info.plist
│   ├── README.md
│   └── include/Airport/             # Reverse-engineered macOS 26 IO80211 headers (AirportItlwm)
└── tools/                           # Build check, validation, soak, and throughput scripts
```

---

## License & Credits

- **Driver license:** Licensed under the **GNU General Public License v2.0 (`GPL-2.0`)** — see [`LICENSE`](LICENSE). This matches the upstream `GPL-2.0` licensing of Linux `rtlwifi`/`rtl8192ee` and `AirportItlwm`.
- **Hardware initialization & registers:** Derived from the Linux kernel `rtlwifi` / `rtl8192ee` driver (`GPL-2.0`, Copyright © 2009–2014 Realtek Corporation / Larry Finger et al.).
- **Firmware:** `firmware/rtl8192eefw.bin` is the redistributable Realtek RTL8192EE binary firmware blob from Linux `linux-firmware`, governed by [`firmware/LICENCE.rtlwifi_firmware.txt`](firmware/LICENCE.rtlwifi_firmware.txt) (Copyright © 2010 Realtek Semiconductor Corporation).
- **macOS 26 `IO80211Family` / Skywalk / `airportd` headers:** From the **AirportItlwm** project (`OpenIntelWireless` / `qcwap` / `laobamac`, `GPL-2.0`).
- **Kernel SDK:** Built against [`acidanthera/MacKernelSDK`](https://github.com/acidanthera/MacKernelSDK).
