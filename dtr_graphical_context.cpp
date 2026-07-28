#include "dtr_graphical_context.hpp"
#include "dtr_engine.hpp"
#include "dtr_sprite.hpp"

#include <algorithm>

// Default draw-command buffer capacity when the application does not override it
// via dtr_graphical_context_set_max_nb_draw_commands. Deliberately NOT tied to the
// render resolution: the terrain renderer's usage is driven by scene complexity
// (mipmaps keep it well under this), not by pixel count.
#define DTR_DEFAULT_MAX_DRAW_COMMANDS 1000000u

DTR_CGraphicalContext::DTR_CGraphicalContext(DTR_CEngine& engine)
	: m_engine(engine)
	, m_camera{}
	, m_graphical_pipeline{}
	, m_draw_command_buffer{}
	, m_next_free_draw_command_index(0)
	, m_zbuffer{}
	, m_width_render_resolution(0)
	, m_height_render_resolution(0)
	, m_sprites{}
{
	m_draw_command_buffer.resize(DTR_DEFAULT_MAX_DRAW_COMMANDS);
}

DTR_CGraphicalContext::~DTR_CGraphicalContext()
{
	for (DTR_CSprite* s : m_sprites)
		delete s;
}

DTR_CSprite* DTR_CGraphicalContext::add_sprite(const DTR_CSpriteAsset* asset)
{
	DTR_CSprite* s = new (std::nothrow) DTR_CSprite();
	if (!s)
		return nullptr;
	s->asset = asset;
	m_sprites.push_back(s);
	return s;
}

void DTR_CGraphicalContext::remove_sprite(DTR_CSprite* sprite)
{
	auto it = std::find(m_sprites.begin(), m_sprites.end(), sprite);
	if (it != m_sprites.end())
	{
		delete *it;
		m_sprites.erase(it);
	}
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
	// Reserve first, validate the returned range second. fetch_add is the single
	// atomic point, so concurrent claimers each get a disjoint slice and we never
	// hand out a range that runs past the buffer (which would OOB the caller's copy).
	// A failed claim still advances the counter -> subsequent claims also fail, which
	// is fine (all reset by clear() each frame).
	// The LAST slot is reserved so terminate_stream() can always write an END in bounds:
	// claims are capped at size()-1, never touching index size()-1.
	const size_t capacity = m_draw_command_buffer.size();
	if (capacity == 0)
		return DTR_EOutOfSpace;
	const uint32_t start = m_next_free_draw_command_index.fetch_add(nb_draw_commands);
	if ((size_t)start + nb_draw_commands > capacity - 1)
		return DTR_EOutOfSpace;

	*OUT_start_index = start;
	return DTR_ESuccess;
}

void DTR_CGraphicalContext::terminate_stream()
{
	// Guarantee the command stream is ALWAYS terminated within bounds. push_n_draw_commands
	// reserves the final slot, so when the claim count fits (no saturation) END goes right
	// after the last command; on overflow the whole frame is dropped (END at index 0) rather
	// than left unterminated -- an unterminated stream would send the consumer walking off the
	// end of the buffer (OOB read / runaway loop).
	const size_t capacity = m_draw_command_buffer.size();
	if (capacity == 0)
		return;
	const size_t used = m_next_free_draw_command_index.load();
	const size_t end_index = (used <= capacity - 1) ? used : 0; // saturated -> drop frame
	m_draw_command_buffer[end_index].type = DTR_DCT_END;
}

void DTR_CGraphicalContext::set_max_nb_draw_commands(size_t max_nb_draw_commands)
{
	m_draw_command_buffer.resize(max_nb_draw_commands);
}
