# Command-line reference

Options are checked per command: an option a command does not take is a usage error (exit 2), so a typo cannot silently change a run. `--flag VALUE` options may not be abbreviated.

## Exit codes (all commands, `bfr-extract`, `bfr-verify`)

| Code | Meaning |
|---|---|
| 0 | Success |
| 2 | Usage error, unknown option, bad value |
| 3 | Unsupported input (profile, flag, device layout) |
| 4 | Input unusable or unsafe: not an image, mounted, unreadable, run directory on the same device, manifest invalid or from another image, no such backup root, no `recovery.txt` |
| 5 | Finished, but results are partial, unverified, damaged or conflicting |
| 6 | Internal or I/O error |

## bfr-cli

    bfr-cli info    (--image FILE | FILE) [--partition N | --offset BYTES [--length BYTES]]
                       [--parent FILE] [--layer N] [--superblock-offset N]...
    bfr-cli scan    --run DIR (--image FILE | FILE) [--partition N | --offset BYTES [--length BYTES]]
                       [--hash none|quick|full] [--root ID] [--parent FILE] [--layer N]
                       [--superblock-offset N]... [--max-files N] [--no-files] [--no-blocks] [--allow-same-device] [--quiet]
    bfr-cli hash    --run DIR [--quiet]
    bfr-cli ls      --run DIR [--status STATUS] [--deleted] [--min-confidence T1..T5]
                       [--kind deleted|previous|all] [--path P]... [--exclude P]...
    bfr-cli extract --run DIR [--tool PATH] [--allow-overwrite] [--dry-run]
    bfr-cli recover --run DIR [--root ID] [--generation N | --all-generations] [--find-deleted] [--snapshots]
                       [--max-scan BYTES] [--min-confidence T1..T5] [--output-dir DIR]
                       [--kind deleted|previous|all] [--path P]... [--exclude P]...
                       [--superblock-offset N]... [--dry-run] [--no-extract] [--allow-overwrite] [--quiet]
    bfr-cli audit   (--image FILE | FILE) [--partition N | --offset BYTES [--length BYTES]]
                       [--parent FILE] [--layer N]
    bfr-cli diff    --run DIR --other DIR
    bfr-cli seal    --run DIR [--key PRIVATE.pem] [--verify [--pubkey PUBLIC.pem]]
    bfr-cli keygen  --private FILE --public FILE
    bfr-cli batch   --list FILE --out DIR [--hash none|quick|full] [--allow-same-device]
    bfr-cli verify  --run DIR
    bfr-cli status  --run DIR
    bfr-cli report  --run DIR
    bfr-cli --version | --help

### Options

| Option | Commands | Meaning |
|---|---|---|
| `--image FILE` / `FILE` | info, scan | The image. Opened read-only. |
| `--partition N` | info, scan | Use the N-th region listed by `info` (1-based). |
| `--offset BYTES` / `--length BYTES` | info, scan | Read the filesystem at this byte offset of the medium (length defaults to the rest). Excludes `--partition`. |
| `--hash MODE` | scan | `quick` (default): a fingerprint from 64 sampled blocks, instant. `none`: record nothing. `full`: SHA-256 of the selected volume (not the whole disk), shown as progress. |
| `--run DIR` | all but info | The run directory. |
| `--root ID` | scan, info, recover | Subvolume tree to read (default 5). |
| `--parent FILE` | info, scan, audit | VirtualBox VDI or VMware VMDK snapshot (differencing, delta) disk: the parent image. Without it the parent is searched for beside the child, one folder up and in a sibling `Snapshots` folder, by UUID. |
| `--layer N` | info, scan, audit | VDI or VMDK chain layer to read: 0 (default) is the file given, 1 its parent, and so on. `info` lists the layers. The layer and parent are recorded in the run and reused when the run is reopened. |
| `--key FILE` / `--pubkey FILE` | seal | Ed25519 private key (PEM) to sign the seal; public key to verify the signature. |
| `--superblock-offset N` | info, scan, recover | Probe this byte offset instead of the standard three (64 KiB, 64 MiB, 256 GiB). Repeatable. |
| `--max-files N` | scan, info | Stop listing after N files (marks the scan incomplete). |
| `--no-files`, `--no-blocks` | scan | Skip the file listing / the tree-block inventory. |
| `--allow-same-device` | scan | Allow the run directory on the image's device (only for disposable copies). |
| `--quiet` | scan, recover | No progress text. |
| `--status STATUS` | ls | Filter the manifest listing by status. |
| `--deleted` | ls | List recovery results instead of the manifest. |
| `--min-confidence T` | ls, recover | ls: show tiers up to T. recover: extract tiers up to T (default T3). |
| `--tool PATH` | extract | The `btrfs` executable. |
| `--allow-overwrite` | extract, recover | Replace existing output. Without it, existing files are skipped. |
| `--dry-run` | extract, recover | extract: list entries. recover: rate everything, write nothing at all. |
| `--generation N` | recover | Use only the backup root whose tree-root generation is N. |
| `--all-generations` | recover | Use every backup root (default: the newest one). Excludes `--generation`. |
| `--snapshots` | recover | Also read subvolumes whose parent uuid is the chosen subvolume (its snapshots) and report files that are missing from the chosen tree. A snapshot is a complete tree, so these files are rated like old-root files and noted `from snapshot ID`. Needs the root item to carry a uuid; otherwise a warning says so. |
| `--find-deleted` | recover | Also sweep metadata chunks for stale tree leaves. Slower; finds files no backup root still describes. |
| `--kind K` | ls, recover | `deleted` (default), `previous` (older versions of files that still exist) or `all`. |
| `--path P` | ls, recover | Keep only paths under prefix `P` or matching the wildcard (`*`, `?`). Repeatable. |
| `--exclude P` | ls, recover | Drop paths matching `P` (same syntax). Wins over `--path`. Repeatable. |
| `--max-scan BYTES` | recover | Budget for the sweep. A sweep that hits it is reported as stopped and the run as incomplete. |
| `--no-extract` | recover | Rate and record, but write no files. `recovery.txt` is still written. |
| `--output-dir DIR` | recover | Where recovered files go (default `<run>/recovered`). |

Every invocation is appended to `logs/commands.log` with its exit code.

### Notes

- Partitions and E01: see `docs/images.md`. The window is stored in the run; `recover` and `hash` reopen it.
- `hash` computes the full SHA-256 of a scanned run's volume and records it; if one was recorded and differs, it exits 4.
- `extract` (btrfs restore) refuses E01 and partition-in-disk runs (exit 3) and says why; `recover` works on them.

- `recover` reads the same subvolume tree as `scan`: when the top-level tree holds nothing but a single subvolume (the usual `@` layout), that subvolume is read and the run says so. With several subvolumes it warns and lists them; pick one with `--root`.
- `recover` shows deleted files only by default. Candidates removed by `--kind`, `--path` or `--exclude` are counted in the output ("N more found but filtered out"), so nothing disappears silently.
- `recover` needs a scanned run (it uses the run's image path and identity) and refuses an image whose size changed.
- Recovered files land in `<output>/T<n>/<path>`. Two versions of one path get a `.g<generation>` suffix. Names are made safe for Windows file systems (`<>:"\|?*` and control characters become `_`); the original name is kept in `recovery.txt`. Symbolic links are written as `<name>.symlink` text files; extended attributes go to `recovery_xattrs.txt` in the run folder.
- `ls --deleted` lists from `recovery.txt` and does not touch the image.
- `report` also writes `recovery.csv` and `recovery.json` when a `recovery.txt` exists.

## bfr-extract / bfr-verify

File-based tools over a run's manifest, for scripting without the engine.

    bfr-extract --manifest PATH --index DIR --output-dir DIR [--tool PATH] [--arg ARG]... [--allow-overwrite]
    bfr-verify  --manifest PATH --index DIR --output-dir DIR [--evidence-id ID]

`ls --timeline` adds each file's last-modified time from its inode.

- `audit` lists observations read from an image: rejected, stale or foreign-fsid superblock copies, backup-root generations (including roots newer than the superblock or far behind it), root-tree conflicts/orphans/drops, and scan warnings. Exit 5 if any is a warning. It reports facts; it does not conclude tampering. It also reports the number of inodes with no links (orphan inodes: deleted, awaiting cleanup) in the tree it reads, which makes `audit` walk the file tree.
- `diff` compares two runs' `recovery.txt` rows, keyed by path and generation, and prints added, removed and changed rows.
- `seal` writes `seal.txt`: SHA-256 and size of every file in the run (except `seal.txt` and `logs/commands.log`) plus a digest over that list. `--verify` recomputes it (exit 5 if anything differs). Without `--key` it is tamper-evident, not a signature: anyone who can rewrite the run can rewrite the seal. With `--key` it also writes `seal.sig` (Ed25519 over `seal.txt`, plus the signer's key id, the SHA-256 of the raw public key). `--verify --pubkey` checks the signature (exit 5 if invalid); without `--pubkey` a signed seal is reported as not verified. A signature proves the seal came from the holder of that key only if you already trust that public key. `keygen` writes a new key pair and never overwrites a file; keep the private key off the evidence drive.
- `batch` scans each image listed in FILE (one path per line, `#` comments) into numbered runs under DIR.

Both exit with the codes above and accept `--help`.

## CMake options

    -DBTRFS_RETRIEVER_BUILD_TESTS=ON|OFF   (default ON)
    -DBTRFS_RETRIEVER_WERROR=ON|OFF        (default OFF)
    -DBTRFS_RETRIEVER_SANITIZE=ON|OFF      (default OFF)
    -DBTRFS_RETRIEVER_BUILD_GUI=ON|OFF     (default OFF, needs Qt 6)
    -DBTRFS_RETRIEVER_INSTALL_LIBRARY=ON|OFF (default OFF, installs static libs, headers, CMake package)
