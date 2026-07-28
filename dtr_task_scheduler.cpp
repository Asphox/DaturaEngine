#include "dtr_task_scheduler.hpp"
#include "dtr_engine.hpp"

DTR_CTaskScheduler::DTR_CTaskScheduler(DTR_CEngine& engine, std::size_t nb_threads)
	: m_engine(engine)
{
	__set_size_thread_pool(nb_threads);
}

DTR_CTaskScheduler::~DTR_CTaskScheduler()
{
	// The jthread destructors will request_stop()+join() each worker, but a worker asleep in
	// m_cv.wait() (a plain std::condition_variable, not condition_variable_any) is NOT woken
	// by request_stop() alone. Request stop and notify explicitly so every worker observes the
	// stop and its join() can complete, instead of deadlocking on shutdown.
	for (auto& thread_worker : m_threads)
		thread_worker.thread.request_stop();
	{
		std::lock_guard<std::mutex> cv_lock(m_cv_mutex);
		m_cv.notify_all();
	}
}

void DTR_CTaskScheduler::STThreadWorker::init(DTR_CTaskScheduler* scheduler)
{
	thread = std::jthread([scheduler](std::stop_token stop_token)
	{
		while (!stop_token.stop_requested())
		{
			const STInternalTaskInfo* task_info = nullptr;
			if (scheduler->try_dequeue_in_pool(task_info))
			{
				scheduler->__execute_task(task_info);
			}
			else
			{
				std::unique_lock<std::mutex> lock(scheduler->m_cv_mutex);
				scheduler->m_cv.wait(lock, [scheduler, &stop_token]() { return stop_token.stop_requested() || scheduler->m_nb_pending_pool_tasks.load(std::memory_order_relaxed) > 0; });
			}
		}
	});
}

void DTR_CTaskScheduler::__execute_task(const STInternalTaskInfo* task_info)
{
	const DTR_Job task_job_id = task_info->job_id;
	CJobInfo* job_info = nullptr;
	{
		std::shared_lock read_lock(m_jobs_mutex);
		const auto it = m_jobs.find(task_job_id);
		if (it != m_jobs.end())
			job_info = it->second.get();
	}
	// Mark in-progress BEFORE clearing pending so the (pending, in_progress) pair is never
	// (0, 0) while this task still has to run; otherwise wait_for_job could observe the job as
	// "completed" before task_function has even executed.
	m_nb_tasks_in_progress.fetch_add(1, std::memory_order_relaxed);
	m_nb_pending_tasks.fetch_sub(1, std::memory_order_relaxed);
	if (job_info)
	{
		job_info->nb_tasks_in_progress.fetch_add(1, std::memory_order_relaxed);
		job_info->nb_pending_tasks.fetch_sub(1, std::memory_order_relaxed);
	}
	if (task_info->task.task_function != nullptr)
		task_info->task.task_function(&(task_info->task.context));
	if (task_info->task.task_finalizer != nullptr)
		task_info->task.task_finalizer(&(task_info->task.context));
	m_nb_tasks_in_progress.fetch_sub(1, std::memory_order_relaxed);
	if (job_info)
	{
		// Use the RMW return value so exactly ONE task observes the 1->0 transition of
		// in_progress; without it, two tasks finishing together could both read 0/0 and run
		// the completion block (notify + erase) twice.
		const size_t in_progress_after = job_info->nb_tasks_in_progress.fetch_sub(1, std::memory_order_acq_rel) - 1;
		if (in_progress_after == 0 && job_info->nb_pending_tasks.load(std::memory_order_acquire) == 0)
		{
			{
				std::unique_lock job_lock(job_info->cv_mutex);
				job_info->cv.notify_all();
			}
			// No inner-lock double-check because number of tasks can only go down, no one can add a new task to this job between the check and the lock.
			std::unique_lock write_lock(m_jobs_mutex);
			m_jobs.erase(task_job_id);
		}
	}
}

void DTR_CTaskScheduler::set_size_thread_pool(std::size_t nb_threads)
{
	// We must execute this in a task in the main thread of the engine to prevent deadlocks.
	// The main thread cannot be a worker thread itself.
	// exemple: if this function is called from a task executed by the thread pool itself,
	DTR_Task resize_task;
	resize_task.context.data_u64_u64._1			= (uint64_t)this;
	resize_task.context.data_u64_u64._2			= (uint64_t)nb_threads;
	resize_task.priority = 1;
	resize_task.task_finalizer = nullptr;
	resize_task.task_function = [](const DTR_TaskContext* context)
	{
		DTR_CTaskScheduler* scheduler = (DTR_CTaskScheduler*)(context->data_u64_u64._1);
		size_t nb_thread = context->data_u64_u64._2;
		scheduler->__set_size_thread_pool(nb_thread);
	};
	execute_tasks_in_thread(&resize_task, 1, m_engine.get_engine_thread_id());
}

void DTR_CTaskScheduler::__set_size_thread_pool(std::size_t nb_threads)
{
	for (auto& thread_worker : m_threads)
	{
		thread_worker.thread.request_stop();
	}
	{
		std::unique_lock lock(m_cv_mutex);
		m_cv.notify_all();
	}
	m_threads.resize(nb_threads);
	for (auto& thread_worker : m_threads)
	{
		if(thread_worker.thread.joinable())
			thread_worker.thread.join();
		if (!thread_worker.thread.joinable())
		{
			thread_worker.init(this);
		}
	}
}

DTR_Job DTR_CTaskScheduler::execute_tasks(const DTR_Task* tasks, size_t nb_task, DTR_ExecuteTasksPolicy policy)
{
	// No tasks: hand back a fresh id that is never inserted into m_jobs. wait_for_job on it
	// returns immediately, and we avoid both an empty job leaking into the map and the OOB
	// tasks[0] access on the CurrentThreadAsWorker path below.
	if (nb_task == 0)
		return dtr_reserve_job_id();
	const DTR_Job job_id = dtr_reserve_job_id();
	auto job_info = std::make_shared<CJobInfo>();
	job_info->tasks.resize(nb_task);
	for (size_t i_task = 0; i_task < nb_task; i_task++)
	{
		job_info->tasks[i_task].task = tasks[i_task];
		job_info->tasks[i_task].job_id = job_id;
	}
	job_info->nb_pending_tasks = nb_task;
	job_info->nb_tasks_in_progress = 0;

	{
		std::unique_lock write_lock(m_jobs_mutex);
		m_jobs[job_id] = job_info;
	}
	
	m_nb_pending_tasks.fetch_add(nb_task, std::memory_order_relaxed);

	const size_t i_task_to_enqueue_start = (policy == DTR_ETP_CurrentThreadAsWorker) ? 1 : 0;

	for (size_t i_task = i_task_to_enqueue_start; i_task < nb_task; i_task++)
	{
		enqueue_in_pool(&job_info->tasks[i_task]);
	}
	// Notify under m_cv_mutex: the pending-count store above is relaxed and the waiter
	// re-checks its predicate while holding this mutex, so taking it here establishes the
	// happens-before that prevents a lost wakeup (a worker sleeping forever on the last batch).
	{
		std::lock_guard<std::mutex> cv_lock(m_cv_mutex);
		m_cv.notify_all();
	}
	// If current thread is used as worker, execute the first task directly.
	if (i_task_to_enqueue_start != 0)
	{
		__execute_task(&job_info->tasks[0]);
	}

	return job_id;
}

DTR_Job DTR_CTaskScheduler::execute_tasks_in_thread(const DTR_Task* tasks, size_t nb_task, size_t target_thread_id)
{
	if (nb_task == 0)
		return dtr_reserve_job_id();
	const DTR_Job job_id = dtr_reserve_job_id();
	auto job_info = std::make_shared<CJobInfo>();
	job_info->tasks.resize(nb_task);
	for (size_t i_task = 0; i_task < nb_task; i_task++)
	{
		job_info->tasks[i_task].task = tasks[i_task];
		job_info->tasks[i_task].job_id = job_id;
	}
	job_info->nb_pending_tasks = nb_task;
	job_info->nb_tasks_in_progress = 0;
	{
		std::unique_lock write_lock(m_jobs_mutex);
		m_jobs[job_id] = job_info;
	}

	m_nb_pending_tasks.fetch_add(nb_task, std::memory_order_relaxed);

	// find the targeted thread in the map
	std::shared_lock read_lock(m_thread_queues_mutex);
	auto it = m_thread_queues.find(target_thread_id);
	if (it != m_thread_queues.end())
	{
		auto& thread_queue = it->second;
		for (size_t i_task = 0; i_task < nb_task; i_task++)
		{
			if(job_info->tasks[i_task].task.priority)
				it->second.high_priority_queue.enqueue(&job_info->tasks[i_task]);
			else
				it->second.normal_priority_queue.enqueue(&job_info->tasks[i_task]);
		}
	}
	else
	{
		// Target thread not found, enqueue tasks in the pool instead.
		// we must add it to the thread's map.
		read_lock.unlock();
		std::unique_lock write_lock(m_thread_queues_mutex);
		auto emplace_it = m_thread_queues.emplace(target_thread_id, ThreadQueues());
		if(emplace_it.second)
		{
			// newly created entry
			auto& thread_queue = emplace_it.first->second;
			for (size_t i_task = 0; i_task < nb_task; i_task++)
			{
				if (job_info->tasks[i_task].task.priority)
					thread_queue.high_priority_queue.enqueue(&job_info->tasks[i_task]);
				else
					thread_queue.normal_priority_queue.enqueue(&job_info->tasks[i_task]);
			}
		}
		else
		{
			// another thread created it in the meantime, use it.
			auto& thread_queue = emplace_it.first->second;
			for (size_t i_task = 0; i_task < nb_task; i_task++)
			{
				if (job_info->tasks[i_task].task.priority)
					thread_queue.high_priority_queue.enqueue(&job_info->tasks[i_task]);
				else
					thread_queue.normal_priority_queue.enqueue(&job_info->tasks[i_task]);
			}
		}
	}
	return job_id;
}

void DTR_CTaskScheduler::poll_tasks_in_current_thread()
{
	const size_t current_thread_id = std::hash<std::thread::id>()(std::this_thread::get_id());
	ThreadQueues* thread_queues = nullptr;
	{
		std::shared_lock read_lock(m_thread_queues_mutex);
		auto it = m_thread_queues.find(current_thread_id);
		if (it != m_thread_queues.end())
		{
			thread_queues = &it->second;
		}
	}
	if (thread_queues)
	{
		const STInternalTaskInfo* task_info = nullptr;
		if (thread_queues->high_priority_queue.try_dequeue(task_info) ||
			thread_queues->normal_priority_queue.try_dequeue(task_info))
		{
			__execute_task(task_info);
		}
	}
}

void DTR_CTaskScheduler::wait_for_job(DTR_Job job_id)
{
	std::shared_ptr<CJobInfo> job_info;
	{
		std::shared_lock read_lock(m_jobs_mutex);
		const auto it = m_jobs.find(job_id);
		if (it == m_jobs.end())
			return;
		job_info = it->second;
	}

	std::unique_lock job_lock(job_info->cv_mutex);
	job_info->cv.wait(job_lock, [&job_info]() 
	{
		return job_info->nb_pending_tasks.load(std::memory_order_relaxed) == 0 &&
			job_info->nb_tasks_in_progress.load(std::memory_order_relaxed) == 0;
	});
}

size_t DTR_CTaskScheduler::get_nb_pending_tasks()
{
	return m_nb_pending_tasks.load(std::memory_order_relaxed);
}

size_t DTR_CTaskScheduler::get_nb_pending_tasks_in_job(DTR_Job job_id)
{
	std::shared_ptr<CJobInfo> job_info;
	{
		std::shared_lock read_lock(m_jobs_mutex);
		const auto it = m_jobs.find(job_id);
		if (it == m_jobs.end())
			return 0;
		job_info = it->second;
	}

	return job_info->nb_pending_tasks.load(std::memory_order_relaxed);
}

size_t DTR_CTaskScheduler::get_nb_in_progress_tasks()
{
	return m_nb_tasks_in_progress.load(std::memory_order_relaxed);
}

size_t DTR_CTaskScheduler::get_nb_in_progress_tasks_in_job(DTR_Job job_id)
{
	std::shared_ptr<CJobInfo> job_info;
	{
		std::shared_lock read_lock(m_jobs_mutex);
		const auto it = m_jobs.find(job_id);
		if (it == m_jobs.end())
			return 0;
		job_info = it->second;
	}

	return job_info->nb_tasks_in_progress.load(std::memory_order_relaxed);
}

bool	DTR_CTaskScheduler::try_dequeue_in_pool(const STInternalTaskInfo*& out_task_info)
{
	if (m_pool_high_priority_queue.try_dequeue(out_task_info) ||
		m_pool_normal_priority_queue.try_dequeue(out_task_info))
	{
		m_nb_pending_pool_tasks.fetch_sub(1, std::memory_order_relaxed);
		return true;
	}
	return false;
}

void	DTR_CTaskScheduler::enqueue_in_pool(STInternalTaskInfo* task_info)
{
	if (task_info->task.priority)
		m_pool_high_priority_queue.enqueue(task_info);
	else
		m_pool_normal_priority_queue.enqueue(task_info);
	// After the enqueue publishes the item, so a woken worker that sees the count > 0 can
	// actually dequeue it. Pairs with the decrement in try_dequeue_in_pool.
	m_nb_pending_pool_tasks.fetch_add(1, std::memory_order_relaxed);
}