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

Windowing, input and drawing use **Sokol** (header-only, vendored in `ThirdParties/sokol`: `sokol_app.h`, `sokol_gfx.h`, `sokol_glue.h`, `sokol_log.h`, `sokol_debugtext.h`) with the **D3D11** backend (`SOKOL_D3D11`, a project-wide define). PNG decoding uses `stb_image.h` (`ThirdParties/stb`). All Sokol/stb implementations live in the single TU `dtr_sokol_impl.c` (one `SOKOL_IMPL` + `STB_IMAGE_IMPLEMENTATION`). That file defines **`SOKOL_NO_ENTRY`** (formerly `SOKOL_WIN32_FORCE_MAIN`): the engine keeps its own `int main()` (in `main.cpp`) and starts the loop via `dtr_run()` → `sapp_run()`, so Sokol emits neither `main` nor `WinMain`. MSVC auto-links `d3d11`/`dxgi`/`user32`/`gdi32`/`dwmapi` via Sokol's `#pragma comment(lib)`. The project is **SFML-free**.

Sokol is **not** used directly by the application anymore — it is the engine's built-in, **pluggable render backend**. `main.cpp` never includes a sokol header; it drives the engine through the backend-agnostic API in `dtr_backend.h` + `dtr_event.h`:
- `dtr_run(engine, &DTR_WindowConfig, &DTR_AppCallbacks)` opens the window and runs the blocking loop.
- `DTR_AppCallbacks` = the app's lifecycle/event hooks: `on_init`, `on_frame_begin`, `on_before_terrain`, `on_after_terrain`, `on_frame_end`, `on_event`, `on_cleanup` (+ `user_data`).
- `DTR_Event`/`DTR_KeyCode` are engine-native input types (key-code values mirror sokol's, so the sokol backend casts; other backends map onto them).
- `dtr_graphical_context_get_frame_dt(gc)` gives the per-frame delta-time inside any callback.
- `DTR_RenderBackend` is the backend vtable; the default sokol/D3D11 one is `dtr_default_sokol_backend()` (selected lazily in `dtr_run`). Swap it with `dtr_set_render_backend()` — e.g. a backend populated from a DLL. The **fixed per-frame ordering** (poll → clear → the callbacks → terrain → sprites → present) lives in `dtr_backend.cpp` so all backends behave identically; a backend only owns the OS loop + GPU work. Files: `dtr_backend.h` (public), `dtr_backend_internal.hpp` (shared hooks), `dtr_backend.cpp` (orchestration + run API), `dtr_sokol_backend.cpp` (the sokol backend: window, HLSL shader, pipeline/buffers, `VTC2SOKOL`, event translation). Keeping the engine core free of a hard link to the sokol TU is why the headless **test** project links `dtr_engine.cpp` without sokol.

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

The pipeline is a struct of function pointers (`DTR_GraphicalPipeline` in `dtr_graphical_pipeline.h`) — `frame_started`, `terrain_renderer`, `billboard_sprite_renderer`, `frame_ended`. Each can be overridden. The engine constructor wires the default terrain + sprite renderers. **This is the internal renderer-swap seam**; it is distinct from the app-facing `DTR_AppCallbacks` (see the backend section above), which layers `on_before_terrain`/`on_after_terrain`/etc. around these stages.

### Frame data flow

1. **Application** (`main.cpp`) builds a `DTR_TerrainMapVoxel` (column-of-voxels + voxel pool), registers it on the context (`dtr_graphical_context_set_terrain`), fills `DTR_WindowConfig` + `DTR_AppCallbacks`, and calls `dtr_run()`. The window, GPU and event loop are owned by the engine's sokol backend; the app configures the `DTR_Camera` and drives per-frame logic from its callbacks.
2. **Terrain renderer** (`dtr_terrain_renderer.c`) ray-casts one ray per screen column. For each ray it emits `DTR_DCT_FILLED_RECT` draw commands and writes per-pixel depth into the **zbuffer** (`uint16_t`, one entry per `[col, row]`). The engine frame step (`dtr_backend.cpp`) brackets this stage with the app's `on_before_terrain`/`on_after_terrain` callbacks.
3. **Billboard sprite renderer** consults that zbuffer to clip sprites against the terrain (also column-by-column, see `render_sprite_billboard` in `main.cpp` for the user-supplied per-sprite callback pattern).
4. The engine terminates the command stream with a `DTR_DCT_END`; the sokol backend (`dtr_sokol_backend.cpp`) converts the draw-command buffer to a `sokol_gfx` instance buffer (`VTC2SOKOL` → `convert_draw_commands`: each `FILLED_RECT` → one instance of a unit quad, a hand-written ortho-2D HLSL shader maps render space to NDC) which is streamed to the GPU and drawn in one instanced `sg_draw` call.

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

The terrain renderer can be configured to use N workers via the `DTR_ENGINE_OPTION_TERRAIN_RENDERER_WORKER_COUNT` option (both the engine ctor and `main.cpp` set it to `hardware_concurrency()`; drop it to `1` when you need deterministic, single-threaded draw-command ordering for debugging). Each worker gets a sub-range of rays and a pre-claimed slice of the draw-command buffer.

### Performance idioms used throughout

- **Z-order (Morton) indexing** for terrain columns (`xy_to_zorder_index` in `dtr_math.h`, with a BMI2 `_pdep_u32` fast path gated on `HAS_BMI2`). Column lookups go through `xy_to_zorder_index`, **not** `y * width + x`.
- **Custom 16-bit floats** (`dtr_float16_t`, `dtr_ufloat16_t`) — these are bitwise truncations of `float32` (top 16 bits), not IEEE half-floats. Don't substitute `_Float16` / `__half`.
- **Fast IEEE-754 fmodf** for power-of-two divisors (`fast_ieee754_fmodf2p`, `fast_ieee754_pfmodf2p`) — bit-twiddling via reinterpret-cast on the float's exponent.
- **SIMD intrinsics** (`<immintrin.h>`, `<emmintrin.h>`) inside `dtr_terrain_renderer.c` — assumes AVX2 in Release.
- **Color packing**: `DTR_ColorRGBA8862` (R8 G8 B6 A2) is the on-disk/in-voxel format; `DTR_ColorRGBA8888` is the runtime/GPU format (byte order r,g,b,a maps directly to a `SG_VERTEXFORMAT_UBYTE4N` vertex color, no conversion). Convert via `dtr_color_rgba88{6,8}_to_rgba88{8,6}_*`.

## Conventions

- Public API: `dtr_<noun>_<verb>` (e.g. `dtr_graphical_context_get_camera`). Type names use `DTR_PascalCase`.
- Internal C++ classes are prefixed `DTR_C` to distinguish from the C API structs of the same conceptual name (`DTR_CEngine` vs `DTR_Engine`, `DTR_CGraphicalContext` vs `DTR_GraphicalContext`).
- Engine functions are documented inline in the `dtr.h`/`dtr_*.h` headers with `@brief`/`@param`/`@note` blocks — keep that style when adding new API.
- The codebase has French-language comments in places (e.g. `main.cpp`'s `VTC2SOKOL` and `ZBUFFERDRAW`); some non-ASCII bytes in those comments are mojibake from a prior encoding round-trip — don't "fix" them blindly.
- `main.cpp` is a scratch/demo harness — large commented-out blocks are intentional alternative scenes (in-place voxels, per-pixel z-buffer debug draw, etc.). Avoid sweeping cleanup unless asked.
