#pragma once

#include "Tests/CameraShots.h"
#include "Tests/LocomotionShots.h"
#include "Tests/PerfBench.h"
#include "Tests/FirstShotProbe.h"
#include "Tests/WeaponSoak.h"

#include <glm/glm.hpp>

#include <cstddef>
#include <functional>
#include <string>
#include <vector>

struct LaunchOptions;
class AssetLibrary;
class Camera;
class FirstPersonWeapon;
class Player;
class PlayerBody;
class ClusterGrid;
class DecalSystem;
class EditorLayer;
class Framebuffer;
class Window;
class World;

// What the harness reads and drives of main's frame loop: references to main's own objects (so every frame sees their
// current state), and the callbacks for the few things only main can do.
class ViewMotion;
class VoxelScene;

struct SmokeContext {
    World& world;
    AssetLibrary& assets;
    EditorLayer& editor;
    Camera& editorCamera;
    Framebuffer& sceneFramebuffer;
    ClusterGrid& clusterGrid;
    DecalSystem& decalSystem;
    Window& window;
    const bool& playing;
    const bool& playMaximized;
    const bool& playUsesPlayer;
    const Camera& playerCamera;      // the camera Play runs through when playUsesPlayer
    std::function<void()> togglePlay;           // the F1 / toolbar entry
    std::function<void(bool)> setMaximized;     // the Game view over the editor panels
    std::function<void()> warmRenderResources;  // what the editor does at startup, before its first frame
    // TARTARUS_CAMERA_SHOTS (Tests/CameraShots.h): the Play-mode player, the Game view's last frame to dir/name.png, and
    // the player's torch (the Forest is night).
    Player* player = nullptr;
    std::function<bool(const std::string& dir, const std::string& name)> captureGameView;
    std::function<void(bool)> setTorch;
    // TARTARUS_LOCO_SHOTS (Tests/LocomotionShots.h): the player's animated body.
    PlayerBody* body = nullptr;
    // The player's gun in hand (Game/Weapons): the camera shots pose it. A function: a weapon switch changes it.
    std::function<FirstPersonWeapon*()> weaponInHand;
    std::function<void(int slot)> selectWeapon; // keys 1 / 2: a weapon switch
    FirstPersonWeapon* Weapon() const { return weaponInHand ? weaponInHand() : nullptr; }
    // The first-person view's own motion (PlayFrame): its meters.
    ViewMotion* viewMotion = nullptr;
    // Live GI's voxel scene (GameRenderer::Voxels): --smoke-shots waits for it to finish voxelizing before a capture.
    VoxelScene* voxelScene = nullptr;
};

// --smoke-test (audit #187), and --perf-bench, which rides on it. Deliberately driven from
// inside the normal render loop rather than a separate loop of its own, so it exercises the exact same per-frame path
// (light gather, shadow passes, drawScene, editor.Draw/EndFrame) as an interactive session - the whole point of the
// harness is catching a regression that path could introduce, not a hand-rolled approximation of it.
//
// main calls BeginFrame() near the top of each frame (loads the scene, runs its checks, starts its Play cycles), and
// EndFrame() after the frame has presented (counts it, measures it, scores the scene and moves on).
class SmokeHarness {
public:
    SmokeHarness(const LaunchOptions& opt, const SmokeContext& ctx);

    // Every scene's frame quota is met: main stops the loop.
    bool AllDone() const { return m_SceneIndex >= m_ScenePaths.size(); }
    // The scene being rendered now (valid until AllDone()).
    const std::string& CurrentPath() const { return m_ScenePaths[m_SceneIndex]; }

    void BeginFrame();
    void EndFrame();
    // The end-of-run table. Returns whether every scene passed.
    bool Summary() const;

private:
    struct Result { std::string scenePath; int frames; int newGlErrors; int newLogErrors;
                    int drawCalls; bool loadOk; bool pass; std::string cause; };

    void LoadScene();
    void PerfFrame();
    void ScoreScene();
    void CheckGolden(); // TARTARUS_GOLDEN (Tests/GoldenImage.h)
    void ShotCameraFrame(); // --smoke-shots with TARTARUS_SHOT_CAMERAS

    const LaunchOptions& m_Opt;
    SmokeContext m_Ctx;

    int m_FrameBudget = 100;
    // --perf-bench with TARTARUS_PERF_PLAYS=N: after the maximized Play phase, Stop and Play again (N Plays in all), each
    // measured as its own phase: a later Play in the same session (what it reuses) against the first.
    int m_PerfPlays = 1, m_PerfPlay = 1;
    bool m_PerfReplay = false; // stopped: Play again next frame
    PerfBench m_Perf;

    std::vector<std::string> m_ScenePaths;
    std::vector<Result> m_Results;
    size_t m_SceneIndex = 0;
    int m_FramesRendered = 0;
    double m_SceneStartSeconds = 0.0; // glfwGetTime() at the scene's load: its wall time and fps in the summary line
    int m_WallFrames = 0;             // frames really rendered (a perf-bench stream hold renders a frame again)
    int m_UnfocusedFrames = 0;        // frames the visible window spent without focus (they must change nothing)
    int m_BaselineGlErrors = 0;
    int m_BaselineLogErrors = 0;
    bool m_SceneActive = false;
    bool m_SceneLoadOk = false;
    // A scene whose filename contains "smoke_play" additionally gets two Play -> Stop cycles
    // driven during its frame budget (audit #368 / #389): CI then exercises play-mode entry
    // / exit, snapshot save+restore, PhysX world create+destroy, the game systems' play
    // update, and - via the normal process exit afterwards - the
    // teardown ordering that #389 broke. m_PlayCycles counts completed Stop transitions.
    bool m_PlayScene = false;
    int m_PlayCycles = 0;
    // TARTARUS_CAMERA_SHOTS: this scene Plays at frame 20 and the player camera's shots run until they are done.
    CameraShots m_Shots;
    bool m_ShotScene = false;
    LocomotionShots m_Loco;
    WeaponSoak m_Soak;
    bool m_SoakScene = false;
    FirstShotProbe m_FirstShot;
    bool m_FirstShotScene = false;
    bool m_LocoScene = false;

    // Across scenes, as the function-local statics they came from were.
    // TARTARUS_GOLDEN: 0 off, 1 check, 2 update; the frame it captures; the scene's failure, if any.
    int m_GoldenMode = 0;
    static constexpr int kGoldenFrame = 95;
    std::string m_GoldenDir;
    float m_GoldenTolerance = 0.005f;
    std::string m_GoldenError;
    std::string m_SetupError;     // a harness setup failure (a bad camera path), charged to the first scene
    bool m_ViewPlanted = false;   // smoke_min planted a bad view pref for the guard to undo
    std::string m_ViewNotLit;     // this scene drew a frame not Shaded and lit (HarnessView): what it was; fails the scene
    int m_PerfHold = 0;           // --perf-bench: frames the edit phase has waited for the scene to stream in

    // --smoke-shots with TARTARUS_SHOT_CAMERAS: Scene-view poses, each held kShotCameraSettle frames, captured as
    // <dir>/<scene>_<name>.png; the light circuits set at frame 1 (TARTARUS_LIGHTS_ON / TARTARUS_LIGHTS_ONLY).
    struct ShotCamera { std::string Name; glm::vec3 Position; float Yaw, Pitch; };
    std::vector<ShotCamera> m_ShotCameras;
    int m_ShotCameraStart = 40;
    static constexpr int kShotCameraSettle = 30;
    int m_ShotHold = 0;           // frames the current capture has waited for textures to stream in
    int m_VoxelHold = 0;          // frames the current capture has waited for Live GI's voxelizer (cap kVoxelHold)
    static constexpr int kVoxelHold = 600;
    int m_ProbeHold = 0;          // frames the current capture has waited, after the voxels settled, for Live GI's probes
    static constexpr int kProbeSettle = 240;
    int m_LightsMode = -1;        // 1 every circuit on, 0 as the switches start, -1 untouched
    std::string m_LightsOnly;     // these circuits on, every other off
};
