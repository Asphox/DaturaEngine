#include "dtr_engine.hpp"

DTR_CEngine::DTR_CEngine()
	: m_task_scheduler(*this, std::thread::hardware_concurrency())
	, m_engine_thread_id(std::hash<std::thread::id>()(std::this_thread::get_id()))
	, m_graphical_context(*this)
{
	m_graphical_context.get_graphical_pipeline().frame_started = nullptr;
	m_graphical_context.get_graphical_pipeline().terrain_renderer = dtr_terrain_renderer;
	m_graphical_context.get_graphical_pipeline().billboard_sprite_renderer = dtr_billboard_sprite_renderer;
	m_graphical_context.get_graphical_pipeline().frame_ended = nullptr;
	// m_backend is left zero-initialized here (see dtr_engine.hpp). The default
	// sokol backend is selected lazily in dtr_run (dtr_backend.cpp) so the core
	// engine keeps no hard link dependency on the sokol/D3D11 backend TU -- this
	// lets the headless test project link dtr_engine.cpp without sokol.
	__init_base_options();
}

void DTR_CEngine::__init_base_options()
{
	std::unique_lock write_lock(m_options_mutex);
	m_options[DTR_ENGINE_OPTION_TERRAIN_RENDERER_WORKER_COUNT] = static_cast<int32_t>(std::thread::hardware_concurrency());
}

DTR_Error	DTR_CEngine::set_option(const char* option_name, const void* option_value)
{
	std::unique_lock write_lock(m_options_mutex);
	auto it = m_options.find(option_name);
	if (it == m_options.end())
		return DTR_EUnknown;
	// Determine the type of the existing option and set the new value accordingly.
	if(std::holds_alternative<intptr_t>(it->second))
		it->second = reinterpret_cast<intptr_t&>(option_value);
	else if(std::holds_alternative<float>(it->second))
		it->second = reinterpret_cast<const float&>(option_value);
	else if(std::holds_alternative<std::string>(it->second))
		it->second = reinterpret_cast<const char*>(option_value);
	else if(std::holds_alternative<std::wstring>(it->second))
		it->second = reinterpret_cast<const wchar_t*>(option_value);
	else if(std::holds_alternative<void*>(it->second))
		it->second = *reinterpret_cast<void* const*>(option_value);
	else
	{
		return DTR_EUnknown;
	}
	return DTR_ESuccess;
}

DTR_Error	DTR_CEngine::get_option(const char* option_name, void** option_value_out) const
{
	if(option_value_out == nullptr)
		return DTR_EInvalidParameter;

	std::shared_lock read_lock(m_options_mutex);
	auto it = m_options.find(option_name);
	if (it == m_options.end())
		return DTR_EUnknown;
	// Determine the type of the existing option and get the value accordingly.
	if(std::holds_alternative<intptr_t>(it->second))
		*option_value_out = reinterpret_cast<void*>(std::get<intptr_t>(it->second));
	else if(std::holds_alternative<float>(it->second))
		*option_value_out = reinterpret_cast<void*>((int)std::get<float>(it->second));
	else if(std::holds_alternative<std::string>(it->second))
		*option_value_out = reinterpret_cast<void*>((char*)std::get<std::string>(it->second).c_str());
	else if(std::holds_alternative<std::wstring>(it->second))
		*option_value_out = reinterpret_cast<void*>((wchar_t*)std::get<std::wstring>(it->second).c_str());
	else if(std::holds_alternative<void*>(it->second))
		*option_value_out = std::get<void*>(it->second);
	else
	{
		return DTR_EUnknown;
	}
	return DTR_ESuccess;
}

DTR_Error	DTR_CEngine::get_option_type(const char* option_name, DTR_OptionType* option_type_out) const
{
	if(option_type_out == nullptr)
		return DTR_EInvalidParameter;
	std::shared_lock read_lock(m_options_mutex);
	auto it = m_options.find(option_name);
	if (it == m_options.end())
		return DTR_EUnknown;
	// Determine the type of the existing option and set the output type accordingly.
	if(std::holds_alternative<intptr_t>(it->second))
		*option_type_out = DTR_OT_Int;
	else if(std::holds_alternative<float>(it->second))
		*option_type_out = DTR_OT_Float;
	else if(std::holds_alternative<std::string>(it->second))
		*option_type_out = DTR_OT_String;
	else if(std::holds_alternative<std::wstring>(it->second))
		*option_type_out = DTR_OT_WString;
	else if(std::holds_alternative<void*>(it->second))
		*option_type_out = DTR_OT_Pointer;
	else
	{
		return DTR_EUnknown;
	}
	return DTR_ESuccess;
}

DTR_Error	DTR_CEngine::add_custom_option(const char* option_name, DTR_OptionType option_type, const void* default_value)
{
	std::unique_lock write_lock(m_options_mutex);
	auto it = m_options.find(option_name);
	if (it != m_options.end())
		return DTR_EAlreadyExists;
	// Add the new option with the specified type and default value.
	switch(option_type)
	{
		case DTR_OT_Int:
			m_options[option_name] = reinterpret_cast<const intptr_t&>(default_value);
			break;
		case DTR_OT_Float:
			m_options[option_name] = *reinterpret_cast<const float*>(default_value);
			break;
		case DTR_OT_String:
			m_options[option_name] = reinterpret_cast<const char*>(default_value);
			break;
		case DTR_OT_WString:
			m_options[option_name] = reinterpret_cast<const wchar_t*>(default_value);
			break;
		case DTR_OT_Pointer:
			m_options[option_name] = *reinterpret_cast<void* const*>(default_value);
			break;
		default:
			return DTR_EInvalidParameter;
	}
	return DTR_ESuccess;
}