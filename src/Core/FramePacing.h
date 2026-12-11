#pragma once

// The end of a frame, shared by the editor (Host/Application.cpp) and the game (Player/PlayerSession.cpp), so the two
// pace their frames the same way.
//
// Two things decide how evenly frames reach the screen and how late they get there:
//   - the game's step. Synced to the display (VSync on), each frame is shown for a whole number of refreshes, but the
//     CPU's measured frame time jitters around that; Time steps in whole refreshes once it knows the period
//     (Time::SetRefreshPeriod). RefreshPeriod says what period to give it.
//   - how far the CPU runs ahead of the GPU. Left to the driver, a GPU-bound frame queues up to ~3 frames, each one
//     more frame of input latency. LimitFramesAhead caps that with a fence per present.
//
// Main thread, GL context current.
namespace FramePacing {

// The refresh period Time should step in: 1 / refreshHz while frames are synced to the display (vsyncMode 1) on a
// window that is shown, else 0 (deltas as measured). Adaptive VSync (-1) tears a late frame rather than holding it,
// so it is left as measured; under 30 Hz is taken for a bad report.
double RefreshPeriod(int vsyncMode, int refreshHz, bool shown);

// Call right after the present (SwapBuffers, or a hidden run's glFlush): fences this frame and waits for the GPU to
// finish the one `framesAhead` presents back, so the CPU never queues more than that many frames. 0 = no limit (and
// drops any fences still out). One fence and one wait a frame: the per-draw fences that cost NVIDIA's threaded driver
// a round trip each (InstanceBatch, UploadStaging) are a different matter. Measured in TartarusGame, VSync off,
// 840 frames x 2: TestRange p50 1.87-1.90 ms at the driver's queue, 1.83-1.86 at 1 or 2 ahead; the Forest 8.55-8.61
// at all three, p95 0.2 ms lower with the limit. So it costs nothing measurable and saves a frame of input latency.
void LimitFramesAhead(int framesAhead);

// The limit the editor and the game run with (TartarusGame --frames-ahead overrides it). 2 rather than 1: a GPU-bound
// frame whose CPU half is nearly as long would leave the GPU idle while the CPU builds the next one.
constexpr int kDefaultFramesAhead = 2;

// The wait LimitFramesAhead did last frame, in ms (0 when it found the GPU already done).
double LastWaitMs();

// Deletes the fences still out. Before the GL context goes.
void Shutdown();

} // namespace FramePacing
