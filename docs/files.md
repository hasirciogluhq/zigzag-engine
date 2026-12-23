# Files (`files.dll`, `Files001`)

The virtual file system: every file the engine reads goes through it. Folders and **pack files** are **mounted** into one tree, reads look through the mounts in priority order, writes go to one **write root**, and **watching** reports changed files for hot reload. Interface and helpers: `src/engine/interface/i_files.hpp`. Implementation: `src/engine/files/module.cpp`.

## How a module gets it

Like the log and the thread pool, it arrives by itself. The host starts it once, on the main thread, right after the threads:

```cpp
zigzag::CModule filesModule;
zigzag::IFiles* files = zigzag::startFiles(filesModule, engineDir);   // module_loader.hpp: mounts assets/ upward
zigzag::bindCoreFiles(files);                                          // core is linked, not loaded (fonts read through it)
files->setCompression(compression);                                    // optional: needed for compressed packs
// every frame, on the main thread, if anything is watched:   files->pump();
```

`CModule::load` hands it to every module loaded afterwards (the `BindFiles` export that `ZIGZAG_EXPORT_MODULE()` adds). Module code uses the helpers in `zigzag::files`: `files::read`, `files::readText`, `files::exists`, and `files::find` only for a library that must open a real file itself (it returns nothing for a file inside a pack). **Without `files.dll`** the helpers walk up from the working directory and return the first `assets/<relative>` file (`files::findUpward`), so unit tests need no module.

## What it gives

| Need | Use |
| --- | --- |
| Make a folder or pack part of the tree | `mount(folder or pack, {.priority, .mountPoint})`; `unmount(folder or pack)`; `mounts()` (highest first; `Mount_t::pack` tells which) |
| Today's search (every `assets/` from the working directory upward) | `mountAssetsUpward()`: the nearest gets priority 0, the next -1, ... (`startFiles` calls it) |
| Read | `exists`, `read` → bytes, `readText`, `size`, `modified` (pack entries included) |
| A real path for a library that can only open files itself (no engine module needs this today: `assets` and `audio` read bytes) | `find(relative)`: nothing when the winning file is inside a pack |
| Ship assets as one file | The `zigzag_pack` tool or the game rule ([below](#the-pack-tool-zigzag_pack)). In code: `buildPack(sources, pack, {.codec, .level, .include, .exclude})`; `setCompression(ICompression*)` to compress entries and to read compressed packs |
| Look into a pack that is not mounted | `packContents(pack)`: path, sizes and codec of every file; `verifyPack(pack)`: reads every file and compares its checksum |
| Read without blocking | `readAsync(relative, done, user)`: read on a worker, `done(result, user)` on the main thread inside `pumpMain()` |
| Save games, caches, config | `setWriteRoot(folder)`, `write(relative, bytes)`, `remove(relative)` |
| The files of a folder | `list(folder, pattern)`: merged across mounts, sorted, `*` and `?` in the pattern |
| Hot reload | `watch(file or folder)` → `WatchId_t`, `pump()` each frame, `nextChange(id)` → `FileChange_t` (added / modified / removed), `unwatch(id)` |
| Settings | `bindVars(vars)`: `fs_watch` (default on), `fs_watch_interval` (seconds, default 0.5) |

## Rules

- **Paths are relative with `/`.** Absolute paths, `\`, `:`, empty, `.` and `..` components are refused everywhere (`files::isSafePath`), so a document or a server message can never name a file outside the mounts.
- **Shadowing:** a higher priority wins; at equal priority the later mount wins. Mounting the same folder at the same point again only changes its priority. A mount point (`"mods/castle"`) puts the folder's files under that sub path; `list(folder)` sees such a mount only when `folder` lies at or inside its mount point.
- **Writes are atomic:** `write` writes `<file>.tmp` next to the target and renames it over the target, so a reader sees the old file or the new one, never half of one. The write root is **not** readable by itself: mount it too if the game reads its saves back through `files`.
- **Threads:** reading, writing and listing are safe from any thread (mounts are guarded by a read/write lock from `threads.dll`; each pack read opens the pack file on its own). Mounting, `setCompression`, watching, `pump()` and `nextChange()` are for the main thread. `buildPack` is slow: call it from a tool or a job.
- **Watching:** at most every `fs_watch_interval` seconds `pump()` starts a job that takes the modification time and size of every watched file (a folder: everything below it); the differences become changes on the main thread. The first check after `watch()` happens at the next `pump()` and only takes the starting state. **Each watch has its own queue:** `nextChange(id)` hands out that watch's changes, once each; they stay queued until its owner takes them or `unwatch(id)`. So several owners (shaders, materials, GUI layouts) can watch the same files without taking each other's changes.
- **Packs do not change at run time:** a watched file that lives in a pack never reports a change, and a folder watch sees only folder files. To ship an update, replace the pack and mount it again.

## Packs

A pack is one file holding the files of one or more folders: `buildPack(sources, pack, options)` writes it, `mount(pack, {priority, mountPoint})` puts it in the tree exactly like a folder (same priority, shadowing and mount point rules; `read`, `readText`, `exists`, `size`, `list`, `readAsync` see its entries like folder files). `mount` tells a pack from a folder by the file's magic bytes.

- **Compression** goes through `compression.dll`, which `files.dll` does not link: the host hands it in with `setCompression(ICompression*)`. `PackOptions_t::codec` (default zstd; `std::nullopt` = plain) and `level` choose how entries are compressed; an entry that does not shrink is stored plain. Without compression handed in, `buildPack` stores every entry plain, a pack with compressed entries does not mount (logged), and reading a compressed entry of an already-mounted pack fails with an error.
- **Reading** never loads the whole pack: `mount` reads the footer and the index; `read` opens the pack, seeks to the entry, reads it, decompresses it with its original size as `maxOutput`, and checks its checksum.
- **Refused at mount** (logged, `mount` returns false): a file too short, a missing or wrong footer, an index that does not end where the footer starts, an index whose checksum does not match, an entry whose bytes are not between the header and the index, an unknown codec, a path that fails `files::isSafePath`, a path twice, compressed entries without compression. **Refused at read** (a clean error): an entry that can no longer be read (the file was cut), a decompression error, a checksum mismatch.
- **`buildPack`** walks the source folders, writes `<pack>.tmp` and renames it over the pack. Each `PackSource_t` may put its files under a `mountPoint`; when two sources have the same path the later one wins. It fails on an unreadable file, a file name that is not a safe path, a pack inside a folder it packs, or when no file is left to pack. Folders and pack are real paths, not mounted ones.
- **Any file, any layout:** a pack stores bytes under paths and knows nothing about file types.
- **Patterns** (`include`, `exclude`; exclude wins) use `*` and `?`. Without `/` they are matched against the file name (`*.psd`), with `/` against the whole path in the pack (`shaders/test_*`); `*` crosses `/`, so `source/*` is everything below `source/`.
- **Deterministic:** entries are sorted by path and no time, user or machine is stored, so the same files, options and codec library give the same bytes.
- **Overriding:** mount several packs with different priorities; a patch or mod pack holds only the files it changes. `mountGameFiles` ([host.md](host.md)) does it for the usual folders.
- **Size:** offsets and sizes are 64-bit, so a pack may be far larger than 4 GB, and only the index is kept in memory. One **file** is read (and packed) whole: it must fit in memory twice while packing or reading compressed.

### The pack tool (`zigzag_pack`)

`tools/pack/`, built to `out/<plat>-<arch>-<mode>/tools/`. It does what `buildPack`, `packContents` and `verifyPack` do, from the command line:

```
zigzag_pack build game.pack assets extra --exclude "*.psd" --exclude "source/*"
zigzag_pack build mods.pack --at mods/castle castle_files --codec lz4
zigzag_pack list game.pack       # original size, stored size, codec, path
zigzag_pack verify game.pack     # reads every file; run it on what you upload
```

| `build` option | Meaning |
| --- | --- |
| `--include <pattern>`, `--exclude <pattern>` | Repeatable; the patterns above |
| `--at <path>` | The folders after it go under this path in the pack (`""`: the root again) |
| `--codec <name>`, `--level <n>` | `zstd` (default), `lz4`, `gzip`, `zlib`, `brotli`, `none`; default level: the codec's standard one |

Every command takes `--engine <folder>`: where the engine modules are. Without it the tool looks next to itself, in `../engine` (the build tree), `../lib` (an installed package) and `engine/`. Exit code: 0 done, 1 failed, 2 wrong command line; errors go to stderr.

A game does not call it by hand: the xmake rule does ([building.md](building.md#shipping-a-game)).

### Format (version 1)

Every number is little-endian. The checksums are FNV-1a 64: they detect corruption, they are not a security measure (packs are not signed or encrypted).

| Part | Layout |
| --- | --- |
| Header (8 bytes) | `"ZZPK"`, u32 version (1) |
| Entries | the stored bytes of each file, back to back, from offset 8 |
| Index | u32 entry count; per entry: u16 path length, path (UTF-8, relative, `/`), u64 offset, u64 stored size, u64 original size, u8 codec (0 = plain, 1 + `ECompression`: 1 zstd, 2 LZ4, 3 gzip, 4 zlib, 5 Brotli), u64 checksum of the original bytes |
| Footer (32 bytes) | `"ZZPK"`, u32 version (1), u64 index offset, u64 index size, u64 checksum of the index bytes |

A plain entry has stored size = original size. The index starts right after the last entry and ends right before the footer.

## Limits today

- Watching polls modification times; it does not use the operating system's change notifications.
- `list` does not enter sub folders and returns files only.
- `read` gives a whole file; there is no reading in pieces (streaming a file larger than memory).
- `IVars::loadFile` opens a real path, not a mounted one: a config file that ships goes next to the executable, not in a pack.
