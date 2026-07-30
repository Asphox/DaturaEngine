#ifndef DTR_BACKEND_H
#define DTR_BACKEND_H

// Windowing + presentation layer for the engine.
//
// Historically the application (main.cpp) owned sokol: the window, the frame
// loop, the GPU pipeline and the event handling. That is now internal to the
// engine, behind a PLUGGABLE render backend. The default backend is sokol_app +
// sokol_gfx (D3D11); an alternate backend can be supplied with
// dtr_set_render_backend() (e.g. one loaded from a DLL).
//
// The application:
//   1. creates an engine, loads its data, sets the terrain on the context,
//   2. fills a DTR_WindowConfig + a DTR_AppCallbacks (the lifecycle + event
//      hooks holding its own logic),
//   3. calls dtr_run(), which blocks until the window closes.
//
// The frame ORCHESTRATION (poll/clear, the callback ordering, terrain + sprite
// stages, stream termination) is centralized engine-side so every backend
// behaves identically; a backend only owns the OS loop and the GPU work.

#include <stdint.h>
#include "dtr_event.h"
#include "dtr_error.h"

#ifdef __cplusplus
extern "C" {
#endif

// Opaque engine handles (same identical-typedef idiom as dtr.h / the .hpp views).
typedef struct DTR_Engine DTR_Engine;
typedef struct DTR_GraphicalContext DTR_GraphicalContext;
struct DTR_TerrainMapVoxel;

// -------------------------------------------------------------------------
// Window / run configuration
// -------------------------------------------------------------------------
typedef struct DTR_WindowConfig
{
    uint16_t    width;          // window client size
    uint16_t    height;
    uint16_t    render_width;   // internal render resolution (0 => = window size)
    uint16_t    render_height;
    const char* title;
    int         high_dpi;       // bool
    int         sample_count;   // MSAA sample count (0/1 = none)
    int         vsync;          // vsync (0 = off, 1 = on)
    int         fullscreen;     // bool
} DTR_WindowConfig;

// -------------------------------------------------------------------------
// Application callbacks (all optional; NULL is skipped). They run on the
// engine/main thread. Each receives the engine handle + the user_data pointer;
// get the graphical context via dtr_engine_get_graphical_context(engine), and
// the frame delta-time via dtr_graphical_context_get_frame_dt.
// -------------------------------------------------------------------------
typedef struct DTR_AppCallbacks
{
    void (*on_init)(DTR_Engine* engine, void* user_data);          // GPU ready; declare sprites, set camera
    void (*on_frame_begin)(DTR_Engine* engine, void* user_data);   // start of frame (move camera, advance sprites)
    void (*on_before_terrain)(DTR_Engine* engine, void* user_data);// just before the terrain stage
    void (*on_after_terrain)(DTR_Engine* engine, void* user_data); // just after the terrain stage (before sprites)
    void (*on_frame_end)(DTR_Engine* engine, void* user_data);     // after the frame is presented
    void (*on_event)(const DTR_Event* e, DTR_Engine* engine, void* user_data);
    void (*on_cleanup)(DTR_Engine* engine, void* user_data);       // window closing; release app resources
    void* user_data;
} DTR_AppCallbacks;

// -------------------------------------------------------------------------
// Pluggable render backend. The built-in default is sokol/D3D11. `run` owns the
// OS message loop and MUST, once per frame, drive the shared engine frame step
// (produce draw commands -> present) and dispatch translated DTR_Events.
// -------------------------------------------------------------------------
typedef struct DTR_RenderBackend
{
    const char* name;
    // Opens the window + GPU device and runs the blocking loop until quit.
    DTR_Error (*run)(DTR_Engine* engine, const DTR_WindowConfig* cfg);
    // Relative-mouse capture (mouse-look). May be NULL.
    void (*set_mouse_locked)(int locked);
    // Ask the loop to exit. May be NULL.
    void (*request_quit)(void);
} DTR_RenderBackend;

// -------------------------------------------------------------------------
// Run / backend API
// -------------------------------------------------------------------------

/**
* @brief Opens a window and runs the render loop until the window is closed.
*        Blocks. Uses the engine's active render backend (sokol by default).
*
* @note Set the terrain first with dtr_graphical_context_set_terrain so the
*       frame step has something to rasterize.
*/
DTR_Error dtr_run(DTR_Engine* engine, const DTR_WindowConfig* cfg, const DTR_AppCallbacks* callbacks);

/**
* @brief Overrides the active render backend (e.g. one populated from a DLL).
*        Must be called before dtr_run. Copies the vtable by value.
*/
void dtr_set_render_backend(DTR_Engine* engine, const DTR_RenderBackend* backend);

/** @brief Toggles relative-mouse capture through the active backend. */
void dtr_set_mouse_locked(DTR_Engine* engine, int locked);

/** @brief Requests the render loop to exit through the active backend. */
void dtr_request_quit(DTR_Engine* engine);

// -------------------------------------------------------------------------
// Per-frame state on the graphical context (used inside the callbacks)
// -------------------------------------------------------------------------

/**
* @brief Seconds elapsed since the previous frame (as measured by the backend).
*        Valid inside the frame/lifecycle callbacks.
*/
float dtr_graphical_context_get_frame_dt(DTR_GraphicalContext* context);

/**
* @brief Sets the terrain the frame step rasterizes, plus the per-column span cap.
*        Typically called once in on_init; may be changed between frames.
*/
void dtr_graphical_context_set_terrain(DTR_GraphicalContext* context,
                                       const struct DTR_TerrainMapVoxel* terrain_map,
                                       uint32_t max_draw_commands_per_ray);

/**
* @brief Optional debug throttle: caps how many FILLED_RECT draw commands the
*        backend converts/presents this frame (the "slow-mo reveal").
*        UINT32_MAX means no limit; 0 presents nothing. Default is unlimited.
*/
void dtr_graphical_context_set_draw_limit(DTR_GraphicalContext* context, uint32_t max_filled_rects);

/**
* @brief Number of FILLED_RECT draw commands the backend actually converted and
*        presented on the last frame (for stats / slow-mo bookkeeping). Valid
*        from on_frame_end.
*/
uint32_t dtr_graphical_context_get_frame_draw_command_count(DTR_GraphicalContext* context);

#ifdef __cplusplus
}
#endif

#endif // DTR_BACKEND_H
