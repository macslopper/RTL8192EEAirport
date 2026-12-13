#!/bin/bash
# Build RTL8192EEAirport.kext for macOS 26 (Tahoe) x86_64.
#
# Usage: ./build.sh [--clean] [--debug] [--fetch-sdk] [--help]
#   --debug      enable verbose per-packet diagnostic logging (-DRTL8192EE_DEBUG)
#   --fetch-sdk  clone MacKernelSDK into ./MacKernelSDK if missing, then build
#   --clean      remove build output directory
#   --help       show this help
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
BUILD="$SCRIPT_DIR/build"
KEXT="$BUILD/RTL8192EEAirport.kext"
FW_BIN="$SCRIPT_DIR/firmware/rtl8192eefw.bin"
DEBUG_LOG=0
FETCH_SDK=0

usage() {
  sed -n '2,8p' "$0" | sed 's/^# \{0,1\}//'
  exit 0
}

while [ $# -gt 0 ]; do
  case "$1" in
    --clean)
      rm -rf "$BUILD"
      echo "cleaned $BUILD"
      exit 0
      ;;
    --debug)
      DEBUG_LOG=1
      shift
      ;;
    --fetch-sdk)
      FETCH_SDK=1
      shift
      ;;
    -h|--help)
      usage
      ;;
    *)
      echo "error: unknown argument '$1' (run $0 --help)" >&2
      exit 1
      ;;
  esac
done

find_sdk() {
  local candidate
  for candidate in \
    "${MACKERNELSDK:-}" \
    "$SCRIPT_DIR/MacKernelSDK" \
    "$SCRIPT_DIR/../MacKernelSDK" \
    "$HOME/Desktop/MacKernelSDK"; do
    if [ -n "$candidate" ] && [ -d "$candidate/Headers" ]; then
      echo "$candidate"
      return 0
    fi
  done
  return 1
}

SDK_DIR="$(find_sdk || true)"
if [ -z "$SDK_DIR" ] && [ "$FETCH_SDK" -eq 1 ]; then
  echo "Cloning acidanthera/MacKernelSDK into $SCRIPT_DIR/MacKernelSDK..."
  git clone --depth 1 https://github.com/acidanthera/MacKernelSDK.git "$SCRIPT_DIR/MacKernelSDK"
  SDK_DIR="$SCRIPT_DIR/MacKernelSDK"
fi

if [ -z "$SDK_DIR" ] || [ ! -d "$SDK_DIR/Headers" ]; then
  echo "ERROR: MacKernelSDK not found." >&2
  echo "Run './build.sh --fetch-sdk' or set MACKERNELSDK=/path/to/MacKernelSDK" >&2
  exit 1
fi

if [ ! -f "$FW_BIN" ]; then
  echo "ERROR: firmware not found at $FW_BIN" >&2
  exit 1
fi

SDKROOT="$(xcrun --sdk macosx --show-sdk-path)"
echo "SDKROOT=$SDKROOT"
echo "MacKernelSDK=$SDK_DIR"

if [ -e "$KEXT" ] && [ ! -O "$KEXT" ]; then
  echo "error: $KEXT is owned by $(stat -f '%Su' "$KEXT"), not by you" >&2
  echo "       one-time fix: sudo chown -R $(id -u):$(id -g) \"$BUILD\"" >&2
  exit 1
fi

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

kern_return_t RTL8192EEAirport_kmod_start(kmod_info_t *ki, void *data) {
    (void)ki; (void)data;
    return KERN_SUCCESS;
}

kern_return_t RTL8192EEAirport_kmod_stop(kmod_info_t *ki, void *data) {
    (void)ki; (void)data;
    return KERN_SUCCESS;
}

__private_extern__ int _kext_apple_cc = __APPLE_CC__;

KMOD_EXPLICIT_DECL($BUNDLE_ID, "$BUNDLE_VER", RTL8192EEAirport_kmod_start, RTL8192EEAirport_kmod_stop)
EOF

COMMON_FLAGS=(
  -arch x86_64
  -mkernel
  -nostdinc
  -isysroot "$SDKROOT"
  -I"$SDK_DIR/Headers"
  -I"$SCRIPT_DIR"
  -I"$SCRIPT_DIR/native/include"
  -DKERNEL -DKERNEL_PRIVATE -DDRIVER_PRIVATE -DAPPLE -DNeXT
  -D__PRIVATE_SPI__
  -DRTL8192EE_NATIVE
  -DRTL8192EE=RTL8192EEAirport
  -DRTL8192EEUserClient=RTL8192EEAirportUserClient
  -D__IO80211_TARGET=__MAC_11_0
  -fno-common -fno-builtin -fno-stack-protector
  -O2 -Wall -Wextra -Wno-unused-parameter
)
if [ "$DEBUG_LOG" -eq 1 ]; then
  COMMON_FLAGS+=(-DRTL8192EE_DEBUG)
fi

CFLAGS=("${COMMON_FLAGS[@]}" -std=gnu11)
CXXFLAGS=(
  "${COMMON_FLAGS[@]}"
  -fapple-kext -fno-exceptions -fno-rtti
  -std=gnu++14 -Wno-invalid-offsetof -Wno-inconsistent-missing-override
)

echo "Compiling RTL8192EE.cpp..."
clang++ "${CXXFLAGS[@]}" -c "$SCRIPT_DIR/RTL8192EE.cpp" -o "$BUILD/RTL8192EE.o"
echo "Compiling RTL8192EE_wpa.cpp..."
clang++ "${CXXFLAGS[@]}" -c "$SCRIPT_DIR/RTL8192EE_wpa.cpp" -o "$BUILD/RTL8192EE_wpa.o"
echo "Compiling RTL8192EE_tables.cpp..."
clang++ "${CXXFLAGS[@]}" -c "$SCRIPT_DIR/RTL8192EE_tables.cpp" -o "$BUILD/RTL8192EE_tables.o"
echo "Compiling RTL8192EEUserClient.cpp..."
clang++ "${CXXFLAGS[@]}" -c "$SCRIPT_DIR/RTL8192EEUserClient.cpp" -o "$BUILD/RTL8192EEUserClient.o"
echo "Compiling native/RTL8192EEAirport.cpp..."
clang++ "${CXXFLAGS[@]}" -c "$SCRIPT_DIR/native/RTL8192EEAirport.cpp" -o "$BUILD/RTL8192EEAirport.o"
echo "Compiling FirmwareEmbedded.cpp..."
clang++ "${CXXFLAGS[@]}" -c "$BUILD/FirmwareEmbedded.cpp" -o "$BUILD/FirmwareEmbedded.o"
echo "Compiling kmod_info.c..."
clang "${CFLAGS[@]}" -c "$BUILD/kmod_info.c" -o "$BUILD/kmod_info.o"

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
cp "$FW_BIN" "$KEXT/Contents/Resources/rtl8192eefw.bin"

plutil -lint "$KEXT/Contents/Info.plist"
"$SCRIPT_DIR/tools/check-kext-libs.sh" "$KEXT" || {
  echo "error: $KEXT cannot be staged; fix OSBundleLibraries" >&2
  exit 1
}

echo ""
echo "Built: $KEXT"
file "$KEXT/Contents/MacOS/RTL8192EEAirport"
echo ""
echo "Next steps:"
echo "  1. sudo ./install.sh stage"
echo "  2. Reboot macOS"
echo "  3. sudo ./install.sh load"
