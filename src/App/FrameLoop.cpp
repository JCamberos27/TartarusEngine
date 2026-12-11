#include "App/FrameLoop.h"

#include "App/PlayFrame.h"
#include "App/PlayState.h"
#include "Flashlight.h"
#include "Player.h"
#include "AssetLibrary.h"
#include "Bindless.h"
#include "AudioEngine.h"
#include "Game/Audio/GameAudio.h"
#include "GLStateCache.h"
#include "InstanceBatch.h"
#include "Log.h"
#include "Material.h"
#include "MaterialTable.h"
#include "Model.h"
#include "Profiler.h"
#include "ProjectSettings.h"
#include "TerrainSystem.h"
#include "TimeService.h"
#include "UploadStaging.h"
#include "WeaponPickup.h"
#include "Window.h"
#include "World.h"

#include "gl.h"

namespace FrameLoop {

Clock Begin(double refreshPeriod) {
    Time::SetMaximumDeltaTime(ProjectSettings::Time().MaximumDeltaTime);
    Time::SetRefreshPeriod(refreshPeriod);
    Time::BeginFrame();
    Clock clock;
    clock.WorkStart = std::chrono::steady_clock::now();
    clock.Dt = Time::UnscaledDeltaTime();
    clock.GameDt = Time::DeltaTime();
    Profiler::BeginFrame();
    Material::NextHashFrame(); // materials may have been edited since the last frame's hashes
    GLStateCache::ResetFrameStats();
    Model::BeginRenderFrame(); // next slice of the bone-palette ring
    return clock;
}

void Simulate(PlayFrame& frame, const PlayFrameInputs& in, GameHud& hud) {
    // From here to PostSimulate's transform cache, every transform write is the game's and logged (World.h). In the
    // harness runs the cache checks that; what the editor moved before this point is taken as logged.
    in.world->BeginTrackedTransformWrites();
    WeaponPickup::HideSpares(*in.world); // the guns lying in the scene: no spare magazine floating beside them
    if (in.simThisFrame) frame.Simulate(in);
    if (!in.play->Playing) frame.EndPlay(*in.world); // the weapon's runtime rig leaves with Play
    // The crosshair: playing as the player, not looking down the sights in first person (the sights are the
    // crosshair there).
    const bool asPlayer = in.play->Playing && in.play->UsesPlayer;
    const bool sights = frame.Armed() && !in.player->View.WantsThirdPerson() && frame.Weapon().AimWeight() > 0.5f;
    hud.Crosshair = asPlayer && !sights;
    hud.OnSomething = hud.Crosshair && frame.Hud().OnSomething;
    if (hud.OnSomething) hud.Prompt = frame.Hud().Prompt;
    else hud.Prompt.clear();
    hud.Blink = asPlayer ? in.player->View.Blink() : 0.0f;
}

void UpdateAudio(GameAudio& audio, World& world, const Camera& listener, bool playing, float dt,
                 std::string_view scenePath) {
    PROFILE_SCOPE("Audio Update");
    GameAudio::FrameIn audioIn;
    audioIn.World = &world;
    audioIn.Listener = &listener;
    audioIn.Playing = playing;
    audioIn.Dt = dt;
    audioIn.ScenePath = scenePath;
    audio.Update(audioIn);
    AudioEngine::Update();
}

void PostSimulate(World& world, AssetLibrary& assets, bool playing, double lastFrameWorkMs) {
    {
        PROFILE_SCOPE("Asset Pump");
        assets.PumpAsync(AssetLibrary::PumpBudgetMs(playing, lastFrameWorkMs));
    }
    // Every world matrix this frame's render passes need, computed once, top-down (#173), after the game step has
    // written its transforms. Editor edits (gizmo drags, Inspector fields) land in the editor's draw, after this, and
    // so in the next frame's. Entities spawned later still resolve: GetCachedWorldTransform composes what the cache
    // doesn't hold.
    PROFILE_SCOPE("Terrain + Transform Cache");
    { PROFILE_SCOPE("Terrain Sync"); TerrainSystem::Sync(world); } // a Terrain edited in the Inspector, duplicated or reloaded
    { PROFILE_SCOPE("Transform Cache"); world.RebuildWorldTransformCache(); }
}

void PrepareRender(GameRenderer& renderer, GameRenderer::FrameIn& in, const PlayFrameInputs& play) {
    // The player's flashlight: in Play with a player, it's lit and takes the first spot shadow (the scene's spots
    // share the rest). The body's torch, not the camera's.
    const bool asPlayer = play.play->Playing && play.play->UsesPlayer;
    if (asPlayer) AimFlashlight(*play.player, *play.flashlight, play.gameDt);
    const bool torchLit = asPlayer && play.flashlight->Lit();
    const TorchLight torch = torchLit ? GameRenderer::TorchFor(*play.flashlight) : TorchLight{};
    in.world = play.world;
    in.frame = play.frameIndex;
    in.dt = play.dt;
    in.gameDt = play.gameDt;
    in.playing = play.play->Playing;
    in.torch = torchLit ? &torch : nullptr;
    renderer.PrepareFrame(in);
    in.torch = nullptr; // `torch` goes with this call
}

double Present(const Clock& clock, const PresentIn& in) {
    const double workMs =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - clock.WorkStart).count();
    Profiler::EndGpuFrame(); // the frame's last GPU command before the present: the GPU half's end (G-0)
    {
        PROFILE_SCOPE("Swap Buffers");
        if (in.Swap) {
            in.Win->SwapBuffers();
            FramePacing::LimitFramesAhead(in.FramesAhead); // a frame of latency less than the driver's 3
        } else {
            // A window that never shows (a hidden harness run): presenting it took NVIDIA's slow path, ~2.7 ms a frame
            // with the GPU idle. Pace like a swap chain instead: a fence a frame, waiting for the one FramesAhead back.
            FramePacing::LimitFramesAhead(in.FramesAhead);
            PROFILE_SCOPE("Pace Flush"); // hands the frame to the driver; it can block when the driver's queue is full
            glFlush();
        }
    }
    {
        // The upload rings recycle by frame age (no fences: each one waited for NVIDIA's driver thread).
        PROFILE_SCOPE("Upload Fences");
        UploadStaging::EndFrame();
        InstanceBuffer::EndFrame();
        Bindless::EndFrame(); // the textures retired kRetireFrames ago go
        MaterialTable::EndFrame();
    }
    Log::Flush(); // the frame's log lines to the file, in one write
    { PROFILE_SCOPE("Frame Cap"); Time::LimitFps(in.FpsCap); }
    return workMs;
}

} // namespace FrameLoop
