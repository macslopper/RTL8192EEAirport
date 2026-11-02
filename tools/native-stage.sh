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
#   2   start:1 entry (stage gate + IOLog breadcrumbs only), then stop
#   3   + corecapture pipes and fault reporter
#   4   + IO80211Controller::start() with getLogger() null: the controller
#       monitor must refuse, so start() returns false before the command
#       gate, the timers and the frame pool (bisects the start() prologue)
#   5   + IO80211Controller::start() with the real logger, then the teardown
#       of that started controller (super::stop)
#   6   + PCI bring-up (pciInit)
#   7   + radio bring-up (hwBringUp)
#   8   + WCL command gate, before the skywalk attach
#   9   + skywalk interface attached (sky:1)
#  10   + IO80211 attachInterface (sky:2)
#  11   + BSD interface attached (sky:3)
#  12   + skywalk start (sky:5)
#  13   full bring-up
#
# There is no trace file any more. 0.12.6-0.12.9 wrote breadcrumbs to
#   /private/var/tmp/rtl8192ee-native.log
# from start(); every build that reached that write reset the machine with no
# file and no log line, while stage 1 (which differs only by not calling it)
# survived. The write was the crash, so breadcrumbs are IOLog only now. A
# crash is bisected by the binary surviving a load plus the synced attempt
# file, whose gate=N line names the stage that ran.
#
# Usage: tools/native-stage.sh N       # build stage N (0..13)
#        tools/native-stage.sh full    # same as 13
#        tools/native-stage.sh status  # built stage and last attempt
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
        echo "last trace: (stale file from a pre-0.12.10 build)"
        tail -15 "$TRACE_FILE" | sed 's/^/    /'
    else
        echo "last trace: none (the driver writes no trace file since 0.12.10)"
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
