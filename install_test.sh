#!/bin/bash
# Assisted test install / load for RTL8192EE. Live-load only; no --persist.
#
#   ./install_test.sh            # build/sign/stage, then load if already staged
#   ./install_test.sh load       # after reboot: load the staged kext from AuxKC
#   ./install_test.sh unload     # unload the live kext
#
# New-version rule (macOS AuxKC):
#   1. `kmutil load -p` for a new bundle stages it into the AuxKC and returns
#      exit 28 ("requires a reboot"). It does not live-load.
#   2. Reboot once. On this Hackintosh the boot may not auto-load the AuxKC.
#   3. `kmutil load -b com.hackintosh.RTL8192EE` then loads it from the AuxKC
#      without another reboot; `-P RTL8192EE` starts the personality.
# Ad-hoc signing requires -z for every kmutil load (SIP kext signing is off;
# without -z macOS reports "Bad code signature").
#
# Requires root. Run with sudo, or through an admin prompt.
set -u
cd "$(dirname "$0")" || exit 1

BUNDLE_ID="com.hackintosh.RTL8192EE"
PERSONALITY="RTL8192EE"
STAGE="$PWD/build/RTL8192EE.kext"
KEXT="$PWD/RTL8192EE.kext"
AUXKC="/Library/KernelCollections/AuxiliaryKernelExtensions.kc"
VER="$(/usr/libexec/PlistBuddy -c 'Print :CFBundleVersion' Info.plist 2>/dev/null || echo "?")"

die() { echo "error: $*" >&2; exit 1; }

require_root() {
    [ "$(id -u)" -eq 0 ] || die "run as root (sudo $0 ${1:-}) or through an admin prompt"
}

loaded_version() {
    kextstat 2>/dev/null | sed -n "s/.*$BUNDLE_ID (\([^)]*\)).*/\1/p" | head -1
}

aux_version() {
    [ -r "$AUXKC" ] || return 0
    kmutil inspect -A "$AUXKC" 2>/dev/null |
        awk -v id="$BUNDLE_ID" '$1 == id { print $2; exit }'
}

show_state() {
    echo "==> kextstat:"
    kextstat 2>/dev/null | grep "$BUNDLE_ID" || echo "    (not loaded)"
    echo "==> status:"
    ./tools/rtl8192ee-status 2>&1 | head -5 || true
}

load_from_auxkc() {
    echo "==> loading from the AuxKC (no second reboot needed)"
    kmutil load -z -v -b "$BUNDLE_ID" || return 1
    kmutil load -z -v -P "$PERSONALITY" -b "$BUNDLE_ID" || true
    return 0
}

stage_and_load() {
    require_root stage
    [ -d "$STAGE" ] || die "run ./build.sh first ($STAGE missing)"

    stage_ver="$(/usr/libexec/PlistBuddy -c 'Print :CFBundleVersion' \
        "$STAGE/Contents/Info.plist" 2>/dev/null || echo "?")"
    [ "$stage_ver" = "$VER" ] || \
        die "build/RTL8192EE.kext is version $stage_ver, project is $VER; run ./build.sh"

    current="$(loaded_version)"
    if [ -n "$current" ] && [ "$current" = "$VER" ]; then
        echo "==> $BUNDLE_ID $VER is already loaded"
        show_state
        exit 0
    fi
    if [ -n "$current" ]; then
        echo "==> unloading old $current before staging $VER"
        kmutil unload -b "$BUNDLE_ID" 2>&1 || true
    fi

    echo "==> staging $VER into $KEXT and ad-hoc signing"
    rm -rf "$KEXT"
    cp -R "$STAGE" "$KEXT" || die "copy failed"
    chown -R root:wheel "$KEXT" || die "chown failed"
    chmod -R 755 "$KEXT" || die "chmod failed"
    codesign --force --deep --sign - "$KEXT" || die "codesign failed"

    # If this exact version is already in the AuxKC, it can load immediately.
    if [ "$(aux_version)" = "$VER" ]; then
        if load_from_auxkc && [ "$(loaded_version)" = "$VER" ]; then
            show_state
            exit 0
        fi
    fi

    echo "==> staging into the auxiliary kernel collection"
    echo "    (a new version returns exit 28: 'requires a reboot'; that is expected)"
    kmutil load -z -v -p "$KEXT" 2>&1
    rc=$?
    echo "    kmutil load -p exit=$rc"

    if [ "$(aux_version)" = "$VER" ]; then
        echo "==> $BUNDLE_ID $VER is present in $AUXKC"
    else
        echo "warning: $BUNDLE_ID $VER was not found in $AUXKC" >&2
    fi

    # A staged version can sometimes load without another reboot; try once.
    if load_from_auxkc && [ "$(loaded_version)" = "$VER" ]; then
        show_state
        exit 0
    fi

    cat <<EOF

==> $VER is staged, but the running kernel cannot load it yet.
    1. Reboot.
    2. Run:  sudo $0 load
       (or:  sudo kmutil load -z -v -b $BUNDLE_ID
              sudo kmutil load -z -v -P $PERSONALITY -b $BUNDLE_ID)

    The boot may not auto-load the kext on this Hackintosh; the -b command is
    the supported live-load after the reboot. Do not move $KEXT before loading.
EOF
}

case "${1:-stage}" in
    stage)
        stage_and_load
        ;;
    load)
        require_root load
        current="$(loaded_version)"
        if [ -n "$current" ]; then
            if [ "$current" = "$VER" ]; then
                echo "==> $BUNDLE_ID $VER is already loaded"
                show_state
                exit 0
            fi
            die "$BUNDLE_ID $current is loaded, expected $VER; run the staging flow"
        fi
        aux="$(aux_version)"
        if [ -z "$aux" ]; then
            die "the AuxKC has no $BUNDLE_ID; run the staging flow and reboot first"
        fi
        [ "$aux" = "$VER" ] || \
            die "the AuxKC has $aux, expected $VER; stage the new build and reboot first"
        if ! load_from_auxkc; then
            die "load from the AuxKC failed; if $VER is new, stage it and reboot first"
        fi
        show_state
        ;;
    unload)
        require_root unload
        kmutil unload -b "$BUNDLE_ID" 2>&1 || true
        kextstat 2>/dev/null | grep "$BUNDLE_ID" || echo "==> unloaded"
        ;;
    *)
        die "usage: $0 [stage|load|unload]"
        ;;
esac
