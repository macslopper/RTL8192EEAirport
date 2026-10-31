#!/bin/bash
# Set the rtlstage=N boot-arg used to bisect a native start() crash.
#
# This machine cannot keep a panic log (no panic-full report, no
# aapl,panic-info), and the panic auto-reboots before anything can be read.
# The native build therefore stops start() after phase N, so the only signal
# needed is crash / no crash:
#
#   1  log only, before corecapture
#   2  + corecapture pipes / fault reporter
#   3  + IO80211Controller::start()
#   4  + PCI bring-up (pciInit)
#   5  + radio bring-up (hwBringUp)
#   6  + WCL command gate
#   7  + skywalk interface attach (sky:1)
#   8  + IO80211 attachInterface (sky:2)
#   9  + BSD interface attach (sky:3)
#  10  + skywalk start (sky:5)
#  11  + link/beacon watchdog (full start)
#  12  full (same as no boot-arg)
#
# Usage: sudo tools/native-stage.sh N     # stop after phase N
#        sudo tools/native-stage.sh off   # remove the gate (full bring-up)
# The change takes effect on the next boot; the kext does not need restaging.
set -u

if [ "$(id -u)" != "0" ]; then
    echo "error: run as root (sudo $0 $*)" >&2
    exit 2
fi

arg="${1:-}"
case "$arg" in
    off|"")
        ;;
    *[!0-9]*)
        echo "usage: sudo $0 N|off" >&2
        exit 2
        ;;
    *)
        if [ "$arg" -gt 12 ]; then
            echo "error: N must be 1..12 (12 is full bring-up)" >&2
            exit 2
        fi
        ;;
esac

cur="$(nvram boot-args 2>/dev/null | sed -n 's/^boot-args[[:space:]]*//p')"
stripped="$(printf '%s' "$cur" | sed -E 's/rtlstage=[0-9]+//g' |
    tr -s ' ' | sed 's/^ //; s/ $//')"

if [ "$arg" = "off" ] || [ -z "$arg" ]; then
    new="$stripped"
else
    new="$stripped rtlstage=$arg"
fi

nvram boot-args="$new" || exit 1
echo "boot-args: $(nvram boot-args | sed -n 's/^boot-args[[:space:]]*//p')"
echo "The stage takes effect after the next reboot."
