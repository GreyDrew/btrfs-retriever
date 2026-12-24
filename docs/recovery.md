# How deleted-file recovery works

Btrfs is copy-on-write. Deleting a file removes its items from the *current* tree, but the older tree blocks and data blocks are not erased; they are marked free and reused later. Recovery looks for the old blocks before they are reused.

## The process

1. **Current tree.** The current root tree is read to learn what is live (so live files are never reported as deleted) and which data blocks are in use.
2. **Backup roots.** The superblock keeps the root pointers of the last four transactions. Each names an older root tree. Recovery walks each one it is asked to (`--generation N`, `--all-generations`, default the newest), reads that old filesystem tree, and rebuilds the files it described. A tree that is partly overwritten is walked as far as it survives and reported as damaged; its files are rated down.
2b. **Snapshots (`--snapshots`).** Subvolumes whose parent uuid is the chosen subvolume are read as complete trees, and files missing from the chosen tree are reported as deleted, noted `from snapshot ID`. This is how snapper-style setups (openSUSE) keep older copies. Only direct snapshots of the chosen subvolume are used, and the root item must carry a uuid (a warning says when it does not).
3. **Stale-leaf sweep (`--find-deleted`).** Tree blocks carry no magic number, so the sweep reads every metadata chunk in node-size steps and keeps a block only if its checksum is right, its fsid matches, its own address matches where it was found, and its level is plausible. Leaves of the chosen tree are merged (the item from the higher-generation leaf wins for the same key); checksum-tree leaves are set aside for step 5. File names come from `INODE_REF` and directory-index items; where the parent chain breaks, the path is prefixed `__lost_parent_<inode>/` or `__unnamed/` and rated down.
4. **Deciding what is deleted.** A rebuilt file whose path and inode match a live file with identical extents is dropped. Same path and inode with different content is a `previous_version`. Anything else is `deleted`. Identical findings from several roots are merged and list every generation they were seen in.
5. **Rating the data.** Each regular extent is read; every sector is compared with the data checksums found in the current checksum tree, every backup root's checksum tree, and the stale checksum leaves. An extent whose disk range overlaps a *different* live extent is flagged as reused. Compressed extents are checked on their stored bytes, then decompressed (zlib, zstd, LZO when built in). Inline extents rely on their leaf's checksum. A checksum can legitimately be missing (no-checksum files, trimmed trees): such sectors count as unchecked, not as failures.
6. **Tier.** The evidence is turned into a tier by fixed rules (`docs/confidence.md`).
7. **Extraction.** Files at or above `--min-confidence` (default T3) are written by this tool's own extractor to `recovered/T<n>/<path>` (via a `.partial` file renamed on success). `btrfs restore` is not used for deleted files, because it needs a complete root and cannot work from reassembled leaves.

## What it cannot do

- Recover blocks that were overwritten. A mismatching checksum is reported; overwritten data is not repaired.
- Tell when a missing checksum hides overwritten data. Such files are T2/T3 at best, never T1.
- Use more than one version of the same key from the sweep (the highest-generation leaf wins), so an older version of a file that was later overwritten in place is not reconstructed from leaves.
- Handle hard links (only the first name is used), encrypted or otherwise encoded extents (rejected), or multi-device and RAID layouts.
- Search outside metadata for orphaned data (no signature carving).

## Truncated files, symbolic links, extended attributes

- **Truncated files.** `shred -u`, `truncate` and some editors cut a file to 0 bytes before it is unlinked, so the newest inode version says "0 bytes". The sweep keeps older inode and extent versions (up to 8 per item) and, when the newest version is empty, reports earlier versions that had data as separate rows (up to 6 per file), noted "earlier version of a file later truncated to 0 bytes" and capped at T3. The data is still checked against its checksums. If the blocks were overwritten (as `shred` does), the bytes returned are the overwritten ones; the tier says how the metadata was found, not that the content is the original.
- **Symbolic links.** A recovered link is written as a text file `<name>.symlink` containing its target. No link is created, so nothing can point outside the output folder.
- **Extended attributes.** Listed in `recovery_xattrs.txt` in the run folder (`output`, `attribute`, `value` in hex, tab-separated). They are recorded, not applied to the recovered files.

## Cost

The sweep reads every metadata chunk once. Rating reads each candidate file's data once and walks the checksum trees, so a very large filesystem takes a while; `--max-scan` bounds the sweep, and `--dry-run` rates without writing. Memory for checksums is bounded by the data being recovered, not by the filesystem.

## Validation status

Tested on synthetic images: files in an old root, files only in stale leaves, a compressed file (zlib), a file with a flipped data byte, a damaged old tree, an overwritten backup root, a file whose blocks overlap live data, a block failing its checksum, generation selection, sweep budgets, and extraction byte-for-byte, plus a truncated file, a symlink and an xattr. Not tested on real filesystems.
