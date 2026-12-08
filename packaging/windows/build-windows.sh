#!/usr/bin/env bash
# Build the Windows release folder: twitch-viewer.exe plus every MSYS2 DLL it needs.
# Run in an MSYS2 UCRT64 shell (the release workflow does). Packages needed:
#   pacman -S --needed mingw-w64-ucrt-x86_64-{gcc,cmake,ninja,pkgconf,glfw,mpv,curl,libwebp,openssl,freetype}
#
#   packaging/windows/build-windows.sh 0.1.0
#
# Prints the folder it made (dist/twitch-viewer-<version>-windows-x64); installer.iss and the zip step use it.
set -euo pipefail

VERSION=${1:?usage: build-windows.sh VERSION}
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
cd "$ROOT"

cmake -S . -B build-windows -G Ninja -DCMAKE_BUILD_TYPE=Release >&2
cmake --build build-windows >&2

NAME="twitch-viewer-$VERSION-windows-x64"
mkdir -p dist
# A fresh folder every run, so no DLL from an earlier build is left in it.
STAGE=$(mktemp -d "dist/stage.XXXXXX")
OUT="$STAGE/$NAME"
mkdir -p "$OUT"
cp build-windows/twitch-viewer.exe "$OUT/"
strip "$OUT/twitch-viewer.exe"

# Every DLL the program loads from MSYS2 (ldd follows them recursively; system DLLs live in C:\Windows).
ldd "$OUT/twitch-viewer.exe" | awk '$3 ~ /^\/ucrt64\/bin\// {print $3}' | sort -u | while read -r dll; do
  cp "$dll" "$OUT/"
done
if ! ls "$OUT"/libmpv-*.dll >/dev/null 2>&1; then
  echo "libmpv was not found next to the program; the DLL list is incomplete" >&2
  exit 1
fi

cp LICENSE "$OUT/LICENSE.txt"
cp THIRD_PARTY_NOTICES.md "$OUT/THIRD_PARTY_NOTICES.txt"
cat > "$OUT/README.txt" <<EOF
Twitch Viewer $VERSION
https://github.com/txj-xyz/twitch-viewer

Run twitch-viewer.exe. Settings are saved in %APPDATA%\\twitch-viewer.
Keep the .dll files next to the program: it needs them.
EOF

echo "$ROOT/$OUT"
