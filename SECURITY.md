# Security Policy

## Supported Versions

Security fixes are provided for the latest release branch of **RTL8192EEAirport**:

| Version | Supported |
| :--- | :--- |
| `1.0.x` (`main` / latest release) | :white_check_mark: |
| `< 1.0.0` (pre-release commits) | :x: |

---

## Reporting a Vulnerability

Because **RTL8192EEAirport** (`RTL8192EEAirport.kext`) is a macOS kernel extension running with kernel privileges, **please do not open a public GitHub issue for security vulnerabilities.**

Instead, report vulnerabilities privately through GitHub Private Vulnerability Reporting:

- **[Report a vulnerability via GitHub Security Advisories](https://github.com/macslopper/RTL8192EEAirport/security/advisories/new)**
  *(Repository **Security** tab → **Advisories** → **Report a vulnerability**)*

When submitting a report, please include as much of the following as possible:

- Driver version (`CFBundleVersion` / release tag) or commit hash
- macOS version (`sw_vers`) and hardware setup (`10EC:818B` adapter details)
- Clear reproduction steps (e.g., crafted 802.11 frames, `RTL8192EEUserClient` calls, or trigger conditions)
- Kernel panic logs or `log show` output, if applicable
- Suggested remediation or patch, if available

This is a community-maintained open-source project. Reports are reviewed on a best-effort basis, and coordinated public disclosure will follow once a fix is ready and released.

---

## Security Scope

### In Scope

- Kernel memory safety (DMA/RX/TX ring handling, buffer bounds, 802.11 frame parsing)
- `RTL8192EEUserClient` input validation and privilege boundaries
- WPA2-PSK / 4-way handshake and CCMP key handling (`RTL8192EE_wpa.cpp`)
- GitHub Actions release build and artifact integrity (`.github/workflows/release.yml`)

### Out of Scope

- Vulnerabilities inside the unmodified Realtek firmware binary (`firmware/rtl8192eefw.bin`, sourced from upstream Realtek / `linux-firmware`)
- Vulnerabilities in Apple's `IO80211Family`, Skywalk, or the macOS kernel itself
- Host SIP / Auxiliary Kernel Collection (`AuxKC`) relaxation required by macOS to load ad-hoc signed third-party kernel extensions

---

## Verifying Prebuilt Releases

Release archives downloaded from [GitHub Releases](https://github.com/macslopper/RTL8192EEAirport/releases) should always be verified against the accompanying `SHA256SUMS.txt`:

```bash
shasum -a 256 -c SHA256SUMS.txt
```

After extracting `RTL8192EEAirport.kext`, you can also verify its ad-hoc signature integrity:

```bash
codesign --verify --deep --strict RTL8192EEAirport.kext
```
