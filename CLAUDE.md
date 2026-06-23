# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## Build / Run

This is a **Visual Studio 2022** (toolset v143) C++20 / C11 project. There is no CMake or other cross-platform build — it builds only on Windows via `Voxtrot-VS.sln` / `Voxtrot-VS.vcxproj`.

```powershell
# Build from a Developer PowerShell for VS 2022 (or any shell with msbuild on PATH)
msbuild Voxtrot-VS.sln /p:Configuration=Release /p:Platform=x64
msbuild Voxtrot-VS.sln /p:Configuration=Debug   /p:Platform=x64

# Run (working directory must be the repo root so "assets/images/..." resolves)
.\x64\Release\Voxtrot-VS.exe
```

There is no test suite, linter, or formatter configured.

SFML 3.x is vendored in-tree (`SFML/include`, `SFML/lib`); the `.vcxproj` hard-codes the absolute path `C:\Users\Asphox\source\repos\Voxtrot-VS\SFML\...`. If the repo is moved or cloned elsewhere, those four `IncludePath`/`LibraryPath` entries in `Voxtrot-VS.vcxproj` must be updated.

The Release build is **performance-critical** and sets `/fp:fast`, `/arch:AVX2`, multiprocessor compilation, and disables buffer security checks + exceptions for `dtr_terrain_renderer.c` specifically. Don't quietly change these — the renderer is tuned for them.

## Architecture

Voxtrot is a real-time **voxel-space terrain renderer** in the Comanche/VoxelSpace tradition: column-based ray casting that produces a list of vertical filled-rect spans rather than triangles. The architecture is split into two layers:

### `dtr_*` — the engine (C ABI, C++ implementation)

`dtr.h` is the public C API. It is a thin façade over C++ classes (`DTR_CEngine`, `DTR_CGraphicalContext`, `DTR_CTaskScheduler` in `dtr_*.hpp`). The hand-off pattern is consistent throughout `dtr.cpp`: the opaque `DTR_Engine*`/`DTR_GraphicalContext*` pointers are `reinterpret_cast` to/from the underlying C++ objects. **The C and C++ types are not separate layouts — they are the same object, viewed through different headers.** When changing engine internals, keep both views in sync.

File-extension convention is deliberate:
- `*.h` — C-callable headers (wrapped in `extern "C"` for C++ consumers).
- `*.hpp` — C++-only headers (engine internals).
- `*.c` — hot-path code compiled as C11 with aggressive flags (`dtr_terrain_renderer.c`, `dtr_billboard_sprite_renderer.c`).
- `*.cpp` — engine glue and scheduler.

The pipeline is a struct of function pointers (`DTR_GraphicalPipeline` in `dtr_graphical_pipeline.h`) — `frame_started`, `terrain_renderer`, `billboard_sprite_renderer`, `frame_ended`. Each can be overridden. The engine constructor wires the default terrain + sprite renderers.

### Frame data flow

1. **Application** (`main.cpp`) sets up an SFML window, builds a `DTR_TerrainMapVoxel` (column-of-voxels + voxel pool), configures the `DTR_Camera`, and calls the pipeline stages.
2. **Terrain renderer** (`dtr_terrain_renderer.c`) ray-casts one ray per screen column. For each ray it emits `DTR_DCT_FILLED_RECT` draw commands and writes per-pixel depth into the **zbuffer** (`uint16_t`, one entry per `[col, row]`).
3. **Billboard sprite renderer** consults that zbuffer to clip sprites against the terrain (also column-by-column, see `render_sprite_billboard` in `main.cpp` for the user-supplied per-sprite callback pattern).
4. The application terminates the command stream with a `DTR_DCT_END` and converts the draw-command buffer to an `sf::VertexArray` (see `VTC2SFML` in `main.cpp`) which is uploaded to SFML in one `window.draw(v)` call.

Key invariants:
- The **draw command buffer is append-only within a frame**. Reservation is via `dtr_graphical_context_claim_draw_commands` (atomic fetch-add on `m_next_free_draw_command_index`) — this is what makes parallel ray rendering safe.
- `dtr_graphical_context_clear` zeros the zbuffer and resets the draw-command index. It must be called at the start of each frame **before** `dtr_engine_poll_tasks` finishes the previous frame's work.
- Draw command types: `NOP`, `FILLED_RECT`, `JUMP` (skip N entries), `END` (= `UINT8_MAX`). Consumers walk linearly until `END`.
- `terrain_map->width`/`height` are constrained to powers of 2 via `DTR_ETerrainMapDimension` so the renderer can use bitmask modulo (`dtr_fast_pmod2p`).

### Task scheduler (`dtr_task_scheduler.{hpp,cpp}`)

A custom work-stealing-ish thread pool built on **moodycamel::ConcurrentQueue** (vendored at `ThirdParties/moodycamel/concurrentqueue.h`). Two tiers:
- **Pool queues** (high/normal priority) — any worker can dequeue.
- **Per-thread queues** — for tasks pinned to a specific thread id via `dtr_engine_execute_tasks_in_thread`. Pinned tasks are drained on that thread by `dtr_engine_poll_tasks`.

Jobs (`DTR_Job` = `uint64_t`) group tasks for completion tracking; `dtr_engine_wait_for_job` blocks on a per-job condvar. **Never `wait_for_job` on a job whose tasks were submitted to the current thread's pinned queue** — comment in `dtr.h` calls this out as a deadlock.

The terrain renderer can be configured to use N workers via the `DTR_ENGINE_OPTION_TERRAIN_RENDERER_WORKER_COUNT` option (`main.cpp` sets `1` by default for debugging, but the engine ctor initialises it to `hardware_concurrency()`). Each worker gets a sub-range of rays and a pre-claimed slice of the draw-command buffer.

### Performance idioms used throughout

- **Z-order (Morton) indexing** for terrain columns (`xy_to_zorder_index` in `dtr_math.h`, with a BMI2 `_pdep_u32` fast path gated on `HAS_BMI2`). Column lookups go through `xy_to_zorder_index`, **not** `y * width + x`.
- **Custom 16-bit floats** (`dtr_float16_t`, `dtr_ufloat16_t`) — these are bitwise truncations of `float32` (top 16 bits), not IEEE half-floats. Don't substitute `_Float16` / `__half`.
- **Fast IEEE-754 fmodf** for power-of-two divisors (`fast_ieee754_fmodf2p`, `fast_ieee754_pfmodf2p`) — bit-twiddling via reinterpret-cast on the float's exponent.
- **SIMD intrinsics** (`<immintrin.h>`, `<emmintrin.h>`) inside `dtr_terrain_renderer.c` — assumes AVX2 in Release.
- **Color packing**: `DTR_ColorRGBA8862` (R8 G8 B6 A2) is the on-disk/in-voxel format; `DTR_ColorRGBA8888` is the runtime/SFML format. Convert via `dtr_color_rgba88{6,8}_to_rgba88{8,6}_*`.

## Conventions

- Public API: `dtr_<noun>_<verb>` (e.g. `dtr_graphical_context_get_camera`). Type names use `DTR_PascalCase`.
- Internal C++ classes are prefixed `DTR_C` to distinguish from the C API structs of the same conceptual name (`DTR_CEngine` vs `DTR_Engine`, `DTR_CGraphicalContext` vs `DTR_GraphicalContext`).
- Engine functions are documented inline in the `dtr.h`/`dtr_*.h` headers with `@brief`/`@param`/`@note` blocks — keep that style when adding new API.
- The codebase has French-language comments in places (e.g. `main.cpp`'s `VTC2SFML` and `ZBUFFERDRAW`); some non-ASCII bytes in those comments are mojibake from a prior encoding round-trip — don't "fix" them blindly.
- `main.cpp` is a scratch/demo harness — large commented-out blocks are intentional alternative scenes (in-place voxels, per-pixel z-buffer debug draw, etc.). Avoid sweeping cleanup unless asked.
