#!/usr/bin/env bash
# Build twitch-viewer-<version>-macos-<arm64|x86_64>.dmg on this Mac's architecture.
# Needs Homebrew (the release workflow runs it on GitHub's macOS runners):
#   brew install cmake pkgconf glfw mpv webp freetype openssl@3
#
#   packaging/macos/build-macos.sh 0.1.0
set -euo pipefail

VERSION=${1:?usage: build-macos.sh VERSION}
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
ARCH=$(uname -m)
cd "$ROOT"

# mpv's pkg-config file needs some of Homebrew's "keg-only" libraries (libarchive, ...), which are not on
# pkg-config's default path. Add them all, except curl: the app uses macOS's own libcurl.
for pc in "$(brew --prefix)"/opt/*/lib/pkgconfig; do
  case "$pc" in */opt/curl/*) continue ;; esac
  PKG_CONFIG_PATH="${PKG_CONFIG_PATH:+$PKG_CONFIG_PATH:}$pc"
done
export PKG_CONFIG_PATH

cmake -S . -B build-macos -DCMAKE_BUILD_TYPE=Release -DOPENSSL_ROOT_DIR="$(brew --prefix openssl@3)"
cmake --build build-macos -j"$(sysctl -n hw.ncpu)"

# Work on a fresh copy, so nothing from an earlier run ends up in the download.
STAGE=$(mktemp -d "${TMPDIR:-/tmp}/twitch-viewer-dmg.XXXXXX")
APP="$STAGE/Twitch Viewer.app"
cp -R "build-macos/Twitch Viewer.app" "$APP"
python3 "$ROOT/packaging/macos/bundle-dylibs.py" "$APP"

# The copy must start without Homebrew's libraries on the search path.
DYLD_LIBRARY_PATH= "$APP/Contents/MacOS/Twitch Viewer" --version
if otool -L "$APP/Contents/MacOS/Twitch Viewer" "$APP"/Contents/Frameworks/* | grep -E "$(brew --prefix)|/usr/local/(opt|Cellar)"; then
  echo "the app still references Homebrew libraries (above)" >&2
  exit 1
fi

cp LICENSE "$STAGE/LICENSE.txt"
ln -s /Applications "$STAGE/Applications"
OUT="twitch-viewer-$VERSION-macos-$ARCH.dmg"
# hdiutil sometimes fails with "Resource busy" on CI machines; try a few times.
for attempt in 1 2 3 4 5; do
  if hdiutil create -volname "Twitch Viewer" -srcfolder "$STAGE" -ov -format UDZO "$ROOT/$OUT"; then break; fi
  if [[ $attempt == 5 ]]; then exit 1; fi
  sleep $((attempt * 5))
done
echo "built $ROOT/$OUT"
