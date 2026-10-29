# RTL8192EE bring-up kext (Realtek 10EC:818B) — v0.2

Target machine in this session: Hackintosh `MacPro7,1` (x86_64, macOS 26.7.1),
card at `pci10ec,818b@0` (`pciclass,028000`), currently with **no driver
attached**. Built output: `RTL8192EE.kext` in this folder.

v0.2 adds (all build-verified, still link-DOWN by design): 32-bit DMA TX/RX
rings allocated + `MGQ_DESA`/`RX_DESA` programmed with DMA engines left OFF
and `TXPAUSE=0xFF` (no rogue DMA possible); interrupt event source registered
on index 0 but masked (`HIMR/HIMRE/FWIMR=0`, pending `HISR` cleared); and an
`RTL8192EEUserClient` control channel (selectors: 0=getStatus, 1=getMac) for
a future HeliPort-style app. `outputPacket()` still drops cleanly.

v0.2.1 fixes a boot panic: `pciInit()` took device-memory index 0, which on
this card is the **I/O BAR** (port `0xd000`), and faulted reading it as MMIO
(`CR2: 0xd002`). It now scans BARs by register for a memory range >= 16KB,
requires a kernel-canonical mapping address, and aborts attach otherwise.
Firmware page writes are now paged (`REG_MCUFWDL+2` page select, fixed
`0x1000` window) per the vendor driver, fitting the 16KB BAR.

v0.2.3 (from live-load logs): real power-on ported from Linux
`_rtl92ee_init_mac` + `RTL8192E_TRANS_CARDEMU_TO_ACT` (unlock `REG_RSV_CTRL`,
AFE tweaks, 7-step power flow with bounded polling, `CR` release to `0x2FF`).
Also rejects uniform-sentinel MACs (`ea:ea:…` is the unclocked-register
pattern, not a MAC — v0.2.2 briefly claimed it), and programs ALL TX queue
DESAs at the zeroed ring before the engines come on.

v0.2.4 (from live-load logs: `CR=0xff`, `firmware ready (fw ver 19)`): reads
the real MAC out of the EFUSE PG packets (section 26 = offset `0xD0`,
`EFUSE_ACCESS` gate + bounded byte protocol) and programs `REG_MACID`,
instead of settling for the `02:52:54:…` fallback.

v0.3.0: LLT table init + MAC configuration from Linux (`RRSR`/`ARFR`/timing,
`RCR=0` = accept nothing), 64 real RX buffer descriptors with 4K buffers,
`ROK|RDU|C2HCMD` unmasked. With `RCR=0` no frames can arrive: silence proves
the IRQ path is live without DMA risk; any `ROK` would prove traffic.

v0.4.0: passive scan. `enable()` opens `RCR` to accept-all (no BSSID match);
`ROK` drains the ring (in-place re-arm, `RP` tracking) and parses the
in-buffer RX descriptor + 802.11 header, logging beacons with BSSID/SSID.
No TX yet: if the radio hears local 2.4 GHz APs on its default channel,
beacons appear; continued silence points at RF/BB channel setup (v0.5).

v0.5.0: radio on. BB prologue (`SYS_FUNC_EN` clocks, `RF_CTRL` reset
release), RF serial read/write (verbatim 3-wire protocol), channel/BW
read-modify-write (forced 20 MHz, channel bits kept), CCK+OFDM block
enable, RX sensitivity fix — all readback-verified in the log.

v0.5.1: the channel actually lives in the LOW 10 bits of RF `0x18`
(Linux sw_chnl mask `0x3FF`) — v0.5.0 preserved a reset field of 0 and
tuned nowhere. Now writes `RTL8192EE_CHANNEL` (default 1) explicitly.

v0.5.2: Linux `rtl92ee_phy_set_rf_on` verbatim (SPS + `SYS_FUNC_EN`
toggle; `TXPAUSE` restored to `0xFF` afterwards) plus a `getDebug
control selector dumping live `RCR/HISR/HIMR/RFMOD/RF_CTRL/DESA/RP`
state, so a silent radio can be distinguished from a deaf drain path.

v0.5.3 (from the live dump: `hisr=0x00100000` pending, `desc0w0=
0xFFFFFFFF`): unmasks HISR bit 20 to prove IRQ delivery end-to-end
(IRQs arriving = delivery works, radio merely deaf; still zero = MSI
routing broken), and readback-verifies the RX descs at program time to
separate a CPU-side mapping bug from the hardware touching the ring.

v0.5.4 (delivery proven: 611 bit-20 IRQs at exact 102.4 ms beacon ticks):
fixes the real bugs the dump exposed — the persistent RX-ring map was
never assigned (drain/debug read nothing), and `TRXDMA_CTRL` was left at
reset `0x0000`, starving RX DMA (Linux programs `(x & 0xF) | 0xF5B1`).

v0.6.0: full PHY tables, mechanically transcribed from Linux
(`reference/`, generator-checked lengths): MAC (101 byte writes), BB
PHY_REG (224 pairs) + AGC (266 pairs) with branch evaluation, RADIO A/B
(119+99 pairs) with delay/retry semantics, EFUSE crystal cap, channel
re-asserted last. PG power file skipped (TX-only).

v0.6.1: beacon alignment proof — `addr1` in the log line (must be
broadcast for beacons) plus a 96-byte hexdump of the first 3 beacons, so
any MPDU offset error is visible instead of trusted.

v0.6.2: ROK fires but frames decode as impossible `type=3/sub=15`
(`fc=0xFFFF` = reading broadcast bytes as frame control, 2 late).
Enriched RX line (`drv/shift/w0/addr1`) + 64-byte hexdumps of the first
4 non-beacon frames to fix the true MPDU offset in one round.

v0.6.3: hexdump forensics says the embedded RX descriptor is 24 bytes,
not 32 (`RX_DESC_SIZE` was right) — MPDU moves 8 earlier. Plus a bounded
one-shot dump of consumed descs to settle FS/LS semantics for the
split-frame question.

v0.7.0: first transmit. Dedicated MGMT TX desc/BD/packet rings, broadcast
probe request at 1M via UserClient selector 3 (`./tools/rtl8192ee-status
probe`), MGMT unpause only, and MGNTDOK completion counting. Ethernet
`outputPacket()` still drops; no association yet.

v0.8.0: scan cache. Beacons and probe responses feed a 32-entry BSS table
(BSSID + SSID + sightings) served over UserClient selector 4 —
`./tools/rtl8192ee-status scan` prints the visible network list.

v0.9.0: open-network association. Selector 5 `connect SSID` resolves the
BSSID from the scan cache, TXes auth (open, seq 1), polls for the auth
response, TXes assoc req (ESS capab, listen 10, SSID + rates), polls for
the assoc response, and reports success + AID. Link still DOWN (data
path is v0.10).

v0.9.1 (auth timeouts with working RX): PA bias from the hw_init tail
(TX may have been whispering), fresh probe + settle before resolving
the BSSID (phone randomizes MAC per session — a stale cache entry
TARGETS A DEAD ADDRESS), and logging of auth/assoc frames addressed
elsewhere to catch matcher misses.

v0.9.2 (reload-deaf bug, part 1): `connect` picked the FIRST cache entry
matching the SSID, but the phone's old randomized BSSID can linger next
to the live one (`f2:05… x1` vs `d2:f5… x354`) — auth went to a ghost.
Now picks the strongest (most sightings) and logs candidates. Adds
selector 6 `conninfo` (chosen BSSID, candidates, sightings, tx result,
auth/assoc state, notForUs) so diagnosis works WITHOUT the unified log,
which on this machine stalls/goes empty.

v0.9.3 (reload-deaf bug, part 2 — the real one): RX worked on the boot
load (320 beacons) and died on every unload/reload afterwards. Cause:
`stop()` freed the DMA rings while the TRX engines were still running,
so the chip kept DMAing into freed memory and the MCU/DMA pipeline was
left poisoned; the next init "succeeded" (fw ready, tables applied) but
never received a frame, and no interrupts fired. Fixes:
- `hwQuiesce()` on `stop()`: pause TX, close RCR, stop TRX (`CR=0`),
  clear HISR — BEFORE freeing rings.
- `hwBringUp()`: deterministic init from any prior state (clear
  `MCUFWDL`, 8051 self-reset, then power-on → FW → tables → rings),
  rearming RX descs and resetting `RP` when reusing rings.
- `RDU` interrupt now drains/re-arms the ring instead of only logging
  (previously a full RX ring stayed dead until reload).
- Selector 7 `reinit` + tool `./tools/rtl8192ee-status reinit`: full
  hardware bring-up in place, no unload needed.

v0.9.4: quiescing was not enough. After the poisoned first unload the chip
stayed "alive but deaf" through every reload AND soft reboot: TX worked,
registers read back identically to a good boot, but RXDMA never wrote a
single descriptor (`rp` stayed 0) and no `ROK` ever fired. So bring-up now
enters Hardware Power-Down (`APS_FSMCO+1` bit 7), waits, and releases it
through the normal power-on flow — a real MAC power cycle that resets the
analog/RF section, not just the digital state. `stop()` leaves the MAC in
that powered-down state too, so reloads start cold-like.

v0.9.5 (RX ring stall, found immediately after v0.9.4 restored reception):
RX worked, then froze at ~3.7k frames with an RDU interrupt storm
(~130k IRQ/s) and `rp` stuck. Two causes, both fixed:
- Readiness was taken from the buffer descriptor's FS/LS bits. Linux
  (`rtl92ee_rx_desc_buff_remained_cnt`) takes it from the ring pointer
  register `0x3B4` and treats FS/LS only as a sanity check: status can be
  written after the pointer advances, and a descriptor can legitimately
  stay FS/LS-clear. Gating on FS/LS stopped the drain there forever.
  `drainRx()` now computes the ready count from `0x3B4`
  (hi = HW write pointer, lo = host read pointer), resyncs `fRxIdx` to
  what the HW believes, and only falls back to FS/LS when the register
  carries no information.
- RX buffers were 4K, while Linux advertises 8192 + 24 bytes and allocates
  9100. An oversized frame under the old 4K allowance could wedge that
  descriptor permanently (and risk a DMA overrun). Buffers are now 9216 B
  with `RTL8192EE_RX_DMA_LEN` (8216) advertised, matching Linux.
- New watchdog: if RDU fires repeatedly while drains make no progress,
  `resyncRxRing()` re-arms every descriptor and advances the read pointer,
  rate-limited to ~1/second.
- `status` now prints `rxreg`, `rxIdx`, `rxWp`, `rdu`, `resyncs`.

v0.9.6 (association frames): RX was stable but open-auth timed out with
`txKr=0` and `notForUs=0`. Two 802.11 header bugs:
- Sequence Control was packed into the fragment nibble: byte 22 was
  `(seq << 4) & 0xF0` instead of `seq & 0x0F`. `connect` sends a probe
  first (seq 0, incidentally correct), which advances `fTxMgmtSeq` to 1,
  so the authentication went out claiming to be fragment 1 of sequence 0
  — a frame with no fragment 0, silently dropped by the AP. Fixed in
  probe/auth/assoc and in the TX-descriptor seq decode.
- Association capability advertised Privacy for an open network
  (`0x0431`); now `0x0421` (ESS + ShortPreamble + ShortSlot).
- `status` also reports `drops` to distinguish "reply never arrived" from
  "reply arrived but was discarded".

v0.9.7 (channel): auth still timed out with the fixed sequence field. The
scan never recorded which channel a BSS was on, and the radio only ever
tuned to channel 1 — the scan hears a nearby AP through front-end leakage
even when it is on ch 6/11, but a unicast auth sent on ch 1 is never
received by it. Beacons now expose the DS Parameter Set (IE 3), the cache
stores `channel`, `scan` prints `ch=`, and `connect` retunes RF_CHNLBW on
both paths (Linux's sw_chnl minimal form) before sending auth. `conninfo`
also reports `ch=`. Note: the `drops` counter turned out to be firmware
C2H reports (len 10-20), not lost frames.

v0.9.8 (management TX entry): probes and auth complete at the MAC
(`MGNTDOK`) but no AP ever answers us, and `scan` shows the target on the
same channel we are tuned to. Linux's `rtl_get_tcb_desc` submits every
management frame with `mac_id = 0` (the default/self entry) and rate id
`0xC + RATR_INX_WIRELESS_MC`; we were using MACID 7, a CAM entry the MAC
may treat as invalid and silently consume without radiating. Now MACID 0,
and `REG_TXPAUSE` is cleared to 0x00 as Linux keeps it (only the MGNT ring
holds valid BDs). Added `proberspForUs`: probe responses addressed to our
own MAC, the first direct proof that the TX chain radiates. `conninfo`
now reports the tuned channel and the `copyConnect` field was actually
wired up (it read 0 before).

v0.9.9 (lab): the MAC still completes management frames with no AP ever
answering (`proberspForUs=0`). Added live instrumentation so the fault can
be isolated without a reload per experiment: `regread`/`regwrite` for MAC,
BB and RF-A/RF-B registers, `settx macid rate rateid [txpause]` to override
the management TX descriptor, and `loopback <mode>` to set the MAC loopback
bits (`REG_CR+3[27:24]`). `status` now also reports `ownProbe`: our own
probe requests seen in RX, which proves the TX descriptor, frame and DMA
path when loopback is enabled.

## Is MacKernelSDK useful? Yes — required

`~/Desktop/MacKernelSDK` provides the IOKit kernel headers (`IOPCIDevice`,
`IOEthernetController`, `IONetworkMedium`, …) and `Library/x86_64/libkmod.a`
needed to build any kext with modern Xcode (26.x). Without it, `#include
<IOKit/...>` + linking a `KEXTBUNDLE` fails. This project uses it via
`-I …/MacKernelSDK/Headers` and linking `libkmod.a` (see `build.sh`).
It also ships `IOKit/80211/*` headers (from Black80211), but those are a
stale snapshot of the **private** `IO80211Family` API — not usable for a
stable native Airport driver on Tahoe, which is why v0.1 subclasses the
stable `IOEthernetController` instead (same pattern as `itlwm` + HeliPort).

## What v0.1 actually does (honest)

- Matches `IOPCIDevice` `0x818B10EC` / `pci10ec,818b`
- Enables PCI MEM + BusMaster, maps BAR0, logs `CR / SYS_FUNC_EN /
  APS_FSMCO / MCUFWDL / SYS_CFG1`
- Powers the MAC block, reads the burned-in MAC from `REG_MACID` (EFUSE
  autoload), falls back to a locally-administered `02:52:54:..:..:EE` MAC
- Downloads `firmware/rtl8192eefw.bin` (31,818 bytes, embedded at build
  time because the kernel cannot read files; falls back to
  `~/Desktop/rtl8192eefw.bin` if the repo copy is missing) following Linux
  `rtl8192ee/fw.c`: `enable_fw_download → page writes to 0x1000 →
  disable → poll CHKSUM_RPT → set RDY → 8051 self-reset → poll WINTINI_RDY`
- Attaches an `IOEthernetInterface` with the real MAC so the card shows as
  `enX` with link DOWN

## What v0.1 does NOT do (no surfing yet)

TX/RX descriptor rings, PCI interrupts, RX parsing, scan/assoc/auth/WPA,
H2C/C2H mailbox, rate control, power tables, and the user-space control app
are **not implemented**. `outputPacket()` drops cleanly (`kIOReturnOutputDropped`)
and logs once, so the stack never wedges — but you cannot join a network yet.
Porting the full Linux `rtl8192ee` (`phy.c`, `rf.c`, `trx`, `table`, `dm`,
~15–30k lines + calibration) to XNU + validating against `IO80211` changes
per macOS release is weeks–months of work with hardware in the loop. Anyone
promising a one-shot "fully working WiFi kext" for this chip on Tahoe is
overselling.

## Build

```sh
./build.sh            # uses MacKernelSDK + firmware/rtl8192eefw.bin
./build.sh --clean    # WARNING: also removes RTL8192EE.kext (the staged bundle)
```

`firmware/rtl8192eefw.bin` is tracked in the repo (GPLv2, from the Linux
rtlwifi tree). `build.sh` uses it first and falls back to the old
`~/Desktop/rtl8192eefw.bin` path. `MacKernelSDK` remains an external
dependency (`~/Desktop/MacKernelSDK`, or set `MACKERNELSDK=`).

`build.sh` also generates `build/kmod_info.c` from `Info.plist` (bundle id +
version) — every kext must export `_kmod_info` or `kmutil load` fails with
"kexts must have a _kmod_info symbol". (This was missing in the first v0.2
build; fixed — if you hit that error, just rebuild.)

Rebuilds `RTL8192EE.kext/Contents/{MacOS/RTL8192EE,Info.plist,
Resources/rtl8192eefw.bin}`. Compile was verified with Xcode 26.6
(`Mach-O 64-bit kext bundle x86_64`, `Info.plist OK`, undefined symbols are
kernel KPI only).

## Test-load safely (manual, needs your password)

Your SIP is already `Custom` with `Kext Signing: disabled` and
`boot-args -v keepsyms=1 amfi_get_out_of_my_way=1`, which is the right base.
Back up first, keep a bootable OpenCore USB handy — a bad WiFi kext **can**
panic the kernel.

```sh
# 1. Build, fix ownership, ad-hoc sign (macOS requires root:wheel)
./build.sh
sudo rm -rf RTL8192EE.kext
sudo cp -R build/RTL8192EE.kext RTL8192EE.kext
sudo chown -R root:wheel RTL8192EE.kext
sudo chmod -R 755 RTL8192EE.kext
sudo codesign --force --deep --sign - RTL8192EE.kext

# 2a. Stage the new version into the auxiliary kernel collection.
#     This DOES NOT live-load on a running kernel: it returns exit 28
#     ("requires a reboot") by design and builds
#     /Library/KernelCollections/AuxiliaryKernelExtensions.kc.
sudo kmutil load -z -p RTL8192EE.kext
# -z is required for the ad-hoc signature; without it macOS reports
# "Bad code signature" even though the bundle is signed.

# 3. REBOOT once. On this Hackintosh the boot does NOT auto-load the AuxKC
#    (kmutil's manager settings do not include the collection paths and
#    com.apple.kcgend is not loaded in the normal environment). After the
#    reboot, load it from the AuxKC without a second reboot:
sudo kmutil load -z -v -b com.hackintosh.RTL8192EE
sudo kmutil load -z -v -P RTL8192EE -b com.hackintosh.RTL8192EE

# 4. Verify
kextstat | grep RTL8192EE        # com.hackintosh.RTL8192EE (0.10.18)
ifconfig en5                     # MAC 00:00:00:00:00:01
./tools/rtl8192ee-status         # fwLoaded=1 enabled=1 chip=0x1139

# The same flow is wrapped by:
#   sudo ./install_test.sh         # stage/sign; prints reboot instructions
#   # reboot
#   sudo ./install_test.sh load    # load from the AuxKC
#   sudo ./install_test.sh unload  # unload the live kext
#
# IMPORTANT: no /Library/Extensions copy and no --persist. A panicking kext
# must never reach a persistent path or every boot panics.
#
# Do not move RTL8192EE.kext after staging: the AuxKC records that path.
# Every new CFBundleVersion needs the stage -> reboot once -> load -b cycle;
# after that, load -b works on later boots without re-staging.
```

Expected on success: `ioreg` shows `RTL8192EE` under `pci10ec,818b@0`, kernel
log shows `SYS_FUNC_EN`, `MAC …`, `firmware ready`, and a new `enX` appears
with the card's MAC but `status: inactive` (link DOWN by design in v0.1).
If you get a panic, boot OpenCore without the kext (or recovery) and remove it.

## Status tool (no log windows needed)

`tools/rtl8192ee-status` queries the live driver through its UserClient and
prints firmware state plus interrupt/RX counters — ground truth for whether
anything arrived, without waiting on `log`:

```sh
clang -O2 -Wall -framework IOKit -framework CoreFoundation \
  tools/rtl8192ee-status.c -o tools/rtl8192ee-status
./tools/rtl8192ee-status
# fwLoaded=1 enabled=1 chip=0x1139 fwVer=19
# intr=0 rxOk=0 frames=0 beacons=0
# mac=00:00:00:00:00:01

# Bring-up controls (all one-shot):
./tools/rtl8192ee-status reinit          # power-cycle the MAC/FW, restore rings
./tools/rtl8192ee-status sweep           # scan channels 1..13
./tools/rtl8192ee-status scan            # print the BSS cache
./tools/rtl8192ee-status connect SSID    # open-network auth+assoc
./tools/rtl8192ee-status conninfo        # BSSID/auth/assoc/AID
./tools/rtl8192ee-status setdata 2       # raise the BSD link + data path
./tools/rtl8192ee-status setdata 0       # drop back to management-only
```

If the debug block prints `rcr=0xeaeaeaea` / `rfmod=0xeaeaeaea`, the MAC
register file is unclocked (the chip idled into its internal power-down).
That is not a crash: run `reinit` before sweeping or connecting. The counters
stay stale until the chip is powered back up.

## Roadmap to real WiFi

1. TX/RX rings (`REG_BCNQ_DESA`, `REG_MGQ_DESA`, `REG_VOQ/V regret...`,
   `REG_RX_DESA`), `IOMbufMemoryDescriptor` DMA, `IOInterruptEventSource`
2. `H2C` mailbox (`REG_HMEBOX_0..3`) + `C2H` events, rate mask (`REG_RRSR`,
   `REG_ARFR0`), `REG_CR` TX/RX enable
3. Port `rtl8192ee/{phy,rf,table,dm,trx}.c` init + channel/bandwidth switch
4. 802.11 MLME: scan → auth → assoc → 4-way handshake (or WPA in-app)
5. `IOUserClient` + control app (HeliPort-style) for SSID/passphrase, since
   `IOEthernetController` has no native WiFi UI
6. Power management, WoWLAN, coexistence, regulatory

## Faster practical alternatives

- Swap the PCIe card for a natively supported Broadcom (e.g. BCM94360CD /
  Fenvi T919, real Airport, Handoff/Continuity) — best macOS experience.
- Intel AX200/AX210 + `AirportItlwm` + `HeliPort` (community-supported).
- USB WiFi dongle with existing macOS drivers, or keep using phone USB
  tethering (`HoRNDIS.kext` is already on your Desktop for that).
- Keep this kext as the bring-up foundation and iterate with hardware logs.

## Credits

Register/FW flow ported from Linux `rtlwifi/rtl8192ee` (`reg.h`, `fw.h`,
`fw.c`, GPLv2, © Realtek / Larry Finger et al.). macOS glue is original.

v0.10.0: open-network association works end to end (AndroidAP_3482, AID 1).
Two root causes: the Pixel hotspot only answers OFDM, so management frames
sent at 1M CCK were invisible to it; and the hotspot picks a new channel per
session, while passive scanning only covers the tuned channel. Management
frames now default to 54M, `connect` sweeps channels 1..13 with a probe on
each, and a successful assoc programs REG_MACID/REG_BSSID and asserts link
status. Added a 32-entry BE data queue with Ethernet <-> 802.11 ToDS/FromDS
conversion (LLC/SNAP), so DHCP and ping can run over the network interface.
`status` reports connected/txData/rxData.

v0.10.1: staged data-path enablement (`setdata 0` = association only,
`1` = RX delivery, `2` = full). RX mbufs use MBUF_DONTWAIT; outputPacket
no longer keeps a 3 KB frame buffer on the kernel stack.

v0.10.2: the first stage-2 (link up + DHCP) test hard-froze the machine,
with no panic report. `IMR_C2HCMD` was enabled although nothing drains the
firmware C2H mailbox: an unserviced level source re-asserts forever and
pins the workloop. C2H is now masked, and the ISR masks everything if 20000
consecutive IRQs carry no RX/mgmt work. Data TX now rides the already-proven
MGNT ring by default (`setdata 2`); the BE ring is `setdata 3`. Fixed the
TX descriptor BMC bit (broadcast/multicast DA was always marked unicast) and
the MGMT packet staging area (now 8 x 2048, was 8 x 512 inside a 4 KB page).

v0.10.3: data frames were being fetched (RP advanced) but never radiated:
the 8051 re-paused `REG_TXPAUSE` back to `0xFF` after every submission
because the driver never told it the station had joined. `setDataLink(true)`
now sends the two H2C mailbox commands Linux sends on connection —
`SETPWRMODE` (0x20, FW_PS_ACTIVE_MODE) and `MSRRPT` (1, connect, macid 0) —
then logs the `TXPAUSE`/`HMETFR` readback. Disconnect sends MSRRPT(0).
H2C uses the 4x8-byte `HMEBOX`/`HMEBOX_EXT` mailbox with the `HMETFR`
handshake. Build output moved to `build/` so a loaded root-owned bundle no
longer blocks rebuilds.

v0.10.4: diagnostics only. Beacon/probe-response log now includes the
capability word and RSN/WPA IE presence (`cap=0x1501 rsn=0 wpa=0` proved the
Pixel hotspot is genuinely open), and deauth/disassoc frames addressed to us
are logged with their reason code. A stale Android hotspot client entry was
blocking assoc; toggling the hotspot fixed it (auth+assoc OK, aid=1).

v0.10.5: the H2C join report works — after `setdata`, `TXPAUSE` stays 0x00
and the 8051 reads both boxes (`HMETFR=0x00`). But mode 3 (BE ring) hard-froze
the machine a second time under sustained DHCP traffic, so the BE ring is
disabled: `setdata 3` now aliases to the stable MGNT-ring path until the TX
completion/report path exists. Also, BMC frames (DHCP DISCOVER, ARP) were
leaving at 1M CCK because the firmware programs RRSR from the AP's basic set
and the lowest basic rate wins; Pixel-class hotspots cannot hear CCK at all.
`setDataLink(true)` now forces RRSR=0x0FF0 (6M-54M OFDM only), so broadcasts
leave at 6M.

v0.10.6: the H2C join is gone again. It did unpause TX (v0.10.4/0.10.5 showed
`TXPAUSE=0x00`), but it also woke the 8051's own reserved-page TX machinery,
which we never configure — both builds hard-froze minutes after sending it.
Each submit still writes `TXPAUSE=0x00` itself, which is how management frames
have always radiated, and RRSR stays OFDM-only. BE ring remains disabled.
New lab path for reboot-free iteration: selector 13 (`labarp TARGET [SOURCE]`)
builds one broadcast ARP request and sends it through the MGNT ring while the
BSD link stays down; ARP replies are logged (`LAB ARP reply ... is-at ...`)
and counted in `rxData`. This exercises TX radiation + RX reception with no
DHCP client, no output queue and no `inputPacket` in the path.

v0.10.7: fixed the 802.11 sequence-control encoding in every builder. The low
sequence nibble was going into the fragment-number field (`seq_ctrl =
seq`, not `seq << 4`), so most data frames left as stray fragments the AP's
defragmentation discards; consecutive frames also shared one on-air sequence
number. All builders (probe/auth/assoc/data/ARP/DHCP) now emit
`(seq << 4) | frag` with frag=0. New selector 14 (`labdhcp`) sends one
hand-built DHCP DISCOVER (broadcast, so no subnet knowledge needed) through
the same MGNT path; `handleDataFrame` parses and logs BOOTP replies
(`LAB DHCP type=... yiaddr=... server=... router=... mask=...`) while the
BSD link stays down. That single frame both proves broadcast data TX and
reveals the Pixel's (randomized) hotspot subnet. Both lab commands take an
optional QSLT override (`labarp TARGET [SRC [QSEL]]`, `labdhcp [QSEL]`):
0x12 (default) tags the data frame as MGNT, 0x00 tags it as BE — the value
Linux uses for data — while the ring stays MGNT. This separates "the AP drops
data on the MGNT queue" from "the frame never radiated" without a rebuild.

v0.10.8: `connect` clears the scan cache before its channel sweep. Toggling
the Pixel hotspot randomizes the BSSID, but the old entry stayed in the cache
with a much higher sighting count (x172 vs x7) and kept winning the
strongest-candidate pick, so auth went to a dead MAC and timed out. Clearing
first means only BSSes heard during this sweep are considered.

v0.10.9: default management/data rate is now 6M OFDM instead of 54M. After a
reload the AP stopped answering 54M unicast (auth/auth timeouts) while 6M
worked every time, so `setrate 4` was needed after every load — that step is
now built in. 54M is still available through `setrate`. The `labdhcp` run in
v0.10.8 proves the full data path: a hand-built DISCOVER sent through the
MGNT ring got an OFFER in 89 ms (`yiaddr=10.26.74.194`, server/router
`10.26.74.14`, mask `255.255.255.0`). Next step is the real link-up + BSD DHCP.

v0.10.10: TX ring geometry fix and a crash-isolation mode.
- The MGNT ring grew from 8 to 512 BDs, matching Linux's `TX_DESC_NUM_92E`.
  With 8 entries the TX DMA can prefetch across the wrap onto stale descriptors
  (old length/psb/address); frames then report "TX done" but never radiate and
  the queue wedges — exactly the pattern seen after ~45–60 probes/auth frames
  (AP stopped answering while RX beacons stayed perfect, RP==WP, no DMA error).
- The shared BCN/VO/VI/BK placeholder ring is now 256×64 = 16 KB instead of
  256×32 = 8 KB. The MAC is told 256 BDs with 4 segments (64 B/BD); the old
  allocation left the upper half of the descriptor window outside the mapping.
- `txoff 1|0` (selector 9, fifth scalar) refuses every TX path (`connect`,
  probes, lab data) without touching RX, so the card can soak-test loaded with
  zero TX and separate an RX/IRQ hang from a TX/DMA hang. `settx` takes an
  optional fifth argument for the same bit.
- `TX diag` log samples `FIFOPAGE` (0x0204), `TXPKT_EMPTY` (0x041A) and `RQPN`
  every 32 frames plus the first four, so page reclamation can be watched live.

v0.10.11: RX descriptor readiness fix — the association blocker.
- The RX drain required bits 15+16 of the buffer-desc status word (treated as
  LS/FS) before parsing a frame. On this chip bits 16+ carry the descriptor
  index (0x0000e018, 0x0001e018, 0x0002e018, ...), so bit 16 is index parity:
  every even-indexed frame was logged as "multi-buffer" and dropped. That
  silently discarded roughly half of all received frames, including auth and
  assoc responses — `connect` succeeded or timed out depending on which
  descriptor slot the AP's reply landed in. The pointer register (0x3B4) is
  now the only readiness gate, matching Linux's new-flow RX loop; the buffer's
  own length/CRC fields do the validation.
- Auth and assoc are retransmitted up to 4 times, 150 ms apart (was one frame
  with a 2 s wait), so one lost unicast management frame no longer costs the
  whole association.
- 20 ms settle after the channel switch before the unicast auth.

A batch of follow-up `labarp` frames hung the machine (no panic, no
flush), so the ARP side of the lab path is dropped. The likely reason no
ARP reply was ever logged is that the phone's DHCP server never leased
`10.26.74.194` to us, so there was no ARP binding for it to answer — and
the OFFER already proves TX+RX, so it does not matter. The ARP hang is
the first one seen on the MGNT ring; if mode-2 DHCP traffic reproduces it,
the missing TX-completion/reclaim path is the prime suspect.

v0.10.12: RX descriptor publication race + doorbell ordering.
- Crash captured at 13:05 on Oct 22 with v0.10.11: association succeeded,
  `labdhcp` got its OFFER (`10.26.74.194`) at 13:05:15.688, the status
  `probe` sent probe #31 at 13:05:17.682 (TX done #34), and the RTL RX
  never logged another beacon. The kernel log stops there; the last
  userland entries are the pre-existing Bluetooth XPC loop at 13:05:22;
  the machine was rebooted at 13:05:59 with no panic report. The RX DMA
  engine stopped right after the probe, so the driver is the active
  failure, not the Bluetooth loop.
- v0.10.11 made the 0x3B4 pointer the only RX readiness gate. Linux's
  new-flow loop still calls `rtl92ee_rx_check_dma_ok()`: it waits (up to
  20 reads) for the buffer descriptor to show total_len/FS/LS before
  consuming it, because the pointer can lead the descriptor write.
  `drainRx` now does the same bounded wait; if the descriptor is still
  not published it stops draining and leaves the descriptor/RP for the
  RDU watchdog, instead of parsing and re-arming an in-flight buffer.
  This is the likely cause of the RX engine stopping.
- Added `__sync_synchronize()` after the TX descriptor/BD/packet writes
  and before the MGNT/BE WP doorbells, and after the RX descriptor
  re-arm and before the 0x3B4 RP write. Without it the compiler/CPU can
  make the doorbell visible before the descriptor it points at.
- Added an ROK storm breaker: 32 consecutive ROK interrupts that drain
  zero frames now trigger `resyncRxRing()`; after 8 resyncs interrupts
  are masked. Previously only RDU storms were bounded, so a level ROK
  with no frame pinned the workloop forever (no panic, no logs).
- `getDebug` reports `rxWait` (descriptor-not-published events) and
  `rokStalls` (ROK thresholds hit) so the next run shows whether the
  wait or the storm path fired.

v0.10.13: linked-data-path guards + warm-reinit ring repair.
- `setDataLink` wrote `REG_RRSR` with `regWrite32`. `REG_RRSR` is a 16-bit
  register; `0x0442`/`0x0443` are the ACK-preamble / 40 MHz prime-SC bytes.
  Linux writes only bytes 0x0440-0x0441. The driver now writes 16 bits
  (`0x0FF0`), preserving 0x0442/0x0443. `REG_MACID`/`REG_BSSID` are likewise
  6-byte registers; the 32-bit writes at +4 touched reserved bytes
  0x616/0x617 and 0x61E/0x61F, so link-up now programs them byte-wise.
- Warm `reinit` logged `MGMT TXBD override ... RP=42 WP=0`. The MAC reset
  in `hwBringUp()` does not reset the MGNT hardware read pointer, so zeroing
  the host WP while the HW still owned entry 42 desynchronised the ring; the
  next doorbell could make the TX DMA walk stale descriptors. The driver now
  reads the HW RP after reprogramming the ring and parks the host WP at it
  (ring empty), then writes that WP back. The BE ring gets the same treatment.
- Mode-2 data TX keeps at most one MGNT frame in flight. BSD emits a burst
  the instant the link goes active (IPv6 RS/MLD, mDNS, ARP, DHCP); the
  earlier labarp batch hang is consistent with overrunning the queue before
  the first MGNTDOK. Excess frames are dropped (not stalled) and the protocol
  retries after the TX-done interrupt. If the TX-done interrupt is missed but
  the HW RP has caught up with the host WP, the guard releases. `txThrottled`
  in the status output counts the drops.
- Forensic note (14:24 boot): `connect` failed with `SSID not in scan cache`,
  so `setdata 2` at 14:52:34 never called `setDataLink`; the four status
  invocations at 14:53:00-07 produced no driver log, and the OS shut down
  normally at 14:53:13. That run did not exercise a linked data TX. A valid
  test must associate first (`connect: ASSOCIATED aid=...`) and show
  `link UP` from `setdata 2` before `txoff 0` is meaningful.
- Rebuild `tools/rtl8192ee-status` after this change (`RTL8192EEStatus` grew
  by one field); an old tool is rejected by the UserClient size check and
  never reaches the `txoff`/`setdata` selectors.

v0.10.14: the v0.10.13 one-frame guard actually held only one frame.
- The guard computed `fTxMgmtSubmitted - fTxMgmtOk` and then *cleared* it
  whenever the hardware read pointer equalled the host write pointer. On
  this MAC the read pointer advances when the descriptor is fetched, not
  when the frame completes: the doorbell and the fetch can be the same
  instant, so the very next `outputPacket` saw `RP == WP`, released the
  guard, and let the whole BSD burst onto the MGNT queue. That is the same
  submit pattern as the labarp batch hang and cannot protect the first
  linked data TX.
- The guard is now a dedicated `fDataTxInFlight` flag. It is set only for
  data frames submitted through `txMgmtFrameQ` (frame-control type 2) and
  cleared only by a real `MGNTDOK` interrupt. Management frames (probe,
  auth, assoc) do not set it. There is deliberately no RP fallback: if a
  completion is missed, data stalls with `txThrottled` climbing instead of
  dumping the burst into the firmware. A stall is testable; a ring/FW wedge
  is not.
- `txoff 1|0` and any `setdata` mode change reset the flag. The MGNTDOK
  handler logs `(data guard released)` when it was the data frame that
  completed, so the first live run can distinguish "TX done arrived" from
  "guard never released".
- Added the missing `createOutputQueue()` override: an `IOGatedOutputQueue`
  on the driver workloop. Without it the interface calls `outputPacket()`
  directly from every data-link client thread, and that function walks the
  MGNT write pointer, descriptor, BD and packet staging area with no lock.
  Two clients could pick the same `idx` and ring the same doorbell. The gate
  also serializes output against the interrupt/RX workloop and makes the
  `fDataTxInFlight` arm/check atomic with respect to `MGNTDOK`.
- This is the build to test with the staged sequence: associate, `txoff 1`,
  `setdata 2` (expect `link UP`), then `txoff 0`. The first BSD frame is
  allowed; every later frame is dropped until its MGNTDOK. If the machine
  still stops after `txoff 0`, the failure is in the first frame itself (or
  its completion/response), not in a burst.

v0.10.15: start the gated output queue.
- v0.10.14 live result: after `connect`, `txoff 1`, `setdata 2`, and
  `txoff 0`, the machine was stable with `dataMode=2`, `txpause=0x00`, and
  beacons climbing, but `txData=0` and `txThrottled=0`. A single
  `ping6 -c 1 ff02::1%en5` was answered by the local stack
  (`fe80::d:8a4e:5e8d:3660%en5`) and still left `txData=0`. `en5` was
  UP/RUNNING with the 169.254 fallback address.
- Cause: `createOutputQueue()` only constructs the `IOGatedOutputQueue`.
  IOKit starts an output queue stopped; the target must call `start()`.
  v0.10.14 never did, so every BSD packet was enqueued and never delivered
  to `outputPacket()`. This is also why `txThrottled` stayed 0 (the guard
  was never reached).
- Fix: `enable()` calls `getOutputQueue()->start()` (logging `output queue
  start ok|FAILED`); `disable()` calls `stop()` before dropping RCR.
  `start()` is idempotent. The link/mode/`txoff` guards still drop packets
  until the staged link-up, so starting the queue at interface-enable time
  does not transmit anything early.
- Expected on the next run: `enable` log includes `output queue start ok`;
  the single `ping6` produces a real `DATA TX via MGNT` log and
  `txData=1`. If it still stays at 0, stop and report the enable log.

v0.10.16: one-frame linked-data probe (BSD path excluded).
- Timeline correction: `last reboot` shows 16:52 and 16:56, and the v0.10.15
  root bundle was installed at 16:53:37. So v0.10.15 *was* loaded between
  16:53 and the 16:56 hard reset; the 16:51 shutdown-stall stackshot belongs
  to v0.10.14. Both builds still stop on the first BSD data frame. Starting
  the gated output queue was necessary, but it is not the whole defect.
- Added `labprobe [0-3]` (UserClient selector 15). With the BSD link down and
  `fDataMode` forced to 0, it writes the `setDataLink` link registers
  (mode 1 = `REG_MACID`/`REG_BSSID` byte-wise, mode 2 = `REG_RRSR=0x0FF0`,
  mode 3 = both), sends exactly one 88-byte IPv6-multicast data frame
  (`33:33:00:00:00:02`, ethertype `0x86DD`, the same length as the ping6)
  through the MGNT ring. The tested link registers are left in place so the
  MAC transmits with exactly that state; reload before trying another mode.
  No mbuf, no output queue, no `setLinkStatus`, no join H2C.
- The probe runs on the controller command gate and returns busy if
  `fDataTxInFlight` is still set, so it cannot stack a second frame on the
  MGNT ring. It uses the same 6M / rate-id `0x13` / macid 0 descriptor as the
  BSD data path.
- Test: fresh load, `connect SSID` (associate only; do **not** run
  `setdata 2`), then `./tools/rtl8192ee-status labprobe 3` — one frame.
  If the machine survives, the first-frame defect is in the BSD output path
  (output queue/mbuf/stack) or in the link-active RX delivery, not in the
  link-up register state or the 88-byte frame itself. If it stops, the next
  cold-boot run is `labprobe 0` to separate the register writes from the
  frame/descriptor path.
- Do not run ping6, DHCP, `setdata 2`, or `txoff 0` after the probe until the
  result is known.

v0.10.17: fix labprobe command-gate argument shift.
- The current `IOCommandGate::runAction` signature is `(action, arg0, arg1,
  arg2, arg3)` with **no separate target argument**. v0.10.16 called it as
  `runAction(action, this, &mode, ...)`, so the action received `this` as
  `arg0` and `&mode` as `arg1`; it read the controller's vtable pointer as
  the mode, hit `mode > 3`, and returned `kIOReturnBadArgument` (0xe00002c2).
  No frame was submitted (`txData=0`), so the first run was inconclusive.
- v0.10.17 passes `&mode` first and the controller explicitly as `arg1`; the
  action reads the mode from `arg0` and the controller from `arg1`. Entry is
  logged as `LABPROBE entry mode=...`. Frame/register logic is unchanged.
- Test remains: fresh load, `connect SSID` only (dataMode 0), then
  `./tools/rtl8192ee-status labprobe 3`; one frame, no ping6/DHCP/setdata 2.

v0.10.18: fix mode-2 RX delivery (multi-segment mbuf with empty first mbuf).
- Re-checked the RX descriptor length against `rtlwifi_pci.c`: `len` from
  `get_rx_desc_pkt_len()` is already the 802.11 MPDU length. Linux does
  `skb_put(len)` and then `skb_reserve(24 + drvinfo + shift)`; `skb->len`
  stays `len`, so the descriptor/drvinfo/shift are skipped by the MPDU
  pointer, not subtracted from `len`. `RCR_APPFCS` (bit 31) is clear in
  `RCR_ACCEPT_ALL`, so the buffer has no FCS either. The earlier
  "subtract hdrSkip/FCS" theory was wrong; it was reverted before building.
- Root cause of the mode-2 freeze: `mbuf_allocpacket(..., maxchunks=NULL,
  ...)` returns a **two-mbuf chain** for packet lengths between `MHLEN` and
  `MINCLSIZE`, and every fresh segment has `m_len == 0`. `mbuf_copyback()`
  then grows only the last segment, so the first mbuf (the one carrying
  `M_PKTHDR`) stays empty. `inputPacket()` receives a malformed chain and
  the kernel hard-freezes. Small frames (ARP, ~42 B) use one mbuf and are
  safe; DHCP OFFER / larger IPv6 frames are in the fatal range, which is
  why the first mode-2 delivery could survive a moment and then hang.
- Fix: pass `maxchunks = 1` to `mbuf_allocpacket()`. For every `ethlen`
  <= 1600 this forces a single mbuf+cluster segment; `mbuf_copyback()` grows
  mbuf 0, so the Ethernet header and payload are in the packet-header mbuf.
  Also check every `mbuf_copyback()` result and `mbuf_freem()` the chain on
  failure; log the first four actual deliveries and stop treating
  `inputPacket()`'s positive "packets submitted" count as an `IOReturn`.
- Test: live-load 0.10.18, `sweep`, `connect SSID`, then `setdata 2` and
  request DHCP or run ping6. If it survives, `rxData` must advance. Do not
  run the full path until the isolated delivery is confirmed.

## v0.10.18 live validation (2026-10-24)

**Result: association + DHCP + ICMP RX/TX pass, no freeze.**

- Load: the AuxKC already contained 0.10.18, but the 20:39 boot did not
  auto-load it. `kmutil load -z -v -b com.hackintosh.RTL8192EE` loaded it
  without another reboot; `kmutil load -z -v -P RTL8192EE -b ...` also
  returned 0. `kextstat` reports 0.10.18 and `en5` exists with
  `00:00:00:00:00:01`.
- Idle MAC state: after a few minutes idle in dataMode 0, the register
  block read `rcr=0xeaeaeaea rfmod=0xeaeaeaea` (the MAC register file had
  idled into its unclocked power-down state). This is not a crash.
  `./tools/rtl8192ee-status reinit` restored CR/RCR/RFMOD and the rings;
  sweep/connect then worked normally. Check the debug block and run
  `reinit` first if it reads 0xEA.
- Open-AP requirement: `AndroidAP_3482` was initially WPA2
  (beacon `cap=0x1511`, `rsn=1`, `wpa=0`). Association still succeeds, but
  its data frames carry the Protected bit and `handleDataFrame()`
  deliberately drops protected frames. DHCP therefore reports no server
  and `rxData` stays 0. This is not an RX-delivery bug.
- After setting the hotspot security to None/Open, the phone came back as
  a new BSSID `00:00:00:00:00:02` on channel 11, beacon `cap=0x1501`,
  `rsn=0`. Open association: authStatus=0, assocStatus=0, `aid=1`.
- DHCP: `ipconfig set en5 DHCP` produced a lease
  `10.26.74.194/24`, router/DNS `10.26.74.14`, DHCP ACK (vendor
  `ANDROID_METERED`). The machine stayed alive; the OFFER/ACK were
  delivered through the fixed `inputPacket()` path.
- Ping: `ping -c 1 10.26.74.14` -> `64 bytes from 10.26.74.14:
  icmp_seq=0 ttl=64 time=48.920 ms`, 1/1 received.
- Counters: `rxData` 66 after DHCP, 67 after the first ping; `txData` 110;
  `connected=1`, `dataMode=2`, `txThrottled=2`; RX ring advancing.
- A follow-up `ping -c 3 -i 0.3 10.26.74.14` also passed 3/3 (5.3-56.6 ms);
  `rxData` reached 109 and `txData` 128, with no freeze.
- Fresh-reload regression (same boot, 21:48): after unloading and loading
  0.10.18 again, `connect` + `setdata 2` re-associated to the open BSSID,
  DHCP automatically reclaimed `10.26.74.194`, and `ping -c 3` passed 3/3
  (3.0-55.2 ms) with `rxData=43`, `txData=40`. The mode-2 fix survives a
  cold driver load, not just a reinit.
- The high `drops` count is mostly short control/ACK frames
  (`RX drop len=10/16` in `dmesg`), not data-frame loss.
- The `maxchunks=1` fix is therefore hardware-proven for real DHCP and
  ICMP data frames in both directions. WPA2 data remains unsupported;
  restore the hotspot to WPA2 after the test.

## v0.11.0 — WPA2-PSK / AES-CCMP supplicant

Scope is deliberately narrow: **WPA2-Personal with AES-CCMP only**.
WPA3/SAE, WPA2/WPA3 transition requiring PMF, WPA1/TKIP and 802.1X/EAP are
not supported and are rejected rather than half-installed. The open-network
path from v0.10.18 remains the fallback and is unchanged.

The kext now does the whole 802.11i station side because macOS sees this
device as an Ethernet controller and never runs its own Wi-Fi supplicant:

- PBKDF2-HMAC-SHA1(SSID, passphrase) -> PMK (4096 iterations, or a 64-hex PSK)
- PRF-512(PMK, AP/STA MAC, ANonce/SNonce) -> PTK (KCK/KEK/TK)
- EAPOL-Key 2/4 and 4/4, including retransmitted message 1 and message 3
- RFC 3394 AES key unwrap for the GTK; CCMP GTK must be exactly 16 bytes
- RTL92EE pairwise CAM entry 4 + group CAM entry by GTK key ID, SECCFG, and
  `RCR_APP_MIC|RCR_APP_ICV` so received MICs stay in the RX buffer
- hardware CCMP TX/RX through the normal data path

The RSN parser reads the RSN element's little-endian suite counts (EAPOL
fields remain big-endian). It accepts a CCMP pairwise suite, a PSK AKM, and
requires a CCMP group cipher.

### Hotspot prerequisites

Use a 2.4 GHz hotspot configured exactly as **WPA2-Personal (WPA2-PSK)** with
**AES/CCMP**. Prefer disabling WPA3 and PMF/802.11w for this first test; a
WPA3-only AP has no PSK AKM and is refused. TKIP and WPA1-only are refused.
The test interface is `en5`; do not touch `en0`/`en1`.

### Stage and load v0.11.1

Live-load only; never use `--persist`, and keep the previous `0.10.18`
loaded until the new build is signed and reviewed.

```sh
./build.sh
# 1. Sign/stage the new version (needs the admin password):
sudo ./install_test.sh
# 2. The first staging of a new CFBundleVersion normally returns exit 28.
#    Reboot once, then:
sudo ./install_test.sh load
kextstat | grep RTL8192EE        # must say 0.11.1
./tools/rtl8192ee-status         # check fwLoaded=1 enabled=1
```

Do not move or delete `RTL8192EE.kext` after staging: the AuxKC records that
path. If the status debug block reads `rcr=0xeaeaeaea`/`rfmod=0xeaeaeaea`,
run `./tools/rtl8192ee-status reinit` before scanning; that is the known
unclocked-idle state, not a crash. `reinit` clears keys and the link.

### WPA2 test sequence

```sh
# 0. Optional fresh start; reinit also clears stale WPA state.
./tools/rtl8192ee-status reinit

# 1. Scan, then connect. Omit the passphrase (or pass "-") so getpass reads
#    it from the terminal instead of putting it in shell history/argv.
./tools/rtl8192ee-status scan
./tools/rtl8192ee-status connect-wpa2 'MyHotspotSSID'

# 2. The connect call blocks while the in-kext supplicant runs. Inspect:
./tools/rtl8192ee-status conninfo
./tools/rtl8192ee-status
# Success: wpaState=3 (Done), keysInstalled=1, eapolRx>=2, eapolTx>=2.
# Failure: wpaState=4 and a wpaStatus code (see below); the AP is unchanged.

# 3. Only after wpaState=3, bring up the BSD data path manually.
./tools/rtl8192ee-status setdata 2
sudo ipconfig set en5 NONE
sudo ipconfig set en5 DHCP
ifconfig en5
ping -c 3 10.26.74.14           # use the DHCP router shown by ifconfig
```

`connect-wpa2` intentionally forces `dataMode=0` and leaves the BSD link
down even if a previous session had `dataMode=2`; this prevents unprotected
frames from leaking during the handshake and keeps the tested order
`connect-wpa2 -> wpaState=3 -> setdata 2 -> DHCP`.

### WPA state and status codes

`wpaState`: 0 Idle, 1 WaitMsg1, 2 WaitMsg3, 3 Done, 4 Failed.

`wpaStatus` diagnostics:

| code | meaning |
|------|---------|
| 0x01 | PMK derivation failed |
| 0x02 | RSN IE build failed |
| 0x03 | AP RSN IE has no usable PSK/CCMP |
| 0x04 | AP group cipher is not CCMP (TKIP unsupported) |
| 0x05 | selected BSS disappeared from the cache |
| 0x10 | AP reported an EAPOL error |
| 0x11 | no PMK when message 1 arrived |
| 0x12 | SNonce RNG failure |
| 0x13 | PTK derivation failure |
| 0x14 | message 2 TX failure |
| 0x20 | message 3 key data too long |
| 0x21 | message 3 MIC verification failed |
| 0x22 | GTK AES unwrap failed |
| 0x23 | message 4 TX failure |
| 0x30 | 4-way handshake timed out |
| 0x31/0x32 | authentication timeout/rejected |
| 0x33/0x34 | association timeout/rejected |

`eapolRx`/`eapolTx` count received/sent EAPOL-Key frames; both should be at
least 2 on success (message 1/3 in, message 2/4 out).

### Fallback

If WPA2 bring-up fails, restore the hotspot to None/Open, run
`./tools/rtl8192ee-status reinit`, then the proven path:

```sh
./tools/rtl8192ee-status scan
./tools/rtl8192ee-status connect AndroidAP_3482
./tools/rtl8192ee-status setdata 2
sudo ipconfig set en5 NONE && sudo ipconfig set en5 DHCP
ping -c 3 10.26.74.14
```

Known v0.11.1 limitations: no WPA3/SAE, TKIP, 802.1X/EAP, PMF/BIP, GTK
rotation cleanup of older group CAM entries, or reconnection after an AP
deauthenticates us. GTK rekey is handled for a single new key; a long soak
across a rotation may require a fresh `connect-wpa2`.

## v0.11.1 — EAPOL MIC length fix (2026-10-25)

The 4-way handshake reached message 2 on the AP but hostapd never emitted
message 3. The phone's driver log confirmed M2 RX for every retry; the
failure was in the frame, not delivery or the passphrase (the hidden input
was verified against the hotspot QR code without printing the secret).

`wpaHmacSha1()` writes a 20-byte digest. `sendEapolKey()` passed
`eapol + 81` directly as that output, so the final four HMAC bytes
overwrote the 16-bit Key Data Length (bytes 97–98) and the first two bytes
of the RSN IE (99–100) *after* the MIC had been computed. Hostapd therefore
saw a corrupted key-data length/RSN IE and dropped every message 2.

The digest now lands in a local 20-byte buffer and only its first 16 bytes
are copied into the EAPOL MIC field. This affects message 2/4, message 4/4,
and group message 2. Rebuild, stage, reboot, and load as above; success is
`wpaState=3`, `keysInstalled=1`, `eapolRx>=2`, `eapolTx>=2`, followed by
`setdata 2` and DHCP on `en5`.

## v0.11.5 live validation (2026-10-29)

**Result: WPA2-PSK/CCMP join, DHCP, ICMP and HTTP pass on the loaded 0.11.5
kext.** This is the Ethernet-mode reference path, not the native Wi-Fi
path; it stays in place until the native path passes the same tests.

- `kextstat` reports `com.hackintosh.RTL8192EE (0.11.5)` loaded from the
  AuxKC; `./tools/rtl8192ee-status` reports `fwLoaded=1 enabled=1
  chip=0x113b`, `connected=1 dataMode=3`.
- `conninfo`: `wpaState=3`, `keysInstalled=1`, `eapolRx=2 eapolTx=2`,
  `authStatus=0 assocStatus=0 aid=1`, BSSID `00:00:00:00:00:03`, channel 1.
- DHCP: `ipconfig getpacket en5` returned a lease for
  `10.193.111.194/24` (server `10.193.111.112`) for `00:00:00:00:00:01`.
- ICMP: `ping -c 3 10.193.111.112` -> 3/3, 5.4-18.7 ms.
- HTTP: `curl http://captive.apple.com/hotspot-detect.html` -> 200 in
  0.13 s through `en5`.
- Counters at that moment: `txData=36433 rxData=52614 txThrottled=3013`,
  `drops=40232` (mostly short control/ACK frames).

Still open: native IO80211 Wi-Fi enumeration, WPA3/SAE, 802.1X,
PMF, roaming, 802.11n rate adaptation/aggregation and the sustained soak
listed in the native-path plan. None of those are claimed by this
validation.
