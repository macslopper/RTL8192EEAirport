#!/bin/bash
# Set the rtlstage gate for the native RTL8192EEAirport kext.
#
# This machine does not keep a panic log: a faulty native load reboots with no
# panic report, and IOLog does not reach the unified log. The driver reads its
# gate from NVRAM, which the kernel sees through the device tree /options node:
#
#     sudo nvram rtlstage=N          (delete: sudo nvram -d rtlstage)
#
# No file, no VFS call, no reboot and no restaging: change the value, unload,
# load again. There is no "off": a missing value means stage 0, the load-only
# gate that cannot touch the hardware.
#
# Stage N stops after checkpoint N:
#
#   0   load/link only: init() returns false before IO80211Controller::init()
#   1   IO80211Controller::init() ok, then start() refuses at its entry
#   2   start() entry, log only
#   3   + corecapture pipes and fault reporter
#   4   + IO80211Controller::start()
#   5   + trace file opened (first VFS call), then stop
#   6   + PCI bring-up (pciInit)
#   7   + radio bring-up (hwBringUp)
#   8   + WCL command gate, before the skywalk attach
#   9   + skywalk interface attached (sky:1)
#  10   + IO80211 attachInterface (sky:2)
#  11   + BSD interface attached (sky:3)
#  12   + skywalk start (sky:5)
#  13   full bring-up
#
# From stage 5 on the driver rewrites its breadcrumbs to
#   /private/var/tmp/rtl8192ee-native.log
# at every checkpoint, so after a crash the last line names the checkpoint
# that faulted. Before stage 5 there is deliberately no file I/O at all.
#
# Usage: sudo tools/native-stage.sh N      # stop after checkpoint N (0..13)
#        sudo tools/native-stage.sh full   # same as 13
#        sudo tools/native-stage.sh safe   # delete the gate (stage 0)
#        tools/native-stage.sh status      # show gate and last trace lines
set -u

TRACE_FILE=/private/var/tmp/rtl8192ee-native.log
ATTEMPT_FILE=/private/var/tmp/rtl8192ee-attempt.txt
NVRAM_VAR=rtlstage

show_status() {
    local gate
    # "nvram name" prints "name<TAB>value".
    gate="$(nvram "$NVRAM_VAR" 2>/dev/null |
            sed -n "s/^$NVRAM_VAR[[:space:]]*//p" | tr -d '[:space:]')"
    if [ -n "$gate" ]; then
        echo "gate: $gate (nvram $NVRAM_VAR)"
    else
        echo "gate: 0 safe default (no nvram $NVRAM_VAR)"
    fi
    if ioreg -p IODeviceTree -n options -r 2>/dev/null | grep -q "\"$NVRAM_VAR\""; then
        echo "device tree: $NVRAM_VAR visible to the kernel"
    else
        echo "device tree: $NVRAM_VAR NOT visible (the driver will see stage 0)"
    fi
    if [ -r "$ATTEMPT_FILE" ]; then
        echo "last load attempt:"
        sed 's/^/    /' "$ATTEMPT_FILE"
    else
        echo "last load attempt: (none at $ATTEMPT_FILE)"
    fi
    if [ -r "$TRACE_FILE" ]; then
        echo "last trace:"
        tail -15 "$TRACE_FILE" | sed 's/^/    /'
    else
        echo "last trace: (none at $TRACE_FILE)"
    fi
}

write_gate() {
    nvram "$NVRAM_VAR=$1" || exit 1
    echo "gate: $1 (nvram $NVRAM_VAR)"
    if ! ioreg -p IODeviceTree -n options -r 2>/dev/null | grep -q "\"$NVRAM_VAR\""; then
        echo "warning: the device tree does not show $NVRAM_VAR yet;" >&2
        echo "         the driver reads /options, so it may still see stage 0." >&2
    fi
    echo "No reboot needed: unload and load again, e.g."
    echo "    sudo kmutil unload -b com.macslopper.RTL8192EEAirport"
    echo "    sudo ./install_native.sh load"
}

arg="${1:-status}"

if [ "$arg" = "status" ]; then
    show_status
    exit 0
fi

if [ "$(id -u)" != "0" ]; then
    echo "error: run as root (sudo $0 $*)" >&2
    exit 2
fi

case "$arg" in
    safe|off)
        nvram -d "$NVRAM_VAR" 2>/dev/null || true
        echo "gate: 0 safe default (deleted nvram $NVRAM_VAR)"
        echo "The next load stops before IO80211Controller::init()."
        exit 0
        ;;
    full)
        write_gate 13
        exit 0
        ;;
    *[!0-9]*)
        echo "usage: sudo $0 N|full|safe   (N = 0..13)" >&2
        exit 2
        ;;
esac

if [ "$arg" -lt 0 ] || [ "$arg" -gt 13 ]; then
    echo "error: N must be 0..13 (13 is full bring-up, 0 is load-only)" >&2
    exit 2
fi

write_gate "$arg"
