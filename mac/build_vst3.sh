#!/bin/bash
# OB-12 VST3 instrument for macOS (universal arm64 + x86_64): src/ob12_vst3.cpp with the Cocoa panel.
#
# usage: OB12_VST3SDK=<vst3sdk folder> mac/build_vst3.sh <rom folder> [--install] [--no-rom]
#
#   <rom folder>  the decoded firmware, as for mac/build_au.sh.
#   OB12_VST3SDK  a Steinberg VST3 SDK with pluginterfaces and public.sdk, as for tools/build_vst3.bat.
#   --install     also copy the bundle to ~/Library/Audio/Plug-Ins/VST3.
#   --no-rom      leave the firmware out of the bundle: the instrument then reads it from
#                 ~/Library/Application Support/OB12/rom.
#
# Needs only the Command Line Tools. Optional: OB12_SIGN="Developer ID Application: ..." to sign
# for other Macs; without it the bundle is signed ad hoc, which is what this Mac needs to load it.
set -euo pipefail

VERSION="0.10.0"

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/.." && pwd)"
OUT="$ROOT/build/mac-vst3"
INSTALL=0
ROM=1
ROM_IN=""
for arg in "$@"; do
    case "$arg" in
        --install) INSTALL=1 ;;
        --no-rom) ROM=0 ;;
        *) ROM_IN="$arg" ;;
    esac
done
if [ -z "$ROM_IN" ]; then echo "usage: OB12_VST3SDK=<vst3sdk folder> mac/build_vst3.sh <rom folder> [--install] [--no-rom]"; exit 1; fi
ROM_IN="$(cd "$ROM_IN" && pwd)"
SDKV="${OB12_VST3SDK:-}"
for f in pluginterfaces/base/funknown.cpp pluginterfaces/base/coreiids.cpp public.sdk/source/vst/vstinitiids.cpp; do
    [ -n "$SDKV" ] && [ -f "$SDKV/$f" ] || { echo "set OB12_VST3SDK to a Steinberg VST3 SDK (missing: $f)"; exit 1; }
done

say() { printf '\n== %s\n' "$*"; }
CXX="$(xcrun --find clang++ 2>/dev/null || true)"
SDK="$(xcrun --sdk macosx --show-sdk-path 2>/dev/null || true)"
if [ -z "$CXX" ] || [ -z "$SDK" ] || [ ! -d "$SDK/System/Library/Frameworks/AppKit.framework" ]; then
    echo "The Command Line Tools are missing or still installing (no macOS SDK found)."
    echo "Run: xcode-select --install   then wait for the installer to finish, and run this script again."
    exit 1
fi
echo "SDK: $SDK"

say "Firmware"
for f in 12cpu152-CPU-v1.52-FINAL.bin system-parameters.bin boot_152-emergency-boot.bin \
         12dsp111-DSP-v1.11-FINAL.bin presets/12tmbFS.bin presets/12prgFS.bin; do
    [ -f "$ROM_IN/$f" ] || { echo "not in $ROM_IN: $f"; exit 1; }
done
[ -f "$ROM_IN/panel.ob12p" ] || echo "warning: no panel.ob12p, the editor will show a bare panel"
[ -f "$ROM_IN/font_sector.bin" ] || echo "warning: no font_sector.bin, the LCD text will be unreadable"
rm -rf "$OUT"
mkdir -p "$OUT/obj" "$OUT/gen"
ditto "$ROM_IN" "$OUT/rom"
find "$OUT/rom" -name '.DS_Store' -delete
if [ ! -d "$OUT/rom/dsp" ] || [ -z "$(ls "$OUT/rom/dsp" 2>/dev/null)" ]; then
    python3 "$ROOT/tools/ob12_carve.py" "$OUT/rom/12dsp111-DSP-v1.11-FINAL.bin" -o "$OUT/rom/dsp"
fi
python3 "$ROOT/tools/gen_fast.py" "$OUT/rom/dsp" "$OUT/gen/tms_fast.inc"

say "Compile (arm64 + x86_64)"
ARCH="-arch arm64 -arch x86_64 -mmacosx-version-min=11.0 -isysroot $SDK"
CXXFLAGS="$ARCH -std=c++17 -O3 -DNDEBUG -w -fvisibility=hidden -fvisibility-inlines-hidden"
CORE="-I$ROOT/src/shim -I$ROOT/src/f2mc16 -I$ROOT/src -I$OUT/gen -include emu.h"
PLUG="-I$ROOT/src -I$ROOT/mac -I$SDKV"
# The panel's Objective-C classes get their own names: a host may load the Audio Unit as well.
PANEL="-fobjc-arc -DOB12_NO_AU_VIEW -DOB12_PANEL_CLASS=OB12_PanelView_VST3_0A00 -DOB12_LCD_CLASS=OB12_LCDView_VST3_0A00"
"$CXX" $CXXFLAGS $CORE -c "$ROOT/src/f2mc16/f2mc16.cpp"                     -o "$OUT/obj/f2mc16.o" &
"$CXX" $CXXFLAGS $CORE -c "$ROOT/src/tms57070/tms57070.cpp"                 -o "$OUT/obj/tms57070.o" &
"$CXX" $CXXFLAGS $CORE -c "$ROOT/src/ob12_engine.cpp"                       -o "$OUT/obj/ob12_engine.o" &
"$CXX" $CXXFLAGS $PLUG -c "$ROOT/src/ob12_vst3.cpp"                         -o "$OUT/obj/ob12_vst3.o" &
"$CXX" $CXXFLAGS $PLUG -c "$ROOT/mac/ob12_shared.mm"                       -o "$OUT/obj/ob12_shared.o" &
"$CXX" $CXXFLAGS $PLUG $PANEL -c "$ROOT/mac/panel_view_mac.mm"              -o "$OUT/obj/panel_view_mac.o" &
"$CXX" $CXXFLAGS $PLUG -c "$SDKV/pluginterfaces/base/coreiids.cpp"          -o "$OUT/obj/coreiids.o" &
"$CXX" $CXXFLAGS $PLUG -c "$SDKV/pluginterfaces/base/funknown.cpp"          -o "$OUT/obj/funknown.o" &
"$CXX" $CXXFLAGS $PLUG -c "$SDKV/public.sdk/source/vst/vstinitiids.cpp"     -o "$OUT/obj/vstinitiids.o" &
"$CXX" $CXXFLAGS $PLUG -c "$ROOT/tools/vst3_iids.cpp"                       -o "$OUT/obj/iids.o" &
FAIL=0
for job in $(jobs -p); do wait "$job" || FAIL=1; done
[ $FAIL = 0 ] || { echo "compile failed"; exit 1; }

say "Link and bundle"
BUNDLE="$OUT/OB12.vst3"
mkdir -p "$BUNDLE/Contents/MacOS" "$BUNDLE/Contents/Resources"
"$CXX" $ARCH -bundle -o "$BUNDLE/Contents/MacOS/OB12" "$OUT"/obj/*.o \
    -framework AppKit -framework Foundation -framework CoreFoundation -framework CoreGraphics \
    -Wl,-exported_symbol,_GetPluginFactory -Wl,-exported_symbol,_bundleEntry -Wl,-exported_symbol,_bundleExit \
    -Wl,-dead_strip
sed -e "s/@VERSION@/$VERSION/g" "$HERE/Info.vst3.plist.in" > "$BUNDLE/Contents/Info.plist"
printf 'BNDL????' > "$BUNDLE/Contents/PkgInfo"
if [ "$ROM" = 1 ]; then
    ditto "$OUT/rom" "$BUNDLE/Contents/Resources/rom"
    rm -rf "$BUNDLE/Contents/Resources/rom/dsp"   # the build's input only; the engine reads the firmware
fi
codesign --force --sign "${OB12_SIGN:--}" ${OB12_SIGN:+--options runtime --timestamp} "$BUNDLE"
codesign --verify --strict "$BUNDLE" && echo "signed: ${OB12_SIGN:-ad hoc}"
lipo -info "$BUNDLE/Contents/MacOS/OB12"

if [ $INSTALL = 1 ]; then
    say "Install for this user"
    DEST="$HOME/Library/Audio/Plug-Ins/VST3"
    mkdir -p "$DEST"
    rm -rf "$DEST/OB12.vst3"
    ditto "$BUNDLE" "$DEST/OB12.vst3"
    echo "installed: $DEST/OB12.vst3"
fi
say "Done: $BUNDLE"
