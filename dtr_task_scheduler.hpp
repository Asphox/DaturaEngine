// Thread pool for managing multiple tasks in the engine.

#pragma once

#include <thread>
#include <condition_variable>
#include <atomic>
#include <vector>
#include <unordered_map>
#include <shared_mutex>
#include "dtr_task.h"
#include "concurrentqueue.h"

class DTR_CEngine;

class DTR_CTaskScheduler
{
private:

	struct STInternalTaskInfo
	{
		DTR_Task task;
		DTR_Job job_id;
	};

public:
	DTR_CTaskScheduler(DTR_CEngine& engine, std::size_t nb_threads);
	~DTR_CTaskScheduler();

	void			set_size_thread_pool(std::size_t nb_threads);

	DTR_Job			execute_tasks(const DTR_Task* tasks, size_t nb_task, DTR_ExecuteTasksPolicy policy);
	DTR_Job			execute_tasks_in_thread(const DTR_Task* tasks, size_t nb_task, size_t target_thread_id);
	void			poll_tasks_in_current_thread();
	void			wait_for_job(DTR_Job job_id);

	size_t 			get_nb_pending_tasks();
	size_t 			get_nb_pending_tasks_in_job(DTR_Job job_id);
	size_t 			get_nb_in_progress_tasks();
	size_t 			get_nb_in_progress_tasks_in_job(DTR_Job job_id);

	bool			try_dequeue_in_pool(const STInternalTaskInfo*& out_task_info);
	void			enqueue_in_pool(STInternalTaskInfo* task_info);

private:

	DTR_CEngine&								m_engine;

	struct STThreadWorker
	{
		std::jthread							thread;
		DTR_CTaskScheduler*						scheduler;
		void init(DTR_CTaskScheduler* scheduler);
	};
	std::vector<STThreadWorker>										m_threads;
	std::mutex														m_cv_mutex;
	std::condition_variable											m_cv;
	std::atomic<size_t>												m_nb_pending_tasks = 0;
	std::atomic<size_t>												m_nb_tasks_in_progress = 0;
	// Pool-only pending count that drives m_cv. Distinct from m_nb_pending_tasks (which also
	// counts pinned tasks): a pinned task the pool never dequeues must NOT keep the workers'
	// wait predicate true, otherwise they busy-spin at 100% CPU until it is polled.
	std::atomic<size_t>												m_nb_pending_pool_tasks = 0;

	class CJobInfo
	{
	public:
		std::atomic<size_t>						nb_pending_tasks;
		std::atomic<size_t>						nb_tasks_in_progress;
		std::vector<STInternalTaskInfo>			tasks;
		std::mutex								cv_mutex;
		std::condition_variable					cv;
	};

	std::unordered_map<DTR_Job, std::shared_ptr<CJobInfo>>		m_jobs;
	std::shared_mutex											m_jobs_mutex;

	// Two priority queues for tasks in pool.
	moodycamel::ConcurrentQueue<STInternalTaskInfo*>			m_pool_high_priority_queue;
	moodycamel::ConcurrentQueue<STInternalTaskInfo*>			m_pool_normal_priority_queue;

	// two priority queues per thread (not in the pool)
	struct ThreadQueues
	{
		moodycamel::ConcurrentQueue<STInternalTaskInfo*>		normal_priority_queue;
		moodycamel::ConcurrentQueue<STInternalTaskInfo*>		high_priority_queue;
	};
	std::unordered_map<size_t, ThreadQueues>					m_thread_queues;
	std::shared_mutex											m_thread_queues_mutex;

	// Execute a single task.
	void __execute_task(const STInternalTaskInfo* task_info);
	void __set_size_thread_pool(std::size_t nb_threads);
};

