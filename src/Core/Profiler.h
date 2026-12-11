#pragma once
#include <string>
#include <vector>
#include <chrono>
#include <functional>

// Frame profiler: named scoped timers collected once per frame, read by the editor's Stats
// overlay (EditorLayer::DrawStatsPanel). CPU timing (ScopeTimer / PROFILE_SCOPE) answers "where
// does a frame's CPU time go"; GPU timing (GpuScopeTimer / PROFILE_GPU_SCOPE, #197) answers the
// same question for GPU time via GL_TIMESTAMP query pairs, which the CPU timers structurally
// cannot see. GPU results land several frames late due to pipelining — a small ring of per-frame
// query pools means reading them back never stalls waiting on the GPU.
class Profiler {
public:
    struct Entry {
        std::string Name;
        float Milliseconds;
        bool Nested = false; // recorded inside another scope: its time is already in that one's
    };

    // Call once at the top of the frame, before any PROFILE_SCOPE for that frame starts -
    // rotates last frame's collected entries out for GetLastFrame() and starts a fresh list.
    static void BeginFrame();
    // Wall-clock ms from the BeginFrame before last to the last one: the span GetLastFrame() covers.
    static float LastFrameWallMs();
    // The part of LastFrameWallMs() no top-level scope covered (never below 0): time a hitch report can't name.
    static float LastFrameUnscopedMs();

    static void PushSample(const std::string& name, float milliseconds);
    static void PushSample(const char* name, float milliseconds); // builds the entry's name in place

    // Entries from the most recently COMPLETED frame - i.e. if you're reading this while
    // building this frame's UI (as the Stats overlay does), you're seeing last frame's numbers,
    // the same one-frame-behind convention the existing smoothed FPS counter already uses.
    static const std::vector<Entry>& GetLastFrame();

    // Constructed at the top of a scope, records elapsed wall-clock time under `name` when it
    // goes out of scope. Use via the PROFILE_SCOPE(name) macro below rather than directly, so
    // the variable name (which must be unique per scope) isn't something every call site has to
    // pick by hand.
    // `name` is a string literal (or otherwise outlives the scope): kept as a pointer, copied once
    // into the frame's entry when the scope ends.
    class ScopeTimer {
    public:
        explicit ScopeTimer(const char* name);
        ~ScopeTimer();
        ScopeTimer(const ScopeTimer&) = delete;
        ScopeTimer& operator=(const ScopeTimer&) = delete;
    private:
        const char* m_Name;
        std::chrono::steady_clock::time_point m_Start;
    };

    // GPU timings of the most recent frame the GPU has finished - the GPU equivalent of
    // GetLastFrame(), just further behind by however many frames the driver's pipeline is deep
    // (typically 1-3). A scope that ran more than once that frame (e.g. "Scene Draw" for both
    // the Scene and Game views) is reported once, as the sum (#147).
    static const std::vector<Entry>& GetLastFrameGpu();
    // The frame being recorded: BeginFrame counts them.
    static unsigned FrameSerial();
    // That frame's GPU timings once they've been read back, while they're among the last few; else null.
    static const std::vector<Entry>* GpuFrameScopes(unsigned serial);

    // G-0: the whole frame on the GPU, from a GL_TIMESTAMP at BeginFrame to one at EndGpuFrame (call it right before
    // the swap / present). Read back lagged like the scopes, never waiting on the GPU. While the GPU is the limit this
    // is its frame time; while the CPU is, the GPU idles between commands and the span reads up to the CPU's submit
    // time, so which half binds comes from the CPU's wait at the swap, not from this number alone.
    static void EndGpuFrame();
    struct GpuFrameResult {
        unsigned Serial;                    // the frame (FrameSerial) it was recorded in
        float FrameMs;                      // BeginFrame..EndGpuFrame on the GPU; -1 if EndGpuFrame never ran that frame
        const std::vector<Entry>* Scopes;   // its scopes, repeated names summed
    };
    // Every frame read back (still in the last few) with a serial above `serial`, oldest first: a caller that keeps
    // the last serial it saw gets each frame exactly once.
    static void ForEachGpuFrameAfter(unsigned serial, const std::function<void(const GpuFrameResult&)>& fn);

    // Constructed at the top of a scope, brackets it with a pair of GL_TIMESTAMP queries under
    // `name` (a string literal: it's stored, not copied). Scopes may nest (#147). Use via PROFILE_GPU_SCOPE(name). Must be constructed on the GL
    // thread with a current context, after GLLoader_Init() - same requirement as any other GL
    // call in this codebase.
    class GpuScopeTimer {
    public:
        explicit GpuScopeTimer(const char* name);
        ~GpuScopeTimer();
        GpuScopeTimer(const GpuScopeTimer&) = delete;
        GpuScopeTimer& operator=(const GpuScopeTimer&) = delete;
    private:
        int m_Record = -1; // index of this scope in the current frame's records; -1 = not timed
        int m_Slot = 0;        // ring slot the scope was recorded in
        unsigned m_Serial = 0; // frame serial at construction; BeginFrame bumps it
    };
};

// __LINE__-based naming means at most one PROFILE_SCOPE per source line, which every real call
// site already satisfies - two on the same line would need PROFILE_SCOPE_NAMED below instead.
#define PROFILE_SCOPE_CONCAT_INNER(a, b) a##b
#define PROFILE_SCOPE_CONCAT(a, b) PROFILE_SCOPE_CONCAT_INNER(a, b)
// Tracy (TARTARUS_PROFILE, cmake/Dependencies.cmake): every PROFILE_SCOPE is also a Tracy zone, so a capture shows
// the same scopes on a timeline, per thread. On demand: with no Tracy viewer connected a zone is one atomic load.
// Transient zones copy the name, because a few call sites pass a runtime string rather than a literal.
#if defined(TRACY_ENABLE)
#if defined(_MSC_VER)
#pragma warning(push, 0) // third-party header; the engine builds at /W4 /WX
#endif
#include <tracy/Tracy.hpp>
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
#define TARTARUS_TRACY_ZONE(name) ZoneTransientN(PROFILE_SCOPE_CONCAT(tracyZone_, __LINE__), name, true)
#define TARTARUS_TRACY_FRAME() FrameMark
#define TARTARUS_TRACY_THREAD(name) tracy::SetThreadName(name)
#else
#define TARTARUS_TRACY_ZONE(name) ((void)0)
#define TARTARUS_TRACY_FRAME() ((void)0)
#define TARTARUS_TRACY_THREAD(name) ((void)0)
#endif

#define PROFILE_SCOPE(name)                                                                                            \
    TARTARUS_TRACY_ZONE(name);                                                                                         \
    Profiler::ScopeTimer PROFILE_SCOPE_CONCAT(profileScope_, __LINE__)(name)
#define PROFILE_GPU_SCOPE(name) Profiler::GpuScopeTimer PROFILE_SCOPE_CONCAT(profileGpuScope_, __LINE__)(name)
