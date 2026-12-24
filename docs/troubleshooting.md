# Troubleshooting

- **Exit 2, "unknown option"**: the option is not valid for that command; see `docs/cli.md`.
- **Exit 4, "same device"**: put `--run` on another disk, or pass `--allow-same-device` for a disposable copy.
- **Exit 4, "different image"**: the run directory was built from another image or partition; use a new directory. The GUI creates a new run folder for every scan, so this only happens on the command line.
- **Exit 4, "no backup root has generation N"**: the message lists the generations the superblock does have.
- **Exit 3**: the image uses something that is refused (see README scope); the message lists what.
- **Exit 4, mounted**: unmount the device; the tool does not read mounted devices.
- **Index PROBLEM in `status`**: a record in `index/` was edited, removed or forked; restore the directory from a copy.
- **`extract` reports failures**: check `btrfs` is in `PATH` (or use `--tool`) and read `logs/commands.log`. A tool exit of 1 means the entry was not present and is skipped.
- **`recover` exits 5**: a source was damaged or unreadable (an overwritten backup root is normal on an active filesystem), the sweep hit `--max-scan`, or an extraction failed. The output lists which.
- **`recover` finds nothing**: the backup roots may point at overwritten blocks; try `--find-deleted --all-generations`. Deleted files whose blocks were reused cannot be recovered.
- **Compressed files show as unreadable**: this build lacks that compression library; the configure output says which were found.
- **Exit 4, "needs its parent image" (VDI):** the file is a VirtualBox snapshot. Pass `--parent FILE` (the message names the wanted UUID), or put the parent beside it.
- **`--layer N` rejected:** `info` lists the chain; layers are numbered from 0 (newest).
- **`seal --verify` says "not verified":** the seal is signed; pass `--pubkey FILE`.
