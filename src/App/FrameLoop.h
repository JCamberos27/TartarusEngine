#pragma once

#include "App/GameHud.h"
#include "App/GameRenderer.h"
#include "FramePacing.h"

#include <chrono>
#include <string_view>

class AssetLibrary;
class Camera;
class GameAudio;
class PlayFrame;
class Window;
class World;
struct PlayFrameInputs;

// The phases of a frame, shared by the editor (Host/Application.cpp, AppSession::Frame) and the game
// (Player/PlayerSession.cpp, Session::Frame). Each host runs them in this order, with its own work between them:
//
//   1. Begin          the frame clock, the profiler's frame, the per-frame resets               FrameLoop::Begin
//   2. Input          window events and Input; the host's keys, cursor and UI state             (host)
//   3. Simulate       the game step (interaction, physics, the player and its weapon, their
//                     animation), the HUD it shows, the light flickers; then audio               Simulate, UpdateAudio
//   4. PostSimulate   the background loads' GPU uploads, the terrain, the world-transform cache  PostSimulate
//   5. PrepareRender  the flashlight; the lights and shadow slots, LOD, the sky, the probes      PrepareRender
//   6. Render, UI     the views, the HUD, the editor                                            (host)
//   7. Present        the swap, frames-ahead pacing, the upload rings, the log, the frame cap    Present
//
// Phase 3's scheduler splits 3-5 into systems over the job system; these functions are where it plugs in.
namespace FrameLoop {

struct Clock {
    float Dt = 0.0f;     // real time: the UI, the editor camera, audio
    float GameDt = 0.0f; // the game clock: time-scaled, clamped to Project Settings > Time's maximum
    std::chrono::steady_clock::time_point WorkStart; // the frame's own work runs from here to Present's swap
};

// 1. `refreshPeriod`: FramePacing::RefreshPeriod (the game steps in whole refreshes with VSync on).
Clock Begin(double refreshPeriod);

// 3. The game step for `in` (the step itself only when in.simThisFrame; leaving Play takes the weapon's runtime rig
// down), and the HUD it leaves on screen into `hud` (reused frame to frame: no allocation).
void Simulate(PlayFrame& frame, const PlayFrameInputs& in, GameHud& hud);
void UpdateAudio(GameAudio& audio, World& world, const Camera& listener, bool playing, float dt,
                 std::string_view scenePath);

// 4. What background loads finished goes to the GPU (a budget by `lastFrameWorkMs`), before the transform cache so
// it is in this frame's.
void PostSimulate(World& world, AssetLibrary& assets, bool playing, double lastFrameWorkMs);

// 5. The flashlight is aimed (playing as the player) and the renderer's frame prepared. `in` holds the host's own
// fields (the view camera, the editor's switches); the world, the frame, the clocks, Play and the torch come from `play`.
void PrepareRender(GameRenderer& renderer, GameRenderer::FrameIn& in, const PlayFrameInputs& play);

// 7. Swap (or, for a window that never shows, hand the frame to the driver), keep at most `FramesAhead` frames queued,
// recycle the upload rings, write the frame's log lines and hold to `FpsCap` (0: none). Returns the frame's work
// time in ms (Begin to the swap), the next frame's asset-pump budget.
struct PresentIn {
    Window* Win = nullptr;
    bool Swap = true;
    int FramesAhead = FramePacing::kDefaultFramesAhead;
    int FpsCap = 0;
};
double Present(const Clock& clock, const PresentIn& in);

} // namespace FrameLoop
