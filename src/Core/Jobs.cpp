#include "Jobs.h"

#include "Profiler.h"

#include <TaskScheduler.h>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>

namespace {

std::unique_ptr<enki::TaskScheduler> g_Scheduler;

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
}

void Shutdown() {
    if (!g_Scheduler) return;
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

void Submit(void (*fn)(void*), void* ctx) {
    enki::TaskScheduler* s = SchedulerForThisThread();
    if (!s) {
        fn(ctx);
        return;
    }
    s->AddTaskSetToPipe(new SubmittedTask(fn, ctx));
}

} // namespace Jobs
