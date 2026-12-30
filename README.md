# snapbox

A command line backup tool written in C++17. It saves snapshots of a folder and
stores data that repeats only once, so keeping many snapshots takes little space.
It has no dependencies outside the standard library.

## Build

Needs CMake 3.15 or newer and a C++17 compiler (GCC, Clang or Visual Studio).

```
cmake -B build
cmake --build build --config Release
ctest --test-dir build -C Release
```

The program is `build/snapbox`, or `build\Release\snapbox.exe` with Visual Studio.

## Use

```
snapbox init    D:\backup
snapbox backup  D:\backup C:\Users\me\Documents --exclude "*.tmp" --exclude node_modules
snapbox list    D:\backup
snapbox diff    D:\backup 20261230-101131 latest
snapbox restore D:\backup latest C:\restored
snapbox restore D:\backup latest C:\restored2 --only notes/todo.txt
snapbox verify  D:\backup
snapbox forget  D:\backup --keep 5
snapbox prune   D:\backup
```

`forget` deletes snapshots. `prune` then deletes the data that no snapshot needs.

An `--exclude` pattern is checked against the file name and against the path
inside the folder. `*` matches anything and `?` matches one character.

Exit codes: 0 means everything worked, 1 means it finished but some files had
problems, 2 means it could not run.

## Example

A 641 MB folder with 4222 files, one of them a 600 MB disk image. Between the two
backups, 5 bytes in the middle of the image were changed and one small file was
added.

```
$ snapbox backup repo inc
snapshot 20261230-101131
  files    4222 (0 unchanged)
  size     640.9 MiB
  written  640.7 MiB in 6112 new chunks

$ snapbox backup repo inc
snapshot 20261230-101139
  files    4223 (4221 unchanged)
  size     640.9 MiB
  written  368.2 KiB in 2 new chunks
```

## How it works

**Chunks.** Files are cut into pieces of 64 KiB to 1 MiB. The cut points depend on
the content, not on the position: a rolling hash over the last 64 bytes decides
where to cut. If you insert a few bytes at the start of a large file, only the
chunk around the change is different. With fixed size blocks, every block after
the change would be different.

**Storage.** Each chunk is saved in a file named after its SHA-256 hash. The same
data always gets the same name, so it is stored only once.

**Snapshots.** A snapshot is a text file with the list of files and their chunks.
The last line is a checksum of the rest, so a damaged snapshot is noticed.

**Safety.** New files are written to `tmp/` first and renamed when complete. Every
chunk is checked against its hash when it is read. `verify --quarantine` moves
damaged chunks to `damaged/`, and the next backup stores them again if the
original file still has the same content.

**Speed.** A file with the same size and modified time as in the last snapshot is
not read again.

| File | What it does |
| --- | --- |
| `src/sha256.cpp` | SHA-256 |
| `src/chunker.cpp` | finds the cut points |
| `src/snapshot.cpp` | reads and writes snapshot files |
| `src/repository.cpp` | the repository folder and its lock |
| `src/operations.cpp` | backup, restore, verify, prune and diff |
| `src/main.cpp` | command line |

## Limits

- Data is not compressed or encrypted.
- It uses one thread.
- Hard links are restored as separate files. File owners and extended attributes
  are not saved.
- Files are not forced to disk with fsync, so a power cut right after a backup can
  lose data. Run `verify` if that happens.
- If the program is killed, the `lock` folder stays in the repository and has to be
  deleted by hand.

## License

MIT
