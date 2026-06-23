#include "dtr_task.h"

#include <atomic>

DTR_Job dtr_reserve_job_id()
{
	static std::atomic<DTR_Job> s_next_job_id = 0;
	return s_next_job_id.fetch_add(1);
}