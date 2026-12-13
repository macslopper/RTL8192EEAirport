#!/bin/bash
# Check that every library kext a bundle binds against is declared in its
# OSBundleLibraries. AuxKC staging builds a new kernel collection and links
# the bundle's undefined symbols against the libraries listed in the plist;
# a library that exports a needed symbol but is missing from the plist makes
# `kmutil load -p` fail with:
#
#   Failed to bind '<symbol>' in '<bundle>' as could not find a kext which
#   exports this symbol
#
# (observed for IOPCIDevice::metaClass / extendedConfigRead16 when the
# native personality dropped com.apple.iokit.IOPCIFamily from its plist).
#
# Usage: tools/check-kext-libs.sh <.kext>
# Exit: 0 when all needed libraries are declared, 1 otherwise, 2 on usage.
set -u

KEXT="${1:-}"
if [ -z "$KEXT" ]; then
    echo "usage: $0 <.kext>" >&2
    exit 2
fi
if [ ! -d "$KEXT" ]; then
    echo "error: $KEXT is not a bundle" >&2
    exit 2
fi

PLIST="$KEXT/Contents/Info.plist"
[ -f "$PLIST" ] || { echo "error: $PLIST missing" >&2; exit 2; }

declared=$(/usr/libexec/PlistBuddy -c 'Print :OSBundleLibraries' "$PLIST" 2>/dev/null |
           sed -n 's/^[[:space:]]*\([A-Za-z0-9._-]*\) = .*/\1/p' |
           sort -u)
if [ -z "$declared" ]; then
    echo "error: $PLIST has no OSBundleLibraries" >&2
    exit 2
fi

echo "$KEXT"
echo "  libraries declared: $(printf '%s\n' "$declared" | wc -l | tr -d ' ')"

# kmutil refuses a bundle that has weak references at all:
#
#   Could not use '<bundle>' because: Has weak references but does not test
#   for them.  Test for weak references with OSKextSymbolIsResolved().
#
# On x86_64 the usual cause is a function whose stack frame crosses the 4 KB
# probe threshold: clang emits a call to ___chkstk_darwin, a weak import in
# the kernel. Keep such frames split up instead of adding a weak reference.
BIN="$KEXT/Contents/MacOS/$(/usr/libexec/PlistBuddy \
        -c 'Print :CFBundleExecutable' "$PLIST" 2>/dev/null)"
weak=""
if [ -f "$BIN" ]; then
    weak=$(nm -m "$BIN" 2>/dev/null | grep -i 'weak external' || true)
fi
if [ -n "$weak" ]; then
    echo "  weak references:    $(printf '%s\n' "$weak" | wc -l | tr -d ' ')"
    echo "  WEAK references (kmutil will reject this bundle):" >&2
    printf '%s\n' "$weak" | sed 's/^/    /' >&2
    echo "error: remove the weak reference before staging (see comment above)" >&2
    exit 1
fi
echo "  weak references:    0"
echo "  no weak references: OK"

ARCH="$(uname -m)"
if [ "$ARCH" != "x86_64" ]; then
    echo "  kmutil libraries check skipped on $ARCH cross-compile host"
    exit 0
fi

needed=$(kmutil libraries -p "$KEXT" 2>/dev/null |
         sed -n 's/.* in [^:]*: \([A-Za-z0-9._-]*\) .*/\1/p' |
         sort -u)
if [ -z "$needed" ]; then
    echo "error: kmutil libraries returned nothing for $KEXT" >&2
    exit 2
fi

missing=$(comm -23 <(printf '%s\n' "$needed") <(printf '%s\n' "$declared"))
echo "  libraries needed:   $(printf '%s\n' "$needed" | wc -l | tr -d ' ')"

if [ -n "$missing" ]; then
    echo "  MISSING from OSBundleLibraries:" >&2
    printf '    %s\n' $missing >&2
    echo "error: this bundle cannot be staged into a kernel collection" >&2
    exit 1
fi

echo "  all needed libraries are declared: OK"
exit 0
