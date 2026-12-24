#!/bin/sh
set -eu
# Linux (Debian/Ubuntu) build + package
# Prereqs: sudo apt-get install -y build-essential cmake ninja-build pkg-config libssl-dev libsqlite3-dev qt6-base-dev qt6-base-dev-tools

cmake -S . -B build-linux -G Ninja -DCMAKE_BUILD_TYPE=Release -DBTRFS_RETRIEVER_BUILD_GUI=ON
cmake --build build-linux

# Run tests (CLI/engine)
ctest --test-dir build-linux --output-on-failure

# Packages (.deb/.rpm/.tgz) via CPack
(cd build-linux && cpack -G DEB)
(cd build-linux && cpack -G RPM)
(cd build-linux && cpack -G TGZ)