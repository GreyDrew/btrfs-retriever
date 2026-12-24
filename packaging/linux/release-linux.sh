#!/usr/bin/env bash
# Build, test and package on Linux in one go: .tar.gz, .deb and (if rpmbuild exists) .rpm.
#
#   GUI=1 packaging/linux/release-linux.sh          # with the Qt GUI (needs Qt 6 dev packages)
#   GUI=0 packaging/linux/release-linux.sh          # command-line tools only
#
# Optional environment:
#   OUT=dist-linux     where the packages and SHA256SUMS end up
#   UPDATE_CHECK=ON    GUI update check (OFF removes it)
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
GUI="${GUI:-1}"
OUT="${OUT:-$ROOT/dist-linux}"
UPDATE_CHECK="${UPDATE_CHECK:-ON}"
BUILD="$ROOT/build-release"

gui_flag=OFF; [ "$GUI" = 1 ] && gui_flag=ON
gens="TGZ;DEB"
if command -v rpmbuild >/dev/null 2>&1; then gens="$gens;RPM"; else echo "note: rpmbuild not found, skipping the .rpm (apt/dnf install rpm / rpm-build)"; fi

rm -rf "$BUILD" "$OUT"
cmake -S "$ROOT" -B "$BUILD" -G Ninja -DCMAKE_BUILD_TYPE=Release \
      -DBTRFS_RETRIEVER_BUILD_GUI="$gui_flag" -DBTRFS_RETRIEVER_UPDATE_CHECK="$UPDATE_CHECK" \
      -DBTRFS_RETRIEVER_WERROR=OFF
cmake --build "$BUILD"
(cd "$BUILD" && ctest --output-on-failure)

mkdir -p "$OUT"
(cd "$BUILD" && cpack -G "$gens" && cp -v ./*.tar.gz ./*.deb ./*.rpm "$OUT"/ 2>/dev/null || true)
(cd "$OUT" && sha256sum -- * > SHA256SUMS && cat SHA256SUMS)

echo "--- sanity ---"
"$BUILD/bfr-cli" --version
for f in "$OUT"/*.deb; do [ -e "$f" ] && dpkg-deb -c "$f" | awk '{print $6}' | grep -E 'bin/' ; done
echo "done: $OUT"
