#pragma once

#include "FunctionRef.h"

#include <chrono>
#include <cstddef>
#include <functional>
#include <future>
#include <memory>
#include <type_traits>
#include <utility>

// The engine's job system: one set of worker threads (enkiTS) that every module's parallel work runs on, instead of
// each part bringing its own (std::execution::par's thread pool, std::async, hand-made thread lists).
//
// Init once at start-up, from the main thread, and Shutdown before exit (Jobs::Guard does both): a DLL must not join
// threads from its static destructors. Until Init, and on a thread that isn't the main thread or a worker, everything
// here runs serially on the calling thread, so tools and tests that never start the system still get the right answer.
namespace Jobs {

void Init(unsigned workerThreads = 0); // 0: one per hardware thread, less the main thread's
void Shutdown();
bool Running();
// The threads a parallel loop can use: the workers and the calling thread. 1 when the system isn't running.
unsigned ThreadCount();

// fn(begin, end) over [0, count), in ranges of at least `grain` items, on the workers and the calling thread; returns
// once every range is done. The calling thread works too, and a worker may call it again (nested loops do not deadlock).
void ParallelForRange(std::size_t count, std::size_t grain, FunctionRef<void(std::size_t, std::size_t)> fn);

// fn(i) for every i in [0, count): for loops whose items are already coarse (chunks of thousands of entities).
inline void ParallelFor(std::size_t count, FunctionRef<void(std::size_t)> fn) {
    ParallelForRange(count, 1, [&](std::size_t begin, std::size_t end) {
        for (std::size_t i = begin; i < end; ++i) fn(i);
    });
}

// fn(i) for every i in [0, count), one item a task, on the workers while the calling thread runs `alongside()`; then
// the calling thread helps with what is left and returns once every fn(i) is done. For work split between what must
// stay on the calling thread (GL, PhysX's scene, the window) and what may run anywhere: the scheduler's waves
// (Scene/SystemScheduler). Until Init, and on a thread the system doesn't know: every fn(i) in order, then alongside().
void ParallelForAlongside(std::size_t count, FunctionRef<void(std::size_t)> fn, FunctionRef<void()> alongside);

// fn(ctx) once, on a worker, some time after this returns (fire and forget: nothing waits for it). For work another
// system already tracks, such as PhysX's tasks. Runs fn(ctx) inline, before returning, when the system isn't running.
void Submit(void (*fn)(void*), void* ctx);

// --- The background lane: work that waits on the disk (a directory walk, a file decode, a recovery write, an undo diff).
// A few threads of their own (kBackgroundThreads), apart from the workers above, so a slow read never holds up a frame's
// parallel loop. Tasks start in the order they were queued. At Shutdown, tasks already running finish and tasks still
// queued are dropped (their futures report std::future_error, broken_promise). Until Init, and after Shutdown, a task
// runs inline, before Background/Async returns.
constexpr unsigned kBackgroundThreads = 4;

void RunInBackground(std::function<void()> fn);

// fn() on the background lane. The future does not wait for it when dropped (the task still runs to the end).
template <typename F> auto Background(F&& fn) -> std::future<std::invoke_result_t<std::decay_t<F>>> {
    using R = std::invoke_result_t<std::decay_t<F>>;
    auto task = std::make_shared<std::packaged_task<R()>>(std::forward<F>(fn));
    std::future<R> result = task->get_future();
    RunInBackground([task] { (*task)(); });
    return result;
}

// A background task's result, waited for when it is dropped or replaced (as std::async's future does): for a task
// that touches its owner (this) or must be finished before something else starts.
template <typename T> class Task {
public:
    Task() = default;
    explicit Task(std::future<T> f) : m_Future(std::move(f)) {}
    Task(Task&&) noexcept = default;
    Task& operator=(Task&& other) noexcept {
        if (this != &other) {
            wait();
            m_Future = std::move(other.m_Future);
        }
        return *this;
    }
    ~Task() { wait(); }

    bool valid() const { return m_Future.valid(); }
    bool Ready() const { return m_Future.valid() && m_Future.wait_for(std::chrono::seconds(0)) == std::future_status::ready; }
    void wait() const {
        if (m_Future.valid()) m_Future.wait();
    }
    template <typename Rep, typename Period> std::future_status wait_for(const std::chrono::duration<Rep, Period>& d) const {
        return m_Future.wait_for(d);
    }
    T get() { return m_Future.get(); } // leaves the task empty (!valid())

private:
    std::future<T> m_Future;
};

template <typename F> auto Async(F&& fn) -> Task<std::invoke_result_t<std::decay_t<F>>> {
    return Task<std::invoke_result_t<std::decay_t<F>>>(Background(std::forward<F>(fn)));
}

struct Guard {
    explicit Guard(unsigned workerThreads = 0) { Init(workerThreads); }
    ~Guard() { Shutdown(); }
    Guard(const Guard&) = delete;
    Guard& operator=(const Guard&) = delete;
};

} // namespace Jobs
