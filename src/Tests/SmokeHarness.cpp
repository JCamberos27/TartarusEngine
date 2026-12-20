#include "Tests/SmokeHarness.h"
#include "Tests/GoldenImage.h"
#include "Tests/FrameCapture.h"

#include "App/LaunchOptions.h"
#include "AssetDatabase.h"
#include "AssetLibrary.h"
#include "Camera.h"
#include "ClusterGrid.h"
#include "Components.h"
#include "Core/Env.h"
#include "GpuScene.h"
#include "Renderer.h"
#include "Core/FrameLoads.h"
#include "Core/Paths.h"
#include "Core/Profiler.h"
#include "DecalSystem.h"
#include "EditorLayer.h"
#include "EditorSettings.h"
#include "Tests/HarnessView.h"
#include "LightSwitch.h"
#include "VoxelScene.h"
#include "Framebuffer.h"
#include "GLDebug.h"
#include "gl.h"
#include "Log.h"
#include "Model.h"
#include "SceneRenderer.h"
#include "SceneSerializer.h"
#include "ShadowFrame.h"
#include "Tests/SmokeChecks.h"
#include "TimeService.h"
#include "Window.h"
#include "World.h"
#include "Renderer/ImpostorLibrary.h"
#include "Renderer/TextureCache.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <thread>

// A harness run (--smoke-test, --perf-bench) whose frames stop - a hang, a wait that never ends - used to
// spin until someone killed it. Like the editor tests' watchdog: a note each minute without a frame, and after
// kStallSeconds with neither a frame nor a load an abort, which writes a crash dump (the stack of the hang, with a copy
// of the log beside it) and fails the run. A scene opening on frame 0 imports its models synchronously (the Forest:
// ~250, each simplified for its LODs), which on a cold cache or a busy machine can take minutes with no frame, so every
// finished load (FrameLoads::Count) also counts as progress, up to kLoadingSeconds without a frame. After the summary
// the result is in, and a teardown that hangs (a wait on uploads that never come) ends the process with the run's own
// exit code once kShutdownSeconds pass. Its state is process-wide, not the harness's, so the detached thread never
// touches an object that is being destroyed.
namespace stall_watch {
extern "C" __declspec(dllimport) void* __stdcall GetCurrentProcess();
extern "C" __declspec(dllimport) int __stdcall TerminateProcess(void* process, unsigned int exitCode);
extern "C" __declspec(dllimport) int __stdcall IsDebuggerPresent();
constexpr long long kStallSeconds = 240;    // no frame and no load finished: a hang
constexpr long long kLoadingSeconds = 1800; // no frame even with loads finishing: a load loop that never ends
constexpr long long kShutdownSeconds = 90;  // teardown after the summary normally takes a few seconds
std::atomic<unsigned long long> g_Frames{0};
std::atomic<int> g_ExitCode{-1}; // set by the summary: from then on only the shutdown is watched
std::mutex g_Mutex;
std::string g_Where = "(startup)";
void SetWhere(const std::string& where) { std::lock_guard<std::mutex> lk(g_Mutex); g_Where = where; }
void Start() {
    std::thread([] {
        using clock = std::chrono::steady_clock;
        unsigned long long lastFrames = g_Frames.load(std::memory_order_relaxed);
        unsigned long long lastLoads = FrameLoads::Count(), loadsAtFrame = lastLoads;
        auto lastFrameAt = clock::now();
        auto lastProgressAt = lastFrameAt;
        auto doneAt = clock::time_point{};
        for (;;) {
            std::this_thread::sleep_for(std::chrono::seconds(5));
            const auto now = clock::now();
            if (const int code = g_ExitCode.load(std::memory_order_relaxed); code >= 0) {
                // TerminateProcess, not exit(): ExitProcess runs DLL detach, which can block on the same lock the
                // teardown is stuck behind.
                if (doneAt == clock::time_point{}) doneAt = now;
                else if (now - doneAt >= std::chrono::seconds(kShutdownSeconds)) {
                    std::printf("[SmokeTest] WATCHDOG: the process hasn't exited %llds after the summary - ending it "
                                "with the run's exit code %d\n", kShutdownSeconds, code);
                    std::fflush(stdout);
                    Log::FlushForCrash(); // no lock: the teardown may be stuck holding one
                    TerminateProcess(GetCurrentProcess(), (unsigned)code);
                }
                continue;
            }
            const unsigned long long frames = g_Frames.load(std::memory_order_relaxed);
            const unsigned long long loads = FrameLoads::Count();
            if (frames != lastFrames) {
                lastFrames = frames;
                lastFrameAt = lastProgressAt = now;
                lastLoads = loadsAtFrame = loads;
                continue;
            }
            if (loads != lastLoads) { lastLoads = loads; lastProgressAt = now; }
            const long long stalled = std::chrono::duration_cast<std::chrono::seconds>(now - lastFrameAt).count();
            const long long idle = std::chrono::duration_cast<std::chrono::seconds>(now - lastProgressAt).count();
            std::string where;
            { std::lock_guard<std::mutex> lk(g_Mutex); where = g_Where; }
            const char* lastKind = FrameLoads::LastKind();
            char loading[160];
            std::snprintf(loading, sizeof(loading), "%llu load(s) finished since the last frame, the last %llds ago (%s)",
                          loads - loadsAtFrame, idle, lastKind ? lastKind : "none yet");
            // Under a debugger a stop at a breakpoint is not a hang: keep the minute notes, never abort.
            if ((idle >= kStallSeconds || stalled >= kLoadingSeconds) && !IsDebuggerPresent()) {
                std::printf("[SmokeTest] WATCHDOG: no frame finished for %llds in %s (frame %llu; %s) - aborting for a "
                            "crash dump\n", stalled, where.c_str(), frames, loading);
                std::fflush(stdout);
                std::abort();
            }
            if (stalled >= 60 && stalled % 60 < 5) {
                std::printf("[SmokeTest] WATCHDOG: no frame finished for %llds in %s (frame %llu; %s)\n", stalled,
                            where.c_str(), frames, loading);
                std::fflush(stdout);
            }
        }
    }).detach();
}
} // namespace stall_watch

// The CRT's deprecated-function warning, off file-wide as before (C4996).
#pragma warning(disable: 4996)

#include <GLFW/glfw3.h>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <sstream>

SmokeHarness::SmokeHarness(const LaunchOptions& opt, const SmokeContext& ctx)
    : m_Opt(opt), m_Ctx(ctx), m_Shots(opt.perfBenchMode ? std::string() : Env::Str(Env::Var::CameraShots)),
      m_Loco(opt.perfBenchMode ? std::string()
                               : (Env::IsSet(Env::Var::ShotgunShots) ? Env::Str(Env::Var::ShotgunShots)
                                  : Env::IsSet(Env::Var::RifleShots) ? Env::Str(Env::Var::RifleShots)
                                                                     : Env::Str(Env::Var::LocoShots)),
             !opt.perfBenchMode && Env::IsSet(Env::Var::RifleShots), !opt.perfBenchMode && Env::IsSet(Env::Var::ShotgunShots)),
      m_Soak(opt.perfBenchMode ? std::string() : Env::Str(Env::Var::WeaponSoak)) {
    m_PerfPlays = std::clamp(Env::Int(Env::Var::PerfPlays, 1), 1, 8);
    if (const std::string cams = Env::Str(Env::Var::ShotCameras); !cams.empty() && !opt.smokeShotsDir.empty()) {
        std::stringstream all(cams);
        std::string item;
        while (std::getline(all, item, ';')) {
            const size_t colon = item.find(':');
            if (colon == std::string::npos) continue;
            ShotCamera c{item.substr(0, colon), glm::vec3(0.0f), 0.0f, 0.0f};
#pragma warning(suppress : 4996)
            if (std::sscanf(item.c_str() + colon + 1, "%f,%f,%f,%f,%f", &c.Position.x, &c.Position.y, &c.Position.z,
                            &c.Yaw, &c.Pitch) == 5)
                m_ShotCameras.push_back(c);
        }
        if (m_ShotCameras.empty()) m_SetupError += "TARTARUS_SHOT_CAMERAS has no 'name:x,y,z,yaw,pitch' pose; ";
    } else if (!opt.smokeShotsDir.empty()) {
        m_SetupError += "--smoke-shots needs TARTARUS_SHOT_CAMERAS; ";
    }
    m_ShotCameraStart = Env::IsSet(Env::Var::ShotStart) ? std::max(1, Env::Int(Env::Var::ShotStart, 0)) : 40;
    m_LightsMode = Env::IsSet(Env::Var::LightsOn) ? (Env::Flag(Env::Var::LightsOn) ? 1 : 0) : -1;
    m_LightsOnly = Env::Str(Env::Var::LightsOnly);
    m_FrameBudget = opt.perfBenchMode ? (2 + m_PerfPlays) * PerfBench::kPhaseFrames
                  : !m_ShotCameras.empty() ? m_ShotCameraStart + kShotCameraSettle * (int)m_ShotCameras.size() + 1 : 100;
    if (opt.smokeTestMode && !opt.perfBenchMode) {
        const std::string golden = Env::Str(Env::Var::Golden);
        m_GoldenMode = golden == "check" ? 1 : golden == "update" ? 2 : 0;
        if (!golden.empty() && m_GoldenMode == 0)
            m_SetupError += "TARTARUS_GOLDEN must be 'check' or 'update', not '" + golden + "'; ";
        m_GoldenDir = Env::IsSet(Env::Var::GoldenDir) ? Env::Str(Env::Var::GoldenDir) : std::string("tests/golden");
        m_GoldenTolerance = Env::Float(Env::Var::GoldenTolerance, 0.005f);
        if (m_GoldenMode)
            std::cout << "[SmokeTest] Golden images: " << (m_GoldenMode == 1 ? "check against " : "update ") << m_GoldenDir
                      << " (frame " << kGoldenFrame << ", tolerance " << m_GoldenTolerance * 100.0f << "% of pixels)" << std::endl;
    }

    if (opt.smokeTestMode) {
        // G4-c's hard gate: every local light kept quiet is looked at anyway, and one whose map changed is a log error.
        // Not in --perf-bench: verify does the full look the quiet path skips, so timings would measure verify, not the
        // feature. A perf-bench gate run sets TARTARUS_SHADOW_CACHE_VERIFY=1 instead.
        if (!opt.perfBenchMode) ShadowFrame::SetCacheVerify(true);
        // Scene source: explicit --smoke-test <dir> arg, else the engine's committed
        // regression scenes, else the user project's scenes/ (audit TEST-101).
        std::string scenesDir;
        if (!opt.smokeScenesDirArg.empty()) {
            scenesDir = opt.smokeScenesDirArg;
        } else {
            std::string engineScenes = EnginePaths::Resolve("assets/test-scenes");
            std::error_code exEc;
            bool haveEngineScenes = std::filesystem::is_directory(engineScenes, exEc) && !exEc;
            scenesDir = haveEngineScenes ? engineScenes : ProjectPaths::Resolve("scenes");
        }
        std::error_code dirEc;
        if (std::filesystem::is_regular_file(scenesDir, dirEc)) m_ScenePaths.push_back(scenesDir);
        else for (auto& entry : std::filesystem::directory_iterator(scenesDir, dirEc)) {
            if (dirEc) break;
            if (entry.is_regular_file() && entry.path().extension() == ".json")
                m_ScenePaths.push_back(entry.path().string());
        }
        std::sort(m_ScenePaths.begin(), m_ScenePaths.end());
        std::cout << "[SmokeTest] Found " << m_ScenePaths.size() << " scene(s) under "
                  << scenesDir << std::endl;
        if (m_ScenePaths.empty()) {
            std::cout << "[SmokeTest] ERROR: no scenes to test - failing." << std::endl;
        }
        // --perf-bench without the Drive's asset payloads (a worktree with only their .meta files) measures
        // placeholders, and one such run spun for half an hour: fail before the first scene instead.
        if (opt.perfBenchMode) {
            if (const int missing = AssetDatabase::MissingExternalCount(); missing > 0) {
                std::cout << "[PerfBench] ERROR: " << missing << " third-party asset file(s) in external_assets.csv are "
                             "missing (fetch them with tools/assets/fetch-assets.ps1, or hard-link them from a full "
                             "checkout) - failing before the first scene." << std::endl;
                m_ScenePaths.clear();
            }
        }
        stall_watch::Start();
        if (!GLDebug::IsEnabled()) {
            // ForceEnable() above still could not wire up the callback (no KHR_debug on this
            // context, e.g. a GPU-less CI runner). GL error counts will read 0; the harness
            // still checks load success, log errors and draw count.
            std::cout << "[SmokeTest] WARNING: GL debug output could not be enabled on this "
                         "context - newGlErrors will read 0." << std::endl;
        }
    }
}

void SmokeHarness::LoadScene() {
    World& world = m_Ctx.world;
    const std::string& path = m_ScenePaths[m_SceneIndex];
    // Every scene draws Shaded and lit whatever the prefs say (HarnessView.h); EndFrame checks it stays so.
    m_ViewNotLit.clear();
    // smoke_min: the guard's own check. Plant what an Unlit + post-FX-off prefs file would leave (the scratch prefs
    // are a copy of the user's), then force and check the scene draws lit (frame 15 below, and every frame in EndFrame).
    m_ViewPlanted = path.find("smoke_min") != std::string::npos;
    if (m_ViewPlanted) {
        m_Ctx.editor.SetShadingModeIndex(2);
        EditorSettings::Get().PostFxOff = true;
    }
    if (!HarnessView::Force(m_Ctx.editor, "SmokeTest")) m_ViewNotLit = HarnessView::Describe(HarnessView::Current(m_Ctx.editor));
    // Baseline BEFORE the load, so an asset error logged *during* Load() (a
    // missing model/texture) counts against this scene instead of being folded
    // into the baseline and ignored (audit #356).
    m_BaselineGlErrors  = GLDebug::ErrorCount();
    m_BaselineLogErrors = Log::CountOf(LogLevel::Error);
    // false: the smoke-test harness only reads these scenes to render and check
    // them - it must never rewrite a committed regression fixture on disk just
    // from loading it (audit #77; tests/smoke-scenes-invalid/ in particular is
    // documented as static, hand-authored fixtures).
    stall_watch::SetWhere(std::filesystem::path(path).filename().string());
    // The open is the longest stretch without a frame: say when it starts and what it took, so a slow or stuck open
    // reads as one in the log (the stall watchdog's notes name the same scene).
    std::cout << "[SmokeTest] Opening " << path << std::endl;
    const double openStart = glfwGetTime();
    const unsigned long long loadsBefore = FrameLoads::Count();
    const ModelCache::Stats modelsBefore = ModelCache::GetStats();
    m_SceneLoadOk = SceneSerializer::Load(world, m_Ctx.assets, path, /*persistMigration=*/false);
    if (m_SceneLoadOk) { // harness overrides for Live GI (TARTARUS_LIVE_GI / TARTARUS_VOXEL_VIEW)
        if (Env::IsSet(Env::Var::LiveGI)) {
            const int v = Env::Int(Env::Var::LiveGI, 0);
            if (v >= 0) world.Render.LiveGIEnabled = v != 0;
        }
        if (Env::IsSet(Env::Var::VoxelView)) {
            EditorSettings::Get().VoxelDebugView = Env::Int(Env::Var::VoxelView, -1);
            if (EditorSettings::Get().VoxelDebugView >= 0) world.Render.LiveGIEnabled = true;
        }
        std::cout << "[SmokeTest] Live GI " << (world.Render.LiveGIEnabled ? "on" : "off") << ", voxel view "
                  << EditorSettings::Get().VoxelDebugView << std::endl;
    }
    const double loadedAt = glfwGetTime();
    m_Ctx.warmRenderResources(); // the editor does the same at startup, before its first frame
    const double warmedAt = glfwGetTime();
    // ... and the model cache's share (Library/Models): models read from it and imported + cooked, with their time
    // (summed over the threads that loaded them, so it can exceed the open's wall time).
    const ModelCache::Stats modelsAfter = ModelCache::GetStats();
    std::printf("[SmokeTest] Loading %s%s (open %.1f s: load %.1f s + warm-up %.1f s, %llu load(s); models: %d from the "
                "cache in %.1f s, %d imported and cooked in %.1f s)\n",
                path.c_str(), m_SceneLoadOk ? "" : "  (Load() reported failure)", warmedAt - openStart, loadedAt - openStart,
                warmedAt - loadedAt, FrameLoads::Count() - loadsBefore, modelsAfter.Hits - modelsBefore.Hits,
                (modelsAfter.HitMs - modelsBefore.HitMs) / 1000.0, modelsAfter.Cooked - modelsBefore.Cooked,
                (modelsAfter.CookMs - modelsBefore.CookMs) / 1000.0);
    std::fflush(stdout);
    // P-53 pin check: prune with the scene open, as an editor session's later prune would, under a deliberately
    // small cap. The scene's own textures (loaded or stored by this process) must all survive. Material textures
    // decode on the async loader, and an entry is pinned only once its load or store ran, so wait for it to drain.
    if (const int pruneMb = Env::Int(Env::Var::TexturePruneAfterOpenMb, 0); pruneMb > 0 && m_SceneLoadOk) {
        const double waitStart = glfwGetTime();
        while (m_Ctx.assets.AsyncInFlight() > 0 && glfwGetTime() - waitStart < 300.0) {
            m_Ctx.assets.PumpAsync(50.0);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        const int inFlight = m_Ctx.assets.AsyncInFlight();
        const TextureCache::PruneStats ps = TextureCache::Prune(nullptr, (uint64_t)pruneMb * 1024 * 1024);
        const int missing = TextureCache::SessionEntriesMissing(); // the scene's entries no longer on disk
        constexpr double MB = 1024.0 * 1024.0;
        std::printf("[SmokeTest] Texture cache pin check: async in flight %d (waited %.1f s); %d entries %.0f MB, %d pinned "
                    "%.0f MB, cap %.0f MB; evicted %d (%.0f MB); this scene's entries missing after: %d%s\n",
                    inFlight, glfwGetTime() - waitStart, ps.Entries, ps.Bytes / MB, ps.Pinned, ps.PinnedBytes / MB,
                    ps.CapBytes / MB, ps.Evicted, ps.EvictedBytes / MB, missing,
                    (missing == 0 && inFlight == 0) ? "" : "  FAIL");
        std::fflush(stdout);
        if (missing != 0 || inFlight != 0)
            Log::Error("[SmokeTest] texture cache pin check: " + std::to_string(missing) + " of this scene's entries evicted, " +
                       std::to_string(inFlight) + " decodes still in flight");
    }
    if (m_SceneLoadOk) SmokeChecks::SceneLoaded(world, m_Ctx.assets, path);
    m_FramesRendered = 0;
    m_PerfPlay = 1;
    m_PerfReplay = false;
    m_SceneStartSeconds = glfwGetTime();
    m_WallFrames = 0;
    m_UnfocusedFrames = 0;
    m_SceneActive = true;
    SceneRendererDebug::ResetVariantDrawCounts(); // #354 per-scene variant tally
    m_PlayScene = path.find("smoke_play") != std::string::npos;
    m_PlayCycles = 0;
    m_ShotScene = m_Shots.Enabled() && !m_PlayScene && m_Ctx.player && m_Ctx.captureGameView;
    m_Shots.Reset();
    m_LocoScene = m_Loco.Enabled() && !m_PlayScene && m_Ctx.player && m_Ctx.captureGameView;
    if (m_LocoScene) m_ShotScene = false; // one shot set per run
    m_Loco.Reset();
    m_SoakScene = m_Soak.Enabled() && !m_PlayScene && m_Ctx.player && m_Ctx.captureGameView;
    if (m_SoakScene) m_ShotScene = m_LocoScene = false;
    m_Soak.Reset();
    m_FirstShotScene = m_FirstShot.Enabled() && !m_SoakScene && !m_PlayScene && m_Ctx.player;
    if (m_FirstShotScene) m_ShotScene = m_LocoScene = false;
    m_FirstShot.Reset();
}

void SmokeHarness::BeginFrame() {
    World& world = m_Ctx.world;
    if (!m_SceneActive) LoadScene();
    const std::string& path = m_ScenePaths[m_SceneIndex];

    // #132 - a smoke_project_sync* scene: the project watcher end to end (Tests/SmokeChecks.cpp).
    if (m_SceneActive && m_FramesRendered == 15 &&
        path.find("smoke_project_sync") != std::string::npos) {
        SmokeChecks::ProjectSync(m_Ctx.editor, world, m_Ctx.assets);
    }

    // #107 - a smoke_materials* scene: every material through the material preview (Tests/SmokeChecks.cpp).
    if (m_SceneActive && m_FramesRendered == 15 &&
        path.find("smoke_materials") != std::string::npos) {
        SmokeChecks::MaterialPreviews(world);
    }

    // smoke_min: the persistent GPU scene's buffers (G-1), read back slot by slot against the candidate list. Nothing
    // draws from them yet; this is what keeps them right until something does, on CI's software GL too.
    if (m_SceneActive && m_FramesRendered == 15 &&
        path.find("smoke_min") != std::string::npos) {
        std::string why;
        if (Renderer::Get().Scene().SelfTest(world, why)) std::cout << "[SmokeTest]   GPU scene matches the candidate list" << std::endl;
        else Log::Error("[SmokeTest] GPU scene: " + why);
    }

    // smoke_min: the view guard (HarnessView) undid the planted Unlit + post FX off.
    if (m_SceneActive && m_FramesRendered == 15 && m_ViewPlanted) {
        const HarnessView::Mode view = HarnessView::Current(m_Ctx.editor);
        if (HarnessView::Lit(view)) std::cout << "[SmokeTest]   view guard: planted Unlit + post FX off, drawing Shaded and lit" << std::endl;
        else Log::Error("[SmokeTest] view guard: the planted prefs were not undone: " + HarnessView::Describe(view));
    }

    // Every scene: how many quiet local lights the verify mode checked so far (a miss is already a log error).
    if (m_SceneActive && m_FramesRendered == 15 && ShadowFrame::SlotDirtyEnabled() && ShadowFrame::CacheVerify()) {
        const ShadowFrame::VerifyTotals& v = ShadowFrame::CacheVerifyTotals();
        std::cout << "[SmokeTest]   local shadow quiet lights: " << v.Checked << " checked, " << v.Missed << " missed" << std::endl;
    }

    // A smoke_ssao_off* scene: rendered with SSAO off; no program may put two sampler types on one unit.
    if (m_SceneActive && m_FramesRendered == 15 &&
        path.find("smoke_ssao_off") != std::string::npos) {
        SmokeChecks::SamplerUnits();
    }

    // A smoke_decals* scene (docs/DECALS.md): by frame 80 the textures are resident and the delayed
    // overflow readback has landed. 574 decals in view; the 270-decal stack must trip the per-cluster
    // cap (bit 1) and nothing may fill the index list (bit 2).
    if (m_SceneActive && m_FramesRendered == 80 &&
        path.find("smoke_decals") != std::string::npos) {
        const int visible = m_Ctx.decalSystem.VisibleCount();
        const unsigned overflow = m_Ctx.clusterGrid.DecalOverflow();
        if (visible < 570) Log::Error("[SmokeTest] decals: expected >= 570 visible, got " + std::to_string(visible));
        else if ((overflow & 1u) == 0u) Log::Error("[SmokeTest] decals: the over-cap cluster was not flagged");
        else if (overflow & 2u) Log::Error("[SmokeTest] decals: the decal index list overflowed");
        else std::cout << "[SmokeTest]   decals OK (" << visible << " visible, overflow " << overflow << ")" << std::endl;
    }

    // #176 - a smoke_prefab* scene: a Prefab Mode round trip (Tests/SmokeChecks.cpp).
    if (m_SceneActive && m_FramesRendered == 15 &&
        path.find("smoke_prefab") != std::string::npos) {
        SmokeChecks::PrefabMode(m_Ctx.editor, world, m_Ctx.assets);
    }

    // Play-mode cycles for a smoke_play* scene: enter at 20 / 55, stop at 40 / 75,
    // within the frame budget. togglePlay() is the same entry the F1 key
    // and the toolbar button use.
    if (m_SceneActive && m_PlayScene) {
        const int f = m_FramesRendered;
        if ((f == 20 || f == 55) && !m_Ctx.playing) { std::cout << "[SmokeTest]   -> Play\n";  m_Ctx.togglePlay(); }
        if ((f == 40 || f == 75) &&  m_Ctx.playing) {
            SmokeChecks::PlayProbe(world, m_Ctx.playerCamera, m_Ctx.playUsesPlayer);
            std::cout << "[SmokeTest]   -> Stop\n";  m_Ctx.togglePlay(); ++m_PlayCycles;
        }
    }

    // TARTARUS_WEAPON_SOAK: Play at frame 20 with the torch on (60 Hz steps), then the random script.
    if (m_SceneActive && m_SoakScene) {
        if (m_FramesRendered == 20 && !m_Ctx.playing) {
            std::cout << "[SmokeTest]   -> Play (weapon soak, 60 Hz frames)" << std::endl;
            Time::SetFixedFrameDelta(1.0f / 60.0f);
            m_Ctx.togglePlay();
            if (m_Ctx.setTorch) m_Ctx.setTorch(true);
        } else if (m_FramesRendered > 20 && m_Ctx.playing) {
            if (!m_Ctx.playUsesPlayer) {
                Log::Error("[WeaponSoak] the scene has no First Person Controller: nothing to drive");
                m_SoakScene = false;
            } else {
                m_Soak.SelectWeapon = m_Ctx.selectWeapon;
                m_Soak.BeforeFrame(*m_Ctx.player, m_Ctx.Weapon());
            }
        }
    }

    // TARTARUS_FIRST_SHOT_PROBE: Play at frame 20 (60 Hz steps), then single shots from each gun, timed.
    if (m_SceneActive && m_FirstShotScene) {
        if (m_FramesRendered == 20 && !m_Ctx.playing) {
            std::cout << "[SmokeTest]   -> Play (first shot probe, 60 Hz frames)" << std::endl;
            Time::SetFixedFrameDelta(1.0f / 60.0f);
            m_Ctx.togglePlay();
        } else if (m_FramesRendered > 20 && m_Ctx.playing) {
            if (!m_Ctx.playUsesPlayer) {
                Log::Error("[FirstShot] the scene has no First Person Controller: nothing to drive");
                m_FirstShotScene = false;
            } else {
                m_FirstShot.SelectWeapon = m_Ctx.selectWeapon;
                m_FirstShot.BeforeFrame(*m_Ctx.player, m_Ctx.Weapon());
            }
        }
    }

    // TARTARUS_LOCO_SHOTS: Play at frame 20 with the torch on, then drive the body through its locomotion.
    if (m_SceneActive && m_LocoScene) {
        if (m_FramesRendered == 20 && !m_Ctx.playing) {
            std::cout << "[SmokeTest]   -> Play (locomotion shots, 60 Hz frames)" << std::endl;
            Time::SetFixedFrameDelta(1.0f / 60.0f); // the run's timeline is in 60 Hz frames, whatever the render rate
            m_Ctx.togglePlay();
            if (m_Ctx.setTorch) m_Ctx.setTorch(true);
        } else if (m_FramesRendered > 20 && m_Ctx.playing) {
            if (!m_Ctx.playUsesPlayer) {
                Log::Error("[LocoShots] the scene has no First Person Controller: nothing to drive");
                m_LocoScene = false;
            } else {
                m_Loco.SelectWeapon = m_Ctx.selectWeapon;
                m_Loco.Motion = m_Ctx.viewMotion;
                m_Loco.BeforeFrame(m_Ctx.world, *m_Ctx.player, m_Ctx.body, m_Ctx.Weapon());
            }
        }
    }
    // TARTARUS_CAMERA_SHOTS: Play at frame 20 with the torch on, then pose the player camera for each shot.
    if (m_SceneActive && m_ShotScene) {
        if (m_FramesRendered == 20 && !m_Ctx.playing) {
            std::cout << "[SmokeTest]   -> Play (camera shots)" << std::endl;
            m_Ctx.togglePlay();
            if (m_Ctx.setTorch) m_Ctx.setTorch(true);
        } else if (m_FramesRendered > 20 && m_Ctx.playing) {
            if (!m_Ctx.playUsesPlayer) {
                Log::Error("[CameraShots] the scene has no First Person Controller: nothing to shoot");
                m_ShotScene = false;
            } else {
                m_Shots.BeforeFrame(*m_Ctx.player, m_Ctx.Weapon());
            }
        }
    }
}

// --perf-bench: this frame's measurement, and the report at the end of a phase.
void SmokeHarness::PerfFrame() {
    const bool& playing = m_Ctx.playing;
    const bool& playMaximized = m_Ctx.playMaximized;
    const LaunchOptions& opt = m_Opt;
    if (opt.perfBenchMode) {
        const double frameMs = m_Perf.TakeFrameMs();
        // The edit phase starts once the scene has streamed in. On a cold open the impostor atlases were still
        // decoding, so the far trees drew as full meshes (Forest: 767 draws / 2.1M tris vs 631 / 1.4M warm).
        if (m_FramesRendered == 1 && !playing) {
            constexpr int kPerfStreamHold = 3000;
            const bool streaming = m_Ctx.decalSystem.Streaming() || m_Ctx.assets.AsyncInFlight() > 0 ||
                                   (ImpostorLibrary::Wanted() && !ImpostorLibrary::Enabled());
            if (streaming && m_PerfHold < kPerfStreamHold) {
                ++m_PerfHold;
                --m_FramesRendered; // this frame again next time round
                return;
            }
            if (m_PerfHold > 0 || streaming)
                std::cout << "[PerfBench] waited " << m_PerfHold << " frame(s) for streaming"
                          << (streaming ? " - still streaming, measuring anyway" : "")
                          << " [decals=" << m_Ctx.decalSystem.Streaming() << " async=" << m_Ctx.assets.AsyncInFlight()
                          << " impostors=" << (ImpostorLibrary::Wanted() && !ImpostorLibrary::Enabled()) << "]" << std::endl;
            m_PerfHold = 0;
        }
        if (m_PerfReplay) { // the next Play (its Enter Play frame is this phase's first)
            m_PerfReplay = false;
            ++m_PerfPlay;
            m_Ctx.togglePlay();
            if (m_Ctx.setTorch && Env::Flag(Env::Var::PerfTorch)) m_Ctx.setTorch(true);
            m_Ctx.setMaximized(true);
        }
        const int phaseFrame = (m_FramesRendered - 1) % PerfBench::kPhaseFrames + 1;
        if (phaseFrame > m_Perf.Warmup()) m_Perf.Sample(frameMs, phaseFrame);
        if (phaseFrame == PerfBench::kPhaseFrames) {
            const std::string phase = !playing ? "edit" : !playMaximized ? "play" : m_PerfPlay > 1 ? "play-max-" + std::to_string(m_PerfPlay) : "play-max";
            m_Perf.ReportPhase(std::filesystem::path(m_ScenePaths[m_SceneIndex]).filename().string(), phase.c_str(),
                               m_Ctx.editor.GetRenderStats().DrawCalls, m_Ctx.editor.GetRenderStats().Triangles,
                               m_Ctx.window.GetWidth(), m_Ctx.window.GetHeight());
            // Its own prefix: scripts that parse "[PerfBench] <scene> (<phase>)" rows for numbers don't catch it.
            std::cout << "[PerfBench] view (" << phase << ") " << std::filesystem::path(m_ScenePaths[m_SceneIndex]).filename().string()
                      << ": " << (m_ViewNotLit.empty() ? "Shaded, lit" : "NOT LIT: " + m_ViewNotLit) << std::endl;
            if (m_FramesRendered < m_FrameBudget) {
                if (!playing) {
                    m_Ctx.togglePlay();
                    if (m_Ctx.setTorch && Env::Flag(Env::Var::PerfTorch)) m_Ctx.setTorch(true);
                } else if (!playMaximized) m_Ctx.setMaximized(true);
                else if (m_PerfPlay < m_PerfPlays) { m_Ctx.togglePlay(); m_PerfReplay = true; } // Stop; Play again next frame
            }
        }
    }
}

void SmokeHarness::ScoreScene() {
    Time::SetFixedFrameDelta(0.0f); // the locomotion shots' (and the soak's) fixed steps end with their scene
    int newErrors    = GLDebug::ErrorCount() - m_BaselineGlErrors;
    int newLogErrors = Log::CountOf(LogLevel::Error) - m_BaselineLogErrors;
    int drawCalls    = m_Ctx.editor.GetRenderStats().DrawCalls;
    // A scene is only viable end-to-end if it loaded, introduced no new GL or
    // log errors across load+render, and actually drew something (audit #356).
    // Leave play mode before scoring / advancing, so the scene snapshot is
    // restored and the next scene loads from a clean editor state.
    if (m_Ctx.playing) { m_Ctx.togglePlay(); ++m_PlayCycles; }

    std::string cause;
    if (!m_SceneLoadOk)      cause += "Load() failed; ";
    cause += m_SetupError;
    cause += m_GoldenError;
    m_GoldenError.clear();
    m_SetupError.clear(); // counted once, against the first scene
    if (!m_ViewNotLit.empty()) cause += "view not Shaded and lit (" + m_ViewNotLit + "); ";
    if (newLogErrors > 0)    cause += std::to_string(newLogErrors) + " new log error(s); ";
    if (newErrors > 0)       cause += std::to_string(newErrors) + " new GL error(s); ";
    if (drawCalls <= 0)      cause += "zero draw calls; ";
    // A smoke_play* scene must actually have completed its Play -> Stop cycles.
    if (m_PlayScene && m_PlayCycles < 2)
        cause += "play-mode cycles incomplete (" + std::to_string(m_PlayCycles) + "/2); ";
    bool pass = cause.empty();
    const std::string& path = m_ScenePaths[m_SceneIndex];
    m_Results.push_back({path, m_FramesRendered, newErrors, newLogErrors,
                         drawCalls, m_SceneLoadOk, pass, cause});
    // #354: which ShaderAsset variant keys drew this scene (0 = default program).
    std::string variants;
    for (const auto& [key, n] : SceneRendererDebug::VariantDrawCounts()) {
        char vbuf[48];
        std::snprintf(vbuf, sizeof(vbuf), " 0x%02x=%llu", key, (unsigned long long)n);
        variants += vbuf;
    }
    // Wall time and frame rate: the frame cost of a run at unlocked FPS (TARTARUS_UNLOCKED_FPS), and how many of its
    // frames the window spent without focus.
    const double wall = std::max(1e-6, glfwGetTime() - m_SceneStartSeconds);
    char timing[96];
    std::snprintf(timing, sizeof(timing), " rendered=%d wall=%.1fs fps=%.0f unfocused=%d", m_WallFrames, wall, m_WallFrames / wall,
                  m_UnfocusedFrames);
    std::cout << "[SmokeTest] " << (pass ? "PASS" : "FAIL") << "  "
              << std::filesystem::path(path).filename().string()
              << "  frames=" << m_FramesRendered << timing
              << " loadOk=" << (m_SceneLoadOk ? 1 : 0)
              << " newGlErrors=" << newErrors
              << " newLogErrors=" << newLogErrors
              << " drawCalls=" << drawCalls
              << " view=" << (m_ViewNotLit.empty() ? "Shaded-lit" : "NOT-LIT")
              << (m_PlayScene ? ("  playCycles=" + std::to_string(m_PlayCycles)) : "")
              << (variants.empty() ? "" : ("  variants:" + variants))
              << (pass ? "" : ("  cause: " + cause)) << std::endl;
    ++m_SceneIndex;
    m_SceneActive = false;
}

// TARTARUS_GOLDEN: the Scene view now (its LDR tonemap output), shrunk, against the scene's reference. `update` writes
// the reference instead. A scene with no reference fails a check: a missing file must not read as a match.
void SmokeHarness::CheckGolden() {
    const std::string scene = std::filesystem::path(m_ScenePaths[m_SceneIndex]).stem().string();
    // smoke_project_sync edits project files on frame 15 and its picture depends on when the watcher settles.
    if (scene.find("smoke_project_sync") != std::string::npos) {
        std::cout << "[SmokeTest]   golden " << scene << ": not compared (its picture depends on file-watcher timing)" << std::endl;
        return;
    }
    const std::string refPath = (std::filesystem::path(m_GoldenDir) / (scene + ".png")).string();
    Framebuffer& fb = m_Ctx.sceneFramebuffer;
    if (!fb.IsValid() || fb.Width() <= 0 || fb.Height() <= 0) {
        m_GoldenError += "golden: no Scene view to capture; ";
        return;
    }
    std::vector<unsigned char> px = FrameCapture::GrabTopDown(fb.Handle(), fb.Width(), fb.Height());
    for (size_t i = 3; i < px.size(); i += 4) px[i] = 255;
    const GoldenImage::Image actual = GoldenImage::Shrink(px, fb.Width(), fb.Height());
    if (m_GoldenMode == 2) {
        if (GoldenImage::Save(refPath, actual)) std::cout << "[SmokeTest]   golden: wrote " << refPath << std::endl;
        else m_GoldenError += "golden: could not write " + refPath + "; ";
        return;
    }
    GoldenImage::Image reference;
    if (!GoldenImage::Load(refPath, reference)) {
        m_GoldenError += "golden: no reference " + refPath + " (record one with TARTARUS_GOLDEN=update); ";
        return;
    }
    const GoldenImage::Diff d = GoldenImage::Compare(reference, actual);
    char line[192];
    if (!d.SizeMatches) {
        std::snprintf(line, sizeof line, "golden: size %dx%d, reference %dx%d; ", actual.W, actual.H, reference.W, reference.H);
        m_GoldenError += line;
    } else {
        std::snprintf(line, sizeof line, "%.3f%% of pixels differ (tolerance %.3f%%), mean %.2f levels, max %d",
                      d.FractionOver * 100.0, m_GoldenTolerance * 100.0, d.MeanAbs, d.MaxChannel);
        std::cout << "[SmokeTest]   golden " << scene << ": " << line << std::endl;
        if (d.FractionOver > m_GoldenTolerance) {
            m_GoldenError += std::string("golden: ") + line + "; ";
            const std::string failDir = (std::filesystem::path(m_GoldenDir) / "failed").string();
            if (GoldenImage::Save((std::filesystem::path(failDir) / (scene + ".png")).string(), actual))
                std::cout << "[SmokeTest]   golden: this run's picture is in " << failDir << std::endl;
        }
    }
}

void SmokeHarness::EndFrame() {
    // Count this frame toward the active scene's quota; once it's rendered enough,
    // score it (new GL errors + draw count) and advance to the next scene.
    stall_watch::g_Frames.fetch_add(1, std::memory_order_relaxed);
    if (!m_SceneActive) return;
    ++m_FramesRendered;
    ++m_WallFrames;
    // A frame drawn with anything but the normal look (a key press in a visible run, a script) fails the scene: its
    // numbers and pictures would be wrong.
    if (m_ViewNotLit.empty()) {
        const HarnessView::Mode view = HarnessView::Current(m_Ctx.editor);
        if (!HarnessView::Lit(view)) {
            m_ViewNotLit = HarnessView::Describe(view);
            Log::Error("[SmokeTest] frame " + std::to_string(m_FramesRendered) + " drew with " + m_ViewNotLit +
                       ", not Shaded and lit: this scene fails");
        }
    }
    if (glfwGetWindowAttrib(m_Ctx.window.Handle(), GLFW_FOCUSED) == 0) ++m_UnfocusedFrames;
    PerfFrame();
    if (!m_ShotCameras.empty() && !m_Opt.perfBenchMode) ShotCameraFrame();
    if (m_GoldenMode && m_FramesRendered == kGoldenFrame) CheckGolden();
    if (m_ShotScene && m_Ctx.playing && m_FramesRendered > 21) m_Shots.AfterFrame(*m_Ctx.player, m_Ctx.Weapon(), m_Ctx.captureGameView);
    if (m_LocoScene && m_Ctx.playing && m_FramesRendered > 21) m_Loco.AfterFrame(*m_Ctx.player, m_Ctx.body, m_Ctx.captureGameView);
    if (m_SoakScene && m_Ctx.playing && m_FramesRendered > 21) m_Soak.AfterFrame(*m_Ctx.player, m_Ctx.Weapon(), m_Ctx.body, m_Ctx.captureGameView);
    if (m_FirstShotScene && m_Ctx.playing && m_FramesRendered > 21) m_FirstShot.AfterFrame(m_Ctx.Weapon(), m_Ctx.captureGameView);
    const bool shooting = (m_ShotScene && !m_Shots.Done() && m_FramesRendered < 30 + CameraShots::FramesNeeded()) ||
                          (m_LocoScene && !m_Loco.Done() && m_FramesRendered < 30 + m_Loco.FramesNeeded()) ||
                          (m_SoakScene && !m_Soak.Done() && m_FramesRendered < 60 + WeaponSoak::kFrames) ||
                          (m_FirstShotScene && !m_FirstShot.Done() && m_FramesRendered < 60 + FirstShotProbe::FramesNeeded());
    if (m_FramesRendered >= m_FrameBudget && !shooting) ScoreScene();
}

bool SmokeHarness::Summary() const {
    // Deliberately skip the normal exit path entirely (no play-mode revert, no
    // save-on-exit) - smoke-tested scenes were never really "open" from the user's
    // point of view and must not get written back to disk.
    stall_watch::SetWhere("shutdown after the summary");
    std::cout << "\n[SmokeTest] ==== Summary ====" << std::endl;
    // No scenes discovered is itself a failure - an empty scene folder must not read
    // as a green run (audit #356 / TEST-101).
    bool allPassed = !m_Results.empty() && m_ScenePaths.size() == m_Results.size();
    for (const auto& r : m_Results) {
        std::cout << "[SmokeTest] " << (r.pass ? "PASS" : "FAIL") << "  "
                  << std::filesystem::path(r.scenePath).filename().string()
                  << "  frames=" << r.frames
                  << " loadOk=" << (r.loadOk ? 1 : 0)
                  << " newGlErrors=" << r.newGlErrors
                  << " newLogErrors=" << r.newLogErrors
                  << " drawCalls=" << r.drawCalls
                  << (r.pass ? "" : ("  cause: " + r.cause)) << std::endl;
        if (!r.pass) allPassed = false;
    }
    std::cout << "[SmokeTest] " << m_Results.size() << " scene(s) - "
              << (allPassed ? "ALL PASSED" : "FAILURES DETECTED") << std::endl;
    stall_watch::g_ExitCode = allPassed ? 0 : 1; // Finish() returns the same code
    return allPassed;
}

// --smoke-shots with TARTARUS_SHOT_CAMERAS: each camera's capture, and the pose for the next frame.
void SmokeHarness::ShotCameraFrame() {
    Camera& editorCamera = m_Ctx.editorCamera;
    Framebuffer& sceneFramebuffer = m_Ctx.sceneFramebuffer;
    if (m_FramesRendered == 1 && !m_LightsOnly.empty()) {
        LightSwitch::SetAll(m_Ctx.world, false);
        std::stringstream names(m_LightsOnly);
        std::string circuit;
        while (std::getline(names, circuit, ';'))
            if (!circuit.empty() && !LightSwitch::Set(m_Ctx.world, circuit, true))
                Log::Warn("Smoke shots: no light circuit '" + circuit + "'");
    } else if (m_FramesRendered == 1 && m_LightsMode >= 0) {
        if (m_LightsMode == 1) LightSwitch::SetAll(m_Ctx.world, true);
        else LightSwitch::Update(m_Ctx.world, glm::vec3(0.0f), glm::vec3(0.0f, 0.0f, -1.0f), false);
    }
    const int shot = (m_FramesRendered - m_ShotCameraStart) / kShotCameraSettle;
    const bool captureFrame = m_FramesRendered >= m_ShotCameraStart &&
                              (m_FramesRendered - m_ShotCameraStart) % kShotCameraSettle == 0 &&
                              shot < (int)m_ShotCameras.size() && sceneFramebuffer.IsValid();
    // Textures decode in the background and a LOD cross-fade caught mid-way shows as dither: each capture waits on the
    // same pose until they're done, up to kShotStreamHold frames per scene.
    if (m_FramesRendered == 1) m_ShotHold = 0;
    // Live GI: the voxelizer catches up with the camera over several frames; hold the capture until its queue is empty
    // (up to kVoxelHold frames per shot).
    const VoxelScene* vox = m_Ctx.voxelScene;
    const bool voxActive = vox && vox->Active();
    const bool voxBusy = captureFrame && voxActive
                         && (vox->LastStats().PendingVoxels > 0 || vox->LastStats().WaitingSlots > 0)
                         && m_VoxelHold < kVoxelHold;
    // Then Live GI's probes converge over time: once the voxels are settled, hold kProbeSettle more frames.
    const bool probeBusy = captureFrame && voxActive && !voxBusy && m_ProbeHold < kProbeSettle;
    if (voxBusy) {
        ++m_VoxelHold;
        --m_FramesRendered;
    } else if (probeBusy) {
        ++m_ProbeHold;
        --m_FramesRendered;
    }
    constexpr int kShotStreamHold = 3000;
    const bool busy = m_Ctx.decalSystem.Streaming() || m_Ctx.assets.AsyncInFlight() > 0 || m_Ctx.world.LodFadeActive();
    const bool hold = !voxBusy && !probeBusy && captureFrame && busy && m_ShotHold < kShotStreamHold;
    if (voxBusy || probeBusy) {
    } else if (hold) {
        ++m_ShotHold;
        --m_FramesRendered; // this frame again next time round
    } else if (captureFrame && busy) {
        Log::Warn("Smoke shots: still streaming after " + std::to_string(kShotStreamHold) + " held frames - captured anyway.");
    }
    if (captureFrame && !hold && !voxBusy && !probeBusy) {
        if (voxActive) {
            const std::int64_t left = vox->LastStats().PendingVoxels;
            const std::size_t waiting = vox->LastStats().WaitingSlots;
            std::cout << "[Shots] " << m_ShotCameras[shot].Name << ": voxels "
                      << (left == 0 && waiting == 0
                              ? "settled after " + std::to_string(m_VoxelHold) + " frames"
                              : "NOT settled after " + std::to_string(m_VoxelHold) + " frames (" + std::to_string(left) + " voxels pending)")
                      << " (waiting slots " << waiting << "), probes " << m_ProbeHold << " frames" << std::endl;
        }
        m_VoxelHold = 0;
        m_ProbeHold = 0;
        const int w = sceneFramebuffer.Width(), h = sceneFramebuffer.Height();
        const std::string stem = std::filesystem::path(m_ScenePaths[m_SceneIndex]).stem().string();
        FrameCapture::WritePngTo(m_Opt.smokeShotsDir, stem + "_" + m_ShotCameras[shot].Name, w, h,
                                 FrameCapture::GrabTopDown(sceneFramebuffer.Handle(), w, h));
    }
    // The pose for the NEXT frame: each camera holds from the previous capture up to its own.
    const int next = m_FramesRendered + 1;
    const int pose = std::clamp((next - 1 - m_ShotCameraStart) / kShotCameraSettle + (next > m_ShotCameraStart ? 1 : 0), 0,
                                (int)m_ShotCameras.size() - 1);
    editorCamera.Position = m_ShotCameras[pose].Position;
    editorCamera.Yaw = m_ShotCameras[pose].Yaw;
    editorCamera.Pitch = m_ShotCameras[pose].Pitch;
    if (Env::IsSet(Env::Var::ShotFov)) editorCamera.Fov = Env::Float(Env::Var::ShotFov, editorCamera.Fov);
}
