#!/bin/bash
# Stage, load, unload, or inspect the native IO80211 RTL8192EEAirport kext.
#
# Usage:
#   sudo ./install.sh [stage]   # sign and stage into AuxKC (default)
#   sudo ./install.sh load      # after reboot: preload deps and load
#   sudo ./install.sh unload    # unload the live kext
#        ./install.sh status    # read-only status summary
#
# AuxKC notes (macOS 26 / Tahoe Hackintosh with SIP kext signing disabled):
#   1. `kmutil load -p` for a new or updated bundle stages it into the AuxKC
#      and returns exit 28 ("requires a reboot").
#   2. After rebooting, `kmutil load -z --load-style start-and-match -b ...`
#      loads the bundle from the AuxKC after preloading `corecapture` and
#      `IO80211Family`.
#   3. If a legacy `com.hackintosh.RTL8192EE` bundle is still loaded from an
#      earlier AuxKC, `load` unloads it first so `RTL8192EEAirport` can claim
#      10EC:818B.
set -u
cd "$(dirname "$0")" || exit 1

BUNDLE_ID="com.macslopper.RTL8192EEAirport"
ETHERNET_ID="com.hackintosh.RTL8192EE"
STAGE="$PWD/build/RTL8192EEAirport.kext"
STAGE_DEST="$PWD/RTL8192EEAirport.kext"
AUXKC="/Library/KernelCollections/AuxiliaryKernelExtensions.kc"
VER="$(/usr/libexec/PlistBuddy -c 'Print :CFBundleVersion' native/Info.plist 2>/dev/null || echo "?")"

die() {
    echo "error: $*" >&2
    exit 1
}

require_root() {
    [ "$(id -u)" -eq 0 ] || die "run as root: sudo $0 ${1:-}"
}

loaded_version() {
    kextstat 2>/dev/null | sed -n "s/.*$BUNDLE_ID (\([^)]*\)).*/\1/p" | head -1
}

loaded_uuid() {
    kextstat 2>/dev/null |
        sed -n "s/.*$BUNDLE_ID ([^)]*) \([0-9A-Fa-f-][0-9A-Fa-f-]*\).*/\1/p" |
        head -1
}

aux_version() {
    [ -r "$AUXKC" ] || return 0
    kmutil inspect -A "$AUXKC" 2>/dev/null |
        awk -v id="$BUNDLE_ID" '$1 == id { print $2; exit }'
}

aux_uuid() {
    [ -r "$AUXKC" ] || return 0
    kmutil inspect -A "$AUXKC" --show-kext-uuids 2>/dev/null |
        awk -v id="$BUNDLE_ID" '$1 == id { u = $4; gsub(/[()]/, "", u); print u; exit }'
}

kext_uuid() {
    local exe
    exe="$(/usr/libexec/PlistBuddy -c 'Print :CFBundleExecutable' \
           "$1/Contents/Info.plist" 2>/dev/null)"
    dwarfdump --uuid "$1/Contents/MacOS/${exe:-RTL8192EEAirport}" 2>/dev/null |
        awk '{ print $2; exit }'
}

auxkc_newer_than_boot() {
    local boot aux
    boot="$(sysctl -n kern.boottime 2>/dev/null |
            sed -n 's/^{ sec = \([0-9][0-9]*\),.*/\1/p')"
    aux="$(stat -f %m "$AUXKC" 2>/dev/null)"
    [ -n "$boot" ] && [ -n "$aux" ] && [ "$aux" -gt "$boot" ] || return 1
    if [ -n "${RTL_NATIVE_TRUST_AUXKC_UUID:-}" ] &&
       [ "$(aux_uuid)" = "$RTL_NATIVE_TRUST_AUXKC_UUID" ]; then
        return 1
    fi
    return 0
}

dep_loaded() {
    kmutil showloaded --list-only 2>/dev/null | grep -q "[[:space:]]$1[[:space:]]"
}

ethernet_loaded() {
    kextstat 2>/dev/null | grep -q "[[:space:]]$ETHERNET_ID "
}

controller_present() {
    ioreg -r -c IO80211Controller -l 2>/dev/null |
        grep -q '"IOClass" = "RTL8192EEAirport"'
}

preload_family_deps() {
    local id
    for id in com.apple.driver.corecapture com.apple.iokit.IO80211Family; do
        if dep_loaded "$id"; then
            echo "==> $id already loaded"
            continue
        fi
        echo "==> preloading $id"
        kmutil load -z -v -b "$id" 2>&1 | sed 's/^/    /'
    done
    dep_loaded com.apple.driver.corecapture ||
        die "com.apple.driver.corecapture is not loaded"
    dep_loaded com.apple.iokit.IO80211Family ||
        die "com.apple.iokit.IO80211Family is not loaded"
    sleep 3
}

show_state() {
    local av au
    av="$(aux_version)"
    au="$(aux_uuid)"
    echo "==> kextstat:"
    kextstat 2>/dev/null | grep -E "$BUNDLE_ID|$ETHERNET_ID" || echo "    (none loaded)"
    echo "==> AuxKC:"
    echo "    version=${av:-none} uuid=${au:-none}"
    echo "==> IO80211Controller:"
    if controller_present; then
        echo "    RTL8192EEAirport active"
    else
        echo "    (none)"
    fi
    if [ -x /usr/sbin/networksetup ]; then
        echo "==> Wi-Fi hardware port:"
        /usr/sbin/networksetup -listallhardwareports 2>/dev/null |
            grep -A3 -i "Wi-Fi" | sed 's/^/    /' || true
    fi
}

do_stage() {
    require_root stage
    [ -d "$STAGE" ] || die "run ./build.sh first ($STAGE missing)"

    local stage_ver
    stage_ver="$(/usr/libexec/PlistBuddy -c 'Print :CFBundleVersion' \
        "$STAGE/Contents/Info.plist" 2>/dev/null || echo "?")"
    [ "$stage_ver" = "$VER" ] ||
        die "build/RTL8192EEAirport.kext is version $stage_ver, project is $VER; run ./build.sh"

    local current want_u
    current="$(loaded_version)"
    want_u="$(kext_uuid "$STAGE")"
    if [ -n "$current" ] && [ "$current" = "$VER" ] &&
       [ -n "$want_u" ] && [ "$(loaded_uuid)" = "$want_u" ]; then
        echo "==> $BUNDLE_ID $VER (UUID $want_u) is already loaded"
        show_state
        return 0
    fi
    if [ -n "$current" ]; then
        echo "==> unloading loaded $BUNDLE_ID ($current)"
        kmutil unload -b "$BUNDLE_ID" 2>&1 || true
    fi

    echo "==> copying and ad-hoc signing $STAGE_DEST"
    rm -rf "$STAGE_DEST"
    cp -R "$STAGE" "$STAGE_DEST" || die "copy failed"
    chown -R root:wheel "$STAGE_DEST" || die "chown failed"
    chmod -R 755 "$STAGE_DEST" || die "chmod failed"
    codesign --force --deep --sign - "$STAGE_DEST" || die "codesign failed"

    local aux_u built_u
    aux_u="$(aux_uuid)"
    built_u="$(kext_uuid "$STAGE_DEST")"
    if [ "$(aux_version)" = "$VER" ] && [ -n "$aux_u" ] && [ "$aux_u" = "$built_u" ]; then
        echo "==> $BUNDLE_ID $VER (UUID $built_u) is already in the AuxKC"
        echo "    Run: sudo $0 load"
        return 0
    fi

    echo "==> staging into $AUXKC (exit 28 'requires a reboot' is expected)"
    kmutil load -z -v -p "$STAGE_DEST" 2>&1
    local rc=$?
    echo "    kmutil load -p exit=$rc"

    aux_u="$(aux_uuid)"
    if [ -z "$aux_u" ] || [ "$aux_u" != "$built_u" ]; then
        echo "==> signature check" >&2
        codesign --verify --deep --strict --verbose=2 "$STAGE_DEST" 2>&1 | sed 's/^/    /' >&2
        echo "==> kmutil diagnostics" >&2
        kmutil print-diagnostics -p "$STAGE_DEST" 2>&1 | sed 's/^/    /' >&2
        die "AuxKC staging failed (expected UUID $built_u, got ${aux_u:-none})"
    fi

    echo "==> $BUNDLE_ID $VER (UUID $built_u) staged in AuxKC"
    echo "    1. Reboot macOS."
    echo "    2. Run: sudo $0 load"
}

do_load() {
    require_root load
    [ -d "$STAGE_DEST" ] || die "staged bundle missing at $STAGE_DEST; run sudo $0 stage first"
    if auxkc_newer_than_boot; then
        die "AuxKC was modified after boot; reboot first before loading"
    fi

    local aux_u staged_u
    aux_u="$(aux_uuid)"
    staged_u="$(kext_uuid "$STAGE_DEST")"
    [ -n "$aux_u" ] || die "$BUNDLE_ID is not present in AuxKC; run sudo $0 stage and reboot"
    [ "$aux_u" = "$staged_u" ] ||
        die "AuxKC UUID ($aux_u) does not match $STAGE_DEST ($staged_u); re-stage and reboot"

    local current
    current="$(loaded_version)"
    if [ -n "$current" ] && [ "$current" = "$VER" ] && [ "$(loaded_uuid)" = "$staged_u" ]; then
        echo "==> $BUNDLE_ID $VER (UUID $staged_u) is already loaded"
        show_state
        return 0
    fi
    if [ -n "$current" ]; then
        echo "==> unloading previous $BUNDLE_ID ($current)"
        kmutil unload -b "$BUNDLE_ID" 2>&1 || true
    fi
    if ethernet_loaded; then
        echo "==> unloading Ethernet fallback ($ETHERNET_ID)"
        kmutil unload -b "$ETHERNET_ID" 2>&1 || true
    fi

    preload_family_deps

    echo "==> loading $BUNDLE_ID ($VER) from AuxKC"
    kmutil load -z -v --load-style start-and-match -b "$BUNDLE_ID" 2>&1 | sed 's/^/    /'
    local rc=${PIPESTATUS[0]}
    [ "$rc" -eq 0 ] || die "kmutil load failed (exit $rc)"

    local i=0
    while [ "$i" -lt 30 ]; do
        controller_present && break
        i=$((i + 1))
        sleep 0.5
    done
    controller_present || die "$BUNDLE_ID loaded, but no IO80211Controller registered"
    show_state
}

do_unload() {
    require_root unload
    kmutil unload -b "$BUNDLE_ID" 2>&1 || true
    kextstat 2>/dev/null | grep "$BUNDLE_ID" || echo "==> unloaded"
}

case "${1:-stage}" in
    stage)  do_stage ;;
    load)   do_load ;;
    unload) do_unload ;;
    status) show_state ;;
    -h|--help)
        sed -n '2,18p' "$0" | sed 's/^# \{0,1\}//'
        ;;
    *)
        die "usage: $0 [stage|load|unload|status]"
        ;;
esac
