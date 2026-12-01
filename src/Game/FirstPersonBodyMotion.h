#pragma once

// The first-person body's motion matching pose source (docs/MOTION_MATCHING_HANDOFF.md, Phase 4).
//
// FirstPersonBody keeps everything it did around the pose - the capsule-led placement, the stair spring, foot IK and
// the foot lock, the eye, the gait phase, the arms - and takes the pose from
// here instead of its locomotion Animator Controller (whose update it then holds: AnimatorControllerComponent::SkipUpdate).
//
//   - One database for every body (SharedMotionDatabase: loaded once, Phase 5's NPCs share it), a MotionMatcher on the body.
//   - The capsule is the simulated character's position: each frame the TrajectoryPredictor is put where the capsule is
//     (position, velocity) with the simulation facing, and predicts from the player's wish velocity and facing (with the
//     capsule's sweep).
//   - Facing (Holden, "Code vs Data Driven Displacement"): a simulation facing - a critically damped spring toward the
//     facing wanted (the view while moving; the Turn Threshold logic standing; SimFacingHalflife) - is what the trajectory
//     is predicted from; the character facing (the drawn body's heading) turns as the matched clip's root turns, and is
//     pulled toward the simulation (CharacterFacingHalflife), never more than MaxFacingOffset off it. The query is in the
//     character's frame, its trajectory the simulation's: a clip's own turn never feeds back into what is asked, and the
//     body turns as the mocap turns - its feet stay planted through a turn. One model standing, moving and in the air.
//   - Movement stays capsule-led. The pose's root is clamped to the capsule (the body stands at its feet; the animation's
//     own travel is never applied). Speed warping: the database plays at capsule speed / the matched frame's root speed
//     (within MinWarp..MaxWarp) - in place of the legacy controller's loop play rate. The search schedule watches the move in the
//     view's frame.
//   - Turn in place: standing still the heading holds until the view is Turn Threshold off it, then the body turns to it
//     (the database's turn-on-the-spot frames, found by the trajectory's facing); TurnInPlaceRate() (measured off the
//     database) is what FirstPersonBody gives Player::MaxYawRate.
//   - The query asks for a style (MotionLabel::Style: what the actor was doing - the bake's label from the take's intent),
//     not a speed band: walk by default, the jog with Shift, the stroll with the Walk action (or a partial stick), crouch
//     crouched - in every direction, so a Shift strafe plays the jog takes' own strafes at their own speed. Standing still it
//     asks for the idle gait and no style. Crouch is also a label filter: crouched, Require Crouch - the pack's own crouch
//     takes, as captured (standing, Forbid it). The jog is the fastest: the pack, shot in a 9 m room, has no sustained
//     sprint - an asset gap, not something faked here (docs/MOTION_MATCHING_HANDOFF.md, "Asset gaps").
//   - Airborne: label-locked playback of a baked jump (Require Airborne finds it; the segment plays from its take-off,
//     time-warped to the jump's flight, and holds its last airborne frame until landing), dead-blended in and out.
//
// The stream's pose is in the Quantum rig's model space under the generated root; its rest facing (0.03 deg on the
// bake) is ignored: the body's +Z is its heading.

#include "MotionMatching/MotionGait.h"
#include "MotionMatching/MotionMatcher.h"
#include "MotionMatching/TrajectoryPredictor.h"

#include <glm/glm.hpp>

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

class Model;
struct LocalTRS;
namespace MmPlayerDebug { struct Snapshot; }

// Experiment knobs (TARTARUS_MM_TUNE="Key=value,..."): the value for `key` when the variable sets it, else `fallback`. Read at
// startup in .cpp files, so an experiment needs no rebuild (docs/MOTION_MATCHING_HANDOFF.md, "Fast iteration"). The keys are
// listed where they are read (FirstPersonBodyMotion::Start, FirstPersonBody::ApplyFootIK, SharedMotionDatabase::Get).
float MmTune(const char* key, float fallback);

// A cooked database shared by every character that plays it, with what is measured off it once.
struct SharedMotionDatabase {
    struct RigShape; // (below)
    MotionDatabase Db;
    GaitSpeedTable Gaits;
    float TurnInPlaceRate = 0.0f; // rad/s: the turn-on-the-spot frames' p75 root yaw rate
    std::uint32_t StartFrame = 0; // the frame the matcher starts on: the first searchable standing idle-take frame
    std::uint32_t HandsUpFrames = 0;   // frames excluded for a hand over its shoulder (HandsUpMargin), pads included
    std::uint32_t CutFrames = 0;       // frames excluded by the hand-cut stretches (Measure's kCuts)
    std::uint32_t NarrowStanceFrames = 0; // idle-take frames excluded for ankles closer than kNarrowStance (m), pads included
    // A frame (not airborne) with either hand more than this (m) over its shoulder is excluded, kHandsUpPad frames either
    // side: the pack's idles catching breath after a run (hands on the head), stretches, pivots with the arms flung up
    // - in the first-person view the hands came up into the camera (the owner's play test 2, Phase 4).
    static constexpr float kHandsUpMargin = -0.02f;
    static constexpr int kHandsUpPad = 6;
    // ... and a slow (root under kBentOverSpeed m/s), standing frame whose chest (spine_05) is tilted more than this off its
    // bind pose's upright: the run takes' ends, the actor bent over with the hands on the knees - it won the idle searches.
    static constexpr float kBentOverDeg = 30.0f;
    static constexpr float kBentOverSpeed = 1.0f;
    std::uint32_t BentOverFrames = 0; // (raw, before the pads)
    // Each excluded run is widened to its whole gesture (Get): its ends, padded, walk out until the frame beyond is at the
    // take's rest on both measures - neither over it by more than kGestureHandRest (m, the higher hand over its shoulder) nor
    // kGestureTiltRest (deg, the chest's tilt) - at most kGestureMax frames further.
    static constexpr float kGestureHandRest = 0.05f, kGestureTiltRest = 5.0f;
    static constexpr int kGestureMax = 120;
    int IdleGestureCuts = -1; // the idle takes' excluded stretches entered mid-gesture (Get; -1: not measured - no rig)
    // Loads `<base>.mmanim` / `.mmdb` once per process per exclusion policy (kept while anything holds it, and the last
    // kKeptLoads loads also after nothing does, across scene switches until shutdown, so a later Play reuses them; a
    // rewritten database, rig file or rig .meta loads afresh). Null (with
    // `error`) when missing. `rig` (the body's driver): the hands-up frames are measured on it and excluded - a load with a rig
    // and one without are different databases (their excluded frames differ), so each is cached under its own key: the
    // base and the rig's file (none: no rig). (The first caller's policy used to win for everyone.)
    static std::shared_ptr<const SharedMotionDatabase> Get(const std::string& base, std::string* error = nullptr, const Model* rig = nullptr);
    // The cache key Get files a load under: the base and the rig's file (`hasRig` false: none).
    static std::string CacheKey(const std::string& base, bool hasRig, const std::string& rigPath);
    // A rebake rewrote `<base>.mmanim` / `.mmdb`: drops every cached load of it (each rig's) and bumps Generation(). A body
    // still holding the old load keeps it alive and sees FirstPersonBodyMotion::Stale(); the next Get reads the new files.
    static void Invalidate(const std::string& base);
    // Lets go of the loads kept after their holders stopped (holders keep theirs). Application shutdown calls it.
    static void ReleaseKept();
    static constexpr size_t kKeptLoads = 2;
    // The files whose write times a kept load remembers: the database's two and, with a rig, its model file and .meta.
    static std::vector<std::string> WatchedFiles(const std::string& base, const std::string& rigPath);
    // Bumped by every Invalidate (starts at 0).
    static std::uint64_t Generation();

    // The first Play's database load ahead of Play: reads `<base>.mmanim` / `.mmdb` and builds the database (the
    // rig-free ~80% of a first Get, ~1.6 s) on the prefetch runner (SetPrefetchRunner: the Play warm-up worker). The
    // next Get of `base` that has to load takes it instead of reading: it waits while the prefetch runs, runs it itself
    // while it is still queued (never two loads), and reads afresh when the files were rewritten since it began or an
    // Invalidate of `base` came in between. Does nothing with no runner, or when a prefetch of `base` is already
    // pending or held, or a kept load of `base` is current. Main thread.
    // With `rig` (RigShape of the body's driver, taken on the main thread), the job also measures the rig's frames (the
    // hands-up / bent-over exclusions, the gaits, the turn and the start: the rest of a first Get, ~0.4 s); Get takes that
    // only when its own rig has the same shape (names, parents, bind pose), else it reads afresh.
    static void Prefetch(const std::string& base, std::shared_ptr<const RigShape> rig = nullptr);
    // Drops a pending or held prefetch (the scene closed, or one without a first-person controller opened): a queued
    // one never runs, a running one's result is thrown away. Main thread.
    static void CancelPrefetch();
    // Whether a prefetch is pending or held, not yet taken by Get or dropped.
    static bool PrefetchPending();
    // Where Prefetch runs its job (null: Prefetch does nothing), and what Get calls around a wait on a running one
    // (true before, false after: the Play warm-up worker runs at normal priority while the main thread waits on it).
    using PrefetchJob = std::function<void(const std::atomic<bool>& cancel)>;
    static void SetPrefetchRunner(std::function<void(PrefetchJob)> run, std::function<void(bool waiting)> onWait = {});
    // Per frame, the higher hand's height over its shoulder (upper arm bone), m, model space of `rig`.
    // ... and (chestTilt) the chest's tilt off its bind pose's upright (deg).
    static std::vector<float> HandOverShoulder(const MotionDatabase& db, const Model& rig, std::vector<float>* chestTilt = nullptr);
    // What the measuring reads of the driver rig, copied on the main thread (no live Model on the worker): node names,
    // parents, bind pose and its globals, and the few nodes it looks up. Same() compares two shapes bit for bit.
    static std::shared_ptr<const RigShape> ShapeOf(const Model& rig);
    // The rest of a first Get once the files are read and built: the rig's exclusions (`rig` non-null), the gaits, the
    // turn on the spot and the start frame. `go` (the prefetch worker) is asked along the way: false stops it (false out).
    static bool Measure(SharedMotionDatabase& db, const std::string& base, const RigShape* rig, const std::function<bool()>& go = {});
    static bool SameShape(const RigShape& a, const RigShape& b);
    // TARTARUS_MM_POSE_DUMP (Measure): each frame's arm pose and exclusions as CSV.
    static void DumpArmPose(const MotionDatabase& db, const RigShape& rig, const std::vector<char>& handsUp, const std::string& path);
    static std::vector<float> HandOverShoulder(const MotionDatabase& db, const RigShape& rig, std::vector<float>* chestTilt = nullptr,
                                               const std::function<bool()>& go = {});
};

class FirstPersonBodyMotion {
public:
    struct Settings {
        float MinWarp = 0.8f, MaxWarp = 1.25f; // speed warping's play rate limits
        // (Holden's demo values, "Code vs Data Driven Displacement": simulation rotation 0.27 s, adjustment 0.2 s, clamp 90 deg.
        // At 0.12 / 0.15 / 45 deg the simulation turned with every sweep of the view faster than the walk data turns: the
        // matcher hopped between poor turning candidates - 6.4 jumps a second looking about, against 2 walking straight.)
        float SimFacingHalflife = 0.4f;        // s: the simulation facing's spring toward the facing wanted (responsiveness)
        float CharacterFacingHalflife = 0.2f;  // s: the character facing's pull toward the simulation's (on top of the clip's turn)
        // ... while a sprint frame plays: the sprint set (the old locomotion's jog) has no curved runs, so its turns are steered -
        // the forward loop plays on while the facing follows. Measured on `M sprint turning` (60 deg/s): at 0.2, 2.25 jumps/s,
        // 17 % cruising, the planted feet sliding 16.7 cm (turning starts stitched); at 0.08, 0.5 jumps/s, 100 %, 2.3 cm.
        float SprintCharacterFacingHalflife = 0.08f;
        // ... and the sprint search weighs where the root goes this many times over (like a strafe): with no curved runs, a turning
        // sprint's trajectory runs off the facing, and at weight 1 the pose kept it out of the diagonal loops once it played anything
        // else - after a flick 180 the turning sprint stitched turning starts (begun from standing) at 3.3 m/s, the planted feet
        // sliding 17.3 cm. (A sprint strafe keeps the strafe's own weight and ignores this one.)
        float SprintTrajPosWeight = 2.0f;
        float MaxFacingOffset = 1.5708f;       // rad (90 deg): the character facing at most this far off the simulation's
        float TakeoffSeconds = 0.12f;          // a jump's segment starts this far before its first airborne frame
        float LandSeconds = 0.25f;             // ... and plays this far past its last before searching again
        float AirDelay = 0.12f;                // s off the ground (no jump) before a fall plays the segment
        float TransitionCost = 0.25f;          // a candidate must beat the playing frame by this much (typical costs 0.6-1.0)
        float StraightSideCost = 0.5f;         // moving straight ahead (within 20 deg of the view): extra cost of a strafe, transition or with-stops take (0: off)
        int MinRunway = 8;                     // frames a candidate must play before its labels change (no dead ends)
        float ForcedPoseWeight = 0.25f;        // MotionMatcher::ForcedPoseWeight (Stage 3: at 1.0 the stops jumped 46.3 / s against 40.7, the crouch 5.1 against 4.9)
        // Standing idle (MotionMatcher::Idle): below this capsule speed (m/s) on an Idle frame, the take plays on while its
        // root 1 s on stays within IdleTravel (m; the pack's idles move it under 0.17 m in a second, p97) and its facing within
        // IdleTurn (rad) - a sanity bound only: standing still the heading follows the take's root turn (the feet stay planted)
        // and the Turn Threshold turns the body back to the view. (At the Turn Threshold's 30 deg, Stand_Idle_LookAround - its
        // root half the shoulder line, past 30 deg in a second on 22 % of its frames - re-searched every 0.8 s.)
        float IdleSpeed = 0.1f, IdleTravel = 0.25f, IdleTurn = 1.571f;
        // Frames (4 s) an idle candidate plays before its labels change. At 3 s, standing from a fresh start re-picked the
        // same 3 s stretch (Stand_Idle_Variations_FO, cut short by the rig's exclusions) at every end, a jump every 3 s; the
        // idle takes keep almost all their idle at 4 s (the crouch idle 53.5 -> 49.5 s).
        int IdleRunway = 240;
        // s: a jump into an idle take from outside one blends this long (MotionMatcher::IdleEntryBlendTime). At the 0.2 s of
        // every other jump, 18 of the course's 31 idle entries turned a bone over 5 deg a frame (the stop's arm swing snapping
        // to the idle's, 11.5 at worst); at 0.5, 2 (7.5 at worst); 0.7 added nothing.
        float IdleEntryBlendTime = 0.5f;
        // s: a jump that crouches or stands up blends this long (MotionMatcher::CrouchToggleBlendTime). At the 0.2 s of every
        // other jump the head fell 0.60 m in 0.08 s crouching (the first-person eye at 114 m/s^2) and rose 0.66 m in 0.10 s
        // standing; at 0.45, 0.28 s and 0.27 s (24 m/s^2).
        float CrouchBlendTime = 0.45f;
        // Quick stops: once the move is let go (standing still, not turning, on the ground, before the idle plays on) only
        // frames that settle (MotionDatabase::SettleIn) within this long are searched, so a stop with steps to go is never
        // picked - with any stop allowed, the body took an extra step or two after the player let go. < 0: any stop.
        float QuickStopSeconds = 0.3f;
        // ... and of the move's own style (MotionLabel::Style; a stop's frames are its cruise's): with no style asked for once
        // still, a walk's stop played a jog strafe's stop - the jog's fists up and a shuffle.
        bool QuickStopStyle = true;
        // The body catching up (Input::CatchUp): turning on the spot, the turn clip plays up to this many times its speed while
        // the simulation facing turns faster than the clip does - the feet step round faster rather than the heading being
        // pulled round over them (the pull's turn is the slide). 1: off.
        float TurnCatchUpWarp = 1.6f;
    };
    struct Input {
        float Dt = 0.0f;
        glm::vec3 Feet{0.0f};      // the capsule's feet (world)
        glm::vec3 Velocity{0.0f};  // the capsule's velocity (world; y is the vertical)
        glm::vec3 Wish{0.0f};      // the move asked for (world, horizontal, m/s)
        float ViewYaw = 0.0f;      // radians, MotionMath::YawOf convention (0 = +Z)
        bool Grounded = true, Crouched = false, Sprint = false, Jumped = false;
        int Style = MotionLabel::StyleWalk; // the style asked for while moving (crouched: StyleCrouch regardless)
        float JumpSpeed = 5.5f, Gravity = -18.0f;
        float TurnThreshold = 0.0f; // radians: standing still, the heading holds within this of the view (0: always faces it)
        float TurnEndAngle = 0.0f;  // radians: a turn on the spot ends this close to the view
        // The body catches up (FirstPersonBodyComponent::MmBodyCatchUp): standing, the view is never held back, so a turn on
        // the spot can trail it further than the turn clips turn - they play faster to meet it (Settings::TurnCatchUpWarp).
        bool CatchUp = false;
        float VelocityHalflife = 0.2f; // s: how the capsule's speed follows the wish (the predictor's spring)
        // The capsule's own law, when it has one (TrajectoryParams::CapsuleLaw): the predictor eases the velocity as the
        // capsule does - time constants up to speed / down from it (s; 0 = at once), the arrive and stop snaps (m/s), each
        // frame of Dt - in place of the spring. CapsuleLaw false: the spring.
        bool CapsuleLaw = false;
        float AccelTime = 0.0f, DecelTime = 0.0f, SnapToGoal = 0.0f, SnapToStop = 0.0f;
        TrajectoryPredictor::SweepFn Sweep; // the capsule's cast (empty: none)
        // A route to follow (Phase 5, the NPCs: the navmesh path's corners, world): moving, the trajectory is predicted along
        // it at the wish's speed, facing the travel (TrajectoryPredictor::PredictAlong), not straight down the wish. Empty: the wish.
        const glm::vec3* Path = nullptr;
        int PathCount = 0;
        float ArriveTime = 0.0f; // s: the path's last point is the goal, its stop eased over this (0: it isn't)
    };

    Settings Config;

    // Where this body's diagnostics go (Start / Stop clear it; Tick fills it): the player's is MmPlayerDebug::Info() (FirstPersonBody
    // sets it), an NPC's its own. Null: none kept (and no debug lines drawn).
    void SetDebug(MmPlayerDebug::Snapshot* d) { m_Debug = d; }

    // Binds the stream to every piece (the driver's pelvis height sets the translation scale for all). False (with
    // `error`) when the database or a binding is missing. `carry`: a stopped body's motion (the same database) plays on from
    // where it was - the frame, its reselect history, the facings, the air state - instead of from the start frame (an
    // outfit change in Play re-takes the pieces; the pose went back to the start frame and the next search replayed what
    // had just been shown).
    bool Start(const std::vector<std::shared_ptr<Model>>& models, size_t driver, std::string& error,
               const FirstPersonBodyMotion* carry = nullptr);
    void Stop();
    // Harness only (--npc-test animreplay, a saved moment played again): the fresh matcher starts at database frame
    // `frame` - the one the recording played - instead of the start frame, so the replay's steps are in step with the
    // recording's. No logic of its own: the matcher's own Reset, right after Start, before the first Tick. Never called
    // in play.
    void SeedForReplay(std::uint32_t frame) {
        if (m_Shared && frame < m_Shared->Db.FrameCount()) m_Matcher.Reset(&m_Shared->Db, frame);
    }
    bool Active() const { return m_Shared != nullptr; }
    // The database was rebaked since Start (SharedMotionDatabase::Invalidate): Start again to play the new one.
    bool Stale() const { return m_Shared && m_Generation != SharedMotionDatabase::Generation(); }

    // The matcher and the heading (`yaw`, in/out, radians about +Y) for this step.
    void Tick(const Input& in, float& yaw);
    // This step's pose onto every piece (the bind pose, the stream's bones over it).
    void Pose(const std::vector<std::shared_ptr<Model>>& models);

    bool Still() const { return m_Still; }       // no move asked: the heading holds (turn in place past the threshold)
    bool Turning() const { return m_Turning; }   // a turn on the spot is under way
    float YawRate() const { return m_YawRate; }  // the character facing's turn rate (rad/s), last step
    bool Airborne() const { return m_Air != Air::None; }
    // The playing frame is of the sprint style (the legacy jog set stands in for the sprint: FirstPersonBody's foot lock).
    bool PlayingSprint() const { return m_Shared && m_Shared->Db.Style(m_Matcher.Frame()) == MotionLabel::StyleSprint; }
    // The clip plays a walking gait (MotionLabel::Walk: the stroll, the walk, the crouch walk), not a jog's or a run's.
    bool PlayingWalkGait() const { return m_Shared && m_Shared->Db.Gait(m_Matcher.Frame()) == MotionLabel::Walk; }
    float TurnInPlaceRate() const { return m_Shared ? m_Shared->TurnInPlaceRate : 0.0f; }
    const GaitSpeedTable& Gaits() const { return m_Shared ? m_Shared->Gaits : m_NoGaits; }
    const MotionDatabase* Database() const { return m_Shared ? &m_Shared->Db : nullptr; }
    const MotionMatcher& Matcher() const { return m_Matcher; }
    float PlayRate() const { return m_Matcher.PlayRate; }
    // The matched frame's own root speed (m/s, as captured) and the capsule's, this step.
    float AnimSpeed() const { return m_AnimSpeed; }
    float CapsuleSpeed() const { return m_CapsuleSpeed; }
    // The debug draw (MotionDebugDraw, HUD line format): the wanted trajectory (yellow), the matched frame's (magenta),
    // the root (green), the matched frame's feet.
    const std::vector<float>& Lines() const { return m_Lines; }

    // One step of the character facing: `yaw` turned by the matched clip's own root turn (`clipTurn`, radians), pulled
    // toward the simulation facing `simYaw` (CharacterFacingHalflife), then clamped to MaxFacingOffset off it.
    static float StepCharacterFacing(float yaw, float clipTurn, float simYaw, const Settings& cfg, float dt);
    // The simulation facing's turn toward the facing wanted (`delta`: the wanted off the simulation's, wrapped to (-pi, pi]).
    // Wrapped afresh each frame, a turn past straight behind swaps sides the frame the wanted facing crosses it - the body,
    // turning one way, turns back the other. A turn holds the side it is turning (`side`: -1, 0, +1, kept between frames)
    // while the wanted facing is within `hold` radians past straight behind, steering just short of it on that side;
    // further past, it turns the short way. Returns the delta to steer by.
    static float HoldTurnSide(float delta, float& side, float hold);
    // The root speed (m/s) and turn rate (rad/s) a database frame's root has, as captured (over +-5 frames in its take).
    static float RootSpeed(const MotionDatabase& db, std::uint32_t frame);
    // The database the player's body plays (Start), resolved: the one PrefetchPlayAssets reads ahead of Play.
    static std::string PlayerDatabase();
    static float RootYawRate(const MotionDatabase& db, std::uint32_t frame);

private:
    enum class Air { None, Rising, Holding, Landing };
    void EnterAir(const Input& in, const MotionMatcher::Input& query);

    std::shared_ptr<const SharedMotionDatabase> m_Shared;
    std::uint64_t m_Generation = 0; // SharedMotionDatabase::Generation() when m_Shared was taken
    GaitSpeedTable m_NoGaits;
    MotionMatcher m_Matcher;
    TrajectoryPredictor m_Predictor;
    std::vector<MotionClipStream::Binding> m_Bind; // per piece
    std::vector<std::vector<LocalTRS>> m_BindPose;
    std::vector<LocalTRS> m_Scratch;
    float m_DesiredYaw = 0.0f, m_YawRate = 0.0f;  // the facing wanted; the character facing's turn rate (rad/s)
    float m_SimYaw = 0.0f, m_SimYawRate = 0.0f;   // the simulation facing and its rate
    float m_TurnSide = 0.0f;                      // the side the simulation facing is turning (HoldTurnSide)
    bool m_HaveYaw = false, m_Still = true, m_Turning = false;
    Air m_Air = Air::None;
    float m_AirTime = 0.0f, m_LandTimer = 0.0f, m_AirRate = 1.0f;
    std::uint32_t m_AirLast = 0;
    float m_WarpRate = 1.0f, m_AnimSpeed = 0.0f, m_CapsuleSpeed = 0.0f;
    int m_MoveStyle = -1; // the style of the last move (the quick stops search its stops: Settings::QuickStopStyle)
    MotionPose m_LastOut; // the last update's output pose (the pose-step metric)
    std::vector<float> m_Lines;
    float m_GroupWeight[MotionFeature::GroupCount] = {}; // the search's feature weights (MotionSearchParams' defaults, or MmTune's)
    MmPlayerDebug::Snapshot* m_Debug = nullptr;
};

// What the player's motion matching did this frame, for the Inspector and --npc-test mmplayer (like BodyDebug).
namespace MmPlayerDebug {
struct Snapshot {
    bool Valid = false;
    std::uint32_t Frame = 0;
    std::string Clip;
    std::uint8_t Flags = 0, Gait = 0;
    int DesiredGait = -1;
    int DesiredStyle = -1, Style = 0; // the style asked for (-1: none, standing still) and the matched frame's
    bool Crouch = false, Sprint = false, Airborne = false, Locked = false, Still = false, Turning = false;
    bool Searched = false, Jumped = false;
    int Searches = 0, Jumps = 0, ForcedByInput = 0, ForcedByEnd = 0;
    std::array<int, MotionMatcher::CauseCount> SearchesBy{}, JumpsBy{}; // MotionMatcher's, by cause (since Start)
    bool Idle = false;   // MotionMatcher::Idle this update
    int IdleRefits = 0;  // idle searches because the continuation stopped fitting (since Start)
    int ForcedByExcluded = 0; // searches forced because the playing frame ran into an excluded one (since Start)
    int RelaxedAvoid = 0, RelaxedRunway = 0, RelaxedStyle = 0, SearchFailed = 0; // MotionMatcher's relaxed searches (since Start)
    int IdleGestureCuts = -1; // SharedMotionDatabase::IdleGestureCuts
    float LastCost = 0.0f, PlayingCost = 0.0f; // the last search: the winner's cost, the playing frame's (-1: it didn't pass)
    double SearchMsAvg = 0.0, SearchMsMax = 0.0;
    float PlayRate = 1.0f, AnimSpeed = 0.0f, CapsuleSpeed = 0.0f;
    float Yaw = 0.0f, DesiredYaw = 0.0f, YawRate = 0.0f, TurnInPlaceRate = 0.0f;
    float SimYaw = 0.0f;       // the simulation facing (radians)
    float FacingOffset = 0.0f; // the character facing off the simulation's (radians, wrapped)
    float ClipTurn = 0.0f;     // the matched clip's own root turn this update (radians)
    float TrajErr = 0.0f;   // the last search: the matched frame's root at +1 s off the wanted one (m)
    float PoseStepDeg = 0.0f; // the worst stream bone's turn between this output pose and the last, per 60 Hz frame (deg) ...
    std::string PoseStepBone; // ... and which bone
    float Query[27] = {}, Matched[27] = {}; // the last search's raw query and the matched frame's raw features
    float MatchedTravel = 0.0f, MatchedTravelDeg = 0.0f; // the matched frame's root 1 s on: how far, and how far off ahead (deg)
    float MatchedAccel = 0.0f; // the matched frame's root acceleration over +-0.5 s in its take (m/s^2): cruising, or a dash's rise / brake
    float RootOffset = 0.0f; // the drawn body's root off the capsule's feet (m, horizontal): the clamp keeps it 0
    std::vector<float> Lines; // FirstPersonBodyMotion::Lines() (the mmplayer scenario draws them)
};
Snapshot& Info();
// Whether the player's body fills Info() (FirstPersonBody::Start): only something that reads it asks (the npc tests). Filled
// every frame it cost the clip name, a copy of the drawn lines and the pose, and three feature arrays, read by nothing in Play.
bool& Wanted();
} // namespace MmPlayerDebug
