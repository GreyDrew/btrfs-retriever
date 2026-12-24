<p align="center"><img src="docs/assets/banner.svg" alt="btrfs-retriever" width="100%"></p>

<p align="center"><img src="docs/assets/tags.svg" alt="Filesystem: Btrfs · Status: beta · C++23 · License: MIT"></p>

> A full-design version of this page is in [`docs/index.html`](docs/index.html) (GitHub strips the styling from a README, so the banner above is an image).

## Operational Overview

**btrfs-retriever** reads Btrfs metadata directly (superblocks, chunk map, tree blocks) to list files and to recover **deleted** ones from older tree roots, grading every result with an evidence tier (T1 strongest, T5 weakest). The image is opened read-only and is never modified. It has a CLI, a Qt 6 GUI and a C++ library.

> Recovery on Btrfs is best effort: freed blocks are reused, so what survives depends on how long ago the file was deleted and how busy the filesystem was. Work from copies and keep the original media untouched.

## Status

- **Tested here (Linux, GCC and Clang, with and without ASan/UBSan):** the record library, the engine, the recovery engine, the CLI and the Qt-free GUI API, against **synthetic images** built by an independent writer in `tests/support/`.
- **Verified:** on Windows with MSVC 18, the CLI, Qt-free GUI API, synthetic-image engine and all nine CTest suites pass; the Qt GUI also builds successfully.
- **Not tested:** images made by `mkfs.btrfs`; images from real, damaged disks; VDI and VMDK files, snapshot chains included, written by VirtualBox or VMware themselves (the reader is checked against the format descriptions and a test writer; compare a chain's `hash --full` with a `VBoxManage clonemedium` flattened copy before relying on it); extraction through a real `btrfs restore`; block devices; zstd and LZO decompression (the sandbox had no headers for them, only zlib was exercised); a real Windows MSI/NSIS installation wizard; real Qt GUI interaction; the CI workflow. Subvolume names come from ROOT_BACKREF records and are checked on synthetic images only.
- The synthetic builder and the reader share one layout table (`src/core/metadata/ondisk.h`), so a misreading of the Btrfs format common to both would not be caught. The backup-root layout in particular was written from the on-disk format as recalled and checked only by its size arithmetic (4 x 168 bytes ending at offset 0xdcb, 565 bytes of padding). Validate against real images before relying on any result.
- Deleted-file recovery is best effort. Btrfs reuses freed blocks, so what survives depends on how long ago the file was deleted and how busy the filesystem was.

## Capabilities

| Step | Command | What happens |
|---|---|---|
| Inspect | `info` | Every superblock copy, which was chosen and why, the chunk map, the roots, the VDI chain if any |
| Index | `scan` | Identifies the image (quick fingerprint, or `--hash full`), lists live files, writes the run directory |
| Extract live files | `extract` | Calls `btrfs restore` once per file |
| Recover deleted files | `recover` | Reads older roots from the superblock's backup slots, optionally snapshots and a sweep of metadata for stale leaves, rates each file, writes it to `recovered/T<n>/` |
| Audit | `audit` | Lists superblock, backup-root and root-tree inconsistencies and the count of unlinked (orphan) inodes, as observations with no tamper verdict |
| Compare, seal, batch | `diff`, `seal`, `batch` | Compare two runs; record and verify SHA-256 digests of a run, optionally signed with Ed25519 (`keygen`, `seal --key`, `seal --verify --pubkey`); scan many images |
| Check | `verify`, `status`, `ls`, `report` | Structural check, run summary, listings, CSV/JSON views |

Images: raw files, MBR/GPT disks, E01, VirtualBox VDI and VMware VMDK, including snapshot chains with `--parent FILE` and `--layer N`; see `docs/images.md`.

**Subvolumes.** A run reads one subvolume tree. On a typical Linux install `/home`, `/var` and others are separate subvolumes, so deleted personal files are not in the same tree as the system. `scan` and `recover` list the subvolumes (with names read from the filesystem) and take `--root ID`. A top-level tree holding a single subvolume (the usual `@`) is followed automatically.

**GUI.** `btrfs-retriever` (optional, needs Qt 6): open an image, choose the volume (and the snapshot layer of a VDI chain), then Scan or Recover. Each job creates its own run folder inside a workspace folder you pick. A welcome page lists recent runs; images and run folders can be dropped on the window. The results table (tier, path, kind, size, modified, source, generation, saved) opens when a recovery finishes and exports to CSV. Tools: Audit Image, Seal Run (optionally signed), Verify Seal, Compare Runs, New Signing Key. Themes: Dark, Light and Forest (`src/gui/theme.cpp`); names and links in `src/gui/branding.hpp`. Help has an update check and a Support page.

See `docs/recovery.md` for how recovery works and `docs/confidence.md` for what the tiers mean.

## Scope

- Input: a regular file or an unmounted block device, opened read-only. A mounted device is refused.
- Supported: single-device filesystems, `single` and `DUP` profiles, crc32c checksums.
- Refused with exit 3: other RAID profiles, multi-device, RAID56, zoned, extent-tree-v2, raid-stripe-tree, unknown incompat flags, other checksum types.
- Never writes to the input and never repairs it.

## Quick Start

```
bfr-cli scan    --run run-01 disk.img
bfr-cli recover --run run-01 --all-generations --find-deleted --dry-run
bfr-cli recover --run run-01 --all-generations --find-deleted
bfr-cli ls      --run run-01 --deleted --min-confidence T2
bfr-cli extract --run run-01
```

`--dry-run` rates everything and writes nothing. Full reference: `docs/cli.md`. Exit codes: 0 success; 2 usage; 3 unsupported input; 4 input unusable or unsafe; 5 partial, unverified, damaged or conflicting results; 6 internal or I/O error.

## Raw Data Preview

The Btrfs magic string sits 64 bytes into the primary superblock, which starts at 64 KiB:

```
00010040  5F 42 48 52 66 53 5F 4D   _BHRfS_M
```

## Build

Dependencies per platform: `packaging/dependencies.md` (scripts in `packaging/linux`, `packaging/macos`, `packaging/windows`).

```
cmake --preset cli && cmake --build --preset cli && ctest --preset cli
```

Options: `BTRFS_RETRIEVER_BUILD_TESTS` (ON), `BTRFS_RETRIEVER_WERROR` (OFF), `BTRFS_RETRIEVER_SANITIZE` (OFF), `BTRFS_RETRIEVER_BUILD_GUI` (OFF, needs Qt 6), `BTRFS_RETRIEVER_INSTALL_LIBRARY` (OFF). `btrfs-progs` must be on `PATH` for `extract`. Packages and the combined download: `docs/build.md`.

## Roadmap

- [x] Superblock, chunk map, root tree and file enumeration
- [x] Deleted-file recovery with evidence tiers
- [x] VDI snapshot chains (synthetic images only) and Ed25519-signed seals
- [x] VMDK snapshot chains (synthetic images only)
- [ ] QCOW2
- [x] Extended attributes (recorded), symlinks (as `.symlink` text files), earlier file versions from stale leaves
- [ ] Validation against images from real disks

## Support

Free to use. If it recovered something that mattered: [Ko-fi](https://ko-fi.com/greydrew) · [GitHub Sponsors](https://github.com/sponsors/GreyDrew) · [more ways to give](https://sceneitnow.org/support)

## License

MIT, see [`LICENSE`](LICENSE).

<p><img src="docs/assets/signature.svg" alt="Signed G.Drew, Theophelus Chirambiwa, author" width="100%"></p>
