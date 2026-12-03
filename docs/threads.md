# Threads (`threads.dll`, `Threads001`)

The one place the engine's threads and locks come from. **No module starts a `std::thread` of its own**: all of them share this pool, so the thread count fits the machine and one place can name, count and stop them. Interface and helpers: `src/engine/interface/i_threads.hpp`. Implementation: `src/engine/threads/`.

## How a module gets it

Like the log, it arrives by itself. The host starts it once, on the main thread, right after the log:

```cpp
zigzag::CModule threadsModule;
zigzag::IThreads* threads = zigzag::startThreads(threadsModule, engineDir);   // module_loader.hpp
// every frame, on the main thread:   threads->pumpMain();
// before leaving:                    threads->shutdown();
```

`CModule::load` hands it to every module loaded afterwards (the `BindThreads` export that `ZIGZAG_EXPORT_MODULE()` adds). Module code only uses the helpers in `zigzag::threading`. Without `threads.dll` the helpers run the work at once on the calling thread, so a module works either way.

## What it gives

| Need | Use |
| --- | --- |
| Slow work off the main thread | `threading::run([=] { ... })` → a `JobId_t` |
| Slow work, then a step on the main thread (GPU upload, UI) | `threading::runThen(work, then)`; `then` runs inside `pumpMain()` |
| Something on the main thread from any thread | `threading::onMain([=] { ... })` |
| A loop over many items | `threading::forEach(count, [&](uint32_t i) { ... })` (returns when all are done; the caller takes part) |
| Wait for a job | `threads->wait(job)`, `threads->waitAll()`, `threads->done(job)` |
| A long-lived thread with a name (a loop that must not occupy the pool) | `threads->startThread(name, fn, user)` / `joinThread(id)` |
| A lock | `createMutex()`, `createSharedMutex()` (many readers or one writer), `createEvent()`; `threading::CLock`, `threading::CSharedLock` hold one for a scope |
| A lock two modules share | `globalMutex("name")`: the same object for every caller in every module |

Jobs have three priorities (`EJobPriority`); a higher one overtakes the queue. `stats()` reports workers, queued / running / finished jobs and the main queue.

## Rules

- **Waiting helps.** A thread inside `wait()` runs other queued jobs instead of sleeping, so a job may wait for jobs it started without starving the pool. It also means the waiting thread (the main thread included) may be the one that runs the job.
- **Captures must outlive the job.** `run([&] ...)` is only safe when the caller waits for it; otherwise capture by value or by `std::shared_ptr`.
- **Module state is not thread-safe unless it says so.** Interfaces (`IRenderer`, `INetwork`, `IVars`, ...) are called from the main thread. Background work computes into its own data and hands the result over with `runThen` / `onMain`.
- **Lock order:** take global mutexes in a fixed order (alphabetical by name) when holding more than one.
- `shutdown()` finishes every queued job first; nothing queued is dropped.

## Where the engine uses it

- `network.dll`: `connect()` never blocks. A host name is looked up in a job; the TCP connection is opened non-blocking and followed up in `pump()`. See [networking.md](networking.md).

- `shaders.dll`: every compile is a job; a shader that is not ready is simply not ready (`state()`), nothing waits. See [shaders.md](shaders.md).
- `materials.dll`, `gui.dll`: material files and screen files are read and parsed in jobs.
- `assets.dll`: images, atlases and tilemaps have `*Async` forms whose callback runs in `pumpMain()`. See [2d.md](2d.md).
- `audio.dll`: `playFile` reads the file in a job.
- `text.dll`: many new glyphs are rasterized in parallel (`threading::forEach`).

Still on the calling thread: `IAssets::loadMesh` / `loadSkinned` (Assimp import). Call them from a job of your own until they get an async form.
