#pragma once

#include <cstdint>

#include <entt/core/type_info.hpp>
#include <entt/entity/registry.hpp>

// A frame phase's systems over the job system (Core/Jobs), refactor Phase 3b.
//
// Each system declares what it reads and what it writes: component types (their pools in the registry) and shared state
// that isn't a component (the player, PhysX's scene, the effect sprites), each named by a type. Build() turns the
// declarations into a task graph once: a system depends on every system declared before it that it conflicts with (one
// writes what the other reads or writes; an Exclusive system conflicts with everything), so two writers of the same
// thing run in declaration order and a reader sees what the writers before it wrote. Run() then runs the graph in waves:
// each wave holds systems none of which conflict with each other, run together, the systems that may run anywhere on the
// workers while the calling thread runs those that must stay on it.
//
// What a system touches beyond its declarations is a data race the scheduler can't see; when in doubt declare more, or
// Exclusive. An Exclusive system runs alone: one that creates or destroys entities, adds or removes components, or
// touches pools it didn't declare. Before a wave runs in parallel, the pools its systems declared are made to exist (on
// the calling thread), so two systems looking theirs up at once only read the registry's pool table.
//
// Fixed capacity, built once: Run allocates nothing.
class SystemScheduler {
public:
    static constexpr int kMaxSystems = 32;
    static constexpr int kMaxAccess = 24; // per system, reads and writes together
    using Fn = void (*)(void* ctx);

    class System {
    public:
        template <typename... Components> System& Reads() {
            (Add<Components>(false, true), ...);
            return *this;
        }
        template <typename... Components> System& Writes() {
            (Add<Components>(true, true), ...);
            return *this;
        }
        // Shared state that isn't a component (a tag type names it): no pool behind it.
        template <typename... State> System& ReadsState() {
            (Add<State>(false, false), ...);
            return *this;
        }
        template <typename... State> System& WritesState() {
            (Add<State>(true, false), ...);
            return *this;
        }
        // May run on a worker thread (the default is the thread that calls Run). Such a system uses no PROFILE_SCOPE (the
        // profiler's frame list belongs to the calling thread): the scheduler times it and records it under its name.
        System& AnyThread() {
            m_AnyThread = true;
            return *this;
        }
        // Conflicts with every other system: runs alone, after everything declared before it and before everything after.
        System& Exclusive() {
            m_Exclusive = true;
            return *this;
        }

    private:
        friend class SystemScheduler;
        struct Access {
            entt::id_type Id = 0;
            bool Write = false;
            void (*Assure)(entt::registry&) = nullptr; // a component's pool made to exist; null for state
        };
        template <typename T> static void AssurePool(entt::registry& r) { (void)r.storage<T>(); }
        template <typename T> void Add(bool write, bool component) {
            const entt::id_type id = entt::type_hash<T>::value();
            for (int i = 0; i < m_AccessCount; ++i)
                if (m_Access[i].Id == id) {
                    m_Access[i].Write = m_Access[i].Write || write;
                    return;
                }
            if (m_AccessCount == kMaxAccess) {
                m_Overflow = true;
                return;
            }
            Access& a = m_Access[m_AccessCount++];
            a.Id = id;
            a.Write = write;
            if (component) a.Assure = &AssurePool<T>;
        }

        const char* m_Name = "";
        Fn m_Fn = nullptr;
        void* m_Ctx = nullptr;
        Access m_Access[kMaxAccess];
        int m_AccessCount = 0;
        bool m_AnyThread = false;
        bool m_Exclusive = false;
        bool m_Overflow = false; // more than kMaxAccess declared: treated as Exclusive
    };

    // Declares the next system (declaration order is the order conflicting systems run in). `fn(ctx)` runs it. Fails
    // (returns a system that never runs, and Build reports it) past kMaxSystems.
    System& Add(const char* name, Fn fn, void* ctx);
    // The task graph from the declarations. Call once, after the last Add (a later Add needs another Build).
    void Build();
    // Every system once, in waves. `registry`: the pools the parallel waves' systems declared are made to exist first.
    void Run(entt::registry& registry);

    // Every system on the calling thread, one at a time in declaration order (a debugging and A/B switch).
    bool Serial = false;

    // The graph, for tests and the profiler.
    int Count() const { return m_Count; }
    const char* Name(int system) const { return m_Systems[system].m_Name; }
    int Wave(int system) const { return m_Wave[system]; }
    int WaveCount() const { return m_WaveCount; }
    bool DependsOn(int later, int earlier) const; // directly: they conflict and `earlier` was declared first
    bool Conflict(int a, int b) const;
    bool Built() const { return m_Built; }

private:
    System m_Systems[kMaxSystems];
    System m_Dropped; // what Add returns past kMaxSystems
    int m_Count = 0;
    bool m_Built = false;
    bool m_Full = false;
    int m_Wave[kMaxSystems] = {};
    int m_WaveCount = 0;
    // The systems by wave: m_Order[m_WaveStart[w] .. m_WaveStart[w + 1]), in declaration order within a wave.
    int m_Order[kMaxSystems] = {};
    int m_WaveStart[kMaxSystems + 1] = {};
    void RunOne(int system);
    void PushSamples(int begin, int end); // the AnyThread systems' times, of m_Order[begin, end)
    // Run's per-wave scratch (fixed: no allocation).
    float m_Ms[kMaxSystems] = {};
    int m_Workers[kMaxSystems] = {};
    int m_Callers[kMaxSystems] = {};
};
