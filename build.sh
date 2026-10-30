#!/bin/bash
# Build RTL8192EE.kext using MacKernelSDK (no Xcode project needed).
# Usage: ./build.sh [--clean]
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
DESKTOP="$HOME/Desktop"
SDK_DIR="$DESKTOP/MacKernelSDK"
# Prefer the firmware vendored in this repo; fall back to the old Desktop copy.
FW_BIN="$SCRIPT_DIR/firmware/rtl8192eefw.bin"
[ -f "$FW_BIN" ] || FW_BIN="$DESKTOP/rtl8192eefw.bin"

# Allow override: MACKERNELSDK=/path ./build.sh
if [ -n "${MACKERNELSDK:-}" ]; then SDK_DIR="$MACKERNELSDK"; fi

if [ ! -d "$SDK_DIR/Headers" ]; then
  echo "ERROR: MacKernelSDK not found at $SDK_DIR" >&2
  echo "Clone it next to this folder or set MACKERNELSDK=" >&2
  exit 1
fi
if [ ! -f "$FW_BIN" ]; then
  echo "ERROR: firmware not found at $FW_BIN" >&2
  exit 1
fi

if [ "${1:-}" = "--clean" ]; then
  rm -rf "$SCRIPT_DIR/build" "$SCRIPT_DIR/RTL8192EE.kext"
  echo "cleaned"
  exit 0
fi

SDKROOT="$(xcrun --sdk macosx --show-sdk-path)"
echo "SDKROOT=$SDKROOT"
echo "MacKernelSDK=$SDK_DIR"

BUILD="$SCRIPT_DIR/build"
KEXT="$BUILD/RTL8192EE.kext"
rm -rf "$BUILD"
mkdir -p "$BUILD" "$KEXT/Contents/MacOS" "$KEXT/Contents/Resources"

# --- 1. Embed firmware as C array (kernel cannot read files) ---
echo "Embedding firmware ($FW_BIN, $(stat -f%z "$FW_BIN" 2>/dev/null || stat -c%s "$FW_BIN") bytes)..."
python3 - "$FW_BIN" "$BUILD/FirmwareEmbedded.cpp" <<'PYEOF'
import sys
src, dst = sys.argv[1], sys.argv[2]
data = open(src, 'rb').read()
with open(dst, 'w') as f:
    f.write('// Auto-generated from rtl8192eefw.bin - do not edit.\n')
    f.write('#include <libkern/OSTypes.h>\n')
    f.write('extern "C" {\n')
    f.write('extern const UInt8 gRTL8192EEFw[];\n')
    f.write('extern const UInt32 gRTL8192EEFwLen;\n')
    f.write('extern const UInt8 gRTL8192EEFw[] = {\n')
    for i in range(0, len(data), 12):
        chunk = data[i:i+12]
        f.write('    ' + ', '.join('0x%02x' % b for b in chunk) + (',\n' if i+12 < len(data) else '\n'))
    f.write('};\n')
    f.write('extern const UInt32 gRTL8192EEFwLen = %d;\n' % len(data))
    f.write('} // extern "C"\n')
print('firmware bytes:', len(data))
PYEOF

# --- 1b. Generate kmod_info.c (mandatory _kmod_info symbol) ---
# Xcode normally generates this; without it kmutil fails with
# "kexts must have a _kmod_info symbol". Source of truth: Info.plist.
BUNDLE_ID="$(/usr/libexec/PlistBuddy -c 'Print :CFBundleIdentifier' "$SCRIPT_DIR/Info.plist")"
BUNDLE_VER="$(/usr/libexec/PlistBuddy -c 'Print :CFBundleVersion' "$SCRIPT_DIR/Info.plist")"
echo "BUNDLE_ID=$BUNDLE_ID BUNDLE_VER=$BUNDLE_VER"
python3 - "$SCRIPT_DIR/kmod_info.c.template" "$BUILD/kmod_info.c" "$BUNDLE_ID" "$BUNDLE_VER" <<'PYEOF'
import sys
tpl, dst, bid, bver = sys.argv[1], sys.argv[2], sys.argv[3], sys.argv[4]
src = open(tpl).read()
lines = []
for line in src.splitlines(keepends=True):
    if line.startswith('KMOD_EXPLICIT_DECL('):
        line = 'KMOD_EXPLICIT_DECL(%s, "%s", RTL8192EE_kmod_start, RTL8192EE_kmod_stop)\n' % (bid, bver)
    lines.append(line)
open(dst, 'w').write(''.join(lines))
print('wrote', dst)
PYEOF
CXXFLAGS=(
  -arch x86_64
  -mkernel -fapple-kext
  -nostdinc
  -isysroot "$SDKROOT"
  -I"$SDK_DIR/Headers"
  -DKERNEL -DKERNEL_PRIVATE -DDRIVER_PRIVATE -DAPPLE -DNeXT
  -fno-exceptions -fno-rtti -fno-common -fno-builtin -fno-stack-protector
  -O2 -std=gnu++14 -Wall -Wextra -Wno-unused-parameter
)
echo "Compiling RTL8192EE.cpp..."
clang++ "${CXXFLAGS[@]}" -c "$SCRIPT_DIR/RTL8192EE.cpp" -o "$BUILD/RTL8192EE.o"
clang++ "${CXXFLAGS[@]}" -c "$SCRIPT_DIR/RTL8192EE_wpa.cpp" -o "$BUILD/RTL8192EE_wpa.o"
echo "Compiling RTL8192EE_tables.cpp..."
clang++ "${CXXFLAGS[@]}" -c "$SCRIPT_DIR/RTL8192EE_tables.cpp" -o "$BUILD/RTL8192EE_tables.o"
echo "Compiling RTL8192EEUserClient.cpp..."
clang++ "${CXXFLAGS[@]}" -c "$SCRIPT_DIR/RTL8192EEUserClient.cpp" -o "$BUILD/RTL8192EEUserClient.o"
echo "Compiling FirmwareEmbedded.cpp..."
clang++ "${CXXFLAGS[@]}" -c "$BUILD/FirmwareEmbedded.cpp" -o "$BUILD/FirmwareEmbedded.o"
echo "Compiling kmod_info.c..."
clang "${CXXFLAGS[@]}" -std=gnu11 -c "$BUILD/kmod_info.c" -o "$BUILD/kmod_info.o"

# --- 3. Link as kext bundle ---
echo "Linking..."
clang++ -arch x86_64 -bundle -mkernel -fapple-kext -nostdlib \
  -isysroot "$SDKROOT" \
  -Xlinker -kext \
  "$BUILD/RTL8192EE.o" "$BUILD/RTL8192EE_wpa.o" "$BUILD/RTL8192EE_tables.o" "$BUILD/RTL8192EEUserClient.o" "$BUILD/FirmwareEmbedded.o" "$BUILD/kmod_info.o" \
  "$SDK_DIR/Library/x86_64/libkmod.a" \
  -o "$KEXT/Contents/MacOS/RTL8192EE"

# --- 4. Bundle metadata + firmware copy (reference) ---
cp "$SCRIPT_DIR/Info.plist" "$KEXT/Contents/Info.plist"
cp "$FW_BIN" "$KEXT/Contents/Resources/rtl8192eefw.bin"
# NOTE: keep dev ownership here. root:wheel + codesign happens only in
# install_test.sh (needs your password). Do not sudo-chown during build.

# A library that exports a needed symbol but is absent from
# OSBundleLibraries makes AuxKC staging fail with "Failed to bind ...".
if [ -x "$SCRIPT_DIR/tools/check-kext-libs.sh" ]; then
    "$SCRIPT_DIR/tools/check-kext-libs.sh" "$KEXT" || {
        echo "error: $KEXT cannot be staged; fix OSBundleLibraries" >&2
        exit 1
    }
fi

echo ""
echo "Built: $KEXT"
file "$KEXT/Contents/MacOS/RTL8192EE"
echo ""
echo "Validate with:"
echo "  plutil -lint $KEXT/Contents/Info.plist"
echo "  kmutil print-diagnostics -p $KEXT --no-resolve-dependencies"
echo "(expect only 'Bad code signature' until ad-hoc signed in install_test.sh)"
