#!/bin/bash
# Read-only validation snapshot for the native RTL8192EEAirport kext.
#
# Usage:
#   tools/native-validate.sh [--iface enX] [--data]
#                            [--ping HOST] [--http URL]
#
# Without --data it only reads state (kextstat, ioreg, networksetup,
# ifconfig, system logs) and never changes configuration. --data adds a
# gateway/ICMP/HTTP test on the detected interface. No passphrase is read or
# printed; airportd owns saved networks.
set -u
cd "$(dirname "$0")/.." || exit 1

IFACE=""
DO_DATA=0
PING_HOST="1.1.1.1"
HTTP_URL="http://captive.apple.com/hotspot-detect.html"
BUNDLE_ID="com.macslopper.RTL8192EEAirport"

usage() {
    sed -n '2,12p' "$0" | sed 's/^# \{0,1\}//'
    exit 0
}

while [ $# -gt 0 ]; do
    case "$1" in
        --iface) [ $# -ge 2 ] || { echo "--iface needs a value" >&2; exit 2; }
                 IFACE="$2"; shift 2 ;;
        --data)  DO_DATA=1; shift ;;
        --ping)  [ $# -ge 2 ] || { echo "--ping needs a value" >&2; exit 2; }
                 PING_HOST="$2"; shift 2 ;;
        --http)  [ $# -ge 2 ] || { echo "--http needs a value" >&2; exit 2; }
                 HTTP_URL="$2"; shift 2 ;;
        -h|--help) usage ;;
        *) echo "unknown option: $1" >&2; usage ;;
    esac
done

PASS=0; FAIL=0; UNKNOWN=0
say() { printf '%-52s %s\n' "$1" "$2"; }
ok()   { PASS=$((PASS + 1)); say "$1" "PASS"; }
no()   { FAIL=$((FAIL + 1)); say "$1" "FAIL"; }
unk()  { UNKNOWN=$((UNKNOWN + 1)); say "$1" "UNKNOWN"; }

section() { echo; echo "== $* =="; }

detect_iface() {
    local n
    n=$(ioreg -r -c IO80211Controller -l 2>/dev/null |
        sed -n 's/.*"IOInterfaceName" = "\([^"]*\)".*/\1/p' | head -1)
    if [ -n "$n" ]; then echo "$n"; return; fi
    networksetup -listallhardwareports 2>/dev/null |
        awk '/Hardware Port: (Wi-Fi|AirPort)/ { getline; if ($1 == "Device:") { print $2; exit } }'
}

section "driver"
KEXT_LINE=$(kextstat 2>/dev/null | grep "$BUNDLE_ID" | head -1)
if [ -n "$KEXT_LINE" ]; then
    ok "native personality loaded"
    echo "    $KEXT_LINE"
else
    no "native personality loaded"
    echo "    (kextstat has no $BUNDLE_ID; is the Ethernet kext still claiming it?)"
fi
ETH_LINE=$(kextstat 2>/dev/null | grep "com.hackintosh.RTL8192EE " | head -1)
[ -n "$ETH_LINE" ] && echo "    note: Ethernet personality also loaded: $ETH_LINE"

section "interface"
[ -n "$IFACE" ] || IFACE=$(detect_iface)
if [ -n "$IFACE" ]; then
    ok "Wi-Fi BSD interface detected ($IFACE)"
else
    no "Wi-Fi BSD interface detected"
fi

if [ -n "$IFACE" ]; then
    echo "    --- ifconfig $IFACE ---"
    ifconfig "$IFACE" 2>/dev/null | sed 's/^/    /'
    if ifconfig "$IFACE" 2>/dev/null | grep -q 'status: active'; then
        ok "link status active"
    else
        no "link status active"
    fi
    if ifconfig "$IFACE" 2>/dev/null | grep -q 'inet '; then
        ok "IPv4 address present (DHCP)"
        IPV4=$(ifconfig "$IFACE" | awk '/inet /{print $2; exit}')
    else
        no "IPv4 address present (DHCP)"
        IPV4=""
    fi
    echo "    --- networksetup ---"
    networksetup -getairportnetwork "$IFACE" 2>&1 | sed 's/^/    /'
    networksetup -getinfo "$IFACE" 2>&1 | sed 's/^/    /'
else
    IPV4=""
fi

section "IO80211 state"
ioreg -r -c IO80211Controller -l 2>/dev/null |
    grep -E 'IOClass|IOInterfaceName|IOInterfaceSubType|IONetworkRootType|IOMACAddress|IO80211' |
    sed 's/^/    /' | head -40

section "kernel log (last 10m)"
KLOG=$(mktemp "${TMPDIR:-/private/tmp}/rtl8192ee-log.XXXXXX")
log show --last 10m --style compact \
    --predicate 'process == "kernel"' 2>/dev/null |
    grep -E 'RTL8192EEAirport|RTL8192EE:' > "$KLOG" || true
if [ -s "$KLOG" ]; then
    for m in "nativeAttachSkywalk" "WCL driver available=1" "WCL scan done" \
             "WCL join '" "WPA2 handshake complete" "WCL join complete" \
             "power state on"; do
        if grep -qE "$m" "$KLOG"; then
            ok "kernel log: $m"
        else
            unk "kernel log: $m"
        fi
    done
    for e in "join failed" "handshake failed" "response timeout" \
             "prepareBSDInterface failed" "attachInterface failed" \
             "skywalk start failed"; do
        if grep -qiE "$e" "$KLOG"; then
            no "kernel error: $e"
        fi
    done
    echo "    --- last 20 driver lines ---"
    tail -20 "$KLOG" | sed 's/^/    /'
else
    unk "kernel log lines for RTL8192EEAirport (log show may need permission)"
fi

section "airportd log (last 10m)"
ALOG=$(mktemp "${TMPDIR:-/private/tmp}/airportd-log.XXXXXX")
log show --last 10m --style compact \
    --predicate 'process == "airportd"' 2>/dev/null > "$ALOG" || true
if [ -s "$ALOG" ]; then
    if [ -n "$IFACE" ]; then
        APAT="$IFACE|RTL8192EE|join|scan|link"
    else
        APAT="RTL8192EE|join|scan|link"
    fi
    grep -iE "$APAT" "$ALOG" | tail -20 | sed 's/^/    /'
else
    echo "    (no airportd lines; log show may need permission)"
fi

section "status tool"
if [ -x tools/rtl8192ee-status ]; then
    tools/rtl8192ee-status 2>&1 | sed 's/^/    /' | head -30
else
    echo "    (tools/rtl8192ee-status not built)"
fi

if [ "$DO_DATA" -eq 1 ]; then
    section "data test"
    if [ -z "$IFACE" ]; then
        no "data test skipped (no interface)"
    else
        GW=$(route -n get default 2>/dev/null | awk '/gateway:/{print $2; exit}')
        if [ -n "$GW" ]; then
            if ping -c 3 -W 1000 -b "$IFACE" "$GW" >/dev/null 2>&1; then
                ok "ICMP gateway ($GW)"
            else
                no "ICMP gateway ($GW)"
            fi
        else
            unk "default gateway (no default route)"
        fi
        if ping -c 3 -W 1000 -b "$IFACE" "$PING_HOST" >/dev/null 2>&1; then
            ok "ICMP $PING_HOST"
        else
            no "ICMP $PING_HOST"
        fi
        CODE=$(curl -m 10 -sS -o /dev/null -w '%{http_code}' \
            --interface "$IFACE" "$HTTP_URL" 2>/dev/null)
        if [ -n "$CODE" ] && [ "$CODE" != "000" ]; then
            ok "HTTP $HTTP_URL (status $CODE)"
        else
            no "HTTP $HTTP_URL"
        fi
    fi
fi

rm -f "$KLOG" "$ALOG" 2>/dev/null
section "summary"
echo "    PASS=$PASS FAIL=$FAIL UNKNOWN=$UNKNOWN"
echo
echo "Next: attach this output to the session. Do not run sweep/connect/setdata"
echo "while airportd owns the interface; those belong to the Ethernet lab path."
[ -n "${IPV4:-}" ] && echo "Interface IPv4: $IPV4"
