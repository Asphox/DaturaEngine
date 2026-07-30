// dtr_sokol_backend.cpp
// ---------------------
// Built-in default render backend: sokol_app (window + input) + sokol_gfx
// (D3D11) presenting the engine's draw-command stream as instanced rectangles.
//
// This is decl-only for sokol (the single SOKOL_IMPL lives in dtr_sokol_impl.c).
// The OS loop is owned by sokol (sapp_run); each frame/event we drive the shared
// engine orchestration in dtr_backend.cpp (dtr_frame_produce / dtr_frame_end /
// dtr_dispatch_event) so the app callbacks fire in a backend-independent order.
//
// Everything here was previously inlined in main.cpp (the sokol callbacks, the
// HLSL shader, the pipeline/buffers, and VTC2SOKOL).

#include "sokol_app.h"
#include "sokol_gfx.h"
#include "sokol_glue.h"
#include "sokol_log.h"

#include "dtr.h"                    // public engine + backend C API
#include "dtr_backend_internal.hpp" // shared orchestration hooks
#include "dtr_draw_command.h"

#include <vector>
#include <cstdint>

// --- Instanced-rectangle rendering (unchanged from the old main.cpp path) -----
// One FILLED_RECT == one instance {left,right,bot,top,color} in render space
// (ligne 0 = bas). A static unit quad (4 corners) drives a TRIANGLE_STRIP; the
// vertex shader reconstructs each corner and maps it to NDC. 12 o/instance
// (4x int16 sent as SG_VERTEXFORMAT_SHORT4 / SINT + UBYTE4N color, no padding).
struct RectInstance { int16_t left, right, bot, top; uint32_t color; };

// Unit quad corners: corner.x -> left/right, corner.y -> bot/top. Strip order.
static const float QUAD_CORNERS[8] = { 0.f, 0.f,  1.f, 0.f,  0.f, 1.f,  1.f, 1.f };

// Vertex-shader uniform: render-coords -> NDC = (2/render_w, 2/render_h), padded
// to 16 bytes (HLSL cbuffer register b0).
struct VsParams { float scale_x, scale_y, pad0, pad1; };

// Instance ceiling = engine draw-command buffer capacity (1M). Sizes the GPU
// stream buffer (~12 MB) and bounds CPU emission.
static constexpr size_t MAX_RECTS = 1000000u;

// HLSL (D3D11). Per-vertex: a unit corner (0/1). Per-instance: the rect
// {left,right,bot,top} + color. ndc = coord * scale - 1 (row 0 = bottom).
static const char* VS_SRC = R"(
cbuffer vs_params : register(b0) {
    float4 scale;   // xy = (2/render_w, 2/render_h)
};
struct vs_in {
    float2 corner : POSITION;    // (0/1, 0/1) - per vertex
    int4   rect   : TEXCOORD0;   // left, right, bot, top - per instance (int16 -> SINT)
    float4 color  : COLOR;       // per instance
};
struct vs_out { float4 color : COLOR0; float4 pos : SV_Position; };
vs_out main(vs_in inp) {
    vs_out outp;
    float cx = (inp.corner.x < 0.5) ? (float)inp.rect.x : (float)inp.rect.y;   // left : right
    float cy = (inp.corner.y < 0.5) ? (float)inp.rect.z : (float)inp.rect.w;   // bot  : top (row 0 = bottom)
    outp.pos = float4(cx * scale.x - 1.0, cy * scale.y - 1.0, 0.0, 1.0);
    outp.color = inp.color;
    return outp;
}
)";

static const char* FS_SRC = R"(
float4 main(float4 color : COLOR0) : SV_Target {
    return color;
}
)";

// One window => one backend instance; file-static state is fine.
struct SokolBackendState
{
	DTR_Engine*               engine = nullptr;
	sg_pipeline               pip = {};
	sg_bindings               bind = {};
	sg_pass_action            pass_action = {};
	sg_buffer                 corner_buf = {};   // static unit quad
	sg_buffer                 inst_buf = {};     // per-instance rects, stream-updated
	std::vector<RectInstance> rects;
	float                     scale_x = 0.0f, scale_y = 0.0f;
};
static SokolBackendState s_bk;

// --- Draw-command stream -> instance array (ex-VTC2SOKOL) --------------------
// draw_limit == UINT32_MAX means "no limit" (see dtr_graphical_context_set_draw_limit).
static void convert_draw_commands(DTR_GraphicalContext* gc, std::vector<RectInstance>& rects, uint32_t draw_limit)
{
	DTR_DrawCommand* draw_command = dtr_graphical_context_get_draw_command_buffer(gc);
	rects.clear();

	size_t i = 0;
	while (draw_command[i].type != DTR_DCT_END)
	{
		if (draw_command[i].type == DTR_DCT_JUMP)
		{
			i += draw_command[i].jump.value;
			continue;
		}
		else if (draw_command[i].type == DTR_DCT_FILLED_RECT)
		{
			if (rects.size() >= (size_t)draw_limit)   // slow-mo reveal cap
				break;
			if (rects.size() >= MAX_RECTS)             // instance buffer cap
				break;
			const DTR_DrawCommand& cmd = draw_command[i];
			RectInstance ri;
			ri.left  = cmd.filled_rect.left;
			ri.right = cmd.filled_rect.right;
			ri.bot   = cmd.filled_rect.bot;
			ri.top   = cmd.filled_rect.top;
			ri.color = cmd.filled_rect.color.rgba;
			rects.push_back(ri);
		}
		++i;
	}
}

// --- sokol event -> DTR_Event -------------------------------------------------
static DTR_EventType translate_type(sapp_event_type t)
{
	switch (t)
	{
	case SAPP_EVENTTYPE_KEY_DOWN:       return DTR_EVT_KEY_DOWN;
	case SAPP_EVENTTYPE_KEY_UP:         return DTR_EVT_KEY_UP;
	case SAPP_EVENTTYPE_CHAR:           return DTR_EVT_CHAR;
	case SAPP_EVENTTYPE_MOUSE_DOWN:     return DTR_EVT_MOUSE_DOWN;
	case SAPP_EVENTTYPE_MOUSE_UP:       return DTR_EVT_MOUSE_UP;
	case SAPP_EVENTTYPE_MOUSE_MOVE:     return DTR_EVT_MOUSE_MOVE;
	case SAPP_EVENTTYPE_MOUSE_SCROLL:   return DTR_EVT_MOUSE_SCROLL;
	case SAPP_EVENTTYPE_RESIZED:        return DTR_EVT_RESIZED;
	case SAPP_EVENTTYPE_FOCUSED:        return DTR_EVT_FOCUS;
	case SAPP_EVENTTYPE_UNFOCUSED:      return DTR_EVT_UNFOCUS;
	case SAPP_EVENTTYPE_QUIT_REQUESTED: return DTR_EVT_QUIT_REQUESTED;
	default:                            return DTR_EVT_INVALID;
	}
}

// ================================ sokol callbacks ============================

static void sk_init(void* user_data)
{
	DTR_Engine* engine = (DTR_Engine*)user_data;
	s_bk.engine = engine;

	sg_desc gfx_desc = {};
	gfx_desc.environment = sglue_environment();
	gfx_desc.logger.func = slog_func;
	sg_setup(&gfx_desc);

	// --- Shader / pipeline / buffers (instanced rectangles) ---
	sg_shader_desc shd_desc = {};
	shd_desc.vertex_func.source = VS_SRC;
	shd_desc.vertex_func.entry = "main";
	shd_desc.fragment_func.source = FS_SRC;
	shd_desc.fragment_func.entry = "main";
	shd_desc.attrs[0].hlsl_sem_name = "POSITION"; shd_desc.attrs[0].hlsl_sem_index = 0;  // corner (per vertex)
	shd_desc.attrs[1].hlsl_sem_name = "TEXCOORD"; shd_desc.attrs[1].hlsl_sem_index = 0;  // rect   (per instance)
	shd_desc.attrs[2].hlsl_sem_name = "COLOR";    shd_desc.attrs[2].hlsl_sem_index = 0;  // color  (per instance)
	shd_desc.uniform_blocks[0].stage = SG_SHADERSTAGE_VERTEX;
	shd_desc.uniform_blocks[0].size = sizeof(VsParams);
	shd_desc.uniform_blocks[0].hlsl_register_b_n = 0;
	shd_desc.label = "voxtrot-rect-shader";
	sg_shader shd = sg_make_shader(&shd_desc);

	sg_pipeline_desc pip_desc = {};
	pip_desc.shader = shd;
	pip_desc.layout.buffers[1].step_func = SG_VERTEXSTEP_PER_INSTANCE;
	pip_desc.layout.attrs[0].buffer_index = 0; pip_desc.layout.attrs[0].format = SG_VERTEXFORMAT_FLOAT2;   // corner
	pip_desc.layout.attrs[1].buffer_index = 1; pip_desc.layout.attrs[1].format = SG_VERTEXFORMAT_SHORT4;   // left,right,bot,top (int16)
	pip_desc.layout.attrs[2].buffer_index = 1; pip_desc.layout.attrs[2].format = SG_VERTEXFORMAT_UBYTE4N;  // color RGBA8888
	pip_desc.primitive_type = SG_PRIMITIVETYPE_TRIANGLE_STRIP;
	pip_desc.colors[0].blend.enabled = true;
	pip_desc.colors[0].blend.src_factor_rgb = SG_BLENDFACTOR_SRC_ALPHA;
	pip_desc.colors[0].blend.dst_factor_rgb = SG_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
	pip_desc.colors[0].blend.op_rgb = SG_BLENDOP_ADD;
	pip_desc.colors[0].blend.src_factor_alpha = SG_BLENDFACTOR_ONE;
	pip_desc.colors[0].blend.dst_factor_alpha = SG_BLENDFACTOR_ZERO;
	pip_desc.colors[0].blend.op_alpha = SG_BLENDOP_ADD;
	pip_desc.label = "voxtrot-rect-pipeline";
	s_bk.pip = sg_make_pipeline(&pip_desc);

	sg_buffer_desc corner_desc = {};
	corner_desc.data.ptr = QUAD_CORNERS;
	corner_desc.data.size = sizeof(QUAD_CORNERS);
	corner_desc.label = "voxtrot-quad-corners";
	s_bk.corner_buf = sg_make_buffer(&corner_desc);

	sg_buffer_desc inst_desc = {};
	inst_desc.size = MAX_RECTS * sizeof(RectInstance);
	inst_desc.usage.vertex_buffer = true;
	inst_desc.usage.stream_update = true;
	inst_desc.label = "voxtrot-rect-instances";
	s_bk.inst_buf = sg_make_buffer(&inst_desc);

	s_bk.bind.vertex_buffers[0] = s_bk.corner_buf;
	s_bk.bind.vertex_buffers[1] = s_bk.inst_buf;
	s_bk.rects.reserve(1u << 18);

	// Internal render resolution comes from the window config; the engine's
	// renderer (zbuffer sizing) is set from the same numbers so scale + zbuffer agree.
	const DTR_WindowConfig* cfg = dtr_window_config(engine);
	const uint16_t render_w = cfg->render_width  ? cfg->render_width  : cfg->width;
	const uint16_t render_h = cfg->render_height ? cfg->render_height : cfg->height;
	DTR_GraphicalContext* gc = dtr_engine_get_graphical_context(engine);
	dtr_graphical_context_set_render_resolution(gc, render_w, render_h);
	s_bk.scale_x = 2.0f / (float)render_w;
	s_bk.scale_y = 2.0f / (float)render_h;

	s_bk.pass_action.colors[0].load_action = SG_LOADACTION_CLEAR;
	s_bk.pass_action.colors[0].clear_value = { 0.0f, 0.0f, 0.0f, 1.0f };

	// GPU + engine ready: hand off to the application.
	dtr_app_init(engine);
}

static void sk_frame(void* user_data)
{
	DTR_Engine* engine = (DTR_Engine*)user_data;

	// Produce this frame's draw-command stream (fires on_frame_begin / before /
	// after terrain hooks, terrain + sprite stages, stream terminator).
	const float dt = (float)sapp_frame_duration();
	dtr_frame_produce(engine, dt);

	// Convert the stream to GPU instances (respecting the optional slow-mo cap).
	DTR_GraphicalContext* gc = dtr_engine_get_graphical_context(engine);
	convert_draw_commands(gc, s_bk.rects, dtr_draw_limit(engine));
	dtr_set_frame_dc_count(engine, (uint32_t)s_bk.rects.size());

	if (!s_bk.rects.empty())
	{
		sg_range ir; ir.ptr = s_bk.rects.data(); ir.size = s_bk.rects.size() * sizeof(RectInstance);
		sg_update_buffer(s_bk.inst_buf, &ir);
	}

	sg_pass pass = {};
	pass.action = s_bk.pass_action;
	pass.swapchain = sglue_swapchain();
	sg_begin_pass(&pass);
	if (!s_bk.rects.empty())
	{
		sg_apply_pipeline(s_bk.pip);
		sg_apply_bindings(&s_bk.bind);
		VsParams vsp{ s_bk.scale_x, s_bk.scale_y, 0.0f, 0.0f };
		sg_range ur; ur.ptr = &vsp; ur.size = sizeof(vsp);
		sg_apply_uniforms(0, &ur);
		sg_draw(0, 4, (int)s_bk.rects.size());   // 4 strip verts x N instances
	}
	sg_end_pass();
	sg_commit();

	// Frame presented: fire on_frame_end (stats, slow-mo bookkeeping).
	dtr_frame_end(engine);
}

static void sk_event(const sapp_event* e, void* user_data)
{
	DTR_Engine* engine = (DTR_Engine*)user_data;

	DTR_Event ev = {};
	ev.type = translate_type(e->type);
	if (ev.type == DTR_EVT_INVALID)
		return;   // event we don't surface

	ev.key_code     = (DTR_KeyCode)e->key_code;   // values mirror sokol's
	ev.char_code    = e->char_code;
	ev.key_repeat   = e->key_repeat ? 1 : 0;
	ev.modifiers    = e->modifiers;               // DTR_MOD_* == SAPP_MODIFIER_*
	ev.mouse_button = (DTR_MouseButton)e->mouse_button;
	ev.mouse_x      = e->mouse_x;
	ev.mouse_y      = e->mouse_y;
	ev.mouse_dx     = e->mouse_dx;
	ev.mouse_dy     = e->mouse_dy;
	ev.scroll_x     = e->scroll_x;
	ev.scroll_y     = e->scroll_y;
	ev.window_width  = e->window_width;
	ev.window_height = e->window_height;

	dtr_dispatch_event(engine, &ev);
}

static void sk_cleanup(void* user_data)
{
	DTR_Engine* engine = (DTR_Engine*)user_data;
	dtr_app_cleanup(engine);   // let the app release its resources first
	sg_shutdown();              // releases all GPU resources
}

// ================================ Backend vtable =============================

static DTR_Error sokol_run(DTR_Engine* engine, const DTR_WindowConfig* cfg)
{
	sapp_desc desc = {};
	desc.user_data = engine;
	desc.init_userdata_cb = sk_init;
	desc.frame_userdata_cb = sk_frame;
	desc.event_userdata_cb = sk_event;
	desc.cleanup_userdata_cb = sk_cleanup;
	desc.width = cfg->width;
	desc.height = cfg->height;
	desc.window_title = cfg->title ? cfg->title : "Voxtrot";
	desc.high_dpi = cfg->high_dpi != 0;
	desc.sample_count = cfg->sample_count > 0 ? cfg->sample_count : 1;
	desc.swap_interval = cfg->vsync;
	desc.fullscreen = cfg->fullscreen != 0;
	desc.logger.func = slog_func;

	sapp_run(&desc);   // blocks until the window is closed
	return DTR_ESuccess;
}

static void sokol_set_mouse_locked(int locked)
{
	sapp_lock_mouse(locked != 0);
}

static void sokol_request_quit(void)
{
	sapp_quit();
}

const DTR_RenderBackend* dtr_default_sokol_backend(void)
{
	static const DTR_RenderBackend backend = {
		"sokol-d3d11",
		sokol_run,
		sokol_set_mouse_locked,
		sokol_request_quit,
	};
	return &backend;
}
