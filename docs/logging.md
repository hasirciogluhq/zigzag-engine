# Logging (`log.dll`, `Log001`)

Interface: `src/engine/interface/i_log.hpp` (`ILog`, `ELogLevel`, `LogConfig_t`). Implementation: `src/engine/log/log_system.cpp` on spdlog (asynchronous, `overrun_oldest`, flushed every second and on every `error`). Sinks: colored console and, when a file is given, a rotating file (5 MB × 3).

## Writing logs

```cpp
ZIGZAG_LOG_INFO("net", "listening: port {}", port);
ZIGZAG_LOG_WARN("audio", "audio file not found: {}", path);
```

`ZIGZAG_LOG_TRACE / DEBUG / INFO / WARN / ERROR / FATAL(category, format, args...)` with `std::format` syntax. If the level is disabled the message is never formatted. `FATAL` flushes and aborts.

Categories are short lowercase names: `net`, `render`, `platform`, `audio`, `physics`, `module`.

Never use `std::cout`, `std::cerr` or `printf` in engine code. Before the log module is loaded the macros fall back to stderr (warn and above).

## Levels

`LogConfig_t{level, categoryLevels, file}`. `categoryLevels` overrides the level per category: `"net:trace,render:warn"`. `off` disables a category (or everything).

On the command line (`parseLaunchOptions`): `--log-level=trace|debug|info|warn|error|fatal|off`, `--log-cat=net:trace,render:warn`, `--log-file=<path>`.

## How modules get the sink

Each DLL has its own copy of the header-only log state, so each must be bound:

- `ZIGZAG_EXPORT_MODULE()` exports `BindLog(ILog*)` from every module; `CModule::load` calls it with the host's sink. Module code needs no wiring.
- A host starts logging with `startLogging(module, engineDir, config)` **before loading anything else**, and binds the linked `core.dll` with `bindCoreLog(log)`.

## Ending the process

A host ends with `zigzag::exitProcess(log, code)`: flush, then `std::_Exit`. Modules log from their destructors, and by the time static destructors run the spdlog thread pool is gone; running them aborts ("thread pool doesn't exist anymore").
