#pragma once

#include "FunctionRef.h"

#include <cstddef>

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

// fn(ctx) once, on a worker, some time after this returns (fire and forget: nothing waits for it). For work another
// system already tracks, such as PhysX's tasks. Runs fn(ctx) inline, before returning, when the system isn't running.
void Submit(void (*fn)(void*), void* ctx);

struct Guard {
    explicit Guard(unsigned workerThreads = 0) { Init(workerThreads); }
    ~Guard() { Shutdown(); }
    Guard(const Guard&) = delete;
    Guard& operator=(const Guard&) = delete;
};

} // namespace Jobs
