#!/bin/bash
# Walk the native start() phases without rebooting, stopping at the first one
# that crashes the machine.
#
# The driver reads /var/tmp/rtl8192ee-stage at start() and stops after that
# phase; it also writes /var/tmp/rtl8192ee-native.log (truncated per load), so
# after a crash the last line of that file names the phase that faulted.
#
# Stage 1 is deliberately harmless (log only, no corecapture, no
# IO80211Controller::start). It also proves the trace file works before any
# risky phase runs; if the file is missing afterwards, the script stops.
#
# Usage: sudo tools/native-bisect.sh [first-stage]
# If the machine reboots during the run, do NOT rerun the script: read
#     cat /var/tmp/rtl8192ee-native.log
# and report its last lines.
set -u

STAGE_FILE=/var/tmp/rtl8192ee-stage
TRACE_FILE=/var/tmp/rtl8192ee-native.log
BUNDLE_ID=com.macslopper.RTL8192EEAirport
FORCE=0
if [ "${1:-}" = "--force" ]; then
    FORCE=1
    shift
fi
START="${1:-1}"

if [ "$(id -u)" != "0" ]; then
    echo "error: run as root (sudo $0 $*)" >&2
    exit 2
fi

# A trace that does not end in a clean stop or a full registration means the
# previous load crashed. Do not rerun blindly and crash the same way again.
if [ -r "$TRACE_FILE" ] && [ "$FORCE" = 0 ]; then
    last="$(tail -1 "$TRACE_FILE")"
    case "$last" in
        *"stage limit stops"*|*"start:9 registered"*)
            ;;
        *)
            echo "!! the last trace line does not look like a finished load:"
            echo "    $last"
            echo "!! a previous run probably crashed at that point."
            echo "!! Read the trace instead of rerunning:  cat $TRACE_FILE"
            echo "!! (to override anyway:  sudo $0 --force N)"
            exit 4
            ;;
    esac
fi

if [ ! -d /Library/KernelCollections ] ||
   ! kmutil inspect -A /Library/KernelCollections/AuxiliaryKernelExtensions.kc 2>/dev/null |
        grep -q "$BUNDLE_ID"; then
    echo "error: $BUNDLE_ID is not in the AuxKC; stage it and reboot first" >&2
    exit 2
fi

echo "== if the machine reboots during this run, read $TRACE_FILE afterwards =="

for n in $(seq "$START" 12); do
    printf '%s\n' "$n" > "$STAGE_FILE"
    chmod 0644 "$STAGE_FILE"
    echo
    echo "=== stage $n ==="
    kmutil unload -b "$BUNDLE_ID" >/dev/null 2>&1 || true
    kmutil load -z -v -b "$BUNDLE_ID" > "/var/tmp/rtl8192ee-load-$n.txt" 2>&1 || true
    grep -E "RTL8192EE|IO80211|error|failed|Error" \
        "/var/tmp/rtl8192ee-load-$n.txt" | tail -20 || true
    if kextstat 2>/dev/null | grep -q "$BUNDLE_ID"; then
        echo "=== stage $n: kext registered ==="
        if ioreg -r -c IO80211Controller -l 2>/dev/null | grep -q "IO80211"; then
            echo "=== stage $n: IO80211Controller is attached; full start reached ==="
            rm -f "$STAGE_FILE"
            echo "gate removed: next load is the full bring-up"
            ifconfig -l 2>/dev/null
            exit 0
        fi
        echo "=== stage $n: kext is loaded but start() did not attach a controller ==="
    else
        echo "=== stage $n: load returned without a registered kext (start() stopped cleanly) ==="
    fi
    if [ "$n" -eq 1 ]; then
        if [ ! -s "$TRACE_FILE" ]; then
            echo
            echo "!! the driver did not write $TRACE_FILE."
            echo "!! Stop here: without the trace a crash would leave no evidence."
            echo "!! Report this output; the next step is an NVRAM-based gate."
            exit 3
        fi
        echo "trace mechanism works; continuing"
    fi
    tail -4 "$TRACE_FILE" 2>/dev/null | sed 's/^/    /'
done

echo
echo "=== all stages loaded without attaching a controller ==="
echo "=== last trace ==="
tail -30 "$TRACE_FILE" 2>/dev/null | sed 's/^/    /'
rm -f "$STAGE_FILE"
exit 1
