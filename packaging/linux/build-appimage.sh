#!/usr/bin/env bash
# Build an AppImage on Linux (run on a Linux host).
# Prereqs: cmake ninja-build pkg-config libssl-dev libsqlite3-dev qt6-base-dev
#          plus linuxdeploy + linuxdeploy-plugin-qt (or linuxdeployqt) in PATH.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
BUILD="$ROOT/build-appimage"
APPDIR="$ROOT/build-appimage/AppDir"

cmake -S "$ROOT" -B "$BUILD" -G Ninja -DCMAKE_BUILD_TYPE=Release -DBTRFS_RETRIEVER_BUILD_GUI=ON -DCMAKE_INSTALL_PREFIX=/usr
cmake --build "$BUILD"
DESTDIR="$APPDIR" cmake --install "$BUILD"

# Bundle Qt/runtime deps into AppDir and produce AppImage
export QMAKE="${QMAKE:-$(command -v qmake6 || true)}"
if command -v linuxdeploy >/dev/null 2>&1; then
  linuxdeploy --appdir "$APPDIR" -e "$APPDIR/usr/bin/btrfs-retriever" -d "$APPDIR/usr/share/applications/btrfs-retriever.desktop" -i "$APPDIR/usr/share/icons/hicolor/256x256/apps/btrfs-retriever.png" --plugin qt --output appimage
elif command -v linuxdeployqt >/dev/null 2>&1; then
  linuxdeployqt "$APPDIR/usr/share/applications/btrfs-retriever.desktop" -appimage
else
  echo "Install linuxdeploy (+ linuxdeploy-plugin-qt) or linuxdeployqt to produce the AppImage." >&2
  echo "AppDir prepared at: $APPDIR" >&2
  exit 2
fi