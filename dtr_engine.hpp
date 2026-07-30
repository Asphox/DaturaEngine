#ifndef DTR_ENGINE_HPP
#define DTR_ENGINE_HPP

#include "dtr_task_scheduler.hpp"
#include "dtr_terrain_renderer.h"
#include "dtr_billboard_sprite_renderer.h"
#include "dtr_graphical_context.hpp"
#include "dtr.h"

#include <unordered_map>
#include <shared_mutex>
#include <variant>

class DTR_CEngine
{
public:
	DTR_CEngine();
	~DTR_CEngine() = default;
	DTR_CTaskScheduler& get_task_scheduler() { return m_task_scheduler; }

	// Options management (all thread-safe).
	DTR_Error	set_option(const char* option_name, const void* option_value);
	DTR_Error	get_option(const char* option_name, void** option_value_out) const;
	DTR_Error	get_option_type(const char* option_name, DTR_OptionType* option_type_out) const;
	DTR_Error	add_custom_option(const char* option_name, DTR_OptionType option_type, const void* default_value);
	size_t		get_engine_thread_id() const { return m_engine_thread_id; }
	DTR_CGraphicalContext& get_graphical_context() { return m_graphical_context; }

	// --- Run / render-backend state (windowing, app callbacks, per-frame dt) ---
	// The backend + callbacks are set by dtr_run; the frame step (dtr_backend.cpp)
	// reads them. Storage lives here (single source of truth); the graphical-context
	// C accessors delegate to these.
	DTR_RenderBackend&        get_backend()        { return m_backend; }
	void                      set_backend(const DTR_RenderBackend& backend) { m_backend = backend; }
	DTR_AppCallbacks&         get_callbacks()       { return m_callbacks; }
	void                      set_callbacks(const DTR_AppCallbacks& callbacks) { m_callbacks = callbacks; }
	DTR_WindowConfig&         get_window_config()   { return m_window_config; }
	void                      set_window_config(const DTR_WindowConfig& cfg) { m_window_config = cfg; }
	const DTR_TerrainMapVoxel* get_terrain_map() const { return m_terrain_map; }
	uint32_t                  get_max_dc_per_ray() const { return m_max_dc_per_ray; }
	void                      set_terrain(const DTR_TerrainMapVoxel* map, uint32_t max_dc_per_ray)
	                          { m_terrain_map = map; m_max_dc_per_ray = max_dc_per_ray; }
	uint32_t                  get_draw_limit() const { return m_draw_limit; }
	void                      set_draw_limit(uint32_t limit) { m_draw_limit = limit; }
	float                     get_frame_dt() const { return m_frame_dt; }
	void                      set_frame_dt(float dt) { m_frame_dt = dt; }
	uint32_t                  get_frame_dc_count() const { return m_frame_dc_count; }
	void                      set_frame_dc_count(uint32_t n) { m_frame_dc_count = n; }

private:

	// init engine base options
	void __init_base_options();

	// Task scheduler for managing tasks.
	DTR_CTaskScheduler		m_task_scheduler;
	// The engine thread id.
	std::atomic<size_t>			m_engine_thread_id;

	// Options storage.
	// Supports multiple types using a union.
	using OptionValue = std::variant<intptr_t, float, std::string, std::wstring, void*>;
	std::unordered_map<std::string, OptionValue>			m_options;
	mutable std::shared_mutex								m_options_mutex;

	DTR_CGraphicalContext									m_graphical_context;

	// Run / render-backend state (see accessors above).
	DTR_RenderBackend			m_backend{};
	DTR_AppCallbacks			m_callbacks{};
	DTR_WindowConfig			m_window_config{};
	const DTR_TerrainMapVoxel*	m_terrain_map = nullptr;
	uint32_t					m_max_dc_per_ray = 0;
	uint32_t					m_draw_limit = UINT32_MAX;   // no slow-mo throttle by default
	float						m_frame_dt = 0.0f;
	uint32_t					m_frame_dc_count = 0;        // FILLED_RECTs presented last frame (stats/slow-mo)
};

#endif // DTR_ENGINE_HPP

