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
};

#endif // DTR_ENGINE_HPP

