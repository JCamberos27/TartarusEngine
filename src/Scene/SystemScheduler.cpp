#include "SystemScheduler.h"

#include "Jobs.h"
#include "Log.h"
#include "Profiler.h"

#include <chrono>

#include <algorithm>
#include <string>

SystemScheduler::System& SystemScheduler::Add(const char* name, Fn fn, void* ctx) {
    m_Built = false;
    if (m_Count == kMaxSystems) {
        m_Full = true;
        m_Dropped = System{};
        return m_Dropped;
    }
    System& s = m_Systems[m_Count++];
    s = System{};
    s.m_Name = name;
    s.m_Fn = fn;
    s.m_Ctx = ctx;
    return s;
}

bool SystemScheduler::Conflict(int a, int b) const {
    const System& x = m_Systems[a];
    const System& y = m_Systems[b];
    if (x.m_Exclusive || y.m_Exclusive || x.m_Overflow || y.m_Overflow) return true;
    for (int i = 0; i < x.m_AccessCount; ++i)
        for (int j = 0; j < y.m_AccessCount; ++j)
            if (x.m_Access[i].Id == y.m_Access[j].Id && (x.m_Access[i].Write || y.m_Access[j].Write)) return true;
    return false;
}

bool SystemScheduler::DependsOn(int later, int earlier) const { return earlier < later && Conflict(later, earlier); }

void SystemScheduler::Build() {
    if (m_Full) Log::Error("[SystemScheduler] more than " + std::to_string(kMaxSystems) + " systems: the rest never run");
    // A system's wave: one past the latest wave of anything it depends on. Every conflicting pair then sits in two waves,
    // the earlier-declared one first; an Exclusive system conflicts with all, so it has its wave to itself.
    m_WaveCount = 0;
    for (int j = 0; j < m_Count; ++j) {
        if (m_Systems[j].m_Overflow)
            Log::Warn(std::string("[SystemScheduler] ") + m_Systems[j].m_Name + " declares more than " +
                      std::to_string(kMaxAccess) + " types: run as Exclusive");
        int wave = 0;
        for (int i = 0; i < j; ++i)
            if (Conflict(i, j)) wave = std::max(wave, m_Wave[i] + 1);
        m_Wave[j] = wave;
        m_WaveCount = std::max(m_WaveCount, wave + 1);
    }
    int n = 0;
    for (int w = 0; w < m_WaveCount; ++w) {
        m_WaveStart[w] = n;
        for (int j = 0; j < m_Count; ++j)
            if (m_Wave[j] == w) m_Order[n++] = j;
    }
    m_WaveStart[m_WaveCount] = n;
    m_Built = true;
}

void SystemScheduler::RunOne(int system) {
    const System& s = m_Systems[system];
    if (!s.m_AnyThread) { // its own PROFILE_SCOPEs, if it has any
        s.m_Fn(s.m_Ctx);
        return;
    }
    // The profiler's frame list is the calling thread's: an AnyThread system is timed here and its sample pushed by Run.
    TARTARUS_TRACY_ZONE(s.m_Name);
    const auto start = std::chrono::steady_clock::now();
    s.m_Fn(s.m_Ctx);
    m_Ms[system] = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - start).count();
}

void SystemScheduler::PushSamples(int begin, int end) {
    for (int k = begin; k < end; ++k)
        if (m_Systems[m_Order[k]].m_AnyThread) Profiler::PushSample(m_Systems[m_Order[k]].m_Name, m_Ms[m_Order[k]]);
}

void SystemScheduler::Run(entt::registry& registry) {
    if (!m_Built) Build();
    if (Serial || !Jobs::Running()) {
        for (int k = 0; k < m_Count; ++k) {
            RunOne(k);
            if (m_Systems[k].m_AnyThread) Profiler::PushSample(m_Systems[k].m_Name, m_Ms[k]);
        }
        return;
    }
    for (int w = 0; w < m_WaveCount; ++w) {
        const int begin = m_WaveStart[w], end = m_WaveStart[w + 1];
        if (end - begin == 1) { // alone in its wave: on this thread, nothing to wait for
            RunOne(m_Order[begin]);
            PushSamples(begin, end);
            continue;
        }
        int workers = 0, callers = 0;
        for (int k = begin; k < end; ++k) {
            const System& s = m_Systems[m_Order[k]];
            // The pools first, here: a lookup of a missing pool adds it to the registry's table, which another system's
            // lookup may be reading at the same time.
            for (int a = 0; a < s.m_AccessCount; ++a)
                if (s.m_Access[a].Assure) s.m_Access[a].Assure(registry);
            if (s.m_AnyThread) m_Workers[workers++] = m_Order[k];
            else m_Callers[callers++] = m_Order[k];
        }
        // With nothing for this thread, one of the workers' systems runs here instead of waiting idle.
        if (callers == 0) m_Callers[callers++] = m_Workers[--workers];
        Jobs::ParallelForAlongside(
            (std::size_t)workers, [this](std::size_t i) { RunOne(m_Workers[i]); },
            [this, callers] {
                for (int c = 0; c < callers; ++c) RunOne(m_Callers[c]);
            });
        PushSamples(begin, end);
    }
}
