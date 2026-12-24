# Confidence tiers

A tier says **what evidence was found**, in a fixed order of rules. It is not a probability that the file is correct, and no percentage is shown, because there is no corpus of real cases to calibrate one against.

| Tier | Meaning |
|---|---|
| T1 | Metadata read through a complete older root, and every data sector matched its checksum |
| T2 | Complete older root but no checksums to confirm the data, **or** metadata reassembled from stale leaves with every sector matching |
| T3 | Reassembled leaves without checksums, **or** weak metadata (no inode item, size inferred from extents, or a path whose parents could not be found) |
| T4 | Partly readable: unreadable extents, a checksum mismatch, blocks overlapping live data, or gaps in a file reassembled from leaves |
| T5 | Metadata only (name and size known), or every checked sector failed its checksum |

## Rules, in order

1. No content readable: T5.
2. Any unreadable extent, any checksum mismatch, reused blocks, or (for stale leaves) gaps in the extents: T4. If every sector mismatched: T5.
3. Otherwise the base tier: old root + verified T1; old root + unverified T2; stale leaves + verified T2; stale leaves + unverified T3.
4. A missing inode item, an inferred size, an incomplete path, an incompletely walked old root, or an extent map rebuilt from an older version of a file that was later truncated to 0 bytes caps the tier at T3.

`ambiguous` (other versions of the path exist with different content) does not change the tier; it is shown in the notes.

## Reading the notes

Each row carries its evidence: source and generation, sector counts (`ok/bad/unchecked`), unreadable extents, gap bytes, and flags such as `blocks overlap live data`, `no inode item`, `path incomplete`, `unlinked inode`.

## Extraction default

`recover` extracts T1–T3 by default. T4 files are rated and recorded but not written unless you pass `--min-confidence T4`; T5 has nothing to write. Output goes to `recovered/T<n>/`, so the tier is visible in the path.
