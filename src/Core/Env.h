#pragma once

#include <string>

// Every environment variable the engine reads, in one table: its name, what kind of value it takes and what it does.
// `--help` prints the table. Read them through Env:: (never getenv/_dupenv_s directly) so a new switch shows up here.
//
// Reads are live (the environment can change under a unit test), so a hot path keeps its own
// `static const` copy, as it always has.
//
// Flags are on when the variable is set to anything but "" or "0".

// X(Id, "NAME", Kind, "help")   Kind: Flag | Int | Float | Str | List (';'-separated)
#define TARTARUS_ENV_VARS(X)                                                                                           \
    /* Harness runs */                                                                                                  \
    X(Hidden, "TARTARUS_HIDDEN", Flag, "harness runs: hidden (the default now; kept for old scripts)")                \
    X(Show, "TARTARUS_SHOW", Flag, "harness runs: show the window (they are hidden by default)")                      \
    X(UnlockedFps, "TARTARUS_UNLOCKED_FPS", Flag, "VSync off and no FPS cap, whatever the prefs say (test runs)")     \
    X(PerfWarmup, "TARTARUS_PERF_WARMUP", Int, "--perf-bench warm-up frames before each phase")                       \
    X(PerfPlays, "TARTARUS_PERF_PLAYS", Int, "--perf-bench: Plays per scene (Stop + Play again, each measured)")      \
    X(PerfTorch, "TARTARUS_PERF_TORCH", Flag, "--perf-bench: the player's flashlight on in the Play phases")          \
    X(PerfPaced, "TARTARUS_PERF_PACED", Str, "--perf-bench: paced frames, 'vsync' or an FPS cap (with TARTARUS_SHOW=1)") \
    X(PerfCsv, "TARTARUS_PERF_CSV", Str, "--perf-bench: append each phase's hitch report to this CSV file")           \
    X(PerfMachine, "TARTARUS_PERF_MACHINE", Str, "--perf-bench: the machine label printed with every phase")          \
    X(Golden, "TARTARUS_GOLDEN", Str, "--smoke-test: 'check' each scene's Scene view against tests/golden, or 'update' the references") \
    X(GoldenDir, "TARTARUS_GOLDEN_DIR", Str, "--smoke-test with TARTARUS_GOLDEN: the reference folder (default tests/golden)") \
    X(RequireAssets, "TARTARUS_REQUIRE_ASSETS", Flag, "--unit-tests: a test skipped for missing project content fails (a full checkout's gate run)") \
    X(GoldenTolerance, "TARTARUS_GOLDEN_TOLERANCE", Float, "--smoke-test with TARTARUS_GOLDEN: fraction of pixels allowed to differ (default 0.005)") \
    X(TexturePruneAfterOpenMb, "TARTARUS_TEXTURE_PRUNE_AFTER_OPEN_MB", Int,                                           \
      "smoke: prune Library/Textures to N MB once a scene opens; evicts every other entry (later scenes re-decode)")  \
    X(PerfTurn, "TARTARUS_PERF_TURN", Float, "--perf-bench: the player view turns this many degrees a second in Play") \
    X(LightsOn, "TARTARUS_LIGHTS_ON", Flag, "--smoke-shots: 1 = every light circuit on, 0 = as the switches start")     \
    X(LightsOnly, "TARTARUS_LIGHTS_ONLY", Str, "--smoke-shots: only these ';'-separated light circuits on (leak checks)") \
    X(ShotCameras, "TARTARUS_SHOT_CAMERAS", Str, "--smoke-shots: 'name:x,y,z,yaw,pitch;...' Scene-view poses to capture") \
    X(ShotStart, "TARTARUS_SHOT_START", Int, "--smoke-shots: frame of the first shot-camera capture (default 40)")    \
    X(ShotFov, "TARTARUS_SHOT_FOV", Float, "--smoke-shots: Scene-view FOV for the shot cameras")                      \
    X(LiveGI, "TARTARUS_LIVE_GI", Int, "harness: -1 leave the scene's Live GI setting, 0 off, 1 on")                \
    X(VoxelView, "TARTARUS_VOXEL_VIEW", Int, "harness: draw Live GI's voxel scene over the view (0 albedo, 1 normals, 2 levels, 3 coverage, 4 lit)") \
    X(CameraShots, "TARTARUS_CAMERA_SHOTS", Str, "--smoke-test: Play each scene, capture the player camera's views as PNGs here") \
    X(CameraShotsPitch, "TARTARUS_CAMERA_SHOTS_PITCH", Float, "--smoke-test with TARTARUS_CAMERA_SHOTS: the weapon shots look this many degrees up (negative: down, e.g. -50 to see the hands and cuffs with the sights up)") \
    X(CameraShotsOrbit, "TARTARUS_CAMERA_SHOTS_ORBIT", Flag, "--smoke-test with TARTARUS_CAMERA_SHOTS: with the sights up, also film the hands and cuffs from eight sides (weapon_fp_ads_orbit_*)") \
    X(WeaponSoak, "TARTARUS_WEAPON_SOAK", Str, "--smoke-test: Play each scene with random moves and gun presses, report pops of the first-person gun (and capture them) here") \
    X(WeaponSoakFrames, "TARTARUS_WEAPON_SOAK_FRAMES", Str, "--smoke-test with TARTARUS_WEAPON_SOAK: capture and trace every frame in this range (\"first-last\") to look at a pop") \
    X(WeaponSoakLook, "TARTARUS_WEAPON_SOAK_LOOK", Int, "--smoke-test with TARTARUS_WEAPON_SOAK: 1 also looks around (down to the feet, turning), a separate script stream") \
    X(TestDaylight, "TARTARUS_TEST_DAYLIGHT", Int, "1: Play runs at midday with no fog and a neutral exposure (to look at bodies and hands, not the mood); Stop restores the scene") \
    X(WeaponSoakAt, "TARTARUS_WEAPON_SOAK_AT", Str, "--smoke-test with TARTARUS_WEAPON_SOAK: \"x y z\" the feet start here (a room to look at)") \
    X(WeaponSoakSpectate, "TARTARUS_WEAPON_SOAK_SPECTATE", Str, "--smoke-test with TARTARUS_WEAPON_SOAK: \"side up forward\" (m, the body's frame) film the captured range from there, looking at the chest") \
    X(FpArmsView, "TARTARUS_FP_ARMS_VIEW", Str, "first person, one body: body (default) | rig: the first-person rig's own arms drawn, the body's off the camera (the reference to compare with) | both") \
    X(FirstShotProbe, "TARTARUS_FIRST_SHOT_PROBE", Int, "--smoke-test: 1 Plays each scene, fires single shots from both guns and logs the frames around each (a first shot costing more than its later ones)") \
    X(FirstShotCaptures, "TARTARUS_FIRST_SHOT_CAPTURES", Str, "--smoke-test with TARTARUS_FIRST_SHOT_PROBE: capture the Game view of each shot's frame as PNGs here") \
    X(WeaponSoakSeed, "TARTARUS_WEAPON_SOAK_SEED", Int, "--smoke-test with TARTARUS_WEAPON_SOAK: the script's seed (another run of presses)") \
    X(LocoShots, "TARTARUS_LOCO_SHOTS", Str, "--smoke-test: Play each scene, drive the player body through its locomotion and capture stills + video frames here") \
    X(NoLocoLean, "TARTARUS_NO_LOCO_LEAN", Flag, "the player's body without its locomotion lean (A/B recordings)")       \
    X(ShotsUntil, "TARTARUS_SHOTS_UNTIL", Str, "with TARTARUS_RIFLE_SHOTS / TARTARUS_SHOTGUN_SHOTS / TARTARUS_LOCO_SHOTS: end the run after the segment of this name (a quick look at the early ones)") \
    X(AnimTune, "TARTARUS_ANIM_TUNE", Str, "third-person gun pose tuning for captures: name=value pairs, comma-separated (lift, lean, upright, minlean, neck, gun, roll, reach, blade)") \
    X(ShotsVideoCam, "TARTARUS_SHOTS_VIDEO_CAM", Str, "with the shot harnesses: film every frame not taken by a still's own camera from \"right up forward\" (m from the chest, the body's facing), looking at the chest") \
    X(ShotsHandDump, "TARTARUS_SHOTS_HANDDUMP", Flag, "with the shot harnesses: write hand_dump.csv, each step's hand and finger bones in the gun root's frame (for checking the hands against the gun mesh offline)") \
    X(ShotsContact, "TARTARUS_SHOTS_CONTACT", Flag, "with the shot harnesses: write contact_frames.bin and contact_model_*.bin, each step's skin palettes of the body and the third-person gun with their meshes (for checking the body, hands and props against the gun offline: tools/anim/contact_check.py)") \
    X(ShotsVideo, "TARTARUS_SHOTS_VIDEO", Flag, "with TARTARUS_SHOTGUN_SHOTS: also capture video frames (every other step, into video/)") \
    X(ShotsFrom, "TARTARUS_SHOTS_FROM", Str, "with TARTARUS_RIFLE_SHOTS / TARTARUS_SHOTGUN_SHOTS / TARTARUS_LOCO_SHOTS: after the first (setup) segment, skip ahead to the segment of this name") \
    X(PlayerBody, "TARTARUS_PLAYER_BODY", Str, "the player's model (project-relative) instead of the outfit, e.g. assets/Characters/Quantum/Models/European/Quantum_Body_Full.fbx to review poses on the bare body") \
    X(RifleShots, "TARTARUS_RIFLE_SHOTS", Str, "--smoke-test: as TARTARUS_LOCO_SHOTS, the body armed: rifle stances, fire, reloads, draw / holster") \
    X(GripCloseups, "TARTARUS_GRIP_CLOSEUPS", Flag, "with TARTARUS_RIFLE_SHOTS / TARTARUS_SHOTGUN_SHOTS: each still also gets three close-ups of the hands on the gun (right, left, front)") \
    X(FpShoulderHoldHip, "TARTARUS_FP_SHOULDER_HOLD_HIP", Str, "with TARTARUS_RIFLE_SHOTS: the body's shoulders follow the rig's this much at the hip (PlayerBody::FirstPersonShoulderHoldHip; empty: as built)") \
    X(FpHoldUp, "TARTARUS_FP_HOLD_UP", Str, "with TARTARUS_RIFLE_SHOTS: knee,lag (degrees) of the hip hold looking up (FirstPersonWeapon::HoldPitchUpKnee / HoldPitchUpLag, the eye-hung hold; empty: as built)") \
    X(FpStrideLock, "TARTARUS_FP_STRIDE_LOCK", Int, "with TARTARUS_RIFLE_SHOTS: 0 the first-person walk and sprint loops play on their own clock (not in step with the legs), to compare") \
    X(ViewMotion, "TARTARUS_VIEW_MOTION", Int, "0: the first-person view's own motion off (the lean, stride roll and landing, and the view following an action), to compare") \
    X(FpRelaxedIdle, "TARTARUS_FP_RELAXED_IDLE", Int, "with TARTARUS_RIFLE_SHOTS: 0 first person standing still keeps the aimed idle (the old crouched stance, to compare)") \
    X(ShotgunShots, "TARTARUS_SHOTGUN_SHOTS", Str, "--smoke-test with TARTARUS_WEAPON a shotgun: its hold, fire and pump, per-round reloads, holster / draw (stills)") \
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
    /* Player tuning */                                                                                                                            \
    X(StartUnarmed, "TARTARUS_START_UNARMED", Flag, "Play starts unarmed even under a harness (guns picked up from Weapon Pickups), as the game does") \
    X(NoPlayerBody, "TARTARUS_NO_PLAYER_BODY", Flag, "Play without the player's animated body (the bodiless walker)") \
    X(Weapon, "TARTARUS_WEAPON", Str, "Play with this weapon file (project-relative, e.g. weapons/remington870.weapon.json; unset: the starting weapon)")     X(GroundAccel, "TARTARUS_GROUND_ACCEL", Str, "the player's ground move for this run, 'accelTime,decelTime[,maxAccel,maxBrake,maxCut]' (s, m/s^2; unset: the controller's)") \
    /* Traces and probes */                                                                                             \
    X(MoverTrace, "MOVER_TRACE", Flag, "unit tests: trace the character mover")                                       \
    X(VerifyTransformWrites, "TARTARUS_VERIFY_TRANSFORM_WRITES", Flag, "check every moved transform was logged (on in the harness runs)") \
    X(MicroBench, "TARTARUS_MICROBENCH", Flag, "unit tests: print opt-in micro-timings")                              \
    X(PumpTrace, "TARTARUS_PUMP_TRACE", Flag, "trace the asset library pump")                                         \
    X(ProbeLog, "TARTARUS_PROBE_LOG", Flag, "log reflection probe captures")                                          \
    X(ProbeDump, "TARTARUS_PROBE_DUMP", Str, "dump reflection probe faces to this folder")                            \
    X(GiBakeEmissive, "TARTARUS_GI_EMISSIVE", Float, "--bake-gi: emission kept in the captures (default 0)")            \
    X(GiBakeBounces, "TARTARUS_GI_BOUNCES", Int, "--bake-gi: light bounces to bake (default 2)")                      \
    X(GiBakeFaceNudge, "TARTARUS_GI_FACE_NUDGE", Float, "--bake-gi: metres a box-face probe is captured inside (default 0.15; 0 = on the face)") \
    X(GiBakeTrace, "TARTARUS_GI_BAKE_TRACE", Flag, "--bake-gi: log the shadow-slot holders of every probe batch")     \
    X(GiBakeLiveClocks, "TARTARUS_GI_BAKE_LIVE_CLOCKS", Flag, "--bake-gi: leave the clocks running (A/B vs the pinned bake clock)") \
    X(TrisReport, "TARTARUS_TRIS_REPORT", Int, "print a triangle report on this frame")                               \
    X(HizStats, "TARTARUS_HIZ_STATS", Flag, "print Hi-Z culling stats")                                               \
    X(HoverEntity, "TARTARUS_HOVER_ENTITY", Str, "harness runs: hover pre-highlight this entity (by name), not the cursor") \
    X(GlDebug, "TARTARUS_GL_DEBUG", Flag, "GL debug output in Release builds")                                                     \
    X(ForceFboIncomplete, "TARTARUS_FORCE_FBO_INCOMPLETE", Str, "test hook: fail FBOs whose owner contains this (set but empty: all)")         \
    /* Kill switches */                                                                                                 \
    X(NoHiz, "TARTARUS_NO_HIZ", Flag, "disable Hi-Z occlusion culling")                                               \
    X(NoMdi, "TARTARUS_NO_MDI", Flag, "disable multi-draw indirect")                                                  \
    X(NoGpuScene, "TARTARUS_NO_GPU_SCENE", Flag, "disable the persistent GPU scene buffers")                          \
    X(NoSlotState, "TARTARUS_NO_SLOT_STATE", Flag, "multi-draw batches bind probes + GI mask per batch (no per-slot state)") \
    X(SlotStateLead, "TARTARUS_SLOT_STATE_LEAD", Flag, "A/B: every copy of an instance group takes its lead's slot state") \
    X(MaterialTableLimit, "TARTARUS_MATERIAL_TABLE_LIMIT", Int, "test: hold at most this many material records (reclaim and overflow)") \
    X(FragmentSsboLimit, "TARTARUS_FRAGMENT_SSBO_LIMIT", Int, "test: treat GL_MAX_FRAGMENT_SHADER_STORAGE_BLOCKS as this (8 = the GL 4.3 minimum)") \
    X(NoShadowSlotDirty, "TARTARUS_NO_SHADOW_SLOT_DIRTY", Flag, "still local lights re-check every caster every frame (no slot-change skip)") \
    X(ShadowCacheVerify, "TARTARUS_SHADOW_CACHE_VERIFY", Flag, "debug: check every local-shadow skip against the full signature")     \
    X(NoMeshArena, "TARTARUS_NO_MESH_ARENA", Flag, "disable the static mesh arena")                                   \
    X(NoModelCache, "TARTARUS_NO_MODEL_CACHE", Flag, "import models from their files (skip Library/Models)")          \
    X(NoTexturePrefetch, "TARTARUS_NO_TEXTURE_PREFETCH", Flag, "scene open: decode material textures one by one")    \
    X(TextureDigest, "TARTARUS_TEXTURE_DIGEST", Flag, "log a pixel hash for every texture file decoded")             \
    X(NoProgramCache, "TARTARUS_NO_PROGRAM_CACHE", Flag, "compile every shader program (skip Library/ShaderCache)")    \
    X(NoAsyncUpload, "TARTARUS_NO_ASYNC_UPLOAD", Flag, "disable async texture/mesh uploads")                          \
    X(NoMaterialTable, "TARTARUS_NO_MATERIAL_TABLE", Flag, "A/B: material parameters as per-draw uniforms (no table)") \
    X(NoBindless, "TARTARUS_NO_BINDLESS", Flag, "A/B: no bindless textures (materials bind their maps per draw)")     \
    X(NoCascadeAlternate, "TARTARUS_NO_CASCADE_ALTERNATE", Flag, "render every sun cascade every frame")              \
    X(NoSunCasterCache, "TARTARUS_NO_SUN_CASTER_CACHE", Flag, "A/B: group + build the sun casters' multi-draws every frame (no reuse)") \
    X(NoSunCasterDelta, "TARTARUS_NO_SUN_CASTER_DELTA", Flag, "A/B: refill every sun caster every frame (no change-log delta)") \
    X(NoSunGatherReuse, "TARTARUS_NO_SUN_GATHER_REUSE", Flag, "A/B: gather the sun casters every frame (no padded-cascade reuse)") \
    X(SkyLutEveryFrame, "TARTARUS_SKY_LUT_EVERY_FRAME", Flag, "A/B: rewrite the sky-view LUTs every frame (no unchanged-input skip)") \
    X(SunFarRefresh, "TARTARUS_SUN_FAR_REFRESH", Int, "frames between sun cascade 2-3 redraws (2..8, default 4; 2 = alternate frames)") \
    X(NoEngineVariants, "TARTARUS_NO_ENGINE_VARIANTS", Flag, "disable engine shader variants")                        \
    X(NoGrass, "TARTARUS_NO_GRASS", Flag, "disable grass rendering")                                                  \
    X(NoImpostors, "TARTARUS_NO_IMPOSTORS", Flag, "draw the LOD levels instead of the octahedral impostors")          \
    X(ImpostorDistance, "TARTARUS_IMPOSTOR_DISTANCE", Float, "metres where the impostors start (overrides the sets')")  \
    X(NoSubstrate, "TARTARUS_NO_SUBSTRATE", Flag, "disable decal substrate")                                          \
    X(NoUiThrottle, "TARTARUS_NO_UI_THROTTLE", Flag, "disable the asset browser UI throttle")                         \
    /* Audio           */                                                                                             \
    X(AudioOff, "TARTARUS_AUDIO_OFF", Flag, "no audio device: the game runs silent (CI, headless runs)")              \
    X(Mute, "TARTARUS_MUTE", Flag, "start with the output muted (everything mixes as ever, silently)")                \
    X(AudioCapture, "TARTARUS_AUDIO_CAPTURE", Str, "record the master output to this WAV file for the whole session") \
    /* Paths           */                                                                                               \
    X(AssetRoot, "TARTARUS_ASSET_ROOT", Str, "engine asset folder override")                                          \
    X(AnimSource, "TARTARUS_ANIM_SOURCE", Str, "--bake-anims: the folder the config's source packs sit in")             \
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
