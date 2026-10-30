#!/bin/bash
# Throughput measurement for the native RTL8192EEAirport kext.
#
# Usage:
#   tools/native-throughput.sh [--iface enX] [--mode auto|iperf3|curl|nq]
#                              [--seconds 10] [--runs 3]
#                              [--url URL] [--bytes N]
#                              [--iperf3-host HOST[:PORT]]
#                              [--baseline-mbps 6] [--out FILE]
#
# Modes:
#   iperf3  best evidence: needs a server on the LAN (--iperf3-host) and the
#           iperf3 client installed. Reports the median of --runs TCP runs.
#   curl    downloads --bytes from --url through --iface (an HTTP Range
#           request, so the server need not host a file of that size) and
#           converts curl's measured speed to Mbps. Works without extra
#           software but is WAN-limited unless --url points at a LAN host.
#   nq      macOS networkQuality bound to --iface; reports downlink capacity.
#   auto    iperf3 when a host and the client exist, else nq, else curl.
#
# The summary compares the median against --baseline-mbps (the fixed 6 Mbps
# single-frame baseline of the Ethernet path) and prints PASS/FAIL. A PASS
# only proves the number; whether it is above the air-rate baseline depends
# on the path, so record whether the server was on the LAN or across the WAN.
#
# Never reads a passphrase; only sends measurement traffic.
set -u
cd "$(dirname "$0")/.." || exit 1

IFACE=""
MODE="auto"
SECONDS_PER_RUN=10
RUNS=3
URL="https://speed.cloudflare.com/__down?bytes=25000000"
BYTES=25000000
IPERF3_HOST=""
BASELINE=6
OUT=""

usage() {
    sed -n '2,30p' "$0" | sed 's/^# \{0,1\}//'
    exit 0
}

while [ $# -gt 0 ]; do
    case "$1" in
        --iface)       [ $# -ge 2 ] || { echo "--iface needs a value" >&2; exit 2; }
                       IFACE="$2"; shift 2 ;;
        --mode)        [ $# -ge 2 ] || { echo "--mode needs a value" >&2; exit 2; }
                       MODE="$2"; shift 2 ;;
        --seconds)     [ $# -ge 2 ] || { echo "--seconds needs a value" >&2; exit 2; }
                       SECONDS_PER_RUN="$2"; shift 2 ;;
        --runs)        [ $# -ge 2 ] || { echo "--runs needs a value" >&2; exit 2; }
                       RUNS="$2"; shift 2 ;;
        --url)         [ $# -ge 2 ] || { echo "--url needs a value" >&2; exit 2; }
                       URL="$2"; shift 2 ;;
        --bytes)       [ $# -ge 2 ] || { echo "--bytes needs a value" >&2; exit 2; }
                       BYTES="$2"; shift 2 ;;
        --iperf3-host) [ $# -ge 2 ] || { echo "--iperf3-host needs a value" >&2; exit 2; }
                       IPERF3_HOST="$2"; shift 2 ;;
        --baseline-mbps)[ $# -ge 2 ] || { echo "--baseline-mbps needs a value" >&2; exit 2; }
                       BASELINE="$2"; shift 2 ;;
        --out)         [ $# -ge 2 ] || { echo "--out needs a value" >&2; exit 2; }
                       OUT="$2"; shift 2 ;;
        -h|--help) usage ;;
        *) echo "unknown option: $1" >&2; usage ;;
    esac
done

case "$SECONDS_PER_RUN" in ''|*[!0-9]*|0) echo "--seconds must be a positive number" >&2; exit 2 ;; esac
case "$RUNS" in ''|*[!0-9]*|0) echo "--runs must be a positive number" >&2; exit 2 ;; esac

detect_iface() {
    local n
    n=$(ioreg -r -c IO80211Controller -l 2>/dev/null |
        sed -n 's/.*"IOInterfaceName" = "\([^"]*\)".*/\1/p' | head -1)
    if [ -n "$n" ]; then echo "$n"; return; fi
    networksetup -listallhardwareports 2>/dev/null |
        awk '/Hardware Port: (Wi-Fi|AirPort)/ { getline; if ($1 == "Device:") { print $2; exit } }'
}

[ -n "$IFACE" ] || IFACE=$(detect_iface)
[ -n "$IFACE" ] || { echo "error: no Wi-Fi interface; pass --iface enX" >&2; exit 2; }

if [ "$MODE" = auto ]; then
    if [ -n "$IPERF3_HOST" ] && command -v iperf3 >/dev/null 2>&1; then
        MODE=iperf3
    elif command -v networkQuality >/dev/null 2>&1; then
        MODE=nq
    else
        MODE=curl
    fi
fi

[ -n "$OUT" ] || OUT="tools/throughput-$(date +%Y%m%d-%H%M%S).log"
: > "$OUT" || { echo "error: cannot write $OUT" >&2; exit 2; }
say() { printf '%s\n' "$*" | tee -a "$OUT"; }

median() {
    printf '%s\n' "$@" | sort -n | awk '
        { a[NR] = $1 }
        END {
            if (NR == 0) { print "0"; exit }
            if (NR % 2) print a[(NR + 1) / 2]
            else printf "%.2f\n", (a[NR / 2] + a[NR / 2 + 1]) / 2
        }'
}

link_up() {
    ifconfig "$IFACE" 2>/dev/null | grep -q 'status: active'
}

if ! link_up; then
    say "error: $IFACE is not active; join a network first" >&2
    exit 2
fi

say "iface=$IFACE mode=$MODE runs=$RUNS seconds/run=$SECONDS_PER_RUN baseline=${BASELINE}Mbps"
say "log=$OUT"

MBS=""

case "$MODE" in
    iperf3)
        command -v iperf3 >/dev/null 2>&1 || {
            say "error: iperf3 not installed (brew install iperf3)" >&2; exit 2; }
        [ -n "$IPERF3_HOST" ] || { say "error: --iperf3-host is required for iperf3" >&2; exit 2; }
        for r in $(seq 1 "$RUNS"); do
            # --bind-dev keeps the measurement on the Wi-Fi interface; older
            # clients lack it, so fall back to the default route.
            txt=$(iperf3 -c "$IPERF3_HOST" --bind-dev "$IFACE" \
                         -t "$SECONDS_PER_RUN" --connect-timeout 5000 2>/dev/null)
            [ -n "$txt" ] || txt=$(iperf3 -c "$IPERF3_HOST" \
                         -t "$SECONDS_PER_RUN" --connect-timeout 5000 2>/dev/null)
            mbps=$(printf '%s' "$txt" |
                   awk '/receiver/ { for (i = 1; i <= NF; i++)
                                      if ($i == "Mbits/sec") { print $(i - 1); exit } }')
            if [ -z "$mbps" ]; then
                say "run $r: iperf3 failed (host reachable? port 5201 open?)"
                continue
            fi
            say "run $r: ${mbps} Mbps (iperf3 receiver)"
            MBS="$MBS $mbps"
        done
        ;;
    curl)
        for r in $(seq 1 "$RUNS"); do
            raw=$(curl -m $((SECONDS_PER_RUN + 15)) -sS -o /dev/null \
                        -w '%{speed_download}' --interface "$IFACE" \
                        -r "0-$((BYTES - 1))" "$URL" 2>/dev/null)
            mbps=$(printf '%s' "${raw:-0}" | awk '{printf "%.2f", $1 * 8 / 1000000}')
            say "run $r: ${mbps} Mbps (curl, ${BYTES} bytes from $URL)"
            MBS="$MBS $mbps"
        done
        ;;
    nq)
        command -v networkQuality >/dev/null 2>&1 || {
            say "error: networkQuality not available; use --mode curl" >&2; exit 2; }
        for r in $(seq 1 "$RUNS"); do
            json=$(networkQuality -I "$IFACE" -c - 2>/dev/null)
            mbps=$(printf '%s' "$json" |
                   sed -n 's/.*"dl_throughput" *: *\([0-9]*\).*/\1/p' | head -1)
            if [ -z "$mbps" ]; then
                # Older builds only print the human summary.
                mbps=$(networkQuality -I "$IFACE" -v 2>/dev/null |
                       awk '/Downlink capacity/ { gsub(/[^0-9.]/,"",$4); print $4; exit }')
            fi
            mbps=$(printf '%s' "${mbps:-0}" | awk '{printf "%.2f", $1}')
            say "run $r: ${mbps} Mbps (networkQuality downlink)"
            MBS="$MBS $mbps"
        done
        ;;
    *)
        say "error: unknown mode $MODE" >&2
        exit 2
        ;;
esac

COUNT=$(printf '%s\n' $MBS | grep -c . || true)
if [ "$COUNT" -eq 0 ]; then
    say "RESULT: FAIL (no successful measurement)"
    exit 1
fi

MED=$(median $MBS)
say ""
say "median=${MED} Mbps  baseline=${BASELINE} Mbps  samples=${COUNT}/${RUNS}"
if awk -v m="$MED" -v b="$BASELINE" 'BEGIN { exit !(m > b) }'; then
    say "RESULT: PASS (median throughput above the ${BASELINE} Mbps baseline)"
    say "note: record whether the server was on the LAN or across the WAN;"
    say "      only a LAN server isolates the 802.11n path from WAN limits."
    exit 0
fi
say "RESULT: FAIL (median at or below the ${BASELINE} Mbps baseline)"
say "note: with a WAN server this can reflect the uplink, not the 802.11n link;"
say "      repeat with --mode iperf3 --iperf3-host <LAN host> before concluding."
exit 1
