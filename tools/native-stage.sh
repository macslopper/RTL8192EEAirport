#!/bin/bash
# Set the rtlstage gate for the native RTL8192EEAirport kext.
#
# This machine does not keep a panic log: a faulty native load reboots with no
# panic report, and IOLog does not reach the unified log. The driver therefore
# reads its gate from a file on the data volume, which survives the crash and
# can be changed without a reboot or a restaging:
#
#   /private/var/tmp/rtl8192ee-stage   one integer, read at every init()/start()
#
# Stage N stops after checkpoint N. There is no "off": a missing gate file
# means stage 0, the load-only gate that cannot touch the hardware. A gate
# file lost with /var/tmp can therefore never turn a stray load into a crash.
#
#   0   load/link only: init() returns false before IO80211Controller::init()
#   1   IO80211Controller::init() ok, then stop before probe()/start()
#   2   start() entry, log only
#   3   + corecapture pipes and fault reporter
#   4   + IO80211Controller::start()
#   5   + PCI bring-up (pciInit)
#   6   + radio bring-up (hwBringUp)
#   7   + WCL command gate, before the skywalk attach
#   8   + skywalk interface attached (sky:1)
#   9   + IO80211 attachInterface (sky:2)
#  10   + BSD interface attached (sky:3)
#  11   + skywalk start (sky:5)
#  12   full bring-up
#
# The driver also rewrites its breadcrumbs to
#   /private/var/tmp/rtl8192ee-native.log
# at every load, so after a crash the last line names the checkpoint that
# faulted. A missing trace after a load means the driver never ran at all.
#
# Usage: sudo tools/native-stage.sh N      # stop after checkpoint N (0..12)
#        sudo tools/native-stage.sh full   # same as 12
#        sudo tools/native-stage.sh safe   # remove the file (stage 0)
#        tools/native-stage.sh status      # show gate and last trace lines
set -u

STAGE_FILE=/private/var/tmp/rtl8192ee-stage
TRACE_FILE=/private/var/tmp/rtl8192ee-native.log
ATTEMPT_FILE=/private/var/tmp/rtl8192ee-attempt.txt

show_status() {
    if [ -r "$STAGE_FILE" ]; then
        echo "gate: $(tr -d '[:space:]' < "$STAGE_FILE") ($STAGE_FILE)"
    else
        echo "gate: 0 safe default (no $STAGE_FILE)"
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
    printf '%s\n' "$1" > "$STAGE_FILE"
    chmod 0644 "$STAGE_FILE"
    echo "gate: $1 ($STAGE_FILE)"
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
        rm -f "$STAGE_FILE"
        echo "gate: 0 safe default (removed $STAGE_FILE)"
        echo "The next load stops before IO80211Controller::init()."
        exit 0
        ;;
    full)
        write_gate 12
        exit 0
        ;;
    *[!0-9]*)
        echo "usage: sudo $0 N|full|safe   (N = 0..12)" >&2
        exit 2
        ;;
esac

if [ "$arg" -lt 0 ] || [ "$arg" -gt 12 ]; then
    echo "error: N must be 0..12 (12 is full bring-up, 0 is load-only)" >&2
    exit 2
fi

write_gate "$arg"
