#ifndef DTR_H
#define DTR_H

#ifdef __cplusplus
extern "C" {
#endif 

#include "dtr_task.h"
#include "dtr_terrain_renderer.h"
#include "dtr_billboard_sprite_renderer.h"
#include "dtr_camera.h"
#include "dtr_graphical_pipeline.h"
#include "dtr_error.h"
#include "dtr_sprite.h"
#include "dtr_event.h"
#include "dtr_backend.h"

typedef struct DTR_Engine DTR_Engine;
typedef struct DTR_GraphicalContext DTR_GraphicalContext;
typedef uint16_t zbuffer16_t;

typedef enum DTR_OptionType
{
	DTR_OT_Int,
	DTR_OT_Float,
	DTR_OT_String,
	DTR_OT_WString,
	DTR_OT_Pointer,
}DTR_OptionType;


// =========================== Global engine management ====================
DTR_Engine* dtr_create_engine();
void		dtr_destroy_engine(DTR_Engine* engine);
// ========================================================================

// =========================== Options management ==========================

#define DTR_ENGINE_OPTION_TERRAIN_RENDERER_WORKER_COUNT "terrain_renderer_worker_count"

/**
* @brief Sets an option in the engine.
* 
* @param engine The engine instance.
* @param option_name The name of the option.
* @param option_value The value of the option.
* 
* @return DTR_ESuccess if the option was set successfully, otherwise an error code.
* 
* @note The type of option_value must match the type of the option.
* @note For string and wstring options, option_value must be a pointer to a null-terminated string.
* @note For pointer options, option_value must be a pointer to the desired value.
* @note This function is thread-safe.
*/
DTR_Error	dtr_engine_set_option(DTR_Engine* engine, const char* option_name, const void* option_value);
/**
* @brief Gets an option from the engine.
* 
* @param engine The engine instance.
* @param option_name The name of the option.
* @param option_value_out Pointer to store the retrieved option value.
* 
* @return DTR_ESuccess if the option was retrieved successfully, otherwise an error code.
* 
* @note The type of option_value_out must match the type of the option.
* @note For string and wstring options, option_value_out will be a pointer to a null-terminated string.
* @note For pointer options, option_value_out will be a pointer to the desired value.
* @note This function is thread-safe.
*/
DTR_Error	dtr_engine_get_option(DTR_Engine* engine, const char* option_name, void** option_value_out);
/**
* @brief Gets the type of an option in the engine.
* 
* @param engine The engine instance.
* @param option_name The name of the option.
* @param option_type_out Pointer to store the retrieved option type.
* 
* @return DTR_ESuccess if the option type was retrieved successfully, otherwise an error code.
* 
* @note This function is thread-safe.
*/
DTR_Error	dtr_engine_get_option_type(DTR_Engine* engine, const char* option_name, DTR_OptionType* option_type_out);
/**
* @brief Adds a custom option to the engine.
* 
* @param engine The engine instance.
* @param option_name The name of the option.
* @param option_type The type of the option.
* @param default_value The default value of the option.
* 
* @return DTR_ESuccess if the option was added successfully, otherwise an error code.
* 
* @note The type of default_value must match the type of the option.
* @note For string and wstring options, default_value must be a pointer to a null-terminated string.
* @note For pointer options, default_value must be a pointer to the desired value.
* @note This function is thread-safe.
*/
DTR_Error	dtr_engine_add_custom_option(DTR_Engine* engine, const char* option_name, DTR_OptionType option_type, const void* default_value);

// ========================================================================

// =========================== Task management =============================

/**
* @brief Changes the number of worker threads in the engine's thread pool.
* 
* @param engine The engine instance.
* 
* @note This function is not synchrone, the change will be applied at the next possible opportunity (next engine's main loop iteration).
* @note This function is thread-safe.
*/
void		dtr_engine_set_size_thread_pool(DTR_Engine* engine, size_t nb_threads);

/**
* @brief Gets the identifier of the engine's current thread.
* 
* @param engine The engine instance.
* 
* @return The identifier of the current thread.
* @note This function is thread-safe.
*/
size_t 		dtr_engine_get_thread_id(DTR_Engine* engine);

/**
* @brief Executes a set of tasks in the engine by worker threads in a pool.
* 
* @param engine The engine instance.
* @param tasks An array of tasks to execute.
* @param nb_task The number of tasks in the array.
* 
* @return A job identifier that can be used to wait for the tasks to complete.
* 
* @note The current thread can be used as a worker thread if policy is set to DTR_ETP_CurrentThreadAsWorker.
* @note The function returns immediately after scheduling the tasks; it does not wait for their completion (except for the task assigned to the current thread with policy DTR_ETP_CurrentThreadAsWorker).
* @note This function is thread-safe.
*/
DTR_Job		dtr_engine_execute_tasks(DTR_Engine* engine, const DTR_Task* tasks, size_t nb_task, DTR_ExecuteTasksPolicy policy);
/**
* @brief Executes a set of tasks in a specific thread.
* 
* @param engine The engine instance.
* @param tasks An array of tasks to execute.
* @param nb_task The number of tasks in the array.
* @param target_thread_id The identifier of the target thread to execute the tasks.
* 
* @return A job identifier that can be used to wait for the tasks to complete.
* 
* @note The function returns immediately after scheduling the tasks; it does not wait for their completion (event if the target thread is the current thread).
* @note 
* @note This function is thread-safe.
*/
DTR_Job		dtr_engine_execute_tasks_in_thread(DTR_Engine* engine, const DTR_Task* tasks, size_t nb_task, size_t target_thread_id);
/**
* @brief Polls and executes pending tasks in the current thread (created with dtr_engine_execute_tasks_in_thread)
* 
* @param engine The engine instance.
* 
* @note This function executes tasks that are pending in the current thread.
* @note This function is thread-safe.
*/
void		dtr_engine_poll_tasks(DTR_Engine* engine);
/**
* @brief Waits for a job to complete.
* 
* @param engine The engine instance.
* @param job_id The job identifier to wait for.
* 
* @note calling this function on a job running in the current thread will result in a deadlock.
* @note This function is thread-safe.
*/
void		dtr_engine_wait_for_job(DTR_Engine* engine, DTR_Job job_id);
/**
* @brief Checks if a job has completed.
* 
* @param engine The engine instance.
* @param job_id The job identifier to check.
* 
* @return 1 if the job is completed, 0 otherwise.
* 
* @note This function is thread-safe.
* @note If the job_id is invalid, the function returns 0.
*/
int			dtr_engine_is_job_completed(DTR_Engine* engine, DTR_Job job_id);
/**
* @brief Gets the number of pending tasks in the engine.
* 
* @param engine The engine instance.
* 
* @return The number of pending tasks.
* 
* @note This function is thread-safe.
*/
size_t		dtr_engine_get_nb_pending_tasks(DTR_Engine* engine);
/**
* @brief Gets the number of tasks currently in progress in the engine.
* 
* @param engine The engine instance.
* 
* @return The number of tasks in progress.
* 
* @note This function is thread-safe.
*/
size_t 		dtr_engine_get_nb_in_progress_tasks(DTR_Engine* engine);
/**
* @brief Gets the number of pending tasks in a specific job.
* 
* @param engine The engine instance.
* @param job_id The job identifier.
* 
* @return The number of pending tasks in the specified job.
* 
* @note This function is thread-safe.
*/
size_t 		dtr_engine_get_nb_pending_tasks_in_job(DTR_Engine* engine, DTR_Job job_id);
/**
* @brief Gets the number of tasks currently in progress in a specific job.
* 
* @param engine The engine instance.
* @param job_id The job identifier.
* 
* @return The number of tasks in progress in the specified job.
* 
* @note This function is thread-safe.
*/
size_t 		dtr_engine_get_nb_in_progress_tasks_in_job(DTR_Engine* engine, DTR_Job job_id);

// ========================================================================
 
// ========================== Graphical context ===========================

/**
* @brief Gets the graphical context of the engine.
* 
* @param engine The engine instance.
* 
* @return The graphical context of the engine.
* 
* @note This function is thread-safe.
*/
DTR_GraphicalContext* dtr_engine_get_graphical_context(DTR_Engine* engine);

/**
* @brief Gets the engine owning the graphical context.
* 
* @param context The graphical context instance.
* 
* @return The engine owning the graphical context.
* 
* @note This function is thread-safe.
*/
DTR_Engine* dtr_graphical_context_get_engine(DTR_GraphicalContext* context);

/**
* @brief Gets the camera associated with the graphical context.
* 
* @param context The graphical context instance.
* 
* @return The camera associated with the graphical context.
* 
* @note This function is thread-safe.
*/
DTR_Camera* dtr_graphical_context_get_camera(DTR_GraphicalContext* context);

/**
* @brief Gets the draw command buffer associated with the graphical context.
* 
* @param context The graphical context instance.
* 
* @return The draw command buffer associated with the graphical context.
* 
* @note This function is thread-safe.
*/
DTR_DrawCommand* dtr_graphical_context_get_draw_command_buffer(DTR_GraphicalContext* context);

/**
* @brief Pushes and reserves space for a number of draw commands in the draw command buffer of the graphical context.
*
* @param context The graphical context instance.
* @param reserve_n The number of draw commands to reserve space for.
* @param OUT_start_index Pointer to store the starting index of the reserved draw commands.
*
* @return DTR_ESuccess if the draw commands were successfully reserved, otherwise an error code.
* 
* @note This function is thread-safe.
*/
DTR_Error dtr_graphical_context_claim_draw_commands(DTR_GraphicalContext* context, uint32_t reserve_n, uint32_t* OUT_start_index);

/**
* @brief Gets the zbuffer associated with the graphical context.
* 
* @param context The graphical context instance.
* 
* @return The zbuffer associated with the graphical context.
*/
zbuffer16_t* dtr_graphical_context_get_zbuffer(DTR_GraphicalContext* context);

/**
* @brief Gets the graphical pipeline associated with the graphical context.
* 
* @param context The graphical context instance.
* 
* @return The graphical pipeline associated with the graphical context.
*/
DTR_GraphicalPipeline* dtr_graphical_context_get_graphical_pipeline(DTR_GraphicalContext* context);

/**
*
* @brief Sets the graphical pipeline associated with the graphical context.
* 
* @param context The graphical context instance.
* @param pipeline The graphical pipeline to set.
* 
* @note This function copies the content of the pipeline parameter into the graphical context.
*/
void dtr_graphical_context_set_graphical_pipeline(DTR_GraphicalContext* context, const DTR_GraphicalPipeline* pipeline);

/**
* @brief Runs the graphical pipeline for one frame: produces the frame's draw-command
*        stream (terrain + the context's declared sprites) into the context's
*        draw-command buffer, then terminates it with a DTR_DCT_END command.
*
* @param context                    The graphical context instance.
* @param terrain_map                The terrain to rasterize into draw commands.
* @param max_draw_commands_per_ray  Per-column span cap (bounds the terrain task scratch).
*
* @note Invokes the pipeline stages currently set on the context (frame_started,
*       terrain_renderer, billboard_sprite_renderer, frame_ended); each stage is
*       skipped when its function pointer is NULL. The billboard stage draws every
*       sprite declared to the context via dtr_graphical_context_add_sprite.
* @note Call dtr_engine_poll_tasks (finish the previous frame),
*       dtr_graphical_context_clear (reset the buffers), then
*       dtr_graphical_context_update (advance sprite animations) BEFORE this.
* @note This only PRODUCES the draw-command stream -- it does not rasterize to any
*       window. The application consumes the stream afterwards (e.g. converts it to a
*       vertex array and presents it).
*/
void dtr_graphical_context_render_frame(DTR_GraphicalContext* context,
                                        const DTR_TerrainMapVoxel* terrain_map,
                                        uint32_t max_draw_commands_per_ray);

/**
* @brief Sets the render resolution (width/height) of the graphical context.
* 
* @param context The graphical context instance.
* @param width The new render width.
* @param height The new render height.
* 
* @note This function is not synchrone, the change will be applied at the next possible opportunity (next frame).
* @note This function is thread-safe.
*/
void dtr_graphical_context_set_render_resolution(DTR_GraphicalContext* context, uint16_t width, uint16_t height);

/**
* @brief Gets the render resolution (width/height) of the graphical context.
* 
* @param context The graphical context instance.
* @param OUT_width Pointer to store the render width.
* @param OUT_height Pointer to store the render height.
* 
*/
void dtr_graphical_context_get_render_resolution(DTR_GraphicalContext* context, uint16_t* OUT_width, uint16_t* OUT_height);

/**
* @brief Clears the draw command buffer and zbuffer of the graphical context.
*
* @param context The graphical context instance.
* 
*/
void dtr_graphical_context_clear(DTR_GraphicalContext* context);

/**
* @brief Sets the maximum number of draw commands that can be stored in the draw command buffer of the graphical context.
* 
* @param context The graphical context instance.
* @param max_nb_draw_commands The maximum number of draw commands.
*
*/
void dtr_graphical_context_set_max_nb_draw_commands(DTR_GraphicalContext* context, size_t max_nb_draw_commands);

// =========================================================================

#ifdef __cplusplus
}
#endif

#endif // DTR_ENGINE_H
