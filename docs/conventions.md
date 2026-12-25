# Conventions

## Language

- **C++26** (`set_languages("c++26")`). Older standards are not allowed.
- Forbidden: `NULL`, `new` / `delete` (only where a library's API demands it, e.g. Jolt `Ref<>`, with a comment), C arrays, `printf`, `typedef`, `using namespace` in headers, `Manager` in names.
- Required: `nullptr`, RAII, `std::unique_ptr` / `std::shared_ptr`, `std::optional`, `std::expected`, `std::span`, `std::array`, `enum class`, `[[nodiscard]]`, `override`, designated initializers, ranges.
- Prefer namespaced free functions over classes. A class is for state or for implementing an interface.
- Types that cross a DLL boundary: exported classes and functions are marked with the module's `*_API` macro. A header includes only its own module's `api.hpp` for export macros.
- Comments say what the code cannot: why, units, ownership, a trap. English.

## Naming

| Kind | Rule | Example |
| --- | --- | --- |
| Namespace | `zigzag`, plus a sub-namespace per function group | `zigzag::files::find`, `zigzag::threading::run`, `zigzag::rhi` |
| Macro | `ZIGZAG_` prefix | `ZIGZAG_LOG_INFO`, `ZIGZAG_EXPORT_MODULE`, `ZIGZAG_EXPOSE_INTERFACE` |
| Export macro | `<MODULE>_API` | `ENGINE_API`, `RENDER_API` |
| File / folder | lowercase `snake_case` | `render_system.hpp`, `platform_window.cpp` |
| Class (stateful or interface implementation) | `C` + PascalCase | `CPhysicsSystem`, `CModule` |
| Interface | `I` + PascalCase; name constant `k<Name>Interface`; version string `<Name>001` | `IRenderer`, `kRendererInterface`, `"Renderer001"` |
| System class | `C{Domain}System` | `CAssetSystem`, `CParticleSystem` (never `Manager`) |
| Struct (data) | PascalCase + `_t` | `MeshData_t`, `DrawItem_t`, `NetEvent_t` |
| Enum | `E` + PascalCase | `EDeliver`, `EWindowMode` |
| Enum value | `k` + PascalCase | `kReliable`, `kBorderless` |
| Member | `m_` + camelCase | `m_window` |
| Function | camelCase | `findClip`, `makeBoxMesh` |
| Constant | `k` + PascalCase | `kDefaultTickRate`, `kMaxBones` |

Header rule: `class_name.hpp` → class `CClassName`.

## Files

- One module, one folder: `src/engine/<module>/`. An `hpp` / `cpp` pair is added only when it is really needed; a large class may be split over several `.cpp` files by subject (`platform_window.cpp`, `platform_input.cpp`).
- A module that outgrows one flat folder gets one level of subfolders by subject. `module.cpp` (the exposed interface) and `api.hpp` stay at its root; includes name the full path (`engine/render/draw/draw_batches.hpp`). `render/`: `frame/` (the render system), `draw/` (batches, vertex layouts), `overlay/` (debug lines, world text), `resources/` (meshes, buffers, targets, shader pairs). `materials/`: `system/` (instances, pipelines), `templates/` (built-in templates, validation), `files/` (material files). `lighting/`: `system/` (the class: lights, shadow views, clusters), `math/`. `postfx/`: `system/` (effects, stacks, volumes), `render/` (shaders, targets, passes).
- Moving files: move first (`git mv`), then fix includes, then change code. A move is never mixed with a behaviour change.
