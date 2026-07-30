// dtr_backend.cpp
// ---------------
// Backend-agnostic run orchestration + the public run/backend C API.
//
// The concrete window/GPU work lives in a render backend (dtr_sokol_backend.cpp
// by default). This file owns the FIXED per-frame ordering so every backend
// behaves identically: a backend calls dtr_frame_produce (which produces the
// draw-command stream and fires the app's frame/terrain hooks), does its GPU
// present, then calls dtr_frame_end. Events are routed through
// dtr_dispatch_event.

#include "dtr_engine.hpp"
#include "dtr_sprite.hpp"           // dtr_render_context_sprites
#include "dtr_backend_internal.hpp"

#include <cstdint>

static inline DTR_CEngine* as_engine(DTR_Engine* e)
{
	return reinterpret_cast<DTR_CEngine*>(e);
}

// Opaque handle for the engine's single graphical context (same cast idiom as dtr.cpp).
static inline DTR_GraphicalContext* ctx_handle(DTR_CEngine* eng)
{
	return reinterpret_cast<DTR_GraphicalContext*>(&eng->get_graphical_context());
}

// ============================ Shared orchestration ============================
// (C++ linkage; declared in dtr_backend_internal.hpp, called by render backends.)

void dtr_app_init(DTR_Engine* engine)
{
	DTR_CEngine* eng = as_engine(engine);
	const DTR_AppCallbacks& cb = eng->get_callbacks();
	if (cb.on_init)
		cb.on_init(engine, cb.user_data);
}

void dtr_frame_produce(DTR_Engine* engine, float dt)
{
	DTR_CEngine* eng = as_engine(engine);
	eng->set_frame_dt(dt);

	DTR_GraphicalContext* gc = ctx_handle(eng);
	DTR_CGraphicalContext& ctx = eng->get_graphical_context();
	const DTR_AppCallbacks& cb = eng->get_callbacks();
	const DTR_GraphicalPipeline& pipe = ctx.get_graphical_pipeline();

	// Finish the previous frame's pinned tasks, then reset the buffers.
	dtr_engine_poll_tasks(engine);
	dtr_graphical_context_clear(gc);

	if (cb.on_frame_begin)
		cb.on_frame_begin(engine, cb.user_data);

	// Internal renderer-swap hook (orthogonal to the app callbacks).
	if (pipe.frame_started)
		pipe.frame_started();

	if (cb.on_before_terrain)
		cb.on_before_terrain(engine, cb.user_data);

	if (pipe.terrain_renderer && eng->get_terrain_map())
	{
		DTR_ParamTerrainRenderer params;
		params.graphical_context = gc;
		params.terrain_map = eng->get_terrain_map();
		params.max_draw_commands_per_ray = eng->get_max_dc_per_ray();
		pipe.terrain_renderer(&params);
	}

	if (cb.on_after_terrain)
		cb.on_after_terrain(engine, cb.user_data);

	// Billboard stage: draw every sprite declared to the context.
	dtr_render_context_sprites(gc);

	if (pipe.frame_ended)
		pipe.frame_ended();

	// Terminate the draw-command stream (always in bounds, even on saturation).
	ctx.terminate_stream();
}

void dtr_frame_end(DTR_Engine* engine)
{
	DTR_CEngine* eng = as_engine(engine);
	const DTR_AppCallbacks& cb = eng->get_callbacks();
	if (cb.on_frame_end)
		cb.on_frame_end(engine, cb.user_data);
}

void dtr_dispatch_event(DTR_Engine* engine, const DTR_Event* e)
{
	DTR_CEngine* eng = as_engine(engine);
	const DTR_AppCallbacks& cb = eng->get_callbacks();
	if (cb.on_event)
		cb.on_event(e, engine, cb.user_data);
}

void dtr_app_cleanup(DTR_Engine* engine)
{
	DTR_CEngine* eng = as_engine(engine);
	const DTR_AppCallbacks& cb = eng->get_callbacks();
	if (cb.on_cleanup)
		cb.on_cleanup(engine, cb.user_data);
}

const DTR_WindowConfig* dtr_window_config(DTR_Engine* engine)
{
	return &as_engine(engine)->get_window_config();
}

uint32_t dtr_draw_limit(DTR_Engine* engine)
{
	return as_engine(engine)->get_draw_limit();
}

void dtr_set_frame_dc_count(DTR_Engine* engine, uint32_t n)
{
	as_engine(engine)->set_frame_dc_count(n);
}

// ================================ Public C API ================================

extern "C" {

DTR_Error dtr_run(DTR_Engine* engine, const DTR_WindowConfig* cfg, const DTR_AppCallbacks* callbacks)
{
	if (engine == nullptr || cfg == nullptr)
		return DTR_EInvalidParameter;
	DTR_CEngine* eng = as_engine(engine);
	eng->set_window_config(*cfg);
	if (callbacks != nullptr)
		eng->set_callbacks(*callbacks);
	// Select the built-in sokol/D3D11 backend by default (unless the application
	// already installed one via dtr_set_render_backend). Done here rather than in
	// the engine ctor so the core engine has no hard dependency on the sokol TU.
	if (eng->get_backend().run == nullptr)
		eng->set_backend(*dtr_default_sokol_backend());
	DTR_RenderBackend& backend = eng->get_backend();
	if (backend.run == nullptr)
		return DTR_EFailure;
	// The backend owns the OS loop and drives dtr_frame_produce/end + dtr_dispatch_event.
	return backend.run(engine, &eng->get_window_config());
}

void dtr_set_render_backend(DTR_Engine* engine, const DTR_RenderBackend* backend)
{
	if (engine == nullptr || backend == nullptr)
		return;
	as_engine(engine)->set_backend(*backend);
}

void dtr_set_mouse_locked(DTR_Engine* engine, int locked)
{
	if (engine == nullptr)
		return;
	DTR_RenderBackend& backend = as_engine(engine)->get_backend();
	if (backend.set_mouse_locked)
		backend.set_mouse_locked(locked);
}

void dtr_request_quit(DTR_Engine* engine)
{
	if (engine == nullptr)
		return;
	DTR_RenderBackend& backend = as_engine(engine)->get_backend();
	if (backend.request_quit)
		backend.request_quit();
}

float dtr_graphical_context_get_frame_dt(DTR_GraphicalContext* context)
{
	if (context == nullptr)
		return 0.0f;
	DTR_CGraphicalContext* ctx = reinterpret_cast<DTR_CGraphicalContext*>(context);
	return ctx->get_engine().get_frame_dt();
}

void dtr_graphical_context_set_terrain(DTR_GraphicalContext* context,
                                       const DTR_TerrainMapVoxel* terrain_map,
                                       uint32_t max_draw_commands_per_ray)
{
	if (context == nullptr)
		return;
	DTR_CGraphicalContext* ctx = reinterpret_cast<DTR_CGraphicalContext*>(context);
	ctx->get_engine().set_terrain(terrain_map, max_draw_commands_per_ray);
}

void dtr_graphical_context_set_draw_limit(DTR_GraphicalContext* context, uint32_t max_filled_rects)
{
	if (context == nullptr)
		return;
	DTR_CGraphicalContext* ctx = reinterpret_cast<DTR_CGraphicalContext*>(context);
	// Stored as-is: UINT32_MAX == unlimited, 0 == present nothing (slow-mo start).
	ctx->get_engine().set_draw_limit(max_filled_rects);
}

uint32_t dtr_graphical_context_get_frame_draw_command_count(DTR_GraphicalContext* context)
{
	if (context == nullptr)
		return 0u;
	DTR_CGraphicalContext* ctx = reinterpret_cast<DTR_CGraphicalContext*>(context);
	return ctx->get_engine().get_frame_dc_count();
}

} // extern "C"
