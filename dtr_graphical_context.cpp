#include "dtr_graphical_context.hpp"
#include "dtr_engine.hpp"

DTR_CGraphicalContext::DTR_CGraphicalContext(DTR_CEngine& engine)
	: m_engine(engine)
	, m_camera{}
	, m_graphical_pipeline{}
	, m_draw_command_buffer{}
	, m_next_free_draw_command_index(0)
	, m_zbuffer{}
	, m_width_render_resolution(0)
	, m_height_render_resolution(0)
{

}

void DTR_CGraphicalContext::set_render_resolution(uint16_t width, uint16_t height)
{
	// We use a task to change the resolution in the rendering thread before the next frame starts (thread of the engine)
	auto& scheduler = m_engine.get_task_scheduler();
	DTR_Task resize_task;
	resize_task.priority = 1;
	resize_task.context.data_p_u16_u16._1 = this;
	resize_task.context.data_p_u16_u16._2 = width;
	resize_task.context.data_p_u16_u16._3 = height;
	resize_task.task_finalizer = nullptr;
	resize_task.task_function = [](const DTR_TaskContext* context)
	{
		DTR_CGraphicalContext* graphical_context = (DTR_CGraphicalContext*)(context->data_p_u16_u16._1);
		const uint16_t width = context->data_p_u16_u16._2;
		const uint16_t height = context->data_p_u16_u16._3;
		graphical_context->m_width_render_resolution = width;
		graphical_context->m_height_render_resolution = height;
		// Resize zbuffer
		size_t new_zbuffer_size = static_cast<size_t>(width) * static_cast<size_t>(height);
		graphical_context->m_zbuffer.resize(new_zbuffer_size);
	};

	scheduler.execute_tasks_in_thread(&resize_task, 1, m_engine.get_engine_thread_id());
}

void DTR_CGraphicalContext::clear()
{
	m_next_free_draw_command_index.store(0);
	std::fill(m_zbuffer.begin(), m_zbuffer.end(), UINT16_MAX);
	m_draw_command_buffer[0].type = DTR_DCT_END;
}

DTR_Error DTR_CGraphicalContext::push_n_draw_commands(uint32_t nb_draw_commands, uint32_t* OUT_start_index)
{
	if (OUT_start_index == nullptr)
		return DTR_EInvalidParameter;
	// if there is not enough space, error (for now
	if (m_draw_command_buffer.size() <= m_next_free_draw_command_index.load() + nb_draw_commands)
		return DTR_EOutOfSpace;

	*OUT_start_index = m_next_free_draw_command_index.fetch_add(nb_draw_commands);
	return DTR_ESuccess;
}

void DTR_CGraphicalContext::set_max_nb_draw_commands(size_t max_nb_draw_commands)
{
	m_draw_command_buffer.resize(max_nb_draw_commands);
}
