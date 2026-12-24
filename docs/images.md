# Disk images, partitions and E01

## What can be opened
- A raw image or unmounted block device: a bare filesystem or a whole disk.
- An **E01** (EWF version 1) image, one or many segments (`.E01`, `.E02`, ...). Give the first segment; the rest are found beside it and must all be present. Compressed and stored chunks both work. Needs zlib in the build for compressed chunks (the configure line `Recovery decompression support:` shows it).
- A **VirtualBox VDI** (version 1.1, dynamic, fixed or differencing), read through its block map; unallocated blocks of a base image read as zeros. A **snapshot (differencing) image** stores changed blocks and reads the rest from its parent. The parent is matched by UUID: pass `--parent FILE`, or let the tool search beside the child, one folder up and in a sibling `Snapshots` folder. `info` lists the chain, newest first; `--layer N` reads an older snapshot (0 = the file given). If the parent is missing, the command reports the requested UUID (exit 4). For undo images, non-standard block sizes or block extra data, flatten with `VBoxManage clonemedium disk SRC DST --format RAW`.
- A **VMware VMDK**: give the descriptor (`name.vmdk`, text) or a monolithic sparse file; flat (`-flat.vmdk`), sparse, split (`-s001.vmdk`, ...) and ZERO extents, and **stream-optimized** (compressed grains, needs zlib in the build) are read. Extent files must sit beside the descriptor (no absolute paths, no `..`). A **snapshot (delta) disk** names its parent by `parentCID`; the parent is found by CID beside the child (the `parentFileNameHint` file name is tried first, since the folder it names is usually on another machine) or one folder up, or given with `--parent FILE`. `--layer N` works as for VDI. Refused with a message: ESX 3 sparse (COWD), VMFS, SESPARSE and RDM extents (SESPARSE is the format ESXi 6.5 and later use for snapshots), FLAT extents with a non-zero offset (the offset unit is not confirmed in the sources checked), and a file damaged by a text-mode copy. Convert those disks to raw first.
- **Conversion path:** Ex01 (EWF2), L01 (logical evidence), split raw (`.001`), VHD, QCOW2 and the VMDK variants above can be converted to raw or E01 before scanning.
- **VMDK validation:** synthetic coverage includes sparse, flat, split, stream-optimized (zlib and raw deflate), a three-layer chain, wrong and missing parents, and the refusals; a whole btrfs image reads back byte for byte through a VMDK. The format was taken from two independent descriptions (libyal libvmdk and Kaitai); VMware's own technote could not be fetched, and the two sources disagree on whether compressed grains carry a zlib wrapper, so both are accepted. **Not yet tested on a VMDK written by VMware.** Compare the selected-volume SHA-256 from `scan --hash full` against a copy flattened by VMware or `qemu-img convert -O raw`.
- **VDI validation:** synthetic coverage includes three-layer chains, missing or incorrect parents and loop detection. Add VirtualBox-generated chains to the release matrix; compare the selected-volume SHA-256 from `scan --hash full` with a flattened copy made by `VBoxManage clonemedium`.

## Finding the volume
`bfr-cli info IMAGE` lists what it found:

    container: e01, medium 107374182400 bytes
    partition table: gpt
      [1] gpt  offset 1048576  length 105226698752  Linux filesystem  name 'data'  BTRFS label 'backup'
      [2] gpt  offset ...                            Microsoft basic data

- MBR (primary and extended) and GPT (primary table, then the backup table at the end of the disk; 512 and 4096-byte sectors) are read. GPT checksum validation is a future enhancement.
- If no listed region holds a btrfs superblock (damaged or missing table), the medium is probed: offset 0, every 512 bytes through the first 2 MiB, then every 1 MiB to the end. On a real 100 GiB disk that is about 100,000 small reads.
- Exactly one Btrfs volume is selected automatically. When several are present, choose one with `--partition N` (exit 4 prompts for an explicit choice). If none is found, the scan reports the detected format.
- `--offset BYTES [--length BYTES]` skips discovery.

## Identity (`--hash`)
A run records which image it came from so it cannot be mixed up with another.
- `quick` (default): SHA-256 over the geometry and 64 KiB samples at the start, the superblock areas and 62 evenly spaced places. Instant. It catches a different or modified image almost always; it is not proof of integrity.
- `none`: nothing recorded; the medium size and region still are.
- `full`: SHA-256 of the **selected volume** only (a 100 GiB disk with a 2 TiB-free btrfs partition of 30 GiB hashes 30 GiB). Use it for evidence. `bfr-cli hash --run DIR` does it later, after the scan.
A run made without a hash reopens normally; a hash computed later is added to it. Two runs conflict only when both carry a value and the values differ.

## Workflow boundaries
- `extract` uses `btrfs restore`, which needs the filesystem at the start of a file or device. For E01 and partition-in-disk runs, use `recover` or attach the partition (`losetup --read-only -o OFFSET --sizelimit LENGTH`; E01 needs `ewfmount` first).
- Live (non-deleted) files in such images are listed by `scan` but not extracted by `recover`.
- Synthetic E01 fixtures exercise the documented segment and chunk formats. Add EnCase and FTK Imager samples to the interoperability matrix; if a sample fails, capture the diagnostic for triage.
- The 31-bit offset wrap used by some EnCase 6 writers past 2 GiB per segment is handled as specified; include representative files in interoperability validation.
