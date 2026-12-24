# Architecture

Three layers and two front ends.

**`bfr_core`** (`include/bfr`, `src/lib`): the record layer. `Manifest` (text format v1, escaped), `Index` (append-only chain of revision files; id = SHA-256 over record plus parent id, so edits, reordering or removal break `load`), the `Status` ladder, extraction through a `ProcessRunner` (POSIX and Win32 implementations), verification, SHA-256.

**`btrfs_retriever_engine`** (`src/core`): the Btrfs reader.
- `image`: read-only access.
- `metadata`: superblock selection (including the four backup roots), chunk map, tree walker, root classification, file enumeration.
- `index/block_index`: `BFRBLK02` records with CRC32C; torn tails and corruption are detected.
- `catalog`: SQLite, WAL, schema embedded from `schema.sql` at build time.
- `scan`: orchestration, plus `scan_commit`, which records a scan in a run directory. The CLI and the GUI API both call it.
- `recover`: deleted-file recovery (`docs/recovery.md`): `extent` (file extent items, decompression), `recover` (old roots, stale-leaf sweep, checksum rating), `confidence` (tier rules), `recovery_record` (`recovery.txt`), `recover_run` (the whole recovery of a run, shared by CLI and GUI API).

**`bfr_gui_api`** (`src/lib/gui_api.cpp`, `job_runner.cpp`): `GuiApi` and `JobRunner`, with no Qt dependency, so they are built and tested everywhere. JobRunner callbacks run on the worker thread and without the runner's lock held, so a callback may call back into the runner; a GUI must marshal to its own thread.

**Front ends:** `bfr-cli` (CLI), `bfr-extract`, `bfr-verify`, and the optional Qt GUI (`src/gui`, `BTRFS_RETRIEVER_BUILD_GUI`). The GUI starts recovery from the scan dialog (kind, path filters, minimum tier, sweep, extract) and opens the results table when it finishes; `GuiApi::recover_deleted` scans first if the run directory has no manifest.

**Image chain.** `Image::open_readonly` takes `OpenOptions` (VDI parent file, layer). A VDI differencing image keeps a `shared_ptr` to its parent reader and reads unallocated blocks through it; layer N is the N-th ancestor. The manifest records `source_vdi_parent` and `source_vdi_layer` (only when set) so a reopened run reads the same layer; a parent that was found by search rather than given is searched for again on reopen.

## Status ladder (manifest)

`unknown` -> `partial` -> `written` -> `verified`; `conflict` and `unrecoverable` are terminal. A status only moves up, and every move cites an evidence id. Scan marks files with a readable inode `partial`, those without one `unknown`, name collisions `conflict`. Recovered deleted files are **not** in the manifest; they are in `recovery.txt` with their own tiers.

## Run directory

    manifest.txt        authoritative record of live files
    index/*.rec         append-only revision chain
    blocks/<rev>.idx    tree-block inventory of that scan
    catalog.sqlite      runs, roots, files, conflicts
    extracted/          output of btrfs restore (live files)
    recovery.txt        deleted-file findings: tier, source, generation, evidence, output path
    recovered/T<n>/     deleted files written by this tool
    logs/commands.log   one line per invocation
    manifest.csv/json, recovery.csv/json   derived views from `report`

## Metadata handling

Superblocks are read at 64 KiB, 64 MiB and 256 GiB; the highest valid generation wins, ties go to the lowest offset; stale copies and fsid conflicts are reported. Tree reads check checksum, fsid, bytenr and level, detect loops, and fall back to the second DUP copy. Roots are classed current, conflict, orphan, drop-in-progress or unresolved.

## Decisions

1. Supported scope is single-device `single` and `DUP`; unsupported layouts are detected and reported rather than guessed.
2. The manifest is a text file; JSON and CSV are derived views.
3. `verify` is structural only; content-level verification of live files against the image is not implemented. (Recovery does check data checksums for deleted files.)
4. Live files are extracted by `btrfs restore`; deleted files by this project's own extractor.
5. Confidence is reported as evidence tiers, never as a percentage.
