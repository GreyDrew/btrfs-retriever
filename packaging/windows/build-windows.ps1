# Windows build + package (PowerShell). Needs: Visual Studio 2022 Build Tools, CMake, Ninja,
# vcpkg (openssl, sqlite3, zlib, zstd) and, for the GUI, Qt 6 (set QT_ROOT to its MSVC prefix).
# Untested on the machine this script was written on; check the paths before relying on it.
$ErrorActionPreference = "Stop"
$vcpkg = $env:VCPKG_ROOT
if (-not $vcpkg) { throw "Set VCPKG_ROOT to your vcpkg checkout" }
$gui = if ($env:QT_ROOT) { "ON" } else { "OFF" }
$prefix = if ($env:QT_ROOT) { "-DCMAKE_PREFIX_PATH=$($env:QT_ROOT)" } else { "" }

cmake -S . -B build-windows -G Ninja -DCMAKE_BUILD_TYPE=Release `
  "-DCMAKE_TOOLCHAIN_FILE=$vcpkg/scripts/buildsystems/vcpkg.cmake" `
  -DBTRFS_RETRIEVER_BUILD_GUI=$gui $prefix
cmake --build build-windows
Push-Location build-windows
cpack -G ZIP
cpack -G NSIS
if ((Get-Command candle -ErrorAction SilentlyContinue) -or (Get-Command wix -ErrorAction SilentlyContinue)) { cpack -G WIX } else { Write-Warning "WiX Toolset not found: skipping the .msi" }
Pop-Location
