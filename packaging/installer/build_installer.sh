#!/usr/bin/env bash
# Builds the custom installer, locally, with no extra tool:
#
#   ./packaging/installer/build_installer.sh
#
# Steps: pack the built programs into a compressed payload (packer.cpp + lz.h),
# embed that payload as a resource (windres), then compile the installer itself
# (Installer.cpp) into build/Renderbud-Setup.exe. Needs the MSYS2 UCRT64 toolchain
# on PATH and a finished `cmake --build build`.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
HERE="$(cd "$(dirname "$0")" && pwd)"
BUILD="${APEX_BUILD_DIR:-$ROOT/build}"
CXX="${CXX:-g++}"
WINDRES="${WINDRES:-windres}"

APPS=(Renderbud RenderbudEditor RenderbudDrive RenderbudPlatformer RenderbudAimTrainer RenderbudShow ApexSceneCheck apex)

for app in "${APPS[@]}"; do
  if [ ! -f "$BUILD/$app.exe" ]; then
    echo "missing $BUILD/$app.exe: run cmake --build build first" >&2
    exit 1
  fi
done

echo "1/3 packer"
"$CXX" -std=c++20 -O2 -o "$BUILD/packer.exe" "$HERE/packer.cpp"

echo "2/3 payload"
items=()
for app in "${APPS[@]}"; do
  items+=("$app.exe=$BUILD/$app.exe")
done
# Version marker read by the auto-update: the full commit SHA on CI, "local"
# for a hand-built installer.
printf '%s\n' "${APEX_BUILD_ID:-local}" > "$BUILD/version.txt"
items+=("version.txt=$BUILD/version.txt")
items+=("README.md=$ROOT/README.md")
items+=("Renderbud/__init__.py=$ROOT/Renderbud/__init__.py")
items+=("Renderbud/deformation.py=$ROOT/Renderbud/deformation.py")
items+=("assets/runtime_character.apxb=$ROOT/assets/runtime_character.apxb")
items+=("assets/runtime_crate.apxb=$ROOT/assets/runtime_crate.apxb")
"$BUILD/packer.exe" "$BUILD/payload.apxb" "${items[@]}"

echo "3/3 installer"
"$WINDRES" -I "$BUILD" -I "$ROOT/src/platform" -O coff -o "$BUILD/installer_res.o" \
  "$HERE/installer.rc"
# -mwindows: the setup opens its own window, never a console.
"$CXX" -std=c++20 -O2 -municode -mwindows -static -o "$BUILD/Renderbud-Setup.exe" \
  "$HERE/Installer.cpp" "$BUILD/installer_res.o" \
  -lgdi32 -luser32 -ladvapi32 -lshell32 -lshlwapi -lole32 -luuid

rm -f "$BUILD/packer.exe" "$BUILD/installer_res.o"
echo "installer: $BUILD/Renderbud-Setup.exe ($(du -h "$BUILD/Renderbud-Setup.exe" | cut -f1))"
