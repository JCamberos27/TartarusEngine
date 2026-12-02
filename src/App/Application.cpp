#include "App/Application.h"
#include "App/GameShellWiring.h"
#include "App/OutfitWaitGate.h"
#include "TerrainSystem.h"

#include "Window.h"
#include "Core/Env.h"
#include "Input.h"
#include "InputMap.h"
#include "TimeService.h"
#include "LiveReload.h"
#include "CrashHandler.h"
#include "Shader.h"
#include "Camera.h"
#include "Player.h"
#include "FirstPersonPresentation.h"
#include "WeaponLab.h"            // --weapon-lab
#include "BodyDebugDraw.h"
#include "FirstPersonBody.h"
#include "World.h"
#include "Components.h"
#include "gl.h"

#include "AudioEngine.h"
#include "AssetLibrary.h"
#include "KnifeFxLibrary.h"
#include "Combat/FxSprites.h"
#include "HotReloadGameModule.h"
#include "HotReloadEditorModule.h"
#include "EditorModuleAPI.h" // EditorConsoleState (Clear on Play / Error Pause — #236 A5)
#include "EditorLayer.h"
#include "EditorRestart.h"   // Rebuild & Restart
#include "RestartState.h"    // its startup scene and --restore-check report
#include "EditorSettings.h"
#include "EditorSound.h"
#include "AppAudioMuter.h"
#include "EditorTheme.h"   // grid axis colours (GridColors)
#include "FKeyRow.h"
#include "AnimDebug/AnimDebugSession.h" // F10: the animation debug overlay and its third-person camera
#include "TartarusVersion.h"            // the git describe a saved moment (Ctrl+F10) carries
#include "Shortcuts.h" // play / window keys route through the Shortcuts Manager (#236 F)
#include "Model.h"
#include "SceneSerializer.h"
#include "Grid.h"
#include "DebugLineGather.h"   // #185 collider overlay lines (Physics / Audio / Game state)
#include "DebugLineRenderer.h" // ...drawn by the Renderer
#include "Sky.h"
#include "SkyAtmosphere.h"
#include "TimeOfDay.h"
#include "Material.h"
#include "ShaderLibrary.h"
#include "App/PlayAssetsWarmup.h"
#include "GpuScene.h"
#include "TintOverlayRenderer.h"
#include "HdrTarget.h"
#include "OpaqueColorCopy.h"
#include "Tonemapper.h"
#include "Upscaler.h"
#include "TemporalAA.h"
#include "Tests/EditorUiTests.h" // --editor-tests
#include "Tests/MotionDemo.h"    // --editor-tests "motion demo": the 60 fps recorder
#include "App/LaunchOptions.h"
#include "App/CliTools.h"
#include "App/EditorCamera.h"
#include "App/ScratchProfile.h"
#include "App/SystemReport.h"
#include "App/PlaySession.h"
#include "Tests/EditorShot.h"
#include "Tests/FrameCapture.h"
#include "Tests/SmokeHarness.h"
#include "LightBuffer.h"
#include "ClusterGrid.h"
#include "DecalSystem.h"
#include "CascadedShadowMap.h"
#include "SpotShadowMap.h"
#include "PointShadowMap.h"
#include "LightGather.h"
#include "ShadowFrame.h"
#include "SelectionOutline.h"
#include "ViewPipeline.h"
#include "StillModelCache.h"
#include "App/PlayFrame.h"
#include "App/CombatWiring.h"
#include "IblProbe.h"
#include "Cubemap.h"               // PR13: HDRI environment cubemap
#include "ReflectionProbeArray.h"  // PR14: placed reflection probes
#include "ReflectionProbeCapture.h" // probes that capture the room around them
#include "GIVolumes.h"              // baked GI volumes
#include "GIBaker.h"                // --bake-gi
#include "OutfitSystem.h"          // character outfits: skin hidden under clothing
#include "Ssao.h"                  // PR15: depth pre-pass + screen-space ambient occlusion
#include "RenderFrameContext.h"    // audit #359 — per-viewport scene-draw inputs
#include "SceneRenderer.h"         // audit #359 pass 2 — host-owned scene-draw pass
#include "InstanceBatch.h"         // GPU instancing of the depth-only passes
#include "Bloom.h"                 // PR16: threshold + blur bloom post-process
#include "GLStateCache.h"
#include "Profiler.h"
#include "PhysicsWorld.h" // #185 — PhysX world stepped during Play
#include "GravityGun.h" // the player's always-on grab/throw ability
#include "Flashlight.h" // F: the player's torch
#include "TrajectoryRibbon.h" // the gravity gun's predicted throw arc
#include "WeaponFxRenderer.h" // the weapon's laser and bullet holes
#include "BulletHoles.h"
#include "SprayCan.h"           // Decals P4: the gameplay spray can (F6 in Play)
#include "Audio/AudioTest.h" // --audio-test
#include "ShellCasings.h"
#include "AI/NpcDirector.h"     // the training dummies
#include "Combat/CombatFx.h"
#include "Combat/BloodFx.h"
#include "AI/Npc.h"
#include "BloodRenderer.h"
#include "Audio/FoleyAudio.h"
#include "Audio/ImpactAudio.h"
#include "AI/NpcTest.h"         // --npc-test
#include "Combat/PlayerVitals.h" // the player's health, death and respawn
#include "Combat/ImpactFx.h"
#include "Combat/BloodLab.h"
#include "CombatHud.h"          // the AI overlay and the F-row's world lines over Play
#include "DevPanel.h"           // the dev overlay in Play
#include "DevSpawner.h"         // F9-F12 spawns
#include "PlayerLook.h"         // F7 / F8
#include "GameViewPanel.h"
#include "EditorPanels.h"
#include "Core/Paths.h"
#include "PlayerConfig.h" // #174
#include "ScriptIDE.h"
#include "LayerRegistry.h"
#include "ProjectSettings.h"
#include "AssetChangeHooks.h"
#include "AssetDatabase.h"
#include "ProjectWatcher.h" // #132
#include "ThumbnailCache.h"
#include "SplashScreen.h"
#include "GLDebug.h"
#include "Log.h"
#include "TextureCache.h"
#include "ModelCache.h"
#include "ProgramBinaryCache.h"

#include <GLFW/glfw3.h>
#include <glm/gtc/matrix_transform.hpp>
#include <iostream>
#include <filesystem>
#include <fstream>
#include <string>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <thread>
#include <vector>
#include <chrono>
#include <ctime>
#include <future>
#include <optional>
#pragma warning(disable: 4996) // stb_image_write.h's own sprintf() use, not this file's
#include "Renderer/UploadStaging.h"
#include "Renderer/GLRetire.h"
#include <cstdio>
#include <stb_image_write.h>
#include <cstring>
#include <imgui_internal.h> // --editor-shot finds dock tabs by title
#include <cstdlib>

// #165 - the roll that, applied on top of yaw/pitch, lines Camera::Up() up with the entity's own
// +Y, so a tilted scene Camera plays back tilted exactly like the edit-mode Game preview.
static float RollFromWorld(const glm::mat4& m, const Camera& unrolled) {
    const glm::vec3 up = glm::vec3(m[1]);
    const float x = -glm::dot(up, unrolled.Right()), y = glm::dot(up, unrolled.Up());
    return (x * x + y * y) > 1e-12f ? glm::degrees(std::atan2(x, y)) : 0.0f;
}

// --bake-gi TARTARUS_GI_BAKE_TRACE: the last light gather's shadow-slot holders as one stable line, names sorted
// ("spots[2]: A, B | points[1]: C"), so the baker can tell when a pass's shadowed set changes between probe batches.
static std::string DescribeShadowHolders(const World& world, const LightGather& gather) {
    auto names = [&](const std::unordered_map<entt::entity, int>& slots) {
        std::vector<std::string> v;
        for (const auto& [e, slot] : slots) {
            if (!world.Registry.valid(e)) { v.push_back("<flashlight>"); continue; } // the torch's key, not an entity
            const auto* nc = world.Registry.try_get<NameComponent>(e);
            v.push_back(nc && !nc->Name.empty() ? nc->Name : "#" + std::to_string((std::uint32_t)e));
        }
        std::sort(v.begin(), v.end());
        std::string s = "[" + std::to_string(v.size()) + "]:";
        for (std::size_t i = 0; i < v.size(); ++i) s += (i ? ", " : " ") + v[i];
        return s;
    };
    return "spots" + names(gather.SpotSlotHolders()) + " | points" + names(gather.PointSlotHolders());
}

// Renderables that never animate, skipped by the animation tick and the pre-skin gather (Renderer/StillModelCache.h).
static StillModelCache s_StillModels;

Application::Application(const LaunchOptions& opt, const char* argv0) : m_Opt(opt), m_Argv0(argv0) {}

// Everything between the command line and the engine's window: the unattended runs' scratch folders, the crash tests,
// the paths, the built game's player.json, the log. Then the session itself.
int Application::Run() {
    const LaunchOptions& opt = m_Opt;
    const char* argv0 = m_Argv0;
    const bool& headless = m_Headless;
    const bool& playerMode = m_PlayerMode;
    PlayerConfig& playerCfg = m_PlayerCfg;
    const std::string& crashTestInEditor = opt.crashTestInEditor;
    // --smoke-test is non-interactive: no splash, and fatal errors go to stderr +
    // a nonzero exit instead of a modal MessageBox that a headless/CI desktop never dismisses
    // (audit BUG-102).
    m_Headless = opt.smokeTestMode || opt.editorTestsMode;
    if (opt.editorTestsMode && !PrepareEditorTestsProfile(opt)) return 1;
    if (!opt.restoreCheckReport.empty() && !PrepareRestoreCheckProfile()) return 1; // never the real user folder
    const bool giBakeMode = opt.mode == LaunchMode::BakeGI;
    CrashHandler::SetInteractive(!headless && opt.editorShotDir.empty() && !giBakeMode && opt.restoreCheckReport.empty()); // #148: no crash dialog on an unattended run
    // --editor-shot and --bake-gi run on a copy of the user's prefs, so the run's window, camera and last scene stay its own.
    if ((!opt.editorShotDir.empty() || giBakeMode) && !PrepareEditorShotProfile(opt)) return 1;
    if (opt.smokeTestMode && !PrepareSmokeProfile()) return 1; // smoke / perf / npc: per-instance prefs when named

    // #148: `--crash-test <kind>` deliberately crashes through one path so the handler (dump,
    // stderr line, dialog) can be checked: av | overflow | abort | purecall | invalidparam | terminate.
    if (opt.mode == LaunchMode::CrashTest) {
        CrashHandler::SetInteractive(opt.crashDialog);
        CrashHandler::CrashForTest(opt.crashTestKind.c_str());
    }
    // #148: `--crash-test-in-editor <kind>` crashes the same way, but a few seconds into a normal
    // editor session with the scene marked dirty, to exercise the crash-time recovery save.
    if (!crashTestInEditor.empty()) CrashHandler::SetInteractive(opt.crashDialog);

    // Resolve shipped engine assets (shaders, fonts, branding) relative to the executable, not
    // the working directory, so a launch from the repo root or an unrelated CWD still finds
    // them (audit #355 / BUG-102).
    EnginePaths::Init(argv0);
    if (opt.buildMode) return RunBuildTool(opt.buildOutArg); // #174 - no window, GL or audio needed: this only copies files

    // #174 - a player.json next to the exe (written by File > Build) makes this run as the built
    // game: its own project folder and user-data folder, straight into Play, no editor UI.
    m_PlayerMode = !headless &&
        PlayerConfig::Load((std::filesystem::path(EnginePaths::ExeDir()) / PlayerConfig::kFileName).string(), playerCfg);
    if (playerMode) {
        UserPaths::SetAppName(playerCfg.UserFolderName());
        std::error_code pe;
        const std::filesystem::path shipped = std::filesystem::path(EnginePaths::ExeDir()) / "project";
        if (std::filesystem::is_directory(shipped, pe)) ProjectPaths::SetRootOverride(shipped.string());
    }
    // A shipped game doesn't watch its files for edits; a development build still does.
    LiveReload::SetEnabled(!playerMode || playerCfg.DevelopmentBuild);
    // Rebuild & Restart: the editor that started this one (--wait-pid) is still closing and writing its prefs, log
    // and recovery snapshot; let it finish before any of them is read, then delete the <exe>.old it ran from.
    const bool oldEditorExited = headless || playerMode || EditorRestart::CleanupAtStartup(opt.waitPid);
    // --editor-tests: the tracked project/settings.json and layers.json go back as they were when the run ends.
    std::optional<ProjectFilesGuard> projectFiles;
    if (opt.editorTestsMode || !opt.restoreCheckReport.empty()) projectFiles.emplace();

    // #132 - register the project's assets on a worker thread while the window, GL context and
    // shaders come up. Any GUID lookup made before it finishes waits for it.
    AssetDatabase::BeginScanProject();

    // #146: a persistent log for bug reports (Unity's Editor.log). Headless runs get their own
    // file so a smoke test on a dev machine doesn't rotate away the last real editor session's.
    const char* logName = headless ? "Headless.log" : playerMode ? "Player.log" : "Editor.log";
    const std::string logPath = Log::OpenFile(logName); // "" when no file could be opened
    if (!oldEditorExited)
        Log::Warn("Rebuild & Restart: the old editor (pid " + std::to_string(opt.waitPid) + ") hasn't exited after " +
                  std::to_string(EditorRestart::kWaitOldEditorMs / 1000) + " s; going on.");
    // A built game's dumps go to its own user folder; each keeps a copy of this run's log beside it.
    CrashHandler::SetReportLocation(UserPaths::Root(), logPath.empty() ? std::string(logName) : logPath);
    WireGameShell(); // gameplay's keys, sounds, F-row pill and look prefs come from the editor
    return RunSession();
}

// The session: init (window, GL, audio, shaders, the scene and the editor), the frame loop, and shutdown. Its locals are
// declared in an order that is load-bearing for teardown (see the notes beside them): CoreShutdownGuard sits right after
// AudioEngine::Init so audio and PhysX go down last, and only the splash and the window are declared before it.
namespace {
// The crash handler takes a plain function: what it saves lives here (AppSession sets and clears it).
static EditorLayer* s_CrashEditor = nullptr;
static World* s_CrashWorld = nullptr;
static AssetLibrary* s_CrashAssets = nullptr;

// One run of the engine: what Application::RunSession used to hold in locals, as members in the same order, so
// they are built in the order the old function built them and destroyed in reverse. The statements that ran between
// two locals are Step members at that place. Frame() is one iteration of the frame loop, Finish() what came after it.
class AppSession {
public:
    AppSession(const LaunchOptions& o, const char* a, bool h, bool p, PlayerConfig& cfg)
        : opt(o), argv0(a), headless(h), playerMode(p), playerCfg(cfg) {}
    AppSession(const AppSession&) = delete;
    AppSession& operator=(const AppSession&) = delete;

    bool Frame();
    int Finish();
    // The frame loop hit an exception: Play reverted and a recovery snapshot written while the editor and world exist.
    void EmergencyRecoverySave() {
        // A --bake-gi mid-bake: the lights, sky, switches and doors as loaded (the posed doors never reach the file).
        if (giBaker && giBaker->DoorsPosed()) giBaker->Abort(world, "exception");
        if (!headless) editor.EmergencyRecoverySave(world, assets);
    }

private:
    // Runs a statement at its place in the member order.
    struct Step {
        template <typename F> explicit Step(F&& f) { f(); }
    };
    void ShutdownEditor() {
        if (giBaker) giBaker->RestoreDoors(world); // a bake closed before Finish leaves no posed door behind
        editor.Shutdown();
        SharedMotionDatabase::ReleaseKept(); // the motion database kept between Plays (and scenes) until now
        editorModule.Shutdown();
        AppAudioMuter::Shutdown();
        EditorSound::Shutdown();
        GLRetire::Flush(); // anything a render target retired after the last frame, while the context still lives
    }

    const LaunchOptions& opt;
    const char* argv0;
    const bool headless;
    const bool playerMode;
    PlayerConfig& playerCfg;
    const bool giBakeMode = opt.mode == LaunchMode::BakeGI;
    // A harness run's window never shows (KeepsWindowHidden): not on a desktop someone is using.
    const bool hiddenRun = !playerMode && KeepsWindowHidden(opt);
    const std::string& crashTestInEditor = opt.crashTestInEditor;

    // Per-user preferences, loaded before anything reads them. No GL or project state needed.
    Step step1{[&] {
        EditorSettings::Load();
    }};
    // TARTARUS_EDITOR_TEST_SCALE=1 (with TARTARUS_EDITOR_TEST_SIZE=1044x788) reproduces CI's
    // layout on a high-DPI desktop. Only the tests' scratch prefs are changed.
    Step step2{[&] {
        if (const float sc = Env::Float(Env::Var::EditorTestScale, 0.0f); opt.editorTestsMode && sc > 0.0f)
            EditorSettings::Get().UiScaleOverride = sc;
    }};
    // A benchmark measures native resolution, so its
    // numbers stay comparable from run to run and machine to machine.
    // Glass is the default theme now, but the smoke tests and benchmarks keep the lighter
    // Tartarus chrome unless they ask for Glass, so their timings and checks stay comparable
    // with earlier runs (the smoke_glass scenes switch it on themselves).
    Step step3{[&] {
        if (opt.perfBenchMode) EditorSettings::SetThemeForRun(0);
        else if (opt.smokeTestMode || opt.editorTestsMode) EditorSettings::SetThemeForRun(0);
    }};
    Step step4{[&] {
        if (opt.perfBenchMode) EditorSettings::Get().RenderHeight = 0;
    }};
    // The editor starts with no splash: the console shows the load log until the main window
    // presents its first frame (see Window::Show). Only a built game can opt into one.
    SplashScreen splash;
    Step step5{[&] {
        if (!headless && playerMode && !playerCfg.SplashPath.empty()) {
            // #174 - the game's own splash, staged into the build by BuildPipeline, centred on
            // the primary monitor. Empty SplashPath (the default) keeps the old behaviour of no
            // splash at all, so an existing player.json is unaffected.
            splash.Show(EnginePaths::Resolve(playerCfg.SplashPath), 1.0f);
        }
    }};

    // The smoke test's whole job is catching GL-level regressions, so force debug output on
    // for it regardless of build config / env (audit #356) — otherwise newGlErrors is
    // structurally always 0 in a Release run and the harness only checks "did it draw".
    // Set before the Window exists: it decides whether to request a debug context (#157).
    Step step6{[&] {
        if (opt.smokeTestMode && !opt.perfBenchMode) GLDebug::ForceEnable();
    }};
    // --editor-tests fails a test on any GL debug error, so it needs the debug output too.
    Step step7{[&] {
        if (opt.editorTestsMode) GLDebug::ForceEnable();
    }};
    // Black Glass's see-through window: the editor only (never a player build or a headless or
    // screenshot run, whose frames must stay opaque). TARTARUS_SEE_THROUGH=1 forces it for a
    // screenshot run so its alpha can be checked.
    bool seeThroughWindow = !playerMode && !headless && EditorSettings::Get().EditorThemeId == EditorSettings::kGlassTheme &&
                            EditorSettings::Get().GlassSeeThroughWindow && opt.editorShotDir.empty();
    Step step8{[&] {
        if (Env::IsSet(Env::Var::SeeThrough)) seeThroughWindow = !playerMode && !headless && Env::Flag(Env::Var::SeeThrough);
    }};
    Window window{1280, 720, playerMode ? playerCfg.ProductName : std::string("Tartarus Engine"), seeThroughWindow};
    // #174 - the product's own icon, if the build was given one. The exe carries no icon of
    // its own, so without one Windows shows its default.
    Step step9{[&] {
        if (playerMode && !playerCfg.IconPath.empty())
            window.SetIconFromFile(EnginePaths::Resolve(playerCfg.IconPath));
    }};
    Step step10{[&] {
        if (playerMode && !playerCfg.Fullscreen) window.UseStandardFrame();
    }};
    // GL context + loader are live now. No-op unless a Debug build or TARTARUS_GL_DEBUG=1.
    Step step11{[&] {
        GLDebug::Init();
    }};
    Step step12{[&] {
        Input::Init(window.Handle());
    }};
    Step step13{[&] {
        Input::SetIgnoreDevices(opt.smokeTestMode); // smoke / npc / perf: focus coming and going changes nothing
    }};
    Step step14{[&] {
        // A hidden run never shows, takes the focus or grabs the mouse of whoever is using the desktop.
        if (hiddenRun) window.KeepHidden();
        Input::SetIgnoreMouseMotion(hiddenRun);
        window.SetCursorLocked(true);
    }};
    // Placement (last session's rect, or maximized) is applied once EditorSettings has
    // loaded, below - the window stays hidden until the first frame either way (#143).

    Step step15{[&] {
        AudioEngine::Init();
    }};
    // The session-lifetime audio + PhysX cores (#167) go down last, on every exit path (including exceptions):
    // declared before every local below, so it is destroyed after all of them (NPC ragdolls, the player and the world
    // may still release PhysX / audio objects in their own destructors).
    struct CoreShutdownGuard {
        ~CoreShutdownGuard() { PlayAssetsWarmup::Get().Shutdown(); AudioEngine::Shutdown(); PhysicsWorld::Shutdown(); }
    } coreShutdownGuard;
    Step stepPrefetchRunner{[&] {
        // The first Play's motion database reads on the Play warm-up worker (FirstPersonPresentation::PrefetchPlayAssets).
        SharedMotionDatabase::SetPrefetchRunner(
            [](SharedMotionDatabase::PrefetchJob job) { PlayAssetsWarmup::Get().Enqueue(std::move(job)); },
            [](bool waiting) { waiting ? PlayAssetsWarmup::Get().BeginWait() : PlayAssetsWarmup::Get().EndWait(); });
    }};

    Step step16{[&] {
        ShaderLibrary::Init(EnginePaths::Resolve("assets/shaders"));
        GpuScene::InitSlotStateSupport(); // before any model program compiles: may add _NO_SLOT_STATE
    }};

    // ReadFileRequired (not ReadFile) for the core programs: a missing shader directory
    // (wrong CWD, incomplete install) throws "Required engine shader not found: <path>" at
    // startup instead of letting an empty source reach the driver as a misleading link
    // error (audit #355 / BUG-102).
    // The `debugName` third arg labels the GL program (KHR_debug) and logs its id at link
    // time — see Shader.h (audit GL-102 / #367).
    Shader modelShader{ShaderLibrary::ReadFileRequired("ModelVertex.glsl"),
                       ShaderLibrary::ReadFileRequired("ModelFragment.glsl"), "modelShader"};
    Step step17{[&] {
        modelShader.SetInstancing(true); // per-instance transforms (InstanceBatch.h); its fragment stage never reads uModel
        // G-MB: the full model fragment's SSBO blocks against the GPU's limit (GpuScene::kSlotStateFragmentBlocks).
        const int blocks = GpuScene::FragmentBlocks(modelShader.Program());
        const std::string line = "modelShader: " + std::to_string(blocks) + " fragment SSBO blocks, limit " +
                                 std::to_string(GpuScene::MaxFragmentBlocks()) + ", slot state " +
                                 (GpuScene::SlotStateSupported() ? "on" : "off");
        if (blocks > GpuScene::MaxFragmentBlocks()) Log::Error(line + " (over the limit)");
        else Log::Info(line);
    }};
    Shader outlineModelShader{ShaderLibrary::ReadFileRequired("OutlineModel.vert.glsl"),
                              ShaderLibrary::ReadFileRequired("Outline.frag.glsl"), "outlineModelShader"};
    Shader outlineDilateShader{ShaderLibrary::ReadFileRequired("Fullscreen.vert.glsl"),
                               ShaderLibrary::ReadFileRequired("OutlineDilate.frag.glsl"), "outlineDilateShader"};
    Shader shadowShader{ShaderLibrary::ReadFileRequired("ShadowDepth.vert.glsl"),
                        ShaderLibrary::ReadFileRequired("ShadowDepth.frag.glsl"), "shadowShader"};
    Shader localShadowShader{ShaderLibrary::ReadFileRequired("ShadowDepth.vert.glsl"),
                             ShaderLibrary::ReadFileRequired("ShadowDepthLocal.frag.glsl"), "localShadowShader"}; // spot/point: linear depth
    Shader clusterBuildShader{ShaderLibrary::ReadFileRequired("ClusterBuild.comp.glsl"), "clusterBuildShader"}; // #120: per-view froxel AABBs
    Shader clusterCullShader{ShaderLibrary::ReadFileRequired("ClusterCull.comp.glsl"), "clusterCullShader"};   // #120: point/spot lights -> froxel lists
    Shader clusterDecalCullShader{ShaderLibrary::ReadFileRequired("ClusterDecalCull.comp.glsl"), "clusterDecalCullShader"}; // decals -> froxel lists (docs/DECALS.md)
    unsigned int fsQuadVao = 0;
    Step step18{[&] {
        glGenVertexArrays(1, &fsQuadVao); // attribute-less: positions come from gl_VertexID
    }};
    // Frees the VAO above while the GL context (window) is still alive.
    struct GlObjectGuard {
        unsigned int& vao;
        ~GlObjectGuard() { if (vao) glDeleteVertexArrays(1, &vao); }
    } glObjectGuard{fsQuadVao};
    TintOverlayRenderer tintOverlay;
    Grid grid;
    DebugLineRenderer debugLineRenderer; // #185 PR 2: collider overlay
    DebugLineGather debugLineGather;
    Sky sky;
    SkyAtmosphere skyAtmosphere; // the physical sky (World::SkySource::Atmosphere)
    // --bake-gi: pin every clock a capture can see, so two bakes of one scene match (GIBaker::Options::PinClocks).
    const bool giPinClocks = giBakeMode && !Env::Flag(Env::Var::GiBakeLiveClocks);
    Step stepPinBakeClocks{[&] {
        skyAtmosphere.SetBakeClock(giPinClocks);
        Material::PinWindTime(giPinClocks);
        if (giBakeMode) std::cout << "--bake-gi: clocks " << (giPinClocks ? "pinned" : "live (TARTARUS_GI_BAKE_LIVE_CLOCKS)") << std::endl;
    }};
    IblProbe iblProbe; // #196: sky-baked irradiance / prefiltered specular / BRDF LUT
    // PR13: HDRI state — non-null when an HDRI is loaded, path tracks the loaded file
    std::shared_ptr<Cubemap> hdriCube;
    std::string               hdriCubePath;
    bool                      hdriNeedsBake = false; // #200 — set when hdriCube is (re)loaded
    // The loaded .hdr written on disk (re-exported, painted over) reloads in place: clearing the
    // path makes the next HDRI frame load it again and rebake the IBL. Rescan may have changed it too.
    struct HdriHook {
        int id = 0;
        explicit HdriHook(std::string& path) {
            id = AssetChangeHooks::Register("hdri", [&path](const AssetChangeHooks::Event& e) {
                if (path.empty() || e.Type == AssetChangeHooks::Event::Kind::Removed) return false;
                const bool rescan = e.Type == AssetChangeHooks::Event::Kind::Rescan;
                const std::string loaded = std::filesystem::path(path).is_absolute() ? path : ProjectPaths::Resolve(path);
                if (!rescan && !AssetDatabase::SamePath(e.Path, loaded) && !AssetDatabase::SamePath(e.Path, path)) return false;
                path.clear();
                return true;
            });
        }
        ~HdriHook() { AssetChangeHooks::Unregister(id); }
        HdriHook(const HdriHook&) = delete;
        HdriHook& operator=(const HdriHook&) = delete;
    } hdriHook{hdriCubePath};
    bool                      prevWasHdri = false;
    bool                      prevWasAtmosphere = false;
    // PR14: reflection probe array — rebuilt from scene each frame, bound per scene draw
    ReflectionProbeArray probeArray;
    // Room captures for the probes with Capture Scene on: rendered + prefiltered a face per frame, never per frame.
    ReflectionProbeCapture probeCapture;
    // Baked GI (GI Volumes): the atlas + UBO of every baked volume, the layer weights from the circuits' state.
    GIVolumes giVolumes;
    // --bake-gi: made once the scene has settled (the sky's IBL baked, the probes captured), stepped every frame.
    std::unique_ptr<GIBaker> giBaker;
    int giBakeWait = 0, giBakeExit = 0;
    int giBakeSettled = 0;          // pinned bakes: consecutive frames with no async load in flight before the start
    int giBakeLateLoadFrames = 0;   // pinned bakes: frames during the bake with a load still in flight (not repeatable)
    bool giBakeDone = false;
    // PR15: SSAO — depth pre-pass FBO + compute + blur shaders (all scene-view only)
    Ssao ssao;
    // #158: every vertex+fragment program above and below re-compiles itself when one of its
    // source files (or an #include) changes on disk - editor only, see the main loop. The
    // guard drops the raw pointers before these locals are destroyed (it is declared after the last shader
    // it covers, so it is destroyed first).
    Shader ssaoComputeShader{ShaderLibrary::ReadFile("Fullscreen.vert.glsl"),
                             ShaderLibrary::ReadFile("Ssao.frag.glsl")};
    Shader ssaoBlurShader{ShaderLibrary::ReadFile("Fullscreen.vert.glsl"),
                          ShaderLibrary::ReadFile("SsaoBlur.frag.glsl")};
    // PR16: Bloom — soft-knee threshold + 5-level downsample/upsample mip pyramid.
    // Separate Scene/Game instances: both viewports can render in the same frame (Scene tab
    // + docked Game tab both visible) at different resolutions, so sharing one would thrash
    // Resize() every frame. The three shaders are stateless GLSL programs, safely shared.
    Bloom bloom;
    Bloom gameBloom;
    Shader bloomThreshShader{ShaderLibrary::ReadFile("Fullscreen.vert.glsl"),
                             ShaderLibrary::ReadFile("BloomThreshold.frag.glsl")};
    Shader bloomDownsampleShader{ShaderLibrary::ReadFile("Fullscreen.vert.glsl"),
                                 ShaderLibrary::ReadFile("BloomDownsample.frag.glsl")};
    Shader bloomUpsampleShader{ShaderLibrary::ReadFile("Fullscreen.vert.glsl"),
                               ShaderLibrary::ReadFile("BloomUpsample.frag.glsl")};
    struct ShaderHotReloadGuard { ~ShaderHotReloadGuard() { ShaderLibrary::ClearHotReload(); } } shaderHotReloadGuard;
    Step step19{[&] {
        ShaderLibrary::RegisterForHotReload(modelShader, "ModelVertex.glsl", "ModelFragment.glsl");
    }};
    Step step20{[&] {
        ShaderLibrary::RegisterForHotReload(outlineModelShader, "OutlineModel.vert.glsl", "Outline.frag.glsl");
    }};
    Step step21{[&] {
        ShaderLibrary::RegisterForHotReload(outlineDilateShader, "Fullscreen.vert.glsl", "OutlineDilate.frag.glsl");
    }};
    Step step22{[&] {
        ShaderLibrary::RegisterForHotReload(shadowShader, "ShadowDepth.vert.glsl", "ShadowDepth.frag.glsl");
    }};
    Step step23{[&] {
        ShaderLibrary::RegisterForHotReload(localShadowShader, "ShadowDepth.vert.glsl", "ShadowDepthLocal.frag.glsl");
    }};
    Step step24{[&] {
        ShaderLibrary::RegisterForHotReload(ssaoComputeShader, "Fullscreen.vert.glsl", "Ssao.frag.glsl");
    }};
    Step step25{[&] {
        ShaderLibrary::RegisterForHotReload(ssaoBlurShader, "Fullscreen.vert.glsl", "SsaoBlur.frag.glsl");
    }};
    Step step26{[&] {
        ShaderLibrary::RegisterForHotReload(bloomThreshShader, "Fullscreen.vert.glsl", "BloomThreshold.frag.glsl");
    }};
    Step step27{[&] {
        ShaderLibrary::RegisterForHotReload(bloomDownsampleShader, "Fullscreen.vert.glsl", "BloomDownsample.frag.glsl");
    }};
    Step step28{[&] {
        ShaderLibrary::RegisterForHotReload(bloomUpsampleShader, "Fullscreen.vert.glsl", "BloomUpsample.frag.glsl");
    }};
    // Same reasoning as gameBloom above — SSAO needs its own depth pre-pass FBO per viewport.
    Ssao gameSsao;

    // Declaration order is load-bearing for shutdown: the game and editor modules are
    // hot-reload DLLs, and EnTT lazily instantiates a component's registry storage in
    // whichever translation unit first calls registry.view<T>() / storage<T>(). During Play
    // the game module's systems (TransformControllerSystem) and the editor
    // module's Stats panel do exactly that from inside their DLLs, so those storages' vtables
    // / destructor thunks live in DLL code. If ~World (the registry teardown) ran after the
    // modules' dtors FreeLibrary'd those DLLs, it would call into unmapped memory -> access
    // violation on exit (only after Play, which is when the storages get created). Declaring
    // the modules first makes ~World run before ~HotReload*Module.
    HotReloadGameModule gameModule;
    HotReloadEditorModule editorModule;
    World world;

    // Belt-and-suspenders for the same crash (#389): force *this* (exe) translation unit to
    // own the registry storage for every component the hot-reload DLLs later touch via
    // view<>/all_of<>, so a basic_storage<T> is never first-instantiated inside
    // TartarusGame.dll / TartarusEditor.dll — whose code is FreeLibrary'd on shutdown while
    // the registry still holds that storage. The declaration order above is the primary
    // guard; this makes a future reorder non-fatal. Keep in sync with the component types
    // named in TransformControllerSystem / the editor Stats panel.
    Step step29{[&] {
        (void)world.Registry.storage<TransformComponent>();
    }};
    Step step30{[&] {
        (void)world.Registry.storage<RenderableComponent>();
    }};
    Step step31{[&] {
        (void)world.Registry.storage<ColliderComponent>();
    }};
    Step step32{[&] {
        (void)world.Registry.storage<LightComponent>();
    }};
    Step step33{[&] {
        (void)world.Registry.storage<InactiveTag>();
    }};
    Step step34{[&] {
        (void)world.Registry.storage<TransformControllerComponent>();
    }};
    Step step35{[&] {
        (void)world.Registry.storage<AnimatorComponent>();
    }};

    Step step36{[&] {
        {
            std::error_code ec;
            std::filesystem::path executable = std::filesystem::absolute(argv0, ec);
            if (ec) executable = std::filesystem::current_path(ec) / "TartarusEngine.exe";
            // Filenames come from the build system (TARTARUS_GAME_MODULE_FILENAME /
            // TARTARUS_EDITOR_MODULE_FILENAME, see CMakeLists.txt) rather than being hardcoded
            // here, so they follow whatever the linker produced for the active config.
            gameModule.Initialize(executable.parent_path() / TARTARUS_GAME_MODULE_FILENAME, LiveReload::Enabled());
            // The window handle is what native dialogs the module opens (the Console's "Save...")
            // are parented to.
            editorModule.Initialize(executable.parent_path() / TARTARUS_EDITOR_MODULE_FILENAME, window.Handle());
        }
    }};
    Player player;
    FirstPersonPresentation firstPersonPresentation;
    std::unique_ptr<WeaponLab> weaponLab;
    Step step37{[&] {
        if (opt.weaponLabMode) weaponLab = std::make_unique<WeaponLab>();
    }};
    std::unique_ptr<NpcTest> npcTest;
    Step step38{[&] {
        if (opt.npcTestMode) npcTest = std::make_unique<NpcTest>(opt.npcTestScenario);
        // --npc-test and the --perf-bench --smoke-shots picture: the same recoil and shake patterns every run.
        if (opt.npcTestMode || (opt.perfBenchMode && !opt.smokeShotsDir.empty())) FirstPersonPresentation::FixRandomSeed(1);
    }};
    NpcTest::BloodView npcTestBlood; // what the blood scenario reads of the blood each frame
    Step step39{[&] {
        if (npcTest) npcTest->BloodStats = &npcTestBlood;
    }};
    FirstPersonBody firstPersonBody; // #405 - true first person: the player's own body
    GravityGun gravityGun;
    Flashlight flashlight;
    TrajectoryRibbon throwArc;  // red predicted path while the gravity gun charges a throw
    WeaponFxRenderer weaponFx;  // the weapon's laser beam / spot and the bullet holes
    BulletHoleList bulletHoles; // where this Play's rounds struck
    NpcDirector npcDirector;    // the training dummies, in scenes with Dummy Spawns
    CombatFx combatFx;          // its (and the player's) gunfire, flashes, tracers and hits
    BloodFx bloodFx;            // the volumetric blood out of every body a round goes into
    SprayCanSystem sprayCans;   // graffiti sprayed on in Play, by the player (F6) or an NPC (docs/GRAFFITI_DESIGNER.md)
    FxSprites fxSprites;        // the Knife flipbook particles: blood mist, impact dust and debris, muzzle smoke
    ImpactFx impactFx;          // rounds into the world: per-surface holes and bursts
    BloodLab bloodLab;          // F7 -> Blood Lab: fire any blood / impact effect at the crosshair, tune it live
    // Play's combat hooked together: blood, impacts, foley and the Blood Lab (App/CombatWiring.h). Declared after
    // everything it hooks, so its destructor drops the footstep listener before they go.
    CombatWiring combatWiring;
    Step step40{[&] {
        {
            CombatWiringInputs cw;
            cw.world = &world;
            cw.player = &player;
            cw.firstPersonPresentation = &firstPersonPresentation;
            cw.npcDirector = &npcDirector;
            cw.combatFx = &combatFx;
            cw.bloodFx = &bloodFx;
            cw.impactFx = &impactFx;
            cw.fxSprites = &fxSprites;
            cw.bulletHoles = &bulletHoles;
            cw.sprayCans = &sprayCans;
            cw.bloodLab = &bloodLab;
            cw.npcTest = npcTest.get();
            combatWiring.Wire(cw);
        }
    }};
    PlayerVitals playerVitals;  // the player's health in Play
    CombatHud combatHud;        // the AI debug overlay and the F-row's world lines
    DevPanel devPanel;          // dev tools in Play (no default keys)
    DevSpawner devSpawner;      // F9-F12: dummies and items at the crosshair
    PlayerLook playerLook;      // F7 / F8: the player's look and clothes, kept between Plays
    PlayState play; // Play's state bits (App/PlaySession.h); the locals named after them alias its fields
    ShellCasings shellCasings;  // the spent cases on the ground
    PlayFrame playFrame;        // Play's per-frame simulation step (App/PlayFrame.h)
    // The predicted flight in linear HDR red (a touch of bloom): the arc to the first contact
    // bright, each bounce after it fainter, a ring at every contact the size of the body.
    void drawThrowArc(const glm::mat4& v, const glm::mat4& p, const glm::vec3& eye) {
        const ThrowPrediction& pr = gravityGun.Prediction();
        for (size_t i = 0; i < pr.Legs.size(); ++i)
            throwArc.AddPath(pr.Legs[i], glm::vec4(1.6f, 0.08f, 0.05f, i == 0 ? 0.9f : 0.55f), i == 0 ? 4 : 0);
        const float ring = std::max(pr.BodyRadius, 0.12f);
        for (size_t i = 0; i < pr.ContactPoints.size(); ++i)
            throwArc.AddRing(pr.ContactPoints[i], pr.ContactNormals[i], ring,
                             glm::vec4(1.6f, 0.08f, 0.05f, i == 0 ? 0.9f : 0.55f));
        throwArc.Draw(v, p, eye);
    }
    bool& playUsesPlayer = play.UsesPlayer;
    bool& playGravityGun = play.GravityGun;
    // With a weapon (Animation Set) on the controller, the gravity gun is the unarmed slot:
    // live only while the weapon is holstered (2 / scroll / Holster), off while it's in hand.
    bool gravityGunLive() {
        return playGravityGun && !(firstPersonPresentation.IsActive() && firstPersonPresentation.IsEquipped());
    }
    // F6 Nav: the dummies' navmesh edges (green), 7 floats a vertex. Built once per navmesh, not every frame: the edges are static.
    void navDebugLines(std::vector<float>& out) {
        auto line = [](std::vector<float>& o, const glm::vec3& a, const glm::vec3& b, const glm::vec4& c) {
            const float v[14] = {a.x, a.y, a.z, c.r, c.g, c.b, c.a, b.x, b.y, b.z, c.r, c.g, c.b, c.a};
            o.insert(o.end(), v, v + 14);
        };
        static std::vector<float> meshLines;
        static int meshPolys = -1;
        const NavMesh& nav = npcDirector.Nav();
        if (nav.PolyCount() != meshPolys) {
            meshPolys = nav.PolyCount();
            meshLines.clear();
            std::vector<NavMesh::Edge> edges;
            nav.BoundaryEdges(edges);
            const glm::vec3 lift(0.0f, 0.05f, 0.0f);
            for (const NavMesh::Edge& e : edges) line(meshLines, e.A + lift, e.B + lift, glm::vec4(0.35f, 1.0f, 0.45f, 0.85f));
        }
        out.insert(out.end(), meshLines.begin(), meshLines.end());
    }
    // The debug overlay (the AI overlay, the F-row's world lines) for one view.
    void drawCombatHud(unsigned fbo, int w, int h, const glm::mat4& v, const glm::mat4& p) {
        if(!playUsesPlayer)return;
        CombatHudInput in;
        in.Fbo = fbo;
        in.Width = w;
        in.Height = h;
        in.ViewProj = p * v;
        in.CamPos = player.Cam.Position;
        in.AiOverlay = FKeyRow::CurrentOverlay() == FKeyRow::OverlayAi; // (F6)
        // F6 Nav / Hitboxes: world lines the HUD projects like the AI overlay's.
        static std::vector<float> fRowLines;
        fRowLines.clear();
        if (FKeyRow::CurrentOverlay() == FKeyRow::OverlayNav) navDebugLines(fRowLines);
        else if (FKeyRow::CurrentOverlay() == FKeyRow::OverlayHitboxes) PhysicsWorld::HitboxDebugLines(fRowLines);
        if (npcTest) npcTest->DebugLines(fRowLines); // --npc-test mmview: the generated root
        in.Lines = fRowLines.empty() ? nullptr : &fRowLines;
        combatHud.Draw(in, npcDirector);
    }
    // The weapon's world effects for one view, drawn inside the scene pass (after the world,
    // before the arms and gun, so they cover the beam where it leaves the muzzle): the laser
    // (this Play's bullet holes are clustered decals, BulletHoleList::Submit). Empty (nothing drawn) outside first-person Play.
    std::function<void()> weaponOverlay(bool on, bool ownerView, const glm::mat4& v, const glm::mat4& p, const glm::vec3& eye, int h) {
        if (!on) return {};
        return [&, ownerView, v, p, eye, h] {
            FirstPersonPresentation::Laser laser;
            // The player's own view: from the view model's barrel as seen. Any other view (the third-person camera):
            // from the world gun the body holds.
            if (firstPersonPresentation.IsActive() &&
                (ownerView ? firstPersonPresentation.LaserBeam(laser) : firstPersonPresentation.WorldLaserBeam(laser))) {
                // Already from the barrel as seen (FirstPersonPresentation aims from the view
                // model's on-screen barrel), so the beam is a straight line.
                weaponFx.AddBeam(laser.From, laser.To, laser.BeamColor, 1.0f);
                if (laser.Hit) weaponFx.AddSpot(laser.To, laser.Normal, laser.SpotColor);
            }
            weaponFx.Draw(v, p, eye, h, (float)glfwGetTime());
        };
    }
    entt::entity& playCameraEntity = play.CameraEntity;
    Camera playSceneCam;
    // Default spawn/editor-camera start: south of the Sandbox's Character Plaza, looking north
    // over it with the physics playground (east) and movement course (west) in view either side.
    Step step41{[&] {
        player.Cam.Position = glm::vec3(0.0f, 3.0f, 13.0f);
    }};
    Step step42{[&] {
        player.Cam.Yaw = -90.0f;  // faces -Z, toward the plaza
    }};
    Step step43{[&] {
        player.Cam.Pitch = -8.0f;
    }};

    // Resolved under the project folder (see Core/Paths.h) rather than the working
    // directory, so the scene being edited lives alongside the source instead of inside
    // build/, where it was gitignored and a clean rebuild would delete it. Prefer the scene
    // that was open when the editor last closed, if it still exists (#95). (EditorSettings
    // itself was loaded before the splash.)
    Step step44{[&] {
        {
            // #143: reopen where the user left the window. Falls back to maximized (not true
            // fullscreen, no monitor video-mode switch; F11 still enters fullscreen) on first
            // run, for headless runs, or when the saved rect is off every connected monitor.
            const EditorSettings& es = EditorSettings::Get();
            Window::Placement placement;
            placement.Valid = es.WindowPlacementValid && !headless;
            if (playerMode) {
                // #174 - the build's windowed size.
                glfwSetWindowSize(window.Handle(), playerCfg.Width, playerCfg.Height); // centred once shown
            }
            placement.X = es.WindowX;
            placement.Y = es.WindowY;
            placement.Width = es.WindowWidth;
            placement.Height = es.WindowHeight;
            placement.Maximized = es.WindowMaximized;
            if (!playerMode && !window.ApplyPlacement(placement)) window.Maximize();
            if (opt.perfBenchMode && opt.perfResW > 0) {
                window.Restore();
                glfwSetWindowSize(window.Handle(), opt.perfResW, opt.perfResH);
            } else if (!opt.editorShotDir.empty() || opt.editorTestsMode) {
                // TARTARUS_EDITOR_TEST_SIZE=WxH sizes the test window alone (e.g. 1044x788, CI's runner).
                int testW = opt.perfResW > 0 ? opt.perfResW : 1920, testH = opt.perfResW > 0 ? opt.perfResH : 1080;
                if (const std::string size = Env::Str(Env::Var::EditorTestSize); !size.empty()) {
                    int w = 0, h = 0;
                    if (sscanf_s(size.c_str(), "%dx%d", &w, &h) == 2 && w > 0 && h > 0) { testW = w; testH = h; }
                }
                window.Restore();
                glfwSetWindowSize(window.Handle(), testW, testH);
                // GLFW adds the OS frame to reach that client size, but the custom frame makes the
                // whole window client (Window.cpp, WM_NCCALCSIZE), so the editor came out a frame
                // larger - by more on a high-DPI desktop (1066x844 for 1044x788 at 150%), which
                // left the Inspector wider than CI's. Take the difference back off.
                int gotW = 0, gotH = 0;
                glfwGetFramebufferSize(window.Handle(), &gotW, &gotH);
                if (gotW > 0 && gotH > 0 && (gotW != testW || gotH != testH))
                    glfwSetWindowSize(window.Handle(), std::max(1, 2 * testW - gotW), std::max(1, 2 * testH - gotH));
            }
            // --editor-tests: hidden, so the desktop's real mouse and keyboard never reach it.
            // TARTARUS_SHOW=1 (or TARTARUS_EDITOR_TEST_SHOW=1) keeps it shown (CI, where nobody is at the
            // desktop): the harness drops OS input either way, and a shown window's back buffer is always
            // defined for its screenshots.
            if (opt.editorTestsMode && hiddenRun) glfwHideWindow(window.Handle());
        }
    }};
    Step step45{[&] {
        LayerRegistry::Load(); // LayerComponent slot names (#236 A1)
    }};
    Step step46{[&] {
        ProjectSettings::Load(); // physics + tags (#236 A4); project/settings.json
    }};
    // (#333 PR 1) .meta sidecars for existing assets: scanned in the background since start-up
    // (#132, BeginScanProject above); the scene load below waits for it on its first lookup.
    // #133 — drop cached thumbnails of deleted assets. On a worker: it waits for the asset scan above and asks the
    // AssetDatabase which GUIDs are live. The future joins when the session ends.
    std::future<void> thumbnailPrune = std::async(std::launch::async, ThumbnailCache::PruneOrphans);
    const std::string startup = ProjectSettings::Build().Scenes.empty()?ProjectSettings::StartupScene():ProjectSettings::Build().Scenes.front();
    std::string scenePath=startup.empty()?std::string{}:ProjectPaths::Resolve(startup);
    // Rebuild & Restart: the scene that was open, which LastScenePath may not be (a scene outside the project, prefs
    // not flushed, another instance's prefs); the editor is told the same before Init, so ApplyRestartState matches.
    std::optional<std::string> restartScene;
    Step step47{[&] {
        {
            const std::string& last = EditorSettings::Get().LastScenePath;
            std::error_code sceneEc;
            if (!opt.editorShotIDE && !last.empty() && !std::filesystem::path(ProjectPaths::Relativize(last)).is_absolute() && std::filesystem::exists(last, sceneEc) && !sceneEc)
                scenePath = last;
            if (!opt.restoreStateFile.empty() && !headless && !playerMode) {
                restartScene = RestartState::StartupScene(std::filesystem::u8path(opt.restoreStateFile), RestartState::NowUnix());
                if (restartScene) scenePath = *restartScene;
            }
            if (playerMode && !playerCfg.Scenes.empty()) scenePath = ProjectPaths::Resolve(playerCfg.Scenes.front());
            if (opt.weaponLabMode) scenePath = EnginePaths::Resolve("tests/scenes/WeaponLab.json");
            if (giBakeMode) {
                std::error_code bakeEc;
                scenePath = std::filesystem::exists(opt.bakeGiScene, bakeEc) ? std::filesystem::absolute(opt.bakeGiScene, bakeEc).string()
                                                                             : ProjectPaths::Resolve(opt.bakeGiScene);
            }
        }
    }};
    AssetLibrary assets;
    Step step48{[&] {
        if (npcTest) // --npc-test revolver: the cases on the ground
            npcTest->CasingState = [&](int& count, int& sleeping) { count = shellCasings.Count(); sleeping = shellCasings.SleepingCount(); };
    }};
    Step step49{[&] {
        if (npcTest) // ... the muzzle light and the tracers
            npcTest->MuzzleState = [&](float& lit, glm::vec3& at, int& tracers) { lit = combatFx.LitFlash(&at); tracers = combatFx.TracersLive(world); };
    }};
    Step step50{[&] {
        if (npcTest) { // --npc-test decals: the spray can's state, the game state saved and read back
            npcTest->SprayState = [&](NpcTest::SprayView& v, bool roundTrip) {
                const SprayCanSystem::Report r = sprayCans.Inspect(world, roundTrip ? &assets : nullptr);
                v.Pieces = r.Pieces; v.MinProgress = r.MinProgress; v.MaxProgress = r.MaxProgress; v.Resident = r.Resident;
                v.Saved = r.Saved; v.SavedElapsed = r.SavedElapsed;
                v.Sounds = sprayCans.SoundsPlayed(); v.Hissing = sprayCans.Hissing();
                v.RuntimeDecals = DecalSystem::Current() ? DecalSystem::Current()->RuntimeCount() : 0;
            };
        }
    }};

    // The smoke harness (and --npc-test / --perf-bench, built on it) loads its own
    // scenes in the loop below, so the startup scene would be loaded only to be thrown away - for
    // the Sandbox, 666 objects and every model it uses, before the first test scene.
    const bool loadStartupScene = !opt.smokeTestMode && !opt.editorTestsMode;
    // persistMigration is false for every headless mode: the harness must never rewrite a scene
    // just from opening it for a read-only check (audit #77). Ordinary interactive startup keeps
    // the existing "upgrade once" behavior.
    bool sceneLoaded = loadStartupScene && !scenePath.empty() &&
                       SceneSerializer::Load(world, assets, scenePath, /*persistMigration=*/!headless && !playerMode && !giBakeMode);
    Step step51{[&] {
        if (sceneLoaded) {
            std::cout << "Loaded scene from " << scenePath << std::endl;
            // As the editor's scene open: Play's guns and clips load while the first frames run.
            if (!headless && !giBakeMode) FirstPersonPresentation::PrefetchPlayAssets(world, assets);
        }
    }};

    // #226: TextureCache never evicted anything on its own, so a texture deleted from the
    // project (or reimported under different settings) left its old decoded-pixel entry on
    // disk forever — 229MB across 26 entries observed on a real dev machine. Sweep now, after
    // the scene above has loaded its textures and their customized import settings, so the
    // sweep knows the *current* settings for anything actually customized. An entry for a
    // texture this scene didn't touch is left alone rather than judged by stale information.
    Step step52{[&] {
        {
            const auto& textureSettings = assets.TextureSettingsMap();
            TextureCache::Prune([&textureSettings](const std::string& sourcePath) -> std::optional<uint64_t> {
                auto it = textureSettings.find(sourcePath);
                if (it == textureSettings.end()) return std::nullopt;
                return TextureCache::HashSettings(it->second);
            });
        }
        // The cooked model cache: entries unused for a month, crash leftovers, the size cap (Library/Models).
        ModelCache::Prune();
        ProgramBinaryCache::Prune(); // the linked-program cache (Library/ShaderCache): same rules
        const ModelCache::Stats models = ModelCache::GetStats();
        if (models.Hits + models.Cooked > 0)
            Log::Info("Model cache: " + std::to_string(models.Hits) + " models read (" + std::to_string((int)models.HitMs) +
                      " ms), " + std::to_string(models.Cooked) + " imported and cooked (" + std::to_string((int)models.CookMs) + " ms).");
    }};

    EditorLayer editor;
    // --npc-test captures the Scene view (the body) beside the Game view (the first-person view).
    Step step53{[&] {
        if (opt.npcTestMode || opt.weaponLabMode) editor.RequestSceneGameSplit();
    }};
    Step step54{[&] {
        if (restartScene) editor.SetStartupScene(*restartScene);
        editor.Init(window.Handle());
        UsePrivateClipboardForInstance(); // parallel named harness runs don't share the system clipboard
    }};
    Step step55{[&] {
        editor.SetHeadless(headless);
    }};
    Step step56{[&] {
        editor.SetWindowSeeThrough(window.SeeThrough());
    }};
    Step step57{[&] {
        s_CrashEditor = &editor;
    }};
    Step step58{[&] {
        s_CrashWorld = &world;
    }};
    Step step59{[&] {
        s_CrashAssets = &assets;
    }};
    Step step60{[&] {
        if (!headless) {
            CrashHandler::SetEmergencySave([]() -> bool {
                return s_CrashEditor && s_CrashEditor->CrashRecoverySave(*s_CrashWorld, *s_CrashAssets);
            });
        }
    }};
    struct EmergencySaveGuard {
        ~EmergencySaveGuard() { CrashHandler::SetEmergencySave(nullptr); s_CrashEditor = nullptr; }
    } emergencySaveGuard;
    Step step61{[&] {
        {
            std::error_code existsEc;
            if (loadStartupScene && !sceneLoaded && std::filesystem::exists(scenePath, existsEc))
                editor.OnStartupSceneLoadFailed(scenePath); // #84
        }
    }};
    // Headless runs (--smoke-test / --perf-bench) must not write imgui.ini either
    // — same "read-only unless explicitly told otherwise" contract as the scene-file fix
    // above (audit #77). ImGui's own periodic autosave (every io.IniSavingRate seconds,
    // default 5) would otherwise still fire mid-run since a multi-scene --smoke-test easily
    // runs past that. Null IniFilename disables load AND save; layout is never meant to
    // persist for a one-shot headless process anyway.
    Step step62{[&] {
        if (headless) {
            // Load whatever layout is already on disk (same as a normal launch would) before
            // cutting off future saves — building --smoke-test's default DockBuilder layout
            // from scratch instead turned out to change which viewport ends up sized/visible
            // for the Scene panel, which silently changed what the harness's own DrawCalls
            // stat was actually measuring after the first couple of scenes. Loading once avoids
            // that; nulling IniFilename afterward still blocks every autosave for the rest of
            // this headless run (audit #77's "read-only unless told otherwise" contract).
            ImGuiIO& io = ImGui::GetIO();
            if (io.IniFilename) ImGui::LoadIniSettingsFromDisk(io.IniFilename);
            io.IniFilename = nullptr;
        }
    }};
    Step step63{[&] {
        AudioEngine::SetMuted(EditorSettings::Get().AudioMuted); // #236 R2 — restore the View ▸ Mute Audio choice
    }};
    Step step64{[&] {
        { // #171 - project mixer volumes
            const ProjectSettings::AudioSettings& au = ProjectSettings::Audio();
            AudioEngine::SetMasterVolume(au.MasterVolume);
            for (int b = 0; b < AudioEngine::kBusCount; ++b) AudioEngine::SetBusVolume((AudioEngine::Bus)b, au.BusVolume[b]);
        }
    }};
    // The editor's UI sounds: the built-in set next to the exe, event by event replaced by the Drive's premium set when it
    // has been fetched into the project. Not in a built game or a headless run.
    Step step65{[&] {
        if (!playerMode && !headless) {
            EditorSound::Init(EnginePaths::Resolve("assets/editor_sounds"), ProjectPaths::Resolve("assets/Audio/EditorUI"));
            EditorSound::Apply(EditorSound::FromEditorSettings());
            EditorSoundEvents::PlaySlot() = [](int event, float x) {
                if (event >= 0 && event < EditorSoundEvents::kEventCount) EditorSound::Play((EditorSound::Event)event, x);
            };
            AppAudioMuter::RecoverStale(); // a crash while muting left an app muted: give it its sound back
        }
    }};

    // One-shot rig dump: OS, CPU, RAM, GPU, driver, display, build. Collected into a block
    // for Preferences > About — no longer spammed line-by-line to the Console (it lives in
    // About now).
    const std::vector<std::string> sysReport = BuildSystemReport(window.Handle());
    Step step66{[&] {
        {
            std::size_t objs = 0;
            world.Registry.view<TransformComponent>().each([&](auto...) { ++objs; });
            if (sceneLoaded)
                Log::Info("Scene loaded from " + ProjectPaths::Relativize(scenePath) + " - " +
                          std::to_string(objs) + (objs == 1 ? " object." : " objects."));
            else
                Log::Info("No scene file - started empty.");
        }
    }};
    Step step67{[&] {
        editor.SetSystemReport(sysReport); // shown in Preferences > About
    }};
    // Rebuild & Restart: the unsaved edits and selection the old editor handed over; Play starts on the first frame.
    bool playAfterRestart = false;
    RestartState::CheckReport restoreCheck; // --restore-check: what came back, written once Play has had time to start
    Step step67b{[&] {
        if (!opt.restoreStateFile.empty() && !headless && !playerMode)
            playAfterRestart = editor.ApplyRestartState(world, assets, std::filesystem::u8path(opt.restoreStateFile));
        if (!opt.restoreCheckReport.empty()) {
            restoreCheck.ScenePath = editor.CurrentScenePath();
            restoreCheck.SceneLoaded = sceneLoaded;
            for (const RestartState::EntityRef& r : RestartState::RefsFor(world, editor.GetSelectedItems()))
                restoreCheck.Selection.push_back(r.Name);
        }
    }};

    GameViewPanel gameView;
    Step step68{[&] {
        gameView.LoadSettings();
    }};
    Step step69{[&] {
        editor.SetGameViewPanel(&gameView); // the unified viewport draws it in Game mode
    }};
    // --perf-bench: the Game view renders at the benchmarked size, not whatever the saved preset
    // is (a saved "1920x1080 FHD" rendered every --perf-res at 1080p): --perf-res exactly, else
    // the whole window.
    Step step70{[&] {
        if (opt.perfBenchMode) {
            ResolutionPreset bench = ResolutionManager::BuiltInPresets()[0]; // Free Aspect
            if (opt.perfResW > 0 && opt.perfResH > 0)
                bench = {"Perf Bench", AspectRatioMode::FixedResolution, opt.perfResW, opt.perfResH, (float)opt.perfResW / (float)opt.perfResH};
            gameView.UsePresetThisSession(bench);
        }
    }};
    // The editor's own "Scene" tab renders into this rather than straight into the
    // backbuffer — see the "Scene tab offscreen pass" comment below for why.
    Framebuffer sceneFramebuffer;   // LDR: tonemap output the Scene tab shows via ImGui::Image
    SelectionOutline selectionOutline; // the Scene view's selection outline and its mask targets (Renderer/SelectionOutline)

    // The lighting overhaul renders the scene + editor overlays into these linear RGBA16F
    // MSAA targets, then a shared Tonemapper pass resolves + maps them into the LDR
    // framebuffers above (and into FBO 0 for free-aspect maximized play).
    HdrTarget sceneHdr;
    HdrTarget gameHdr;
    // TAA history per view (World::AntiAliasingMode::Taa): the Scene tab, and the game camera (docked Game view
    // and maximized play share it, as they share gameHdr; a camera cut resets it).
    TemporalAA sceneTaa;
    TemporalAA gameTaa;
    OpaqueColorCopy sceneOpaqueColor;  // PR12: opaque color capture for scene-view refraction
    OpaqueColorCopy gameOpaqueColor;   // PR12: opaque color capture for game-view refraction
    Tonemapper tonemapper;
    // Render resolution (EditorSettings::RenderHeight): the game paths tonemap into gameLdr at
    // the internal size and the upscaler scales it to the display.
    Upscaler upscaler;
    Framebuffer gameLdr;
    LightBuffer lightBuffer; // scene lights -> std430 SSBO the model shader reads at binding 0
    ClusterGrid clusterGrid; // #120: froxel light lists, rebuilt per rendered view each frame
    DecalSystem decalSystem; // clustered decals: gathered per view, binned by clusterGrid (docs/DECALS.md)
    CascadedShadowMap shadowMap; // directional-sun CSM; depth array sampled by the model shader
    SpotShadowMap spotShadowMap; // perspective depth per shadow-casting spot light (#119)
    PointShadowMap pointShadowMap; // depth cube per shadow-casting point light (#119)
    LightGather lightGather; // the frame's light SSBO + shadow slots (Renderer/LightGather)
    ShadowFrame shadowFrame; // the sun cascades and the cached spot/point maps (Renderer/ShadowFrame)
    SceneRenderer sceneRenderer;  // audit #359 pass 2 — the scene-draw pass, formerly a lambda here
    ViewPipeline viewPipeline;    // the Scene and Game view render paths (Renderer/ViewPipeline)

    Camera editorCamera;
    EditorCamera editorCam; // its fly/orbit input (App/EditorCamera.h)
    // What Play's state bits mean: PlayState (App/PlaySession.h).
    bool& editorUIVisible = play.EditorUIVisible;
    bool& playing = play.Playing;
    double lastFrameWorkMs = 0.0; // the last frame's work before SwapBuffers (the asset pump's headroom)
    bool& paused = play.Paused;
    bool& playMaximized = play.Maximized;
    bool& gameInputEngaged = play.GameInputEngaged;
    Step step71{[&] {
        editorCamera.Position = player.Cam.Position;
    }};
    Step step72{[&] {
        editorCamera.Yaw = player.Cam.Yaw;
    }};
    Step step73{[&] {
        editorCamera.Pitch = player.Cam.Pitch;
    }};
    // A scene with a First Person Body opens looking at it from the front, a couple of metres off,
    // so its outfit is in view from the start. The interactive editor only: the smoke test goes on to
    // load its own scenes through this camera, and aimed at the startup scene's player it saw nothing.
    Step step74{[&] {
        editorCamera.Fov = EditorSettings::Get().SceneCameraFov; // #236 R2 — persisted editor camera
    }};
    Step step75{[&] {
        editorCamera.NearPlane = EditorSettings::Get().SceneCameraNear;
    }};
    Step step76{[&] {
        editorCamera.FarPlane = EditorSettings::Get().SceneCameraFar;
    }};
    // Where this scene was left, else framed on its Player Spawn / body / bounds - never the Sandbox
    // pose above. Test and screenshot runs skip the saved pose so they stay deterministic.
    const bool sceneCameraTestRun = opt.smokeTestMode || opt.editorTestsMode || opt.npcTestMode ||
        opt.weaponLabMode || opt.perfBenchMode || !opt.editorShotDir.empty() ||
        !opt.smokeShotsDir.empty();
    Step step77{[&] {
        editor.SetDeterministicSceneCamera(sceneCameraTestRun);
    }};
    Step step78{[&] {
        if (!headless) editor.PlaceSceneCamera(world, editorCamera, editor.CurrentScenePath());
    }};
    // Deliberately NOT calling editor.FrameSceneBounds() here (audit #87's original fix for
    // "staring at empty space") - for this scene it re-frames to an exterior overview of the
    // whole building, outside every room's floor. Since Play copies its spawn straight from
    // wherever editorCamera currently is, that overview became the Play spawn point too - and
    // it's outside any walkable geometry, so the player free-fell forever. Starting inside
    // Room 2 instead means both the Scene view and an immediate Play are already somewhere
    // safe and populated.
    Step step79{[&] {
        window.SetCursorLocked(false);
    }};

    // OS-level drag-and-drop (e.g. dragging a file in from Windows Explorer) — routes
    // through the same import logic as File > Import, filed into whichever Asset Browser
    // folder is currently open. `editorUIVisible` is captured by reference since GLFW invokes
    // this from inside PollEvents(), by which point the loop below may have flipped it.
    Step step80{[&] {
        window.SetDropCallback([&](const std::vector<std::string>& paths) {
            // Here, not in HandleDroppedFiles (the Asset Library panel calls that too); a refusal plays Blocked there.
            if (editor.HandleDroppedFiles(world, assets, editorCamera, editorUIVisible, paths) > 0)
                EditorSound::Play(EditorSound::Event::FilesDropped);
        });
    }};

    // First-use stalls moved behind the load: the programs/volumes a scene is about to need are
    // built now instead of on its first frames (sky ~270 ms, SSAO ~100 ms, shadow array alloc).
    void warmRenderResources() {
        if (world.Render.SkySourceMode == World::SkySource::Atmosphere) skyAtmosphere.WarmUp(world.Render.Sky.CloudsEnabled);
        if (world.Render.SsaoEnabled) Ssao::WarmUp(ssaoComputeShader, ssaoBlurShader);
        if (world.Render.ShadowsEnabled) shadowMap.Configure(world.Render.ShadowResolution, world.Render.ShadowCascades);
        iblProbe.WarmUp();
        tonemapper.WarmUp();
        lightBuffer.WarmUp();
        clusterGrid.WarmUp();
        decalSystem.BindForShading(); // valid (placeholder) arrays on units 22-25 before any preview draws
        if (world.Render.VolumetricEnabled) sceneRenderer.WarmUpVolumetrics();
        SceneRenderer::WarmShaderVariants(world);
        SceneRenderer::WarmEffects(world);
        glUseProgram(0);
        GLStateCache::Invalidate();
    }
    Step step81{[&] {
        warmRenderResources();
    }};

    bool firstFramePresented = false; // gates the splash -> editor handoff at the loop's end

    int appliedVSyncMode = -1; // != any real mode, so the first iteration applies the saved pref
    bool camDragActive = false; // OS cursor disabled for the duration of a look/pan/orbit drag

    std::string lastScenePath;
    bool lastDirty = false;
    bool titleInitialized = false;

    // Entering and leaving Play (App/PlaySession.h): snapshot on Play, restore on Stop.
    int& errPauseSeen = play.ErrPauseSeen;
    PlaySession playSession{play, window, world, assets, editor, gameView, editorCamera, player, flashlight, gravityGun,
                            firstPersonPresentation, firstPersonBody, combatFx, weaponFx, bloodFx, fxSprites,
                            playerVitals, npcDirector, devPanel, bulletHoles, shellCasings, weaponLab.get(),
                            npcTest.get()};
    void startPlay() { playSession.Start(); }
    void stopPlay() { devSpawner.Forget(); playerLook.Forget(); playSession.Stop(); }
    void togglePlay() { if (playing) stopPlay(); else startPlay(); }
    // Play's own cursor capture (the Game view click, Esc, focus loss, the dev panel), with the
    // CursorLock / CursorRelease sound when the lock really changes. Not the editor camera's drag lock, and not Play
    // starting / stopping (PlaySession), which PlayEnter / PlayExit already cover.
    void setPlayCursorLocked(bool lock) {
        if (window.IsCursorLocked() != lock)
            EditorSound::Play(lock ? EditorSound::Event::CursorLock : EditorSound::Event::CursorRelease);
        window.SetCursorLocked(lock);
    }
    // Fullscreen/Restore button next to Stop: maximize the Game view over the editor panels
    // (equivalent to the old whole-window Play look), or drop back to windowed in-panel play.
    // `userToggle`: the toolbar button / F4, which sound; the automatic ones (the built game, --perf-bench) don't.
    void setMaximized(bool maximize, bool userToggle = false) {
        if (!playing) return;
        if (userToggle && maximize != playMaximized)
            EditorSound::Play(maximize ? EditorSound::Event::ViewMaximize : EditorSound::Event::ViewRestore);
        playMaximized = maximize;
        editorUIVisible = !maximize;
        gameInputEngaged = false;
        // Maximized play captures the cursor immediately and lets Esc toggle it, exactly
        // like Play used to; restoring goes back to click-to-focus in the panel and keeps
        // the Game tab up so you're still looking at what you were just watching.
        window.SetCursorLocked(maximize); // quietly: ViewMaximize / ViewRestore already said it
        if (!maximize) editor.RequestGameTabFocus();
    }
    // F12 (view.screenshot): set when pressed, taken at the end of the frame once everything has rendered.
    bool screenshotPending = false;

    // On-exit "Save changes?" flow (audit #56). When the window-close request arrives with a
    // dirty scene, swallow it and let the editor raise a modal; `exitApproved` is set once
    // the user has chosen Don't Save, or Save and the save succeeded, so the next close
    // request goes through.
    bool exitApproved = false;
    bool restartWasPlaying = false; // Rebuild & Restart stopped Play to hand the scene over; the new editor re-enters it
    // The EditorStart / EditorExit chimes: a person opening and closing the editor, not a test, a capture or a bench run.
    const bool editorChimes = !playerMode && !headless && opt.editorShotDir.empty() && !opt.npcTestMode &&
                              !opt.perfBenchMode;
    int startChimeFrames = 0; // counts down from the first presented frame

    EditorShot editorShot{opt}; // --editor-shot: each view gets 150 frames - set up halfway, captured at the end.

    // Monotonically increasing per-frame counter, used by Model::TickAnimationOnce() to
    // dedupe animation updates for models shared by more than one entity (#106) without a
    // per-frame heap allocation.
    uint64_t frameIndex = 0;

    // --smoke-test state (audit #187), --perf-bench measuring and --smoke-shots (Tests/SmokeHarness.cpp). Driven from
    // inside the normal render loop below rather than a separate loop of its own, so it exercises the exact same
    // per-frame path as an interactive session.
    SmokeContext smokeContext{world, assets, editor, editorCamera, sceneFramebuffer, clusterGrid, decalSystem, window,
                              npcTest.get(), playing, playMaximized, playUsesPlayer, player.Cam, playSceneCam,
                              [&]() { togglePlay(); }, [&](bool maximize) { setMaximized(maximize); },
                              [&]() { warmRenderResources(); }, &lightGather, &sceneHdr, &giVolumes, &shadowFrame};
    SmokeHarness smoke{opt, smokeContext};

    // #89 — see the matching catch after the loop. (Loop body deliberately not re-indented.)
    bool wasFocused = true; // #132 - reimport-on-focus edge detector
    bool soundWasPaused = false; // the editor's Pause / Resume sounds, on the edges
    // #132 - watch the project folder for files added / removed / renamed / edited outside the
    // editor; SyncProjectChanges applies them once per frame. Not in a built game.
    struct ProjectWatcherGuard { ~ProjectWatcherGuard() { ProjectWatcher::Stop(); } } projectWatcherGuard;
    Step step82{[&] {
        if (!playerMode) ProjectWatcher::Start(ProjectPaths::Root());
    }};

    // #174 - the built game starts in Play, filling the window, cursor captured.
    Step step83{[&] {
        if (playerMode) {
            startPlay();
            setMaximized(true);
            if (playerCfg.Fullscreen) window.SetFullscreen(true);
        }
    }};
};

// One iteration of the frame loop. False when the session ends (the window closed, every smoke scene done).
bool AppSession::Frame() {
    // #143: a minimized editor has nothing to show, and a 0x0 framebuffer only risks a
    // NaN aspect ratio. Sleep on the event queue instead of rendering; a close request
    // still falls through to the normal exit handling below. Time's max-dt clamp
    // (Project Settings > Time) keeps the first frame after restore from lurching the
    // simulation.
    if (!headless && !window.ShouldClose() && glfwGetWindowAttrib(window.Handle(), GLFW_ICONIFIED)) {
        glfwWaitEventsTimeout(0.1);
        return true;
    }
    ++frameIndex;
    // The work before Profiler::BeginFrame below is billed to the frame before: its scopes land in that frame's list,
    // and BeginFrame-to-BeginFrame is the span --perf-bench's "unscoped" time is measured over.
    if (!playerMode) { PROFILE_SCOPE("Project Sync"); editor.SyncProjectChanges(world, assets); } // #132 - outside-the-editor file changes
    // #132 - coming back to the editor (alt-tab from Photoshop, a git pull) picks up
    // textures that changed on disk, like Unity's reimport on focus.
    if (!headless) {
        PROFILE_SCOPE("Focus Reimport");
        const bool focused = glfwGetWindowAttrib(window.Handle(), GLFW_FOCUSED) != 0;
        const bool focusRegained = focused && !wasFocused;
        if (focusRegained) {
            if (const int n = assets.ReimportChangedOnDisk())
                Log::Info("Reimported " + std::to_string(n) + " texture(s) changed on disk.");
        }
        wasFocused = focused;
        EditorSound::SetWindowFocused(focused); // in the background only notifications sound
        if (focusRegained) EditorSound::OnFocusRegained(); // the Digest of what finished while away (it delays itself)
    }
    if (!crashTestInEditor.empty() && frameIndex == 120) {
        editor.MarkDirtyForCrashTest();
        CrashHandler::CrashForTest(crashTestInEditor.c_str());
    }
    // Advance the smoke test: load the next scene (or, once every scene's frame quota is
    // met, fall through and stop the whole loop below).
    if (opt.smokeTestMode) {
        if (smoke.AllDone()) return false;
        PROFILE_SCOPE("Harness Begin"); // a scene switch loads the next scene here
        smoke.BeginFrame();
    }
    // #144: `dt` is unscaled (editor camera, UI, capture polling - never slowed or frozen
    // by the game's time scale); `gameDt` is the scaled step every Play system uses.
    Time::SetMaximumDeltaTime(ProjectSettings::Time().MaximumDeltaTime);
    Time::SetDebugTimeScale(EditorSettings::Get().PhysicsSimTimeScale * (weaponLab && playing ? weaponLab->TimeScale() : 1.0f));
    // VSync on: the frames are shown on the monitor's refresh, so the game steps in whole refreshes
    // (see Time::SetRefreshPeriod). Adaptive VSync tears late frames, so it is left as measured.
    {
        const int refreshHz = window.RefreshRate(); // cached in Window: re-read only when the window moves or monitors change
        Time::SetRefreshPeriod(!headless && appliedVSyncMode == 1 && refreshHz >= 30 ? 1.0 / refreshHz : 0.0);
    }
    MotionDemo::PinClock(); // the motion demo's virtual clock: exactly 1/60 s per frame
    // --perf-bench --smoke-shots: game time steps 1/120 s a frame, so the play-max picture is the same moment
    // every run (a before/after pixel diff of a GPU change). The timings of such a run aren't the measurement.
    // --npc-test: 1/60 s, its game step (gameDt below), so what reads Time's clocks - the recoil's unscaled shot
    // timing among them - repeats run to run too, instead of following how long each frame really took.
    // --npc-test runs on a fixed step, so its timings don't depend on the machine.
    // (--npc-test ragdoll stops time for a few frames to shoot one moment from four sides.)
    // (Set late in the frame, read here on the next one: the first loading frame still advances 1/60 s and the first frame
    // after the hold stays frozen. Deterministic either way.)
    static bool outfitHold = false; // set below while an outfit change's loads are in flight (harness runs): time stands still
    // The harness's game step this frame, drawn once (TARTARUS_NPC_STEP_JITTER varies it frame to frame, and Time's clocks
    // then follow it, so nothing reads a pinned 1/60 s while the game steps another).
    const float npcStep = opt.npcTestMode && playing && !(npcTest && npcTest->Frozen()) && !outfitHold
                              ? (npcTest ? npcTest->StepDt() : 1.0f / 60.0f) : 0.0f;
    Time::SetFixedStep(opt.perfBenchMode && !opt.smokeShotsDir.empty() ? 1.0 / 120.0
                       : opt.npcTestMode && npcStep > 0.0f && NpcTest::StepJittered() ? (double)npcStep
                       : opt.npcTestMode || opt.giTourMode ? 1.0 / 60.0 : 0.0);
    Time::BeginFrame();
    const auto frameWorkStart = std::chrono::steady_clock::now(); // to SwapBuffers: this frame's own work
    const float dt = Time::UnscaledDeltaTime();
    const float gameDt = opt.npcTestMode ? npcStep : Time::DeltaTime();
    if (!playing && sprayCans.Spraying() > 0) sprayCans.Stop(); // Play ended mid-spray: the hiss stops

    // #158 — shader hot reload (editor and development builds; the scan itself runs at 1 Hz). Engine
    // programs and material shaders recompile when any file they were built from changes;
    // a failed compile keeps the previous program and logs the error. Not while the Scene
    // camera is being dragged: the folder walk would land in the middle of the motion.
    // --editor-tests runs "headless" (hidden window) but drives the editor like a user, and
    // its Script IDE suite checks this very path, so it keeps the poll.
    if ((!headless || opt.editorTestsMode) && !camDragActive && LiveReload::Enabled()) {
        PROFILE_SCOPE("Shader Reload Poll");
        const std::vector<std::string> changedShaders =
            ShaderLibrary::PollChangedFiles({ProjectPaths::Resolve("shaders")});
        if (!changedShaders.empty()) {
            const int errorsBefore = Log::CountOf(LogLevel::Error);
            const int n = ShaderLibrary::ReloadChanged(changedShaders) + assets.HotReloadShaders(changedShaders);
            if (n > 0) GLStateCache::Invalidate(); // program names may be recycled
            // The "done" chime only for a clean recompile: a failed one logged an error, which sounds already.
            if (n > 0 && Log::CountOf(LogLevel::Error) <= errorsBefore) EditorSound::Play(EditorSound::Event::ShaderReload);
        }
    }
    Profiler::BeginFrame();
    Material::NextHashFrame(); // materials may have been edited since the last frame's hashes
    GLStateCache::ResetFrameStats();
    Model::BeginRenderFrame(); // next slice of the bone-palette ring

    // Frame-pacing preferences are live: changing VSync / FPS Limit in Preferences takes
    // effect on the very next frame. SetVSync only touches the driver on an actual change.
    // A hidden run (KeepsWindowHidden) has no display to wait for: with the screen asleep, a synced swap held each frame
    // for half a second and an NPC test crawled at 2 fps. (Harness runs step a fixed 1/60 s, so only the speed changes.)
    // TARTARUS_UNLOCKED_FPS: the same for a visible test run, so it goes as fast as the machine allows.
    // TARTARUS_PERF_PACED=vsync: a visible --perf-bench measures with VSync on (PerfBench::Paced).
    static const bool unlockedFps = Env::Flag(Env::Var::UnlockedFps);
    if (const int wantVSync = hiddenRun || unlockedFps ? 0
                              : opt.perfBenchMode ? (PerfBench::Paced().VSync ? 1 : 0)
                              : playerMode        ? (playerCfg.VSync ? 1 : 0)
                                                  : EditorSettings::Get().VSyncMode;
        wantVSync != appliedVSyncMode) {
        appliedVSyncMode = wantVSync;
        window.SetVSync(appliedVSyncMode);
    }

    {
        PROFILE_SCOPE("Events + Input");
        window.PollEvents();
        Input::Update();
    }

    if (window.ShouldClose()) {
        if (playerMode) return false; // #174 - a game just quits; there is no scene to save
        if (editor.InPrefabMode()) editor.ExitPrefabMode(world, assets); // #176 - saves the prefab, back to the scene
        // #88 — prompt for ANY unsaved scene, titled or not (Save on an untitled one
        // routes through Save As).
        if (exitApproved || (!editor.IsDirty() && !editor.HasUnsavedScripts())) {
            // The exit chime: the window goes at once, then the sound rings out (miniaudio mixes on its own thread):
            // until no editor voice is left, polled every 10 ms, at most 520 ms (the clip is 480). No wait at all
            // when it can't be heard: sounds off, master 0, TARTARUS_MUTE, or not played.
            static const bool envMuted = Env::Flag(Env::Var::Mute);
            if (editorChimes && !envMuted && EditorSound::Current().Enabled && EditorSound::Current().Master > 0.0f) {
                glfwHideWindow(window.Handle());
                const int playedBefore = EditorSound::PlayedCount();
                EditorSound::Play(EditorSound::Event::EditorExit);
                if (EditorSound::PlayedCount() > playedBefore) {
                    const auto ringOutEnd = std::chrono::steady_clock::now() + std::chrono::milliseconds(520);
                    do {
                        std::this_thread::sleep_for(std::chrono::milliseconds(10));
                        AudioEngine::Update(); // reaps the voices that played out: the frame loop that would has stopped
                    } while (AudioEngine::EditorVoiceCount() > 0 && std::chrono::steady_clock::now() < ringOutEnd);
                }
            }
            return false;
        }
        window.SetShouldClose(false);          // veto this close; ask first
        if (!editor.ExitPromptActive()) editor.OpenExitPrompt();
        // Closed from the taskbar while minimized: bring the window back so the prompt
        // is visible (a minimized editor doesn't render at all — #143).
        if (glfwGetWindowAttrib(window.Handle(), GLFW_ICONIFIED)) window.Restore();
    }

    // Rebuilding this (filesystem::path parse + string concat) is wasted work on the
    // ~99.9% of frames where neither input changed, so gate it on the inputs themselves
    // rather than on the composed string.
    const std::string& currentScenePath = editor.CurrentScenePath();
    bool dirty = editor.IsDirty();
    if (!playerMode && (!titleInitialized || currentScenePath != lastScenePath || dirty != lastDirty)) {
        std::string sceneName = std::filesystem::path(currentScenePath).filename().string();
        if (sceneName.empty()) sceneName = "Untitled"; // File > New Scene: no path yet
        std::string desiredTitle = "Tartarus Engine \xE2\x80\x94 " + sceneName +
            (dirty ? "*" : "");
        window.SetTitle(desiredTitle);
        lastScenePath = currentScenePath;
        lastDirty = dirty;
        titleInitialized = true;
    }

    // Play / pause / step / maximize + window fullscreen are Ctx_App shortcuts now
    // (#236 F) — rebindable in Preferences ▸ Shortcuts, evaluated here via the GLFW
    // path since this runs before the ImGui frame.
    // #174 - a built game can't be stopped, paused or un-maximized; a Development Build
    // keeps the stats overlay and the physics debug keys.
    const bool devKeys = !playerMode || playerCfg.DevelopmentBuild;
    if (!playerMode && !editor.ScriptIDEHasKeyboardFocus() && Shortcuts::TriggeredGlfw("play.toggle")) togglePlay();
    // Pause (F2 / toolbar) and single-frame Step (F3 / toolbar). The toolbar requests are
    // raised during the previous frame's editor draw; consuming them here folds them into
    // the same state the keys drive, one frame later.
    if (weaponLab) weaponLab->HandleKeys(window.Handle());
    if (playing && !playerMode && ((!editor.ScriptIDEHasKeyboardFocus() && Shortcuts::TriggeredGlfw("play.pause")) || editor.ConsumePauseToggleRequest() ||
                                   (weaponLab && weaponLab->ConsumePauseToggle())))
        paused = !paused;
    // #236 A5 — Error Pause: freeze the sim the frame a fresh error lands.
    if (playing && !paused && !playerMode && EditorModuleHost::ConsoleState().ErrorPause) {
        const int errNow = Log::CountOf(LogLevel::Error);
        if (errNow > errPauseSeen) {
            paused = true;
            Log::Info("Error Pause: simulation paused on a new error (Console \xE2\x96\xB8 Error Pause).");
        }
    }
    errPauseSeen = Log::CountOf(LogLevel::Error);
    bool stepThisFrame = playing && paused &&
        ((!editor.ScriptIDEHasKeyboardFocus() && Shortcuts::TriggeredGlfw("play.step")) || editor.ConsumeStepRequest() ||
         (weaponLab && weaponLab->ConsumeStep()));
    // Mirrors the toolbar's Fullscreen/Restore button — maximize the Game view over
    // the editor panels (only meaningful while playing; setMaximized no-ops otherwise).
    if (playing && !playerMode && !editor.ScriptIDEHasKeyboardFocus() && Shortcuts::TriggeredGlfw("play.maximize")) setMaximized(!playMaximized, true);
    // Ctrl+F12: a screenshot of the Game view into <project>/screenshots (taken below, before SwapBuffers).
    if (!playerMode && !headless && Shortcuts::TriggeredGlfw("view.screenshot")) screenshotPending = true;

    // The Physics debug panel from anywhere (no default key) - the Window menu that also does it
    // is hidden during maximized play (#185).
    if (devKeys && !editor.ScriptIDEHasKeyboardFocus() && Shortcuts::TriggeredGlfw("physics.panel")) {
        EditorSettings::Get().ShowPhysicsPanel = !EditorSettings::Get().ShowPhysicsPanel;
        EditorSettings::Save();
    }
    // F5-F6 (and Ctrl+F2 in Play): the F-row's view states (FKeyRow.h), in any mode.
    if (devKeys && !editor.ScriptIDEHasKeyboardFocus()) FKeyRow::PollViews(editor, playing);
    if (playing && playUsesPlayer) playerLook.Update(world, assets, devKeys && !editor.ScriptIDEHasKeyboardFocus());
    // F10 / Shift+F10: the animation debug overlay and its camera (AnimDebug::Session), editor Play with the player's body.
    {
        EditorSettings& es = EditorSettings::Get();
        const bool animKeys = playing && playUsesPlayer && !playerMode && !editor.ScriptIDEHasKeyboardFocus();
        if (animKeys && Shortcuts::TriggeredGlfw("anim.overlay")) {
            es.AnimOverlay = !es.AnimOverlay;
            EditorSound::Play(es.AnimOverlay ? EditorSound::Event::DebugOn : EditorSound::Event::DebugOff);
            FKeyRow::Show("F10", "Anim", es.AnimOverlay ? "Overlay on" : "Overlay off");
            EditorSettings::Save();
        }
        if (animKeys && Shortcuts::TriggeredGlfw("anim.camera")) {
            es.AnimCamera = (std::clamp(es.AnimCamera, 0, (int)AnimDebug::CamMode::Count - 1) + 1) % (int)AnimDebug::CamMode::Count;
            FKeyRow::Show("F10", "Camera", AnimDebug::CamModeName((AnimDebug::CamMode)es.AnimCamera), es.AnimCamera,
                          (int)AnimDebug::CamMode::Count);
            EditorSettings::Save();
        }
        AnimDebug::Session& anim = AnimDebug::Session::Get();
        // Ctrl+F10: save the moment (the last 10 s and the input with it) for a session to replay (--npc-test animreplay).
        // TARTARUS_ANIM_SAVE_AT=<s>: once, when the recording reaches that time (a harness run's moment).
        static const float animSaveAt = Env::Float(Env::Var::AnimSaveAt, -1.0f);
        static bool animSavedAt = false;
        const bool saveAtNow = animSaveAt > 0.0f && !animSavedAt && !anim.Rec().Empty() && anim.Rec().Latest().Time >= animSaveAt;
        if (saveAtNow) animSavedAt = true;
        if (saveAtNow || (animKeys && Shortcuts::TriggeredGlfw("anim.save"))) {
            std::string path, error;
            // (a harness run plays the scene it opened, not the editor's)
            const bool harnessScene = (opt.smokeTestMode || opt.npcTestMode || opt.perfBenchMode) && !smoke.AllDone();
            const std::string scene = ProjectPaths::Relativize(harnessScene ? smoke.CurrentPath() : editor.CurrentScenePath());
            const double saveStart = glfwGetTime();
            if (anim.SaveMoment(scene, TARTARUS_GIT_DESCRIBE, path, error)) {
                EditorSound::Play(EditorSound::Event::DebugOn);
                FKeyRow::Show("Ctrl+F10", "Saved", std::filesystem::u8path(path).filename().u8string().c_str());
                std::error_code sizeEc;
                const double mb = (double)std::filesystem::file_size(std::filesystem::u8path(path), sizeEc) / (1024.0 * 1024.0);
                std::printf("[AnimDebug] moment saved: %s (%.1f MB, %.0f ms)\n", path.c_str(), sizeEc ? 0.0 : mb, (glfwGetTime() - saveStart) * 1000.0);
            } else {
                EditorSound::Play(EditorSound::Event::DebugOff);
                FKeyRow::Show("Ctrl+F10", "Not saved", error.c_str());
                std::printf("[AnimDebug] moment not saved: %s\n", error.c_str());
            }
        }
        static bool animWasPlaying = false;
        const bool animPlay = playing && playUsesPlayer && !playerMode;
        if (animPlay && !animWasPlaying) anim.BeginPlay();
        if (!animPlay && animWasPlaying) anim.EndPlay();
        animWasPlaying = animPlay;
        // TARTARUS_ANIM_OVERLAY / TARTARUS_ANIM_CAM: this run's, over the settings (harness runs, the timings).
        static const std::string envOverlay = Env::IsSet(Env::Var::AnimOverlay) ? Env::Str(Env::Var::AnimOverlay) : std::string();
        static const std::string envCam = Env::IsSet(Env::Var::AnimCam) ? Env::Str(Env::Var::AnimCam) : std::string();
        const bool overlayOn = envOverlay.empty() ? es.AnimOverlay : envOverlay == "on";
        const bool recordOn = envOverlay.empty() ? es.AnimAlwaysRecord : envOverlay == "rec";
        int camMode = std::clamp(es.AnimCamera, 0, (int)AnimDebug::CamMode::Count - 1);
        // Harness runs don't take the editor's saved camera: a Chase left on from a session turned every recorded
        // "first-person" frame into a third-person one. Only TARTARUS_ANIM_CAM picks it there.
        if (opt.smokeTestMode || opt.npcTestMode || opt.perfBenchMode) camMode = (int)AnimDebug::CamMode::FirstPerson;
        if (envCam == "fp") camMode = (int)AnimDebug::CamMode::FirstPerson;
        else if (envCam == "chase") camMode = (int)AnimDebug::CamMode::Chase;
        else if (envCam == "feet") camMode = (int)AnimDebug::CamMode::Feet;
        anim.SetOverlay(animPlay && overlayOn);
        anim.SetAlwaysRecord(animPlay && recordOn);
        anim.SetTimings(!envOverlay.empty());
        anim.SetCamMode(animPlay ? (AnimDebug::CamMode)camMode : AnimDebug::CamMode::FirstPerson);
        // Paused: the rewind - the arrows (Shift: 10 frames), Home / End, a drag on the timelines, a right drag to orbit.
        // The keys act while the mouse is over the Game view or the game has the input (an editor panel keeps its arrows);
        // the mouse while it is free over the view. (ImGui's mouse state is last frame's: the frame hasn't begun.)
        anim.SetPaused(animPlay && paused);
        AnimDebug::Session::ScrubInput scrub;
        if (anim.Scrubbing() && animKeys) {
            const ImGuiIO& io = ImGui::GetIO();
            const bool maximizedView = playMaximized || !editorUIVisible;
            const ImGuiViewport* mvp = ImGui::GetMainViewport();
            const ImVec2 vMin = maximizedView ? mvp->Pos : gameView.GetViewImagePos();
            const ImVec2 vSize = maximizedView ? mvp->Size : gameView.GetViewImageSize();
            const bool overView = vSize.x > 0.0f && io.MousePos.x >= vMin.x && io.MousePos.y >= vMin.y &&
                                  io.MousePos.x < vMin.x + vSize.x && io.MousePos.y < vMin.y + vSize.y;
            const bool gameOwnsInput = playMaximized ? window.IsCursorLocked() : gameInputEngaged;
            if (!io.WantTextInput && (overView || gameOwnsInput)) {
                scrub.Back = Shortcuts::TriggeredGlfw("anim.back");
                scrub.Forward = Shortcuts::TriggeredGlfw("anim.forward");
                scrub.Back10 = Shortcuts::TriggeredGlfw("anim.back10");
                scrub.Forward10 = Shortcuts::TriggeredGlfw("anim.forward10");
                scrub.BackHeld = Shortcuts::HeldGlfw("anim.back");
                scrub.ForwardHeld = Shortcuts::HeldGlfw("anim.forward");
                scrub.Back10Held = Shortcuts::HeldGlfw("anim.back10");
                scrub.Forward10Held = Shortcuts::HeldGlfw("anim.forward10");
                scrub.Oldest = Shortcuts::TriggeredGlfw("anim.oldest");
                scrub.Newest = Shortcuts::TriggeredGlfw("anim.newest");
            }
            scrub.Mouse = overView && !gameOwnsInput;
            scrub.MousePos = io.MousePos;
            scrub.MouseDelta = io.MouseDelta;
            scrub.LeftClicked = io.MouseClicked[ImGuiMouseButton_Left];
            scrub.LeftDown = io.MouseDown[ImGuiMouseButton_Left];
            scrub.RightDown = io.MouseDown[ImGuiMouseButton_Right];
        }
        anim.Scrub(scrub, dt);
    }
    // Play: the Dev panel (F8) and god mode (no default key) (DevPanel.h; its dummy buttons only while there are dummies).
    if (devKeys && playing && playUsesPlayer) {
        const bool wasOpen=devPanel.Open,wasGod=playerVitals.GodMode;
        if (Shortcuts::TriggeredGlfw("dev.panel")) devPanel.Open = !devPanel.Open;
        if (Shortcuts::TriggeredGlfw("dev.godMode")) playerVitals.GodMode = !playerVitals.GodMode;
        if(!wasOpen && devPanel.Open && playMaximized)setPlayCursorLocked(false);
        // Centred DebugOn / DebugOff, a step higher per key so F7 / F8 / F9 tell apart (only the keys: Reset clears the flags too).
        auto devToggleSound = [](bool devWas, bool devNow, float devPitch) {
            if (devWas != devNow) EditorSound::Play(devNow ? EditorSound::Event::DebugOn : EditorSound::Event::DebugOff, -1.0f, devPitch);
        };
        devToggleSound(wasOpen, devPanel.Open, 1.06f);
        devToggleSound(wasGod, playerVitals.GodMode, 1.12f);
    }

    // #154: fullscreen style + display from Preferences, applied at the moment of switching.
    window.SetFullscreenOptions((Window::FullscreenMode)EditorSettings::Get().FullscreenMode,
                                EditorSettings::Get().FullscreenMonitor);
    // A windowed player has the standard OS frame, which borderless fullscreen can't use.
    if ((!playerMode || playerCfg.Fullscreen) && Shortcuts::TriggeredGlfw("window.fullscreen")) {
        window.ToggleFullscreen();
    }

    if (playing) {
        if (Input::IsKeyPressed(GLFW_KEY_ESCAPE)) {
            if (playMaximized) {
                // Maximized play: Esc toggles the cursor, same as the old Play mode.
                setPlayCursorLocked(!window.IsCursorLocked());
            } else if (gameInputEngaged) {
                // In-panel play: Esc hands control back to the editor.
                gameInputEngaged = false;
                setPlayCursorLocked(false);
            }
        }

        // Safety net: if the window loses focus while the game has grabbed the cursor
        // (alt-tab, a notification steals focus), release it — otherwise you can come
        // back to a captured view with a hidden cursor and no obvious way out.
        // Not in a smoke / npc / perf run: nobody is at the keyboard, and the visible window losing focus to
        // whatever the person watching clicks must not change the run.
        if (!opt.smokeTestMode && gameInputEngaged && !glfwGetWindowAttrib(window.Handle(), GLFW_FOCUSED)) {
            gameInputEngaged = false;
            setPlayCursorLocked(false);
        }
    }

    // While the running game owns the mouse (cursor locked to it), stop ImGui from
    // tracking pointer movement — GLFW still streams virtual mouse deltas with the cursor
    // disabled, so without this the editor panels behind the Game view keep highlighting
    // rows and firing tooltips as you mouse-look. Cleared the instant input is released
    // (Esc / Stop / focus loss), so it never leaves the UI dead.
    {
        ImGuiIO& imguiIO = ImGui::GetIO();
        const bool gameOwnsMouse =
            playing && (playMaximized ? window.IsCursorLocked() : gameInputEngaged);
        if (gameOwnsMouse) imguiIO.ConfigFlags |= ImGuiConfigFlags_NoMouse;
        else               imguiIO.ConfigFlags &= ~ImGuiConfigFlags_NoMouse;
    }

    if (playAfterRestart) { playAfterRestart = false; if (!playing) startPlay(); }
    if (!opt.restoreCheckReport.empty() && frameIndex == 30) {
        restoreCheck.Playing = playing;
        if (!RestartState::WriteCheckReport(std::filesystem::u8path(opt.restoreCheckReport), restoreCheck))
            std::cerr << "--restore-check: could not write " << opt.restoreCheckReport << std::endl;
        exitApproved = true;
        window.SetShouldClose(true);
    }
    // Rebuild & Restart (EditorRestart.h): the new exe is built. Leave Play (its world isn't the scene) and prefab
    // mode first, then hand the state over and start the new editor; this one closes without the Save prompt (the
    // dirty scene's recovery snapshot stays for the new one). Not mid-drag (an undo step still open). Prefab mode is
    // left without saving, and unsaved prefab edits (made while the build ran) cancel the restart: no silent writes.
    // --editor-tests drives it too (headless, with TARTARUS_RESTART_FAKE_BUILD: no relaunch); --smoke-test never.
    if (!playerMode && (!headless || opt.editorTestsMode) && EditorRestart::ReadyToRelaunch() && !editor.GlobalUndoActive()) {
        if (playing) { restartWasPlaying = true; stopPlay(); }
        else if (editor.InPrefabMode()) {
            if (!editor.LeavePrefabModeForRestart(world, assets)) EditorRestart::Cancel();
        } else {
            const std::filesystem::path stateFile = EditorRestart::StateFile();
            if (editor.WriteRestartState(world, assets, stateFile, restartWasPlaying) && EditorRestart::Relaunch(stateFile)) {
                exitApproved = true;
                window.SetShouldClose(true);
            } else {
                EditorRestart::Cancel();
            }
            restartWasPlaying = false;
        }
    }
    // --editor-tests: this frame's synthetic input and checks, before ImGui reads input.
    if (opt.editorTestsMode && EditorUiTests::BeforeFrame(editor, world, assets, editorCamera)) {
        exitApproved = true;
        window.SetShouldClose(true);
    }
    editor.BeginFrame();

    // Cleared once, up front, regardless of mode — Scene/Game now render into their own
    // offscreen framebuffers rather than straight into this one, but ImGui panels still
    // composite on top of whatever's already here, and leaving stale pixels from a prior
    // frame in any gap between panels would show as flicker/ghosting.
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, window.GetWidth(), window.GetHeight());
    // A see-through window starts each frame fully transparent: the desktop shows wherever
    // the editor's glass leaves it.
    glClearColor(0.0f, 0.0f, 0.0f, editor.DesktopShowsThrough() ? 0.0f : 1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

    // The camera the Game view (and maximized play) renders from: the player while
    // playing, otherwise the editor's own free camera (so the Game panel still previews
    // something sensible while editing).
    // #165 - or the scene's Camera entity, when Play runs without a player. Mirrored
    // from the entity every frame so an animated/parented camera moves the shot.
    if (playing && !playUsesPlayer) {
        if (!world.Registry.valid(playCameraEntity) || !world.Registry.all_of<CameraComponent>(playCameraEntity))
            playCameraEntity = FindActiveSceneCamera(world); // e.g. after a scene reload mid-play
        if (playCameraEntity != entt::null) {
            const auto& cc = world.Registry.get<CameraComponent>(playCameraEntity);
            const glm::mat4 camModel = world.ComposeWorldTransform(playCameraEntity);
            playSceneCam.Position = glm::vec3(camModel[3]);
            YawPitchFromWorld(camModel, playSceneCam.Yaw, playSceneCam.Pitch);
            playSceneCam.Roll = 0.0f;
            playSceneCam.Roll = RollFromWorld(camModel, playSceneCam);
            playSceneCam.Fov = cc.FovDegrees;
            playSceneCam.NearPlane = cc.NearPlane;
            playSceneCam.FarPlane = cc.FarPlane;
        }
    }
    Camera* gameCam = !playing ? &editorCamera : playUsesPlayer ? &player.Cam : &playSceneCam;

    // "Does the running game own the mouse/keyboard this frame?" — the cursor-lock state
    // while maximized, the click-to-focus latch while in a panel.
    bool gameHasInput = playing && (playMaximized ? window.IsCursorLocked() : gameInputEngaged);
    InputMap::SetEnabled(gameHasInput); // #145 - actions read nothing unless the game has input

    // The editor camera keeps updating even during in-panel play (the Scene tab stays
    // usable) — but not while the game has grabbed the mouse, or that drag would move
    // both cameras at once.
    if (editorUIVisible) {
        glm::vec3 selectionCenter;
        bool hasSelection = editor.GetSelectionCenter(world, selectionCenter);
        // allowLook must NOT be blocked by mere gizmo hover (ImGuizmo::IsOver()). RMB
        // look, WASDQE fly, MMB pan, Alt+RMB dolly, and scroll-zoom are all driven by
        // inputs a gizmo drag (always started with the LEFT mouse button) can never
        // compete with, so gating them on gizmo proximity only ever cost navigation,
        // never prevented a real conflict — and it could cost ALL of it permanently:
        // the Rect tool's bounds handles scale with the selected object's world-space
        // size, so stretching something large enough made IsOver() true almost
        // everywhere in the viewport, and every control below went dead until the
        // object was deselected (audit #79). The one genuine conflict is Alt+LMB
        // orbit, which shares the left button with an in-progress gizmo drag — that's
        // excluded below via gizmoDragging (GizmoUsing(): actually mid-drag, not just
        // hovered), so orbit is blocked exactly while a handle is being dragged and
        // nowhere else.
        bool allowLook = !editor.WantsCaptureMouse() && !gameHasInput;
        bool gizmoDragging = editor.GizmoUsing();

        // Infinite drag: while a look (RMB), pan (MMB) or orbit (Alt+LMB) drag is held,
        // disable the OS cursor so mouse motion is delivered as unbounded deltas instead
        // of dead-ending at the monitor edge. Latched on the button press so a transient
        // ImGui mouse-capture flip mid-drag can't drop the lock; released once every drag
        // button is up. Input::Update() already swallows the position jump on the mode
        // switch, and Window::SetCursorLocked restores the pointer on release.
        bool altHeld = Input::IsKeyDown(GLFW_KEY_LEFT_ALT) || Input::IsKeyDown(GLFW_KEY_RIGHT_ALT);
        bool dragBtnHeld = Input::IsMouseButtonDown(GLFW_MOUSE_BUTTON_RIGHT)
                        || Input::IsMouseButtonDown(GLFW_MOUSE_BUTTON_MIDDLE)
                        || (altHeld && Input::IsMouseButtonDown(GLFW_MOUSE_BUTTON_LEFT) && !gizmoDragging);
        if (!camDragActive && dragBtnHeld && allowLook) {
            camDragActive = true;
            window.SetCursorLocked(true);
        } else if (camDragActive && !dragBtnHeld) {
            camDragActive = false;
            window.SetCursorLocked(false);
        }

        if (editor.RulerHeld() || editor.DecalToolOwnsWheel()) Input::ConsumeScroll(); // vRuler: the wheel picks the measured object; a decal tool: it turns / sizes the ghost or brush
        if (editorCam.Update(editorCamera, dt, allowLook || camDragActive, gizmoDragging,
                hasSelection ? &selectionCenter : nullptr, editor.ViewportSize().y))
            editor.FlashFlySpeedHud(); // #236 R2 — show the transient "Fly speed: N" readout
    } else if (camDragActive) {
        camDragActive = false; // dropped into maximized play mid-drag; it owns the cursor now
    }

    // Simulate the player whenever playing. When the game doesn't have input (in-panel
    // play, not yet clicked in), the body still falls/rests — it just doesn't walk or
    // look (see Player::Update's readInput).
    // Reap voices that have finished so repeated Play/Stop cycles don't accumulate
    // ma_sound objects and open file handles (#200).
    // #171 - game audio follows the editor's Pause / Error Pause (resumes mid-clip).
    {
    PROFILE_SCOPE("Audio Update");
    AudioEngine::SetPaused(playing && paused);
    if (playing && (playing && paused) != soundWasPaused)
        EditorSound::Play((playing && paused) ? EditorSound::Event::Pause : EditorSound::Event::Resume);
    soundWasPaused = playing && paused;
    if (stepThisFrame) EditorSound::Play(EditorSound::Event::Step);
    // A keyboard-sound app (Mechvibes) goes quiet while the keys drive the view: the Scene camera flying (right mouse
    // held) or Play mode holding the input. It comes back a moment after, so a quick re-grab doesn't flicker it.
    if (!playerMode && !headless) {
        static double lastDrivenAt = -1e9;
        const EditorSettings& es = EditorSettings::Get();
        const bool rmbFly = camDragActive && Input::IsMouseButtonDown(GLFW_MOUSE_BUTTON_RIGHT) &&
                            !Input::IsKeyDown(GLFW_KEY_LEFT_ALT) && !Input::IsKeyDown(GLFW_KEY_RIGHT_ALT);
        const bool focusedNow = glfwGetWindowAttrib(window.Handle(), GLFW_FOCUSED) != 0;
        const double now = glfwGetTime();
        if (focusedNow && (gameHasInput || rmbFly)) lastDrivenAt = now;
        AppAudioMuter::Configure(es.MuteAppNames);
        AppAudioMuter::SetMuted(es.MuteAppsWhileMoving && focusedNow && now - lastDrivenAt < 0.15);
    }
    EditorSound::Update(); // the notification sounds for what was logged this frame
    AudioEngine::Update();
    // P-56: the first Play's sound decodes and effect-file reads, on a worker once a playable scene is open.
    PlayAssetsWarmup::Get().Tick(world, assets.AsyncInFlight(), playing);
    }

    // Whether gameplay actually advances this frame: playing and not paused, or a
    // single-frame Step was requested while paused (#236). Everything else about play mode
    // — the Game panel, the player camera, input routing — stays live while paused, so a
    // frozen frame is still fully inspectable.
    const bool simThisFrame = (playing && !paused) || stepThisFrame;

    // Push the editor's physics-debug choices into the sim (#185): draw channels + event logging. Done every
    // frame, not only while simulating, so the Scene overlay tracks them after Stop / Pause.
    // Query recording auto-follows the Raycasts channel.
    {
        const EditorSettings& es = EditorSettings::Get();
        PhysicsWorld::SetDebugDrawFlags(es.PhysicsDebugDrawFlags);
        // The player-body overlay costs ~4.5 ms a frame (its camera probe walks every skinned vertex), so a
        // benchmark measures the game without it even when the editor has it switched on.
        BodyDebug::SetEnabled(playing && es.ShowBodyDebug && !opt.perfBenchMode);
        PhysicsWorld::SetEventLogging(es.LogPhysicsEvents || opt.smokeTestMode); // #169
        PhysicsWorld::SetQueryRecording((es.PhysicsDebugDrawFlags & PhysicsWorld::PDD_Raycasts) != 0u);
    }

    // Play's simulation step (App/PlayFrame.h): physics, the player, the enemies, the animators, first-person IK,
    // shots, impacts, blood and the player's vitals; then the game module, particles and animations every frame.
    PlayFrameInputs playIn;
    playIn.dt = dt;
    playIn.gameDt = gameDt;
    playIn.simThisFrame = simThisFrame;
    playIn.gameHasInput = gameHasInput;
    playIn.devKeys = devKeys;
    playIn.frameIndex = frameIndex;
    playIn.gameCam = gameCam;
    playIn.play = &play;
    playIn.world = &world;
    playIn.assets = &assets;
    playIn.editor = &editor;
    playIn.gameModule = &gameModule;
    playIn.stillModels = &s_StillModels;
    playIn.player = &player;
    playIn.firstPersonPresentation = &firstPersonPresentation;
    playIn.firstPersonBody = &firstPersonBody;
    playIn.playerVitals = &playerVitals;
    playIn.gravityGun = &gravityGun;
    playIn.flashlight = &flashlight;
    playIn.weaponLab = weaponLab.get();
    playIn.npcTest = npcTest.get();
    playIn.npcTestBlood = &npcTestBlood;
    playIn.npcDirector = &npcDirector;
    playIn.devSpawner = &devSpawner;
    playIn.devPanel = &devPanel;
    playIn.combatFx = &combatFx;
    playIn.combat = &combatWiring;
    playIn.bloodFx = &bloodFx;
    playIn.impactFx = &impactFx;
    playIn.fxSprites = &fxSprites;
    playIn.bulletHoles = &bulletHoles;
    playIn.shellCasings = &shellCasings;
    playIn.sprayCans = &sprayCans;
    // F10's rewind: a frame about to simulate starts from the live pose; paused, the body takes the cursor's frame.
    if (playing) AnimDebug::Session::Get().SyncPose(world, simThisFrame);
    if (simThisFrame) playFrame.Simulate(playIn);

    playFrame.Advance(playIn);

    if (!editorUIVisible) {
        // Maximized play: editor.Draw() (and the real DockSpace() call inside it) doesn't
        // run, so without SOME per-frame DockSpace() call ImGui silently undocks every
        // window in that tree the instant it's submitted again on Restore/Stop. See
        // KeepDockspaceAlive's own comment for the full story.
        editor.KeepDockspaceAlive();
    }

    // Background asset loads: a few ms of GL uploads per frame, then any outfit change whose
    // models and materials are now all in memory lands in one frame. Before the Transform Cache below, so the
    // landed pieces (and the ones they replace) are in this frame's rebuild: the transform, LOD and gather caches
    // take the new structure in the landing frame instead of the next one (a landing used to cost two frames).
    // Nothing here reads the cache. The player's first-person body still takes the new pieces next frame
    // (PlayFrame's OutfitChanged runs before this).
    {
    PROFILE_SCOPE("Asset Pump + Outfit Hiding");
    { PROFILE_SCOPE("Clip Prefetch"); PrefetchAnimatorClips(world, assets); } // clip files for Play, loaded behind the editor
    // --npc-test and the --perf-bench --smoke-shots picture: an outfit change in Play lands on the frame that asked for
    // it, not when the machine finishes loading it (the player's pieces, asked for in Play's first frames, landed 0.2-0.5 s
    // in and rebuilt the body - OutfitChanged - on a frame that followed the machine's load, so no two runs matched: the
    // picture's view-model arm landed in one of two poses). So while a change's loads are in flight the harness HOLDS:
    // game time stands still (--npc-test) and the picture's frame count doesn't advance, across normal frames (the loads
    // need a frame's GPU upload and retire steps to finish; a loop that only pumps never completes them). At
    // OutfitWaitGate::kCapSeconds it logs, fails --npc-test, and stops holding until an outfit change lands again.
    // Timed perf-bench runs (no pictures) don't hold.
    outfitHold = false;
    if (opt.npcTestMode || (opt.perfBenchMode && !opt.smokeShotsDir.empty())) {
        static OutfitWaitGate s_gate; // a Stop mid-hold ends it (loading is false outside Play), so the next Play's clock starts fresh
        static std::chrono::steady_clock::time_point s_t0 = std::chrono::steady_clock::now();
        static unsigned s_gaveUpAt = ~0u; // the landed generation the last cap hit happened at
        const bool loading = playing && OutfitSystem::AnyPending() && !OutfitSystem::LandingDue(world) &&
                             (assets.AsyncInFlight() > 0 || OutfitSystem::CoverageReading()) &&
                             OutfitSystem::LandedGeneration() != s_gaveUpAt;
        const double nowSec = std::chrono::duration<double>(std::chrono::steady_clock::now() - s_t0).count();
        switch (s_gate.Step(loading, nowSec)) {
        case OutfitWaitGate::State::Done: s_gate = OutfitWaitGate(); break;
        case OutfitWaitGate::State::Waiting: outfitHold = true; break;
        case OutfitWaitGate::State::CapHit:
            s_gaveUpAt = OutfitSystem::LandedGeneration();
            s_gate = OutfitWaitGate();
            std::printf("[NpcTest] an outfit change's loads were still in flight after %.0f s (%d in flight): no more holding for it%s\n",
                        OutfitWaitGate::kCapSeconds, assets.AsyncInFlight(),
                        npcTest ? "" : " (the _playmax picture may show a half-loaded outfit)");
            if (npcTest) npcTest->Fail("the outfit change's loads finished within the hold cap (the picture would show a half-loaded outfit)");
            else Log::Error("[SmokeTest] an outfit change's loads did not finish within the hold cap: the --smoke-shots picture may show a half-loaded outfit");
            break;
        }
    }
    { PROFILE_SCOPE("Asset Pump"); assets.PumpAsync(AssetLibrary::PumpBudgetMs(playing, OutfitSystem::AnyPending(), lastFrameWorkMs)); }
    { PROFILE_SCOPE("Outfit Pending");
      // #15 - an edit made without an undo step stays its own step, not part of the baseline the landing makes.
      // (Not while --bake-gi has the doors posed: the editor checks Openable::BakePosed itself.)
      if (!playerMode && OutfitSystem::LandingDue(world)) editor.JournalBeforeOutfitLanding(world);
      OutfitSystem::UpdatePending(world, assets); }
    { PROFILE_SCOPE("Outfit Hiding"); OutfitSystem::UpdateHiding(world); } // outfit skin under clothing (only when an outfit's pieces changed)
    }

    // Every world matrix this frame's render passes need, computed once, top-down
    // (#173). Placed here deliberately: player/animator/animation updates above have
    // finished writing transforms, and the shadow + scene passes below (which each used
    // to re-derive the same entity's parent chain per cascade, per spot, per cube face
    // and per viewport) now just read it back. Editor edits — gizmo drags, Inspector
    // fields — land in editor.Draw() further down and so take effect on the NEXT frame's
    // rebuild. That is a small behavior change for the Game-view passes, which run after
    // editor.Draw() and so used to see a mid-frame edit that the Scene pass above them
    // did not: both views now agree on one snapshot instead of tearing between them.
    // Entities SPAWNED after this point still resolve correctly — GetCachedWorldTransform
    // falls back to composing on demand for anything the cache doesn't hold.
    {
    PROFILE_SCOPE("Outfits + Transform Cache");
    { PROFILE_SCOPE("Outfit Attachments"); OutfitSystem::UpdateAttachments(world); } // rigid head wear onto the head bone, now it's posed
    { PROFILE_SCOPE("Terrain Sync"); TerrainSystem::Sync(world); } // a Terrain edited in the Inspector, duplicated or reloaded
    { PROFILE_SCOPE("Transform Cache"); world.RebuildWorldTransformCache(); }
    }

    glm::vec3 lightDir(-0.4f, -1.0f, -0.3f);
    const EditorSettings& frameSettings = EditorSettings::Get();

    // The player's flashlight: in Play with a player, it's lit and takes the first spot shadow (the scene's spots share the rest).
    const bool torchLit = playing && playUsesPlayer && flashlight.On;
    if (playing && playUsesPlayer) flashlight.Update(player.Cam, gameDt);
    // Physical sky: its clock places the sun and moon, and the first lit directional light takes the resolved direction
    // and the atmosphere-filtered colour (SkyAtmosphere) - warm and dim at sunset, the moon's by night.
    const bool physicalSky = world.Render.SkySourceMode == World::SkySource::Atmosphere;
    const glm::vec3 skyCameraPos = (playing ? *gameCam : editorCamera).Position;
    // The scene's one wind (SkySettings): grass, plants, trees and impostors all read it, toward the clouds' bearing.
    {
        Material::WindField wind;
        wind.Strength = world.Render.Sky.WindStrength;
        wind.Gustiness = world.Render.Sky.WindGustiness;
        wind.GustSpeed = world.Render.Sky.WindGustSpeed;
        wind.CameraPos = skyCameraPos;
        Material::SetWind(TimeOfDay::BearingToXZ(world.Render.Sky.CloudWindDirectionDegrees, world.Render.Sky.NorthOffsetDegrees), wind);
    }
    if (physicalSky) skyAtmosphere.Tick(world.Render.Sky, playing ? gameDt : dt, playing);

    // The frame's lights and shadow slots, built ONCE per frame and shared by the Scene and Game views (#122).
    FrameLights frameLights;
    {
        TorchLight torch;
        // A weapon-mounted light that is on (the laser-light module's Device Mode) is the torch: it takes the
        // flashlight's shadowed slot, from the gun's lens.
        FirstPersonPresentation::WeaponLight gunLight;
        const bool gunLit = playing && playUsesPlayer && firstPersonPresentation.IsActive() &&
                            firstPersonPresentation.WeaponLightOn(gunLight);
        if (gunLit) {
            torch.Position = gunLight.Position; torch.Aim = gunLight.Aim; torch.Color = gunLight.Color;
            torch.HotIntensity = gunLight.HotIntensity; torch.HotRange = gunLight.HotRange;
            torch.HotOuterDeg = gunLight.HotOuterDeg; torch.HotInnerDeg = gunLight.HotInnerDeg;
            torch.SpillIntensity = gunLight.SpillIntensity; torch.SpillRange = gunLight.SpillRange;
            torch.SpillOuterDeg = gunLight.SpillOuterDeg; torch.SpillInnerDeg = gunLight.SpillInnerDeg;
            torch.ShadowNear = 0.05f; // from the lens: the player's own body and gun cast none in it
        } else if (torchLit) {
            torch.Position = flashlight.Position; torch.Aim = flashlight.Aim; torch.Color = flashlight.Color;
            torch.HotIntensity = flashlight.HotIntensity; torch.HotRange = flashlight.HotRange;
            torch.HotOuterDeg = flashlight.HotOuterDeg; torch.HotInnerDeg = flashlight.HotInnerDeg;
            torch.SpillIntensity = flashlight.SpillIntensity; torch.SpillRange = flashlight.SpillRange;
            torch.SpillOuterDeg = flashlight.SpillOuterDeg; torch.SpillInnerDeg = flashlight.SpillInnerDeg;
            torch.ShadowNear = flashlight.ShadowNear;
        }
        LightGatherInputs lightIn;
        lightIn.world = &world;
        lightIn.lights = &lightBuffer;
        lightIn.atmosphere = &skyAtmosphere;
        lightIn.viewCam = playing ? gameCam : &editorCamera; // the view the point/spot lights fade by
        lightIn.skyCameraPos = skyCameraPos;
        lightIn.defaultSunDir = lightDir;
        lightIn.physicalSky = physicalSky;
        lightIn.prefabMode = editor.InPrefabMode();
        lightIn.frame = frameIndex;
        lightIn.dt = dt; // real time: the shadow fades run while paused too, like the editor camera
        // The bake's probes see every shadow at full strength. (Scene loads and camera cuts LightGather sees itself.)
        lightIn.snapShadowFades = giBakeMode;
        lightIn.torch = (torchLit || gunLit) ? &torch : nullptr;
        // Lights panel solo/mute is an editing aid only - Play renders every light (#140).
        if (!playing) lightIn.suppressed = [&](entt::entity e) { return editor.IsLightSuppressed(world, e); };
        lightGather.Gather(lightIn, frameLights);
        editor.SetShadowOverBudget(std::move(frameLights.OverBudget), frameLights.SpotBudget, frameLights.PointBudget);
    }
    ShadowFrameInputs shadowIn;
    shadowIn.world = &world;
    shadowIn.lights = &frameLights;
    shadowIn.sunShader = &shadowShader;
    shadowIn.localShader = &localShadowShader;
    shadowIn.sunMap = &shadowMap;
    shadowIn.spotMap = &spotShadowMap;
    shadowIn.pointMap = &pointShadowMap;
    shadowIn.frame = frameIndex;

    // #163 - spot/point shadows render once per frame, so they use the LOD levels of the
    // camera the user is mainly looking through (each view's draw re-applies its own).
    {
        const Camera& lodCam = playing ? *gameCam : editorCamera;
        PROFILE_SCOPE("LOD Select");
        world.ApplyLod(lodCam.Position, lodCam.ProjectionMatrix(1.0f));
    }
    // Skin every character once, here, before the first pass that draws one: the shadow maps, the SSAO
    // pre-pass and each view then read the skinned vertices instead of each re-skinning ~1M triangles in
    // its own vertex shader (#552's "skinned characters drawn in every pass"). Anything left out (a model
    // posed after this point, an editor preview) skins in the vertex shader as before.
    {
        PROFILE_SCOPE("Pre-Skin");
        PROFILE_GPU_SCOPE("Pre-Skin");
        static std::vector<Model*> s_PreSkinModels;
        s_PreSkinModels.clear();
        // no bones (StillModelCache); shared with the Animation Update gather when it ran this frame
        for (auto preSkinEntity : s_StillModels.GatherCached(world, frameIndex)) {
            if (!world.Registry.valid(preSkinEntity)) continue; // destroyed since the shared gather
            const auto* preSkinRend = world.Registry.try_get<RenderableComponent>(preSkinEntity);
            Model* preSkinModel = preSkinRend ? preSkinRend->ModelRef.get() : nullptr;
            if (!preSkinModel) continue;
            if (!world.Registry.all_of<TransformComponent>(preSkinEntity)) continue;
            if (world.Registry.any_of<InactiveTag, LodCulledTag, PoseSourceTag>(preSkinEntity)) continue; // not drawn
            if (preSkinModel->BoneCount() > 0) s_PreSkinModels.push_back(preSkinModel);
        }
        Model::PreSkin(s_PreSkinModels);
    }
    shadowFrame.RenderLocal(shadowIn); // spot and point maps (#119), once per frame

    // Physical sky: the frame's LUTs, cloud shadows and (when the sky has changed) the
    // environment capture the IBL bake below convolves. A scene without a lit directional
    // light still gets a sun in its sky, just no light from it.
    if (physicalSky) {
        if (!frameLights.SkyResolved)
            frameLights.Sky = skyAtmosphere.ResolveLighting(world.Render.Sky, glm::normalize(lightDir),
                                                     glm::vec3(1.0f, 0.95f, 0.85f) * 5.0f, 0.53f, skyCameraPos);
        if (!prevWasAtmosphere) skyAtmosphere.ForceEnvironmentCapture();
        skyAtmosphere.PrepareFrame(world.Render.Sky, frameLights.Sky, skyCameraPos);
        editor.SetSkyClock(frameLights.Sky.ClockHours, skyAtmosphere.ClockOffsetHours() != 0.0f);
    }

    // --- IBL probes (#196) — baked from the sky, NOT per frame ------------------------
    // NeedsBake() compares against the colours the probes were last baked with, so this
    // is a couple of vec3 compares on the overwhelming majority of frames and a ~1 ms
    // burst on the frame after someone drags the sky colour (or loads a scene, or
    // undoes an edit — watching the state rather than any one writer means every path
    // that can change the sky is covered without plumbing a dirty flag through the UI).
    // PR13: HDRI sky path — load/reload cubemap when path changes; bake IBL from it.
    // Procedural sky path — bake from gradient colours as before.
    if (world.Render.SkySourceMode == World::SkySource::Hdri) {
        if (!world.Render.SkyHdriPath.empty() && world.Render.SkyHdriPath != hdriCubePath) {
            PROFILE_SCOPE("HDRI Load");
            hdriCube     = Cubemap::LoadHdr(world.Render.SkyHdriPath);
            hdriCubePath = world.Render.SkyHdriPath;
            hdriNeedsBake = true; // #200 — a new file needs its own IBL, not the last one's
        }
        // NeedsBake(-1,-1,-1) is true unless BakeFromCubemap already ran this HDRI;
        // the sentinel set by BakeFromCubemap makes the check false until we switch source.
        // #108 — also rebake when the HDRI rotation changes, so lighting follows the sky.
        const float skyRot = glm::radians(world.Render.SkyRotationDegrees);
        // #277 — keep the HDRI's sun out of ambient/reflections when a directional light
        // already supplies it (Auto), so it isn't counted twice.
        const bool clampSun = world.Render.SkyHdriSun == World::HdriSunMode::Remove ||
            (world.Render.SkyHdriSun == World::HdriSunMode::Auto && frameLights.HaveDirectional);
        const float sunClamp = clampSun ? world.Render.SkyHdriSunThreshold : 0.0f;
        if (hdriCube && (hdriNeedsBake || iblProbe.NeedsBake(glm::vec3(-1.0f), glm::vec3(-1.0f)) ||
                         iblProbe.BakedRotation() != skyRot || iblProbe.BakedRadianceClamp() != sunClamp)) {
            hdriNeedsBake = false;
            PROFILE_SCOPE("IBL Bake (HDRI)");
            PROFILE_GPU_SCOPE("IBL Bake (HDRI)");
            iblProbe.BakeFromCubemap(hdriCube->Texture(), hdriCube->FaceSize(), skyRot, sunClamp);
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            glViewport(0, 0, window.GetWidth(), window.GetHeight());
            GLStateCache::Invalidate();
        }
        prevWasHdri = true;
    } else if (physicalSky) {
        if (prevWasHdri) {
            hdriCube.reset();
            hdriCubePath.clear();
        }
        prevWasHdri = false;
        // A forced capture (scene load, entering this mode) convolves at once; the periodic
        // re-captures (drifting clouds every 4 s, the sun moving, edits) are small changes,
        // so their convolution is spread over the next 12 frames instead of spiking one.
        const bool urgent = skyAtmosphere.EnvironmentDirty() &&
                            (skyAtmosphere.EnvironmentUrgent() || !iblProbe.IsValid());
        if (skyAtmosphere.EnvironmentDirty() && !urgent) {
            iblProbe.RequestAmortizedBake();
            skyAtmosphere.MarkEnvironmentBaked();
        }
        if (urgent || iblProbe.AmortizedBakeRunning()) {
            PROFILE_SCOPE("IBL Bake (Sky)");
            PROFILE_GPU_SCOPE("IBL Bake (Sky)");
            if (urgent) {
                iblProbe.BakeFromCubemap(skyAtmosphere.EnvironmentCube(), SkyAtmosphere::kEnvSize, 0.0f, 0.0f);
                skyAtmosphere.MarkEnvironmentBaked();
            } else {
                iblProbe.StepAmortizedBake(skyAtmosphere.EnvironmentCube(), SkyAtmosphere::kEnvSize, 0.0f, 0.0f);
            }
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            glViewport(0, 0, window.GetWidth(), window.GetHeight());
            GLStateCache::Invalidate();
        }
    } else {
        if (prevWasHdri) {
            // Switched back to procedural — clear hdriCube so it's reloaded if HDRI is re-selected
            hdriCube.reset();
            hdriCubePath.clear();
        }
        prevWasHdri = false;
        if (iblProbe.NeedsBake(world.Render.SkyHorizonColor, world.Render.SkyZenithColor)) {
            PROFILE_SCOPE("IBL Bake");
            PROFILE_GPU_SCOPE("IBL Bake");
            iblProbe.Bake(world.Render.SkyHorizonColor, world.Render.SkyZenithColor);
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            glViewport(0, 0, window.GetWidth(), window.GetHeight());
            GLStateCache::Invalidate();
        }
    }

    prevWasAtmosphere = physicalSky;

    // PR14: rebuild probe list from scene (cheap CPU gather, once per frame)
    {
        PROFILE_SCOPE("Probe Gather");
        probeArray.Update(world);
        probeCapture.Sync(probeArray, iblProbe.IsValid(), glfwGetTime());
        giVolumes.Update(world);
    }

    // audit #359 pass 2: the ~330-line drawScene lambda that used to live here is now
    // SceneRenderer::RenderScene. Its ~25 `[&]`-captures are gathered into this explicit
    // value once per frame (after the shadow / IBL / cluster prerequisite passes above
    // have populated the frame* state), then handed to every viewport's draw call below.
    SceneRenderInputs sceneInputs;
    sceneInputs.sky                = &sky;
    sceneInputs.skyAtmosphere      = physicalSky ? &skyAtmosphere : nullptr;
    sceneInputs.modelShader        = &modelShader;
    sceneInputs.depthShader        = &shadowShader;
    sceneInputs.clusterBuildShader = &clusterBuildShader;
    sceneInputs.clusterCullShader  = &clusterCullShader;
    sceneInputs.sunShadow          = &shadowMap;
    sceneInputs.spotShadow         = &spotShadowMap;
    sceneInputs.pointShadow        = &pointShadowMap;
    sceneInputs.iblProbe           = &iblProbe;
    sceneInputs.probeArray         = &probeArray;
    sceneInputs.giVolumes          = &giVolumes;
    sceneInputs.lightBuffer        = &lightBuffer;
    sceneInputs.clusterGrid        = &clusterGrid;
    sceneInputs.decals             = &decalSystem;
    {
        // The Place Decal / Decal Brush ghost: the real decal, drawn in the editor's own views.
        const DecalComponent* ghostComp = nullptr;
        glm::mat4 ghostWorld(1.0f);
        if (!playing && editor.DecalGhostPreview(ghostComp, ghostWorld)) decalSystem.SetGhost(*ghostComp, ghostWorld);
        else decalSystem.ClearGhost();
    }
    sceneInputs.decalCullShader    = &clusterDecalCullShader;
    sceneInputs.hdriCube           = hdriCube.get();
    sceneInputs.sunShadowsReady    = false; // set per view in ViewPipeline::DrawScene (#109)
    sceneInputs.frameLightCount    = frameLights.LightCount;
    sceneInputs.sunAngularDeg       = frameLights.SunAngularDeg;
    sceneInputs.sunShadowSoftness   = frameLights.SunShadowSoftness;
    sceneInputs.sunShadowBias       = frameLights.SunShadowBias;
    sceneInputs.sunShadowNormalBias = frameLights.SunShadowNormalBias;
    sceneInputs.spotShadowCount      = frameLights.SpotCount;
    sceneInputs.spotShadowVP         = frameLights.SpotVP;
    sceneInputs.spotShadowPos        = frameLights.SpotPos;
    sceneInputs.spotShadowFar        = frameLights.SpotFar;
    sceneInputs.spotShadowHalfTan    = frameLights.SpotHalfTan;
    sceneInputs.spotShadowBias       = frameLights.SpotBias;
    sceneInputs.spotShadowNormalBias = frameLights.SpotNormalBias;
    sceneInputs.spotShadowSoftness   = frameLights.SpotSoftness;
    sceneInputs.spotShadowWeight     = frameLights.SpotWeight;
    sceneInputs.pointShadowCount      = frameLights.PointCount;
    sceneInputs.pointShadowFar        = frameLights.PointFar;
    sceneInputs.pointShadowBias       = frameLights.PointBias;
    sceneInputs.pointShadowNormalBias = frameLights.PointNormalBias;
    sceneInputs.pointShadowSoftness   = frameLights.PointSoftness;
    sceneInputs.pointShadowWeight     = frameLights.PointWeight;
    sceneInputs.shadowsEnabled   = world.Render.ShadowsEnabled;
    sceneInputs.ssaoEnabled      = world.Render.SsaoEnabled;
    sceneInputs.postFxOff        = FKeyRow::PostFxOff(); // F8
    sceneInputs.ssaoIntensity    = world.Render.SsaoIntensity;
    sceneInputs.layerVisibleMask = frameSettings.LayerVisibleMask;
    // The Scene and Game view render paths (Renderer/ViewPipeline) and what they read this frame.
    ViewPipelineInputs viewIn;
    viewIn.world = &world;
    viewIn.window = &window;
    viewIn.editor = &editor;
    viewIn.editorCamera = &editorCamera;
    viewIn.playing = &playing;
    viewIn.playUsesPlayer = &playUsesPlayer;
    // Shift+F10: the Game view through the animation debug overlay's third-person camera (null: the game camera).
    const Camera* animViewCam = playing ? AnimDebug::Session::Get().View(*gameCam, dt) : nullptr;
    const Camera* gameViewCam = animViewCam ? animViewCam : gameCam;
    viewIn.thirdPersonView = animViewCam != nullptr && AnimDebug::Session::Get().ThirdPerson(); // (a rewound first-person view: the eye)
    viewIn.dt = dt;
    viewIn.sceneRenderer = &sceneRenderer;
    viewIn.sceneInputs = &sceneInputs;
    viewIn.shadowFrame = &shadowFrame;
    viewIn.shadowIn = &shadowIn;
    viewIn.depthShader = &shadowShader;
    viewIn.ssaoComputeShader = &ssaoComputeShader;
    viewIn.ssaoBlurShader = &ssaoBlurShader;
    viewIn.bloomThreshShader = &bloomThreshShader;
    viewIn.bloomDownsampleShader = &bloomDownsampleShader;
    viewIn.bloomUpsampleShader = &bloomUpsampleShader;
    viewIn.outlineModelShader = &outlineModelShader;
    viewIn.outlineDilateShader = &outlineDilateShader;
    viewIn.fsQuadVao = fsQuadVao;
    viewIn.tonemapper = &tonemapper;
    viewIn.debugLines = &debugLineRenderer;
    viewIn.gatherDebugLines = [gather = &debugLineGather](const World& w, bool shapes,
                                                 const std::function<bool(entt::entity)>* only,
                                                 std::vector<float>& out) { gather->Gather(w, shapes, only, out); };
    viewIn.scene = {&sceneHdr, &sceneTaa, &sceneOpaqueColor, &ssao, &bloom};
    viewIn.sceneLdr = &sceneFramebuffer;
    // --gi-tour: the Scene view at the tour's fixed size (--perf-res, default 1920x1080), whatever the hidden window's layout.
    if (opt.giTourMode) viewIn.harnessSceneSize = opt.perfResW > 0 ? glm::ivec2(opt.perfResW, opt.perfResH) : glm::ivec2(1920, 1080);
    viewIn.tintOverlay = &tintOverlay;
    viewIn.grid = &grid;
    viewIn.selectionOutline = &selectionOutline;
    // --smoke-shots with TARTARUS_SHOT_CAMERAS: review pictures, so no grid through them either.
    viewIn.harnessCleanViews = (npcTest && npcTest->WantsCleanViews()) || opt.giTourMode ||
                               (opt.smokeTestMode && !opt.smokeShotsDir.empty() && Env::IsSet(Env::Var::ShotCameras));
    viewIn.game = {&gameHdr, &gameTaa, &gameOpaqueColor, &gameSsao, &gameBloom};
    viewIn.gameLdr = &gameLdr;
    viewIn.upscaler = &upscaler;
    viewIn.viewModelFov = [&] { return firstPersonPresentation.ViewModelFov(); };
    viewIn.weaponOverlay = [&](const glm::mat4& v, const glm::mat4& p, const glm::vec3& eye, int h, bool ownerView) {
        return weaponOverlay(playing && playUsesPlayer, ownerView, v, p, eye, h);
    };
    viewIn.worldExtras = [&](const glm::mat4& v, const glm::mat4& p, const glm::vec3& eye) {
        if (playing && playUsesPlayer && gravityGunLive() && gravityGun.IsCharging())
            drawThrowArc(v, p, eye);
    };
    // No crosshair, vitals HUD or combat HUD player half (ammo, kill feed, radio subtitles, awareness chevrons) until
    // they are redesigned. The combat HUD still draws the AI debug overlay (F9, a dev tool) when it's on.
    viewIn.hud = [&](unsigned fbo, int w, int h, const glm::mat4& v, const glm::mat4& p) {
        if (playing && playUsesPlayer && (npcDirector.Active() || FKeyRow::CurrentOverlay() >= FKeyRow::OverlayNav))
            drawCombatHud(fbo, w, h, v, p);
    };

    // Reflection probe room captures (ReflectionProbeCapture): this frame's share - at most one cube face
    // rendered and one prefiltered - before any view draws, so the views see the frame's finished layers.
    if (giBakeMode && !giBakeDone) {
        PROFILE_SCOPE("GI Bake");
        if (!giBaker) {
            // Pinned (repeatable) bakes also wait for every async load and GPU upload to land, so no capture draws a
            // surface with its maps still missing (bindSlot falls back to the base colour alone).
            // 30 frames in a row with nothing in flight (a load chain can leave a one-frame gap), then a fixed frame
            // phase, so frame-counted schedules (shadow refresh turns, slot settling) line up with the passes alike.
            giBakeSettled = assets.AsyncInFlight() == 0 ? giBakeSettled + 1 : 0;
            const bool loadsSettled = !giPinClocks || (giBakeSettled >= 30 && Time::FrameCount() % 64 == 0);
            if (++giBakeWait >= 30 && iblProbe.IsValid() && !probeCapture.Busy() && loadsSettled) {
                std::cout << "--bake-gi: starting after " << giBakeWait << " frames" << std::endl;
                giBaker = std::make_unique<GIBaker>();
                GIBaker::Options bo;
                bo.Only = opt.bakeGiOnly;
                bo.PinClocks = giPinClocks;
                bo.DoorPose = opt.bakeGiDoors == "open"   ? GIBaker::Options::Doors::Open
                            : opt.bakeGiDoors == "shut"   ? GIBaker::Options::Doors::Shut
                            : opt.bakeGiDoors == "hidden" ? GIBaker::Options::Doors::Hidden
                                                          : GIBaker::Options::Doors::Start;
                bo.Emissive = Env::Float(Env::Var::GiBakeEmissive, bo.Emissive); // (a malformed value keeps the default)
                bo.Bounces = Env::Int(Env::Var::GiBakeBounces, bo.Bounces);
                bo.FaceNudge = std::max(Env::Float(Env::Var::GiBakeFaceNudge, bo.FaceNudge), 0.0f); // 0 = captured on the face, as before f8c288f1
                if (Env::Flag(Env::Var::GiBakeTrace))
                    bo.TraceShadowSet = [&] { return DescribeShadowHolders(world, lightGather); };
                if (!giBaker->Begin(world, bo)) {
                    std::cerr << "--bake-gi: " << giBaker->Error() << std::endl;
                    giBakeExit = 1;
                    giBakeDone = true;
                }
            } else if (giBakeWait > 3000) {
                std::cerr << "--bake-gi: the scene never settled" << std::endl;
                giBakeExit = 1;
                giBakeDone = true;
            }
        } else if ((giPinClocks && assets.AsyncInFlight() > 0 ? ++giBakeLateLoadFrames : 0),
                   giBaker->Step(world, giVolumes, [&](const RenderFrameContext& c) { viewPipeline.DrawScene(viewIn, c, nullptr); },
                                 [&](const glm::vec3& p) { editorCamera.Position = p; })) {
            if (giBaker->Failed()) std::cerr << "--bake-gi: " << giBaker->Error() << std::endl;
            if (giBakeLateLoadFrames > 0)
                std::cerr << "--bake-gi: WARNING, " << giBakeLateLoadFrames
                          << " frames of the bake had an asset load in flight: this bake may not be repeatable" << std::endl;
            giBakeExit = giBaker->Failed() ? 1 : 0;
            giBakeDone = true;
        }
        if (giBakeDone) {
            exitApproved = true;
            window.SetShouldClose(true);
        }
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glViewport(0, 0, window.GetWidth(), window.GetHeight());
        GLStateCache::Invalidate();
    }
    if (probeCapture.Busy()) {
        PROFILE_SCOPE("Probe Capture");
        PROFILE_GPU_SCOPE("Probe Capture");
        probeCapture.Step(iblProbe, probeArray, [&](const RenderFrameContext& c) { viewPipeline.DrawScene(viewIn, c, nullptr); });
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glViewport(0, 0, window.GetWidth(), window.GetHeight());
        GLStateCache::Invalidate();
    }

    // --- Scene tab (editor viewport) offscreen pass -----------------------------------
    // Rendered into its own framebuffer rather than straight into the backbuffer, then
    // displayed via ImGui::Image inside the "Scene" window (see
    // EditorLayer::SetSceneTexture's comment for why the old raw-GL-underneath technique
    // broke once Scene became a real, named, tabbed window). Rendered whenever editing,
    // regardless of whether Scene or Game is the currently active tab — cheap enough not
    // to bother skipping, and keeps this block's shape identical to the Game View pass
    // just below it. Runs during in-panel play too — the Scene tab stays live then.
    // Scene and Game are tabs in the same dock node - at most one is visible at a time, so
    // skip this render entirely when the Scene tab isn't the one showing (#172). Halves
    // per-frame render cost in the common case (editing in one tab or the other).
    // (The combat bench measures the game alone: no Scene view beside it.)
    // The unified viewport's Scene <-> Game move: advance the dissolve and glide the editor
    // camera before it renders (EditorLayer_ViewportMode.cpp).
    editor.UpdateViewFade(editorCamera, *gameCam, playing);
    if ((editorUIVisible && editor.SceneImageWanted() && !(opt.perfBenchMode && npcTest)) ||
        (npcTest && playing && !(opt.perfBenchMode && npcTest && opt.smokeShotsDir.empty()))) {
        viewPipeline.RenderSceneView(viewIn); // Renderer/ViewPipeline
    }

    {
        PROFILE_SCOPE("Editor UI Build");
        // While the game owns input, the editor viewport's own picking / gizmo keys
        // stand down (a shoot-click or strafe key shouldn't also poke the editor).
        editor.SetGameInputActive(gameHasInput);
        if (editorShot.Active()) editorShot.BeforeUi(editor, world);
        if (editorUIVisible) { PROFILE_SCOPE("UI Editor Draw"); editor.Draw(world, assets, editorCamera, dt); }
        else if (playing && devKeys) editor.DrawPlayModeOverlays(world); // #185 — physics panel + HUD over maximized play
        // F6 Nav while editing: the navmesh this scene baked in its last Play (Library/NavCache/scene_<name>_<path hash>.txt names
        // it), its edges drawn over the Scene view. The physics scene the navmesh is built from only exists in Play.
        {
            static std::string navRecorded;
            const bool wantNav = !playing && editorUIVisible && FKeyRow::CurrentOverlay() == FKeyRow::OverlayNav;
            const bool recordNav = playing && npcDirector.Started() && !npcDirector.NavCachePath().empty() && navRecorded.empty();
            // (the note's path is only built on the frames that need it: an editor frame allocates nothing here)
            static std::string navNote;
            if (wantNav || recordNav) {
                // Named by the scene's file, not just its title: two "Hallway" scenes in different folders, or two
                // unsaved scenes, used to share one note and draw each other's navmesh. An unsaved scene has none.
                const std::string& sceneFile = editor.CurrentScenePath();
                if (sceneFile.empty()) navNote.clear();
                else {
                    std::uint64_t h = 1469598103934665603ull;
                    for (char ch : ProjectPaths::Relativize(sceneFile))
                        h = (h ^ (unsigned char)(ch == '\\' ? '/' : std::tolower((unsigned char)ch))) * 1099511628211ull;
                    char tag[20];
                    std::snprintf(tag, sizeof(tag), "_%08llx", (unsigned long long)(h & 0xffffffffull));
                    navNote = ProjectPaths::Resolve("Library/NavCache/scene_" + editor.SceneTitle() + tag + ".txt");
                }
            }
            if (recordNav) {
                if (!navNote.empty())
                    std::ofstream(std::filesystem::u8path(navNote)) << npcDirector.NavCachePath() << std::endl << npcDirector.NavHash() << std::endl;
                navRecorded = navNote.empty() ? std::string("(unsaved scene)") : navNote; // once per Play either way
            }
            if (!playing) navRecorded.clear();
            static NavMesh editNav;
            static std::vector<NavMesh::Edge> editNavEdges;
            static std::string editNavFor;
            static bool editNavLoaded = false;
            if (!wantNav) editNavLoaded = false;
            else if (!editNavLoaded || editNavFor != navNote) {
                editNavLoaded = true;
                editNavFor = navNote;
                editNavEdges.clear();
                std::string cachePath;
                unsigned long long hash = 0;
                if (!navNote.empty()) {
                    std::ifstream in(std::filesystem::u8path(navNote));
                    if (in && std::getline(in, cachePath) && (in >> hash) && editNav.Load(cachePath, hash)) editNav.BoundaryEdges(editNavEdges);
                }
                if (editNavEdges.empty())
                    FKeyRow::Show("F6", "Nav", navNote.empty() ? "Save the scene, then Play once to bake its navmesh"
                                                               : "Play once to bake this scene's navmesh");
            }
            if (wantNav && !editNavEdges.empty() && editor.ViewportSize().x > 1.0f && editor.ViewportSize().y > 1.0f) {
                const glm::vec2 vpPos = editor.ViewportPos(), vpSize = editor.ViewportSize();
                const glm::mat4 vp = editorCamera.ProjectionMatrix(vpSize.x / vpSize.y) * editorCamera.ViewMatrix();
                ImDrawList* dl = ImGui::GetForegroundDrawList();
                dl->PushClipRect(ImVec2(vpPos.x, vpPos.y), ImVec2(vpPos.x + vpSize.x, vpPos.y + vpSize.y), true);
                auto toScreen = [&](const glm::vec3& w, ImVec2& out) {
                    const glm::vec4 c = vp * glm::vec4(w, 1.0f);
                    if (c.w < 0.05f) return false;
                    out = ImVec2(vpPos.x + (c.x / c.w * 0.5f + 0.5f) * vpSize.x, vpPos.y + (1.0f - (c.y / c.w * 0.5f + 0.5f)) * vpSize.y);
                    return true;
                };
                const ImU32 col = IM_COL32(90, 255, 115, 215);
                for (const NavMesh::Edge& e : editNavEdges) {
                    ImVec2 a, b;
                    if (toScreen(e.A + glm::vec3(0.0f, 0.05f, 0.0f), a) && toScreen(e.B + glm::vec3(0.0f, 0.05f, 0.0f), b)) dl->AddLine(a, b, col, 1.5f);
                }
                dl->PopClipRect();
            }
        }
        {   // The F-row's pill, over the view the keys are acting on: the game in Play, else the Scene view.
            const ImGuiViewport* mvp = ImGui::GetMainViewport();
            ImVec2 pMin = mvp->Pos, pMax(mvp->Pos.x + mvp->Size.x, mvp->Pos.y + mvp->Size.y);
            const bool overGame = playing && (!editorUIVisible || gameView.GetViewImageSize().x > 0.0f);
            if (editorUIVisible && playing && gameView.GetViewImageSize().x > 0.0f) {
                pMin = gameView.GetViewImagePos();
                pMax = ImVec2(pMin.x + gameView.GetViewImageSize().x, pMin.y + gameView.GetViewImageSize().y);
            } else if (editorUIVisible && editor.ViewportSize().x > 0.0f) {
                pMin = ImVec2(editor.ViewportPos().x, editor.ViewportPos().y);
                pMax = ImVec2(pMin.x + editor.ViewportSize().x, pMin.y + editor.ViewportSize().y);
            }
            if (overGame) AnimDebug::Session::Get().Draw(pMin, pMax); // F10, over the game (under the F-row's pill)
            FKeyRow::Draw(pMin, pMax);
        }
        if (playing && devKeys && playUsesPlayer && devPanel.Open) {
            DevPanel::Context ctx;
            ctx.WorldPtr = &world;
            ctx.Assets = &assets;
            ctx.Npcs = npcDirector.Active() ? &npcDirector : nullptr; // (no dummies: the panel without their buttons)
            ctx.Vitals = &playerVitals;
            ctx.Weapon = &firstPersonPresentation;
            ctx.BloodLab = &bloodLab.Open;
            devPanel.Draw(ctx); // the F8 Dev panel (an ImGui window over docked or maximized play)
        }
        if (playing && devKeys && playUsesPlayer && bloodLab.Open) {
            BloodLab::Stats st;
            st.Sprays = (int)bloodFx.Sprays().size();
            st.Stains = (int)bloodFx.Decals().size();
            st.Splats = (int)bloodFx.Splats().size();
            st.Sprites = (int)fxSprites.Live().size();
            st.Holes = (int)bulletHoles.Size();
            for (const Profiler::Entry& e : Profiler::GetLastFrameGpu()) {
                if (e.Name == "Blood Sprays") st.SprayMs = e.Milliseconds;
                if (e.Name == "Blood Decals") st.DecalMs = e.Milliseconds;
                if (e.Name == "FX Sprites") st.SpriteMs = e.Milliseconds;
            }
            st.BloodData = BloodRenderer::Get().Loaded();
            st.KnifeData = KnifeFxLibrary::Get().Loaded();
            bloodLab.Draw(bloodFx, st);
        }
        // One coalesced, atomic prefs write per frame for however many preference
        // controls changed this frame (audit CPP-206 / PERF-211).
        EditorSettings::Flush();
        // The reloadable editor module (Stats HUD, toolbar strip + menus) reads live
        // editor / world / assets / camera state through EditorModuleHostAPI; hand it
        // this frame's pointers first.
        editorModule.SetFrameContext(&editor, &world, &assets, &editorCamera);
        if (devKeys) editorModule.Draw(editorUIVisible, dt);
        editorShot.DrawPreviewWindows();

        // Staged-undo cleanup + selection-history recording (#38/#236 R2): must run after
        // every module panel (Inspector, Hierarchy, Asset Browser, Console) has had its
        // chance to act this frame — those are all drawn inside editorModule.Draw() above,
        // not inside editor.Draw(). See EditorLayer::PostModuleDraw()'s comment.
        { PROFILE_SCOPE("UI Post Module"); editor.PostModuleDraw(world); }

        // Eyedropper (#236 R2): a colour field armed EditorLayer's viewport eyedropper
        // and HandleViewportPicking just captured a click. Read that one pixel off the
        // LDR (tonemapped) scene FBO — still holding this frame's image — and hand the
        // colour back.
        if (float ex, ey; editor.ConsumeEyedropperSample(ex, ey)) {
            const int fbW = (int)editor.ViewportSize().x;
            const int fbH = (int)editor.ViewportSize().y;
            const int px = (int)(ex + 0.5f);
            const int py = (int)(fbH - 1 - ey);       // GL sample origin is bottom-left
            if (px >= 0 && px < fbW && py >= 0 && py < fbH) {
                glBindFramebuffer(GL_READ_FRAMEBUFFER, sceneFramebuffer.Handle());
                unsigned char rgba[4] = {0, 0, 0, 255};
                glReadPixels(px, py, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
                glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
                GLStateCache::Invalidate();
                editor.ApplyEyedropperSample(glm::vec3(rgba[0], rgba[1], rgba[2]) / 255.0f);
            } else {
                editor.CancelEyedropper();
            }
        }
    }

    // The OS title bar is gone — the toolbar's empty area is the window drag handle.
    // Report it to the Window so its WM_NCHITTEST can hand that region to Windows as the
    // caption (drag + Aero-snap + double-click maximize). False whenever the editor UI is
    // hidden (maximized play) so the game view never becomes draggable.
    window.SetTitleBarDragActive(editorUIVisible && editor.WantsWindowDrag());

    // Undo/Redo/Save, Play/Stop/Pause/Step/Restore, and the panel-toggle/
    // notification cluster all live in this one floating action bar now, centered over
    // whichever of Scene/Game is on screen — drawn unconditionally, not just during
    // maximized play (the toolbar's old Zone B icon row is gone; see
    // EditorModuleToolbar.cpp's file comment).
    if (!playerMode) editor.DrawViewportActionBar(world, assets, playing, playMaximized, paused);
    if (editor.ConsumePlayStopRequest()) togglePlay();
    if (editor.ConsumeMaximizeToggleRequest()) setMaximized(!playMaximized, true);

    // The Game View toolbar's Fullscreen button and "Maximize on Play" both just emit a
    // request (GameViewPanel deliberately doesn't touch Window/GLFW itself) — fulfill it
    // here, once per frame, regardless of whether the Game panel was even drawn this
    // frame (a Play Mode transition can request a change with no ImGui content at all).
    bool wantFullscreen;
    if (gameView.ConsumeFullscreenRequest(wantFullscreen)) {
        window.SetFullscreen(wantFullscreen);
    }

    // Window > Game menu entry (#4 item 5) — same request/consume shape as the fullscreen
    // toggle above, since GameViewPanel is owned here, not by EditorLayer. Refresh the
    // cached open state every frame so the menu checkbox reads live, then fulfill whatever
    // the menu item requested last frame.
    {
        int req = editor.ConsumeGameViewOpenRequest();
        if (req >= 0) gameView.SetWindowOpen(req != 0);
        editor.SetGameViewOpenState(gameView.IsWindowOpen());
    }

    // --- Game View offscreen pass -----------------------------------------------------
    // Rendered whenever the Game panel is actually the visible tab (Scene and Game share
    // one dock node, so only one of them is ever showing - #172) or maximized play has a
    // locked, non-Free aspect/resolution selected (so the letterboxed blit further down
    // has a source). Free-Aspect maximized play never needs this — the normal full-window
    // pass below already IS a free-aspect render, so skip the extra work entirely.
    bool playMaxLocked = playMaximized && gameView.GetCurrentPreset().Mode != AspectRatioMode::FreeAspect;
    // --perf-bench --smoke-shots <dir>: one picture of maximized play (its 400th frame), to check what was
    // measured. Locked aspect reads the Game view's target, Free Aspect the back buffer before the UI.
    static int perfMaxFrames = 0;
    static std::string perfMaxScene; // the count starts over for each scene of the run
    const auto perfMaxShot = [&](unsigned fbo, int w, int h) {
        if (!opt.perfBenchMode || opt.smokeShotsDir.empty()) return;
        if (smoke.CurrentPath() != perfMaxScene) {
            perfMaxScene = smoke.CurrentPath();
            perfMaxFrames = 0;
        }
        if (outfitHold) return; // an outfit change is still loading: not counted
        if (++perfMaxFrames != 400) return;
        std::vector<unsigned char> px = FrameCapture::GrabTopDown(fbo, w, h);
        for (size_t i = 3; i < px.size(); i += 4) px[i] = 255;
        FrameCapture::WritePngTo(opt.smokeShotsDir, std::filesystem::path(smoke.CurrentPath()).stem().string() + "_playmax", w, h, px);
    };
    bool gameTabVisible = editorUIVisible && gameView.IsVisible();
    GameViewStats gameViewStats{};
    // NPC_TEST_RECORD: the Game view renders (and is recorded) every Play frame whether or not its tab is showing. Gated on
    // the tab alone, the mmplayer recording caught 152 of ~4000 frames (Phase 4): the tab reported hidden most of the run.
    // The size is the last one the tab had, so every recorded frame is the same size.
    const bool recordingGame = npcTest && playing && !npcTest->RecordDir().empty();
    // The scene Camera the Game view previews through while editing, looked up once for the frame (the view's render
    // and both of its UI calls below; nothing between them edits the scene).
    const entt::entity editSceneCamera = playing ? entt::null : FindActiveSceneCamera(world);
    if (gameTabVisible || playMaxLocked || recordingGame) {
        PROFILE_SCOPE("Game View Render");
        PROFILE_GPU_SCOPE("Game View Render");
        ImVec2 available = gameTabVisible ? gameView.GetLastAvailableRegion() : ImVec2(0.0f, 0.0f);
        static ImVec2 recordSize(0.0f, 0.0f);
        if (recordingGame) {
            if (available.x >= 1.0f && available.y >= 1.0f) recordSize = available;
            else if (recordSize.x >= 1.0f && recordSize.y >= 1.0f) available = recordSize;
            else available = recordSize = ImVec2(1280.0f, 720.0f);
        }
        if (available.x < 1.0f || available.y < 1.0f) {
            available = ImVec2((float)window.GetWidth(), (float)window.GetHeight());
        }

        int gvWidth, gvHeight;
        gameView.ComputeTargetSize(available, gvWidth, gvHeight);
        gameView.GetFramebuffer().Resize(gvWidth, gvHeight);
        int gvRw, gvRh; // internal 3D resolution
        // An exact resolution picked in the Game view renders at exactly that size: under the
        // Game render resolution cap, 1440p or 4K was 1080p upscaled, so picking it changed nothing.
        const bool exactRes = gameView.GetCurrentPreset().Mode == AspectRatioMode::FixedResolution;
        Upscaler::InternalSize(gvWidth, gvHeight, exactRes ? 0 : EditorSettings::Get().RenderHeight, gvRw, gvRh);

        float gvAspect = (float)gvWidth / (float)gvHeight;
        glm::mat4 gvView, gvProj;
        glm::vec3 gvEye;
        // While editing, render through a placed Camera entity if the scene has one, so
        // the Game panel previews the framed shot (#36 B10). In Play, gameCam already is
        // the right camera (#165: the player, or the scene Camera mirrored into it).
        const entt::entity sceneCamEnt = editSceneCamera;
        if (sceneCamEnt != entt::null) {
            const auto& cc = world.Registry.get<CameraComponent>(sceneCamEnt);
            glm::mat4 camModel = world.ComposeWorldTransform(sceneCamEnt);
            gvView = glm::inverse(camModel);
            // #202 - through MakePerspective, not glm directly: these are raw component
            // values and gvAspect comes from a viewport that can collapse to zero pixels.
            gvProj = MakePerspective(cc.FovDegrees, gvAspect, cc.NearPlane, cc.FarPlane);
            gvEye = glm::vec3(camModel[3]);
        } else {
            gvView = gameViewCam->ViewMatrix();
            gvProj = gameViewCam->ProjectionMatrix(gvAspect);
            gvEye = gameViewCam->Position;
        }
        EditorLayer::RenderStats gvRenderStats;
        viewPipeline.RenderGameFrame(viewIn, gvView, gvProj, gvEye, gvRw, gvRh, gameView.GetFramebuffer().Handle(), gvWidth, gvHeight,
                                         /*overlayInPlayOnly=*/true, gvRenderStats);
        // With the Scene view hidden (the Game tab in front), the Game view is the frame on
        // screen: the Statistics panel reports it, so it agrees with the Game view's overlay.
        if (!editor.SceneImageWanted()) editor.SetRenderStats(gvRenderStats);
        if (playMaxLocked) perfMaxShot(gameView.GetFramebuffer().Handle(), gvWidth, gvHeight);
        // --npc-test --smoke-shots <dir>: the Scene view on the left beside the Game view, as the editor is laid out.
        const std::string harnessShot = npcTest ? npcTest->ShotName() : std::string();
        if (npcTest && !opt.smokeShotsDir.empty() && !harnessShot.empty()) {
            std::vector<unsigned char> game = FrameCapture::GrabTopDown(gameView.GetFramebuffer().Handle(), gvWidth, gvHeight);
            int outW = gvWidth, outH = gvHeight;
            std::vector<unsigned char> image = std::move(game);
            if (sceneFramebuffer.IsValid()) {
                const int sw = sceneFramebuffer.Width(), sh = sceneFramebuffer.Height();
                std::vector<unsigned char> scene = FrameCapture::GrabTopDown(sceneFramebuffer.Handle(), sw, sh);
                outW = sw + 8 + gvWidth;
                outH = std::max(sh, gvHeight);
                std::vector<unsigned char> both((size_t)outW * outH * 4, 0);
                for (size_t i = 3; i < both.size(); i += 4) both[i] = 255;
                for (int y = 0; y < sh; ++y)
                    std::memcpy(&both[((size_t)y * outW) * 4], &scene[(size_t)y * sw * 4], (size_t)sw * 4);
                for (int y = 0; y < gvHeight; ++y)
                    std::memcpy(&both[((size_t)y * outW + sw + 8) * 4], &image[(size_t)y * gvWidth * 4], (size_t)gvWidth * 4);
                image = std::move(both);
            }
            FrameCapture::WritePngTo(opt.smokeShotsDir, harnessShot, outW, outH, image);
        }
        // NPC_TEST_RECORD=<dir>: both views every other frame (30 fps of the fixed 60 Hz), for a video.
        const std::string recordDir = npcTest ? npcTest->RecordDir() : std::string();
        if (npcTest && playing && !recordDir.empty() && npcTest->RecordsThisFrame()) {
            static int recordFrame = 0;
            const int recordStep = npcTest->RecordStep();
            if ((recordFrame++ % recordStep) == 0) {
                std::error_code ec;
                std::filesystem::create_directories(recordDir, ec);
                auto save = [&](unsigned fbo, int w, int h, const char* stem) {
                    glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo);
                    std::vector<unsigned char> px = FrameCapture::GrabRegion(0, 0, w, h);
                    stbi_flip_vertically_on_write(1);
                    char name[64];
                    std::snprintf(name, sizeof name, "%s_%05d.jpg", stem, recordFrame / recordStep);
                    stbi_write_jpg((std::filesystem::path(recordDir) / name).string().c_str(), w, h, 4, px.data(), 92);
                    stbi_flip_vertically_on_write(0);
                };
                save(gameView.GetFramebuffer().Handle(), gvWidth, gvHeight, "game");
                if (sceneFramebuffer.IsValid()) save(sceneFramebuffer.Handle(), sceneFramebuffer.Width(), sceneFramebuffer.Height(), "scene");
                glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
            }
        }
        Framebuffer::BindDefault(window.GetWidth(), window.GetHeight());

        // #143: exponentially smoothed (same 0.92/0.08 blend as the Scene view's status
        // bar) so the readout is legible instead of jittering with every frame's 1/dt.
        // Kept here rather than reusing EditorLayer's, which isn't updated during
        // maximized play - exactly when this overlay is most visible.
        // With the editor UI up, the same smoothed figure the Statistics panel shows.
        static float smoothedMs = 16.6f;
        smoothedMs = smoothedMs * 0.92f + Time::RealDeltaTime() * 1000.0f * 0.08f;
        if (editorUIVisible && editor.SmoothedFrameMs() > 0.0001f) smoothedMs = editor.SmoothedFrameMs();
        gameViewStats.FPS = smoothedMs > 0.0001f ? (int)(1000.0f / smoothedMs + 0.5f) : 0;
        gameViewStats.FrameMs = smoothedMs;
        gameViewStats.DrawCalls = gvRenderStats.DrawCalls;
        gameViewStats.Triangles = gvRenderStats.Triangles;
        gameViewStats.Vertices = gvRenderStats.Vertices;
        {
            // Camera readout for the overlay: position + yaw/pitch of the view actually rendered.
            const glm::vec3 f = -glm::vec3(glm::inverse(gvView)[2]);
            gameViewStats.CamPos[0] = gvEye.x; gameViewStats.CamPos[1] = gvEye.y; gameViewStats.CamPos[2] = gvEye.z;
            gameViewStats.CamYaw = glm::degrees(std::atan2(f.z, f.x));
            gameViewStats.CamPitch = glm::degrees(std::asin(glm::clamp(f.y, -1.0f, 1.0f)));
        }
    }
    // Drawn only while the editor UI is up — maximized play has no docked panels (see
    // editor.Draw() above), and its FBO pass already rendered this frame's real output.
    if (editorUIVisible) {
        // Window > Game / the tab's own X (#69 QA) — RenderUI must not run once closed:
        // ImGui::Begin("Game", &m_WindowOpen, ...) shows the window regardless of the bool
        // it was handed, it only ever WRITES false into it when the user clicks the tab's
        // X. Calling RenderUI unconditionally every frame therefore made the close a no-op
        // (the window popped right back up next frame) with no way to notice it had ever
        // "closed". Skipping the call here is the other half SetWindowOpen was missing.
        if (gameView.IsWindowOpen()) {
            PROFILE_SCOPE("Game View UI");
            // Scene/Game go unsubmitted whenever play is maximized - reapplying Game's dock
            // assignment right before its Begin() (inside RenderUI) guards against ImGui
            // failing to remember it across that gap and popping it out into its own floating
            // window (observed after a maximize/restore cycle). ImGuiCond_Appearing makes
            // this a no-op once Game is being submitted continuously, so it never fights a
            // manual re-dock the user did.
            // Popped out (Window > Game): its own floating window, first shown at a useful
            // size; dock it anywhere from there.
            ImGui::SetNextWindowSize(ImVec2(960.0f, 600.0f), ImGuiCond_FirstUseEver);
            // Torn off the viewport header by a drag: appear under the cursor, undocked, and
            // keep following it as a window drag, so the dock targets show and it lands
            // wherever it's dropped.
            const bool tearOff = editor.ConsumeGameTearOff();
            if (tearOff) {
                const ImVec2 m = ImGui::GetIO().MousePos;
                ImGui::SetNextWindowDockID(0, ImGuiCond_Always);
                ImGui::SetNextWindowPos(ImVec2(m.x - 80.0f, m.y - 10.0f), ImGuiCond_Always);
            }
            gameView.RenderUI(&gameViewStats, window.IsFullscreen(), playing, gameInputEngaged,
                              /*noSceneCamera=*/!playing && editSceneCamera == entt::null);
            if (tearOff && ImGui::IsMouseDown(ImGuiMouseButton_Left))
                if (ImGuiWindow* gw = ImGui::FindWindowByName(EditorPanels::Game)) ImGui::StartMouseMovingWindow(gw);
            if (weaponLab) weaponLab->DrawPanel(&firstPersonPresentation, playing);
        } else if (!editor.GameImageWanted()) {
            gameView.NotifyClosed();
        }
        // What the embedded view draws next frame (it runs inside editor.Draw, before this
        // frame's game render).
        gameView.SetFrameState(gameViewStats, playing, gameInputEngaged,
                               /*noSceneCamera=*/!playing && editSceneCamera == entt::null);
        // Click inside the running Game view (while it doesn't yet own input) captures
        // the cursor for the player. Esc / Stop release it (handled above / in stopPlay). Not in a smoke / npc /
        // perf run: its input is scripted (Input::SetIgnoreDevices), so a click there would only trap the cursor.
        // (Not while F10's rewind is up: a click there drags the timelines or orbits the camera.)
        if (playing && !playMaximized && gameView.ConsumeEngageClick() && !opt.smokeTestMode && !AnimDebug::Session::Get().Scrubbing()) {
            gameInputEngaged = true;
            setPlayCursorLocked(true);
        }

        // Called here, after BOTH Scene's and Game's Begin() calls have run this frame,
        // deliberately - a maximize/restore or Play/Stop makes them "reappear" the same
        // frame, and ImGui's reappear-in-a-tab-bar handling otherwise leaves whichever
        // it processed LAST (Game, after Scene) as the active tab if this ran earlier.
        editor.ApplyPendingViewportTabFocus();
    }

    // Maximized play's actual on-screen output — the editor path never reaches here: the
    // Scene tab already rendered (and displayed, via ImGui::Image) its own content above,
    // and the Game tab (if active) already did too via RenderUI() just above.
    if (playMaxLocked) {
        // A locked, non-Free Game View aspect/resolution is selected — the pass above
        // already rendered this frame's real output into gameView's framebuffer; blit it
        // in, letterboxed, instead of re-rendering the whole scene a second time.
        glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

        Framebuffer& gvFramebuffer = gameView.GetFramebuffer();
        ImVec2 windowSize((float)window.GetWidth(), (float)window.GetHeight());
        ResolutionManager::LetterboxRect blitRect = ResolutionManager::CalculateLetterboxRect(
            windowSize, (float)gvFramebuffer.Width() / (float)gvFramebuffer.Height());

        // CalculateLetterboxRect's Offset is a top-left-origin centering offset, but
        // glBlitFramebuffer's dest rect is bottom-left-origin like everything else in
        // GL — no conversion needed here specifically because centering is symmetric:
        // the gap above the image equals the gap below it, so the same offset value is
        // correct measured from either edge.
        glBindFramebuffer(GL_READ_FRAMEBUFFER, gvFramebuffer.Handle());
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
        glBlitFramebuffer(0, 0, gvFramebuffer.Width(), gvFramebuffer.Height(),
            (int)blitRect.Offset.x, (int)blitRect.Offset.y,
            (int)(blitRect.Offset.x + blitRect.Size.x), (int)(blitRect.Offset.y + blitRect.Size.y),
            GL_COLOR_BUFFER_BIT, GL_LINEAR);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
    } else if (playMaximized) {
        PROFILE_SCOPE("Game View Render");
        PROFILE_GPU_SCOPE("Game View Render");
        // Free-Aspect maximized play: render the scene into the HDR target at the
        // window's native aspect, then tonemap straight onto the backbuffer.
        int mw = window.GetWidth(), mh = window.GetHeight();
        int mRw, mRh; // internal 3D resolution
        Upscaler::InternalSize(mw, mh, EditorSettings::Get().RenderHeight, mRw, mRh);
        float aspect = (float)mw / (float)mh;
        glm::mat4 view = gameViewCam->ViewMatrix();
        glm::mat4 proj = gameViewCam->ProjectionMatrix(aspect);
        EditorLayer::RenderStats stats;
        viewPipeline.RenderGameFrame(viewIn, view, proj, gameViewCam->Position, mRw, mRh, 0, mw, mh, /*overlayInPlayOnly=*/false, stats);
        editor.SetRenderStats(stats);
        perfMaxShot(0, mw, mh);
    }

    {
        PROFILE_SCOPE("ImGui Render");
        PROFILE_GPU_SCOPE("ImGui Render");
        MotionDemo::DrawCursor(); // the motion demo's drawn pointer
        editor.EndFrame(); // flushes the ImGui frame (empty when not in editor mode)
        GLRetire::Flush(); // the textures render targets replaced this frame: ImGui has drawn with them now
    }
    // Dear ImGui's OpenGL3 backend just made its own raw glUseProgram/glBindTexture
    // calls inside EndFrame() above, bypassing GLStateCache entirely - without this,
    // the cache would start next frame still believing whatever program/texture THIS
    // frame's 3D pass last bound is still active, and wrongly skip the real rebind.
    GLStateCache::Invalidate();

    // Act on the "Save changes?" modal's outcome (see the exit-flow comment above).
    switch (editor.TakeExitDecision()) {
        case EditorLayer::ExitDecision::SaveAndExit:
            // Saving is refused mid-Play (the live world is play state) — revert to the
            // edit-mode snapshot first, exactly like pressing Stop.
            if (playing) stopPlay();
            // #86 / #88 — only close once the save actually landed. A failed write (or a
            // cancelled Save As for an untitled scene) keeps the editor open with the
            // changes still dirty; the failure is logged and toasted by DoSave.
            if (editor.SaveScripts() && (!editor.IsDirty() || editor.SaveScene(world, assets))) {
                exitApproved = true;
                window.SetShouldClose(true);
            }
            break;
        case EditorLayer::ExitDecision::DiscardAndExit:
            editor.DiscardScripts();
            exitApproved = true;
            window.SetShouldClose(true);
            break;
        case EditorLayer::ExitDecision::None:
            break;
    }

    // F12's screenshot: the Game view's framebuffer when the tab is up in the editor (rendered this frame), else the
    // whole window (maximized Play draws the game straight to it). Read back here, like --editor-shot below.
    if (screenshotPending) {
        screenshotPending = false;
        Framebuffer& shotFb = gameView.GetFramebuffer();
        const bool shotFromGame = editorUIVisible && gameView.IsVisible() && shotFb.IsValid() &&
                                  shotFb.Width() > 0 && shotFb.Height() > 0;
        int shotW = shotFb.Width(), shotH = shotFb.Height();
        if (!shotFromGame) glfwGetFramebufferSize(window.Handle(), &shotW, &shotH);
        if (shotW > 0 && shotH > 0) {
            std::vector<unsigned char> shotPx = FrameCapture::GrabTopDown(shotFromGame ? shotFb.Handle() : 0u, shotW, shotH);
            for (size_t i = 3; i < shotPx.size(); i += 4) shotPx[i] = 255; // the see-through window's alpha isn't the picture's
            const std::string& shotScenePath = editor.CurrentScenePath();
            const std::string shotScene = shotScenePath.empty() ? std::string("Untitled")
                                                                : std::filesystem::path(shotScenePath).stem().string();
            char shotStamp[32] = {};
            const std::time_t shotTime = std::time(nullptr);
            std::strftime(shotStamp, sizeof(shotStamp), "%Y%m%d_%H%M%S", std::localtime(&shotTime));
            const std::string shotOut =
                FrameCapture::WritePngTo(ProjectPaths::Resolve("screenshots"), shotScene + "_" + shotStamp, shotW, shotH, shotPx);
            Log::Info("Screenshot saved: " + ProjectPaths::Relativize(shotOut));
            EditorSound::Play(EditorSound::Event::Screenshot);
        }
    }
    {
        editorShot.AfterFrame(window, exitApproved);
        editor.SetHideOverlaysThisFrame(false);
    }
    // --editor-tests: a Shot() step's capture of this finished frame.
    if (opt.editorTestsMode) {
        int fbW = 0, fbH = 0;
        glfwGetFramebufferSize(window.Handle(), &fbW, &fbH);
        EditorUiTests::AfterFrame(fbW, fbH);
    }

    // A see-through window shows the desktop only behind the editor's own glass: maximized
    // Play, or any theme but Black Glass, presents fully opaque whatever alpha it wrote.
    if (window.SeeThrough() && (playMaximized || !editor.DesktopShowsThrough())) {
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glDisable(GL_SCISSOR_TEST);
        glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_TRUE);
        glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        GLStateCache::Invalidate();
    }
    if (MotionDemo::Recording()) {
        int w = 0, h = 0;
        glfwGetFramebufferSize(window.Handle(), &w, &h);
        MotionDemo::CaptureFrame(w, h);
    }
    lastFrameWorkMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - frameWorkStart).count();
    Profiler::EndGpuFrame(); // the frame's last GPU command before the present: the GPU half's end (G-0)
    {
        PROFILE_SCOPE("Swap Buffers");
        // A smoke-harness run (smoke, perf-bench, npc-test) in a window that never shows (KeepsWindowHidden):
        // presenting a hidden window took NVIDIA's slow path, ~2.7 ms a frame with the GPU idle and the CPU blocked
        // (the Forest's play-max read 14.2 ms hidden, 11.6 ms on screen; a 21600-frame npc test ran about a minute
        // longer). Nothing is on screen to present, so pace like a swap chain instead: a fence a frame, and wait for
        // the one kHiddenFramesAhead frames back. Not for --editor-tests: its steps count frames while camera glides
        // run on real time, and unthrottled frames timed 7 of them out; it keeps presenting, as it always has.
        if (hiddenRun && opt.smokeTestMode) {
            constexpr int kHiddenFramesAhead = 2;
            static GLsync s_Pace[kHiddenFramesAhead] = {};
            static int s_PaceAt = 0;
            if (GLsync old = s_Pace[s_PaceAt]) {
                // The GPU finishing the frame kHiddenFramesAhead back. A long one is GPU-side (the GPU still busy with
                // that frame, or the driver holding it); logged with how it ended, since a hidden run has no present.
                PROFILE_SCOPE("Pace Wait");
                const auto waitStart = std::chrono::steady_clock::now();
                const GLenum waited = glClientWaitSync(old, GL_SYNC_FLUSH_COMMANDS_BIT, 1000000000ull); // at most 1 s
                const double waitMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - waitStart).count();
                if (waitMs > 50.0)
                    Log::Info("Hidden pacing: frame " + std::to_string(frameIndex) + " waited " + std::to_string((int)waitMs) +
                              " ms for the GPU (" + (waited == GL_TIMEOUT_EXPIRED ? "timed out" : waited == GL_WAIT_FAILED ? "failed" : "done") + ")");
                glDeleteSync(old);
            }
            s_Pace[s_PaceAt] = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
            s_PaceAt = (s_PaceAt + 1) % kHiddenFramesAhead;
            PROFILE_SCOPE("Pace Flush"); // hands the frame to the driver; it can block when the driver's queue is full
            glFlush();
        } else {
            window.SwapBuffers();
        }
    }
    {
        // The upload rings recycle by frame age (no fences: each one waited for NVIDIA's driver thread).
        PROFILE_SCOPE("Upload Fences");
        UploadStaging::EndFrame();
        InstanceBuffer::EndFrame();
    }
    // Software frame cap. Runs whatever the VSync mode is, but it's really for VSync Off
    // (with VSync On the driver already blocks in SwapBuffers). 0 = uncapped.
    // #143: in the background and not playing, hold to the (lower) Background FPS too.
    // TARTARUS_UNLOCKED_FPS: no cap at all, the background one included.
    static const bool uncapped = Env::Flag(Env::Var::UnlockedFps);
    // TARTARUS_PERF_PACED=<fps>: a visible --perf-bench measures under that cap (PerfBench::Paced); a hidden one, like
    // any other bench, runs uncapped (as it ignores VSync).
    int fpsCap = uncapped ? 0 : opt.perfBenchMode ? (hiddenRun ? 0 : PerfBench::Paced().Fps) : EditorSettings::Get().FpsLimit;
    const int bgCap = uncapped ? 0 : EditorSettings::Get().UnfocusedFpsLimit;
    if (bgCap > 0 && !playing && !headless && !glfwGetWindowAttrib(window.Handle(), GLFW_FOCUSED))
        fpsCap = fpsCap > 0 ? std::min(fpsCap, bgCap) : bgCap;
    { PROFILE_SCOPE("Frame Cap"); Time::LimitFps(fpsCap); }

    // The startup chime, a few frames after the window shows - not over the recovery / scene-version prompt.
    if (startChimeFrames > 0 && --startChimeFrames == 0 && !editor.IsStartupModalPending())
        EditorSound::Play(EditorSound::Event::EditorStart);
    // The editor has now actually presented a frame, so revealing the window shows
    // finished content rather than an unpainted framebuffer. Ordered swap -> show ->
    // close so the splash never disappears before there's something to replace it.
    if (!firstFramePresented) {
        firstFramePresented = true;
        if (editorChimes) startChimeFrames = 3;
        // A harness run (KeepsWindowHidden): the window never shows or takes the focus; everything renders to its
        // framebuffers the same.
        if (!hiddenRun) window.Show();
        if (playerMode && !playerCfg.Fullscreen) {
            // #174 - centre the windowed game in the primary monitor's work area. Done
            // once shown, when the frame size (title bar, borders) is known.
            int ax = 0, ay = 0, aw = 0, ah = 0, ww = 0, wh = 0, fl = 0, ft = 0, fr = 0, fb = 0;
            glfwGetMonitorWorkarea(glfwGetPrimaryMonitor(), &ax, &ay, &aw, &ah);
            glfwGetWindowSize(window.Handle(), &ww, &wh);
            glfwGetWindowFrameSize(window.Handle(), &fl, &ft, &fr, &fb);
            glfwSetWindowPos(window.Handle(), ax + std::max(0, (aw - (ww + fl + fr)) / 2) + fl,
                             ay + std::max(0, (ah - (wh + ft + fb)) / 2) + ft);
        }
        splash.Close(); // blocks out any remainder of the minimum display time
    }

    // Count this frame toward the active scene's quota; once it's rendered enough,
    // score it (new GL errors + draw count) and advance to the next scene.
    // --weapon-lab: the Scene view on the world body, from the side the Weapon Lab panel picked (next frame's).
    if (weaponLab && playing) {
        glm::vec3 p;
        float yaw, pitch;
        if (weaponLab->SceneCamera(p, yaw, pitch)) {
            editorCamera.Position = p;
            editorCamera.Yaw = yaw;
            editorCamera.Pitch = pitch;
        }
    }
    if (opt.smokeTestMode) { PROFILE_SCOPE("Harness End"); smoke.EndFrame(); }
    return true;
}

// After the last frame: the test runs report, the editor saves its state, everything shuts down. The exit code.
int AppSession::Finish() {
    // How many programs this run read from Library/ShaderCache vs compiled (perf-bench / test logs read it).
    if (const std::string programs = ProgramBinaryCache::Summary(); !programs.empty()) Log::Info(programs);
    if (opt.editorTestsMode) {
        // Like the smoke test: nothing from this run is saved back (the scene is in memory only).
        const int code = EditorUiTests::ExitCode();
        MotionDemo::StopRecording(); // a demo cut short still leaves a playable file
        ShutdownEditor();
        return code;
    }
    if (opt.smokeTestMode) {
        const bool allPassed = smoke.Summary();
        ShutdownEditor();
        return allPassed ? 0 : 1;
    }

    if (giBakeMode) { // nothing from this run is saved back: the bake wrote its .gi files
        ShutdownEditor();
        return giBakeExit;
    }
    // Closing mid-play would otherwise auto-save the transient play state — revert to the
    // snapshot first, same as pressing Stop.
    if (playing) editor.OnExitPlayMode(world, assets);
    // #164 / #84 — no unconditional save on exit any more. A dirty scene can only get here
    // through the "Save changes?" prompt (Save already wrote it, Don't Save means don't); a
    // clean scene already matches disk, so rewriting it only churned mtimes/git and could
    // overwrite a scene that failed to load with the empty world that replaced it.

    editorCam.FlushFlySpeedSave(/*force=*/true); // a fly-speed trim still inside its save debounce (#142)
    if (!headless) editor.RememberCurrentSceneCamera(editorCamera); // reopen this scene where it was left
    {
        // #143: remember the window placement for next launch (editor.Shutdown() flushes).
        // Skipped while fullscreen - the windowed placement from last time stays.
        Window::Placement placement = window.GetPlacement();
        if (placement.Valid && !playerMode) {
            EditorSettings& es = EditorSettings::Get();
            es.WindowPlacementValid = true;
            es.WindowX = placement.X;
            es.WindowY = placement.Y;
            es.WindowWidth = placement.Width;
            es.WindowHeight = placement.Height;
            es.WindowMaximized = placement.Maximized;
            EditorSettings::Save();
        }
    }
    ShutdownEditor();
    // --editor-shot: a view that was not written (or a run closed before the last one) fails the run.
    return editorShot.Active() && !editorShot.Succeeded() ? 1 : 0;
}
} // namespace


int Application::RunSession() {
    const bool headless = m_Headless;
    try {
        // On the heap: the session holds every renderer, the editor and the world.
        auto session = std::make_unique<AppSession>(m_Opt, m_Argv0, m_Headless, m_PlayerMode, m_PlayerCfg);
        try {
            while (session->Frame()) {}
        } catch (...) {
            // #89 — an exception escaping the frame used to unwind straight to main()'s outer
            // catch, destroying the editor and world on the way, so the only copy of unsaved
            // work was gone. Catch it here while they still exist: revert Play mode and write a
            // recovery snapshot (offered on next launch), then let the error continue to the
            // outer handler.
            session->EmergencyRecoverySave();
            throw;
        }
        return session->Finish();
    } catch (const std::exception& e) {
        std::cerr << "Fatal error: " << e.what() << std::endl;
        // Non-interactive runs (--smoke-test) must never block: a modal MessageBox on
        // a headless or CI desktop is never dismissed and the process hangs until the job's
        // timeout (audit BUG-102). stderr + a nonzero exit is the whole contract there.
        if (!headless) {
            // Release builds use the GUI subsystem (see CMakeLists), so there's no console for
            // the message above to land in — without this, a failure to start would just look
            // like the engine silently doing nothing.
            // #89 — this also catches errors long after startup; say so, and point at the recovery
            // snapshot the main loop's handler just tried to write.
            Window::ShowFatalErrorDialog(std::string("Tartarus Engine hit an unexpected error and has to close.\n\n") +
                e.what() + "\n\nIf the scene had unsaved changes, a recovery snapshot was written; "
                "you'll be offered to restore it the next time the editor starts.");
        }
        return 1;
    } catch (...) {
        // A non-std exception (the frame loop's handler rethrows whatever it caught) would otherwise terminate the
        // process with no message; handle it like the std::exception case.
        std::cerr << "Fatal error: unknown exception" << std::endl;
        if (!headless) {
            Window::ShowFatalErrorDialog("Tartarus Engine hit an unexpected error and has to close.\n\nUnknown exception"
                "\n\nIf the scene had unsaved changes, a recovery snapshot was written; "
                "you'll be offered to restore it the next time the editor starts.");
        }
        return 1;
    }

}
