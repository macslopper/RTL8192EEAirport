#!/bin/bash
# Build the native RTL8192EEAirport kext at one bisect stage.
#
# The stage is compiled in (-DRTL_NATIVE_STAGE=N). There is no runtime gate:
# NVRAM and boot-args on this machine belong to OpenCore, and a gate that
# silently disappeared mid-run already cost one misread crash. A stage change
# is therefore a rebuild, a restage and a reboot.
#
# Stage N stops the driver after checkpoint N (13 is the full bring-up):
#
#   0   load/link only: init() returns false before IO80211Controller::init()
#   1   IO80211Controller::init() ok, then start() refuses at its entry
#   2   start:1 entry; opens the trace file (first VFS call), then stop
#   3   + corecapture pipes and fault reporter
#   4   + IO80211Controller::start()
#   5   + start:4 checkpoint, then stop
#   6   + PCI bring-up (pciInit)
#   7   + radio bring-up (hwBringUp)
#   8   + WCL command gate, before the skywalk attach
#   9   + skywalk interface attached (sky:1)
#  10   + IO80211 attachInterface (sky:2)
#  11   + BSD interface attached (sky:3)
#  12   + skywalk start (sky:5)
#  13   full bring-up
#
# From stage 2 on the driver rewrites its breadcrumbs to
#   /private/var/tmp/rtl8192ee-native.log
# at every checkpoint, so after a crash the last line names the checkpoint
# that faulted. Stages 0 and 1 write no trace: nothing before start() touches
# the VFS.
#
# Usage: tools/native-stage.sh N       # build stage N (0..13)
#        tools/native-stage.sh full    # same as 13
#        tools/native-stage.sh status  # built stage, last attempt, last trace
#
# Then, as root:
#   sudo ./install_native.sh stage    # stages into the AuxKC (exit 28 = reboot)
#   reboot
#   sudo ./install_native.sh load
set -u
cd "$(dirname "$0")/.." || exit 1

TRACE_FILE=/private/var/tmp/rtl8192ee-native.log
ATTEMPT_FILE=/private/var/tmp/rtl8192ee-attempt.txt
KEXT=build-native/RTL8192EEAirport.kext

built_stage() {
    /usr/libexec/PlistBuddy -c 'Print :RTLNativeStage' \
        "$KEXT/Contents/Info.plist" 2>/dev/null || echo "none"
}

show_status() {
    echo "built stage: $(built_stage)  ($KEXT)"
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

case "${1:-status}" in
    status)
        show_status
        exit 0
        ;;
    full) STAGE=13 ;;
    safe) STAGE=0 ;;
    *)    STAGE="$1" ;;
esac

case "$STAGE" in
    ''|*[!0-9]*)
        echo "error: '$STAGE' is not a stage 0..13" >&2
        exit 2
        ;;
esac

./build-native.sh --stage "$STAGE" || exit 1

cat <<EOF

==> stage $STAGE built. To test it, as root:
    sudo ./install_native.sh stage     # exit 28 means "reboot to use it"
    reboot
    sudo ./install_native.sh load
EOF
