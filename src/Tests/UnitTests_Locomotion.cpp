// Locomotion (slice 2): the library manifest read into clip metadata (contacts -> sync markers, footsteps, the root
// motion's signs), the gaits' measured speeds and caps, root-motion following and the distance-matched stop, transition
// clips' start offsets and the self-transition guard, foot-marker sync across loops that start on different feet, and
// the player's speed picks from the gaits. Synthetic data only: nothing here needs the character or the library.

#include "UnitTestSupport.h"

#include "AnimClip.h"
#include "AnimGraph.h"
#include "LibraryClips.h"
#include "LocomotionGaits.h"
#include "Player.h"

#include <cmath>
#include <memory>
#include <string>
#include <vector>

using namespace Anim;

namespace {

bool Near(float a, float b, float eps = 1e-3f) { return std::fabs(a - b) <= eps; }

const char* kManifest = R"({
  "schema": 1, "output": "assets/Animations/Library",
  "clips": [
    { "id": "P_Stand_Jog_F_Loop", "file": "P/a.tanim", "pack": "P", "stance": "Stand", "gait": "Jog", "dir": "F",
      "kind": "Loop", "loop": true, "length": 0.8, "speed": 3.5, "turnDeg": 0.0, "loopSeamCm": 0.4,
      "contacts": { "l": [[0.7, 0.1]], "r": [[0.3, 0.5]] },
      "footsteps": [ { "foot": "r", "t": 0.3 }, { "foot": "l", "t": 0.7 } ] },
    { "id": "P_Stand_Jog_F_Stop", "file": "P/b.tanim", "pack": "P", "stance": "Stand", "gait": "Jog", "dir": "F",
      "kind": "ToStandLU", "loop": false, "length": 1.0, "speed": 0.8, "turnDeg": 90.0, "flags": ["x"],
      "contacts": { "l": [[0.0, 0.2], [0.6, 1.0]], "r": [[0.3, 1.0]] },
      "leftHandIk": [[0.0, 1.0], [1.0, 0.5]],
      "rootVelocity": { "forward": [3.0, 1.5, 0.0], "lateral": [0.2, 0.1, 0.0], "yawRate": [0.5, 0.0, 0.0], "rate": 2 } },
    { "id": "P_Stand_Run_FL_Loop", "file": "P/c.tanim", "pack": "P", "stance": "Stand", "gait": "Run", "dir": "FL",
      "kind": "Loop", "loop": true, "length": 0.6, "speed": 6.0,
      "contacts": { "l": [], "r": [[0.2, 0.3]] }, "footsteps": [ { "foot": "r", "t": 0.2 } ] },
    { "file": "P/no_id.tanim" }
  ] })";

void TestManifestParse() {
    std::vector<LibraryClipInfo> clips;
    std::vector<std::string> problems;
    std::string err;
    CHECK(ParseLibraryManifest(kManifest, clips, &err, &problems));
    CHECK(clips.size() == 3); // the one without an id is skipped
    const ClipMeta& loop = clips[0].Meta;
    CHECK(loop.Loop && Near(loop.Length, 0.8f) && Near(loop.Speed, 3.5f));
    CHECK(clips[0].Gait == "Jog" && clips[0].Dir == "F" && Near(clips[0].LoopSeamCm, 0.4f));
    // Contacts as authored (the left one wraps the loop's end); a marker where each window opens: right then left.
    CHECK(loop.Contacts[0].size() == 1 && Near(loop.Contacts[0][0].Start, 0.7f) && Near(loop.Contacts[0][0].End, 0.1f));
    CHECK(loop.SyncMarkers.size() == 2);
    CHECK(loop.SyncMarkers[0].Foot == 1 && Near(loop.SyncMarkers[0].Time, 0.3f));
    CHECK(loop.SyncMarkers[1].Foot == 0 && Near(loop.SyncMarkers[1].Time, 0.7f));
    CHECK(loop.InContact(0, 0.05f) && loop.PhaseAt(0.4f) == FootPhase::LU);
    // Footsteps become events.
    CHECK(loop.Events.size() == 2 && loop.Events[0].Name == "footstep_r" && loop.Events[1].Name == "footstep_l");
    CHECK(loop.Events[0].Hash == AnimHash("footstep_r"));
    // The stop: no marker for the left window already open at 0; one each for the plants after.
    const ClipMeta& stop = clips[1].Meta;
    CHECK(stop.SyncMarkers.size() == 2);
    CHECK(stop.SyncMarkers[0].Foot == 1 && Near(stop.SyncMarkers[0].Time, 0.3f));
    CHECK(stop.SyncMarkers[1].Foot == 0 && Near(stop.SyncMarkers[1].Time, 0.6f));
    // Root motion in the runtime's signs: lateral + left -> Right negative; yaw rad/s + left -> degrees/s + right negative.
    CHECK(stop.RootMotion.size() == 3 && Near(stop.RootMotionRate, 2.0f));
    CHECK(Near(stop.RootMotion[0].Forward, 3.0f) && Near(stop.RootMotion[0].Right, -0.2f));
    CHECK(Near(stop.RootMotion[0].YawRate, -glm::degrees(0.5f)));
    CHECK(Near(stop.TurnDeg, -90.0f));
    CHECK(stop.LeftHandIK.size() == 2 && Near(stop.LeftHandIKAt(0.5f), 0.75f));
    CHECK(clips[1].Flags.size() == 1);
    // A loop with one foot's plants missing gets them mirrored half a cycle on, and says so.
    const ClipMeta& run = clips[2].Meta;
    CHECK(run.Contacts[0].size() == 1 && Near(run.Contacts[0][0].Start, 0.5f) && Near(run.Contacts[0][0].End, 0.0f));
    CHECK(run.SyncMarkers.size() == 2 && run.SyncMarkers[0].Foot == 1 && run.SyncMarkers[1].Foot == 0);
    CHECK(run.Events.size() == 2);
    CHECK(problems.size() == 1 && problems[0].find("P_Stand_Run_FL_Loop") == 0);
    // Not a manifest.
    CHECK(!ParseLibraryManifest("{\"x\": 1}", clips, &err));
    CHECK(!ParseLibraryManifest("not json", clips, &err));
}

void TestMarkersFromContacts() {
    ClipMeta m;
    m.Loop = true;
    m.Length = 1.0f;
    // A plant over the seam written as two windows: [0.8, 1.0] and [0.0, 0.2]: one landing (0.8), not two.
    m.Contacts[0] = {{0.0f, 0.2f}, {0.8f, 1.0f}};
    m.Contacts[1] = {{0.3f, 0.7f}};
    const std::vector<SyncMarker> k = MarkersFromContacts(m);
    CHECK(k.size() == 2 && Near(k[0].Time, 0.3f) && k[0].Foot == 1 && Near(k[1].Time, 0.8f) && k[1].Foot == 0);
}

LibraryClipInfo Loop(const char* stance, const char* gait, const char* dir, const char* kind, float speed) {
    LibraryClipInfo i;
    i.Id = std::string("P_") + stance + "_" + gait + "_" + dir + "_" + kind;
    i.Pack = "P";
    i.Stance = stance;
    i.Gait = gait;
    i.Dir = dir;
    i.Kind = kind;
    i.Meta.Loop = true;
    i.Meta.Length = 1.0f;
    i.Meta.Speed = speed;
    return i;
}

LocomotionGaits TestGaitTable() {
    std::vector<LibraryClipInfo> c;
    const char* dirs[8] = {"F", "FR", "R", "BR", "B", "BL", "L", "FL"};
    for (int d = 0; d < 8; ++d) {
        c.push_back(Loop("Stand", "Walk", dirs[d], d == 3 || d == 5 ? "BkPdLoop" : "Loop", 1.2f + 0.01f * d));
        c.push_back(Loop("Stand", "Jog", dirs[d], d == 3 || d == 5 ? "BkPdLoop" : "Loop", d == 4 ? 2.6f : 3.5f));
        c.push_back(Loop("Crouch", "Walk", dirs[d], "Loop", 1.0f));
    }
    for (const char* d : {"F", "FR", "R", "L", "FL"}) c.push_back(Loop("Stand", "Run", d, "Loop", 6.5f));
    // Ignored: another pack, a circling loop, a back-pedal loop where a plain one exists.
    LibraryClipInfo other = Loop("Stand", "Run", "B", "Loop", 9.0f);
    other.Pack = "Q";
    c.push_back(other);
    c.push_back(Loop("Stand", "Run", "B", "CIRLoop", 9.0f));
    c.push_back(Loop("Stand", "Jog", "L", "BkPdLoop", 9.0f));
    return LocomotionGaits::FromLibrary(c, "P", "Stand", "Crouch");
}

void TestGaits() {
    const LocomotionGaits g = TestGaitTable();
    CHECK(g.Valid());
    CHECK(Near(g.SpeedAt(Gait::Jog, -90.0f), 3.5f)); // the plain loop, not the back-pedal one
    CHECK(Near(g.SpeedAt(Gait::Run, 0.0f), 6.5f));
    CHECK(Near(g.SpeedAt(Gait::Jog, 157.5f), 0.5f * (3.5f + 2.6f))); // between BR and B
    // No backward run: none that way, and the top speed backward is the jog's; crouched, the crouch walk's.
    CHECK(g.SpeedAt(Gait::Run, 180.0f) == 0.0f && g.SpeedAt(Gait::Run, 112.0f) == 0.0f);
    CHECK(Near(g.MaxSpeed(180.0f, false), 2.6f));
    CHECK(Near(g.MaxSpeed(0.0f, false), 6.5f));
    CHECK(Near(g.MaxSpeed(0.0f, true), 1.0f));
    CHECK(Near(g.SpeedAt(Gait::Run, 90.0f), 6.5f)); // exactly on a slot with a loop
    // Speed <-> gait coordinate, both ways.
    CHECK(Near(g.GaitCoordinate(0.6f, 0.0f, false), 0.5f));
    CHECK(Near(g.GaitCoordinate(3.5f, 0.0f, false), 2.0f));
    CHECK(Near(g.GaitCoordinate(5.0f, 0.0f, false), 2.0f + 1.5f / 3.0f));
    CHECK(Near(g.GaitCoordinate(9.0f, 0.0f, false), 3.0f));
    CHECK(Near(g.GaitCoordinate(9.0f, 180.0f, false), 2.0f)); // stays at the jog backward
    for (float c : {0.3f, 1.0f, 1.7f, 2.0f, 2.4f, 3.0f})
        CHECK(Near(g.GaitCoordinate(g.SpeedAtCoordinate(c, 0.0f, false), 0.0f, false), c));
    CHECK(Near(g.SpeedAtCoordinate(3.0f, 180.0f, false), 2.6f));
    CHECK(Near(g.SpeedAtCoordinate(3.0f, 0.0f, true), 1.0f));
    CHECK(Near(g.GaitCoordinate(0.5f, 0.0f, true), 0.5f));
}

void TestPlayerGaitSpeeds() {
    const LocomotionGaits g = TestGaitTable();
    // No physics: the player moves in the air, where the move reaches its target at once (AirAccelTime 0).
    // First person (where Play starts) the body strafes; over the shoulder it turns to face the move unless aiming.
    auto speedFor = [&](glm::vec2 move, bool walk, bool sprint, bool aim, bool third = false) {
        Player p;
        p.Gaits = &g;
        p.ScriptedMove = true;
        p.View.SetThirdPerson(third);
        for (int i = 0; i < (third ? 120 : 1); ++i) {
            p.ScriptMove = move;
            p.ScriptWalk = walk;
            p.ScriptSprint = sprint;
            p.ScriptAim = aim;
            p.Update(1.0f / 60.0f, false);
        }
        return p.WishSpeed;
    };
    CHECK(Near(speedFor({0, 1}, false, false, false), 3.5f));  // jog by default
    CHECK(Near(speedFor({0, 1}, true, false, false), 1.2f));   // walk held
    CHECK(Near(speedFor({0, 1}, false, true, false), 6.5f));   // sprint held: the run
    CHECK(Near(speedFor({0, 0.5f}, false, false, false), g.SpeedAtCoordinate(1.0f, 0.0f, false))); // a stick half way
    // Relaxed over the shoulder, the body turns to face the move: backward input moves at the forward speeds.
    CHECK(Near(speedFor({0, -1}, false, true, false, true), 6.5f));
    // Strafing (aiming, or in first person), backward tops out at the jog.
    CHECK(Near(speedFor({0, -1}, false, true, true, true), 2.6f));
    CHECK(Near(speedFor({0, -1}, false, true, false), 2.6f));
    // Without gaits: the controller's own speeds.
    Player p;
    p.ScriptedMove = true;
    p.ScriptMove = glm::vec2(0, 1);
    p.Update(1.0f / 60.0f, false);
    CHECK(Near(p.WishSpeed, p.MoveSpeed));
}

ClipMeta StopCurve() {
    // 3 m/s to 0 linearly over 1 s (30 keys a second), with a slight lean to the right.
    ClipMeta m;
    m.Loop = false;
    m.Length = 1.0f;
    m.RootMotionRate = 30.0f;
    for (int i = 0; i <= 30; ++i) m.RootMotion.push_back({3.0f * (1.0f - i / 30.0f), 0.0f, 0.0f});
    return m;
}

void TestRootMotion() {
    ClipMeta m = StopCurve();
    CHECK(Near(m.RootMotionAt(0.5f).Forward, 1.5f));
    CHECK(Near(m.RootMotionAt(2.0f).Forward, 0.0f)); // clamped past the end
    // Distance: the area under the curve.
    CHECK(Near(m.RootDelta(0.0f, 1.0f).y, 1.5f, 2e-3f));
    CHECK(Near(m.RootDelta(0.5f, 1.0f).y, 0.375f, 2e-3f));
    // Speed matching: a stop entered at 1.5 m/s starts half way; a start (rising) at 2 m/s two thirds in.
    CHECK(Near(m.SpeedMatchTime(1.5f), 0.5f, 2e-3f));
    CHECK(m.SpeedMatchTime(5.0f) == 0.0f);  // entered faster than the stop ever moves: from its start
    CHECK(Near(m.SpeedMatchTime(0.0f), 1.0f, 2e-3f));
    // Distance matching: 0.375 m still to go half way (1.5 (1 - t)^2 m left at t); more than the clip goes: its start;
    // none: where it stops moving (a millimetre short of it).
    CHECK(Near(m.DistanceMatchTime(0.375f), 0.5f, 3e-3f));
    CHECK(m.DistanceMatchTime(2.0f) == 0.0f);
    CHECK(m.DistanceMatchTime(0.0f) > 0.95f && m.DistanceMatchTime(0.0f) <= 1.0f);
    ClipMeta start;
    start.Loop = false;
    start.Length = 1.0f;
    for (int i = 0; i <= 30; ++i) start.RootMotion.push_back({3.0f * i / 30.0f, 0.0f, 0.0f});
    CHECK(Near(start.SpeedMatchTime(2.0f), 2.0f / 3.0f, 2e-3f));
    CHECK(Near(start.SpeedMatchTime(9.0f), 1.0f));
    CHECK(start.SpeedMatchTime(0.0f) == 0.0f);
    // A turn while walking: 1 m/s forward turning right at 90 deg/s for 1 s ends 2/pi right and 2/pi forward.
    ClipMeta turn;
    turn.Loop = false;
    turn.Length = 1.0f;
    turn.RootMotion.assign(31, RootMotionKey{1.0f, 0.0f, 90.0f});
    const glm::vec3 d = turn.RootDelta(0.0f, 1.0f);
    CHECK(Near(d.x, 2.0f / 3.14159265f, 3e-3f) && Near(d.y, 2.0f / 3.14159265f, 3e-3f) && Near(d.z, 90.0f, 0.05f));
    // No curve, a turn: the even rate.
    ClipMeta tip;
    tip.Loop = true;
    tip.Length = 0.5f;
    tip.TurnDeg = -40.0f;
    CHECK(tip.HasRootMotion() && Near(tip.RootMotionAt(0.2f).YawRate, -80.0f));
    CHECK(Near(tip.RootDelta(0.0f, 1.0f).z, -80.0f, 0.05f)); // two cycles
}

// A clip keyed only by its metadata (one pose): enough for the state machine's timing.
std::unique_ptr<KeyedPoseClip> MetaClip(const Skeleton& s, const ClipMeta& m) {
    auto c = std::make_unique<KeyedPoseClip>();
    c->M = m;
    c->M.Finalize();
    c->Times = {0.0f};
    c->Keys = {s.Bind};
    return c;
}

Skeleton OneBone() {
    Skeleton s;
    s.AddBone("root", -1, LocalTRS{});
    return s;
}

const char* kStopGraph = R"({
  "layers": [ { "name": "loco", "entry": "Move",
    "states": [ { "name": "Idle", "clip": "idle" }, { "name": "Move", "clip": "jog" } ],
    "transitions": [
      { "from": "Move", "to": "Idle", "kind": "clip", "matchSpeed": true, "when": [ { "param": "wishSpeed", "op": "<", "value": 0.1 } ],
        "clips": [ { "clip": "stop", "angle": 0 } ] },
      { "from": "Idle", "to": "Move", "kind": "clip", "when": [ { "param": "wishSpeed", "op": ">", "value": 0.1 } ],
        "clips": [ { "clip": "pivot", "angle": 0, "start": 0.3 } ] },
      { "from": "Move", "to": "Move", "kind": "clip", "when": [ { "param": "transitionClip", "op": "==", "value": 0 },
                                                                 { "param": "wishDirection", "op": ">", "value": 135, "abs": true } ],
        "clips": [ { "clip": "pivot", "angle": 180 } ] } ] } ] })";

void TestDistanceMatchedStop() {
    const Skeleton s = OneBone();
    MapClipProvider clips;
    ClipMeta loop;
    loop.Loop = true;
    loop.Length = 0.8f;
    loop.Speed = 3.0f;
    clips.Add("jog", MetaClip(s, loop));
    clips.Add("idle", MetaClip(s, loop));
    clips.Add("stop", MetaClip(s, StopCurve()));
    ClipMeta pivot = StopCurve();
    pivot.Length = 2.0f;
    clips.Add("pivot", MetaClip(s, pivot));
    AnimGraphDef def;
    std::string err;
    CHECK(def.FromJson(kStopGraph, &err));
    AnimGraphInstance g;
    CHECK(g.Bind(def, s, clips));
    Pose out;
    AnimParams p;
    p.Speed = 1.5f; // slowing already when the input lets go
    p.WishSpeed = 0.0f;
    g.Update(1.0f / 60.0f, p, out);
    CHECK(g.CurrentStateName(0) == "Idle" && g.PlayingTransitionClip(0));
    const float t0 = g.TransitionClipTime(0);
    CHECK(Near(t0, 0.5f, 2e-3f)); // entered where the stop moves at 1.5 m/s
    // The capsule follows the clip's root velocity to its end: it covers exactly the clip's remaining distance.
    const ClipMeta& m = g.TransitionClip(0)->Meta();
    float travelled = 0.0f;
    for (int i = 0; i < 600 && g.PlayingTransitionClip(0); ++i) {
        travelled += m.RootMotionAt(g.LeadClipTime(0)).Forward / 60.0f;
        g.Update(1.0f / 60.0f, p, out);
    }
    CHECK(!g.PlayingTransitionClip(0));
    CHECK(Near(travelled, m.RootDelta(t0, m.Length).y, 0.03f));
    CHECK(Near(travelled, 0.375f, 0.03f));
    // A transition clip's start offset.
    p.WishSpeed = 2.0f;
    g.Update(1.0f / 60.0f, p, out);
    CHECK(g.CurrentStateName(0) == "Move" && Near(g.TransitionClipTime(0), 0.3f, 1e-4f));
    // The self-transition (a pivot) fires once and not again while its clip plays.
    for (int i = 0; i < 200 && g.PlayingTransitionClip(0); ++i) g.Update(1.0f / 60.0f, p, out);
    p.WishDirection = 170.0f;
    g.Update(1.0f / 60.0f, p, out);
    CHECK(g.PlayingTransitionClip(0));
    const float started = g.TransitionClipTime(0);
    for (int i = 0; i < 30; ++i) g.Update(1.0f / 60.0f, p, out);
    CHECK(g.PlayingTransitionClip(0) && Near(g.TransitionClipTime(0), started + 0.5f, 1e-3f));
}

const char* kBrakeStopGraph = R"({
  "layers": [ { "name": "loco", "entry": "Move",
    "states": [ { "name": "Idle", "clip": "idle" }, { "name": "Move", "clip": "jog" } ],
    "transitions": [
      { "from": "Move", "to": "Idle", "kind": "clip", "matchDistance": true, "when": [ { "param": "wishSpeed", "op": "<", "value": 0.1 } ],
        "clips": [ { "clip": "stop", "angle": 0 } ] } ] } ] })";

// A stop fitted to the brake: the body brakes on its own (3 m/s, a 0.06 s time constant: 0.18 m), and the clip is held
// where it has as far to go as the body, never moving it; once the body stands the clip plays out its settle.
void TestBrakeFittedStop() {
    const Skeleton s = OneBone();
    MapClipProvider clips;
    ClipMeta loop;
    loop.Loop = true;
    loop.Length = 0.8f;
    loop.Speed = 3.0f;
    clips.Add("jog", MetaClip(s, loop));
    clips.Add("idle", MetaClip(s, loop));
    ClipMeta stop = StopCurve();
    stop.Length = 1.5f; // a settle after the motion ends at 1 s
    clips.Add("stop", MetaClip(s, stop));
    AnimGraphDef def;
    std::string err;
    CHECK(def.FromJson(kBrakeStopGraph, &err));
    AnimGraphInstance g;
    CHECK(g.Bind(def, s, clips));
    Pose out;
    AnimParams p;
    const float dt = 1.0f / 60.0f, tau = 0.06f;
    float v = 3.0f;
    p.Speed = v;
    p.WishSpeed = 0.0f;
    p.StopDistance = v * tau;
    g.Update(dt, p, out);
    CHECK(g.CurrentStateName(0) == "Idle" && g.PlayingTransitionClip(0) && g.TransitionClipMatchesDistance(0));
    const ClipMeta& m = g.TransitionClip(0)->Meta();
    CHECK(Near(m.RootDelta(g.TransitionClipTime(0), m.Length).y, 0.18f, 0.01f)); // entered 0.18 m from its end
    float last = g.TransitionClipTime(0);
    bool fitted = true, monotonic = true;
    int braking = 0;
    while (v > 0.0f && braking < 120) {
        v *= std::exp(-dt / tau);
        if (v < 0.01f) v = 0.0f;
        p.Speed = v;
        p.StopDistance = v * tau;
        g.Update(dt, p, out);
        const float t = g.TransitionClipTime(0);
        monotonic = monotonic && t >= last - 1e-6f;
        if (v > 0.0f) fitted = fitted && Near(m.RootDelta(t, m.Length).y, v * tau, 0.01f);
        last = t;
        ++braking;
    }
    CHECK(fitted && monotonic && braking < 60); // the body stands within a second; the clip kept pace with it
    CHECK(g.PlayingTransitionClip(0));          // and the clip is still settling
    for (int i = 0; i < 120 && g.PlayingTransitionClip(0); ++i) g.Update(dt, p, out);
    CHECK(!g.PlayingTransitionClip(0) && g.CurrentStateName(0) == "Idle");
}

const char* kSyncGraph = R"({
  "blendSpaces": { "move": { "x": "direction", "y": "gaitSpeed", "sync": "markers",
      "samples": [ { "clip": "a", "x": 0, "y": 1 }, { "clip": "b", "x": 90, "y": 1 } ] } },
  "layers": [ { "name": "loco", "states": [ { "name": "Move", "blendSpace": "move" } ] } ] })";

void TestCyclicMarkerSync() {
    const Skeleton s = OneBone();
    MapClipProvider clips;
    // a: right lands at 0.3, left at 0.7. b (a different length): left lands at 0.1, right at 0.6.
    ClipMeta a;
    a.Loop = true;
    a.Length = 0.8f;
    a.Contacts[1] = {{0.3f, 0.5f}};
    a.Contacts[0] = {{0.7f, 0.1f}};
    a.SyncMarkers = MarkersFromContacts(a);
    ClipMeta b;
    b.Loop = true;
    b.Length = 1.0f;
    b.Contacts[0] = {{0.1f, 0.4f}};
    b.Contacts[1] = {{0.6f, 0.9f}};
    b.SyncMarkers = MarkersFromContacts(b);
    clips.Add("a", MetaClip(s, a));
    clips.Add("b", MetaClip(s, b));
    AnimGraphDef def;
    std::string err;
    CHECK(def.FromJson(kSyncGraph, &err));
    AnimGraphInstance g;
    CHECK(g.Bind(def, s, clips));
    Pose out;
    AnimParams p;
    p.Direction = 45.0f;
    p.GaitSpeed = 1.0f;
    // The two stay on the same foot all the way round (with phase sync they would not: b's plants are elsewhere).
    bool samePhase = true;
    int checked = 0;
    for (int i = 0; i < 120; ++i) {
        g.Update(1.0f / 60.0f, p, out);
        if (g.PlayCount(0) != 2) continue;
        const FootPhase pa = g.PlayClip(0, 0)->Meta().PhaseAt(g.PlayTime(0, 0));
        const FootPhase pb = g.PlayClip(0, 1)->Meta().PhaseAt(g.PlayTime(0, 1));
        if (pa != FootPhase::Any && pb != FootPhase::Any) {
            samePhase = samePhase && pa == pb;
            ++checked;
        }
    }
    CHECK(checked > 20);
    CHECK(samePhase);
}

void TestStridePhase() {
    // a: right lands at 0.3, left at 0.7 (0.8 s): 0 and 0.5 on the landings, even between them, round the seam.
    ClipMeta a;
    a.Loop = true;
    a.Length = 0.8f;
    a.Contacts[1] = {{0.3f, 0.5f}};
    a.Contacts[0] = {{0.7f, 0.1f}};
    a.SyncMarkers = MarkersFromContacts(a);
    CHECK(Near(a.StridePhaseAt(0.3f), 0.0f, 1e-4f));
    CHECK(Near(a.StridePhaseAt(0.5f), 0.25f, 1e-4f));
    CHECK(Near(a.StridePhaseAt(0.7f), 0.5f, 1e-4f));
    CHECK(Near(a.StridePhaseAt(0.1f), 0.75f, 1e-4f)); // 0.2 s past the left landing, of 0.4
    CHECK(Near(a.StridePhaseAt(0.29f), 0.9875f, 1e-3f)); // 0.39 s past the left landing, of 0.4
    // One foot marked: its landing, the cycle even from there.
    ClipMeta one;
    one.Loop = true;
    one.Length = 1.0f;
    one.Contacts[0] = {{0.2f, 0.5f}};
    one.SyncMarkers = MarkersFromContacts(one);
    CHECK(Near(one.StridePhaseAt(0.2f), 0.5f, 1e-4f));
    CHECK(Near(one.StridePhaseAt(0.7f), 0.0f, 1e-4f) || Near(one.StridePhaseAt(0.7f), 1.0f, 1e-4f));
    // A stand (both feet down throughout), a one-shot, no landings: none.
    ClipMeta stand;
    stand.Loop = true;
    stand.Length = 2.0f;
    stand.Contacts[0] = {{0.0f, 2.0f}};
    stand.Contacts[1] = {{0.0f, 2.0f}};
    stand.SyncMarkers = MarkersFromContacts(stand);
    CHECK(stand.StridePhaseAt(0.5f) < 0.0f);
    ClipMeta shot = a;
    shot.Loop = false;
    CHECK(shot.StridePhaseAt(0.5f) < 0.0f);
    ClipMeta bare;
    bare.Loop = true;
    bare.Length = 1.0f;
    CHECK(bare.StridePhaseAt(0.5f) < 0.0f);
    // Through a marker-synced blend of two loops (different lengths, starting on different feet): the leading clip's
    // phase only ever moves on, a little a frame, whichever clip leads.
    const Skeleton s = OneBone();
    MapClipProvider clips;
    ClipMeta b;
    b.Loop = true;
    b.Length = 1.0f;
    b.Contacts[0] = {{0.1f, 0.4f}};
    b.Contacts[1] = {{0.6f, 0.9f}};
    b.SyncMarkers = MarkersFromContacts(b);
    clips.Add("a", MetaClip(s, a));
    clips.Add("b", MetaClip(s, b));
    AnimGraphDef def;
    std::string err;
    CHECK(def.FromJson(kSyncGraph, &err));
    AnimGraphInstance g;
    CHECK(g.Bind(def, s, clips));
    Pose out;
    AnimParams p;
    p.GaitSpeed = 1.0f;
    float was = -1.0f;
    bool steady = true;
    int checked = 0;
    for (int i = 0; i < 240; ++i) {
        p.Direction = 45.0f + 40.0f * std::sin(i * 0.05f); // the lead goes back and forth between them
        g.Update(1.0f / 60.0f, p, out);
        const ClipSource* lead = g.LeadClip(0);
        const float ph = lead ? lead->Meta().StridePhaseAt(g.LeadClipTime(0)) : -1.0f;
        if (ph < 0.0f) {
            steady = false;
            continue;
        }
        if (was >= 0.0f) {
            float d = ph - was;
            d -= std::floor(d);
            steady = steady && d > 0.0f && d < 0.05f;
            ++checked;
        }
        was = ph;
    }
    CHECK(checked > 200);
    CHECK(steady);
}

} // namespace

void RegisterLocomotionTests(UnitTestSupport::TestList& tests) {
    tests.emplace_back("Locomotion: library manifest -> contacts, footsteps, markers, root motion signs", TestManifestParse);
    tests.emplace_back("Locomotion: a plant across a loop's seam is one landing", TestMarkersFromContacts);
    tests.emplace_back("Locomotion: gait speeds from the loops, caps backward and crouched", TestGaits);
    tests.emplace_back("Locomotion: the player's speed picks from the gaits", TestPlayerGaitSpeeds);
    tests.emplace_back("Locomotion: root motion, distance and speed matching", TestRootMotion);
    tests.emplace_back("Locomotion: distance-matched stop, start offset, guarded pivot", TestDistanceMatchedStop);
    tests.emplace_back("Locomotion: a stop fitted to the brake never moves the body", TestBrakeFittedStop);
    tests.emplace_back("Locomotion: foot-marker sync across loops starting on different feet", TestCyclicMarkerSync);
    tests.emplace_back("Locomotion: the stride's phase from the foot landings", TestStridePhase);
}
