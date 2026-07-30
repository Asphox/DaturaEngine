#ifndef DTR_BACKEND_INTERNAL_HPP
#define DTR_BACKEND_INTERNAL_HPP

// Engine-internal glue shared between the backend-agnostic orchestration
// (dtr_backend.cpp) and the concrete render backends (dtr_sokol_backend.cpp).
// NOT part of the public C API. Both sides are compiled as C++ so plain C++
// linkage is fine.

#include "dtr_backend.h"

// --- Called BY a render backend, once per frame / per event / at lifecycle ---
// Centralize the fixed callback ordering so all backends behave identically.

// Runs the CPU/engine part of a frame: stores dt, polls tasks, clears buffers,
// then on_frame_begin -> (frame_started) -> on_before_terrain -> terrain stage
// -> on_after_terrain -> sprite stage -> (frame_ended) -> terminate stream.
// The backend converts the produced draw-command stream to GPU + presents AFTER
// this returns, then calls dtr_frame_end.
void dtr_frame_produce(DTR_Engine* engine, float dt);

void dtr_app_init(DTR_Engine* engine);                             // -> on_init
void dtr_frame_end(DTR_Engine* engine);                            // -> on_frame_end (after present)
void dtr_dispatch_event(DTR_Engine* engine, const DTR_Event* e);   // -> on_event
void dtr_app_cleanup(DTR_Engine* engine);                          // -> on_cleanup

// --- Accessors a backend needs while running ---
const DTR_WindowConfig*  dtr_window_config(DTR_Engine* engine);
uint32_t                 dtr_draw_limit(DTR_Engine* engine);       // UINT32_MAX == unlimited
void                     dtr_set_frame_dc_count(DTR_Engine* engine, uint32_t n); // report presented rect count

// --- The built-in default backend, defined in dtr_sokol_backend.cpp ---
const DTR_RenderBackend* dtr_default_sokol_backend(void);

#endif // DTR_BACKEND_INTERNAL_HPP
