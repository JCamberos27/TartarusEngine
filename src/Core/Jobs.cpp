#include "Jobs.h"

#include "Profiler.h"

#include <TaskScheduler.h>

#include <algorithm>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

std::unique_ptr<enki::TaskScheduler> g_Scheduler;

// The background lane (Jobs::RunInBackground).
struct BackgroundLane {
    std::mutex M;
    std::condition_variable Cv;
    std::deque<std::function<void()>> Queue;
    std::vector<std::thread> Threads;
    bool Stopping = false;

    void Start(unsigned count) {
        {
            std::lock_guard<std::mutex> lock(M);
            Stopping = false;
        }
        for (unsigned i = 0; i < count; ++i)
            Threads.emplace_back([this, i] {
#if defined(TRACY_ENABLE)
                const std::string name = "Background " + std::to_string(i);
                TARTARUS_TRACY_THREAD(name.c_str());
#else
                (void)i;
#endif
                for (;;) {
                    std::function<void()> fn;
                    {
                        std::unique_lock<std::mutex> lock(M);
                        Cv.wait(lock, [this] { return Stopping || !Queue.empty(); });
                        if (Stopping) return;
                        fn = std::move(Queue.front());
                        Queue.pop_front();
                    }
                    fn(); // a packaged_task: an exception lands in its future
                }
            });
    }
    // Running tasks finish; queued ones are dropped (outside the lock: a task's destructor may free a lot).
    void Stop() {
        std::deque<std::function<void()>> dropped;
        {
            std::lock_guard<std::mutex> lock(M);
            Stopping = true;
            dropped.swap(Queue);
        }
        Cv.notify_all();
        for (std::thread& t : Threads) t.join();
        std::lock_guard<std::mutex> lock(M);
        Threads.clear();
    }
    // false: not running (the caller runs fn itself).
    bool Push(std::function<void()>& fn) {
        {
            std::lock_guard<std::mutex> lock(M);
            if (Threads.empty() || Stopping) return false;
            Queue.push_back(std::move(fn));
        }
        Cv.notify_one();
        return true;
    }
};
// An object, not a pointer: a late RunInBackground (after Shutdown) finds it stopped and runs inline, never freed memory.
// Its threads are joined in Shutdown, so its static destructor has none left to join.
BackgroundLane g_Background;

void OnWorkerStart(std::uint32_t threadNum) {
#if defined(TRACY_ENABLE)
    // Tracy copies the name.
    const std::string name = "Job Worker " + std::to_string(threadNum);
    TARTARUS_TRACY_THREAD(name.c_str());
#else
    (void)threadNum;
#endif
}

struct RangeTask final : enki::ITaskSet {
    FunctionRef<void(std::size_t, std::size_t)> Fn;
    RangeTask(std::uint32_t count, std::uint32_t grain, FunctionRef<void(std::size_t, std::size_t)> fn)
        : enki::ITaskSet(count, grain), Fn(fn) {}
    void ExecuteRange(enki::TaskSetPartition range, std::uint32_t) override { Fn(range.start, range.end); }
};

// A task that frees itself: enkiTS may touch a task until its completion action runs, so the delete happens there.
struct SubmittedTask final : enki::ITaskSet {
    struct Deleter final : enki::ICompletable {
        enki::Dependency Dep;
        void OnDependenciesComplete(enki::TaskScheduler* ts, std::uint32_t threadNum) override {
            enki::ICompletable::OnDependenciesComplete(ts, threadNum); // before the delete, as enkiTS requires
            delete static_cast<const SubmittedTask*>(Dep.GetDependencyTask()); // this Deleter is a member: gone too
        }
    };
    void (*Fn)(void*);
    void* Ctx;
    Deleter Done;
    SubmittedTask(void (*fn)(void*), void* ctx) : enki::ITaskSet(1), Fn(fn), Ctx(ctx) { Done.SetDependency(Done.Dep, this); }
    void ExecuteRange(enki::TaskSetPartition, std::uint32_t) override { Fn(Ctx); }
};

// The scheduler, if this thread may use it: the thread that started it (the main thread) and its workers.
enki::TaskScheduler* SchedulerForThisThread() {
    enki::TaskScheduler* s = g_Scheduler.get();
    return s && s->GetThreadNum() != enki::NO_THREAD_NUM ? s : nullptr;
}

} // namespace

namespace Jobs {

void Init(unsigned workerThreads) {
    if (g_Scheduler) return;
    if (workerThreads == 0) workerThreads = std::max(1u, std::thread::hardware_concurrency()) - 1u;
    enki::TaskSchedulerConfig config;
    config.numTaskThreadsToCreate = workerThreads;
    config.profilerCallbacks.threadStart = OnWorkerStart;
    g_Scheduler = std::make_unique<enki::TaskScheduler>();
    g_Scheduler->Initialize(config);
    g_Background.Start(kBackgroundThreads);
}

void Shutdown() {
    if (!g_Scheduler) return;
    // The lane first: a background task may still run a parallel loop (serially, off the workers, but still).
    g_Background.Stop();
    g_Scheduler->WaitforAllAndShutdown();
    g_Scheduler.reset();
}

bool Running() { return g_Scheduler != nullptr; }

unsigned ThreadCount() { return g_Scheduler ? g_Scheduler->GetNumTaskThreads() : 1u; }

void ParallelForRange(std::size_t count, std::size_t grain, FunctionRef<void(std::size_t, std::size_t)> fn) {
    if (count == 0) return;
    grain = std::max<std::size_t>(grain, 1);
    enki::TaskScheduler* s = SchedulerForThisThread();
    if (!s || count <= grain || count > UINT32_MAX) {
        fn(0, count);
        return;
    }
    RangeTask task((std::uint32_t)count, (std::uint32_t)grain, fn);
    s->AddTaskSetToPipe(&task);
    s->WaitforTask(&task); // the calling thread runs ranges too while it waits
}

void ParallelForAlongside(std::size_t count, FunctionRef<void(std::size_t)> fn, FunctionRef<void()> alongside) {
    enki::TaskScheduler* s = count ? SchedulerForThisThread() : nullptr;
    if (!s || count > UINT32_MAX) {
        for (std::size_t i = 0; i < count; ++i) fn(i);
        alongside();
        return;
    }
    auto each = [&](std::size_t begin, std::size_t end) {
        for (std::size_t i = begin; i < end; ++i) fn(i);
    };
    RangeTask task((std::uint32_t)count, 1, each);
    s->AddTaskSetToPipe(&task);
    alongside();
    s->WaitforTask(&task); // the calling thread takes what the workers haven't
}

void RunInBackground(std::function<void()> fn) {
    if (!fn) return;
    if (!g_Background.Push(fn)) fn();
}

void Submit(void (*fn)(void*), void* ctx) {
    enki::TaskScheduler* s = SchedulerForThisThread();
    if (!s) {
        fn(ctx);
        return;
    }
    s->AddTaskSetToPipe(new SubmittedTask(fn, ctx));
}

} // namespace Jobs
