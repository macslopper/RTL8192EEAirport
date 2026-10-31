#!/bin/bash
# Set the rtlstage gate for the native RTL8192EEAirport kext.
#
# This machine does not keep a panic log: a faulty native load reboots with no
# panic report, and IOLog does not reach the unified log. The driver therefore
# reads its gate from a file on the data volume, which survives the crash and
# can be changed without a reboot or a restaging:
#
#   /var/tmp/rtl8192ee-stage        one integer, read at every start()
#
# Phases (start() stops after the numbered phase; 12 is the full bring-up):
#
#   1  init/probe log only          2  + corecapture pipes/reporter
#   3  + IO80211Controller::start() 4  + PCI bring-up (pciInit)
#   5  + radio bring-up (hwBringUp) 6  + WCL command gate
#   7  + skywalk interface attach   8  + IO80211 attachInterface
#   9  + BSD interface attach      10  + skywalk start
#  11  + link/beacon watchdog      12  full (same as no gate)
#
# The driver also appends its breadcrumbs to
#   /var/tmp/rtl8192ee-native.log
# truncated at the start of every load, so after a crash the last line names
# the phase that faulted.
#
# Usage: sudo tools/native-stage.sh N     # stop after phase N
#        sudo tools/native-stage.sh off   # remove the gate (full bring-up)
#        tools/native-stage.sh status     # show gate and last trace lines
set -u

STAGE_FILE=/var/tmp/rtl8192ee-stage
TRACE_FILE=/var/tmp/rtl8192ee-native.log

show_status() {
    if [ -r "$STAGE_FILE" ]; then
        echo "gate: $(tr -d '[:space:]' < "$STAGE_FILE") ($STAGE_FILE)"
    else
        echo "gate: full (no $STAGE_FILE)"
    fi
    if [ -r "$TRACE_FILE" ]; then
        echo "last trace:"
        tail -15 "$TRACE_FILE" | sed 's/^/    /'
    else
        echo "last trace: (none at $TRACE_FILE)"
    fi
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
    off)
        rm -f "$STAGE_FILE"
        echo "gate: full (removed $STAGE_FILE)"
        exit 0
        ;;
    *[!0-9]*)
        echo "usage: sudo $0 N|off   (N = 1..12)" >&2
        exit 2
        ;;
esac

if [ "$arg" -lt 1 ] || [ "$arg" -gt 12 ]; then
    echo "error: N must be 1..12 (12 is full bring-up)" >&2
    exit 2
fi

printf '%s\n' "$arg" > "$STAGE_FILE"
chmod 0644 "$STAGE_FILE"
echo "gate: $arg ($STAGE_FILE)"
echo "No reboot needed: unload and load again, e.g."
echo "    sudo kmutil unload -b com.macslopper.RTL8192EEAirport"
echo "    sudo ./install_native.sh load"
