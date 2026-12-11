#include "FramePacing.h"
#include "Log.h"
#include "Profiler.h"
#include "gl.h"
#include <chrono>
#include <string>

namespace {
constexpr int kMaxAhead = 4;
GLsync g_Fences[kMaxAhead] = {}; // one per present, a ring; the oldest is waited on
int    g_At = 0;
int    g_Ahead = 0;              // the limit the ring was filled under
double g_LastWaitMs = 0.0;
} // namespace

namespace FramePacing {

double RefreshPeriod(int vsyncMode, int refreshHz, bool shown) {
    return shown && vsyncMode == 1 && refreshHz >= 30 ? 1.0 / refreshHz : 0.0;
}

void Shutdown() {
    for (GLsync& f : g_Fences) {
        if (f) glDeleteSync(f);
        f = nullptr;
    }
    g_At = 0;
    g_Ahead = 0;
}

void LimitFramesAhead(int framesAhead) {
    framesAhead = framesAhead < 0 ? 0 : framesAhead > kMaxAhead ? kMaxAhead : framesAhead;
    if (framesAhead != g_Ahead) Shutdown(); // a new limit starts a new ring
    g_Ahead = framesAhead;
    g_LastWaitMs = 0.0;
    if (framesAhead == 0) return;
    if (GLsync old = g_Fences[g_At]) {
        // The GPU finishing the frame framesAhead presents back. A long wait is GPU-side: the GPU still on that frame.
        PROFILE_SCOPE("Pace Wait");
        const auto start = std::chrono::steady_clock::now();
        const GLenum waited = glClientWaitSync(old, GL_SYNC_FLUSH_COMMANDS_BIT, 1000000000ull); // at most 1 s
        g_LastWaitMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        if (g_LastWaitMs > 50.0)
            Log::Info("Frame pacing: waited " + std::to_string((int)g_LastWaitMs) + " ms for the GPU (" +
                      (waited == GL_TIMEOUT_EXPIRED ? "timed out" : waited == GL_WAIT_FAILED ? "failed" : "done") + ")");
        glDeleteSync(old);
    }
    g_Fences[g_At] = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    g_At = (g_At + 1) % framesAhead;
}

double LastWaitMs() { return g_LastWaitMs; }

} // namespace FramePacing
