// Description: C API implementation for the DTR engine.

#include "dtr.h"

#include <new>

#include "dtr_engine.hpp"
#include "dtr_sprite.hpp"

DTR_Engine* dtr_create_engine()
{
	// nothrow so an allocation failure returns NULL across the C boundary instead of letting
	// std::bad_alloc escape extern "C" (which would terminate, esp. with exceptions disabled).
	DTR_CEngine* engine = new (std::nothrow) DTR_CEngine();
	return reinterpret_cast<DTR_Engine*>(engine);
}

void dtr_destroy_engine(DTR_Engine* engine)
{
	DTR_CEngine* eng = reinterpret_cast<DTR_CEngine*>(engine);
	delete eng;
}


// ========== Options management ==========
DTR_Error	dtr_engine_set_option(DTR_Engine* engine, const char* option_name, const void* option_value)
{
	DTR_CEngine* eng = reinterpret_cast<DTR_CEngine*>(engine);
	return eng->set_option(option_name, option_value);
}

DTR_Error	dtr_engine_get_option(DTR_Engine* engine, const char* option_name, void** option_value_out)
{
	DTR_CEngine* eng = reinterpret_cast<DTR_CEngine*>(engine);
	return eng->get_option(option_name, reinterpret_cast<void**>(option_value_out));
}

DTR_Error	dtr_engine_add_custom_option(DTR_Engine* engine, const char* option_name, DTR_OptionType option_type, const void* default_value)
{
	DTR_CEngine* eng = reinterpret_cast<DTR_CEngine*>(engine);
	return eng->add_custom_option(option_name, option_type, default_value);
}

DTR_Error	dtr_engine_get_option_type(DTR_Engine* engine, const char* option_name, DTR_OptionType* option_type_out)
{
	DTR_CEngine* eng = reinterpret_cast<DTR_CEngine*>(engine);
	return eng->get_option_type(option_name, option_type_out);
}
// =======================================

// =========== Task management ===========

void dtr_engine_set_size_thread_pool(DTR_Engine* engine, size_t nb_threads)
{
	DTR_CEngine* eng = reinterpret_cast<DTR_CEngine*>(engine);
	DTR_CTaskScheduler& sched = eng->get_task_scheduler();
	sched.set_size_thread_pool(nb_threads);
}

DTR_Job dtr_engine_execute_tasks(DTR_Engine* engine, const DTR_Task* tasks, size_t nb_task, DTR_ExecuteTasksPolicy policy)
{
	DTR_CEngine* eng = reinterpret_cast<DTR_CEngine*>(engine);
	DTR_CTaskScheduler& sched = eng->get_task_scheduler();
	return sched.execute_tasks(tasks, nb_task, policy);
}

size_t	dtr_engine_get_nb_pending_tasks(DTR_Engine* engine)
{
	DTR_CEngine* eng = reinterpret_cast<DTR_CEngine*>(engine);
	DTR_CTaskScheduler& sched = eng->get_task_scheduler();
	return sched.get_nb_pending_tasks();
}

size_t 	dtr_engine_get_nb_in_progress_tasks(DTR_Engine* engine)
{
	DTR_CEngine* eng = reinterpret_cast<DTR_CEngine*>(engine);
	DTR_CTaskScheduler& sched = eng->get_task_scheduler();
	return sched.get_nb_in_progress_tasks();
}

size_t 	dtr_engine_get_nb_pending_tasks_in_job(DTR_Engine* engine, DTR_Job job_id)
{
	DTR_CEngine* eng = reinterpret_cast<DTR_CEngine*>(engine);
	DTR_CTaskScheduler& sched = eng->get_task_scheduler();
	return sched.get_nb_pending_tasks_in_job(job_id);
}

size_t 	dtr_engine_get_nb_in_progress_tasks_in_job(DTR_Engine* engine, DTR_Job job_id)
{
	DTR_CEngine* eng = reinterpret_cast<DTR_CEngine*>(engine);
	DTR_CTaskScheduler& sched = eng->get_task_scheduler();
	return sched.get_nb_in_progress_tasks_in_job(job_id);
}

void dtr_engine_wait_for_job(DTR_Engine* engine, DTR_Job job_id)
{
	DTR_CEngine* eng = reinterpret_cast<DTR_CEngine*>(engine);
	DTR_CTaskScheduler& sched = eng->get_task_scheduler();
	sched.wait_for_job(job_id);
}

void dtr_engine_poll_tasks(DTR_Engine* engine)
{
	DTR_CEngine* eng = reinterpret_cast<DTR_CEngine*>(engine);
	DTR_CTaskScheduler& sched = eng->get_task_scheduler();
	sched.poll_tasks_in_current_thread();
}

DTR_Job dtr_engine_execute_tasks_in_thread(DTR_Engine* engine, const DTR_Task* tasks, size_t nb_task, size_t target_thread_id)
{
	DTR_CEngine* eng = reinterpret_cast<DTR_CEngine*>(engine);
	DTR_CTaskScheduler& sched = eng->get_task_scheduler();
	return sched.execute_tasks_in_thread(tasks, nb_task, target_thread_id);
}

size_t dtr_engine_get_thread_id(DTR_Engine* engine)
{
	DTR_CEngine* eng = reinterpret_cast<DTR_CEngine*>(engine);
	return eng->get_engine_thread_id();
}

int	dtr_engine_is_job_completed(DTR_Engine* engine, DTR_Job job_id)
{
	DTR_CEngine* eng = reinterpret_cast<DTR_CEngine*>(engine);
	DTR_CTaskScheduler& sched = eng->get_task_scheduler();
	size_t pending = sched.get_nb_pending_tasks_in_job(job_id);
	size_t in_progress = sched.get_nb_in_progress_tasks_in_job(job_id);
	return (pending == 0 && in_progress == 0) ? 1 : 0;
}
// =======================================

// ========== Graphical context ==========

DTR_GraphicalContext* dtr_engine_get_graphical_context(DTR_Engine* engine)
{
	DTR_CEngine* eng = reinterpret_cast<DTR_CEngine*>(engine);
	return reinterpret_cast<DTR_GraphicalContext*>(&(eng->get_graphical_context()));
}

DTR_Engine* dtr_graphical_context_get_engine(DTR_GraphicalContext* context)
{
	DTR_CGraphicalContext* ctx = reinterpret_cast<DTR_CGraphicalContext*>(context);
	return reinterpret_cast<DTR_Engine*>(&ctx->get_engine());
}

DTR_Camera* dtr_graphical_context_get_camera(DTR_GraphicalContext* context)
{
	DTR_CGraphicalContext* ctx = reinterpret_cast<DTR_CGraphicalContext*>(context);
	return reinterpret_cast<DTR_Camera*>(&ctx->get_camera());
}

DTR_DrawCommand* dtr_graphical_context_get_draw_command_buffer(DTR_GraphicalContext* context)
{
	DTR_CGraphicalContext* ctx = reinterpret_cast<DTR_CGraphicalContext*>(context);
	return reinterpret_cast<DTR_DrawCommand*>(ctx->get_draw_command_buffer());
}

DTR_Error dtr_graphical_context_claim_draw_commands(DTR_GraphicalContext* context, uint32_t reserve_n, uint32_t* OUT_start_index)
{
	DTR_CGraphicalContext* ctx = reinterpret_cast<DTR_CGraphicalContext*>(context);
	return ctx->push_n_draw_commands(reserve_n, OUT_start_index);
}

zbuffer16_t* dtr_graphical_context_get_zbuffer(DTR_GraphicalContext* context)
{
	DTR_CGraphicalContext* ctx = reinterpret_cast<DTR_CGraphicalContext*>(context);
	return reinterpret_cast<zbuffer16_t*>(ctx->get_zbuffer());
}

DTR_GraphicalPipeline* dtr_graphical_context_get_graphical_pipeline(DTR_GraphicalContext* context)
{
	DTR_CGraphicalContext* ctx = reinterpret_cast<DTR_CGraphicalContext*>(context);
	return reinterpret_cast<DTR_GraphicalPipeline*>(&ctx->get_graphical_pipeline());
}

void dtr_graphical_context_set_graphical_pipeline(DTR_GraphicalContext* context, const DTR_GraphicalPipeline* pipeline)
{
	if (context == nullptr || pipeline == nullptr)
		return;
	DTR_CGraphicalContext* ctx = reinterpret_cast<DTR_CGraphicalContext*>(context);
	DTR_GraphicalPipeline& gp = ctx->get_graphical_pipeline();
	gp = *pipeline;
}

void dtr_graphical_context_render_frame(DTR_GraphicalContext* context,
                                        const DTR_TerrainMapVoxel* terrain_map,
                                        uint32_t max_draw_commands_per_ray)
{
	if (context == nullptr)
		return;
	DTR_CGraphicalContext* ctx = reinterpret_cast<DTR_CGraphicalContext*>(context);
	const DTR_GraphicalPipeline& pipeline = ctx->get_graphical_pipeline();

	if (pipeline.frame_started != nullptr)
		pipeline.frame_started();

	if (pipeline.terrain_renderer != nullptr && terrain_map != nullptr)
	{
		DTR_ParamTerrainRenderer renderer_params;
		renderer_params.graphical_context = context;
		renderer_params.max_draw_commands_per_ray = max_draw_commands_per_ray;
		renderer_params.terrain_map = terrain_map;
		pipeline.terrain_renderer(&renderer_params);
	}

	// Billboard stage: draw every sprite declared to the context (built-in .dtrs
	// sampler), through the pipeline's billboard renderer.
	dtr__render_context_sprites(context);

	if (pipeline.frame_ended != nullptr)
		pipeline.frame_ended();

	// Terminate the draw-command stream so consumers know where to stop walking.
	// Always in bounds, even if the buffer saturated (see terminate_stream).
	ctx->terminate_stream();
}

void dtr_graphical_context_set_render_resolution(DTR_GraphicalContext* context, uint16_t width, uint16_t height)
{
	DTR_CGraphicalContext* ctx = reinterpret_cast<DTR_CGraphicalContext*>(context);
	ctx->set_render_resolution(width, height);
}

void dtr_graphical_context_get_render_resolution(DTR_GraphicalContext* context, uint16_t* OUT_width, uint16_t* OUT_height)
{
	if (context == nullptr || OUT_width == nullptr || OUT_height == nullptr)
		return;
	DTR_CGraphicalContext* ctx = reinterpret_cast<DTR_CGraphicalContext*>(context);
	ctx->get_render_resolution(*OUT_width, *OUT_height);
}

void dtr_graphical_context_clear(DTR_GraphicalContext* context)
{
	DTR_CGraphicalContext* ctx = reinterpret_cast<DTR_CGraphicalContext*>(context);
	ctx->clear();
}

void dtr_graphical_context_set_max_nb_draw_commands(DTR_GraphicalContext* context, size_t max_nb_draw_commands)
{
	DTR_CGraphicalContext* ctx = reinterpret_cast<DTR_CGraphicalContext*>(context);
	// Resize draw command buffer
	ctx->set_max_nb_draw_commands(max_nb_draw_commands);
}

// =======================================