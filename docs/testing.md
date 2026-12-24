# Testing

`ctest` runs nine test registrations (the table lists the main ones):

| Test | Covers |
|---|---|
| `test_extraction`, `test_verify` | live-file extraction through a fake process runner; structural verification |
| `test_records` | manifest round trip with awkward names, index tamper detection, path safety, restore regex (checked with `std::regex`) |
| `test_scan_options` | option validation |
| `test_engine` | superblock selection, chunk map, scan, DUP fallback, lost leaf, loops, refusals, block index torn/corrupt, catalog |
| `test_recovery` | tier rules, extent decoding, backup roots, old-root recovery, stale-leaf sweep, checksums, zlib, bit rot, damaged and overwritten roots, generation selection, sweep budget, byte-exact extraction, record file, a truncated file with its earlier version, a symbolic link and an extended attribute |
| `test_gui_api` | GuiApi scan/recover/load, cancellation, JobRunner callbacks including one that re-enters the runner (this hangs on the original job runner); audit, seal, signed seal (valid, wrong key, altered signature, unsigned reseal), compare |
| `test_vmdk` | VMDK: monolithic sparse, flat, split and ZERO extents, stream-optimized (zlib and raw deflate), delta chains (found by CID, layers, explicit and wrong parents), refusals (SESPARSE, VMFS, COWD, `..`, absolute names, non-zero FLAT offset, text-mode damage), a btrfs image read back byte for byte |
| `test_image_source` | raw, E01 and VDI containers, partition tables, windows; VDI chains: fall-through, discarded blocks, three layers, layer choice, missing, moved and wrong parents, a loop |
| `cli_e2e` | the CLI on synthetic images, in plain CMake script form (portable): scan, status, ls, report, strict options, exit codes, dry run, recovery with all flags |

Verified here: GCC and Clang builds with `-Werror`; all tests pass with ASan+UBSan. On Windows, all nine CTest registrations pass with MSVC and the Qt-free CLI/GUI API builds.

## Limits

- Images are synthetic: `tests/support/synthetic_image.h` (live tree) and `recovery_image.h` (old roots, stale leaves, data). The builders and the reader share the layout table in `ondisk.h`, so a misreading of the Btrfs format common to both would not be caught. The superblock backup-root layout and the extent/csum item layouts are the main things to check against `mkfs.btrfs` images.
- zstd and LZO paths are compiled only when their libraries exist; they were **not** exercised here (only zlib).
- `btrfs restore` is replaced by fake tools; real integration is untested.
- Block devices and the mounted-device refusal were not tested against real devices.
- The Qt GUI is not exercised by an automated test and cannot be compiled in the sandbox these tests ran in (no Qt there); the GUI changes of the last pass were compiled and run only by the maintainer's builds. Real Qt GUI interaction, real-image recovery and real MSI/NSIS installation remain untested.
