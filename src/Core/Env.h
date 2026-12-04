#pragma once

#include <string>

// Every environment variable the engine reads, in one table: its name, what kind of value it takes and what it does.
// `--help` prints the table. Read them through Env:: (never getenv/_dupenv_s directly) so a new switch shows up here.
//
// Reads are live (the environment can change under a unit test that sets TARTARUS_MUTE), so a hot path keeps its own
// `static const` copy, as it always has.
//
// Flags are on when the variable is set to anything but "" or "0".

// X(Id, "NAME", Kind, "help")   Kind: Flag | Int | Float | Str | List (';'-separated)
#define TARTARUS_ENV_VARS(X)                                                                                           \
    /* Harness runs */                                                                                                  \
    X(Hidden, "TARTARUS_HIDDEN", Flag, "harness runs: hidden (the default now; kept for old scripts)")                \
    X(Show, "TARTARUS_SHOW", Flag, "harness runs: show the window (they are hidden by default)")                      \
    X(Mute, "TARTARUS_MUTE", Flag, "start with the master bus muted")                                                 \
    X(UnlockedFps, "TARTARUS_UNLOCKED_FPS", Flag, "VSync off and no FPS cap, whatever the prefs say (test runs)")     \
    X(WeaponLab, "TARTARUS_WEAPON_LAB", Flag, "same as --weapon-lab (run-weapon-lab.cmd)")                            \
    X(SeeThrough, "TARTARUS_SEE_THROUGH", Flag, "force the see-through (transparent) editor window")                  \
    X(PerfWarmup, "TARTARUS_PERF_WARMUP", Int, "--perf-bench warm-up frames before each phase")                       \
    X(PerfPlays, "TARTARUS_PERF_PLAYS", Int, "--perf-bench: Plays per scene (Stop + Play again, each measured)")      \
    X(PerfPaced, "TARTARUS_PERF_PACED", Str, "--perf-bench: paced frames, 'vsync' or an FPS cap (with TARTARUS_SHOW=1)") \
    X(PerfCsv, "TARTARUS_PERF_CSV", Str, "--perf-bench: append each phase's hitch report to this CSV file")           \
    X(PerfMachine, "TARTARUS_PERF_MACHINE", Str, "--perf-bench: the machine label printed with every phase")          \
    X(AssetCost, "TARTARUS_ASSET_COST", Str, "--perf-bench: append each phase's per-asset cost table to this CSV")    \
    X(TexturePruneAfterOpenMb, "TARTARUS_TEXTURE_PRUNE_AFTER_OPEN_MB", Int,                                           \
      "smoke: prune Library/Textures to N MB once a scene opens; evicts every other entry (later scenes re-decode)")  \
    X(PerfTurn, "TARTARUS_PERF_TURN", Float, "--perf-bench: the player view turns this many degrees a second in Play") \
    X(MemReport, "TARTARUS_MEM_REPORT", Str, "smoke harness: write per-scene model memory snapshots to this folder")  \
    X(OpenAll, "TARTARUS_OPEN_ALL", Flag, "smoke shots: open every door/drawer on the first frame")                   \
    X(LightsOn, "TARTARUS_LIGHTS_ON", Flag, "smoke shots: 1 = every light circuit on, 0 = as the switches start")     \
    X(LightsOnly, "TARTARUS_LIGHTS_ONLY", Str, "smoke shots: only these ';'-separated light circuits on (leak checks)") \
    X(TourMaxPoints, "TARTARUS_TOUR_MAX_POINTS", Int, "--gi-tour: the scene's Max point shadows for this run (perf sweeps)") \
    X(ExpPointPcfOff, "TARTARUS_EXP_POINT_PCF_OFF", Flag, "A/B: point-light shadows take the single hard compare (tent PCF off)")     X(ExpGiFadeAOff, "TARTARUS_EXP_GI_FADE_A_OFF", Flag, "A/B: GI volumes ignore their per-face Fade Min / Max (Fade A off)")     X(VolInscatterCap, "TARTARUS_VOL_INSCATTER_CAP", Float, "volumetric fog: soft cap on the integrated in-scatter luminance (A/B; 0 = off)") \
    X(ShotCameras, "TARTARUS_SHOT_CAMERAS", List, "--smoke-shots: 'name:x,y,z,yaw,pitch;...' poses to capture")  \
    X(ShotStart, "TARTARUS_SHOT_START", Int, "--smoke-shots: frame of the first shot-camera capture (default 40)")    \
    X(ShotFov, "TARTARUS_SHOT_FOV", Float, "--smoke-shots: Scene-view FOV for shot cameras")                          \
    X(ShotSize, "TARTARUS_SHOT_SIZE", Str, "--smoke-shots / cinematic: Scene-view render size WxH")                    \
    X(Cinematic, "TARTARUS_CINEMATIC", Str, "--smoke-shots: fly a camera path json, record it at 60 fps")              \
    X(EditorTestInstance, "TARTARUS_EDITOR_TEST_INSTANCE", Str, "harness runs: own scratch user folder")              \
    X(RestartFakeBuild, "TARTARUS_RESTART_FAKE_BUILD", Str, "Rebuild & Restart test hook: ok|fail, no CMake/relaunch")  \
    X(EditorTestScale, "TARTARUS_EDITOR_TEST_SCALE", Float, "--editor-tests: UI scale override")                      \
    X(EditorTestSize, "TARTARUS_EDITOR_TEST_SIZE", Str, "--editor-tests: window size WxH")                            \
    X(EditorTestShow, "TARTARUS_EDITOR_TEST_SHOW", Flag, "--editor-tests: show the window (same as TARTARUS_SHOW)")   \
    X(EditorTestDeadline, "TARTARUS_EDITOR_TEST_DEADLINE", Float, "--editor-tests: watchdog deadline in minutes")     \
    X(EditorTestShots, "TARTARUS_EDITOR_TEST_SHOTS", Str, "--editor-tests: folder for failure screenshots")           \
    X(EditorTestExclude, "TARTARUS_EDITOR_TEST_EXCLUDE", List, "--editor-tests: test names to skip")                  \
    X(EditorTestShard, "TARTARUS_EDITOR_TEST_SHARD", Str, "--editor-tests: run shard i/n")                            \
    X(EditorTestDump, "TARTARUS_EDITOR_TEST_DUMP", Str, "--editor-tests: on failure, dump this window's widgets")     \
    X(MotionDemo, "TARTARUS_MOTION_DEMO", Str, "MotionDemo: output .mp4 path")                                        \
    X(Ffmpeg, "TARTARUS_FFMPEG", Str, "MotionDemo: ffmpeg.exe path")                                                  \
    /* NPC tests */                                                                                                     \
    X(NpcTestScene, "NPC_TEST_SCENE", Str, "--npc-test: scene name (tests/scenes/, else scenes/) instead of the default")             \
    X(NpcTestSeconds, "NPC_TEST_SECONDS", Float, "--npc-test: run length override")                                   \
    X(NpcTestRecord, "NPC_TEST_RECORD", Str, "--npc-test: record frames to this folder")                              \
    X(NpcTestTrace, "NPC_TEST_TRACE", Str, "--npc-test: write trace.csv to this folder (no frames; NPC_TEST_RECORD writes both)") \
    X(MmViewClips, "TARTARUS_MMVIEW_CLIPS", Str, "--npc-test mmview: the takes to play, 'Name[@start s];...'")          \
    X(MmViewOrbit, "TARTARUS_MMVIEW_ORBIT", Flag, "--npc-test mmview: the Scene view goes once round the body per take")  \
    X(TestbedParts, "TESTBED_PARTS", Str, "--npc-test testbed: only these parts (letters A-F, e.g. C or AC)")       \
    X(MmTune, "TARTARUS_MM_TUNE", Str, "motion matching experiments: tuning overrides read at startup, 'Key=value,...' (MmTune in FirstPersonBodyMotion.cpp lists the keys) - no rebuild") \
    X(MmCatchUp, "TARTARUS_MM_CATCHUP", Str, "motion matching: '1' turns the First Person Body's MM Body Catch-Up on, '0' off, for this run (unset: the component's)") \
    X(ArmSteadyRide, "TARTARUS_ARM_STEADY_RIDE", Float, "the First Person Body's Arm Steady Ride (0..1) for this run (unset: the component's)") \
    X(GroundAccel, "TARTARUS_GROUND_ACCEL", Str, "the player's Ground Accel / Decel Time for this run, 'accel,decel' in s (unset: the controller's)") \
    X(Decide, "TARTARUS_DECIDE", Str, "--npc-test decide: the take - 'ride' (first person, armed walk and jog), 'accel' (starts and stops) or 'catchup' (standing 180 flicks)") \
    X(DecideView, "TARTARUS_DECIDE_VIEW", Str, "--npc-test decide: 'tp' records the third-person view, else first person") \
    X(PosesWeapon, "TARTARUS_POSES_WEAPON", Str, "--npc-test tpposes: the weapon - 'ak', '870' or 'rev'") \
    X(PosesView, "TARTARUS_POSES_VIEW", Str, "--npc-test tpposes: 'fp' records the eye, else the third-person shoulder") \
    X(MmPoseDump, "TARTARUS_MM_POSE_DUMP", Str, "motion matching: when the database loads with a rig, write each frame's arm pose (upper arms out from the shoulder line, elbows bent; from FK on the rig) and its exclusions to this CSV") \
    X(TestbedLegs, "TARTARUS_TESTBED_LEGS", Str, "--npc-test testbed/mmplayer/mmstress: only the legs matching these comma-separated names (* wildcards), each from its part's last placement leg; checks naming a leg that didn't run are skipped") \
    X(TestbedStart, "TARTARUS_TESTBED_START", Str, "--npc-test testbed/mmplayer/mmstress: where legs start - 'canonical' (every leg from the fresh, settled body plus its one leg before) or 'leg=from;...' (from: leg names joined by +, or state:gait[,move=x/y][,view=deg][,secs=s]); only those legs run") \
    X(Combos, "TARTARUS_COMBOS", Str, "--npc-test combos: the weapons, comma-separated (ak, 870, rev; default ak)") \
    X(CombosCells, "TARTARUS_COMBOS_CELLS", Str, "--npc-test combos: only the cells whose id (weapon/action/state, e.g. ak/reload_tac/walk) matches one of these comma-separated patterns (* wildcards)") \
    X(CombosTrace, "TARTARUS_COMBOS_TRACE", Str, "--npc-test combos: each cell's frames (lead-in and action) as <dir>/<cell>.csv: the matched take, the pose step, the chest, the world gun and hands") \
    X(CombosCam, "TARTARUS_COMBOS_CAM", Str, "--npc-test combos: the recorded world-body view - 'close' (the chest and gun from 1 m), 'back' (the whole body from behind); default the whole body from the front right") \
    X(AnimOverlay, "TARTARUS_ANIM_OVERLAY", Str, "the animation debug overlay (F10) for this run, whatever the editor setting: 'on' (drawn and recording), 'rec' (recording only), 'off'; its timings print every 1200 frames") \
    X(NpcStepHz, "TARTARUS_NPC_STEP_HZ", Float, "--npc-test: the fixed game step's rate (default 60; e.g. 144 runs a scenario as the editor at 144 fps steps it - the per-frame limits were set at 60)")     X(NpcStepHitch, "TARTARUS_NPC_STEP_HITCH", Float, "--npc-test: every ~0.25 s one step this many seconds long (a hitch, e.g. 0.05), the rest at the fixed step - the editor's uneven frames")     X(NpcStepJitter, "TARTARUS_NPC_STEP_JITTER", Int, "--npc-test: the game step varies frame to frame, seeded by this number (0 or unset: off) - stretches of a steady 30-144 fps, of uneven steps, of 1/144 and 1/30 s by turns, and 50-100 ms spikes (NpcTest::StepDt); the game seconds stay the scenario's own")     X(AnimCam, "TARTARUS_ANIM_CAM", Str, "the animation debug overlay's camera (Shift+F10) for this run: 'fp', 'chase' or 'feet'") \
    X(AnimReplay, "TARTARUS_ANIM_REPLAY", Str, "--npc-test animreplay: the saved moment (Ctrl+F10, a .tanim file) to play again") \
    X(AnimReplayMode, "TARTARUS_ANIM_REPLAY_MODE", Str, "--npc-test animreplay: 'playback' (the recorded poses, what was seen; the default when the moment has them), 'resim' (the body simulated again from the recorded input, seeded; the default without poses) or 'fresh' (resim from a fresh body)") \
    X(AnimSaveAt, "TARTARUS_ANIM_SAVE_AT", Float, "save a moment (as Ctrl+F10 does) once the overlay's recording reaches this many seconds (harness runs)") \
    X(CombosClips, "TARTARUS_COMBOS_CLIPS", Str, "--npc-test combos: replay each flagged cell recorded every frame into <dir>/<cell>/") \
    X(NpcTestBare, "NPC_TEST_BARE", Flag, "--npc-test: spawn NPCs (and undress the player's body) without outfits")                                   \
    X(NpcTestDoorsOnly, "NPC_TEST_DOORS_ONLY", Str, "--npc-test doors: only doors whose name contains this")          \
    X(NpcTestDoorsTrace, "NPC_TEST_DOORS_TRACE", Flag, "--npc-test doors: trace")                                     \
    X(NpcTestRoamPoints, "NPC_TEST_ROAM_POINTS", List, "--npc-test roam: 'x y z;...' points to walk")                 \
    X(NpcTestRoamStraight, "NPC_TEST_ROAM_STRAIGHT", Flag, "--npc-test roam: walk straight, no route")                \
    X(NpcTestRoamTrace, "NPC_TEST_ROAM_TRACE", Flag, "--npc-test roam: trace feet")                                   \
    X(DecalStress, "TARTARUS_DECAL_STRESS", Flag, "--npc-test: decal stress mode")                                    \
    /* Traces and probes */                                                                                             \
    X(FoleyFeetLog, "FOLEY_FEET_LOG", Flag, "trace footstep foley")                                                    \
    X(MoverTrace, "MOVER_TRACE", Flag, "unit tests: trace the character mover")                                       \
    X(MicroBench, "TARTARUS_MICROBENCH", Flag, "unit tests: print opt-in micro-timings")                              \
    X(PumpTrace, "TARTARUS_PUMP_TRACE", Flag, "trace the asset library pump")                                         \
    X(ProbeLog, "TARTARUS_PROBE_LOG", Flag, "log reflection probe captures")                                          \
    X(ProbeDump, "TARTARUS_PROBE_DUMP", Str, "dump reflection probe faces to this folder")                            \
    X(GiBakeEmissive, "TARTARUS_GI_EMISSIVE", Float, "--bake-gi: emission kept in the captures (default 0)")            \
    X(GiBakeBounces, "TARTARUS_GI_BOUNCES", Int, "--bake-gi: light bounces to bake (default 2)")                      \
    X(GiBakeFaceNudge, "TARTARUS_GI_FACE_NUDGE", Float, "--bake-gi: metres a box-face probe is captured inside (default 0.15; 0 = on the face)") \
    X(GiBakeTrace, "TARTARUS_GI_BAKE_TRACE", Flag, "--bake-gi: log the shadow-slot holders of every probe batch")     \
    X(GiBakeLiveClocks, "TARTARUS_GI_BAKE_LIVE_CLOCKS", Flag, "--bake-gi: leave the clocks running (A/B vs the pinned bake clock)") \
    X(SkinAudit, "TARTARUS_SKIN_AUDIT", Flag, "log skinning audit")                                                   \
    X(TrisReport, "TARTARUS_TRIS_REPORT", Int, "print a triangle report on this frame")                               \
    X(HizStats, "TARTARUS_HIZ_STATS", Flag, "print Hi-Z culling stats")                                               \
    X(SampleHitchMs, "TARTARUS_SAMPLE_HITCH_MS", Float, "--perf-sample: keep only frames over this many ms")          \
    X(SampleFocus, "TARTARUS_SAMPLE_FOCUS", Str, "--perf-sample: report call chains through this function")           \
    X(HoverEntity, "TARTARUS_HOVER_ENTITY", Str, "harness runs: hover pre-highlight this entity (by name), not the cursor") \
    X(SampleUnder, "TARTARUS_SAMPLE_UNDER", List, "--perf-sample: report time under these functions")                 \
    X(NodesPivots, "TARTARUS_NODES_PIVOTS", Flag, "--model-nodes: keep FBX pivot nodes")                              \
    X(GlDebug, "TARTARUS_GL_DEBUG", Flag, "GL debug output in Release builds")                                                     \
    X(ForceFboIncomplete, "TARTARUS_FORCE_FBO_INCOMPLETE", Str, "test hook: fail FBOs whose owner contains this (set but empty: all)")         \
    X(GlassFullCapture, "TARTARUS_GLASS_FULL_CAPTURE", Flag, "editor glass: capture the full window")                 \
    /* Kill switches */                                                                                                 \
    X(NoHiz, "TARTARUS_NO_HIZ", Flag, "disable Hi-Z occlusion culling")                                               \
    X(NoGpuCull, "TARTARUS_NO_GPU_CULL", Flag, "disable GPU-driven culling (G-2): the CPU builds the draw lists")      \
    X(GpuCullVerify, "TARTARUS_GPU_CULL_VERIFY", Flag, "debug: compare GPU culling with the CPU's every frame (slow)") \
    X(NoMdi, "TARTARUS_NO_MDI", Flag, "disable multi-draw indirect")                                                  \
    X(NoGpuScene, "TARTARUS_NO_GPU_SCENE", Flag, "disable the persistent GPU scene buffers")                          \
    X(NoSlotState, "TARTARUS_NO_SLOT_STATE", Flag, "multi-draw batches bind probes + GI mask per batch (no per-slot state)") \
    X(SlotStateLead, "TARTARUS_SLOT_STATE_LEAD", Flag, "A/B: every copy of an instance group takes its lead's slot state") \
    X(FragmentSsboLimit, "TARTARUS_FRAGMENT_SSBO_LIMIT", Int, "test: treat GL_MAX_FRAGMENT_SHADER_STORAGE_BLOCKS as this (8 = the GL 4.3 minimum)") \
    X(NoShadowSlotDirty, "TARTARUS_NO_SHADOW_SLOT_DIRTY", Flag, "still local lights re-check every caster every frame (no slot-change skip)") \
    X(ShadowCacheVerify, "TARTARUS_SHADOW_CACHE_VERIFY", Flag, "debug: check every local-shadow skip against the full signature")     \
    X(NoMeshArena, "TARTARUS_NO_MESH_ARENA", Flag, "disable the static mesh arena")                                   \
    X(NoModelCache, "TARTARUS_NO_MODEL_CACHE", Flag, "import models from their files (skip Library/Models)")          \
    X(NoTexturePrefetch, "TARTARUS_NO_TEXTURE_PREFETCH", Flag, "scene open: decode material textures one by one")    \
    X(TextureDigest, "TARTARUS_TEXTURE_DIGEST", Flag, "log a pixel hash for every texture file decoded")             \
    X(NoProgramCache, "TARTARUS_NO_PROGRAM_CACHE", Flag, "compile every shader program (skip Library/ShaderCache)")    \
    X(NoSkinArena, "TARTARUS_NO_SKIN_ARENA", Flag, "disable the skinned mesh arena")                                  \
    X(NoPreskin, "TARTARUS_NO_PRESKIN", Flag, "disable compute pre-skinning")                                         \
    X(NoSkinCull, "TARTARUS_NO_SKIN_CULL", Flag, "pre-skin characters no pass drew last frame")                       \
    X(NoAsyncUpload, "TARTARUS_NO_ASYNC_UPLOAD", Flag, "disable async texture/mesh uploads")                          \
    X(NoCascadeAlternate, "TARTARUS_NO_CASCADE_ALTERNATE", Flag, "render every sun cascade every frame")              \
    X(NoSunCasterCache, "TARTARUS_NO_SUN_CASTER_CACHE", Flag, "A/B: group + build the sun casters' multi-draws every frame (no reuse)") \
    X(NoSunCasterDelta, "TARTARUS_NO_SUN_CASTER_DELTA", Flag, "A/B: refill every sun caster every frame (no change-log delta)") \
    X(NoSunGatherReuse, "TARTARUS_NO_SUN_GATHER_REUSE", Flag, "A/B: gather the sun casters every frame (no padded-cascade reuse)") \
    X(SkyLutEveryFrame, "TARTARUS_SKY_LUT_EVERY_FRAME", Flag, "A/B: rewrite the sky-view LUTs every frame (no unchanged-input skip)") \
    X(SunFarRefresh, "TARTARUS_SUN_FAR_REFRESH", Int, "frames between sun cascade 2-3 redraws (2..8, default 4; 2 = alternate frames)") \
    X(NoEngineVariants, "TARTARUS_NO_ENGINE_VARIANTS", Flag, "disable engine shader variants")                        \
    X(NoFur, "TARTARUS_NO_FUR", Flag, "disable fur rendering")                                                        \
    X(NoGrass, "TARTARUS_NO_GRASS", Flag, "disable grass rendering")                                                  \
    X(NoImpostors, "TARTARUS_NO_IMPOSTORS", Flag, "draw the LOD levels instead of the octahedral impostors")          \
    X(ImpostorDistance, "TARTARUS_IMPOSTOR_DISTANCE", Float, "metres where the impostors start (overrides the sets')")  \
    X(NoSubstrate, "TARTARUS_NO_SUBSTRATE", Flag, "disable decal substrate")                                          \
    X(NoAnimPrefetch, "TARTARUS_NO_ANIM_PREFETCH", Flag, "disable animation clip prefetch")                           \
    X(NoUiThrottle, "TARTARUS_NO_UI_THROTTLE", Flag, "disable the asset browser UI throttle")                         \
    /* Paths and audio */                                                                                               \
    X(AssetRoot, "TARTARUS_ASSET_ROOT", Str, "engine asset folder override")                                          \
    X(MmSource, "TARTARUS_MM_SOURCE", Str, "--bake-motion: the mocap pack folder (anims, rig, manifest.json)")        \
    X(AudioCapture, "AUDIO_CAPTURE", Str, "write the audio output to this WAV file")                                  \
    X(LocalAppData, "LOCALAPPDATA", Str, "(Windows) user data root")

namespace Env {

enum class Kind { Flag, Int, Float, Str, List };

enum class Var {
#define TARTARUS_ENV_ENUM(id, name, kind, help) id,
    TARTARUS_ENV_VARS(TARTARUS_ENV_ENUM)
#undef TARTARUS_ENV_ENUM
    Count
};

struct Info {
    const char* Name;
    Kind Type;
    const char* Help;
};
const Info& Describe(Var v);

// Whether the variable is set at all (even to "0").
bool IsSet(Var v);
// The raw value, or `fallback` when unset.
std::string Str(Var v, const std::string& fallback = {});
// Set to anything but "" or "0".
bool Flag(Var v);
// The value as a number, or `fallback` when unset or not a number.
int Int(Var v, int fallback);
float Float(Var v, float fallback);

// Tests only: sets (or, with nullptr, clears) the variable for this process.
void Set(Var v, const char* value);

// The table, for --help.
std::string HelpText();

} // namespace Env
