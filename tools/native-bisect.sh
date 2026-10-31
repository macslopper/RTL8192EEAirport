#!/bin/bash
# Walk the native init()/start() checkpoints without rebooting, stopping at
# the first one that crashes the machine.
#
# The driver reads its gate from NVRAM (device tree /options, variable
# rtlstage) and stops after that checkpoint. From stage 5 on it also rewrites
# /private/var/tmp/rtl8192ee-native.log (truncated per load), so after a crash
# the last line of that file names the checkpoint that faulted.
#
# Stage 0 is deliberately harmless: the bundle links and loads, init() returns
# false before IO80211Controller::init(), and there is no file I/O at all.
#
# Usage: sudo tools/native-bisect.sh [first-stage]     (0..13, default 0)
# If the machine reboots during the run, do NOT rerun the script: read
#     cat /private/var/tmp/rtl8192ee-native.log
# and report its last lines.
set -u

TRACE_FILE=/private/var/tmp/rtl8192ee-native.log
LOAD_DIR=/private/var/tmp
NVRAM_VAR=rtlstage
BUNDLE_ID=com.macslopper.RTL8192EEAirport
FORCE=0
if [ "${1:-}" = "--force" ]; then
    FORCE=1
    shift
fi
START="${1:-0}"

if [ "$(id -u)" != "0" ]; then
    echo "error: run as root (sudo $0 $*)" >&2
    exit 2
fi

# A trace that does not end in a clean stop or a full registration means the
# previous load crashed. Do not rerun blindly and crash the same way again.
if [ -r "$TRACE_FILE" ] && [ "$FORCE" = 0 ]; then
    last="$(tail -1 "$TRACE_FILE")"
    case "$last" in
        *"stage limit stops"*|*"stops before probe"*|*"load-only"*|*"start:11 registered"*)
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

# Prove the gate is visible to the kernel before spending a run on it: a
# variable that never reaches /options makes every stage behave like stage 0.
nvram "$NVRAM_VAR=$START" || exit 1
if ! ioreg -p IODeviceTree -n options -r 2>/dev/null |
        grep -q "\"$NVRAM_VAR\""; then
    echo "error: $NVRAM_VAR is set in NVRAM but /options does not publish it." >&2
    echo "       The driver reads /options, so it would see stage 0 and the" >&2
    echo "       whole walk would test nothing. Aborting." >&2
    exit 5
fi

for n in $(seq "$START" 13); do
    nvram "$NVRAM_VAR=$n" || exit 1
    echo
    echo "=== stage $n (nvram $NVRAM_VAR=$n) ==="
    kmutil unload -b "$BUNDLE_ID" >/dev/null 2>&1 || true
    # Remove the previous stage's trace so "the driver wrote nothing" is
    # distinguishable from "the old file is still there".
    rm -f "$TRACE_FILE"
    kmutil load -z -v -b "$BUNDLE_ID" > "$LOAD_DIR/rtl8192ee-load-$n.txt" 2>&1 || true
    grep -E "RTL8192EE|IO80211|error|failed|Error" \
        "$LOAD_DIR/rtl8192ee-load-$n.txt" | tail -20 || true
    if kextstat 2>/dev/null | grep -q "$BUNDLE_ID"; then
        echo "=== stage $n: kext registered ==="
        if ioreg -r -c IO80211Controller -l 2>/dev/null | grep -q "IO80211"; then
            echo "=== stage $n: IO80211Controller is attached; full start reached ==="
            nvram "$NVRAM_VAR=13"
            echo "gate left at 13: the next load is the full bring-up"
            ifconfig -l 2>/dev/null
            exit 0
        fi
        echo "=== stage $n: kext is loaded but start() did not attach a controller ==="
    else
        echo "=== stage $n: load returned without a registered kext (start() stopped cleanly) ==="
    fi
    if [ "$n" -ge 5 ] && [ ! -s "$TRACE_FILE" ]; then
        echo
        echo "!! the driver did not write $TRACE_FILE at stage $n."
        echo "!! Stop here: without the trace a crash would leave no evidence."
        echo "!! The load itself is proven safe (the machine survived it), so"
        echo "!! the first file write is the suspect: report this output."
        exit 3
    fi
    [ -r "$TRACE_FILE" ] && tail -4 "$TRACE_FILE" | sed 's/^/    /'
done

echo
echo "=== all stages loaded without attaching a controller ==="
echo "=== last trace ==="
tail -30 "$TRACE_FILE" 2>/dev/null | sed 's/^/    /'
nvram "$NVRAM_VAR=0"
exit 1
