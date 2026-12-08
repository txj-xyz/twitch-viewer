#!/usr/bin/env bash
# Build twitch-viewer-<version>-x86_64.AppImage. Meant for Ubuntu 24.04 (the release workflow runs it);
# the AppImage then runs on distros with glibc 2.39 or newer.
#
#   packaging/appimage/build-appimage.sh 0.1.0
#
# Needs: build-essential cmake pkg-config, the -dev packages listed in .github/workflows/release.yml,
# and sudo (to install GLFW 3.4 to /usr/local; Ubuntu's GLFW 3.3 lacks glfwGetPlatform).
set -euo pipefail

VERSION=${1:?usage: build-appimage.sh VERSION}
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
WORK=${WORK:-$ROOT/build-appimage}
GLFW_VERSION=3.4
mkdir -p "$WORK"
cd "$WORK"

if ! pkg-config --atleast-version=$GLFW_VERSION glfw3 2>/dev/null; then
  echo "::group::GLFW $GLFW_VERSION"
  curl -fsSL -o glfw.tar.gz "https://github.com/glfw/glfw/archive/refs/tags/$GLFW_VERSION.tar.gz"
  tar xf glfw.tar.gz
  cmake -S "glfw-$GLFW_VERSION" -B glfw-build -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=ON \
    -DGLFW_BUILD_EXAMPLES=OFF -DGLFW_BUILD_TESTS=OFF -DGLFW_BUILD_DOCS=OFF
  cmake --build glfw-build -j"$(nproc)"
  sudo cmake --install glfw-build
  sudo ldconfig
  echo "::endgroup::"
fi

echo "::group::twitch-viewer"
cmake -S "$ROOT" -B app-build -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr
cmake --build app-build -j"$(nproc)"
# A fresh AppDir for every run, so nothing from an earlier build ends up in the AppImage.
APPDIR=$(mktemp -d "$WORK/AppDir.XXXXXX")
chmod 755 "$APPDIR"  # mktemp makes it private; AppImages must be readable by every user
DESTDIR="$APPDIR" cmake --install app-build
mkdir -p "$APPDIR/apprun-hooks"
cp "$ROOT/packaging/appimage/apprun-hook.sh" "$APPDIR/apprun-hooks/"
echo "::endgroup::"

echo "::group::linuxdeploy"
if [[ ! -x linuxdeploy ]]; then
  curl -fsSL -o linuxdeploy \
    https://github.com/linuxdeploy/linuxdeploy/releases/download/continuous/linuxdeploy-x86_64.AppImage
  chmod +x linuxdeploy
fi
OUT="twitch-viewer-$VERSION-x86_64.AppImage"
export APPIMAGE_EXTRACT_AND_RUN=1 ARCH=x86_64 LINUXDEPLOY_OUTPUT_VERSION="$VERSION" LDAI_OUTPUT="$OUT" OUTPUT="$OUT"
# Use the host's copies of these: libdecor looks for its plugins in distro-specific folders, and GLib
# must match what the host's GPU drivers (e.g. nvidia-vaapi-driver via GStreamer) were built against.
# Every desktop distro ships them.
EXCLUDE=()
for lib in 'libdecor-0.so*' 'libglib-2.0.so*' 'libgobject-2.0.so*' 'libgio-2.0.so*' 'libgmodule-2.0.so*' \
           'libwayland-*.so*' 'libxkbcommon.so*'; do
  EXCLUDE+=(--exclude-library "$lib")
done
./linuxdeploy --appdir "$APPDIR" "${EXCLUDE[@]}" \
  --executable "$APPDIR/usr/bin/twitch-viewer" \
  --desktop-file "$APPDIR/usr/share/applications/twitch-viewer.desktop" \
  --icon-file "$APPDIR/usr/share/icons/hicolor/256x256/apps/twitch-viewer.png" \
  --output appimage
echo "::endgroup::"

mv -f "$OUT" "$ROOT/"
echo "built $ROOT/$OUT"
