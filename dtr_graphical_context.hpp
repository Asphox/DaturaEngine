#ifndef DTR_GRAPHICAL_CONTEXT_HPP
#define DTR_GRAPHICAL_CONTEXT_HPP

#include <atomic>
#include <vector>

#include "dtr_camera.h"
#include "dtr_graphical_pipeline.h"
#include "dtr_draw_command.h"
#include "dtr_error.h"

typedef uint16_t zbuffer16_t;

class DTR_CEngine;
struct DTR_Camera;
struct DTR_CSprite;
struct DTR_CSpriteAsset;

class DTR_CGraphicalContext
{
public:
	DTR_CGraphicalContext(DTR_CEngine& engine);
	~DTR_CGraphicalContext();
	DTR_CEngine& get_engine() { return m_engine; }
	DTR_Camera& get_camera() { return m_camera; }
	DTR_GraphicalPipeline& get_graphical_pipeline() { return m_graphical_pipeline; }
	DTR_DrawCommand* get_draw_command_buffer() { return m_draw_command_buffer.data(); }
	size_t next_free_draw_command_index() const { return m_next_free_draw_command_index.load(); }
	DTR_Error push_n_draw_commands(uint32_t nb_draw_commands, uint32_t* OUT_start_index);
	// Writes the terminating DTR_DCT_END, always in bounds (see .cpp). Call once per frame
	// after all pipeline stages have finished claiming commands.
	void terminate_stream();
	void set_max_nb_draw_commands(size_t max_nb_draw_commands);
	zbuffer16_t* get_zbuffer() { return m_zbuffer.data(); }
	void set_render_resolution(uint16_t width, uint16_t height);
	void get_render_resolution(uint16_t& width_out, uint16_t& height_out) const
	{
		width_out = m_width_render_resolution;
		height_out = m_height_render_resolution;
	}
	void clear();

	// --- declared sprite instances (owned; persist across frames) ---
	DTR_CSprite* add_sprite(const DTR_CSpriteAsset* asset);
	void remove_sprite(DTR_CSprite* sprite);
	std::vector<DTR_CSprite*>& sprites() { return m_sprites; }

private:
	DTR_CEngine&						m_engine;
	DTR_Camera							m_camera;
	DTR_GraphicalPipeline				m_graphical_pipeline;
	std::vector<DTR_DrawCommand>		m_draw_command_buffer;
	std::atomic<size_t>					m_next_free_draw_command_index;
	std::vector<zbuffer16_t>			m_zbuffer;
	uint16_t							m_width_render_resolution;
	uint16_t							m_height_render_resolution;
	std::vector<DTR_CSprite*>			m_sprites;
};

#endif // DTR_GRAPHICAL_CONTEXT_HPP

