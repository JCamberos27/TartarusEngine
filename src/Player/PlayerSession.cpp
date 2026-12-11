#include "Player/PlayerSession.h"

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
#include "ShaderLibrary.h"
#include "TerrainSystem.h"
#include "TimeService.h"
#include "FramePacing.h"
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

private:
    struct Step {
        template <typename F> explicit Step(F&& f) { f(); }
    };

    const PlayerOptions& opt;
    Jobs::Guard jobs; // the job system's workers (Core/Jobs), for the whole run
    Window window{1280, 720, std::string("Tartarus")};
    // GL debug output, as in the editor: a Debug build, or TARTARUS_GL_DEBUG=1.
    Step stepGlDebug{[&] {
        GLDebug::Init();
    }};
    Step stepInput{[&] {
        Input::Init(window.Handle());
    }};
    // PhysX's core goes down last, after everything below that may still release PhysX objects.
    struct CoreShutdownGuard {
        ~CoreShutdownGuard() { PhysicsWorld::Shutdown(); }
    } coreShutdownGuard;
    Step stepAudio{[&] {
        AudioEngine::Init();
    }};
    struct AudioShutdownGuard {
        ~AudioShutdownGuard() { AudioEngine::Shutdown(); }
    } audioShutdownGuard;
    GameAudio gameAudio;
    Step stepShaders{[&] {
        ShaderLibrary::Init(EnginePaths::Resolve("assets/shaders"));
        GpuScene::InitSlotStateSupport(); // before any model program compiles: may add _NO_SLOT_STATE
    }};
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
    std::uint64_t frameIndex = 0;
    std::vector<double> frameMs; // a check run's (--frames) frame times, after the first 60
    double lastFrameWorkMs = 0.0;
    int vsyncMode = 1;
    bool firstFramePresented = false;
};

bool Session::Start() {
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
    if (!SceneSerializer::Load(world, assets, scenePath, /*persistMigration=*/false)) {
        std::cerr << "Couldn't load " << scenePath << std::endl;
        return false;
    }
    Log::Info("Player: " + ProjectPaths::Relativize(scenePath));
    renderer.WarmUp(world);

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
    if (opt.windowed) window.Maximize();
    else window.ToggleFullscreen();
    window.SetCursorLocked(true);
    return true;
}

bool Session::Frame() {
    if (!window.ShouldClose() && glfwGetWindowAttrib(window.Handle(), GLFW_ICONIFIED)) {
        glfwWaitEventsTimeout(0.1);
        return true;
    }
    ++frameIndex;
    Time::SetMaximumDeltaTime(ProjectSettings::Time().MaximumDeltaTime);
    // VSync on: the game steps in whole refreshes, as in the editor (the measured time between frames jitters by
    // milliseconds around the refresh, and stepping by it moved the game unevenly on screen).
    Time::SetRefreshPeriod(FramePacing::RefreshPeriod(vsyncMode, window.RefreshRate(), true));
    Time::BeginFrame();
    const auto frameWorkStart = std::chrono::steady_clock::now();
    const float dt = Time::UnscaledDeltaTime();
    const float gameDt = Time::DeltaTime();
    Profiler::BeginFrame();
    Material::NextHashFrame();
    GLStateCache::ResetFrameStats();
    Model::BeginRenderFrame();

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

    // The game's step: interact, physics, the player and the flashlight; then the light flickers.
    PlayFrameInputs playIn;
    playIn.dt = dt;
    playIn.gameDt = gameDt;
    playIn.simThisFrame = true;
    playIn.gameHasInput = gameHasInput;
    playIn.frameIndex = frameIndex;
    playIn.play = &play;
    playIn.world = &world;
    playIn.assets = &assets;
    playIn.player = &player;
    playIn.flashlight = &flashlight;
    playIn.body = play.UsesPlayer ? &playerBody : nullptr;
    WeaponPickup::HideSpares(world);
    playFrame.Simulate(playIn);
    GameHud hud;
    {
        const bool sights = playFrame.Armed() && !player.View.WantsThirdPerson() && playFrame.Weapon().AimWeight() > 0.5f;
        hud.Crosshair = play.UsesPlayer && !sights;
        hud.OnSomething = hud.Crosshair && playFrame.Hud().OnSomething;
        if (hud.OnSomething) hud.Prompt = playFrame.Hud().Prompt;
        hud.Blink = play.UsesPlayer ? player.View.Blink() : 0.0f;
    }
    playFrame.Advance(playIn);
    {
        PROFILE_SCOPE("Audio Update");
        GameAudio::FrameIn audioIn;
        audioIn.World = &world;
        audioIn.Listener = &player.Cam;
        audioIn.Playing = true;
        audioIn.Dt = dt;
        audioIn.ScenePath = scenePath;
        gameAudio.Update(audioIn);
        AudioEngine::Update();
    }
    {
        PROFILE_SCOPE("Asset Pump");
        assets.PumpAsync(AssetLibrary::PumpBudgetMs(true, lastFrameWorkMs));
    }
    {
        PROFILE_SCOPE("Terrain + Transform Cache");
        TerrainSystem::Sync(world);
        world.RebuildWorldTransformCache();
    }

    if (play.UsesPlayer) AimFlashlight(player, flashlight, gameDt);
    const bool torchLit = play.UsesPlayer && flashlight.Lit();
    const TorchLight torch = torchLit ? GameRenderer::TorchFor(flashlight) : TorchLight{};
    const int w = window.GetWidth(), h = window.GetHeight();
    {
        GameRenderer::FrameIn frameIn;
        frameIn.world = &world;
        frameIn.frame = frameIndex;
        frameIn.dt = dt;
        frameIn.gameDt = gameDt;
        frameIn.playing = true;
        frameIn.viewCam = &player.Cam;
        frameIn.torch = torchLit ? &torch : nullptr;
        frameIn.windowW = w;
        frameIn.windowH = h;
        renderer.PrepareFrame(frameIn);
    }
    renderer.StepProbeCaptures(w, h);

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
    lastFrameWorkMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - frameWorkStart).count();
    Profiler::EndGpuFrame();
    { PROFILE_SCOPE("Swap Buffers"); window.SwapBuffers(); }
    FramePacing::LimitFramesAhead(opt.framesAhead >= 0 ? opt.framesAhead : FramePacing::kDefaultFramesAhead);
    UploadStaging::EndFrame();
    InstanceBuffer::EndFrame();
    Log::Flush(); // the frame's log lines to the file, in one write
    Time::LimitFps(opt.fpsLimit);
    if (opt.frames > 0) {
        if (frameIndex > 60) frameMs.push_back(Time::UnscaledDeltaTime() * 1000.0);
        if ((int)frameIndex >= opt.frames) {
            ReportFrameTimes();
            return false;
        }
    }
    if (!firstFramePresented) {
        firstFramePresented = true;
        window.Show();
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
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "Fatal error: " << e.what() << std::endl;
        Window::ShowFatalErrorDialog(std::string("The game hit an unexpected error and has to close.\n\n") + e.what());
        return 1;
    }
}
