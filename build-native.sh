#!/bin/bash
# Build RTL8192EEAirport.kext: the native IO80211Family Wi-Fi path.
#
# The validated Ethernet-mode kext (./build.sh) is untouched. This target
# compiles the same hardware/MLME sources with -DRTL8192EE_NATIVE so the
# service class derives from IO80211Controller instead of IOEthernetController,
# and renames the class to RTL8192EEAirport so both bundles can coexist in
# the AuxKC without an OSMetaClass name collision.
#
# Usage: ./build-native.sh [--clean] [--stage N]
#   --stage N  build the bisect stage N (0..13, default 0 = load-only).
#              The stage is compiled in (-DRTL_NATIVE_STAGE) and stamped into
#              the bundle's Info.plist so the installer can report it.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
DESKTOP="$HOME/Desktop"
SDK_DIR="$DESKTOP/MacKernelSDK"
FW_BIN="$SCRIPT_DIR/firmware/rtl8192eefw.bin"
[ -f "$FW_BIN" ] || FW_BIN="$DESKTOP/rtl8192eefw.bin"
if [ -n "${MACKERNELSDK:-}" ]; then SDK_DIR="$MACKERNELSDK"; fi

if [ ! -d "$SDK_DIR/Headers" ]; then
  echo "ERROR: MacKernelSDK not found at $SDK_DIR" >&2
  exit 1
fi
if [ ! -f "$FW_BIN" ]; then
  echo "ERROR: firmware not found at $FW_BIN" >&2
  exit 1
fi

BUILD="$SCRIPT_DIR/build-native"
KEXT="$BUILD/RTL8192EEAirport.kext"
STAGE=0

while [ $# -gt 0 ]; do
  case "$1" in
    --clean)
      rm -rf "$BUILD"
      echo "cleaned"
      exit 0
      ;;
    --stage)
      [ $# -ge 2 ] || { echo "error: --stage needs a value 0..13" >&2; exit 1; }
      STAGE="$2"
      shift 2
      ;;
    *)
      echo "error: unknown argument '$1' (usage: $0 [--clean] [--stage N])" >&2
      exit 1
      ;;
  esac
done

case "$STAGE" in
  ''|*[!0-9]*) echo "error: stage '$STAGE' is not a number 0..13" >&2; exit 1 ;;
esac
if [ "$STAGE" -lt 0 ] || [ "$STAGE" -gt 13 ]; then
  echo "error: stage $STAGE out of range 0..13" >&2
  exit 1
fi

SDKROOT="$(xcrun --sdk macosx --show-sdk-path)"
rm -rf "$BUILD"
mkdir -p "$BUILD" "$KEXT/Contents/MacOS" "$KEXT/Contents/Resources"

# --- 1. Embedded firmware ---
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
PYEOF

# --- 2. kmod_info (bundle id / version from native/Info.plist) ---
BUNDLE_ID="$(/usr/libexec/PlistBuddy -c 'Print :CFBundleIdentifier' "$SCRIPT_DIR/native/Info.plist")"
BUNDLE_VER="$(/usr/libexec/PlistBuddy -c 'Print :CFBundleVersion' "$SCRIPT_DIR/native/Info.plist")"
echo "BUNDLE_ID=$BUNDLE_ID BUNDLE_VER=$BUNDLE_VER"
cat > "$BUILD/kmod_info.c" <<EOF
#include <mach/mach_types.h>
#include <mach/kmod.h>

kern_return_t RTL8192EEAirport_kmod_start(kmod_info_t *ki, void *data);
kern_return_t RTL8192EEAirport_kmod_stop(kmod_info_t *ki, void *data);

/* Proves the bundle linked and loaded before any IOService instance exists;
   see native/RTL8192EEAirport.cpp. */
extern void RTL8192EEAirportKextLoadMarker(void);

kern_return_t RTL8192EEAirport_kmod_start(kmod_info_t *ki, void *data) {
    (void)ki; (void)data;
    RTL8192EEAirportKextLoadMarker();
    return KERN_SUCCESS;
}

kern_return_t RTL8192EEAirport_kmod_stop(kmod_info_t *ki, void *data) {
    (void)ki; (void)data;
    return KERN_SUCCESS;
}

__private_extern__ int _kext_apple_cc = __APPLE_CC__;

KMOD_EXPLICIT_DECL($BUNDLE_ID, "$BUNDLE_VER", RTL8192EEAirport_kmod_start, RTL8192EEAirport_kmod_stop)
EOF

CXXFLAGS=(
  -arch x86_64
  -mkernel -fapple-kext
  -nostdinc
  -isysroot "$SDKROOT"
  -I"$SDK_DIR/Headers"
  -I"$SCRIPT_DIR"
  -I"$SCRIPT_DIR/native/include"
  -DKERNEL -DKERNEL_PRIVATE -DDRIVER_PRIVATE -DAPPLE -DNeXT
  -D__PRIVATE_SPI__
  -DRTL8192EE_NATIVE
  -DRTL_NATIVE_STAGE=$STAGE
  -DRTL8192EE=RTL8192EEAirport
  # Both personalities ship the same UserClient. Rename it in the native
  # bundle so the two kexts cannot race to register one OSMetaClass name.
  -DRTL8192EEUserClient=RTL8192EEAirportUserClient
  -D__IO80211_TARGET=__MAC_11_0
  -fno-exceptions -fno-rtti -fno-common -fno-builtin -fno-stack-protector
  -O2 -std=gnu++14 -Wall -Wextra -Wno-unused-parameter
  -Wno-invalid-offsetof -Wno-inconsistent-missing-override
)

echo "Compiling RTL8192EE.cpp (native)..."
clang++ "${CXXFLAGS[@]}" -c "$SCRIPT_DIR/RTL8192EE.cpp" -o "$BUILD/RTL8192EE.o"
echo "Compiling RTL8192EE_wpa.cpp (native)..."
clang++ "${CXXFLAGS[@]}" -c "$SCRIPT_DIR/RTL8192EE_wpa.cpp" -o "$BUILD/RTL8192EE_wpa.o"
echo "Compiling RTL8192EE_tables.cpp (native)..."
clang++ "${CXXFLAGS[@]}" -c "$SCRIPT_DIR/RTL8192EE_tables.cpp" -o "$BUILD/RTL8192EE_tables.o"
echo "Compiling RTL8192EEUserClient.cpp (native)..."
clang++ "${CXXFLAGS[@]}" -c "$SCRIPT_DIR/RTL8192EEUserClient.cpp" -o "$BUILD/RTL8192EEUserClient.o"
echo "Compiling native/RTL8192EEAirport.cpp..."
clang++ "${CXXFLAGS[@]}" -c "$SCRIPT_DIR/native/RTL8192EEAirport.cpp" -o "$BUILD/RTL8192EEAirport.o"
echo "Compiling FirmwareEmbedded.cpp..."
clang++ "${CXXFLAGS[@]}" -c "$BUILD/FirmwareEmbedded.cpp" -o "$BUILD/FirmwareEmbedded.o"
echo "Compiling kmod_info.c..."
clang "${CXXFLAGS[@]}" -std=gnu11 -c "$BUILD/kmod_info.c" -o "$BUILD/kmod_info.o"

echo "Linking..."
clang++ -arch x86_64 -bundle -mkernel -fapple-kext -nostdlib \
  -isysroot "$SDKROOT" \
  -Xlinker -kext \
  "$BUILD/RTL8192EE.o" "$BUILD/RTL8192EE_wpa.o" "$BUILD/RTL8192EE_tables.o" \
  "$BUILD/RTL8192EEUserClient.o" "$BUILD/RTL8192EEAirport.o" \
  "$BUILD/FirmwareEmbedded.o" "$BUILD/kmod_info.o" \
  "$SDK_DIR/Library/x86_64/libkmod.a" \
  -o "$KEXT/Contents/MacOS/RTL8192EEAirport"

cp "$SCRIPT_DIR/native/Info.plist" "$KEXT/Contents/Info.plist"
# Stamp the compiled stage so install_native.sh and the README can name the
# build without guessing. It is an ordinary extra plist key; kmutil ignores it.
/usr/libexec/PlistBuddy -c "Add :RTLNativeStage integer $STAGE" \
    "$KEXT/Contents/Info.plist"
cp "$FW_BIN" "$KEXT/Contents/Resources/rtl8192eefw.bin"

# A library that exports a needed symbol but is absent from
# OSBundleLibraries makes AuxKC staging fail with "Failed to bind ...".
"$SCRIPT_DIR/tools/check-kext-libs.sh" "$KEXT" || {
    echo "error: $KEXT cannot be staged; fix OSBundleLibraries" >&2
    exit 1
}

echo ""
echo "Built: $KEXT"
echo "Stage: $STAGE (0 = load-only, 13 = full bring-up)"
file "$KEXT/Contents/MacOS/RTL8192EEAirport"
echo ""
echo "Validate with:"
echo "  plutil -lint $KEXT/Contents/Info.plist"
echo "  kmutil print-diagnostics -p $KEXT --no-resolve-dependencies"
