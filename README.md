# easync

A small backup tool for Windows, written in C.

It backs up a folder into a repository on another disk or a USB stick. Each backup is a snapshot. You can restore any snapshot later.

Files are split into 1 MiB chunks, and each chunk is stored under its BLAKE3 hash. If a chunk is already in the repository, it isn't stored again. So the second backup of a folder that barely changed is quick and takes almost no extra space.

## Status

Working now:

- backups to a local repository, incremental after the first one
- listing snapshots
- restoring a snapshot into an empty folder

Restore checks every chunk against its hash, so damaged data is caught instead of being restored silently. It also refuses paths like `../x` from a tampered snapshot.

Not done yet: a GUI and remote backups.

## Building

You need Visual Studio Build Tools (the C++ workload), CMake 3.20 or newer, and Ninja. Run the commands in a "Developer PowerShell for VS" window.

BLAKE3 is a git submodule, so clone with `--recursive`:

```text
git clone --recursive git@github.com:AAleka/vaultsync-client.git
cd vaultsync-client
cmake --preset release
cmake --build --preset release
```

The other presets are `debug` and `asan` (Debug with AddressSanitizer).

## Usage

```text
easync_cli init D:\Backups\Photos
easync_cli backup C:\Users\me\Photos D:\Backups\Photos
easync_cli list D:\Backups\Photos
easync_cli restore D:\Backups\Photos 20261201T173300Z C:\Restored
```

A snapshot id is the UTC time of the backup. `list` shows all of them.

After the first backup, easync doesn't re-read a file if its path, size and modification time are the same as in the last snapshot of that folder. It copies the chunk list from that snapshot instead. This makes repeat backups fast, but it trusts the modification time. A file changed without a new mtime (some tools keep the old one, and FAT32/exFAT drives only store it in 2-second steps) won't be picked up. Add `--verify` to read and hash every file:

```text
easync_cli backup C:\Users\me\Photos D:\Backups\Photos --verify
```

The restore target must not exist yet, or it must be an empty folder. easync never writes over existing files.

There are also two debugging commands. `scan <dir>` lists what a backup would see. `hash <file>` prints the hash of each chunk.

## Tests

```text
cmake --preset debug
cmake --build --preset debug
ctest --preset debug
```

The tests create their files under `build/` and delete them afterwards.

## Repository layout on disk

```text
D:\Backups\Photos\
  repository.meta     marks the folder as a repository
  objects\ab\ab12...  one file per chunk, named by its hash
  snapshots\2026...   one text manifest per snapshot
  tmp\                files being written
```

Every file is written to `tmp\` first and then renamed into place. If a backup crashes, you only get leftovers in `tmp\`, never a broken object. A snapshot is written last. It only shows up once everything it needs is stored.

## Limits

easync is Windows only for now. It skips symlinks and junctions. It doesn't compress, encrypt, schedule backups, or delete old snapshots.
