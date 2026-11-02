#!/bin/bash
# Assisted test install / load for the native IO80211 RTL8192EEAirport kext.
#
#   ./install_native.sh            # build/sign/stage, then load if already staged
#   ./install_native.sh load       # after reboot: load the staged kext from AuxKC
#   ./install_native.sh probe      # same load, kernel buffer copied to disk every second
#   ./install_native.sh unload     # unload the live kext
#   ./install_native.sh diag       # read-only: where did start() stop?
#
# Same AuxKC rules as install_test.sh:
#   1. `kmutil load -p` for a new bundle stages it and returns exit 28
#      ("requires a reboot"). It does not live-load.
#   2. Reboot once. On this Hackintosh the boot may not auto-load the AuxKC.
#   3. `kmutil load -b com.macslopper.RTL8192EEAirport` loads it from the AuxKC.
# Ad-hoc signing requires -z (SIP kext signing is off).
#
# The bisect stage is compiled into the bundle: build it with
#     ./build-native.sh --stage N     (or tools/native-stage.sh N)
# before staging. There is no runtime gate.
#
# IMPORTANT: the native and Ethernet bundles match the same PCI device
# (10EC:818B). Unload com.hackintosh.RTL8192EE before loading this one; the
# native personality has the higher probe score, but a live Ethernet instance
# keeps the device claimed.
#
# Requires root. Run with sudo, or through an admin prompt.
set -u
cd "$(dirname "$0")" || exit 1

# Keep a full transcript: AuxKC staging failures are the one thing this
# script cannot show on screen after the fact.
LOG="$PWD/build-native/install-native.log"
mkdir -p build-native
: >> "$LOG" 2>/dev/null || true
chmod 644 "$LOG" 2>/dev/null || true
exec > >(tee -a "$LOG") 2>&1
echo "== $(date '+%Y-%m-%d %H:%M:%S') install_native.sh ${*:-stage} (uid $(id -u)) =="

BUNDLE_ID="com.macslopper.RTL8192EEAirport"
PERSONALITY="RTL8192EEAirport"
ETHERNET_ID="com.hackintosh.RTL8192EE"
STAGE="$PWD/build-native/RTL8192EEAirport.kext"
KEXT="$PWD/RTL8192EEAirport.kext"
AUXKC="/Library/KernelCollections/AuxiliaryKernelExtensions.kc"
VER="$(/usr/libexec/PlistBuddy -c 'Print :CFBundleVersion' native/Info.plist 2>/dev/null || echo "?")"
# Evidence channels: the stage compiled into the bundle, and the record of the
# last load attempt. There is no trace file since 0.12.10: writing one from the
# load path was what reset the machine.
TRACE_FILE="/private/var/tmp/rtl8192ee-native.log"
ATTEMPT_FILE="/private/var/tmp/rtl8192ee-attempt.txt"
# probe mode keeps a live copy of the kernel message buffer on disk, because a
# stage that wedges the machine leaves no panic report and no unified log.
PROBE_DIR="/private/var/tmp/rtl8192ee-probe"
PROBE_LOG="$PROBE_DIR/kernel.log"

die() { echo "error: $*" >&2; exit 1; }

# The bisect stage is fixed at build time and stamped into the bundle's
# Info.plist by build-native.sh; there is no runtime gate. Read the staged copy
# first: it is what went into the AuxKC.
gate_value() {
    local plist v
    for plist in "$KEXT/Contents/Info.plist" "$STAGE/Contents/Info.plist"; do
        [ -r "$plist" ] || continue
        v="$(/usr/libexec/PlistBuddy -c 'Print :RTLNativeStage' \
             "$plist" 2>/dev/null)"
        if [ -n "$v" ]; then
            echo "$v"
            return
        fi
    done
    echo "unknown"
}

require_root() {
    [ "$(id -u)" -eq 0 ] || die "run as root (sudo $0 ${1:-}) or through an admin prompt"
}

loaded_version() {
    kextstat 2>/dev/null | sed -n "s/.*$BUNDLE_ID (\([^)]*\)).*/\1/p" | head -1
}

# The live instance carries its executable UUID in kextstat, and that is what
# tells two stages apart: CFBundleVersion stays constant across the bisect
# builds. A stage that fails start() stays in kextstat, so without this the
# next "stage" would call the new build "already loaded", exit, and leave the
# previous stage live while the attempt file reported the new one.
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

# The AuxKC keys a bundle on its executable UUID, not on CFBundleVersion. The
# bisect keeps the version constant while the compiled stage changes, so a
# version-only "already staged" check would load the previous stage's binary
# and label the attempt with the new stage. Compare UUIDs instead.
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

# kmutil load -b loads from the AuxKC the kernel booted with, not from the
# file on disk. Staging rewrites the file and returns 28; until the next boot,
# a load would run the previous stage while the attempt file reports the new
# one. Refuse that case instead of producing a mislabelled result.
auxkc_newer_than_boot() {
    local boot aux
    boot="$(sysctl -n kern.boottime 2>/dev/null |
            sed -n 's/^{ sec = \([0-9][0-9]*\),.*/\1/p')"
    aux="$(stat -f %m "$AUXKC" 2>/dev/null)"
    [ -n "$boot" ] && [ -n "$aux" ] && [ "$aux" -gt "$boot" ]
}

ethernet_loaded() {
    kextstat 2>/dev/null | grep -q "$ETHERNET_ID"
}

show_state() {
    echo "==> kextstat:"
    kextstat 2>/dev/null | grep -E "$BUNDLE_ID|$ETHERNET_ID" || echo "    (none loaded)"
    echo "==> build stage: $(gate_value) (compile-time)"
    echo "==> native trace: disabled (0.12.10 removed the file write; IOLog only)"
    echo "==> airportd view:"
    if [ -x /usr/sbin/networksetup ]; then
        /usr/sbin/networksetup -listallhardwareports 2>/dev/null | \
            grep -A3 -i "Wi-Fi" || true
    fi
}

# IO80211Controller::start() has many early exits; each logs a distinct
# string. Capture them so one reboot cycle yields a diagnosis instead of a
# bare "super::start failed".
START_MARKERS='IO80211Controller::start|createIOReporters|IO80211ControllerMonitor|setupControlPathLogging|setupIoctlAndEventLogging|setupLQMLogging|findAndAttachToFaultReporter|faultReporter|IO80211Controller ivars|fPostOffice|Unable to instantiate|RTL8192EE'

dump_start_diagnostics() {
    echo "==> kernel messages for the native driver:"
    dmesg 2>/dev/null | grep -E "$START_MARKERS" | tail -40 | sed 's/^/    /' \
        || echo "    (dmesg unavailable)"
    echo "==> IO80211Controller instances:"
    if ioreg -r -c IO80211Controller -l 2>/dev/null | head -40 | grep -q .; then
        ioreg -r -c IO80211Controller -l 2>/dev/null |
            grep -E '^\+-o|IOClass|IOPersonality|CFBundleIdentifier|IO80211|IOInterface' |
            head -40 | sed 's/^/    /'
    else
        echo "    (none: the personality did not match or start() failed)"
    fi
    echo "==> interfaces:"
    ifconfig -l 2>/dev/null | tr ' ' '\n' | sed 's/^/    /'
    echo "==> airportd log (last 2 minutes):"
    /usr/bin/log show --last 2m --style compact \
        --predicate 'process == "airportd" OR eventMessage CONTAINS "IO80211"' \
        2>/dev/null | grep -E "$START_MARKERS" | tail -30 | sed 's/^/    /' || true
}

controller_present() {
    ioreg -r -c IO80211Controller -l 2>/dev/null | grep -q "IO80211"
}

# Unload whatever holds the device so the new build can actually be started:
# a start() that returned false still leaves the bundle in kextstat, and the
# Ethernet personality owns the PCI device. Both unloads are recorded before
# they run, so a death here is not misread as a load fault.
prepare_for_load() {
    local current
    current="$(loaded_version)"
    if [ -n "$current" ]; then
        printf 'unload %s uid=%s bundle=%s (start)\n' \
            "$(date '+%F %T')" "$(id -u)" "$current" \
            >> "$ATTEMPT_FILE" 2>/dev/null || true
        sync
        echo "==> unloading $BUNDLE_ID $current before loading"
        kmutil unload -b "$BUNDLE_ID" 2>&1 || true
    fi
    if ethernet_loaded; then
        printf 'unload %s uid=%s bundle=%s ethernet (start)\n' \
            "$(date '+%F %T')" "$(id -u)" "$ETHERNET_ID" \
            >> "$ATTEMPT_FILE" 2>/dev/null || true
        sync
        echo "==> unloading Ethernet-mode $ETHERNET_ID first"
        kmutil unload -b "$ETHERNET_ID" 2>&1 || true
    fi
}

# The AuxKC must hold exactly the bundle staged on disk, or the attempt file
# labels one build while the kernel runs another.
require_staged_build() {
    local aux aux_u want_u
    aux="$(aux_version)"
    if [ -z "$aux" ]; then
        die "the AuxKC has no $BUNDLE_ID; run the staging flow and reboot first"
    fi
    [ "$aux" = "$VER" ] || \
        die "the AuxKC has $aux, expected $VER; stage the new build and reboot first"
    aux_u="$(aux_uuid)"
    want_u="$(kext_uuid "$KEXT")"
    [ -n "$aux_u" ] && [ "$aux_u" = "$want_u" ] || \
        die "the AuxKC holds UUID ${aux_u:-none}, the staged bundle is ${want_u:-none}; run stage again and reboot"
}

# Copy whatever the kernel message buffer gained since the last call. dmesg
# reads that buffer straight from the kernel, so it needs no logd. It does
# *not* carry IOLog on this build: IOLog is os_log plus the console only, so
# the driver's own breadcrumbs never appear here. The sampler is kept because
# the buffer still shows matching, PCI and corecapture messages. The buffer is
# a ring, so a changed first line means it wrapped and the whole buffer is the
# new content.
sample_kernel_buffer() {
    local cur="$PROBE_DIR/buf.cur" prev="$PROBE_DIR/buf.prev"
    local n m k
    dmesg 2>/dev/null > "$cur" || return 0
    n="$(wc -l < "$cur" | tr -d ' ')"
    k=1
    if [ -s "$prev" ] && [ "$(head -1 "$cur")" = "$(head -1 "$prev")" ]; then
        m="$(wc -l < "$prev" | tr -d ' ')"
        if [ "$n" -gt "$m" ]; then
            k=$((m + 1))
        else
            k=0
        fi
    fi
    if [ "$k" -gt 0 ] && [ "$n" -ge "$k" ]; then
        printf -- '--- %s buffer %s lines\n' "$(date '+%T')" "$n" >> "$PROBE_LOG"
        tail -n "+$k" "$cur" >> "$PROBE_LOG" 2>/dev/null || true
    fi
    cp "$cur" "$prev" 2>/dev/null || true
}

# True while a pid exists and is not a zombie. kill -0 also succeeds for a
# zombie, which would keep the sampler spinning after kmutil returned.
process_running() {
    local s
    s="$(ps -o state= -p "$1" 2>/dev/null | tr -d ' ')"
    [ -n "$s" ] && [ "${s#Z}" = "$s" ]
}

# One instrumented load. A stage that wedges the machine leaves no panic
# report and no unified log entry: IOLog reaches os_log and the console but
# never kern.msgbuf, and logd loses the last seconds before a hard reset.
# This runs a live `log stream` through a helper that fsyncs every line as it
# arrives, and copies the kernel message buffer every half second for the
# messages that do go there (matching, PCI, corecapture). If the machine then
# has to be powered down, both files already hold what arrived before it.
probe_load() {
    local gate pid rc i extra
    mkdir -p "$PROBE_DIR"
    : > "$PROBE_LOG"
    rm -f "$PROBE_DIR/buf.cur" "$PROBE_DIR/buf.prev" "$PROBE_DIR/load.out"
    gate="$(gate_value)"
    printf 'attempt %s uid=%s gate=%s bundle=%s probe=1\n' \
        "$(date '+%F %T')" "$(id -u)" "$gate" "$VER" \
        > "$ATTEMPT_FILE" 2>/dev/null || true
    {
        printf 'probe %s stage=%s bundle=%s uuid=%s\n' \
            "$(date '+%F %T')" "$gate" "$VER" "$(kext_uuid "$KEXT")"
        printf 'boottime %s\n' "$(sysctl -n kern.boottime 2>/dev/null)"
        printf 'boot-args %s\n' \
            "$(nvram boot-args 2>/dev/null | sed -n 's/^boot-args[[:space:]]*//p')"
        printf 'loaded-before %s\n' "$(loaded_version)"
    } >> "$PROBE_LOG" 2>/dev/null
    sync
    echo "==> probe log: $PROBE_LOG"
    echo "==> loading in the background; the kernel buffer is copied to disk every second"
    echo "    if the machine stops responding, power it down and read that file after the reboot"

    # Second channel: logd's live kernel stream. This is the only channel
    # that can carry the driver's IOLog breadcrumbs while the load is
    # running. `log stream` block-buffers its stdout when that stdout is a
    # pipe, which is how the previous probe lost every line of a load that
    # reset; the helper writes and fsyncs each line as it arrives instead.
    # When the helper dies the pipe closes and log(1) exits on SIGPIPE.
    : > "$PROBE_DIR/logd.log"
    /usr/bin/python3 - "$PROBE_DIR/logd.log" <<'PY' >/dev/null 2>&1 &
import os, subprocess, sys

out = open(sys.argv[1], 'ab', buffering=0)
proc = subprocess.Popen(
    ['/usr/bin/log', 'stream', '--style', 'compact',
     '--predicate', 'process == "kernel"'],
    stdout=subprocess.PIPE, bufsize=0)
for line in proc.stdout:
    out.write(line)
    os.fsync(out.fileno())
PY
    local lpid=$!

    kmutil load -z -v -b "$BUNDLE_ID" > "$PROBE_DIR/load.out" 2>&1 &
    pid=$!
    i=0
    extra=0
    # Half-second cadence: the base can wedge a few hundred milliseconds into
    # start(), and a one-second gap can be the difference between having the
    # last IOLog line on disk and not having it.
    while [ "$i" -lt 600 ]; do
        i=$((i + 1))
        sleep 0.5
        sample_kernel_buffer
        sync
        if process_running "$pid"; then
            if [ "$i" -eq 40 ]; then
                printf -- '--- t+20s: kmutil still running\n' >> "$PROBE_LOG"
                ps -Ao pid,stat,wchan,comm 2>/dev/null |
                    grep -E 'kmutil|kextd' >> "$PROBE_LOG" 2>/dev/null || true
                sync
            fi
        else
            extra=$((extra + 1))
            [ "$extra" -ge 5 ] && break
        fi
    done
    kill "$lpid" 2>/dev/null || true
    wait "$pid"
    rc=$?
    printf 'kmutil load exit=%d at %s\n' "$rc" "$(date '+%F %T')" \
        >> "$ATTEMPT_FILE" 2>/dev/null || true
    {
        printf -- '--- kmutil load exit=%d at %s\n' "$rc" "$(date '+%T')"
        printf -- '--- load.out:\n'
        sed 's/^/    /' "$PROBE_DIR/load.out" 2>/dev/null || true
        printf -- '--- logd kernel stream (last 60 lines):\n'
        tail -60 "$PROBE_DIR/logd.log" 2>/dev/null || true
        printf -- '--- unified log, kernel process, last 3m:\n'
        /usr/bin/log show --last 3m --style compact \
            --predicate 'process == "kernel"' 2>/dev/null | tail -60
        printf -- '--- state:\n'
        dump_start_diagnostics
    } >> "$PROBE_LOG" 2>/dev/null
    sync
    return "$rc"
}

load_from_auxkc() {
    echo "==> loading from the AuxKC (no second reboot needed)"
    # Record the attempt before the kernel can die: if the machine reboots
    # here, this file is the proof that the load ran and at which gate.
    local gate
    gate="$(gate_value)"
    # Drop the previous trace at the same moment. A stale file would look
    # like a fresh one after a crash below start:4, which writes no trace.
    rm -f "$TRACE_FILE" 2>/dev/null || true
    printf 'attempt %s uid=%s gate=%s bundle=%s\n' \
        "$(date '+%F %T')" "$(id -u)" "$gate" "$VER" \
        > "$ATTEMPT_FILE" 2>/dev/null || true
    # The 12:35 crash lost this file even though the load had started: a hard
    # reset drops the last seconds of unflushed writes. Push it out first so
    # the record survives the crash it is meant to describe.
    sync
    kmutil load -z -v -b "$BUNDLE_ID"
    local rc=$?
    printf 'kmutil load exit=%d at %s\n' "$rc" "$(date '+%F %T')" \
        >> "$ATTEMPT_FILE" 2>/dev/null || true
    # Same reason as the pre-load sync: if the matching thread kills the
    # machine a moment from now, this line is what says the load command
    # itself returned and the crash came from the service start.
    sync
    [ "$rc" -eq 0 ] || return 1
    kmutil load -z -v -P "$PERSONALITY" -b "$BUNDLE_ID" || true
    # Any stage below 13 stops on purpose: 0 in init() before super::init(),
    # 1 at the entry of start(), 2..12 after a checkpoint. The bundle stays in
    # kextstat and no controller exists, and that is the expected result of the
    # bisect, not a failure. Only the full bring-up is expected to register an
    # IO80211Controller.
    if [ "$gate" -lt 13 ] 2>/dev/null; then
        echo "==> gate $gate: expected partial start, the driver stopped at its checkpoint"
        # The load survived, so the unified log has the breadcrumbs: show them.
        # They are not crash evidence (the kernel mirror loses the last second
        # before a reset), but on a surviving boot they say exactly how far
        # start() got.
        sleep 3
        echo "==> IOLog breadcrumbs (last 2 minutes):"
        /usr/bin/log show --last 2m --style compact \
            --predicate 'process == "kernel" AND eventMessage CONTAINS "RTL8192EEAirport"' \
            2>/dev/null | tail -25 | sed 's/^/    /' || true
        return 0
    fi
    # kextstat lists the bundle even when start() failed, so the useful
    # signal is a live IO80211Controller object; give the probe/start path a
    # moment to publish enX before deciding.
    local i=0
    while [ $i -lt 10 ]; do
        [ "$(loaded_version)" = "$VER" ] && controller_present && break
        sleep 1
        i=$((i + 1))
    done
    if [ "$(loaded_version)" = "$VER" ] && ! controller_present; then
        echo "==> $BUNDLE_ID $VER is loaded but no IO80211Controller exists"
        dump_start_diagnostics
        return 1
    fi
    return 0
}

stage_and_load() {
    require_root stage
    [ -d "$STAGE" ] || die "run ./build-native.sh first ($STAGE missing)"

    stage_ver="$(/usr/libexec/PlistBuddy -c 'Print :CFBundleVersion' \
        "$STAGE/Contents/Info.plist" 2>/dev/null || echo "?")"
    [ "$stage_ver" = "$VER" ] || \
        die "build-native is version $stage_ver, project is $VER; run ./build-native.sh"

    current="$(loaded_version)"
    want_u="$(kext_uuid "$STAGE")"
    if [ -n "$current" ] && [ "$current" = "$VER" ] &&
       [ -n "$want_u" ] && [ "$(loaded_uuid)" = "$want_u" ]; then
        echo "==> $BUNDLE_ID $VER UUID $want_u is already loaded"
        show_state
        exit 0
    fi
    if [ -n "$current" ]; then
        echo "==> unloading old $current before staging $VER"
        kmutil unload -b "$BUNDLE_ID" 2>&1 || true
    fi
    if ethernet_loaded; then
        echo "==> unloading Ethernet-mode $ETHERNET_ID so the native driver can claim the device"
        kmutil unload -b "$ETHERNET_ID" 2>&1 || true
    fi

    echo "==> staging $VER into $KEXT and ad-hoc signing"
    rm -rf "$KEXT"
    cp -R "$STAGE" "$KEXT" || die "copy failed"
    chown -R root:wheel "$KEXT" || die "chown failed"
    chmod -R 755 "$KEXT" || die "chmod failed"
    codesign --force --deep --sign - "$KEXT" || die "codesign failed"

    if [ "$(aux_version)" = "$VER" ]; then
        local aux_u built_u
        aux_u="$(aux_uuid)"
        built_u="$(kext_uuid "$KEXT")"
        if [ -n "$aux_u" ] && [ "$aux_u" = "$built_u" ]; then
            if load_from_auxkc && [ "$(loaded_version)" = "$VER" ]; then
                show_state
                exit 0
            fi
        else
            # Same CFBundleVersion, different binary: a different compile-time
            # stage. Loading the AuxKC now would silently run the old stage and
            # write the new stage number into the attempt file.
            echo "==> the AuxKC holds $BUNDLE_ID $VER UUID ${aux_u:-none},"
            echo "    this build is stage $(gate_value) UUID ${built_u:-none}: restaging"
        fi
    fi

    echo "==> staging into the auxiliary kernel collection"
    echo "    (a new version may return exit 28: 'requires a reboot'; that is expected)"
    kmutil load -z -v -p "$KEXT" 2>&1
    rc=$?
    echo "    kmutil load -p exit=$rc"

    local aux_now want_u
    aux_now="$(aux_uuid)"
    want_u="$(kext_uuid "$KEXT")"
    if [ -z "$aux_now" ] || [ "$aux_now" != "$want_u" ]; then
        echo "error: $BUNDLE_ID $VER stage $(gate_value) (UUID ${want_u:-none}) is not in $AUXKC" >&2
        echo "       the AuxKC holds UUID ${aux_now:-none}" >&2
        echo "==> signature check" >&2
        codesign --verify --deep --strict --verbose=2 "$KEXT" 2>&1 | sed 's/^/    /' >&2
        echo "==> kmutil diagnostics" >&2
        kmutil print-diagnostics -p "$KEXT" 2>&1 | sed 's/^/    /' >&2
        echo "==> kernelmanagerd bind report" >&2
        kmutil log show 2>/dev/null |
            grep -E "Failed to bind|Could not use|Error Domain=KMErrorDomain|specific:" |
            tail -20 | sed 's/^/    /' >&2
        echo "==> plist" >&2
        /usr/libexec/PlistBuddy -c 'Print :OSBundleRequired' \
            "$KEXT/Contents/Info.plist" 2>&1 | sed 's/^/    OSBundleRequired: /' >&2
        die "AuxKC staging failed (kmutil exit $rc); full log: $LOG"
    fi
    echo "==> $BUNDLE_ID $VER stage $(gate_value) UUID $want_u is present in $AUXKC"

    # Exit 28 means the bundle was just added and the running kernel cannot
    # start it until the next boot; trying to load it now only produces a
    # misleading "no IO80211Controller" dump. The live UUID must match too:
    # a load that returned 0 but started the previous AuxKC binary would
    # otherwise be reported as the new stage.
    if [ "$rc" -ne 28 ] &&
       load_from_auxkc && [ "$(loaded_version)" = "$VER" ] &&
       [ "$(loaded_uuid)" = "$want_u" ]; then
        show_state
        exit 0
    fi

    cat <<EOF

==> $VER is staged, but the running kernel cannot load it yet.
    1. Reboot.
    2. Run:  sudo $0 load
       (or:  sudo kmutil load -z -v -b $BUNDLE_ID
              sudo kmutil load -z -v -P $PERSONALITY -b $BUNDLE_ID)

    Do not move $KEXT before loading. If networking is needed after the
    reboot, the Ethernet path can be restored with:
        sudo ./install_test.sh load

    To go back to the proven Ethernet driver:
        sudo kmutil unload -b $BUNDLE_ID
        sudo ./install_test.sh load
EOF
}

case "${1:-stage}" in
    stage)
        stage_and_load
        ;;
    load)
        require_root load
        if auxkc_newer_than_boot; then
            die "the AuxKC was staged after this boot; reboot first, or the previous stage will run"
        fi
        echo "==> build stage: $(gate_value) (compile-time)"
        if [ -r "$ATTEMPT_FILE" ]; then
            echo "==> last load attempt:"
            sed 's/^/    /' "$ATTEMPT_FILE"
        fi
        echo "==> native trace: disabled since 0.12.10 (the file write was the crash)"
        prepare_for_load
        require_staged_build
        if ! load_from_auxkc; then
            die "load from the AuxKC failed (see the kernel messages above); if $VER is new, stage it and reboot first"
        fi
        show_state
        ;;
    probe)
        # Same load, but the kernel buffer is copied to disk while it runs, so
        # a stage that wedges the machine still leaves the IOLog lines that
        # name the step it died in. Reuses the build already in the AuxKC: no
        # rebuild, no restage, no reboot before the attempt.
        require_root probe
        if auxkc_newer_than_boot; then
            die "the AuxKC was staged after this boot; reboot first, or the previous stage will run"
        fi
        echo "==> build stage: $(gate_value) (compile-time)"
        if [ -r "$ATTEMPT_FILE" ]; then
            echo "==> last load attempt:"
            sed 's/^/    /' "$ATTEMPT_FILE"
        fi
        echo "==> native trace: disabled since 0.12.10 (the file write was the crash)"
        if ! dmesg 2>/dev/null | head -1 | grep -q .; then
            die "cannot read the kernel message buffer (dmesg); the probe would capture nothing"
        fi
        echo "==> kernel buffer readable, last line:"
        dmesg 2>/dev/null | tail -1 | sed 's/^/    /'
        prepare_for_load
        require_staged_build
        probe_load || true
        show_state
        ;;
    unload)
        require_root unload
        kmutil unload -b "$BUNDLE_ID" 2>&1 || true
        kextstat 2>/dev/null | grep "$BUNDLE_ID" || echo "==> unloaded"
        ;;
    diag)
        # Read-only evidence dump; run after any reboot to see where start()
        # stopped without staging anything again.
        require_root diag
        echo "==> boot-args: $(nvram boot-args 2>/dev/null |
            sed -n 's/^boot-args[[:space:]]*//p')"
        echo "==> build stage: $(gate_value) (compile-time)"
        if [ -r "$ATTEMPT_FILE" ]; then
            echo "==> last load attempt:"
            sed 's/^/    /' "$ATTEMPT_FILE"
        else
            echo "==> last load attempt: (none at $ATTEMPT_FILE)"
        fi
        echo "==> native trace: disabled since 0.12.10 (the file write was the crash)"
        show_state
        dump_start_diagnostics
        ;;
    *)
        die "usage: $0 [stage|load|probe|unload|diag]"
        ;;
esac
