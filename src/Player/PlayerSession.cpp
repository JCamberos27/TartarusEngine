#include "Player/PlayerSession.h"

#include "App/FrameLoop.h"
#include "App/GameHud.h"
#include "App/GameRenderer.h"
#include "App/PlayFrame.h"
#include "App/PlayStart.h"
#include "App/PlayState.h"

#include "AssetDatabase.h"
#include "AssetLibrary.h"
#include "AudioEngine.h"
#include "Camera.h"
#include "Components.h"
#include "Core/Env.h"
#include "Core/Paths.h"
#include "CrashHandler.h"
#include "Flashlight.h"
#include "Game/Audio/GameAudio.h"
#include "GLRetire.h"
#include "GLDebug.h"
#include "GLStateCache.h"
#include "GpuScene.h"
#include "Input.h"
#include "Jobs.h"
#include "InputMap.h"
#include "InstanceBatch.h"
#include "LayerRegistry.h"
#include "Log.h"
#include "Material.h"
#include "Model.h"
#include "PhysicsWorld.h"
#include "Player.h"
#include "PngWrite.h"
#include "PlayerBody.h"
#include "Profiler.h"
#include "ProjectSettings.h"
#include "SceneSerializer.h"
#include "ScenePreload.h"
#include "ShaderLibrary.h"
#include "TerrainSystem.h"
#include "TimeService.h"
#include "FramePacing.h"
#include "App/Engine.h"
#include "UploadStaging.h"
#include "WeaponPickup.h"
#include "Window.h"
#include "World.h"
#include "gl.h"

#include <GLFW/glfw3.h>
#include <imgui.h>
#include <imgui_impl_glfw.h>
#include <imgui_impl_opengl3.h>

#include <algorithm>
#include <cfloat>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <vector>
#include <exception>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>

namespace {

// One run of the game: the window, the engine services, the scene and the player, in the order they come up (and
// go down in reverse). Frame() is one iteration of the loop.
class Session {
public:
    Session(const PlayerOptions& o) : opt(o) {}
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;
    ~Session() {
        PhysicsWorld::Destroy(); // the play world's actors, before the world that owns their entities
        ImGui_ImplOpenGL3_Shutdown();
        ImGui_ImplGlfw_Shutdown();
        ImGui::DestroyContext();
        GLRetire::Flush();
    }

    bool Start();
    bool Frame();
    void ReportFrameTimes();
    // A scene that could not open: the process exits non-zero.
    bool Failed() const { return failed; }

private:
    struct Step {
        template <typename F> explicit Step(F&& f) { f(); }
    };

    const PlayerOptions& opt;
    // The engine's services, in the editor's order (App/Engine): jobs, the window and GL, GL debug output and Input,
    // the PhysX core's teardown, audio, shaders. Down in reverse after everything below.
    Engine engine{EngineOptions{1280, 720, "Tartarus"}};
    Window& window = engine.GetWindow();
    GameAudio gameAudio;
    GameRenderer renderer;
    World world;
    Step stepProject{[&] {
        LayerRegistry::Load();
        ProjectSettings::Load();
    }};
    AssetLibrary assets;
    Player player;
    Flashlight flashlight;
    PlayerBody playerBody;
    PlayState play;
    PlayFrame playFrame;
    std::string scenePath;

    // The scene opens in stages while the window shows a loading frame (ScenePreload): the scene is read in the background
    // and its assets load on the workers (Loading), then the scene is built (Building), the renderer warmed (WarmingUp)
    // and the player spawned (Starting), one stage a frame so each block of main-thread work is one stall and the window
    // keeps answering between them.
    enum class Stage { Loading, Building, WarmingUp, Starting, Playing };
    bool LoadingFrame();
    void DrawLoading(const char* status, float fraction, int w, int h);
    void FinishBuilding();
    void FinishWarmingUp();
    void FinishStarting();
    ScenePreload preload;
    Stage stage = Stage::Loading;
    bool failed = false;
    struct OpenStats {
        std::chrono::steady_clock::time_point Begin;
        int LoadingFrames = 0;
        double LongestLoadingFrameMs = 0.0; // a loading frame's work, the pump's upload steps included
        double BuildMs = 0.0, WarmUpMs = 0.0, StartMs = 0.0;
    } open;
    std::uint64_t frameIndex = 0;
    std::vector<double> frameMs; // a check run's (--frames) frame times, after the first 60
    double lastFrameWorkMs = 0.0;
    GameHud hud; // the frame's crosshair and prompt (its string kept frame to frame)
    int vsyncMode = 1;
    bool firstFramePresented = false, openReported = false;
};

namespace {
double MsSince(std::chrono::steady_clock::time_point t) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count();
}
// What a loading frame lets the asset pump spend: nothing else is running, so more than a game frame's share.
constexpr double kLoadingPumpMs = 6.0;
} // namespace

bool Session::Start() {
    open.Begin = std::chrono::steady_clock::now();
    // Every transform the game writes is logged (World::TransformChanged): the cache recomposes those, no scan.
    World::SetTransformWriteMode(Env::Flag(Env::Var::VerifyTransformWrites) ? World::TransformWrites::Verify
                                                                          : World::TransformWrites::Trust);
    // The HUD (crosshair, prompts, the view switch's blink) draws with ImGui over the game.
    ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr; // nothing to remember between runs
    ImGui_ImplGlfw_InitForOpenGL(window.Handle(), true);
    ImGui_ImplOpenGL3_Init("#version 460");

    // The scene: the one asked for, else the project's startup scene.
    const std::string asked = opt.scene;
    const std::string startup = ProjectSettings::StartupScene();
    std::error_code ec;
    scenePath = !asked.empty() ? (std::filesystem::exists(asked, ec) ? std::filesystem::absolute(asked, ec).string()
                                                                     : ProjectPaths::Resolve(asked))
                               : (startup.empty() ? std::string{} : ProjectPaths::Resolve(startup));
    if (scenePath.empty()) {
        std::cerr << "No scene: pass one, or set the project's startup scene." << std::endl;
        return false;
    }
    // The scene is read and its assets requested in the background; the frames below show it loading.
    ScenePreload::Options preloadOptions;
    preloadOptions.PlayAssets = true; // the body and the guns lying in the scene load with it
    preload.Begin(scenePath, preloadOptions);
    window.SetVSync(0); // a loading frame is as quick as the pump's slice, not a display refresh
    if (opt.windowed) window.Maximize();
    else window.ToggleFullscreen();
    return true;
}

// The frame while the scene opens: events, the asset pump and the preload, the loading frame, and then the stage's block
// of work once its name has been on screen.
bool Session::LoadingFrame() {
    if (!window.ShouldClose() && glfwGetWindowAttrib(window.Handle(), GLFW_ICONIFIED)) {
        glfwWaitEventsTimeout(0.1);
        return true;
    }
    const FrameLoop::Clock clock = FrameLoop::Begin(0.0);
    {
        PROFILE_SCOPE("Events + Input");
        window.PollEvents();
        Input::Update();
    }
    if (window.ShouldClose()) return false;
    float fraction = 1.0f;
    const char* status = "Starting";
    if (stage == Stage::Loading) {
        assets.PumpAsync(kLoadingPumpMs);
        if (preload.Poll(assets)) stage = Stage::Building;
        fraction = preload.Progress();
        status = preload.CurrentStage() == ScenePreload::Stage::Reading ? "Reading the scene" : "Loading assets";
    }
    if (stage == Stage::Building) status = "Building the scene";
    else if (stage == Stage::WarmingUp) status = "Preparing the renderer";
    else if (stage == Stage::Starting) status = "Starting";
    const int w = window.GetWidth(), h = window.GetHeight();
    DrawLoading(status, fraction, w, h);
    FrameLoop::PresentIn present;
    present.Win = &window;
    present.FramesAhead = opt.framesAhead >= 0 ? opt.framesAhead : FramePacing::kDefaultFramesAhead;
    const double workMs = FrameLoop::Present(clock, present);
    ++open.LoadingFrames;
    open.LongestLoadingFrameMs = std::max(open.LongestLoadingFrameMs, workMs);
    if (!firstFramePresented) {
        firstFramePresented = true;
        window.Show();
    }
    switch (stage) {
    case Stage::Building: FinishBuilding(); break;
    case Stage::WarmingUp: FinishWarmingUp(); break;
    case Stage::Starting: FinishStarting(); break;
    default: break;
    }
    return !failed;
}

// The loading frame: a dark screen, the scene's name, what is going on and a bar of the assets that are in.
void Session::DrawLoading(const char* status, float fraction, int w, int h) {
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, w, h);
    glClearColor(0.05f, 0.055f, 0.065f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    if (w <= 0 || h <= 0) return;
    ImGui_ImplOpenGL3_NewFrame();
    GLStateCache::Invalidate(); // the backend's first frame leaves bindings at zero
    ImGui_ImplGlfw_NewFrame();
    ImGui::NewFrame();
    {
        ImDrawList* dl = ImGui::GetBackgroundDrawList();
        const ImVec2 size = ImGui::GetIO().DisplaySize;
        const float unit = std::max(1.0f, size.y / 720.0f); // 1 at 720p
        ImFont* font = ImGui::GetFont();
        const std::string name = std::filesystem::u8path(scenePath).stem().u8string();
        const float titlePx = 30.0f * unit, statusPx = 16.0f * unit;
        const ImVec2 title = font->CalcTextSizeA(titlePx, FLT_MAX, 0.0f, name.c_str());
        const ImVec2 stat = font->CalcTextSizeA(statusPx, FLT_MAX, 0.0f, status);
        const float barW = std::min(size.x * 0.5f, 520.0f * unit), barH = 5.0f * unit;
        const float cx = size.x * 0.5f, top = size.y * 0.5f - (title.y + stat.y + barH + 28.0f * unit) * 0.5f;
        dl->AddText(font, titlePx, ImVec2(cx - title.x * 0.5f, top), IM_COL32(235, 235, 240, 255), name.c_str());
        dl->AddText(font, statusPx, ImVec2(cx - stat.x * 0.5f, top + title.y + 10.0f * unit), IM_COL32(150, 155, 165, 255), status);
        const ImVec2 barMin(cx - barW * 0.5f, top + title.y + stat.y + 28.0f * unit), barMax(cx + barW * 0.5f, barMin.y + barH);
        dl->AddRectFilled(barMin, barMax, IM_COL32(45, 49, 57, 255), 2.0f * unit);
        const float f = std::clamp(fraction, 0.0f, 1.0f);
        if (f > 0.0f) dl->AddRectFilled(barMin, ImVec2(barMin.x + barW * f, barMax.y), IM_COL32(90, 160, 255, 255), 2.0f * unit);
    }
    ImGui::Render();
    ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
    GLStateCache::Invalidate();
    GLRetire::Flush();
}

// Building: the scene's entities and components, from the preloaded file and the warm caches.
void Session::FinishBuilding() {
    const auto t0 = std::chrono::steady_clock::now();
    const std::shared_ptr<SceneSerializer::ParsedSceneFile> parsed = preload.TakeParsed();
    Log::Info(preload.Summary());
    const bool ok = SceneSerializer::Load(world, assets, scenePath, /*persistMigration=*/false, parsed.get());
    preload.Reset();
    open.BuildMs = MsSince(t0);
    if (!ok) {
        std::cerr << "Couldn't load " << scenePath << std::endl;
        failed = true;
        return;
    }
    Log::Info("Player: " + ProjectPaths::Relativize(scenePath));
    stage = Stage::WarmingUp;
}

void Session::FinishWarmingUp() {
    const auto t0 = std::chrono::steady_clock::now();
    renderer.WarmUp(world);
    open.WarmUpMs = MsSince(t0);
    stage = Stage::Starting;
}

void Session::FinishStarting() {
    const auto t0 = std::chrono::steady_clock::now();
    // The view: the game camera only, drawn to the window.
    ViewPipelineInputs& view = renderer.View();
    view.window = &window;
    view.playing = &play.Playing;
    view.gatherPlayerStandIn = [this](std::vector<float>& out) {
        out.clear();
        playFrame.Weapon().GatherShotLines(out); // the recent shots: muzzle -> impact
    };

    // Play: the physics world, then the player at the scene's First Person Controller.
    PhysicsWorld::Create(world);
    Time::SetTimeScale(ProjectSettings::Time().TimeScale);
    play.Playing = true;
    play.Maximized = true;
    play.EditorUIVisible = false;
    play.ControllerEntity = SpawnPlayer(world, assets, player, flashlight, playerBody);
    play.UsesPlayer = play.ControllerEntity != entt::null;
    if (!play.UsesPlayer) Log::Warn("Player: the scene has no First Person Controller; the camera stays at the origin.");

    vsyncMode = opt.frames > 0 ? 0 : 1; // a check run measures the frame, not the display
    window.SetVSync(vsyncMode);
    window.SetCursorLocked(true);
    Time::Restart(); // the game's time starts here, not at the first loading frame
    open.StartMs = MsSince(t0);
    stage = Stage::Playing;
}

bool Session::Frame() {
    if (stage != Stage::Playing) return LoadingFrame();
    if (!window.ShouldClose() && glfwGetWindowAttrib(window.Handle(), GLFW_ICONIFIED)) {
        glfwWaitEventsTimeout(0.1);
        return true;
    }
    ++frameIndex;
    // The frame's phases (App/FrameLoop.h), as in the editor. 1. Begin: VSync on, the game steps in whole refreshes
    // (the measured time between frames jitters by milliseconds around the refresh, and stepping by it moved the game
    // unevenly on screen).
    const FrameLoop::Clock clock = FrameLoop::Begin(FramePacing::RefreshPeriod(vsyncMode, window.RefreshRate(), true));

    // 2. Input.
    {
        PROFILE_SCOPE("Events + Input");
        window.PollEvents();
        Input::Update();
    }
    if (window.ShouldClose()) return false;
    // Esc frees the cursor (and a click takes it back); F11 toggles fullscreen.
    if (Input::IsKeyPressed(GLFW_KEY_ESCAPE)) window.SetCursorLocked(!window.IsCursorLocked());
    if (!window.IsCursorLocked() && Input::IsMouseButtonPressed(GLFW_MOUSE_BUTTON_LEFT)) window.SetCursorLocked(true);
    if (Input::IsKeyPressed(GLFW_KEY_F11)) window.ToggleFullscreen();
    if (window.IsCursorLocked() && !glfwGetWindowAttrib(window.Handle(), GLFW_FOCUSED)) window.SetCursorLocked(false);
    const bool gameHasInput = window.IsCursorLocked();
    InputMap::SetEnabled(gameHasInput);

    // 3. Simulate: interact, physics, the player and the flashlight; the light flickers; audio.
    PlayFrameInputs playIn;
    playIn.dt = clock.Dt;
    playIn.gameDt = clock.GameDt;
    playIn.simThisFrame = true;
    playIn.gameHasInput = gameHasInput;
    playIn.frameIndex = frameIndex;
    playIn.play = &play;
    playIn.world = &world;
    playIn.assets = &assets;
    playIn.player = &player;
    playIn.flashlight = &flashlight;
    playIn.body = play.UsesPlayer ? &playerBody : nullptr;
    FrameLoop::Simulate(playFrame, playIn, hud);
    FrameLoop::UpdateAudio(gameAudio, world, player.Cam, true, clock.Dt, scenePath);
    // 4. PostSimulate: the loads' uploads, the terrain, the transform cache.
    FrameLoop::PostSimulate(world, assets, true, lastFrameWorkMs);
    // 5. PrepareRender: the flashlight, the lights and shadows, LOD, the sky, the probes.
    const int w = window.GetWidth(), h = window.GetHeight();
    {
        GameRenderer::FrameIn frameIn;
        frameIn.viewCam = &player.Cam;
        frameIn.windowW = w;
        frameIn.windowH = h;
        FrameLoop::PrepareRender(renderer, frameIn, playIn);
    }
    renderer.StepProbeCaptures(w, h);

    // 6. Render and the HUD.

    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, w, h);
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    if (w > 0 && h > 0) {
        PROFILE_SCOPE("Game View Render");
        PROFILE_GPU_SCOPE("Game View Render");
        renderer.RenderGame(player.Cam, w, h, 0, opt.renderHeight, /*overlayInPlayOnly=*/true);
    }
    {
        PROFILE_SCOPE("HUD");
        ImGui_ImplOpenGL3_NewFrame();
        GLStateCache::Invalidate(); // the backend's first frame leaves bindings at zero
        ImGui_ImplGlfw_NewFrame();
        ImGui::NewFrame();
        DrawGameHud(ImGui::GetBackgroundDrawList(), ImVec2(0.0f, 0.0f), ImGui::GetIO().DisplaySize, hud);
        ImGui::Render();
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
        GLStateCache::Invalidate();
        GLRetire::Flush();
    }

    if (opt.frames > 0 && (int)frameIndex == opt.frames && !opt.shot.empty() && w > 0 && h > 0) {
        // The check run's last frame, read back before the present (GL's rows run bottom-up).
        std::vector<unsigned char> rgb((size_t)w * (size_t)h * 3u);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glReadPixels(0, 0, w, h, GL_RGB, GL_UNSIGNED_BYTE, rgb.data());
        const size_t row = (size_t)w * 3u;
        std::vector<unsigned char> top(rgb.size());
        for (int y = 0; y < h; ++y) std::memcpy(top.data() + row * (size_t)y, rgb.data() + row * (size_t)(h - 1 - y), row);
        if (!PngWrite::ToFile(opt.shot, w, h, 3, top.data(), (int)row))
            std::cerr << "player: couldn't write " << opt.shot << std::endl;
    }
    // 7. Present.
    FrameLoop::PresentIn present;
    present.Win = &window;
    present.FramesAhead = opt.framesAhead >= 0 ? opt.framesAhead : FramePacing::kDefaultFramesAhead;
    present.FpsCap = opt.fpsLimit;
    lastFrameWorkMs = FrameLoop::Present(clock, present);
    if (opt.frames > 0) {
        if (frameIndex > 60) frameMs.push_back(Time::UnscaledDeltaTime() * 1000.0);
        if ((int)frameIndex >= opt.frames) {
            ReportFrameTimes();
            return false;
        }
    }
    if (!openReported) {
        openReported = true;
        char line[320];
        std::snprintf(line, sizeof line,
                      "player: open %.0f ms to the first frame (%d loading frames, longest %.1f ms; build %.0f ms, renderer %.0f ms, "
                      "player %.0f ms); longest stall %.0f ms",
                      MsSince(open.Begin), open.LoadingFrames, open.LongestLoadingFrameMs, open.BuildMs, open.WarmUpMs, open.StartMs,
                      std::max({open.LongestLoadingFrameMs, open.BuildMs, open.WarmUpMs, open.StartMs}));
        std::cout << line << std::endl;
        Log::Info(line);
    }
    return true;
}

void Session::ReportFrameTimes() {
    if (frameMs.empty()) return;
    std::vector<double> sorted = frameMs;
    std::sort(sorted.begin(), sorted.end());
    auto at = [&](double q) { return sorted[std::min(sorted.size() - 1, (size_t)(q * (double)sorted.size()))]; };
    double sum = 0.0;
    for (double ms : sorted) sum += ms;
    char line[160];
    std::snprintf(line, sizeof line, "player: %d frames, mean %.3f ms, p50 %.3f, p95 %.3f, p99 %.3f",
                  (int)sorted.size(), sum / (double)sorted.size(), at(0.50), at(0.95), at(0.99));
    std::cout << line << std::endl;
    Log::Info(line);
}
} // namespace

int RunPlayer(const PlayerOptions& opt) {
    try {
        auto session = std::make_unique<Session>(opt);
        if (!session->Start()) return 1;
        while (session->Frame()) {}
        return session->Failed() ? 1 : 0;
    } catch (const std::exception& e) {
        std::cerr << "Fatal error: " << e.what() << std::endl;
        Window::ShowFatalErrorDialog(std::string("The game hit an unexpected error and has to close.\n\n") + e.what());
        return 1;
    }
}
