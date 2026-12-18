#pragma once

#include <string>
#include <vector>

// What the command line asks of this run. Parsed once, at the top of main(), before any window or GL context exists,
// from one table of flags (LaunchOptions.cpp) that also prints `--help`. An unknown flag, a missing value, two modes
// at once or a modifier its mode doesn't use is an error: main prints it and exits 2.

// The one thing this run does. Everything but Editor runs unattended.
enum class LaunchMode {
    Editor,       // the interactive editor
    SmokeTest,    // --smoke-test [dir]
    PerfBench,    // --perf-bench [dir|scene.json]   (the smoke harness, timed)
    EditorTests,  // --editor-tests [filter]
    EditorShot,   // --editor-shot <dir>
    UnitTests,    // --unit-tests [filter]
    BakeImpostors, // --bake-impostors <scene.json>... --out <dir> [--match <text>]
    BakeGI,       // --bake-gi <scene.json> [--gi-only <name>] [--bake-gi-doors start|open|shut|hidden]
    BakeAnims,    // --bake-anims <config.json|file.fbx> [--spot-check] [--match <text>] [--out <dir>]
    UpgradeAssets, // --upgrade-assets [--dry-run]: re-save every scene and prefab in the project in the current format
    Help,         // --help
};

struct LaunchOptions {
    LaunchMode mode = LaunchMode::Editor;

    // Derived from `mode` (the harness branches in the session read these).
    // --smoke-test: loads every scene under the folder (default: the engine's assets/test-scenes, falling back to the
    // project's scenes/), renders a fixed number of frames of each through the editor's own render path, and fails on
    // new GL errors or a zero draw count. --perf-bench runs on the same harness, so it sets it too.
    bool smokeTestMode = false;
    // --perf-bench: the smoke harness with VSync, the FPS cap and GL debug output off, longer runs, and an averaged
    // CPU/GPU profiler breakdown per scene (edit mode, docked Play, maximized Play).
    bool perfBenchMode = false;
    // --editor-tests [filter]: end-to-end editor UI tests (Tests/EditorUiTests.cpp) in a hidden 1920x1080 window with
    // a fresh scratch user folder (%LOCALAPPDATA%\TartarusEngine-Test).
    bool editorTestsMode = false;

    // The mode's own value.
    std::string smokeScenesDirArg;  // --smoke-test / --perf-bench [dir|scene.json]
    std::string smokeShotsDir;      // --smoke-shots <dir>: Scene-view PNGs from TARTARUS_SHOT_CAMERAS (tools/scenes)
    std::string editorTestsFilter;  // --editor-tests [filter]
    std::string editorShotDir;      // --editor-shot <dir>
    std::string unitTestsFilter;    // --unit-tests [filter]
    std::string bakeGiScene;        // --bake-gi <scene.json>: bake its GI Volumes (GIBaker), write their .gi, exit
    std::vector<std::string> inputs; // --bake-impostors inputs
    std::string bakeAnimsConfig;    // --bake-anims <config.json|file.fbx>: bake animation packs (Tools/AnimBake.h)

    // Modifiers.
    // --perf-res WxH (perf-bench, editor-shot, editor-tests): the window size, for repeatable runs.
    int perfResW = 0, perfResH = 0;
    std::string outPath;          // --out <dir> (bake-impostors: the output folder; bake-anims: the report folder)
    std::string bakeMatch;        // --match <text> (bake-impostors: the model path the LOD 0s must draw; bake-anims: the clips)
    bool dryRun = false;          // --dry-run (upgrade-assets): count what would be upgraded, write nothing
    bool spotCheck = false;       // --spot-check (bake-anims): only the config's spot-check clips, and the report
    std::string bakeGiOnly;       // --gi-only <name> (bake-gi): only the volumes whose name contains it
    std::string bakeGiDoors = "start"; // --bake-gi-doors start|open|shut|hidden (bake-gi): the doors in the captures
    // --project <dir> (any mode): open that project folder instead of the one next to the exe. Applied by the parse.
    std::string projectDir;
    // --restore-state <file> (editor): Rebuild & Restart's state file (RestartState.h), applied after the scene
    // loads, then deleted. --wait-pid <pid> (editor): wait for the editor being replaced to exit first.
    std::string restoreStateFile;
    // --restore-check <report> (editor, with --restore-state): the relaunch test. Hidden, scratch user folder, writes
    // what was restored (RestartState::WriteCheckReport) and quits.
    std::string restoreCheckReport;
    unsigned long waitPid = 0;
    static constexpr unsigned long kBadWaitPid = 0xFFFFFFFFul; // set by a bad --wait-pid; the parse fails
};

// Parses argv into `out`. On a bad command line returns false with `error` set (and nothing applied). On success
// also applies --project (ProjectPaths::SetRootOverride).
bool ParseLaunchOptions(int argc, char** argv, LaunchOptions& out, std::string& error);

// The flag table and the environment variables (Core/Env.h), for --help.
std::string LaunchHelpText();

// True for a run that opens a window nobody drives: every window mode but the plain editor (smoke, perf-bench,
// editor-tests, editor-shot, bake-gi), unless TARTARUS_SHOW=1 (or TARTARUS_EDITOR_TEST_SHOW=1). Its window
// never shows or takes the focus, VSync is off, and everything still renders to its framebuffers. The editor always
// shows.
bool KeepsWindowHidden(const LaunchOptions& o);
