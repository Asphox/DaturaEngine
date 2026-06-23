// structure for a task in the engine
// can be used with thread pool

#ifndef DTR_TASK_H
#define DTR_TASK_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif


typedef enum DTR_ExecuteTasksPolicy
{
	DTR_ETP_Default,				// Current thread is not used to execute tasks, worker threads only.
	DTR_ETP_CurrentThreadAsWorker,	// Use the current thread as a worker thread to execute tasks.
}DTR_ExecuteTasksPolicy;

typedef uint64_t DTR_Job;

typedef union DTR_TaskContext
{
	void* address;
	struct
	{
		uint64_t _1;
		uint64_t _2;
	}data_u64_u64;
	struct
	{
		void*	 _1;
		uint16_t _2;
		uint16_t _3;
	}data_p_u16_u16;
}DTR_TaskContext;

/**
 * @brief Represents a task in the engine.
 *
 * A task is a function that can be executed by a thread pool or in a specific thread.
 */
typedef struct DTR_Task
{
	/**
	* @var task_function
	* @brief The function to execute for the task.
	*/
	void(*task_function)(const DTR_TaskContext* context);

	/**
	* @var task_finalizer
	* @brief The function to execute after the task is done.
	*/
	void(*task_finalizer)(const DTR_TaskContext* context);

	/**
	* @var context
	* @brief The context to pass to the task function.
	* 
	* @note This can be a pointer to any data structure required by the task.
	* @note Alternatively, it can be used to store 16 bytes of raw data directly.
	*/
	DTR_TaskContext context;

	/**
	* @var priority
	* @brief The priority of the task (0 = NORMAL, 1 = HIGH).
	*/
	uint8_t priority;

}DTR_Task;

DTR_Job dtr_reserve_job_id();

#ifdef __cplusplus
}
#endif 


#endif // DTR_TASK_H
