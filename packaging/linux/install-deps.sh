#!/bin/sh
# Installs the build dependencies on the common Linux families (run with sudo/root).
# Package names are from each distribution's usual naming and have not been run on every
# distribution; if one is not found, the lists in packaging/dependencies.md name what is needed.
# GUI=0 skips Qt.
set -eu
GUI="${GUI:-1}"
if command -v apt-get >/dev/null 2>&1; then
  pkgs="build-essential cmake ninja-build pkg-config libssl-dev libsqlite3-dev zlib1g-dev libzstd-dev liblzo2-dev btrfs-progs"
  [ "$GUI" = 1 ] && pkgs="$pkgs qt6-base-dev libgl1-mesa-dev"
  apt-get update && apt-get install -y $pkgs
elif command -v dnf >/dev/null 2>&1; then
  pkgs="gcc-c++ cmake ninja-build pkgconf-pkg-config openssl-devel sqlite-devel zlib-devel libzstd-devel lzo-devel btrfs-progs"
  [ "$GUI" = 1 ] && pkgs="$pkgs qt6-qtbase-devel mesa-libGL-devel"
  dnf install -y $pkgs
elif command -v pacman >/dev/null 2>&1; then
  pkgs="base-devel cmake ninja openssl sqlite zlib zstd lzo btrfs-progs"
  [ "$GUI" = 1 ] && pkgs="$pkgs qt6-base"
  pacman -S --needed --noconfirm $pkgs
elif command -v zypper >/dev/null 2>&1; then
  pkgs="gcc-c++ cmake ninja pkg-config libopenssl-devel sqlite3-devel zlib-devel libzstd-devel lzo-devel btrfs-progs"
  [ "$GUI" = 1 ] && pkgs="$pkgs qt6-base-devel"
  zypper install -y $pkgs
else
  echo "No supported package manager found (apt, dnf, pacman, zypper). See packaging/dependencies.md." >&2
  exit 2
fi
