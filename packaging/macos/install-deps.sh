#!/bin/sh
# macOS build dependencies through Homebrew. macOS has not been built or tested for this
# project; this list is what the code needs, not a verified build recipe.
set -eu
brew install cmake ninja pkg-config openssl@3 sqlite zlib zstd lzo qt@6
echo "Configure with: cmake -S . -B build -DOPENSSL_ROOT_DIR=\$(brew --prefix openssl@3) -DCMAKE_PREFIX_PATH=\$(brew --prefix qt@6)"
