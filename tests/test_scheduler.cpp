// test_scheduler.cpp - unit tests for the task scheduler (dtr_task_scheduler.cpp),
// exercised through the public C engine API (dtr.h).
//
// Focus is the concurrency behaviour, and in particular the fixes of 2026-07-26:
//   - a job completes only AFTER its tasks have actually run (no premature completion);
//   - each task runs exactly once, no double-completion of a job;
//   - submitting 0 tasks is safe (no OOB, no leak, completes immediately);
//   - CurrentThreadAsWorker runs the first task inline and finishes the rest;
//   - pinned tasks (execute_tasks_in_thread) run only when polled on the target thread;
//   - creating/destroying an engine with idle workers does not deadlock on shutdown
//     (the destructor must wake workers asleep on the condition variable).

#include "doctest.h"

#include <atomic>
#include <thread>
#include <vector>
#include <chrono>
#include <cstdint>
#include <cstddef>

#include "dtr.h"
#include "dtr_task.h"

namespace {

// Increments the shared atomic<int> pointed to by context.address.
void increment_shared(const DTR_TaskContext* ctx)
{
    std::atomic<int>* counter = static_cast<std::atomic<int>*>(ctx->address);
    counter->fetch_add(1, std::memory_order_relaxed);
}

// Short busy delay to widen scheduling windows without descheduling the thread.
void spin_a_little()
{
    volatile int x = 0;
    for (int i = 0; i < 4000; ++i) x += i;
}

// Sets its flag only at the END of the function (after some work). If wait_for_job
// returned before the function had run, the post-wait assert on the flag would fail.
void set_flag_after_work(const DTR_TaskContext* ctx)
{
    std::atomic<bool>* flag = static_cast<std::atomic<bool>*>(ctx->address);
    spin_a_little();
    flag->store(true, std::memory_order_release);
}

struct OrderRec
{
    std::atomic<int>  fn_ran{ 0 };
    std::atomic<int>  fin_ran{ 0 };
    std::atomic<bool> fin_saw_fn{ false };
};

void order_fn(const DTR_TaskContext* ctx)
{
    static_cast<OrderRec*>(ctx->address)->fn_ran.store(1, std::memory_order_relaxed);
}

void order_fin(const DTR_TaskContext* ctx)
{
    OrderRec* r = static_cast<OrderRec*>(ctx->address);
    r->fin_saw_fn.store(r->fn_ran.load(std::memory_order_relaxed) == 1, std::memory_order_relaxed);
    r->fin_ran.store(1, std::memory_order_relaxed);
}

DTR_Task make_task(void (*fn)(const DTR_TaskContext*), void* arg, uint8_t priority = 0)
{
    DTR_Task t;
    t.task_function  = fn;
    t.task_finalizer = nullptr;
    t.context.address = arg;
    t.priority = priority;
    return t;
}

} // namespace


TEST_CASE("scheduler: every task in a job runs exactly once")
{
    DTR_Engine* engine = dtr_create_engine();
    REQUIRE(engine != nullptr);

    constexpr int N = 256;
    std::vector<std::atomic<int>> ran(N);
    for (auto& a : ran) a.store(0);

    std::vector<DTR_Task> tasks;
    tasks.reserve(N);
    for (int i = 0; i < N; ++i)
        tasks.push_back(make_task(increment_shared, &ran[i]));

    const DTR_Job job = dtr_engine_execute_tasks(engine, tasks.data(), N, DTR_ETP_Default);
    dtr_engine_wait_for_job(engine, job);

    int missed = 0, doubled = 0;
    for (int i = 0; i < N; ++i)
    {
        const int v = ran[i].load();
        if (v == 0) ++missed;
        else if (v > 1) ++doubled;
    }
    CHECK(missed == 0);      // no task skipped
    CHECK(doubled == 0);     // no task run twice

    CHECK(dtr_engine_is_job_completed(engine, job) == 1);
    CHECK(dtr_engine_get_nb_pending_tasks_in_job(engine, job) == 0);
    CHECK(dtr_engine_get_nb_in_progress_tasks_in_job(engine, job) == 0);

    dtr_destroy_engine(engine);
}

TEST_CASE("scheduler: wait_for_job returns only after the task has executed")
{
    DTR_Engine* engine = dtr_create_engine();
    REQUIRE(engine != nullptr);

    // Repeat to shake out the (fixed) premature-completion race, where wait_for_job could
    // return in the transient window pending==0 && in_progress==0 before task_function ran.
    for (int iter = 0; iter < 2000; ++iter)
    {
        std::atomic<bool> flag{ false };
        DTR_Task t = make_task(set_flag_after_work, &flag);
        const DTR_Job job = dtr_engine_execute_tasks(engine, &t, 1, DTR_ETP_Default);
        dtr_engine_wait_for_job(engine, job);
        REQUIRE(flag.load(std::memory_order_acquire) == true);
    }

    dtr_destroy_engine(engine);
}

TEST_CASE("scheduler: finalizer runs after the task function")
{
    DTR_Engine* engine = dtr_create_engine();
    REQUIRE(engine != nullptr);

    OrderRec rec;
    DTR_Task t;
    t.task_function   = order_fn;
    t.task_finalizer  = order_fin;
    t.context.address = &rec;
    t.priority = 0;

    const DTR_Job job = dtr_engine_execute_tasks(engine, &t, 1, DTR_ETP_Default);
    dtr_engine_wait_for_job(engine, job);

    CHECK(rec.fn_ran.load()  == 1);
    CHECK(rec.fin_ran.load() == 1);
    CHECK(rec.fin_saw_fn.load() == true);   // finalizer observed the function's effect

    dtr_destroy_engine(engine);
}

TEST_CASE("scheduler: submitting zero tasks is safe and completes immediately")
{
    DTR_Engine* engine = dtr_create_engine();
    REQUIRE(engine != nullptr);

    // Each of these hit the nb_task==0 guard; wait_for_job must return (not hang) and the
    // job must read as completed. None may crash (no tasks[0] OOB) or leak an empty job.
    const DTR_Job j1 = dtr_engine_execute_tasks(engine, nullptr, 0, DTR_ETP_Default);
    dtr_engine_wait_for_job(engine, j1);
    CHECK(dtr_engine_is_job_completed(engine, j1) == 1);

    const DTR_Job j2 = dtr_engine_execute_tasks(engine, nullptr, 0, DTR_ETP_CurrentThreadAsWorker);
    dtr_engine_wait_for_job(engine, j2);
    CHECK(dtr_engine_is_job_completed(engine, j2) == 1);

    const size_t tid = dtr_engine_get_thread_id(engine);
    const DTR_Job j3 = dtr_engine_execute_tasks_in_thread(engine, nullptr, 0, tid);
    dtr_engine_wait_for_job(engine, j3);
    CHECK(dtr_engine_is_job_completed(engine, j3) == 1);

    // The engine is still usable after the empty submissions.
    std::atomic<int> ran{ 0 };
    DTR_Task t = make_task(increment_shared, &ran);
    const DTR_Job j4 = dtr_engine_execute_tasks(engine, &t, 1, DTR_ETP_Default);
    dtr_engine_wait_for_job(engine, j4);
    CHECK(ran.load() == 1);

    dtr_destroy_engine(engine);
}

TEST_CASE("scheduler: CurrentThreadAsWorker executes and completes")
{
    DTR_Engine* engine = dtr_create_engine();
    REQUIRE(engine != nullptr);

    SUBCASE("many tasks")
    {
        constexpr int N = 64;
        std::atomic<int> total{ 0 };
        std::vector<DTR_Task> tasks(N, make_task(increment_shared, &total));
        const DTR_Job job = dtr_engine_execute_tasks(engine, tasks.data(), N, DTR_ETP_CurrentThreadAsWorker);
        dtr_engine_wait_for_job(engine, job);
        CHECK(total.load() == N);
    }
    SUBCASE("single task runs inline")
    {
        std::atomic<int> total{ 0 };
        DTR_Task t = make_task(increment_shared, &total);
        const DTR_Job job = dtr_engine_execute_tasks(engine, &t, 1, DTR_ETP_CurrentThreadAsWorker);
        dtr_engine_wait_for_job(engine, job);   // job already done inline -> returns at once
        CHECK(total.load() == 1);
    }

    dtr_destroy_engine(engine);
}

TEST_CASE("scheduler: many concurrent jobs all complete with correct totals")
{
    DTR_Engine* engine = dtr_create_engine();
    REQUIRE(engine != nullptr);

    constexpr int PRODUCERS         = 4;
    constexpr int JOBS_PER_PRODUCER = 50;
    constexpr int TASKS_PER_JOB     = 32;
    std::atomic<int> total{ 0 };

    auto producer = [&]()
    {
        for (int j = 0; j < JOBS_PER_PRODUCER; ++j)
        {
            std::vector<DTR_Task> tasks(TASKS_PER_JOB, make_task(increment_shared, &total));
            const DTR_Job job = dtr_engine_execute_tasks(engine, tasks.data(), TASKS_PER_JOB, DTR_ETP_Default);
            dtr_engine_wait_for_job(engine, job);
        }
    };

    std::vector<std::thread> threads;
    for (int p = 0; p < PRODUCERS; ++p) threads.emplace_back(producer);
    for (auto& th : threads) th.join();

    CHECK(total.load() == PRODUCERS * JOBS_PER_PRODUCER * TASKS_PER_JOB);
    CHECK(dtr_engine_get_nb_pending_tasks(engine) == 0);
    CHECK(dtr_engine_get_nb_in_progress_tasks(engine) == 0);

    dtr_destroy_engine(engine);
}

TEST_CASE("scheduler: pinned tasks run only when polled on the target thread")
{
    DTR_Engine* engine = dtr_create_engine();   // created on this (test) thread
    REQUIRE(engine != nullptr);

    constexpr int N = 16;
    std::atomic<int> total{ 0 };
    std::vector<DTR_Task> tasks(N, make_task(increment_shared, &total));

    const size_t tid = dtr_engine_get_thread_id(engine);   // == this thread's id
    const DTR_Job job = dtr_engine_execute_tasks_in_thread(engine, tasks.data(), N, tid);

    // Pinned tasks are never taken by pool workers: nothing runs until we poll.
    spin_a_little();
    CHECK(total.load() == 0);
    CHECK(dtr_engine_is_job_completed(engine, job) == 0);

    // poll drains (at least) one task per call; loop, bounded, until the job is done.
    int guard = 0;
    while (dtr_engine_is_job_completed(engine, job) == 0)
    {
        dtr_engine_poll_tasks(engine);
        REQUIRE(++guard <= N * 100);          // must converge, never spin forever
    }
    CHECK(total.load() == N);

    dtr_destroy_engine(engine);
}

TEST_CASE("scheduler: create/destroy with idle workers does not deadlock on shutdown")
{
    // If the destructor failed to wake workers asleep in m_cv.wait(), the jthread join()
    // would hang forever here. Reaching the end of the loop is the pass condition.
    for (int i = 0; i < 25; ++i)
    {
        DTR_Engine* engine = dtr_create_engine();
        REQUIRE(engine != nullptr);

        if (i % 3 == 0)
        {
            std::atomic<int> ran{ 0 };
            DTR_Task t = make_task(increment_shared, &ran);
            const DTR_Job job = dtr_engine_execute_tasks(engine, &t, 1, DTR_ETP_Default);
            dtr_engine_wait_for_job(engine, job);
            CHECK(ran.load() == 1);
        }
        else
        {
            // Let the workers settle asleep on the condition variable before destroying.
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }

        dtr_destroy_engine(engine);
    }
    CHECK(true);   // got here => no shutdown deadlock
}
