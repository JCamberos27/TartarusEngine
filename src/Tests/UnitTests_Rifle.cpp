// The armed third-person body: the graph's carried gun bone and weapon-driven clip time, the aim offset's interpolated
// grid (synthetic); then, with the character and the AK on disk, the rifle graph's state choice, the third-person clip
// events in the weapon file against the clips (measured the same way, and warped onto the action timelines), the
// left hand's grip curve through a reload, the draw's grab and the holster's release, and the muzzle-blocked check
// against a real collider.

#include "UnitTestSupport.h"

#include "AnimBlend.h"
#include "AnimCharacter.h"
#include "AnimClip.h"
#include "AnimGraph.h"
#include "AnimPose.h"
#include "Components.h"
#include "Core/Paths.h"
#include "LibraryClips.h"
#include "LocomotionGaits.h"
#include "Model.h"
#include "World.h"
#include "../Game/Weapons/ClipEventExtraction.h"
#include "../Game/Weapons/FirstPersonWeapon.h"
#include "../Game/Weapons/ThirdPersonWeapon.h"
#include "../Game/Weapons/WeaponDefinition.h"
#include "../Game/Weapons/WeaponTimeWarp.h"
#include "../Physics/PhysicsWorld.h"

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <memory>

using namespace Anim;

namespace {

bool Near(float a, float b, float eps = 1e-4f) { return std::fabs(a - b) <= eps; }
glm::quat Rot(float deg, glm::vec3 axis) { return glm::angleAxis(glm::radians(deg), glm::normalize(axis)); }
LocalTRS At(glm::vec3 t, glm::quat r = glm::quat(1, 0, 0, 0)) {
    LocalTRS l;
    l.T = t;
    l.R = r;
    return l;
}

// ---- synthetic: carry and driven time ----------------------------------------------------------------------------------

// root -> spine -> hand; root -> ikroot -> gun (the gun bone is not under the hand, like ik_hand_gun).
Skeleton CarryRig() {
    Skeleton s;
    const int root = s.AddBone("root", -1, At(glm::vec3(0.0f)));
    const int spine = s.AddBone("spine", root, At(glm::vec3(0, 1, 0)));
    s.AddBone("hand", spine, At(glm::vec3(0, 0.5f, 0)));
    const int ik = s.AddBone("ikroot", root, At(glm::vec3(0.0f)));
    s.AddBone("gun", ik, At(glm::vec3(0.1f, 1.5f, 0)));
    return s;
}

// The spine turned `deg` about Z, the gun where `handToGun` puts it from the hand.
Pose CarryPose(const Skeleton& s, float deg, const glm::mat4& handToGun) {
    Pose p = s.Bind;
    p[1].R = Rot(deg, glm::vec3(0, 0, 1));
    std::vector<glm::mat4> g;
    LocalToModel(s, p, g);
    p[4] = LocalTRS::FromMatrix(g[2] * handToGun); // ikroot is at the origin
    return p;
}

std::unique_ptr<KeyedPoseClip> Keyed(float length, bool loop, std::vector<Pose> keys) {
    auto c = std::make_unique<KeyedPoseClip>();
    c->M.Length = length;
    c->M.Loop = loop;
    for (size_t i = 0; i < keys.size(); ++i) c->Times.push_back(keys.size() > 1 ? length * (float)i / (float)(keys.size() - 1) : 0.0f);
    c->Keys = std::move(keys);
    c->M.Finalize();
    return c;
}

const char* kCarryGraph = R"({
  "carry": [ { "bone": "gun", "with": "hand" } ],
  "masks": { "upper": [ { "bone": "spine" }, { "bone": "ikroot" } ], "lean": [ { "bone": "spine" } ] },
  "layers": [
    { "name": "base", "entry": "Idle", "states": [ { "name": "Idle", "clip": "base" } ] },
    { "name": "action", "blend": "override", "mask": "upper", "entry": "None", "fadeIn": 0.05, "fadeOut": 0.05,
      "states": [ { "name": "None", "empty": true }, { "name": "Act", "clip": "act", "time": "actionTime" } ],
      "transitions": [
        { "from": "*", "to": "Act", "duration": 0.05, "when": [ { "param": "action", "op": "==", "value": "reload" } ] },
        { "from": "Act", "to": "None", "duration": 0.05, "when": [ { "param": "action", "op": "==", "value": "none" } ] } ] },
    { "name": "lean", "blend": "additive", "mask": "lean", "entry": "None", "fadeIn": 0.05, "fadeOut": 0.05,
      "states": [ { "name": "None", "empty": true }, { "name": "Lean", "clip": "lean", "time": "fireTime" } ],
      "transitions": [
        { "from": "*", "to": "Lean", "duration": 0.05, "when": [ { "param": "fire", "op": "==", "value": "single" } ] },
        { "from": "Lean", "to": "None", "duration": 0.05, "when": [ { "param": "fire", "op": "==", "value": "none" } ] } ] }
  ]
})";

float SpineDeg(const Pose& p) {
    const glm::quat q = glm::normalize(p[1].R);
    return glm::degrees(2.0f * std::atan2(q.z, q.w));
}

void TestCarryAndDrivenTime() {
    const Skeleton s = CarryRig();
    const glm::mat4 baseRel = glm::translate(glm::mat4(1.0f), glm::vec3(0.1f, 0, 0));
    const glm::mat4 actRel = glm::translate(glm::mat4(1.0f), glm::vec3(0, 0.2f, 0)) * glm::mat4_cast(Rot(30.0f, glm::vec3(1, 0, 0)));
    MapClipProvider clips;
    clips.Add("base", Keyed(1.0f, true, {CarryPose(s, 0.0f, baseRel), CarryPose(s, 0.0f, baseRel)}));
    clips.Add("act", Keyed(1.0f, false, {CarryPose(s, 40.0f, actRel), CarryPose(s, 60.0f, actRel)}));
    Pose leaned = s.Bind;
    leaned[1].R = Rot(20.0f, glm::vec3(0, 0, 1));
    clips.Add("lean", Keyed(1.0f, false, {s.Bind, leaned}));
    AnimGraphDef def;
    std::string err;
    CHECK(def.FromJson(kCarryGraph, &err));
    if (!err.empty()) std::printf("[UnitTest]   graph error: %s\n", err.c_str());
    AnimGraphInstance g;
    std::vector<std::string> missing;
    CHECK(g.Bind(def, s, clips, &missing) && missing.empty());
    CHECK(g.CarryCount() == 1);
    Pose out;
    std::vector<glm::mat4> m;
    AnimParams p;
    auto gunError = [&](const glm::mat4& rel) {
        LocalToModel(s, out, m);
        const glm::mat4 want = m[2] * rel;
        return glm::length(glm::vec3(m[4][3]) - glm::vec3(want[3])) +
               glm::length(glm::vec3(m[4][0]) - glm::vec3(want[0])) + glm::length(glm::vec3(m[4][1]) - glm::vec3(want[1]));
    };
    for (int i = 0; i < 10; ++i) g.Update(1.0f / 60.0f, p, out);
    CHECK(gunError(baseRel) < 1e-4f);
    // The action layer: its own hand-to-gun relation, and its clip at the action's time whatever the step (forward a
    // quarter, then back, on half-second steps).
    p.Action = AnimAction::Reload;
    p.ActionTime = 0.0f;
    for (int i = 0; i < 20; ++i) g.Update(1.0f / 60.0f, p, out);
    CHECK(gunError(actRel) < 1e-4f);
    p.ActionTime = 0.25f;
    g.Update(0.5f, p, out);
    CHECK(Near(SpineDeg(out), 45.0f, 0.05f));
    p.ActionTime = 0.1f;
    g.Update(0.5f, p, out);
    CHECK(Near(SpineDeg(out), 42.0f, 0.05f));
    // The additive leans the spine on top: the hand moves, and the gun goes with it (the action clip alone would leave
    // the gun where its ik bone was). On a key (between keys the clip's own interpolated relation applies).
    p.ActionTime = 0.0f;
    p.Fire = AnimFire::Single;
    p.FireTime = 1.0f;
    for (int i = 0; i < 20; ++i) g.Update(1.0f / 60.0f, p, out);
    CHECK(Near(SpineDeg(out), 60.0f, 0.1f));
    CHECK(gunError(actRel) < 1e-4f);
    // ApplyCarries on its own: a pose whose hand moved after the graph (the foot IK's pelvis, an arm IK) keeps the gun.
    out[1].R = Rot(-15.0f, glm::vec3(0, 0, 1));
    LocalToModel(s, out, m);
    g.ApplyCarries(out, m);
    CHECK(gunError(actRel) < 1e-4f);
}

// The aim grid's gaps: a row missing a sample blends its two explicit neighbours (fill: interpolate), never the
// nearest alone.
void TestAimGridFill() {
    BlendSpace2D b;
    b.XPeriod = 0.0f;
    b.FillInterpolate = true;
    for (float x : {-90.0f, 0.0f, 90.0f}) b.Samples.push_back({"y0_" + std::to_string((int)x), x, 0.0f, false});
    for (float x : {-90.0f, 90.0f}) b.Samples.push_back({"y45_" + std::to_string((int)x), x, 45.0f, false});
    std::string err;
    CHECK(b.Finalize(&err));
    int ids[4];
    float ws[4];
    auto weight = [&](int n, const char* clip) {
        float w = 0.0f;
        for (int k = 0; k < n; ++k) w += b.Samples[(size_t)ids[k]].Clip == clip ? ws[k] : 0.0f;
        return w;
    };
    int n = b.Evaluate(0.0f, 45.0f, ids, ws);
    CHECK(Near(weight(n, "y45_-90"), 0.5f) && Near(weight(n, "y45_90"), 0.5f));
    n = b.Evaluate(45.0f, 45.0f, ids, ws);
    CHECK(Near(weight(n, "y45_-90"), 0.25f) && Near(weight(n, "y45_90"), 0.75f));
    // Every explicit sample is itself at its point; a sweep sums to 1.
    for (const BlendSample& s : b.Samples) {
        n = b.Evaluate(s.X, s.Y, ids, ws);
        CHECK(Near(weight(n, s.Clip.c_str()), 1.0f));
    }
    bool sums = true;
    for (float x = -120.0f; x <= 120.0f; x += 11.0f)
        for (float y = -10.0f; y <= 60.0f; y += 7.0f) {
            n = b.Evaluate(x, y, ids, ws);
            float t = 0.0f;
            for (int k = 0; k < n; ++k) t += ws[k];
            sums = sums && Near(t, 1.0f, 1e-4f);
        }
    CHECK(sums);
}

// ---- synthetic: aim correction ------------------------------------------------------------------------------------------

// root -> spine_01 -> spine_02 -> upperarm_r -> lowerarm_r -> hand_r; root -> ikroot -> gun (carried by the hand). The
// gun's bore is its -z.
Skeleton AimRig() {
    Skeleton s;
    const int root = s.AddBone("root", -1, At(glm::vec3(0.0f)));
    const int s1 = s.AddBone("spine_01", root, At(glm::vec3(0, 1.0f, 0)));
    const int s2 = s.AddBone("spine_02", s1, At(glm::vec3(0, 0.3f, 0)));
    const int ua = s.AddBone("upperarm_r", s2, At(glm::vec3(-0.2f, 0.2f, 0)));
    const int la = s.AddBone("lowerarm_r", ua, At(glm::vec3(0, -0.1f, 0.25f)));
    s.AddBone("hand_r", la, At(glm::vec3(0, 0, 0.25f)));
    const int ik = s.AddBone("ikroot", root, At(glm::vec3(0.0f)));
    s.AddBone("gun", ik, At(glm::vec3(0.0f)));
    return s;
}

const char* kAimGraph = R"({
  "carry": [ { "bone": "gun", "with": "hand_r" } ],
  "layers": [ { "name": "base", "entry": "Idle", "states": [ { "name": "Idle", "clip": "base" } ] } ]
})";

void TestAimCorrection() {
    // TurnChain: the tip turns by the whole turn, spread over the chain.
    {
        const Skeleton s = AimRig();
        Pose p = s.Bind;
        std::vector<glm::mat4> g;
        LocalToModel(s, p, g);
        const glm::vec3 before = glm::vec3(g[5][3]) - glm::vec3(g[1][3]);
        const glm::quat turn = Rot(30.0f, glm::vec3(0, 1, 0));
        IK::TurnChain(p, s.Parents, g, {1, 2}, turn);
        const glm::vec3 after = glm::vec3(g[5][3]) - glm::vec3(g[1][3]);
        CHECK(glm::length(after - turn * before) < 1e-4f);
        std::vector<glm::mat4> fresh;
        LocalToModel(s, p, fresh);
        CHECK(glm::length(glm::vec3(fresh[5][3]) - glm::vec3(g[5][3])) < 1e-5f); // the globals were kept in step
        CHECK(Near(glm::degrees(2.0f * std::acos(std::clamp(std::fabs(glm::normalize(p[1].R).w), 0.0f, 1.0f))), 15.0f, 0.01f));
    }
    // AnimCharacter: the gun's bore onto the target, the gun carried round with the hand; capped; held.
    const Skeleton s = AimRig();
    Pose base = s.Bind;
    {
        std::vector<glm::mat4> g;
        LocalToModel(s, base, g);
        base[7] = LocalTRS::FromMatrix(g[5]); // the gun on the hand, bore down the hand's -z... turned to face +z:
        base[7].R = glm::normalize(base[7].R * Rot(180.0f, glm::vec3(0, 1, 0)));
    }
    MapClipProvider clips;
    clips.Add("base", Keyed(1.0f, true, {base, base}));
    AnimGraphDef def;
    std::string err;
    CHECK(def.FromJson(kAimGraph, &err));
    AnimCharacter ch;
    CHECK(ch.Init(s, def, clips, nullptr));
    AnimFrameInput in;
    in.FootIK = false;
    in.AimBone = 7;
    in.AimMuzzleOffset = glm::translate(glm::mat4(1.0f), glm::vec3(0, 0, -0.4f));
    auto boreError = [&](const glm::vec3& target) {
        const glm::mat4 m = ch.Globals()[7] * in.AimMuzzleOffset;
        const glm::vec3 bore = -glm::normalize(glm::vec3(m[2]));
        return glm::degrees(std::acos(std::clamp(glm::dot(bore, glm::normalize(target - glm::vec3(m[3]))), -1.0f, 1.0f)));
    };
    in.AimCorrect = false;
    ch.Update(in);
    const glm::vec3 ahead = glm::vec3(ch.Globals()[7] * in.AimMuzzleOffset[3]) + glm::vec3(0, 0, 20.0f);
    const glm::vec3 off = glm::vec3(ch.Globals()[7] * in.AimMuzzleOffset[3]) + Rot(12.0f, glm::vec3(0, 1, 0)) * Rot(-6.0f, glm::vec3(1, 0, 0)) * glm::vec3(0, 0, 20.0f);
    CHECK(boreError(ahead) < 0.01f);
    const float uncorrected = boreError(off);
    in.AimCorrect = true;
    in.AimTarget = off;
    ch.Update(in);
    const float corrected = boreError(off);
    std::printf("[UnitTest]   aim correction: %.2f deg off the target uncorrected, %.3f deg corrected (turn %.2f deg)\n", uncorrected, corrected,
                ch.AimCorrectionDegrees());
    CHECK(uncorrected > 12.0f && corrected < 0.05f);
    CHECK(glm::length(glm::vec3(ch.Globals()[7][3]) - glm::vec3(ch.Globals()[5][3])) < 1e-4f); // still on the hand
    // Held: the same turn though the target moves (a recoil's kick isn't aimed away).
    in.AimHold = true;
    in.AimTarget = ahead;
    ch.Update(in);
    CHECK(boreError(off) < 0.05f);
    // Capped (out of the hold, the held turn eases into the solved one over the release: past it).
    in.AimHold = false;
    in.AimMaxDegrees = 5.0f;
    in.AimTarget = off;
    for (int k = 0; k < 20; ++k) ch.Update(in);
    CHECK(Near(ch.AimCorrectionDegrees(), 5.0f, 0.01f));
    // Off: no turn.
    in.AimCorrect = false;
    ch.Update(in);
    CHECK(ch.AimCorrectionDegrees() == 0.0f && boreError(ahead) < 0.01f);
}

// ---- synthetic: one body (first person) --------------------------------------------------------------------------------

// root -> spine_01 -> spine_02 -> clavicle_r -> upperarm_r -> lowerarm_r -> hand_r; spine_02 -> neck_01 -> head. Faces +z.
Skeleton OneBodyRig() {
    Skeleton s;
    const int root = s.AddBone("root", -1, At(glm::vec3(0.0f)));
    const int s1 = s.AddBone("spine_01", root, At(glm::vec3(0, 1.0f, 0)));
    const int s2 = s.AddBone("spine_02", s1, At(glm::vec3(0, 0.4f, 0)));
    const int cl = s.AddBone("clavicle_r", s2, At(glm::vec3(-0.03f, 0.05f, 0)));
    const int ua = s.AddBone("upperarm_r", cl, At(glm::vec3(-0.15f, 0, 0)));
    const int la = s.AddBone("lowerarm_r", ua, At(glm::vec3(-0.28f, 0, 0)));
    s.AddBone("hand_r", la, At(glm::vec3(-0.27f, 0, 0)));
    const int n1 = s.AddBone("neck_01", s2, At(glm::vec3(0, 0.1f, 0)));
    s.AddBone("head", n1, At(glm::vec3(0, 0.12f, 0)));
    return s;
}

void TestOneBody() {
    const Skeleton s = OneBodyRig();
    MapClipProvider clips;
    clips.Add("base", Keyed(1.0f, true, {s.Bind, s.Bind}));
    AnimGraphDef def;
    std::string err;
    CHECK(def.FromJson(R"({ "layers": [ { "name": "base", "entry": "Idle", "states": [ { "name": "Idle", "clip": "base" } ] } ] })", &err));
    AnimCharacter ch;
    CHECK(ch.Init(s, def, clips, nullptr));
    AnimFrameInput in;
    in.FootIK = false;
    in.Helpers = false;
    ch.Update(in);
    const std::vector<glm::mat4> bind = ch.Globals();
    const glm::vec3 shoulder(bind[4][3]);
    const float reach = 0.28f + 0.27f;
    TakenArms arms;
    TakenArm& a = arms.Side[1];
    a.Valid = true;
    a.Clavicle = 3;
    a.Upper = 4;
    a.Lower = 5;
    a.Hand = 6;
    a.Nodes = {4, 5, 6};
    for (int n : a.Nodes) a.Rot.push_back(glm::quat_cast(glm::mat3(bind[(size_t)n])));
    // The other rig's arm: its shoulder 0.1 m above this body's, its elbow bent down, its hand ahead.
    a.ShoulderPos = shoulder + glm::vec3(0, 0.1f, 0);
    a.ElbowPos = a.ShoulderPos + glm::vec3(-0.05f, -0.2f, 0.18f);
    auto bendDot = [&]() { // this elbow's bend direction against the other rig's, each about its own shoulder->hand line
        const glm::vec3 sh(ch.Globals()[4][3]), el(ch.Globals()[5][3]), ha(ch.Globals()[6][3]);
        auto across = [](glm::vec3 v, glm::vec3 axis) { axis = glm::normalize(axis); return glm::normalize(v - axis * glm::dot(v, axis)); };
        const glm::vec3 ours = glm::normalize(ha - sh), theirs = glm::normalize(a.HandPos - a.ShoulderPos);
        return glm::dot(across(el - sh, ours), IK::RotationBetween(theirs, ours) * across(a.ElbowPos - a.ShoulderPos, theirs));
    };
    // In reach: the hand lands on the other rig's (from this body's own shoulder) and the elbow bends its way.
    a.HandPos = shoulder + glm::normalize(glm::vec3(-0.1f, -0.15f, 1.0f)) * (reach * 0.8f);
    in.Arms = &arms;
    ch.Update(in);
    const float inReach = glm::length(glm::vec3(ch.Globals()[6][3]) - a.HandPos);
    CHECK(inReach < 1e-3f && Near(ch.TakenHandError(1), inReach, 1e-5f));
    CHECK(bendDot() > 0.99f);
    CHECK(glm::length(glm::vec3(ch.Globals()[4][3]) - shoulder) < 1e-4f); // no reach needed: the shoulder stays
    CHECK(ch.TakenHandError(0) < 0.0f);                                   // the left arm wasn't taken
    // Past reach: the clavicle pushes the shoulder out and the chest leans in; the hand still lands.
    a.HandPos = shoulder + glm::normalize(glm::vec3(-0.1f, -0.15f, 1.0f)) * (reach + 0.12f);
    ch.Update(in);
    const float pastReach = ch.TakenHandError(1);
    const glm::vec3 headBefore(ch.HeadBeforeArms()[3]);
    std::printf("[UnitTest]   one body: hand %.2f mm off in reach, %.2f mm off 12 cm past reach (shoulder moved %.1f cm)\n",
                inReach * 1000.0f, pastReach * 1000.0f, 100.0f * glm::length(glm::vec3(ch.Globals()[4][3]) - shoulder));
    CHECK(pastReach < 0.01f);
    CHECK(glm::length(glm::vec3(ch.Globals()[4][3]) - shoulder) > 0.03f);
    // The eyes' head is the one from before the lean (the camera mustn't chase the rig it carries).
    CHECK(glm::length(headBefore - glm::vec3(bind[8][3])) < 1e-4f && glm::length(glm::vec3(ch.Globals()[8][3]) - headBefore) > 1e-3f);
    CHECK(ch.TakenReachShift(1) == 0.0f); // no shoulder shift unless asked
    // With a shoulder shift allowed (the player's first-person body): what the clavicle and the lean can't make up, the
    // shoulder joint itself slides toward the hand, up to its cap; none while the hand is in reach. (Clavicle and lean
    // held still here, so the shift does it all.)
    {
        TakenArms still = arms;
        still.MaxClavicleDegrees = 0.0f;
        still.MaxLeanDegrees = 0.0f;
        in.Arms = &still;
        ch.Update(in);
        const float without = ch.TakenHandError(1);
        still.ReachShiftMax = 0.08f;
        ch.Update(in);
        std::printf("[UnitTest]   one body: 12 cm past reach, no clavicle or lean: hand %.1f mm off, %.1f mm with the shoulder shift (%.1f mm)\n",
                    without * 1000.0f, ch.TakenHandError(1) * 1000.0f, ch.TakenReachShift(1) * 1000.0f);
        CHECK(without > 0.1f);
        CHECK(Near(ch.TakenReachShift(1), 0.08f, 1e-5f) && ch.TakenReachShift(0) <= 0.0f /* not taken: -1 */);
        CHECK(Near(ch.TakenHandError(1), without - 0.08f, 0.003f));
        still.Side[1].HandPos = shoulder + glm::normalize(glm::vec3(-0.1f, -0.15f, 1.0f)) * (reach * 0.8f);
        ch.Update(in);
        CHECK(ch.TakenReachShift(1) == 0.0f && ch.TakenHandError(1) < 1e-3f);
        in.Arms = &arms;
    }
    // Weight 0 and none: the clips' arms.
    arms.Weight = 0.0f;
    ch.Update(in);
    CHECK(glm::length(glm::vec3(ch.Globals()[6][3]) - glm::vec3(bind[6][3])) < 1e-5f && ch.TakenHandError(1) < 0.0f);
    // The head looks where it's told (the neck and head turn), capped.
    in.Arms = nullptr;
    in.HeadLook = true;
    in.HeadLookDir = glm::normalize(glm::vec3(0.3f, -0.8f, 0.6f));
    ch.Update(in);
    auto face = [&]() { return glm::quat_cast(glm::mat3(ch.Globals()[8])) * glm::inverse(glm::quat_cast(glm::mat3(bind[8]))) * glm::vec3(0, 0, 1); };
    CHECK(glm::dot(face(), in.HeadLookDir) > std::cos(glm::radians(0.1f)));
    in.HeadLookDir = glm::vec3(0, 0, -1);
    in.HeadLookMaxDegrees = 60.0f;
    ch.Update(in);
    CHECK(Near(glm::degrees(std::acos(std::clamp(glm::dot(face(), glm::vec3(0, 0, 1)), -1.0f, 1.0f))), 60.0f, 0.1f));
}

// One body: a joint the rig's clip moves below the hand (the Makarov's thumb base, slid 7 mm along the palm to close the
// grip) moves this body's too; with rotations only it stayed at rest and the web of the hand opened off the gun.
void TestTakenFingerJoints() {
    Skeleton s = OneBodyRig();
    const int thumb = s.AddBone("thumb_01_r", 6, At(glm::vec3(-0.02f, 0.0f, 0.03f)));
    const int tip = s.AddBone("thumb_02_r", thumb, At(glm::vec3(-0.035f, 0.0f, 0.0f)));
    MapClipProvider clips;
    clips.Add("base", Keyed(1.0f, true, {s.Bind, s.Bind}));
    AnimGraphDef def;
    std::string err;
    CHECK(def.FromJson(R"({ "layers": [ { "name": "base", "entry": "Idle", "states": [ { "name": "Idle", "clip": "base" } ] } ] })", &err));
    AnimCharacter ch;
    CHECK(ch.Init(s, def, clips, nullptr));
    AnimFrameInput in;
    in.FootIK = false;
    in.Helpers = false;
    ch.Update(in);
    const std::vector<glm::mat4> bind = ch.Globals();
    TakenArms arms;
    TakenArm& a = arms.Side[1];
    a.Valid = true;
    a.Clavicle = 3;
    a.Upper = 4;
    a.Lower = 5;
    a.Hand = 6;
    a.Nodes = {4, 5, 6, thumb, tip};
    for (int n : a.Nodes) a.Rot.push_back(glm::quat_cast(glm::mat3(bind[(size_t)n])));
    a.ShoulderPos = glm::vec3(bind[4][3]);
    a.ElbowPos = glm::vec3(bind[5][3]) + glm::vec3(0, -0.02f, 0);
    a.HandPos = glm::vec3(bind[6][3]) + glm::vec3(0.05f, 0, 0.1f); // the hand moves: the joints below ride on it
    // The rig's thumb: its base 7 mm along the palm from where this body has it, the tip with it; the forearm's joint
    // 30 mm off (above the hand: the body's own chain decides it, not the rig's).
    const glm::vec3 slide(0.004f, -0.003f, 0.005f);
    for (int n : a.Nodes) a.Pos.push_back(glm::vec3(bind[(size_t)n][3]) + (n == thumb || n == tip ? slide : glm::vec3(0.0f)));
    a.Pos[1] += glm::vec3(0, 0.03f, 0);
    in.Arms = &arms;
    ch.Update(in);
    const glm::mat4 hand = ch.Globals()[6];
    auto inHand = [&](int n, const std::vector<glm::mat4>& g) { return glm::vec3(glm::inverse(g[6]) * g[(size_t)n][3]); };
    const glm::vec3 want = glm::vec3(glm::inverse(bind[6]) * glm::vec4(glm::vec3(bind[(size_t)thumb][3]) + slide, 1.0f));
    const float thumbErr = glm::length(inHand(thumb, ch.Globals()) - want);
    const float tipErr = glm::length(inHand(tip, ch.Globals()) - (want + glm::vec3(-0.035f, 0, 0)));
    std::printf("[UnitTest]   taken thumb joint: base %.3f mm, tip %.3f mm from the rig's (in the hand's frame)\n", thumbErr * 1000.0f,
                tipErr * 1000.0f);
    CHECK(thumbErr < 1e-5f && tipErr < 1e-5f);
    CHECK(ch.TakenHandError(1) < 1e-3f && glm::length(glm::vec3(hand[3]) - a.HandPos) < 1e-3f);
    // Rotations only (no positions given): the joints keep this body's own offsets, as before.
    a.Pos.clear();
    ch.Update(in);
    CHECK(glm::length(inHand(thumb, ch.Globals()) - inHand(thumb, bind)) < 1e-5f);
    // Half weight: half way.
    for (int n : a.Nodes) a.Pos.push_back(glm::vec3(bind[(size_t)n][3]) + (n == thumb || n == tip ? slide : glm::vec3(0.0f)));
    arms.Weight = 0.5f;
    ch.Update(in);
    const glm::vec3 half = inHand(thumb, ch.Globals()) - inHand(thumb, bind);
    CHECK(glm::length(half - glm::inverse(glm::mat3(bind[6])) * slide * 0.5f) < 1e-4f);
}

// First person with the hip hold fixed to the camera: the chest turns toward the rig's shoulders (lean and twist, capped)
// before the arms reach, so the arms keep the rig's shape.
void TestChestFollowsShoulders() {
    Skeleton s;
    const int root = s.AddBone("root", -1, At(glm::vec3(0.0f)));
    const int s1 = s.AddBone("spine_01", root, At(glm::vec3(0, 1.0f, 0)));
    const int s2 = s.AddBone("spine_02", s1, At(glm::vec3(0, 0.2f, 0)));
    const int s3 = s.AddBone("spine_03", s2, At(glm::vec3(0, 0.2f, 0)));
    int upper[2], lower[2], hand[2], clav[2];
    for (int side = 0; side < 2; ++side) { // [0] left (+x), [1] right
        const float x = side == 0 ? 1.0f : -1.0f;
        clav[side] = s.AddBone(side == 0 ? "clavicle_l" : "clavicle_r", s3, At(glm::vec3(0.03f * x, 0.05f, 0)));
        upper[side] = s.AddBone(side == 0 ? "upperarm_l" : "upperarm_r", clav[side], At(glm::vec3(0.15f * x, 0, 0)));
        lower[side] = s.AddBone(side == 0 ? "lowerarm_l" : "lowerarm_r", upper[side], At(glm::vec3(0.28f * x, 0, 0)));
        hand[side] = s.AddBone(side == 0 ? "hand_l" : "hand_r", lower[side], At(glm::vec3(0.27f * x, 0, 0)));
    }
    MapClipProvider clips;
    clips.Add("base", Keyed(1.0f, true, {s.Bind, s.Bind}));
    AnimGraphDef def;
    std::string err;
    CHECK(def.FromJson(R"({ "layers": [ { "name": "base", "entry": "Idle", "states": [ { "name": "Idle", "clip": "base" } ] } ] })", &err));
    AnimCharacter ch;
    CHECK(ch.Init(s, def, clips, nullptr));
    AnimFrameInput in;
    in.FootIK = false;
    in.Helpers = false;
    ch.Update(in);
    const std::vector<glm::mat4> bind = ch.Globals();
    const glm::vec3 pivot(bind[(size_t)s1][3]);
    auto pos = [&](int b) { return glm::vec3(ch.Globals()[(size_t)b][3]); };
    // The rig's shoulders: the body's turned about spine_01 (leaned 8 degrees forward and twisted 10 to the left).
    auto rigArms = [&](float leanDeg, float twistDeg) {
        const glm::quat q = glm::angleAxis(glm::radians(twistDeg), glm::vec3(0, 1, 0)) * glm::angleAxis(glm::radians(leanDeg), glm::vec3(1, 0, 0));
        TakenArms arms;
        for (int side = 0; side < 2; ++side) {
            TakenArm& a = arms.Side[side];
            a.Valid = true;
            a.Clavicle = clav[side];
            a.Upper = upper[side];
            a.Lower = lower[side];
            a.Hand = hand[side];
            a.ShoulderPos = pivot + q * (glm::vec3(bind[(size_t)upper[side]][3]) - pivot);
            a.ElbowPos = a.ShoulderPos + q * glm::vec3(0, -0.2f, 0.18f);
            a.HandPos = a.ShoulderPos + q * glm::vec3(0, -0.1f, 0.4f);
        }
        return arms;
    };
    auto shoulderErr = [&](const TakenArms& arms) { // mm, both shoulders from the rig's
        return 1000.0f * std::max(glm::length(pos(upper[0]) - arms.Side[0].ShoulderPos), glm::length(pos(upper[1]) - arms.Side[1].ShoulderPos));
    };
    TakenArms arms = rigArms(8.0f, 10.0f);
    in.Arms = &arms;
    ch.Update(in); // off (0 degrees): the chest stays
    const float offErr = shoulderErr(arms);
    CHECK(glm::length(pos(s3) - glm::vec3(bind[(size_t)s3][3])) < 1e-4f);
    arms.FollowShoulderDegrees = 30.0f;
    ch.Update(in);
    const float onErr = shoulderErr(arms);
    std::printf("[UnitTest]   chest follows: shoulders %.1f mm off the rig's when off, %.1f mm when on\n", offErr, onErr);
    CHECK(offErr > 30.0f && onErr < 0.1f * offErr);
    CHECK(ch.TakenHandError(0) < 1e-3f && ch.TakenHandError(1) < 1e-3f);
    // Capped: a 50 degree twist turns the chest by at most 30.
    arms = rigArms(0.0f, 50.0f);
    arms.FollowShoulderDegrees = 30.0f;
    ch.Update(in);
    const glm::vec3 b0 = glm::vec3(bind[(size_t)upper[1]][3]) - glm::vec3(bind[(size_t)upper[0]][3]), b1 = pos(upper[1]) - pos(upper[0]);
    const float turned = glm::degrees(std::acos(std::clamp(glm::dot(glm::normalize(glm::vec3(b0.x, 0, b0.z)), glm::normalize(glm::vec3(b1.x, 0, b1.z))), -1.0f, 1.0f)));
    std::printf("[UnitTest]   chest follows: a 50 degree twist turned the shoulders %.1f degrees (cap 30)\n", turned);
    CHECK(turned < 30.5f && turned > 20.0f);
}

// First person's upright: the spine turns so its base-to-head line leans no more than the most (less what the reach
// will add), blended by the weight; nothing below the spine moves, and a pose already upright is left alone.
void TestUpright() {
    Skeleton s;
    const int root = s.AddBone("root", -1, At(glm::vec3(0.0f)));
    const int s1 = s.AddBone("spine_01", root, At(glm::vec3(0, 1.0f, 0)));
    const int s2 = s.AddBone("spine_02", s1, At(glm::vec3(0, 0.2f, 0.08f)));
    const int s3 = s.AddBone("spine_03", s2, At(glm::vec3(0, 0.2f, 0.1f)));
    const int n1 = s.AddBone("neck_01", s3, At(glm::vec3(0, 0.15f, 0.06f)));
    const int hd = s.AddBone("head", n1, At(glm::vec3(0, 0.1f, 0.03f)));
    MapClipProvider clips;
    clips.Add("base", Keyed(1.0f, true, {s.Bind, s.Bind}));
    AnimGraphDef def;
    std::string err;
    CHECK(def.FromJson(R"({ "layers": [ { "name": "base", "entry": "Idle", "states": [ { "name": "Idle", "clip": "base" } ] } ] })", &err));
    AnimCharacter ch;
    CHECK(ch.Init(s, def, clips, nullptr));
    AnimFrameInput in;
    in.FootIK = false;
    in.Helpers = false;
    auto lean = [&]() {
        const glm::vec3 d = glm::vec3(ch.Globals()[(size_t)hd][3]) - glm::vec3(ch.Globals()[(size_t)s1][3]);
        return glm::degrees(std::atan2(d.z, d.y));
    };
    ch.Update(in);
    const float posed = lean();
    const glm::vec3 base(ch.Globals()[(size_t)s1][3]);
    CHECK(posed > 20.0f); // the pose leans (about 22 degrees)
    in.UprightWeight = 1.0f;
    in.UprightMaxLeanDegrees = 10.0f;
    ch.Update(in);
    const float full = lean();
    in.UprightWeight = 0.5f;
    ch.Update(in);
    const float half = lean();
    in.UprightWeight = 1.0f;
    in.UprightReachLeanDegrees = 4.0f; // the reach will lean it 4 more: stood up 4 further
    ch.Update(in);
    const float allowed = lean();
    in.UprightReachLeanDegrees = -6.0f; // the reach will lean it back 6: stood up 6 less
    ch.Update(in);
    const float back = lean();
    in.UprightReachLeanDegrees = 0.0f;
    in.UprightMaxLeanDegrees = 40.0f; // already within: untouched
    ch.Update(in);
    const float within = lean();
    std::printf("[UnitTest]   upright: posed %.2f, most 10 -> %.2f, half weight %.2f, reach +4 -> %.2f, reach -6 -> %.2f, most 40 -> %.2f\n",
                posed, full, half, allowed, back, within);
    CHECK(std::abs(full - 10.0f) < 0.5f);
    CHECK(std::abs(half - 0.5f * (posed + 10.0f)) < 0.5f);
    CHECK(std::abs(allowed - 6.0f) < 0.5f && std::abs(back - 16.0f) < 0.5f);
    CHECK(std::abs(within - posed) < 1e-3f);
    CHECK(glm::length(glm::vec3(ch.Globals()[(size_t)s1][3]) - base) < 1e-5f); // the spine's base stays
}

void TestGripWeight() {
    CHECK(Near(ThirdPersonWeapon::GripWeight(0.0f), 1.0f) && Near(ThirdPersonWeapon::GripWeight(0.03f), 1.0f));
    CHECK(Near(ThirdPersonWeapon::GripWeight(0.10f), 0.0f) && Near(ThirdPersonWeapon::GripWeight(0.5f), 0.0f));
    CHECK(Near(ThirdPersonWeapon::GripWeight(0.065f), 0.5f));
    ThirdPersonWeapon::ClipData c;
    c.GripCurve = {1.0f, 0.0f, 0.5f};
    CHECK(Near(ThirdPersonWeapon::GripCurveAt(c, 0.5f / 30.0f), 0.5f) && Near(ThirdPersonWeapon::GripCurveAt(c, 9.0f), 0.5f));
}

// ---- with the assets ----------------------------------------------------------------------------------------------------

struct RifleRig {
    std::shared_ptr<Model> Body;
    Skeleton Skel;
    LibraryClipProvider Lib;
    WeaponDefinition Ak;
    AnimGraphDef Graph;
    glm::vec3 Magwell{0.0f};
    bool Ok = false;
};

// Loaded once for the tests that need it; null (the test skips) without the character, the library or the AK.
const RifleRig* Rig() {
    static RifleRig r;
    static bool tried = false;
    if (tried) return r.Ok ? &r : nullptr;
    tried = true;
    auto exists = [](const char* rel) { return std::filesystem::exists(std::filesystem::u8path(ProjectPaths::Resolve(rel))); };
    const char* body = "assets/Characters/Quantum/Models/European/Quantum_Body_Full.fbx";
    if (!exists(body) || !exists("animations/library.manifest.json") || !exists("assets/Animations/Library") ||
        !exists("weapons/aks74u.weapon.json") || !exists("animations/graphs/quantum_armed.graph.json"))
        return nullptr;
    std::string err;
    r.Body = Model::ImportDeferred(ProjectPaths::Resolve(body), ModelImportSettings{});
    if (!r.Body || !WeaponDefinition::LoadFile(ProjectPaths::Resolve("weapons/aks74u.weapon.json"), r.Ak, err)) return nullptr;
    r.Skel = r.Body->MakeSkeleton();
    if (!r.Lib.Load(ProjectPaths::Resolve("animations/library.manifest.json"), ProjectPaths::Resolve("assets/Animations/Library"), r.Skel, &err))
        return nullptr;
    if (!r.Graph.LoadFile(ProjectPaths::Resolve("animations/graphs/quantum_armed.graph.json"), &err)) {
        std::printf("[UnitTest]   rifle graph: %s\n", err.c_str());
        return nullptr;
    }
    if (exists(r.Ak.WeaponModel.c_str())) {
        auto gun = Model::ImportDeferred(ProjectPaths::Resolve(r.Ak.WeaponModel), ModelImportSettings{});
        if (gun) {
            glm::mat4 root(1.0f), mag(1.0f);
            if (gun->NodeTransform(r.Ak.FirstPerson.WeaponRoot, root) && gun->NodeTransform(r.Ak.MagazineBone, mag))
                r.Magwell = glm::vec3(glm::inverse(root) * mag[3]);
        }
    }
    r.Ok = r.Magwell != glm::vec3(0.0f);
    return r.Ok ? &r : nullptr;
}

bool RigAbsent(const RifleRig*& r) {
    r = Rig();
    if (r) return false;
    UnitTestSupport::Skip("the Quantum character, its clip library or the AK is not in this checkout");
    return true;
}

void TestRifleGraphStates() {
    const RifleRig* r = nullptr;
    if (RigAbsent(r)) return;
    AnimGraphInstance g;
    std::vector<std::string> missing;
    CHECK(g.Bind(r->Graph, r->Skel, r->Lib, &missing));
    CHECK(missing.empty());
    for (const std::string& m : missing) std::printf("[UnitTest]   missing %s\n", m.c_str());
    Pose out;
    AnimParams p;
    p.Grounded = true;
    auto settle = [&](float seconds) {
        for (int i = 0; i < (int)(seconds * 60.0f); ++i) g.Update(1.0f / 60.0f, p, out);
    };
    auto layer = [&](const char* name) { return g.CurrentStateName(r->Graph.FindLayer(name)); };
    settle(1.0f);
    CHECK(layer("locomotion") == "Idle" || layer("locomotion") == "IdleV2");
    p.WeaponClass = AnimHash("rifle");
    settle(1.5f);
    CHECK(layer("locomotion").rfind("RIdle", 0) == 0);
    CHECK(layer("aim") == "None");
    p.Stance = AnimStance::Aim;
    settle(1.5f);
    CHECK(layer("locomotion").rfind("AIdle", 0) == 0);
    CHECK(layer("aim") == "Stand");
    // First person standing still: the relaxed idle under the aimed chest (the aim layer kept by UpperAim).
    p.Stance = AnimStance::Relaxed;
    p.UpperAim = true;
    settle(1.5f);
    CHECK(layer("locomotion").rfind("RIdle", 0) == 0);
    CHECK(layer("aim") == "Stand");
    p.UpperAim = false;
    settle(1.0f);
    CHECK(layer("aim") == "None");
    p.Stance = AnimStance::Aim;
    settle(1.5f);
    CHECK(layer("locomotion").rfind("AIdle", 0) == 0);
    p.Posture = AnimPosture::Crouch;
    settle(2.0f);
    CHECK(layer("locomotion").rfind("ACrouch", 0) == 0);
    CHECK(layer("aim") == "Crouch");
    // The gun rides the right hand through either reload: the carried relation is the clips' own (one constant grip).
    const int handR = r->Skel.Find("hand_r"), ikGun = r->Skel.Find("ik_hand_gun");
    std::vector<glm::mat4> globals, clipG;
    {
        Pose cp;
        r->Lib.FindClip("RFL_StandAim_Idle_N_Loop")->Sample(0.0f, cp);
        LocalToModel(r->Skel, cp, clipG);
    }
    const glm::vec3 k(glm::inverse(clipG[(size_t)handR]) * clipG[(size_t)ikGun][3]);
    float worst[2] = {0.0f, 0.0f};
    p.Action = AnimAction::Reload;
    for (int stand = 0; stand < 2; ++stand) {
        p.Posture = stand ? AnimPosture::Stand : AnimPosture::Crouch;
        for (int i = 0; i < 120; ++i) {
            p.ActionTime = 2.0f * (float)i / 120.0f;
            g.Update(1.0f / 60.0f, p, out);
            LocalToModel(r->Skel, out, globals);
            const glm::vec3 rel(glm::inverse(globals[(size_t)handR]) * globals[(size_t)ikGun][3]);
            if (i > 30) worst[stand] = std::max(worst[stand], glm::length(rel - k));
        }
        CHECK(layer("action") == (stand ? "Reload" : "CrouchReload"));
    }
    std::printf("[UnitTest]   reload carry drift: crouched %.1f mm, standing %.1f mm\n", worst[0] * 1000.0f, worst[1] * 1000.0f);
    CHECK(worst[0] < 0.002f && worst[1] < 0.002f);
    p.Action = AnimAction::Draw;
    settle(0.3f);
    CHECK(layer("action") == "Draw" && layer("aim") == "None");
    p.Action = AnimAction::None;
    p.Fire = AnimFire::Auto;
    settle(0.3f);
    CHECK(layer("action") == "None" && layer("recoil") == "Auto" && layer("aim") == "Stand");
    p.Fire = AnimFire::Single;
    settle(0.2f);
    CHECK(layer("recoil") == "Single");
    // Moving, aimed: the aim set's move (the aim gaits stop at the jog: no run row).
    p.Fire = AnimFire::None;
    p.Speed = 2.5f;
    p.GaitSpeed = p.WishGait = 2.0f;
    p.WishSpeed = 2.5f;
    p.Strafe = true;
    settle(1.5f);
    CHECK(layer("locomotion") == "AMove");
    p.Stance = AnimStance::Relaxed;
    p.Strafe = false;
    settle(1.5f);
    CHECK(layer("locomotion") == "RMove");
    // Unarmed again: the Mobility set.
    p.WeaponClass = 0;
    settle(1.5f);
    CHECK(layer("locomotion") == "Move");
    // The rifle sets' measured speeds: relaxed runs, aimed tops out at the jog.
    const LocomotionGaits relaxed = LocomotionGaits::FromLibrary(r->Lib.Clips(), "RFL", "StandRelaxed", "CrouchRelaxed");
    const LocomotionGaits aim = LocomotionGaits::FromLibrary(r->Lib.Clips(), "RFL", "StandAim", "CrouchAim");
    CHECK(relaxed.Valid());
    CHECK(aim.Stand[0][0] > 0.0f && aim.Stand[1][0] > 0.0f && aim.Stand[2][0] == 0.0f && aim.Crouch[0] > 0.0f);
    CHECK(Near(aim.SpeedAtCoordinate(3.0f, 0.0f, false), aim.Stand[1][0]));
    std::printf("[UnitTest]   rifle speeds forward: relaxed walk %.2f jog %.2f run %.2f crouch %.2f; aim walk %.2f jog %.2f crouch %.2f m/s\n",
                relaxed.Stand[0][0], relaxed.Stand[1][0], relaxed.Stand[2][0], relaxed.Crouch[0], aim.Stand[0][0], aim.Stand[1][0], aim.Crouch[0]);
}

// The weapon file's third-person reload events are the clip's own (measured by the hand rule, ClipEventExtraction.h)
// and its warps land them on each reload's timeline; the left hand's grip curve is on before, off while it handles the
// magazine, and on again after.
void TestRifleReloadEvents() {
    const RifleRig* r = nullptr;
    if (RigAbsent(r)) return;
    const int ik = r->Skel.Find(r->Ak.ThirdPersonAttach.Bone), handL = r->Skel.Find("hand_l");
    const glm::mat4 attach = r->Ak.ThirdPersonAttach.Offset.Matrix();
    const glm::vec3 grip(r->Ak.LeftHandGrip.Offset.Position);
    const float frame = 1.0f / 30.0f + 1e-3f;
    for (const char* id : {"tac_reload", "empty_reload"}) {
        const WeaponAction* a = r->Ak.FindAction(id);
        CHECK(a != nullptr);
        if (!a) continue;
        for (int crouched = 0; crouched < 2; ++crouched) {
            const WeaponClipTiming& t = a->ThirdPerson.TimingFor(crouched != 0);
            const ClipSource* clip = r->Lib.FindClip(a->ThirdPerson.BodyFor(crouched != 0));
            CHECK(clip != nullptr);
            if (!clip) continue;
            ClipEvents::HandTrack hand;
            CHECK(ThirdPersonWeapon::TrackBone(*clip, r->Skel, ik, attach, handL, hand));
            float out = -1.0f, in = -1.0f;
            CHECK(ClipEvents::MagazineEventsFromHand(hand, r->Magwell, grip, out, in));
            float dataOut = -1.0f, dataIn = -1.0f;
            for (const WeaponEvent& e : t.Events) {
                if (e.Name == "mag_out") dataOut = e.Time;
                if (e.Name == "mag_in") dataIn = e.Time;
            }
            CHECK(Near(out, dataOut, frame) && Near(in, dataIn, frame));
            WeaponTimeWarp w;
            std::string err;
            CHECK(WeaponTimeWarp::Build(a->Duration, a->Events, t.Length > 0.0f ? t.Length : clip->Meta().Length, t.Events, w, &err));
            CHECK(Near(w.ClipTime(a->FindEvent("mag_out")->Time), dataOut, 1e-4f));
            CHECK(Near(w.ClipTime(a->FindEvent("mag_in")->Time), dataIn, 1e-4f));
            CHECK(Near(w.ClipTime(0.0f), 0.0f) && Near(w.ClipTime(a->Duration), w.ClipLength()));
            // The grip curve (as Spawn builds it).
            std::vector<float> curve;
            for (const glm::vec3& h : hand.Points) curve.push_back(ThirdPersonWeapon::GripWeight(glm::length(h - grip)));
            auto at = [&](float s) { return curve[std::min(curve.size() - 1, (size_t)(s * 30.0f))]; };
            CHECK(at(0.0f) > 0.9f);
            CHECK(at((dataOut + dataIn) * 0.5f) < 0.05f);
            CHECK(at(clip->Meta().Length) > 0.9f);
            std::printf("[UnitTest]   %s %s: %s mag_out %.4f (data %.4f) mag_in %.4f (data %.4f); grip curve %.2f / %.2f / %.2f\n", id,
                        crouched ? "crouched" : "standing", a->ThirdPerson.BodyFor(crouched != 0).c_str(), out, dataOut, in, dataIn,
                        at(0.0f), at((dataOut + dataIn) * 0.5f), at(clip->Meta().Length));
        }
    }
}

// The draw's grab and the holster's release in the data are where each clip's gun comes nearest its holster place
// (thirdPerson.holster on its bone); both land inside the warped part of the clip.
void TestRifleDrawHolsterSwap() {
    const RifleRig* r = nullptr;
    if (RigAbsent(r)) return;
    const int ik = r->Skel.Find(r->Ak.ThirdPersonAttach.Bone), chest = r->Skel.Find(r->Ak.Holster.Bone);
    const glm::vec3 gunOrigin(glm::inverse(r->Ak.ThirdPersonAttach.Offset.Matrix())[3]);
    const float frame = 1.0f / 30.0f + 1e-3f;
    for (const char* id : {"draw", "holster"}) {
        const WeaponAction* a = r->Ak.FindAction(id);
        CHECK(a != nullptr);
        if (!a) continue;
        const char* mark = std::string(id) == "draw" ? "grab" : "release";
        for (int crouched = 0; crouched < 2; ++crouched) {
            const WeaponClipTiming& t = a->ThirdPerson.TimingFor(crouched != 0);
            const ClipSource* clip = r->Lib.FindClip(a->ThirdPerson.BodyFor(crouched != 0));
            CHECK(clip != nullptr);
            if (!clip) continue;
            ClipEvents::HandTrack gun;
            CHECK(ThirdPersonWeapon::TrackBone(*clip, r->Skel, chest, r->Ak.Holster.Offset.Matrix(), ik, gun));
            const float measured = (float)ClipEvents::NearestSample(gun, gunOrigin) / gun.SampleRate;
            float data = -1.0f;
            for (const WeaponEvent& e : t.Events)
                if (e.Name == mark) data = e.Time;
            CHECK(Near(measured, data, frame));
            CHECK(t.Length > 0.0f && data <= t.Length + 1e-4f && t.Length <= clip->Meta().Length + 1e-4f);
            WeaponTimeWarp w;
            CHECK(WeaponTimeWarp::Build(a->Duration, a->Events, t.Length, t.Events, w));
            const float swapAt = w.ActionTime(data);
            CHECK(swapAt > 0.0f && swapAt <= a->Duration + 1e-4f);
            std::printf("[UnitTest]   %s %s: %s %.4f s into %s (data %.4f), %.3f s into the %.3f s action (x%.2f)\n", id,
                        crouched ? "crouched" : "standing", mark, measured, a->ThirdPerson.BodyFor(crouched != 0).c_str(), data,
                        swapAt, a->Duration, t.Length / a->Duration);
        }
    }
    // The inspect and the mag check are first person only: no third-person clip, the body keeps holding the gun.
    for (const char* id : {"inspect", "mag_check"}) {
        const WeaponAction* a = r->Ak.FindAction(id);
        CHECK(a && a->FirstPersonOnly && a->ThirdPerson.Body.empty());
    }
    // The melee and the regrip (the Rifle pack has none) come from the AK's own set: in the library, as long as the
    // action, and a state of the graph's action layer.
    for (const char* id : {"melee", "regrip"}) {
        const WeaponAction* a = r->Ak.FindAction(id);
        CHECK(a && a->ThirdPerson.OnHand && a->ThirdPerson.Body.rfind("AK_", 0) == 0);
        if (!a) continue;
        const ClipSource* c = r->Lib.FindClip(a->ThirdPerson.Body);
        CHECK(c != nullptr);
        if (c) CHECK(std::abs(c->Meta().Length - a->Duration) <= 1.0f / 60.0f + 1e-3f);
        const AnimLayerDef& layer = r->Graph.Layers[(size_t)r->Graph.FindLayer("action")];
        bool state = false;
        for (const auto& st : layer.States) state = state || st.Clip == a->ThirdPerson.Body;
        CHECK(state);
    }
}

// The aim offset's samples: each at its measured barrel angles in the graph, the grid filled by interpolation, every
// point of the range a blend summing to 1.
void TestRifleAimGrid() {
    const RifleRig* r = nullptr;
    if (RigAbsent(r)) return;
    for (const char* name : {"aimStand", "aimCrouch"}) {
        const AnimBlendSpaceDef* bs = nullptr;
        for (const AnimBlendSpaceDef& b : r->Graph.BlendSpaces)
            if (b.Space.Name == name) bs = &b;
        CHECK(bs != nullptr);
        if (!bs) continue;
        const BlendSpace2D& s = bs->Space;
        CHECK(s.FillInterpolate && !(s.XPeriod > 0.0f));
        int ids[4];
        float ws[4];
        bool exact = true, sums = true;
        for (const BlendSample& sample : s.Samples) {
            const int n = s.Evaluate(sample.X, sample.Y, ids, ws);
            float w = 0.0f;
            for (int k = 0; k < n; ++k) w += s.Samples[(size_t)ids[k]].Clip == sample.Clip ? ws[k] : 0.0f;
            exact = exact && Near(w, 1.0f, 1e-3f);
        }
        for (float yaw = -100.0f; yaw <= 80.0f; yaw += 9.0f)
            for (float pitch = -75.0f; pitch <= 75.0f; pitch += 7.5f) {
                const int n = s.Evaluate(yaw, pitch, ids, ws);
                float t = 0.0f;
                for (int k = 0; k < n; ++k) t += ws[k];
                sums = sums && n >= 1 && Near(t, 1.0f, 1e-4f);
            }
        CHECK(exact);
        CHECK(sums);
        for (const BlendSample& sample : s.Samples) CHECK(r->Lib.FindClip(sample.Clip) != nullptr);
    }
}

// A collider between the muzzle and the aim point blocks the shot; the aim point's own surface doesn't.
void TestMuzzleBlocked() {
    World world;
    const entt::entity e = world.CreateEmptyEntity(glm::vec3(0.0f, 1.0f, 2.0f), glm::vec3(0.0f), glm::vec3(1.0f), "Wall");
    ColliderComponent c;
    c.Kind = ColliderComponent::Shape::Box;
    c.HalfExtents = glm::vec3(2.0f, 2.0f, 0.1f);
    world.Registry.emplace<ColliderComponent>(e, c);
    world.SyncActiveInHierarchy();
    world.RebuildWorldTransformCache();
    PhysicsWorld::Create(world);
    if (!PhysicsWorld::IsActive()) {
        UnitTestSupport::Skip("no physics in this run");
        return;
    }
    glm::vec3 at(0.0f);
    // The muzzle 0.5 m short of the wall, the crosshair 5 m past it: blocked, at the wall's near face.
    CHECK(FirstPersonWeapon::BlockedShot(glm::vec3(0.0f, 1.0f, 1.4f), glm::vec3(0.0f, 1.0f, 7.0f), at));
    CHECK(Near(at.z, 1.9f, 0.02f));
    // The crosshair on the wall itself: the shot lands where it aims (not blocked).
    CHECK(!FirstPersonWeapon::BlockedShot(glm::vec3(0.0f, 1.0f, 0.5f), glm::vec3(0.0f, 1.0f, 1.9f), at));
    // Clear air.
    CHECK(!FirstPersonWeapon::BlockedShot(glm::vec3(0.0f, 1.0f, 1.4f), glm::vec3(5.0f, 1.0f, 1.4f), at));
    PhysicsWorld::Destroy();
    CHECK(!FirstPersonWeapon::BlockedShot(glm::vec3(0.0f, 1.0f, 1.4f), glm::vec3(0.0f, 1.0f, 7.0f), at)); // no physics
}


// ---- synthetic: the gun kept out of the torso ---------------------------------------------------------------------------

// A chest (spine_02, turned 20 degrees so its axes are not the model's) with two faces: its front, a plane at z 0.10 m,
// and its right side, a plane at x -0.15 m; a gun bone (not under it) holding a box (6 x 10 x 40 cm, the bore along
// its z, turned to point along the chest's forward). Aimed, the box's back end 2 cm into the front: the gun moves along
// the bore by the depth and the margin. At the hip, the box beside the chest 2 cm into its side: the gun moves out to
// that side, square to the bore, as far. Its rotation kept either way; clear, it stays; at half weight, half; a pushed
// gun has no torso point left inside it.
void TestGunTorsoGuard() {
    Skeleton s;
    const int root = s.AddBone("root", -1, At(glm::vec3(0.0f)));
    const int s1 = s.AddBone("spine_01", root, At(glm::vec3(0, 1.0f, 0)));
    const int chest = s.AddBone("spine_02", s1, At(glm::vec3(0, 0.4f, 0), Rot(20.0f, glm::vec3(0, 1, 0))));
    const int gunBone = s.AddBone("ik_hand_gun", root, At(glm::vec3(0.0f)));
    std::vector<glm::mat4> bind;
    LocalToModel(s, s.Bind, bind);
    const glm::quat turn = Rot(20.0f, glm::vec3(0, 1, 0));
    const glm::vec3 fwd = turn * glm::vec3(0, 0, 1), out = turn * glm::vec3(-1, 0, 0);
    auto plane = [&](bool side) {
        TorsoPoints t;
        t.ChestBone = chest;
        t.ForwardInChest = glm::vec3(0, 0, 1);
        t.OutInChest = glm::vec3(-1, 0, 0);
        for (int i = -6; i <= 6; ++i)
            for (int j = -6; j <= 18; ++j) {
                if (!side && j > 6) continue;
                TorsoPoints::Point pt;
                pt.Bone[0] = chest;
                pt.W[0] = 1.0f;
                pt.Local[0] = side ? glm::vec3(-0.15f, 0.02f * (float)i, 0.02f * (float)j) : glm::vec3(0.02f * (float)i, 0.02f * (float)j, 0.10f);
                t.Points.push_back(pt);
            }
        t.BuildClusters(bind);
        return t;
    };
    const TorsoPoints front = plane(false), side = plane(true);
    CHECK(front.Points.size() == 169 && side.Points.size() == 325 && !front.Clusters.empty());
    // The box's surface sampled 2.5 mm apart, on the gun bone.
    std::vector<glm::vec3> box;
    for (int x = 0; x <= 24; ++x)
        for (int y = 0; y <= 40; ++y)
            for (int z = 0; z <= 160; ++z)
                if (x == 0 || x == 24 || y == 0 || y == 40 || z == 0 || z == 160)
                    box.push_back(glm::vec3(-0.03f + 0.0025f * (float)x, -0.05f + 0.0025f * (float)y, -0.30f + 0.0025f * (float)z));
    const GunShape shape = GunShape::FromPoints(box, glm::mat3(1.0f));
    CHECK(!shape.Empty() && shape.Inside(glm::vec3(0, 0, 0.09f), 0.0f) && !shape.Inside(glm::vec3(0, 0.08f, 0.0f), 0.0f) &&
          !shape.Inside(glm::vec3(0.04f, 0.0f, 0.0f), 0.0f) && shape.Inside(glm::vec3(0.032f, 0.0f, 0.0f), 0.003f));
    const float exit = shape.ExitAlong(glm::vec3(0.0f, 0.0f, 0.09f), glm::vec3(0, 0, 1), 0.0f);
    CHECK(exit > 0.0095f && exit < 0.0135f); // (to the end, 1 cm; the cells 3 mm)
    CHECK(shape.ExitAlong(glm::vec3(0.0f, 0.0f, 0.0f), glm::vec3(1, 0, 0), 0.0f) > 0.0299f &&
          shape.ExitAlong(glm::vec3(0.0f, 0.0f, 0.0f), glm::vec3(1, 0, 0), 0.0f) < 0.0301f);
    const glm::vec3 chestAt(bind[(size_t)chest][3]);
    Pose pose = s.Bind;
    const glm::quat gunTurn = turn * Rot(180.0f, glm::vec3(0, 1, 0)); // the bore (-z) along the chest's forward
    // Aimed: the box's back face (z +0.10 on the bone) `depth` behind the chest's front. Hip: the box's side `depth` into
    // the chest's right side, ahead of the front.
    auto place = [&](bool hip, float depth) {
        pose[(size_t)gunBone] = hip ? At(chestAt + out * (0.18f - depth) + fwd * 0.25f, gunTurn) : At(chestAt + fwd * (0.20f - depth), gunTurn);
    };
    AnimGraphDef def;
    std::string err;
    CHECK(def.FromJson(R"({ "layers": [ { "name": "base", "entry": "Idle", "states": [ { "name": "Idle", "clip": "base" } ] } ] })", &err));
    auto run = [&](bool hip, float depth, float weight, glm::vec3& moved, glm::quat& turned, float& push) {
        place(hip, depth);
        const TorsoPoints& torso = hip ? side : front;
        MapClipProvider c;
        c.Add("base", Keyed(1.0f, true, {pose, pose}));
        AnimCharacter ch;
        CHECK(ch.Init(s, def, c, nullptr));
        AnimFrameInput in;
        in.FootIK = false;
        in.Helpers = false;
        in.GuardTorso = &torso;
        in.GuardGun = &shape;
        in.GuardBone = gunBone;
        in.GuardWeight = weight;
        in.GuardMargin = 0.003f;
        in.GuardAlongBore = hip ? 0.0f : 1.0f;
        ch.Update(in);
        std::vector<glm::mat4> g;
        LocalToModel(s, pose, g);
        moved = glm::vec3(ch.Globals()[(size_t)gunBone][3]) - glm::vec3(g[(size_t)gunBone][3]);
        turned = Rotation(ch.Globals()[(size_t)gunBone]) * glm::inverse(Rotation(g[(size_t)gunBone]));
        push = ch.GuardPush();
        // No torso point left inside the gun.
        bool left = false;
        const glm::mat4 toGun = AffineInverse(ch.Globals()[(size_t)gunBone]);
        for (const TorsoPoints::Point& pt : torso.Points)
            left = left || shape.Inside(glm::vec3(toGun * (ch.Globals()[(size_t)chest] * glm::vec4(pt.Local[0], 1.0f))), 0.0f);
        return left;
    };
    for (const bool hip : {false, true}) {
        const glm::vec3 way = hip ? out : fwd;
        glm::vec3 moved;
        glm::quat turned;
        float push = 0.0f;
        const bool left = run(hip, 0.02f, 1.0f, moved, turned, push);
        std::printf("[UnitTest]   torso guard (%s): 2 cm in -> pushed %.1f mm (moved %.1f mm, %.3f along the %s), %s left inside\n", hip ? "hip" : "aimed",
                    push * 1000.0f, glm::length(moved) * 1000.0f, glm::length(moved) > 0.0f ? glm::dot(glm::normalize(moved), way) : 0.0f,
                    hip ? "chest's side" : "bore", left ? "some" : "none");
        CHECK(push > 0.0225f && push < 0.0265f); // the depth and the 3 mm margin (and under a cell)
        CHECK(Near(glm::length(moved), push, 1e-5f) && glm::dot(glm::normalize(moved), way) > 0.9999f);
        CHECK(std::fabs(turned.w) > 0.99999f); // its rotation kept
        CHECK(!left);
        run(hip, -0.01f, 1.0f, moved, turned, push); // 1 cm clear: untouched
        CHECK(push == 0.0f && glm::length(moved) < 1e-6f);
        float full = 0.0f;
        run(hip, 0.02f, 1.0f, moved, turned, full);
        run(hip, 0.02f, 0.5f, moved, turned, push); // half weight: half the way
        CHECK(Near(glm::length(moved), 0.5f * full, 0.0005f));
        run(hip, 0.02f, 0.0f, moved, turned, push); // off
        CHECK(push == 0.0f && glm::length(moved) < 1e-6f);
    }
    // Let go at a rate: the torso clear of the gun in a frame (here the front's points traded for the side's, away from
    // the aimed gun), the push falls by kGuardPushRelease a second, not at once; weight off lets go of it whole.
    {
        place(false, 0.02f);
        MapClipProvider c;
        c.Add("base", Keyed(1.0f, true, {pose, pose}));
        AnimCharacter ch;
        CHECK(ch.Init(s, def, c, nullptr));
        AnimFrameInput in;
        in.FootIK = false;
        in.Helpers = false;
        in.GuardTorso = &front;
        in.GuardGun = &shape;
        in.GuardBone = gunBone;
        in.GuardWeight = 1.0f;
        in.GuardAlongBore = 1.0f;
        in.Dt = 0.1f;
        ch.Update(in);
        const float held = ch.GuardPush();
        in.GuardTorso = &side;
        ch.Update(in);
        const float next = ch.GuardPush();
        std::vector<glm::mat4> g;
        LocalToModel(s, pose, g);
        const float moved = glm::dot(glm::vec3(ch.Globals()[(size_t)gunBone][3]) - glm::vec3(g[(size_t)gunBone][3]), fwd);
        std::printf("[UnitTest]   torso guard let go: %.1f mm, then clear -> %.1f mm a tenth of a second on\n", held * 1000.0f, next * 1000.0f);
        CHECK(held > 0.0225f && Near(next, held - 0.008f, 1e-5f) && Near(moved, next, 1e-5f));
        ch.Update(in);
        CHECK(Near(ch.GuardPush(), next - 0.008f, 1e-5f));
        for (int i = 0; i < 2; ++i) ch.Update(in);
        CHECK(ch.GuardPush() == 0.0f);
        in.GuardTorso = &front;
        ch.Update(in);
        CHECK(ch.GuardPush() > 0.0225f);
        in.GuardWeight = 0.0f;
        ch.Update(in);
        in.GuardWeight = 1.0f;
        in.GuardTorso = &side;
        ch.Update(in); // weight off between: nothing held
        CHECK(ch.GuardPush() == 0.0f);
    }
}
} // namespace

void RegisterRifleTests(UnitTestSupport::TestList& tests) {
    tests.emplace_back("Rifle: carried gun bone follows its hand per layer; weapon-driven clip time", TestCarryAndDrivenTime);
    tests.emplace_back("Rifle: aim grid gaps blend their row's neighbours", TestAimGridFill);
    tests.emplace_back("Rifle: aim correction turns the spine so the carried bore meets the target (capped, held)", TestAimCorrection);
    tests.emplace_back("Rifle: left-hand grip weight and curve", TestGripWeight);
    tests.emplace_back("One body: taken arms land from the body's shoulders, bend as the rig's, reach; head look", TestOneBody);
    tests.emplace_back("One body: the rig's finger and thumb joints (moved by its clip) are taken too", TestTakenFingerJoints);
    tests.emplace_back("One body: the chest turns toward the rig's shoulders (lean and twist, capped) before the arms reach", TestChestFollowsShoulders);
    tests.emplace_back("One body: first person stands the upper body up (the most lean, less the reach's, blended)", TestUpright);
    tests.emplace_back("Rifle: graph picks unarmed / relaxed / aim sets, action, aim and recoil states", TestRifleGraphStates);
    tests.emplace_back("Rifle: third-person reload events measured = data, warped onto the timelines; grip curve", TestRifleReloadEvents);
    tests.emplace_back("Rifle: draw grab / holster release measured = data, inside the action", TestRifleDrawHolsterSwap);
    tests.emplace_back("Rifle: aim offset grid exact at its samples, sums to 1 across the range", TestRifleAimGrid);
    tests.emplace_back("Rifle: muzzle-blocked check against a collider", TestMuzzleBlocked);
    tests.emplace_back("Rifle: a held gun kept out of the torso (aimed along the bore, at the hip out to its side; rotation kept; let go at a rate)", TestGunTorsoGuard);
}
