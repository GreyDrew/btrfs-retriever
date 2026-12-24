# Dependencies

What is needed to build, and what the installed program needs at run time.

| | Required | Optional |
|---|---|---|
| Build, all platforms | CMake 3.20+, a C++23 compiler, OpenSSL (libcrypto), SQLite3, Threads | zlib, zstd, LZO (recovery of compressed files; E01 compressed chunks need zlib) |
| GUI | Qt 6 Widgets, Core, Network | |
| Installers | | CPack generators: Linux DEB, RPM, TGZ; Windows NSIS (.exe), WiX Toolset v3 (.msi), ZIP |
| Run time | the libraries above (shared builds) | `btrfs-progs` on `PATH` for `extract` only |

Compiler baseline: the project sets C++23 and provides build presets for GCC, Clang and MSVC 18. Platform validation milestones are tracked in `docs/testing.md`.

## Linux

`packaging/linux/install-deps.sh` (run as root; `GUI=0` skips Qt) handles apt, dnf, pacman and zypper. The package names it uses:

| Family | Packages |
|---|---|
| Debian, Ubuntu | `build-essential cmake ninja-build pkg-config libssl-dev libsqlite3-dev zlib1g-dev libzstd-dev liblzo2-dev btrfs-progs` + `qt6-base-dev libgl1-mesa-dev` |
| Fedora, RHEL | `gcc-c++ cmake ninja-build pkgconf-pkg-config openssl-devel sqlite-devel zlib-devel libzstd-devel lzo-devel btrfs-progs` + `qt6-qtbase-devel mesa-libGL-devel` |
| Arch | `base-devel cmake ninja openssl sqlite zlib zstd lzo btrfs-progs` + `qt6-base` |
| openSUSE | `gcc-c++ cmake ninja pkg-config libopenssl-devel sqlite3-devel zlib-devel libzstd-devel lzo-devel btrfs-progs` + `qt6-base-devel` |

The `.deb` and `.rpm` list `btrfs-progs` as recommended/suggested, and the `.deb` computes its shared-library dependencies automatically. The AppImage script additionally needs `linuxdeploy` and its Qt plugin.

## Windows

Set `VCPKG_ROOT` to the vcpkg checkout and run `packaging/windows/install-deps.ps1`. It installs the dependencies in the repository's `vcpkg.json` for the `x64-windows` triplet, including Qt and the optional compression libraries, using the manifest's pinned baseline. Installers use NSIS for the `.exe` and WiX Toolset v3 for the `.msi`; signing can be added as part of release packaging.

## macOS

`packaging/macos/install-deps.sh` (Homebrew): `cmake ninja pkg-config openssl@3 sqlite zlib zstd lzo qt@6`. The helper provides a reproducible dependency setup; macOS build and packaging are future platform-validation milestones. `extract` needs `btrfs-progs`, which has no macOS package.

For the current build and release-validation status, see `docs/testing.md`.
