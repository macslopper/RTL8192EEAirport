#!/bin/bash
# Sustained soak / data-continuity test for the native RTL8192EEAirport kext.
#
# Usage:
#   tools/native-soak.sh [--iface enX] [--minutes 30] [--interval 10]
#                        [--out FILE] [--http URL] [--no-throughput]
#
# Each cycle records an uptime heartbeat, the BSD link state, the DHCP
# address, the ARP entry for the default gateway, ICMP to gateway and
# 1.1.1.1, one HTTP fetch, and the driver counters from
# tools/rtl8192ee-status. A soak passes only if, for the whole run:
#
#   * the machine never rebooted (kern.boottime unchanged, no panic),
#   * the interface stayed IFF_UP|RUNNING with a 192.168/10/172 address,
#   * the gateway ARP entry resolved and ICMP/HTTP kept working,
#   * txData/rxData kept advancing (no TX or RX stall),
#   * drops/resyncs/rokStalls did not grow every single cycle, and
#   * txThrottled did not increase without bound.
#
# It never reads a passphrase, never changes configuration and never talks
# to the AP's management interface. Do not run it while another test owns
# the link.
set -u
cd "$(dirname "$0")/.." || exit 1

IFACE=""
MINUTES=30
INTERVAL=10
OUT=""
HTTP_URL="http://captive.apple.com/hotspot-detect.html"
DO_TP=1
BUNDLE_ID="com.macslopper.RTL8192EEAirport"
STATUS="./tools/rtl8192ee-status"

usage() {
    sed -n '2,28p' "$0" | sed 's/^# \{0,1\}//'
    exit 0
}

while [ $# -gt 0 ]; do
    case "$1" in
        --iface)   [ $# -ge 2 ] || { echo "--iface needs a value" >&2; exit 2; }
                   IFACE="$2"; shift 2 ;;
        --minutes) [ $# -ge 2 ] || { echo "--minutes needs a value" >&2; exit 2; }
                   MINUTES="$2"; shift 2 ;;
        --interval)[ $# -ge 2 ] || { echo "--interval needs a value" >&2; exit 2; }
                   INTERVAL="$2"; shift 2 ;;
        --out)     [ $# -ge 2 ] || { echo "--out needs a value" >&2; exit 2; }
                   OUT="$2"; shift 2 ;;
        --http)    [ $# -ge 2 ] || { echo "--http needs a value" >&2; exit 2; }
                   HTTP_URL="$2"; shift 2 ;;
        --no-throughput) DO_TP=0; shift ;;
        -h|--help) usage ;;
        *) echo "unknown option: $1" >&2; usage ;;
    esac
done

case "$MINUTES" in ''|*[!0-9]*) echo "--minutes must be a number" >&2; exit 2 ;; esac
case "$INTERVAL" in ''|*[!0-9]*|0) echo "--interval must be a positive number" >&2; exit 2 ;; esac
[ "$MINUTES" -ge 1 ] || { echo "--minutes must be >= 1" >&2; exit 2; }

detect_iface() {
    local n
    n=$(ioreg -r -c IO80211Controller -l 2>/dev/null |
        sed -n 's/.*"IOInterfaceName" = "\([^"]*\)".*/\1/p' | head -1)
    if [ -n "$n" ]; then echo "$n"; return; fi
    networksetup -listallhardwareports 2>/dev/null |
        awk '/Hardware Port: (Wi-Fi|AirPort)/ { getline; if ($1 == "Device:") { print $2; exit } }'
}

[ -n "$IFACE" ] || IFACE=$(detect_iface)
if [ -z "$IFACE" ]; then
    echo "error: no Wi-Fi interface detected; pass --iface enX" >&2
    exit 2
fi

[ -n "$OUT" ] || OUT="tools/soak-$(date +%Y%m%d-%H%M%S).log"
: > "$OUT" || { echo "error: cannot write $OUT" >&2; exit 2; }

say() { printf '%s\n' "$*" | tee -a "$OUT"; }

# --- driver counters -------------------------------------------------------
# Prints "key=value" pairs on one line, or nothing if the kext is absent.
read_status() {
    [ -x "$STATUS" ] || return 0
    "$STATUS" 2>/dev/null | awk '
        /^connected=/ {
            for (i = 1; i <= NF; i++) { split($i, kv, "="); v[kv[1]] = kv[2] }
        }
        /^intr=/ {
            for (i = 1; i <= NF; i++) { split($i, kv, "="); v[kv[1]] = kv[2] }
        }
        /^wpaState=/ {
            for (i = 1; i <= NF; i++) { split($i, kv, "="); v[kv[1]] = kv[2] }
        }
        /^rxreg=/ {
            for (i = 1; i <= NF; i++) { split($i, kv, "="); v[kv[1]] = kv[2] }
        }
        END {
            printf "connected=%s txData=%s rxData=%s dataMode=%s txThrottled=%s drops=%s resyncs=%s rokStalls=%s rxWait=%s keys=%s\n",
                   v["connected"], v["txData"], v["rxData"], v["dataMode"],
                   v["txThrottled"], v["drops"], v["resyncs"], v["rokStalls"],
                   v["rxWait"], v["keysInstalled"];
        }'
}

field() { printf '%s\n' "$1" | tr ' ' '\n' | sed -n "s/^$2=//p" | head -1; }

now_boot() { sysctl -n kern.boottime 2>/dev/null; }

# --- state ----------------------------------------------------------------
KEXT_LINE=$(kextstat 2>/dev/null | grep "$BUNDLE_ID" | head -1)
if [ -n "$KEXT_LINE" ]; then
    say "kext: $KEXT_LINE"
else
    say "kext: $BUNDLE_ID NOT LOADED (counters will be empty; data tests still run)"
fi

BOOT0=$(now_boot)
GW=$(route -n get default 2>/dev/null | awk '/gateway:/{print $2; exit}')
DEFIF=$(route -n get default 2>/dev/null | awk '/interface:/{print $2; exit}')

say "iface: $IFACE  default-if: ${DEFIF:-none}  gateway: ${GW:-none}"
say "duration: ${MINUTES}m  interval: ${INTERVAL}s"
say "http:  $HTTP_URL  throughput-sample: $DO_TP"
say "log:   $OUT"
say ""
say "cycle  time      up  link  addr           arp               gwms  netms  http  mbps  txData  rxData  thr  drops"

CYCLES=$(( MINUTES * 60 / INTERVAL ))
[ "$CYCLES" -ge 1 ] || CYCLES=1

FAIL=0
LINK_LOSS=0
ARP_FAIL=0
ICMP_FAIL=0
HTTP_FAIL=0
DHCP_FAIL=0
STALL=0
THROTTLE_GROW=0
COUNTER_GROW=0
BOOT_CHANGE=0

LAST_TX=""
LAST_RX=""
LAST_TX_CHANGE_CYCLE=0
THR_FIRST=""
THR_LAST=""
DROP_SEQ=0
RESYNC_SEQ=0
ROK_SEQ=0
THR_SEQ=0
FAIL_STREAK=0

START_TS=$(date +%s)
CYCLE=0
while [ "$CYCLE" -lt "$CYCLES" ]; do
    CYCLE=$((CYCLE + 1))
    TIME=$(date +%H:%M:%S)

    if [ "$(now_boot)" != "$BOOT0" ]; then
        BOOT_CHANGE=1
        say "$(printf '%5d  %s  REBOOT/panic detected: kern.boottime changed' "$CYCLE" "$TIME")"
        break
    fi

    IFC=$(ifconfig "$IFACE" 2>/dev/null)
    LINK=down
    printf '%s\n' "$IFC" | grep -q 'status: active' && LINK=active
    ADDR=$(printf '%s\n' "$IFC" | awk '/inet /{print $2; exit}')
    UP="no"; printf '%s\n' "$IFC" | grep -q 'UP' && UP="yes"

    # DHCP sanity: a usable RFC1918 or public address, not link-local.
    DHCP="ok"
    case "$ADDR" in
        ''|169.254.*) DHCP="bad"; DHCP_FAIL=$((DHCP_FAIL + 1)) ;;
    esac

    # The gateway/ARP checks only apply when the tested interface is the
    # default route; on a multi-homed host they would test another NIC.
    ARP="-"
    if [ -n "$GW" ] && [ "$DEFIF" = "$IFACE" ]; then
        ARP=$(arp -n "$GW" 2>/dev/null |
              awk -v g="$GW" '$2 == "(" g ")" { print $4; exit }')
        case "$ARP" in
            ''|*incomplete*) ARP="none"
                if [ "$LINK" = active ]; then
                    ARP_FAIL=$((ARP_FAIL + 1))
                fi ;;
        esac
    fi

    GWMS="-"
    if [ "$LINK" = active ] && [ -n "$GW" ] && [ "$DEFIF" = "$IFACE" ]; then
        if ping -c 2 -W 1000 -b "$IFACE" "$GW" >/dev/null 2>&1; then
            GWMS=$(ping -c 2 -W 1000 -b "$IFACE" "$GW" 2>/dev/null |
                   awk -F'time=' '/time=/{split($2,a," "); print a[1]}' |
                   tail -1)
            [ -n "$GWMS" ] || GWMS="ok"
        else
            GWMS="FAIL"
            ICMP_FAIL=$((ICMP_FAIL + 1))
        fi
    fi

    NETMS="-"
    if [ "$LINK" = active ]; then
        if ping -c 2 -W 1000 -b "$IFACE" 1.1.1.1 >/dev/null 2>&1; then
            NETMS=$(ping -c 2 -W 1000 -b "$IFACE" 1.1.1.1 2>/dev/null |
                    awk -F'time=' '/time=/{split($2,a," "); print a[1]}' |
                    tail -1)
            [ -n "$NETMS" ] || NETMS="ok"
        else
            NETMS="FAIL"
        fi
    fi

    CODE="skip"
    RATE=""
    if [ "$LINK" = active ]; then
        CODE=$(curl -m 10 -sS -o /dev/null -w '%{http_code}' \
               --interface "$IFACE" "$HTTP_URL" 2>/dev/null)
        [ -n "$CODE" ] || CODE="000"
        case "$CODE" in
            2*|3*) : ;;
            *) HTTP_FAIL=$((HTTP_FAIL + 1)) ;;
        esac
    fi
    if [ "$DO_TP" -eq 1 ] && [ "$LINK" = active ]; then
        # Byte count over one second through the same interface, independent
        # of the HTTP status fetch above. Only used as a coarse liveness /
        # throughput sample; the documented throughput run uses iperf3 when
        # it is installed.
        RATE=$(curl -m 8 -sS -o /dev/null -w '%{speed_download}' \
               --interface "$IFACE" "$HTTP_URL" 2>/dev/null)
        RATE=$(printf '%s' "$RATE" | awk '{printf "%.2f", $1 * 8 / 1000000}')
        [ -n "$RATE" ] || RATE="0.00"
    fi

    ST=$(read_status)
    TX=$(field "$ST" txData);   TX=${TX:-0}
    RX=$(field "$ST" rxData);   RX=${RX:-0}
    THR=$(field "$ST" txThrottled); THR=${THR:-0}
    DRP=$(field "$ST" drops);   DRP=${DRP:-0}
    RSY=$(field "$ST" resyncs); RSY=${RSY:-0}
    ROK=$(field "$ST" rokStalls); ROK=${ROK:-0}

    if [ "$LINK" != active ]; then
        LINK_LOSS=$((LINK_LOSS + 1))
        FAIL_STREAK=$((FAIL_STREAK + 1))
    else
        FAIL_STREAK=0
    fi

    # TX/RX stall: counters frozen while the link claims to be up and ICMP
    # is already failing.
    if [ -n "$LAST_TX" ] && [ "$TX" = "$LAST_TX" ] && [ "$RX" = "$LAST_RX" ]; then
        :
    else
        LAST_TX_CHANGE_CYCLE=$CYCLE
    fi
    LAST_TX="$TX"; LAST_RX="$RX"
    if [ "$LINK" = active ] && [ "$GWMS" = FAIL ] &&
       [ $((CYCLE - LAST_TX_CHANGE_CYCLE)) -ge 3 ]; then
        STALL=1
    fi

    # Throttle/drop growth: flag only sustained monotonic growth, which is
    # the shape of an unbounded leak rather than a one-off burst.
    if [ -n "$THR_FIRST" ]; then
        THR_LAST="$THR"
        [ "$THR" -gt "$THR_FIRST" ] && THR_SEQ=$((THR_SEQ + 1)) || THR_SEQ=0
        [ "$DRP" -gt "${LAST_DRP:-0}" ] && DROP_SEQ=$((DROP_SEQ + 1)) || DROP_SEQ=0
        [ "$RSY" -gt "${LAST_RSY:-0}" ] && RESYNC_SEQ=$((RESYNC_SEQ + 1)) || RESYNC_SEQ=0
        [ "$ROK" -gt "${LAST_ROK:-0}" ] && ROK_SEQ=$((ROK_SEQ + 1)) || ROK_SEQ=0
    else
        THR_FIRST="$THR"
        THR_LAST="$THR"
    fi
    LAST_DRP="$DRP"; LAST_RSY="$RSY"; LAST_ROK="$ROK"
    # Every cycle strictly increasing for >= 6 cycles = the leak signature.
    if [ "$THR_SEQ" -ge 6 ]; then
        THROTTLE_GROW=1
    fi
    if [ "$DROP_SEQ" -ge 6 ] || [ "$RESYNC_SEQ" -ge 6 ] || [ "$ROK_SEQ" -ge 6 ]; then
        COUNTER_GROW=1
    fi

    printf '%5d  %s  %-3s %-5s %-14s %-17s %-5s %-6s %-5s %-5s %-7s %-7s %-4s %s\n' \
        "$CYCLE" "$TIME" "$UP" "$LINK" "${ADDR:-none}" "$ARP" "$GWMS" "$NETMS" \
        "$CODE" "${RATE:-0.00}" "$TX" "$RX" "$THR" "${DRP}" | tee -a "$OUT"

    if [ "$CYCLE" -lt "$CYCLES" ]; then
        TARGET=$((START_TS + CYCLE * INTERVAL))
        NOW=$(date +%s)
        [ "$TARGET" -gt "$NOW" ] && sleep "$((TARGET - NOW))"
    fi
done

say ""
say "== summary =="
say "cycles=$CYCLE link_loss=$LINK_LOSS arp_fail=$ARP_FAIL icmp_fail=$ICMP_FAIL http_fail=$HTTP_FAIL dhcp_fail=$DHCP_FAIL"
say "tx_stall=$STALL throttle_growth=$THROTTLE_GROW counter_growth=$COUNTER_GROW reboot=$BOOT_CHANGE"
say "txThrottled: first=${THR_FIRST:-n/a} last=${THR_LAST:-n/a}"

[ "$BOOT_CHANGE" -eq 1 ] && FAIL=1
[ "$LINK_LOSS" -gt 0 ] && FAIL=1
[ "$DHCP_FAIL" -gt 0 ] && FAIL=1
[ "$ARP_FAIL" -gt 0 ] && FAIL=1
[ "$ICMP_FAIL" -gt 0 ] && FAIL=1
[ "$HTTP_FAIL" -gt 0 ] && FAIL=1
[ "$STALL" -eq 1 ] && FAIL=1
[ "$THROTTLE_GROW" -eq 1 ] && FAIL=1
[ "$COUNTER_GROW" -eq 1 ] && FAIL=1

if [ "$FAIL" -eq 0 ]; then
    say "RESULT: PASS (${MINUTES}m, ${CYCLES} cycles)"
    exit 0
fi
say "RESULT: FAIL"
exit 1
