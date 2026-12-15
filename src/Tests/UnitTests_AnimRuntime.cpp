// Animation runtime (src/Animation): pose blending, masks, additives (local and mesh space), the 2D blend space,
// inertialization, the JSON state machine (transitions, conditions, events across loop ends, play-rate matching,
// transition clips by angle and foot), two-bone IK, foot / pelvis grounding, the helper-bone solver, and a benchmark of
// 20 characters through the whole pipeline. Everything runs on synthetic skeletons and clips; the Quantum rules check
// skips without the character.

#include "UnitTestSupport.h"

#include "AnimBlend.h"
#include "AnimCharacter.h"
#include "AnimClip.h"
#include "AnimGraph.h"
#include "AnimIK.h"
#include "HelperBones.h"
#include "Inertialization.h"
#include "Core/Paths.h"
#include "Jobs.h"
#include "Model.h"
#include "PlayerAnimParams.h"

#include <glm/gtc/quaternion.hpp>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#if defined(_MSC_VER) && defined(_DEBUG)
#include <crtdbg.h>
#include <thread>
#define TARTARUS_ANIM_ALLOC_HOOK 1
#endif

using namespace Anim;

namespace {

bool Near(float a, float b, float eps = 1e-4f) { return std::fabs(a - b) <= eps; }
bool Near(const glm::vec3& a, const glm::vec3& b, float eps = 1e-4f) { return glm::length(a - b) <= eps; }
bool SameRot(const glm::quat& a, const glm::quat& b, float eps = 1e-4f) { return std::fabs(std::fabs(glm::dot(a, b)) - 1.0f) <= eps; }
float AngleDeg(const glm::quat& a, const glm::quat& b) {
    return glm::degrees(2.0f * std::acos(std::clamp(std::fabs(glm::dot(glm::normalize(a), glm::normalize(b))), 0.0f, 1.0f)));
}
LocalTRS At(glm::vec3 t, glm::quat r = glm::quat(1, 0, 0, 0)) {
    LocalTRS l;
    l.T = t;
    l.R = r;
    return l;
}
glm::quat Rot(float deg, glm::vec3 axis) { return glm::angleAxis(glm::radians(deg), glm::normalize(axis)); }

// A small chain: root -> a -> b -> c (+ d under a).
Skeleton Chain() {
    Skeleton s;
    const int root = s.AddBone("root", -1, At(glm::vec3(0.0f)));
    const int a = s.AddBone("a", root, At(glm::vec3(0, 1, 0)));
    const int b = s.AddBone("b", a, At(glm::vec3(0, 0.5f, 0)));
    s.AddBone("c", b, At(glm::vec3(0, 0.5f, 0)));
    s.AddBone("d", a, At(glm::vec3(0.3f, 0, 0)));
    return s;
}

Pose Rotated(const Skeleton& s, float deg, glm::vec3 axis) {
    Pose p = s.Bind;
    for (LocalTRS& l : p) l.R = glm::normalize(Rot(deg, axis) * l.R);
    return p;
}

// ---- blending ---------------------------------------------------------------------------------------------------------

void TestBlendWeights() {
    const Skeleton s = Chain();
    const Pose a = Rotated(s, 0.0f, glm::vec3(0, 0, 1));
    const Pose b = Rotated(s, 60.0f, glm::vec3(0, 0, 1));
    const Pose c = Rotated(s, -40.0f, glm::vec3(1, 0, 0));
    Pose out;
    // Weights are normalized: (2, 2) is the halfway blend, the same as (0.5, 0.5).
    const Pose* two[2] = {&a, &b};
    float w2[2] = {2.0f, 2.0f};
    BlendPoses(two, w2, 2, out);
    CHECK(out.size() == a.size());
    CHECK(AngleDeg(out[1].R, Rot(30.0f, glm::vec3(0, 0, 1))) < 0.05f);
    // One weight at 1, the rest 0: exactly that pose.
    const Pose* three[3] = {&a, &b, &c};
    float only[3] = {0.0f, 0.0f, 1.0f};
    BlendPoses(three, only, 3, out);
    bool same = true;
    for (size_t i = 0; i < out.size(); ++i) same = same && SameRot(out[i].R, c[i].R) && Near(out[i].T, c[i].T);
    CHECK(same);
    // A three-way blend stays a unit rotation, and the same weights in another order give the same pose.
    float w3[3] = {0.2f, 0.5f, 0.3f};
    BlendPoses(three, w3, 3, out);
    const Pose* other[3] = {&c, &a, &b};
    float w3o[3] = {0.3f, 0.2f, 0.5f};
    Pose out2;
    BlendPoses(other, w3o, 3, out2);
    bool unit = true, order = true;
    for (size_t i = 0; i < out.size(); ++i) {
        unit = unit && Near(glm::length(out[i].R), 1.0f, 1e-5f);
        order = order && SameRot(out[i].R, out2[i].R, 1e-5f) && Near(out[i].T, out2[i].T, 1e-5f);
    }
    CHECK(unit);
    CHECK(order);
    // Opposite-signed quaternions (the same rotation) blend as the same rotation, not through zero.
    Pose neg = b;
    for (LocalTRS& l : neg) l.R = -l.R;
    const Pose* signs[2] = {&b, &neg};
    float half[2] = {0.5f, 0.5f};
    BlendPoses(signs, half, 2, out);
    CHECK(SameRot(out[1].R, b[1].R));
    // BlendTwo matches LocalTRS::Blend.
    BlendTwo(a, b, 0.25f, out);
    CHECK(SameRot(out[2].R, LocalTRS::Blend(a[2], b[2], 0.25f).R));
}

void TestMask() {
    const Skeleton s = Chain();
    // "a" and below at 0.5, then "b" alone at 1 (no descendants): c keeps 0.5, d 0.5, root 0.
    std::vector<std::string> missing;
    const BoneMask m = BuildMask(s, {{"a", 0.5f, true}, {"b", 1.0f, false}, {"nope", 1.0f, true}}, &missing);
    CHECK(Near(m.At(0), 0.0f) && Near(m.At(1), 0.5f) && Near(m.At(2), 1.0f) && Near(m.At(3), 0.5f) && Near(m.At(4), 0.5f));
    CHECK(missing.size() == 1 && missing[0] == "nope");
    CHECK(s.IsInSubtree(3, 1) && !s.IsInSubtree(4, 2) && s.IsInSubtree(2, 2));
    // A masked blend moves only the masked bones, each by its weight.
    Pose base = s.Bind;
    const Pose layer = Rotated(s, 90.0f, glm::vec3(0, 0, 1));
    BlendMasked(base, layer, &m, 1.0f);
    CHECK(SameRot(base[0].R, s.Bind[0].R));
    CHECK(AngleDeg(base[1].R, Rot(45.0f, glm::vec3(0, 0, 1))) < 0.05f);
    CHECK(SameRot(base[2].R, layer[2].R));
    // Layer weight 0: nothing.
    Pose untouched = s.Bind;
    BlendMasked(untouched, layer, &m, 0.0f);
    CHECK(SameRot(untouched[2].R, s.Bind[2].R));
}

void TestAdditiveIdentity() {
    const Skeleton s = Chain();
    Pose p = Rotated(s, 35.0f, glm::vec3(1, 2, 0));
    p[2].T += glm::vec3(0.1f, 0.0f, -0.2f);
    p[3].S = glm::vec3(1.2f);
    // A pose against itself: the identity, and applying it changes nothing.
    Pose delta;
    MakeAdditive(p, p, delta);
    bool identity = true;
    for (const LocalTRS& d : delta) identity = identity && Near(d.T, glm::vec3(0.0f)) && SameRot(d.R, glm::quat(1, 0, 0, 0)) && Near(d.S, glm::vec3(1.0f));
    CHECK(identity);
    Pose base = Rotated(s, -20.0f, glm::vec3(0, 1, 0));
    const Pose before = base;
    ApplyAdditive(base, delta, nullptr, 1.0f);
    bool unchanged = true;
    for (size_t i = 0; i < base.size(); ++i) unchanged = unchanged && SameRot(base[i].R, before[i].R) && Near(base[i].T, before[i].T);
    CHECK(unchanged);
    // The delta of a pose against the bind, applied at weight 1 on the bind, gives the pose back; at 0.5 half of it.
    MakeAdditive(p, s.Bind, delta);
    Pose rebuilt = s.Bind;
    ApplyAdditive(rebuilt, delta, nullptr, 1.0f);
    bool back = true;
    for (size_t i = 0; i < p.size(); ++i) back = back && SameRot(rebuilt[i].R, p[i].R) && Near(rebuilt[i].T, p[i].T) && Near(rebuilt[i].S, p[i].S);
    CHECK(back);
    Pose halfway = s.Bind;
    ApplyAdditive(halfway, delta, nullptr, 0.5f);
    CHECK(Near(AngleDeg(halfway[1].R, s.Bind[1].R), 17.5f, 0.05f));
    // Past 1 it exaggerates (a state's additiveScale): 1.5x the angle about the same axis, 1.5x the translation.
    Pose louder = s.Bind;
    ApplyAdditive(louder, delta, nullptr, 1.5f);
    CHECK(Near(AngleDeg(louder[1].R, s.Bind[1].R), 52.5f, 0.05f));
    CHECK(SameRot(glm::slerp(s.Bind[1].R, louder[1].R, 2.0f / 3.0f), p[1].R, 1e-4f));
    CHECK(Near(louder[2].T - s.Bind[2].T, 1.5f * (p[2].T - s.Bind[2].T)));
}

void TestMeshSpaceAdditive() {
    // A spine: root -> s1 -> s2 -> s3 -> head, each 0.2 up.
    Skeleton s;
    int p = s.AddBone("root", -1, At(glm::vec3(0.0f)));
    for (const char* n : {"s1", "s2", "s3", "head"}) p = s.AddBone(n, p, At(glm::vec3(0, 0.2f, 0)));
    // The aim offset: the head bone turned 30 degrees about model Y (yaw), relative to the reference (bind).
    Pose aim = s.Bind;
    aim[2].R = Rot(30.0f, glm::vec3(0, 1, 0)); // all the yaw put on s2 by the clip
    std::vector<glm::quat> delta, scratch, oldR, newR;
    MakeMeshSpaceAdditive(s, aim, s.Bind, delta, scratch);
    // The base pose leans the spine 40 degrees forward (about X) at s1: in local space the yaw would turn about the
    // leaned axis; in mesh space it turns about model Y, as the aim says.
    Pose base = s.Bind;
    base[1].R = Rot(40.0f, glm::vec3(1, 0, 0));
    BoneMask mask = BuildMask(s, {{"s1", 1.0f, true}});
    Pose meshed = base;
    ApplyMeshSpaceAdditive(s, meshed, delta, &mask, 1.0f, oldR, newR);
    std::vector<glm::quat> baseModel, meshModel;
    LocalToModelRotations(s, base, baseModel);
    LocalToModelRotations(s, meshed, meshModel);
    // Every bone from s2 down: its model rotation is the base's, turned 30 degrees about model Y.
    bool yaw = true;
    for (int i = 2; i < s.Count(); ++i) yaw = yaw && SameRot(meshModel[(size_t)i], Rot(30.0f, glm::vec3(0, 1, 0)) * baseModel[(size_t)i], 1e-4f);
    CHECK(yaw);
    CHECK(SameRot(meshModel[1], baseModel[1])); // s1 had no delta
    // The local-space additive of the same clip would not: it turns s2 about its own (leaned) Y.
    Pose localDelta;
    MakeAdditive(aim, s.Bind, localDelta);
    Pose local = base;
    ApplyAdditive(local, localDelta, nullptr, 1.0f);
    std::vector<glm::quat> localModel;
    LocalToModelRotations(s, local, localModel);
    CHECK(!SameRot(localModel[4], Rot(30.0f, glm::vec3(0, 1, 0)) * baseModel[4], 1e-3f));
    // Weight 0.5: half the yaw. Mask 0 on the chain: nothing.
    Pose half = base;
    ApplyMeshSpaceAdditive(s, half, delta, &mask, 0.5f, oldR, newR);
    std::vector<glm::quat> halfModel;
    LocalToModelRotations(s, half, halfModel);
    CHECK(SameRot(halfModel[4], Rot(15.0f, glm::vec3(0, 1, 0)) * baseModel[4], 1e-4f));
    BoneMask none = BuildMask(s, {});
    Pose zero = base;
    ApplyMeshSpaceAdditive(s, zero, delta, &none, 1.0f, oldR, newR);
    CHECK(SameRot(zero[4].R, base[4].R) && SameRot(zero[2].R, base[2].R));
}

// ---- blend space ------------------------------------------------------------------------------------------------------

BlendSpace2D EightWay() {
    BlendSpace2D b;
    b.Name = "move";
    b.Samples.push_back({"idle", 0.0f, 0.0f, true});
    const char* names[8] = {"F", "FR", "R", "BR", "B", "BL", "L", "FL"};
    const float dirs[8] = {0, 45, 90, 135, 180, -135, -90, -45};
    for (int k = 0; k < 8; ++k) b.Samples.push_back({std::string("walk_") + names[k], dirs[k], 1.5f, false});
    // The run row has no back diagonals: borrowed from their neighbours.
    for (int k = 0; k < 8; ++k)
        if (k != 3 && k != 5) b.Samples.push_back({std::string("run_") + names[k], dirs[k], 4.0f, false});
    return b;
}

float WeightOf(const BlendSpace2D& b, const int* ids, const float* ws, int n, const std::string& clip) {
    float w = 0.0f;
    for (int k = 0; k < n; ++k)
        if (b.Samples[(size_t)ids[k]].Clip == clip) w += ws[k];
    return w;
}

void TestBlendSpace() {
    BlendSpace2D b = EightWay();
    std::string err;
    CHECK(b.Finalize(&err));
    CHECK(b.Xs.size() == 8 && b.Ys.size() == 3);
    CHECK(b.Warnings.size() == 2); // the two borrowed run diagonals
    int ids[4];
    float ws[4];
    auto sum = [&](int n) { float s = 0; for (int k = 0; k < n; ++k) s += ws[k]; return s; };
    // A grid point exactly: one clip at 1.
    int n = b.Evaluate(90.0f, 1.5f, ids, ws);
    CHECK(n == 1 && b.Samples[(size_t)ids[0]].Clip == "walk_R" && Near(ws[0], 1.0f));
    // Between two directions at a row: half each.
    n = b.Evaluate(22.5f, 1.5f, ids, ws);
    CHECK(n == 2 && Near(WeightOf(b, ids, ws, n, "walk_F"), 0.5f) && Near(WeightOf(b, ids, ws, n, "walk_FR"), 0.5f));
    // Across the +-180 seam: -170 is between B (180) and BL (-135).
    n = b.Evaluate(-170.0f, 1.5f, ids, ws);
    CHECK(Near(WeightOf(b, ids, ws, n, "walk_B"), 35.0f / 45.0f, 1e-3f) && Near(WeightOf(b, ids, ws, n, "walk_BL"), 10.0f / 45.0f, 1e-3f));
    CHECK(Near(sum(n), 1.0f));
    n = b.Evaluate(190.0f, 1.5f, ids, ws); // wraps to -170
    CHECK(Near(WeightOf(b, ids, ws, n, "walk_B"), 35.0f / 45.0f, 1e-3f));
    // Speed 0: the idle row, any direction.
    n = b.Evaluate(123.0f, 0.0f, ids, ws);
    CHECK(n == 1 && b.Samples[(size_t)ids[0]].Clip == "idle");
    // Between idle and walk: idle + the two walk directions, weights summing to 1.
    n = b.Evaluate(45.0f, 0.75f, ids, ws);
    CHECK(Near(WeightOf(b, ids, ws, n, "idle"), 0.5f) && Near(WeightOf(b, ids, ws, n, "walk_FR"), 0.5f) && Near(sum(n), 1.0f));
    // Past the top speed: clamped to the run row. Below 0: idle.
    n = b.Evaluate(0.0f, 9.0f, ids, ws);
    CHECK(n == 1 && b.Samples[(size_t)ids[0]].Clip == "run_F");
    n = b.Evaluate(0.0f, -1.0f, ids, ws);
    CHECK(n == 1 && b.Samples[(size_t)ids[0]].Clip == "idle");
    // A borrowed point: the run row at 135 uses a neighbour (BR missing -> R or B), never an empty slot.
    n = b.Evaluate(135.0f, 4.0f, ids, ws);
    CHECK(n == 1 && (b.Samples[(size_t)ids[0]].Clip == "run_R" || b.Samples[(size_t)ids[0]].Clip == "run_B"));
    // Every point in a sweep sums to 1 with at most 4 clips.
    bool ok = true;
    for (float x = -200.0f; x <= 200.0f; x += 7.3f)
        for (float y = -0.5f; y <= 5.0f; y += 0.37f) {
            n = b.Evaluate(x, y, ids, ws);
            ok = ok && n >= 1 && n <= 4 && Near(sum(n), 1.0f, 1e-4f);
        }
    CHECK(ok);
    // NaN input: still a valid answer.
    n = b.Evaluate(std::nanf(""), std::nanf(""), ids, ws);
    CHECK(n >= 1 && Near(sum(n), 1.0f));
    // One sample; no samples.
    BlendSpace2D one;
    one.Samples.push_back({"only", 10.0f, 2.0f, false});
    CHECK(one.Finalize());
    n = one.Evaluate(-100.0f, 0.0f, ids, ws);
    CHECK(n == 1 && ids[0] == 0 && Near(ws[0], 1.0f));
    BlendSpace2D empty;
    CHECK(!empty.Finalize(&err) && !err.empty());
    // Non-circular X (aim offset: yaw clamped, not wrapped).
    BlendSpace2D aim;
    aim.XPeriod = 0.0f;
    for (float x : {-90.0f, 0.0f, 90.0f})
        for (float y : {-45.0f, 0.0f, 45.0f}) aim.Samples.push_back({std::to_string((int)x) + "_" + std::to_string((int)y), x, y, false});
    CHECK(aim.Finalize());
    n = aim.Evaluate(170.0f, 0.0f, ids, ws);
    CHECK(n == 1 && aim.Samples[(size_t)ids[0]].Clip == "90_0");
    n = aim.Evaluate(45.0f, 22.5f, ids, ws);
    CHECK(n == 4 && Near(ws[0], 0.25f) && Near(ws[3], 0.25f));
}

// ---- inertialization ---------------------------------------------------------------------------------------------------

void TestInertialization() {
    const Skeleton s = Chain();
    const float dt = 1.0f / 60.0f;
    // The source was turning about Z at 90 deg/s (two frames shown), the target is a different pose.
    const Pose prev = Rotated(s, 10.0f, glm::vec3(0, 0, 1));
    const Pose last = Rotated(s, 11.5f, glm::vec3(0, 0, 1));
    Pose target = Rotated(s, -50.0f, glm::vec3(1, 0, 0));
    target[1].T += glm::vec3(0.2f, 0.0f, 0.0f);
    Inertialization in;
    in.Params.BlendTime = 0.25f;
    in.Transition(prev, last, dt);
    CHECK(in.Blending());
    Pose out;
    in.Update(dt, target, out);
    // No pop: the first frame is close to the last shown pose continued (one frame of the old velocity, a sliver of
    // blend), nowhere near the target.
    CHECK(AngleDeg(out[1].R, last[1].R) < 3.0f);
    CHECK(AngleDeg(out[1].R, target[1].R) > 40.0f);
    // Smooth all the way: no frame jumps more than a few degrees, and the output reaches the target exactly.
    float worst = 0.0f;
    Pose before = out;
    for (int f = 0; f < 30; ++f) {
        in.Update(dt, target, out);
        worst = std::max(worst, AngleDeg(out[1].R, before[1].R));
        before = out;
    }
    CHECK(worst < 8.0f);
    CHECK(!in.Blending());
    bool reached = true;
    for (size_t i = 0; i < out.size(); ++i) reached = reached && SameRot(out[i].R, target[i].R) && Near(out[i].T, target[i].T);
    CHECK(reached);
    // A wild last frame (180 deg in one frame) is clamped: the extrapolation can't spin the bone.
    const Pose spun = Rotated(s, 179.0f, glm::vec3(0, 1, 0));
    in.Params.MaxAngularVelocity = 2.0f * 3.14159265f;
    in.Transition(s.Bind, spun, dt);
    in.Update(dt, spun, out);
    CHECK(AngleDeg(out[1].R, spun[1].R) < 7.0f); // at most 360 deg/s x one frame of travel
    // A transition mid-blend continues from what's shown.
    in.Transition(s.Bind, s.Bind, dt, 0.2f);
    in.Update(dt, target, out);
    const Pose shown = out;
    Pose shownPrev = shown;
    in.Update(dt, target, out);
    in.Transition(shown, out, dt, 0.2f);
    const Pose lastShown = out;
    in.Update(dt, s.Bind, out);
    CHECK(AngleDeg(out[1].R, lastShown[1].R) < 3.0f);
    (void)shownPrev;
}

// ---- state machine ----------------------------------------------------------------------------------------------------

// A clip on the chain skeleton: bone "a" turns `deg` about Z over the clip (so poses differ), with metadata.
std::unique_ptr<KeyedPoseClip> MakeClip(const Skeleton& s, float length, bool loop, float deg) {
    auto c = std::make_unique<KeyedPoseClip>();
    c->M.Length = length;
    c->M.Loop = loop;
    c->Times = {0.0f, length * 0.5f};
    c->Keys = {s.Bind, Rotated(s, deg, glm::vec3(0, 0, 1))};
    if (!loop) {
        c->Times.push_back(length);
        c->Keys.push_back(Rotated(s, deg * 0.5f, glm::vec3(0, 0, 1)));
    }
    return c;
}

const char* kGraph = R"({
  "eventWeightThreshold": 0.3,
  "masks": { "upper": [ { "bone": "b" } ] },
  "layers": [
    { "name": "loco", "entry": "Idle",
      "states": [ { "name": "Idle", "clip": "idle" },
                  { "name": "Walk", "clip": "walk", "speedMatch": true },
                  { "name": "Jump", "clip": "jump" },
                  { "name": "Land", "clip": "land" } ],
      "transitions": [
        { "from": "*", "to": "Jump", "when": [ { "event": "jump" } ], "duration": 0.1 },
        { "from": "Jump", "to": "Land", "kind": "waitForEnd" },
        { "from": "Land", "to": "Idle", "kind": "waitForEnd", "exitTime": 0.5 },
        { "from": "Idle", "to": "Walk", "kind": "clip", "angleParam": "direction", "blendOut": 0.1,
          "when": [ { "param": "speed", "op": ">", "value": 0.5 } ],
          "clips": [ { "clip": "start_0", "angle": 0 }, { "clip": "start_90", "angle": 90 },
                     { "clip": "start_m90", "angle": -90 }, { "clip": "start_180", "angle": 180 } ] },
        { "from": "Walk", "to": "Idle", "kind": "clip", "matchFoot": true,
          "when": [ { "param": "speed", "op": "<", "value": 0.2 } ],
          "clips": [ { "clip": "stop_lu", "foot": "LU" }, { "clip": "stop_ru", "foot": "RU" } ] }
      ] },
    { "name": "upper", "mask": "upper", "entry": "None", "fadeIn": 0.1, "fadeOut": 0.1,
      "states": [ { "name": "None", "empty": true }, { "name": "Reload", "clip": "reload" } ],
      "transitions": [
        { "from": "None", "to": "Reload", "when": [ { "event": "reload" }, { "param": "weaponClass", "op": "==", "value": "rifle" } ] },
        { "from": "Reload", "to": "None", "kind": "waitForEnd" }
      ] }
  ]
})";

struct GraphFixture {
    Skeleton S = Chain();
    MapClipProvider Clips;
    AnimGraphDef Def;
    const ClipSource* Walk = nullptr;
    GraphFixture() {
        auto walk = MakeClip(S, 1.0f, true, 30.0f);
        walk->M.Speed = 1.5f;
        walk->M.Events = {{0.1f, "footstep_l"}, {0.6f, "footstep_r"}};
        walk->M.SyncMarkers = {{0.1f, 0}, {0.6f, 1}};
        walk->M.Contacts[0] = {{0.05f, 0.5f}};
        walk->M.Contacts[1] = {{0.55f, 0.02f}}; // wraps over the loop's end
        walk->M.Finalize();
        Walk = walk.get();
        Clips.Add("walk", std::move(walk));
        Clips.Add("idle", MakeClip(S, 2.0f, true, 5.0f));
        Clips.Add("jump", MakeClip(S, 0.5f, false, -20.0f));
        Clips.Add("land", MakeClip(S, 0.4f, false, 10.0f));
        for (const char* n : {"start_0", "start_90", "start_m90", "start_180", "stop_lu", "stop_ru"}) {
            auto c = MakeClip(S, 0.4f, false, 15.0f);
            c->M.SyncMarkers = {{0.3f, std::string(n) == "stop_lu" ? 0 : 1}};
            c->M.Finalize();
            Clips.Add(n, std::move(c));
        }
        auto reload = MakeClip(S, 0.6f, false, 70.0f);
        reload->M.Events = {{0.2f, "mag_out"}, {0.45f, "mag_in"}};
        reload->M.LeftHandIK = {{0.0f, 1.0f}, {0.1f, 0.0f}, {0.5f, 0.0f}, {0.6f, 1.0f}};
        reload->M.Finalize();
        Clips.Add("reload", std::move(reload));
        std::string err;
        CHECK(Def.FromJson(kGraph, &err));
        if (!err.empty()) std::printf("[UnitTest]   graph error: %s\n", err.c_str());
    }
};

int CountEvents(const AnimGraphInstance& g, const char* name) {
    int n = 0;
    for (const AnimEventOut& e : g.Events()) n += e.Hash == AnimHash(name) ? 1 : 0;
    return n;
}

void TestGraphTransitions() {
    GraphFixture f;
    AnimGraphInstance g;
    std::vector<std::string> missing;
    CHECK(g.Bind(f.Def, f.S, f.Clips, &missing));
    CHECK(missing.empty());
    Pose out;
    AnimParams p;
    const float dt = 1.0f / 60.0f;
    g.Update(dt, p, out);
    CHECK(out.size() == (size_t)f.S.Count());
    CHECK(g.CurrentStateName(0) == "Idle");
    // Speed up, moving right (+100 degrees): the start clip nearest 100 degrees (90) plays, the layer in Walk.
    p.Speed = 1.5f;
    p.Direction = 100.0f;
    g.Update(dt, p, out);
    CHECK(g.CurrentStateName(0) == "Walk");
    CHECK(g.TransitionClip(0) == f.Clips.FindClip("start_90"));
    CHECK(g.Inertializing(0));
    // The start clip plays out (0.4 s) and hands over to the walk loop.
    for (int i = 0; i < 30; ++i) g.Update(dt, p, out);
    CHECK(!g.PlayingTransitionClip(0) && g.CurrentStateName(0) == "Walk");
    // Back to idle, then a start to the back-left (-150): the 180 bucket.
    g.ForceState(0, f.Def.FindState(0, "Idle"));
    p.Direction = -150.0f;
    g.Update(dt, p, out);
    CHECK(g.TransitionClip(0) == f.Clips.FindClip("start_180"));
    // Stop: the clip for the foot that is up. Walk at 0.3 s: the left foot is down, the right up (RU).
    g.ForceState(0, f.Def.FindState(0, "Walk"));
    p.Speed = 1.5f;
    g.Update(0.3f, p, out);
    CHECK(g.CurrentFootPhase() == FootPhase::RU);
    p.Speed = 0.0f;
    g.Update(dt, p, out);
    CHECK(g.CurrentStateName(0) == "Idle" && g.TransitionClip(0) == f.Clips.FindClip("stop_ru"));
    // ... at 0.8 s the right foot is down: LU.
    g.ForceState(0, f.Def.FindState(0, "Walk"));
    p.Speed = 1.5f;
    g.Update(0.8f, p, out);
    CHECK(g.CurrentFootPhase() == FootPhase::LU);
    p.Speed = 0.0f;
    g.Update(dt, p, out);
    CHECK(g.TransitionClip(0) == f.Clips.FindClip("stop_lu"));
    // Jump from anywhere (one-shot event), then Land when the jump clip ends, then Idle at half the land clip.
    p.Raise(AnimEvent_Jump);
    g.Update(dt, p, out);
    p.ClearEvents();
    CHECK(g.CurrentStateName(0) == "Jump");
    g.Update(0.3f, p, out);
    CHECK(g.CurrentStateName(0) == "Jump"); // 0.3 of 0.5 s: waits
    g.Update(0.25f, p, out);
    CHECK(g.CurrentStateName(0) == "Land");
    g.Update(0.1f, p, out);
    CHECK(g.CurrentStateName(0) == "Land");
    g.Update(0.15f, p, out); // 0.25 of 0.4 s: past exitTime 0.5
    CHECK(g.CurrentStateName(0) == "Idle");
    // The event was one frame only: no second jump.
    g.Update(dt, p, out);
    CHECK(g.CurrentStateName(0) == "Idle");
    // stateTime / normalizedTime conditions read the graph's own clocks.
    CHECK(g.StateTime(0) > 0.0f && g.StateTime(0) < 0.1f);
}

void TestGraphEventsAndRate() {
    GraphFixture f;
    AnimGraphInstance g;
    CHECK(g.Bind(f.Def, f.S, f.Clips));
    int callbacks = 0;
    g.OnEvent = [&](const AnimEventOut&) { ++callbacks; };
    Pose out;
    AnimParams p;
    p.Speed = 1.5f; // the clip's own speed: play rate 1
    g.ForceState(0, f.Def.FindState(0, "Walk"));
    g.Update(0.9f, p, out); // [0, 0.9): both footsteps
    CHECK(CountEvents(g, "footstep_l") == 1 && CountEvents(g, "footstep_r") == 1);
    CHECK(Near(g.PlayRate(0), 1.0f) && Near(g.StrideWarp(), 1.0f));
    g.Update(0.25f, p, out); // [0.9, 1.15): crosses the loop's end, footstep_l at 1.1 fires once
    CHECK(CountEvents(g, "footstep_l") == 1 && CountEvents(g, "footstep_r") == 0);
    g.Update(0.2f, p, out); // [1.15, 1.35): nothing
    CHECK(g.Events().empty());
    CHECK(callbacks == 3);
    // Play rate matches speed within +-10%: 1.6 m/s on a 1.5 m/s clip plays at 1.0667; 3 m/s caps at 1.1 and the rest
    // (3 / 1.5 / 1.1 = 1.82, capped at 1.5) is the stride warp's.
    p.Speed = 1.6f;
    g.Update(0.01f, p, out);
    CHECK(Near(g.PlayRate(0), 1.6f / 1.5f, 1e-4f) && Near(g.StrideWarp(), 1.0f, 1e-4f));
    p.Speed = 3.0f;
    g.Update(0.01f, p, out);
    CHECK(Near(g.PlayRate(0), 1.1f, 1e-4f) && Near(g.StrideWarp(), 1.5f, 1e-4f));
    p.Speed = 1.2f;
    g.Update(0.01f, p, out);
    CHECK(Near(g.PlayRate(0), 0.9f, 1e-4f) && Near(g.StrideWarp(), (1.2f / 1.5f) / 0.9f, 1e-4f));
    // At 1.1x, one second of game time is 1.1 s of clip: from a footstep_l, the next footstep_r (0.5 s of clip later)
    // lands after 0.4545 s.
    g.ForceState(0, f.Def.FindState(0, "Walk"));
    p.Speed = 3.0f;
    g.Update(0.1f / 1.1f + 1e-3f, p, out); // just past footstep_l
    g.Update(0.5f / 1.1f - 2e-3f, p, out);
    CHECK(CountEvents(g, "footstep_r") == 0);
    g.Update(3e-3f, p, out);
    CHECK(CountEvents(g, "footstep_r") == 1);
    // A clip that doesn't loop fires each event once and stays at its end.
    p.Speed = 0.0f;
    p.WeaponClass = AnimHash("shotgun");
    p.Raise(AnimEvent_Reload);
    g.Update(0.01f, p, out);
    CHECK(g.CurrentStateName(1) == "None"); // the condition wants a rifle
    p.WeaponClass = AnimHash("rifle");
    g.Update(0.01f, p, out);
    p.ClearEvents();
    CHECK(g.CurrentStateName(1) == "Reload");
    // The reload's IK curve drops the left hand's IK to 0 mid-clip; the layer fades in.
    g.Update(0.25f, p, out);
    CHECK(CountEvents(g, "mag_out") == 1);
    CHECK(g.LayerWeight(1) > 0.99f);
    CHECK(g.LeftHandIKWeight() < 0.01f);
    g.Update(0.5f, p, out); // past its end: mag_in once, then back to None (waitForEnd)
    CHECK(CountEvents(g, "mag_in") == 1);
    CHECK(g.CurrentStateName(1) == "None");
    for (int i = 0; i < 12; ++i) g.Update(1.0f / 60.0f, p, out);
    CHECK(g.LayerWeight(1) < 0.01f);
    CHECK(CountEvents(g, "mag_in") == 0);
    // The masked layer moved only its bones: "a" (not in the mask) is locomotion's.
}

void TestGraphBlendSpaceEvents() {
    // A blend space of two walks, both with footsteps: blended 70/30 their events fire once per foot (deduplicated);
    // a clip under the weight threshold fires none of its own.
    Skeleton s = Chain();
    MapClipProvider clips;
    for (int k = 0; k < 2; ++k) {
        auto c = MakeClip(s, k == 0 ? 1.0f : 1.2f, true, 20.0f);
        c->M.Speed = k == 0 ? 1.5f : 3.0f;
        c->M.Events = {{0.1f * c->M.Length, "footstep_l"}, {0.6f * c->M.Length, "footstep_r"}};
        if (k == 1) c->M.Events.push_back({0.3f, "only_run"});
        c->M.SyncMarkers = {{0.1f * c->M.Length, 0}, {0.6f * c->M.Length, 1}};
        c->M.Finalize();
        clips.Add(k == 0 ? "walk" : "run", std::move(c));
    }
    const char* json = R"({ "blendSpaces": { "move": { "x": "direction", "y": "speed",
        "samples": [ { "clip": "walk", "y": 1.5, "anyX": true }, { "clip": "run", "y": 3.0, "anyX": true } ] } },
      "layers": [ { "name": "loco", "states": [ { "name": "Move", "blendSpace": "move" } ] } ] })";
    AnimGraphDef def;
    std::string err;
    CHECK(def.FromJson(json, &err));
    AnimGraphInstance g;
    CHECK(g.Bind(def, s, clips));
    AnimParams p;
    p.Speed = 1.5f + 0.2f * 1.5f; // 80% walk, 20% run (under the 0.3 threshold)
    Pose out;
    int l = 0, r = 0, run = 0;
    for (int i = 0; i < 120; ++i) {
        g.Update(1.0f / 60.0f, p, out);
        l += CountEvents(g, "footstep_l");
        r += CountEvents(g, "footstep_r");
        run += CountEvents(g, "only_run");
    }
    // Two seconds at a blended cycle of 1.04 s: about two of each, never doubled by the two clips.
    CHECK(l >= 1 && l <= 2 && r >= 1 && r <= 2);
    CHECK(run == 0);
}

void TestGraphParseErrors() {
    AnimGraphDef def;
    std::string err;
    CHECK(!def.FromJson("{", &err) && !err.empty());
    CHECK(!def.FromJson(R"({"layers":[{"states":[{"name":"A","clip":"a"}],"transitions":[{"from":"A","to":"B"}]}]})", &err));
    CHECK(err.find("unknown state 'B'") != std::string::npos);
    CHECK(!def.FromJson(R"({"layers":[{"states":[{"name":"A","clip":"a"}],"transitions":[{"to":"A","when":[{"param":"bogus"}]}]}]})", &err));
    // A missing clip is reported at Bind, and its state plays the bind pose.
    CHECK(def.FromJson(R"({"layers":[{"states":[{"name":"A","clip":"nowhere"}]}]})", &err));
    Skeleton s = Chain();
    MapClipProvider none;
    AnimGraphInstance g;
    std::vector<std::string> missing;
    CHECK(g.Bind(def, s, none, &missing));
    CHECK(missing.size() == 1 && missing[0] == "nowhere");
    Pose out;
    g.Update(0.1f, AnimParams{}, out);
    CHECK(out.size() == s.Bind.size() && SameRot(out[1].R, s.Bind[1].R));
}

void TestPlayerParams() {
    PlayerAnimParams pp;
    pp.Speed = 2.0f;
    pp.MoveDirection = -90.0f;
    pp.Stance = PlayerStance::Aim;
    pp.Posture = PlayerPosture::Crouch;
    pp.AimPitch = 12.0f;
    pp.Jumped = true;
    const AnimParams a = FromPlayerAnimParams(pp, AnimHash("rifle"));
    CHECK(a.Speed == 2.0f && a.Direction == -90.0f && a.Stance == AnimStance::Aim && a.Posture == AnimPosture::Crouch);
    CHECK(a.AimPitch == 12.0f && a.Has(AnimEvent_Jump) && !a.Has(AnimEvent_Land) && a.WeaponClass == AnimHash("rifle"));
}

// The "weapon" condition: two guns of one class (two pistols) pick their own states by the weapon's id, the class's
// other gun everything else; a gun change leaves the one set for the other.
void TestGraphWeaponParam() {
    const char* graph = R"({
  "layers": [
    { "name": "loco", "entry": "Idle", "states": [ { "name": "Idle", "clip": "idle" } ] },
    { "name": "hold", "entry": "None",
      "states": [ { "name": "None", "empty": true }, { "name": "PM", "clip": "idle" }, { "name": "R38", "clip": "idle" } ],
      "transitions": [
        { "from": "None", "to": "PM", "when": [ { "param": "weapon", "op": "==", "value": "makarov" } ] },
        { "from": "None", "to": "R38", "when": [ { "param": "weaponClass", "op": "==", "value": "pistol" },
                                                 { "param": "weapon", "op": "!=", "value": "makarov" } ] },
        { "from": "PM", "to": "None", "when": [ { "param": "weapon", "op": "!=", "value": "makarov" } ] },
        { "from": "R38", "to": "None", "when": [ { "param": "weapon", "op": "==", "value": "makarov" } ] }
      ] }
  ] })";
    Skeleton s = Chain();
    MapClipProvider clips;
    clips.Add("idle", MakeClip(s, 1.0f, true, 5.0f));
    AnimGraphDef def;
    std::string err;
    CHECK(def.FromJson(graph, &err));
    AnimGraphInstance g;
    CHECK(g.Bind(def, s, clips));
    Pose out;
    AnimParams p;
    p.WeaponClass = AnimHash("pistol");
    p.Weapon = AnimHash("makarov");
    g.Update(0.01f, p, out);
    CHECK(g.CurrentStateName(1) == "PM");
    p.Weapon = AnimHash("revolver38"); // the other pistol: out of the Makarov's set, into the class's
    g.Update(0.01f, p, out);
    g.Update(0.01f, p, out);
    CHECK(g.CurrentStateName(1) == "R38");
    p.Weapon = AnimHash("makarov");
    g.Update(0.01f, p, out);
    g.Update(0.01f, p, out);
    CHECK(g.CurrentStateName(1) == "PM");
    AnimParamId id{};
    CHECK(ParseAnimParam("weapon", id) && id == AnimParamId::Weapon);
}

// ---- IK -----------------------------------------------------------------------------------------------------------------

void TestTwoBoneIK() {
    // shoulder at the origin, elbow 1 along X, hand 1 further, the elbow bent 30 degrees in the XY plane.
    Skeleton s;
    const int root = s.AddBone("root", -1, At(glm::vec3(0.0f)));
    const int upper = s.AddBone("upper", root, At(glm::vec3(0.0f)));
    const int lower = s.AddBone("lower", upper, At(glm::vec3(1, 0, 0), Rot(30.0f, glm::vec3(0, 0, 1))));
    const int end = s.AddBone("end", lower, At(glm::vec3(1, 0, 0)));
    s.AddBone("finger", end, At(glm::vec3(0.1f, 0, 0)));
    auto solve = [&](glm::vec3 target, Pose& pose, std::vector<glm::mat4>& g, const glm::quat* rot = nullptr, float w = 1.0f) {
        pose = s.Bind;
        LocalToModel(s, pose, g);
        return IK::SolveTwoBone(pose, s.Parents, g, upper, lower, end, target, rot, w);
    };
    Pose pose;
    std::vector<glm::mat4> g;
    // Reachable targets are reached, in the plane the elbow bent in.
    bool reached = true, plane = true, lengths = true;
    for (glm::vec3 t : {glm::vec3(1.2f, 0.6f, 0.0f), glm::vec3(0.3f, 1.1f, 0.0f), glm::vec3(1.5f, -0.4f, 0.0f), glm::vec3(0.5f, 0.2f, 0.0f)}) {
        CHECK(solve(t, pose, g));
        reached = reached && Near(Position(g[(size_t)end]), t, 1e-4f);
        plane = plane && std::fabs(Position(g[(size_t)lower]).z) < 1e-5f;
        lengths = lengths && Near(glm::length(Position(g[(size_t)lower])), 1.0f, 1e-4f) &&
                  Near(glm::length(Position(g[(size_t)end]) - Position(g[(size_t)lower])), 1.0f, 1e-4f);
    }
    CHECK(reached && plane && lengths);
    // The elbow keeps its side of the bend: the bind elbow sits clockwise of the shoulder->hand line (-Z bend axis), so
    // for a target straight out along X it lands below it.
    solve(glm::vec3(1.6f, 0.0f, 0.0f), pose, g);
    CHECK(Position(g[(size_t)lower]).y < -0.5f);
    // A pole: with the limb dead straight (no bend plane of its own) the middle joint bends toward it; with a real bend
    // (the bind's 30 degrees) the pose's own side wins.
    {
        Skeleton st;
        const int r0 = st.AddBone("root", -1, At(glm::vec3(0.0f)));
        const int u0 = st.AddBone("upper", r0, At(glm::vec3(0.0f)));
        const int l0 = st.AddBone("lower", u0, At(glm::vec3(1, 0, 0)));
        const int e0 = st.AddBone("end", l0, At(glm::vec3(1, 0, 0)));
        Pose ps = st.Bind;
        std::vector<glm::mat4> gs;
        LocalToModel(st, ps, gs);
        const glm::vec3 down(0.0f, -1.0f, 0.0f), up(0.0f, 1.0f, 0.0f);
        CHECK(IK::SolveTwoBone(ps, st.Parents, gs, u0, l0, e0, glm::vec3(1.6f, 0.0f, 0.0f), nullptr, 1.0f, 0.0f, &down));
        CHECK(Position(gs[(size_t)l0]).y < -0.5f && Near(Position(gs[(size_t)e0]), glm::vec3(1.6f, 0, 0), 1e-4f));
        ps = st.Bind;
        LocalToModel(st, ps, gs);
        CHECK(IK::SolveTwoBone(ps, st.Parents, gs, u0, l0, e0, glm::vec3(1.6f, 0.0f, 0.0f), nullptr, 1.0f, 0.0f, &up));
        CHECK(Position(gs[(size_t)l0]).y > 0.5f);
        pose = s.Bind; // bent 30 degrees (below the line for this target): the pose's side kept against an "up" pole
        LocalToModel(s, pose, g);
        CHECK(IK::SolveTwoBone(pose, s.Parents, g, upper, lower, end, glm::vec3(1.6f, 0.0f, 0.0f), nullptr, 1.0f, 0.0f, &up));
        CHECK(Position(g[(size_t)lower]).y < -0.5f);
    }
    // Out of reach: the chain straightens toward it, a hair short (no lock), the end on the root->target line.
    solve(glm::vec3(5.0f, 1.0f, 0.0f), pose, g);
    const glm::vec3 e = Position(g[(size_t)end]);
    CHECK(Near(glm::length(e), 2.0f * 0.9999f, 1e-3f));
    CHECK(glm::length(glm::cross(glm::normalize(e), glm::normalize(glm::vec3(5, 1, 0)))) < 1e-3f);
    // An out-of-plane target: reached, and the bend plane only swings (the elbow stays off the root->target line).
    CHECK(solve(glm::vec3(1.0f, 0.5f, 0.8f), pose, g));
    CHECK(Near(Position(g[(size_t)end]), glm::vec3(1.0f, 0.5f, 0.8f), 1e-4f));
    // The end's rotation: kept in model space, or set; weight 0.5 goes halfway.
    const glm::quat want = Rot(70.0f, glm::vec3(0, 1, 0));
    solve(glm::vec3(1.2f, 0.6f, 0.0f), pose, g, &want);
    CHECK(SameRot(Rotation(g[(size_t)end]), want));
    solve(glm::vec3(1.0f, 1.0f, 0.0f), pose, g, nullptr, 0.5f);
    std::vector<glm::mat4> bindG;
    LocalToModel(s, s.Bind, bindG);
    CHECK(Near(Position(g[(size_t)end]), glm::mix(Position(bindG[(size_t)end]), glm::vec3(1.0f, 1.0f, 0.0f), 0.5f), 1e-4f));
    // The finger under the hand followed (the subtree was refreshed).
    CHECK(Near(glm::length(Position(g[4]) - Position(g[(size_t)end])), 0.1f, 1e-4f));
    // ClampReach: inside the soft limit untouched, past it drawn in under the hard limit.
    CHECK(Near(IK::ClampReach(glm::vec3(0.0f), glm::vec3(0.5f, 0, 0), 1.0f), glm::vec3(0.5f, 0, 0)));
    const glm::vec3 far = IK::ClampReach(glm::vec3(0.0f), glm::vec3(3.0f, 0, 0), 1.0f);
    CHECK(far.x <= 0.995f + 1e-6f && far.x > 0.98f);
    // Left-hand IK to a full transform.
    glm::mat4 target = glm::translate(glm::mat4(1.0f), glm::vec3(0.8f, 0.9f, 0.2f)) * glm::mat4_cast(want);
    pose = s.Bind;
    LocalToModel(s, pose, g);
    IK::LimbChain limb{upper, lower, end};
    CHECK(IK::SolveLimbToTarget(s, pose, g, limb, target, 1.0f));
    CHECK(Near(Position(g[(size_t)end]), glm::vec3(0.8f, 0.9f, 0.2f), 1e-4f) && SameRot(Rotation(g[(size_t)end]), want));
}

// A standing pair of legs: root at the ground, pelvis 0.95 up, thighs 0.15 out, knees bent a little forward, ankles
// 0.08 over the ground.
Skeleton Legs() {
    Skeleton s;
    const int root = s.AddBone("root", -1, At(glm::vec3(0.0f)));
    const int pelvis = s.AddBone("pelvis", root, At(glm::vec3(0, 0.95f, 0)));
    for (int side = 0; side < 2; ++side) {
        const char* sfx = side == 0 ? "_l" : "_r";
        const float x = side == 0 ? -0.15f : 0.15f;
        const int thigh = s.AddBone(std::string("thigh") + sfx, pelvis, At(glm::vec3(x, 0, 0), Rot(-8.0f, glm::vec3(1, 0, 0))));
        const int calf = s.AddBone(std::string("calf") + sfx, thigh, At(glm::vec3(0, -0.44f, 0), Rot(16.0f, glm::vec3(1, 0, 0))));
        const int foot = s.AddBone(std::string("foot") + sfx, calf, At(glm::vec3(0, -0.44f, 0), Rot(-8.0f, glm::vec3(1, 0, 0))));
        s.AddBone(std::string("ball") + sfx, foot, At(glm::vec3(0, -0.05f, 0.12f)));
    }
    return s;
}

// Heel plant: an animated pose with the left heel up 3 cm over its ball (the foot pitched 15 degrees about the ball)
// stands flat with the plant on: the heel down to within the tolerance, the ball where it was, the toes as animated, the
// flat right foot untouched. Off, or with the ball off the ground (a
// step), nothing changes.
void TestHeelPlant() {
    const Skeleton s = Legs();
    std::vector<glm::mat4> bindG, g;
    LocalToModel(s, s.Bind, bindG);
    IK::FootGrounding probe;
    CHECK(probe.Setup(s));
    const IK::LegChain L = probe.Legs[0], R = probe.Legs[1];
    auto raised = [&](float ballUp) {
        Pose p = s.Bind;
        p[(size_t)L.Foot].R = glm::normalize(p[(size_t)L.Foot].R * Rot(15.0f, glm::vec3(1, 0, 0)));
        // The ball's drop from the pitch, made up by lifting the leg: the ball back at its rest height (+ ballUp).
        const float ballDrop = 0.05f * std::cos(glm::radians(15.0f)) + 0.12f * std::sin(glm::radians(15.0f)) - 0.05f;
        p[(size_t)L.Thigh].T.y += ballDrop + ballUp;
        return p;
    };
    auto rise = [&](const std::vector<glm::mat4>& m, const IK::LegChain& leg) {
        return (Position(m[(size_t)leg.Foot]).y - Position(bindG[(size_t)leg.Foot]).y) -
               (Position(m[(size_t)leg.Ball]).y - Position(bindG[(size_t)leg.Ball]).y);
    };
    IK::PlaneGround flat;
    auto run = [&](float plant, float ballUp, IK::FootGrounding& feet, std::vector<glm::mat4>& anim) {
        Pose pose;
        for (int f = 0; f < 60; ++f) {
            pose = raised(ballUp);
            LocalToModel(s, pose, g);
            anim = g;
            IK::FootGroundingInput in;
            in.HeelPlant = plant;
            feet.Solve(s, pose, g, glm::mat4(1.0f), &flat, in, 1.0f / 60.0f);
        }
    };
    std::vector<glm::mat4> anim;
    IK::FootGrounding on;
    on.Setup(s);
    run(1.0f, 0.0f, on, anim);
    CHECK(rise(anim, L) > 0.025f);                                     // the animation's heel up ~3 cm
    CHECK(rise(g, L) < on.Settings.HeelPlantTolerance + 1e-3f);        // planted
    CHECK(rise(g, L) > on.Settings.HeelPlantTolerance - 1e-3f);        // to the tolerance, not past it
    CHECK(Near(Position(g[(size_t)L.Ball]), Position(anim[(size_t)L.Ball]), 3e-3f)); // turned about the ball
    CHECK(SameRot(Rotation(g[(size_t)L.Ball]), Rotation(anim[(size_t)L.Ball]), 1e-4f)); // the toes as they were
    CHECK(Near(Position(g[(size_t)R.Foot]), Position(anim[(size_t)R.Foot]), 1e-3f));     // the flat foot untouched
    // This leg stands 99% straight, so the heel's 2.5 cm comes partly from the pelvis: never more than the heel came down,
    // and the leg never asked past its reach.
    CHECK(on.PelvisOffset() < 0.0f && on.PelvisOffset() > -(rise(anim, L) + 2e-3f));
    CHECK(glm::length(Position(g[(size_t)L.Foot]) - Position(g[(size_t)L.Thigh])) <= 0.995f * 0.88f + 1e-4f);
    CHECK(on.HeelPlant(0) > 0.99f);
    // Off: the heel stays up.
    IK::FootGrounding off;
    off.Setup(s);
    run(0.0f, 0.0f, off, anim);
    CHECK(Near(rise(g, L), rise(anim, L), 1e-3f));
    // The ball 5 cm up (a step): left alone.
    IK::FootGrounding step;
    step.Setup(s);
    run(1.0f, 0.05f, step, anim);
    CHECK(Near(rise(g, L), rise(anim, L), 1e-3f) && step.HeelPlant(0) < 0.01f);
}

// Soles (FootGrounding::SetSole): the plant goes by the mesh's own heel and toes. Standing, the heel's lowest point comes
// down to the toes' and the sole sits on the ground; in a step (SoleContact, the clip's contact) up to SoleStanceHeel of
// the heel's lift comes off; and a sole sunk into the ground is raised out of it, contact or not.
void TestSolePlant() {
    const Skeleton s = Legs();
    std::vector<glm::mat4> bindG, g;
    LocalToModel(s, s.Bind, bindG);
    auto withSoles = [&](IK::FootGrounding& feet) {
        CHECK(feet.Setup(s));
        for (int f = 0; f < 2; ++f) {
            const IK::LegChain& leg = feet.Legs[f];
            const glm::vec3 ankle = Position(bindG[(size_t)leg.Foot]), ball = Position(bindG[(size_t)leg.Ball]);
            std::vector<IK::FootGrounding::SolePoint> pts;
            for (float dx : {-0.03f, 0.03f}) { // on the ground at bind: the heel under and behind the ankle, the toes ahead of the ball
                IK::FootGrounding::SolePoint heel, toe;
                heel.Joint = leg.Foot;
                heel.Local = glm::vec3(glm::inverse(bindG[(size_t)leg.Foot]) * glm::vec4(ankle.x + dx, 0.0f, ankle.z - 0.05f, 1.0f));
                heel.Heel = true;
                toe.Joint = leg.Ball;
                toe.Local = glm::vec3(glm::inverse(bindG[(size_t)leg.Ball]) * glm::vec4(ball.x + dx, 0.0f, ball.z + 0.05f, 1.0f));
                pts.push_back(heel);
                pts.push_back(toe);
            }
            feet.SetSole(f, pts);
        }
    };
    IK::FootGrounding probe;
    withSoles(probe);
    const IK::LegChain L = probe.Legs[0];
    glm::vec3 heel, toe;
    CHECK(probe.SoleLows(0, bindG, heel, toe) && Near(heel.y, 0.0f, 1e-5f) && Near(toe.y, 0.0f, 1e-5f));
    IK::PlaneGround flat;
    // The left heel up (the foot pitched 15 degrees about the ball, the ball kept at its height), the leg `down` lower.
    auto run = [&](IK::FootGrounding& feet, float plant, float soleContact, bool contact, float down) {
        Pose pose;
        for (int f = 0; f < 60; ++f) {
            pose = s.Bind;
            pose[(size_t)L.Foot].R = glm::normalize(pose[(size_t)L.Foot].R * Rot(15.0f, glm::vec3(1, 0, 0)));
            const float ballDrop = 0.05f * std::cos(glm::radians(15.0f)) + 0.12f * std::sin(glm::radians(15.0f)) - 0.05f;
            pose[(size_t)L.Thigh].T.y += ballDrop - down;
            LocalToModel(s, pose, g);
            IK::FootGroundingInput in;
            in.HeelPlant = plant;
            in.SoleContact = soleContact;
            in.Contact[0] = in.Contact[1] = contact;
            feet.Solve(s, pose, g, glm::mat4(1.0f), &flat, in, 1.0f / 60.0f);
        }
    };
    std::vector<glm::mat4> anim;
    {
        Pose pose = s.Bind;
        pose[(size_t)L.Foot].R = glm::normalize(pose[(size_t)L.Foot].R * Rot(15.0f, glm::vec3(1, 0, 0)));
        pose[(size_t)L.Thigh].T.y += 0.05f * std::cos(glm::radians(15.0f)) + 0.12f * std::sin(glm::radians(15.0f)) - 0.05f;
        LocalToModel(s, pose, anim);
    }
    glm::vec3 animHeel, animToe;
    probe.SoleLows(0, anim, animHeel, animToe);
    const float animRise = animHeel.y - animToe.y;
    CHECK(animRise > 0.03f); // the animation's heel well up over its toes
    // Standing: flat, on the ground.
    IK::FootGrounding stand;
    withSoles(stand);
    run(stand, 1.0f, 0.0f, false, 0.0f);
    CHECK(stand.SoleLows(0, g, heel, toe));
    CHECK(heel.y - toe.y < stand.Settings.HeelPlantTolerance + 2e-3f && heel.y - toe.y > -2e-3f);
    CHECK(std::fabs(std::min(heel.y, toe.y)) < 2e-3f);
    // In a step: SoleStanceHeel of it off, the rest left for the heel to roll up with.
    IK::FootGrounding step;
    withSoles(step);
    run(step, 0.0f, 1.0f, true, 0.0f);
    CHECK(step.SoleLows(0, g, heel, toe));
    const float keep = animRise - step.Settings.HeelPlantTolerance - step.Settings.SoleStanceHeel;
    CHECK(Near(heel.y - toe.y, keep + step.Settings.HeelPlantTolerance, 3e-3f));
    // Sunk 1 cm more into the ground, no contact window: raised out; without SoleContact left where it is.
    IK::FootGrounding guard, none;
    withSoles(guard);
    withSoles(none);
    run(guard, 0.0f, 1.0f, false, 0.01f);
    CHECK(guard.SoleLows(0, g, heel, toe) && std::min(heel.y, toe.y) > -1e-3f);
    run(none, 0.0f, 0.0f, false, 0.01f);
    CHECK(none.SoleLows(0, g, heel, toe) && std::min(heel.y, toe.y) < -0.015f); // the pitched toes 1.3 cm under too
}

void TestFootGrounding() {
    const Skeleton s = Legs();
    IK::FootGrounding feet;
    CHECK(feet.Setup(s));
    std::vector<glm::mat4> bindG;
    LocalToModel(s, s.Bind, bindG);
    const float ankle = Position(bindG[(size_t)feet.Legs[0].Foot]).y; // ~0.08 over the animation's ground
    // A slope rising to the right (+X): 15 degrees. The capsule stands on it at the origin (height 0).
    IK::PlaneGround slope;
    slope.Point = glm::vec3(0.0f);
    slope.Normal = glm::vec3(-std::sin(glm::radians(15.0f)), std::cos(glm::radians(15.0f)), 0.0f);
    Pose pose;
    std::vector<glm::mat4> g;
    IK::FootGroundingInput in;
    for (int f = 0; f < 60; ++f) { // a second, so the smoothing settles
        pose = s.Bind;
        LocalToModel(s, pose, g);
        feet.Solve(s, pose, g, glm::mat4(1.0f), &slope, in, 1.0f / 60.0f);
    }
    IK::GroundHit hl, hr;
    const glm::vec3 fl = Position(g[(size_t)feet.Legs[0].Foot]), fr = Position(g[(size_t)feet.Legs[1].Foot]);
    slope.Probe(fl.x, fl.z, 1.0f, hl);
    slope.Probe(fr.x, fr.z, 1.0f, hr);
    // Each ankle sits its animated height over the ground under it: the left lower, the right higher.
    CHECK(Near(fl.y - hl.Height, ankle, 3e-3f));
    CHECK(Near(fr.y - hr.Height, ankle, 3e-3f));
    CHECK(fr.y - fl.y > 0.06f);
    // The pelvis went down by what the lower (left) foot needed.
    const float drop = Position(g[(size_t)feet.Pelvis]).y - Position(bindG[(size_t)feet.Pelvis]).y;
    CHECK(drop < -0.03f && Near(drop, feet.PelvisOffset(), 1e-4f));
    CHECK(Near(drop, hl.Height, 0.01f));
    // The feet tilt with the slope: each foot's up axis turned toward the normal (by the full 15 degrees: under the
    // 35 degree limit, the foot at its rest height).
    const glm::vec3 upL = glm::normalize(glm::mat3(g[(size_t)feet.Legs[0].Foot]) * glm::inverse(glm::mat3(bindG[(size_t)feet.Legs[0].Foot])) * glm::vec3(0, 1, 0));
    CHECK(glm::degrees(std::acos(std::clamp(glm::dot(upL, slope.Normal), -1.0f, 1.0f))) < 1.0f);
    // Flat ground at the capsule's height: nothing moves.
    IK::PlaneGround flat;
    IK::FootGrounding flatFeet;
    flatFeet.Setup(s);
    pose = s.Bind;
    LocalToModel(s, pose, g);
    flatFeet.Solve(s, pose, g, glm::mat4(1.0f), &flat, in, 1.0f / 60.0f);
    CHECK(Near(Position(g[(size_t)feet.Legs[0].Foot]), Position(bindG[(size_t)feet.Legs[0].Foot]), 1e-3f));
    CHECK(Near(flatFeet.PelvisOffset(), 0.0f));
    // Foot lock: in contact, the foot stays where it planted while the body moves 5 cm on; out of contact it eases back.
    IK::FootGrounding lockFeet;
    lockFeet.Setup(s);
    in.Contact[0] = true;
    glm::vec3 planted(0.0f);
    for (int f = 0; f < 10; ++f) {
        pose = s.Bind;
        LocalToModel(s, pose, g);
        const glm::mat4 place = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, 0.005f * (float)f));
        lockFeet.Solve(s, pose, g, place, &flat, in, 1.0f / 60.0f);
        const glm::vec3 w = glm::vec3(place * glm::vec4(Position(g[(size_t)feet.Legs[0].Foot]), 1.0f));
        if (f == 0) planted = w;
        else CHECK(Near(w, planted, 2e-3f));
    }
    CHECK(lockFeet.Locked(0) && !lockFeet.Locked(1));
    in.Contact[0] = false;
    float lag = 1.0f;
    for (int f = 10; f < 40; ++f) {
        pose = s.Bind;
        LocalToModel(s, pose, g);
        const glm::mat4 place = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, 0.05f));
        lockFeet.Solve(s, pose, g, place, &flat, in, 1.0f / 60.0f);
        const glm::vec3 w = glm::vec3(place * glm::vec4(Position(g[(size_t)feet.Legs[0].Foot]), 1.0f));
        lag = glm::length(w - glm::vec3(place * glm::vec4(Position(bindG[(size_t)feet.Legs[0].Foot]), 1.0f)));
    }
    CHECK(!lockFeet.Locked(0) && lag < 2e-3f);
    // A lock the body runs off (past MaxLockDistance, still in contact) lets go and eases after the animation - no
    // jump on any frame - and doesn't plant again until it has caught up.
    {
        IK::FootGrounding drag;
        drag.Setup(s);
        IK::FootGroundingInput din;
        din.Contact[0] = true;
        glm::vec3 last(0.0f);
        float worst = 0.0f;
        bool relockedEarly = false;
        int letGo = -1;
        for (int f = 0; f < 60; ++f) {
            pose = s.Bind;
            LocalToModel(s, pose, g);
            const glm::mat4 place = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, 0.04f * (float)f)); // 2.4 m/s
            drag.Solve(s, pose, g, place, &flat, din, 1.0f / 60.0f);
            const glm::vec3 w = glm::vec3(place * glm::vec4(Position(g[(size_t)feet.Legs[0].Foot]), 1.0f));
            if (f > 0) worst = std::max(worst, glm::length(w - last));
            last = w;
            if (letGo < 0 && f > 0 && !drag.Locked(0)) letGo = f;
            if (letGo >= 0 && f > letGo && f < letGo + 12 && drag.Locked(0)) relockedEarly = true; // 0.2 s at 60 Hz
        }
        CHECK(letGo > 0);
        CHECK(!relockedEarly);
        // Catching up ~0.36 m behind a body moving 4 cm a frame, over 0.2 s (smoothstep: at most 1.5x the mean rate).
        CHECK(worst < 0.04f + 1.5f * 0.36f / 12.0f + 1e-3f);
    }
    // A planted foot rolling onto its toes (the heel lifting): once the ball is the lower, the lock
    // holds the ball where it is and the ankle travels over it, instead of the ball sliding under a held ankle.
    {
        IK::FootGrounding roll;
        roll.Setup(s);
        IK::FootGroundingInput rin;
        rin.Contact[0] = true;
        const int ballBone = s.Find("ball_l");
        glm::vec3 ballAt(0.0f), ankleAt(0.0f);
        float ballDrift = 0.0f, ankleTravel = 0.0f;
        for (int f = 0; f < 30; ++f) {
            pose = s.Bind;
            pose[(size_t)feet.Legs[0].Foot].R = Rot(-8.0f + 40.0f * (float)f / 29.0f, glm::vec3(1, 0, 0)); // toes down to 40 deg
            LocalToModel(s, pose, g);
            const glm::mat4 place(1.0f); // standing (the test legs are near straight: no reach to spare)
            roll.Solve(s, pose, g, place, &flat, rin, 1.0f / 60.0f);
            const glm::vec3 b = glm::vec3(place * glm::vec4(Position(g[(size_t)ballBone]), 1.0f));
            const glm::vec3 a = glm::vec3(place * glm::vec4(Position(g[(size_t)feet.Legs[0].Foot]), 1.0f));
            if (f == 15) { // 20 deg: well past the switch
                ballAt = b;
                ankleAt = a;
            } else if (f > 15) {
                ballDrift = std::max(ballDrift, glm::length(glm::vec2(b.x - ballAt.x, b.z - ballAt.z)));
                ankleTravel = glm::length(glm::vec2(a.x - ankleAt.x, a.z - ankleAt.z));
            }
        }
        CHECK(roll.Locked(0));
        CHECK(ballDrift < 2e-3f);
        CHECK(ankleTravel > 0.01f); // the ankle rose and moved over the held ball
    }
    // Stride warp: a 1.2x stride moves each foot's offset from the pelvis along the velocity by 1.2 (the left leg
    // stepping forward, knee bent, so the longer stride is still in reach).
    IK::FootGrounding warpFeet;
    warpFeet.Setup(s);
    Pose stride = s.Bind;
    stride[(size_t)feet.Legs[0].Thigh].R = Rot(-40.0f, glm::vec3(1, 0, 0));
    stride[(size_t)feet.Legs[0].Calf].R = Rot(50.0f, glm::vec3(1, 0, 0));
    pose = stride;
    LocalToModel(s, pose, g);
    const float before = Position(g[(size_t)feet.Legs[0].Foot]).z;
    const float pelvisZ = Position(g[(size_t)feet.Pelvis]).z;
    CHECK(before > 0.1f);
    IK::FootGroundingInput w;
    w.StrideScale = 1.2f;
    w.VelocityDirWorld = glm::vec3(0, 0, 1);
    warpFeet.Solve(s, pose, g, glm::mat4(1.0f), nullptr, w, 1.0f / 60.0f);
    CHECK(Near(Position(g[(size_t)feet.Legs[0].Foot]).z - pelvisZ, (before - pelvisZ) * 1.2f, 2e-3f));
}

// ---- helper bones ---------------------------------------------------------------------------------------------------

void TestHelperRules() {
    Skeleton s;
    const int root = s.AddBone("root", -1, At(glm::vec3(0.0f)));
    const int upper = s.AddBone("upperarm", root, At(glm::vec3(0.0f)));
    const int lower = s.AddBone("lowerarm", upper, At(glm::vec3(0.3f, 0, 0)));
    const int hand = s.AddBone("hand", lower, At(glm::vec3(0.25f, 0, 0)));
    const int ltw = s.AddBone("lowerarm_twist_01", lower, At(glm::vec3(0.125f, 0, 0)));
    const int utw = s.AddBone("upperarm_twist_01", upper, At(glm::vec3(0.1f, 0, 0)));
    const int corr = s.AddBone("lowerarm_correctiveRoot", upper, At(glm::vec3(0.3f, 0, 0)));
    const int bck = s.AddBone("lowerarm_bck", corr, At(glm::vec3(0, -0.03f, 0)));
    const char* rules = R"({
      // twist: half the hand's roll on the forearm bone; the upper arm's twist bone undoes its share of the arm's roll
      "twist": [ { "bone": "lowerarm_twist_01", "segment": "lowerarm", "end": "hand", "mode": "carry", "fraction": 0.5 },
                 { "bone": "upperarm_twist_01", "segment": "upperarm", "end": "lowerarm", "mode": "undo" },
                 { "bone": "missing_bone", "segment": "upperarm", "end": "lowerarm" } ],
      "correctives": [
        { "bone": "lowerarm_correctiveRoot", "driver": "lowerarm", "follow": 0.5 },
        { "bone": "lowerarm_bck", "driver": "lowerarm", "measure": { "type": "twist", "axis": [0, 0, 1] },
          "curve": [[0, 0], [120, 1]], "translate": [0, -0.01, 0], "rotate": { "axis": [1, 0, 0], "degrees": 20 } } ] })";
    HelperBoneSolver h;
    std::string err;
    CHECK(h.FromJson(rules, &err));
    std::vector<std::string> problems;
    CHECK(h.Bind(s, &problems) == 4);
    CHECK(problems.size() == 1);
    CHECK(h.Covered().size() == 4);
    Pose pose = s.Bind;
    pose[(size_t)hand].R = Rot(60.0f, glm::vec3(1, 0, 0));    // the hand rolled 60 about the forearm
    pose[(size_t)upper].R = Rot(45.0f, glm::vec3(1, 0, 0));   // the upper arm rolled 45
    pose[(size_t)lower].R = Rot(120.0f, glm::vec3(0, 0, 1));  // the elbow bent 120
    pose[(size_t)ltw].R = Rot(99.0f, glm::vec3(0, 1, 0));     // junk a clip left on a helper: reset first
    h.Apply(s, pose);
    CHECK(SameRot(pose[(size_t)ltw].R, Rot(30.0f, glm::vec3(1, 0, 0))));
    // Undo: the twist bone sits 1/3 along the upper arm, so it undoes 2/3 of the 45 degree roll.
    CHECK(SameRot(pose[(size_t)utw].R, Rot(-30.0f, glm::vec3(1, 0, 0))));
    // The corrective root (the lower arm's sibling) takes half the elbow bend.
    CHECK(SameRot(pose[(size_t)corr].R, Rot(60.0f, glm::vec3(0, 0, 1))));
    // The curve at 120 degrees is 1: the full push and turn.
    CHECK(Near(pose[(size_t)bck].T, glm::vec3(0, -0.04f, 0)));
    CHECK(SameRot(pose[(size_t)bck].R, Rot(20.0f, glm::vec3(1, 0, 0))));
    // Half the bend: half the curve.
    pose[(size_t)lower].R = Rot(60.0f, glm::vec3(0, 0, 1));
    h.Apply(s, pose);
    CHECK(Near(pose[(size_t)bck].T, glm::vec3(0, -0.035f, 0)));
    CHECK(SameRot(pose[(size_t)corr].R, Rot(30.0f, glm::vec3(0, 0, 1))));
    // At bind every helper is at bind.
    pose = s.Bind;
    h.Apply(s, pose);
    bool bind = true;
    for (int b : h.Covered()) bind = bind && SameRot(pose[(size_t)b].R, s.Bind[(size_t)b].R) && Near(pose[(size_t)b].T, s.Bind[(size_t)b].T);
    CHECK(bind);
    CHECK(Near(HelperBoneSolver::CurveAt({{0, 0}, {90, 1}}, 45.0f), 0.5f) && Near(HelperBoneSolver::CurveAt({{0, 0}, {90, 1}}, 200.0f), 1.0f));
    CHECK(!h.FromJson("{ nope", &err));
}

void TestQuantumHelperRules() {
    const std::string fbx = ProjectPaths::Resolve("assets/Characters/Quantum/Models/European/Quantum_Body_Full.fbx");
    const std::string rules = ProjectPaths::Resolve("assets/Characters/Quantum/Rig/Quantum_Body.helpers.json");
    HelperBoneSolver h;
    std::string err;
    // The rules file is in the repo but not in the packaged engine, which ships no character assets.
    if (!std::filesystem::exists(std::filesystem::u8path(rules))) {
        UnitTestSupport::Skip("the Quantum helper rules are not in this project (packaged build)");
        return;
    }
    CHECK(h.LoadFile(rules, &err));
    if (!std::filesystem::exists(std::filesystem::u8path(fbx))) {
        UnitTestSupport::Skip("the Quantum character is not in this checkout");
        return;
    }
    const auto model = Model::ImportDeferred(fbx, ModelImportSettings{});
    CHECK(model && model->IsSkinned());
    if (!model) return;
    const Skeleton s = model->MakeSkeleton();
    std::vector<std::string> problems;
    const int kept = h.Bind(s, &problems);
    for (const std::string& p : problems) std::printf("[UnitTest]   %s\n", p.c_str());
    CHECK(problems.empty());
    CHECK(kept == (int)(h.Twist.size() + h.Correctives.size()) && kept > 20);
    // At bind the rules leave the body at bind; with the elbows bent they move only helper bones.
    Pose pose = s.Bind;
    h.Apply(s, pose);
    bool bind = true;
    for (size_t i = 0; i < pose.size(); ++i) bind = bind && SameRot(pose[i].R, s.Bind[i].R, 1e-4f) && Near(pose[i].T, s.Bind[i].T, 1e-4f);
    CHECK(bind);
    std::printf("[UnitTest]   Quantum: %d helper rules on %d bones\n", kept, (int)h.Covered().size());
}

// ---- the whole pipeline: benchmark --------------------------------------------------------------------------------

// A UE5-mannequin-like core skeleton (~73 bones) plus 40 helper bones (twist, corrective roots and their children).
Skeleton Humanoid() {
    Skeleton s;
    const int root = s.AddBone("root", -1, At(glm::vec3(0.0f)));
    const int pelvis = s.AddBone("pelvis", root, At(glm::vec3(0, 0.95f, 0)));
    int spine = pelvis;
    for (int i = 1; i <= 5; ++i) spine = s.AddBone("spine_0" + std::to_string(i), spine, At(glm::vec3(0, 0.1f, 0)));
    const int neck1 = s.AddBone("neck_01", spine, At(glm::vec3(0, 0.08f, 0)));
    const int neck2 = s.AddBone("neck_02", neck1, At(glm::vec3(0, 0.05f, 0)));
    s.AddBone("head", neck2, At(glm::vec3(0, 0.08f, 0)));
    for (int side = 0; side < 2; ++side) {
        const std::string x = side == 0 ? "_l" : "_r";
        const float sx = side == 0 ? 1.0f : -1.0f;
        const int clav = s.AddBone("clavicle" + x, spine, At(glm::vec3(0.03f * sx, 0.02f, 0)));
        const int ua = s.AddBone("upperarm" + x, clav, At(glm::vec3(0.15f * sx, 0, 0), Rot(-60.0f * sx, glm::vec3(0, 0, 1))));
        const int la = s.AddBone("lowerarm" + x, ua, At(glm::vec3(0.28f * sx, 0, 0), Rot(-20.0f, glm::vec3(0, 1, 0))));
        const int hand = s.AddBone("hand" + x, la, At(glm::vec3(0.26f * sx, 0, 0)));
        for (const char* f : {"index", "middle", "ring", "pinky"}) {
            int b = s.AddBone(std::string(f) + "_metacarpal" + x, hand, At(glm::vec3(0.03f * sx, 0, 0.01f)));
            for (int k = 1; k <= 3; ++k) b = s.AddBone(std::string(f) + "_0" + std::to_string(k) + x, b, At(glm::vec3(0.03f * sx, 0, 0)));
        }
        int th = hand;
        for (int k = 1; k <= 3; ++k) th = s.AddBone("thumb_0" + std::to_string(k) + x, th, At(glm::vec3(0.02f * sx, 0, 0.02f)));
        const int thigh = s.AddBone("thigh" + x, pelvis, At(glm::vec3(0.1f * sx, 0, 0), Rot(-6.0f, glm::vec3(1, 0, 0))));
        const int calf = s.AddBone("calf" + x, thigh, At(glm::vec3(0, -0.44f, 0), Rot(12.0f, glm::vec3(1, 0, 0))));
        const int foot = s.AddBone("foot" + x, calf, At(glm::vec3(0, -0.43f, 0), Rot(-6.0f, glm::vec3(1, 0, 0))));
        s.AddBone("ball" + x, foot, At(glm::vec3(0, -0.06f, 0.13f)));
        // Helpers (20 a side).
        for (int k = 1; k <= 2; ++k) {
            s.AddBone("upperarm_twist_0" + std::to_string(k) + x, ua, At(glm::vec3(0.09f * sx * (float)k, 0, 0)));
            s.AddBone("lowerarm_twist_0" + std::to_string(k) + x, la, At(glm::vec3(0.08f * sx * (float)k, 0, 0)));
            s.AddBone("thigh_twist_0" + std::to_string(k) + x, thigh, At(glm::vec3(0, -0.14f * (float)k, 0)));
            s.AddBone("calf_twist_0" + std::to_string(k) + x, calf, At(glm::vec3(0, -0.14f * (float)k, 0)));
        }
        const int uc = s.AddBone("upperarm_correctiveRoot" + x, clav, At(glm::vec3(0.15f * sx, 0, 0)));
        const int lc = s.AddBone("lowerarm_correctiveRoot" + x, ua, At(glm::vec3(0.28f * sx, 0, 0)));
        const int tc = s.AddBone("thigh_correctiveRoot" + x, pelvis, At(glm::vec3(0.1f * sx, 0, 0)));
        const int cc = s.AddBone("calf_correctiveRoot" + x, thigh, At(glm::vec3(0, -0.44f, 0)));
        for (const char* d : {"bck", "fwd", "in", "out"}) s.AddBone(std::string("lowerarm_") + d + x, lc, At(glm::vec3(0, 0.02f, 0)));
        s.AddBone("upperarm_bck" + x, uc, At(glm::vec3(0, 0.03f, 0)));
        s.AddBone("upperarm_fwd" + x, uc, At(glm::vec3(0, -0.03f, 0)));
        s.AddBone("calf_knee" + x, cc, At(glm::vec3(0, 0, 0.05f)));
        s.AddBone("calf_kneeBack" + x, cc, At(glm::vec3(0, 0, -0.05f)));
        (void)tc;
    }
    for (const char* n : {"ik_foot_root", "ik_hand_root", "interaction", "center_of_mass"}) s.AddBone(n, root, At(glm::vec3(0.0f)));
    const int ikh = s.Find("ik_hand_root");
    s.AddBone("ik_hand_gun", ikh, At(glm::vec3(0.2f, 1.2f, 0.3f)));
    s.AddBone("ik_hand_l", s.Find("ik_hand_gun"), At(glm::vec3(0.0f)));
    s.AddBone("ik_hand_r", s.Find("ik_hand_gun"), At(glm::vec3(0.0f)));
    s.AddBone("ik_foot_l", s.Find("ik_foot_root"), At(glm::vec3(0.1f, 0, 0)));
    s.AddBone("ik_foot_r", s.Find("ik_foot_root"), At(glm::vec3(-0.1f, 0, 0)));
    return s;
}

// A looping clip with `keys` keys over `length`, every core bone moving (sinusoids of different phases).
std::unique_ptr<KeyedPoseClip> BusyClip(const Skeleton& s, float length, int keys, float amp, float phase) {
    auto c = std::make_unique<KeyedPoseClip>();
    c->M.Length = length;
    c->M.Loop = true;
    for (int k = 0; k < keys; ++k) {
        const float t = length * (float)k / (float)keys;
        Pose p = s.Bind;
        for (size_t i = 1; i < p.size(); ++i) {
            const float a = amp * std::sin(6.2831853f * (float)k / (float)keys + phase + 0.37f * (float)i);
            p[i].R = glm::normalize(p[i].R * Rot(a, glm::vec3(std::sin((float)i), 1.0f, std::cos((float)i))));
        }
        c->Times.push_back(t);
        c->Keys.push_back(std::move(p));
    }
    return c;
}

const char* kBenchGraph = R"({
  "masks": { "upper": [ { "bone": "spine_02" } ], "spine": [ { "bone": "spine_01", "weight": 0.3, "descendants": false },
             { "bone": "spine_02", "weight": 0.6, "descendants": false }, { "bone": "spine_03" } ] },
  "blendSpaces": {
    "move": { "x": "direction", "y": "speed", "samples": [
      { "clip": "idle", "y": 0, "anyX": true },
      { "clip": "walk_f", "x": 0, "y": 1.5 }, { "clip": "walk_r", "x": 90, "y": 1.5 }, { "clip": "walk_b", "x": 180, "y": 1.5 }, { "clip": "walk_l", "x": -90, "y": 1.5 },
      { "clip": "jog_f", "x": 0, "y": 3.5 }, { "clip": "jog_r", "x": 90, "y": 3.5 }, { "clip": "jog_b", "x": 180, "y": 3.5 }, { "clip": "jog_l", "x": -90, "y": 3.5 } ] },
    "aim": { "x": "aimYaw", "y": "aimPitch", "xPeriod": 0, "samples": [
      { "clip": "aim_lu", "x": -60, "y": 45 }, { "clip": "aim_cu", "x": 0, "y": 45 }, { "clip": "aim_ru", "x": 60, "y": 45 },
      { "clip": "aim_lc", "x": -60, "y": 0 }, { "clip": "aim_cc", "x": 0, "y": 0 }, { "clip": "aim_rc", "x": 60, "y": 0 },
      { "clip": "aim_ld", "x": -60, "y": -45 }, { "clip": "aim_cd", "x": 0, "y": -45 }, { "clip": "aim_rd", "x": 60, "y": -45 } ] } },
  "layers": [
    { "name": "loco", "states": [ { "name": "Move", "blendSpace": "move", "speedMatch": true } ] },
    { "name": "upper", "mask": "upper", "entry": "Reload",
      "states": [ { "name": "None", "empty": true }, { "name": "Reload", "clip": "reload", "loop": true } ] },
    { "name": "aim", "blend": "meshAdditive", "mask": "spine",
      "states": [ { "name": "Aim", "blendSpace": "aim", "additiveRef": "aim_cc" } ] },
    { "name": "hit", "blend": "additive", "mask": "upper",
      "states": [ { "name": "Hit", "clip": "hit", "loop": true } ] }
  ] })";

const char* kBenchHelpers = R"({ "twist": [
  { "bone": "upperarm_twist_01_l", "segment": "upperarm_l", "end": "lowerarm_l", "mode": "undo" },
  { "bone": "upperarm_twist_02_l", "segment": "upperarm_l", "end": "lowerarm_l", "mode": "undo" },
  { "bone": "lowerarm_twist_01_l", "segment": "lowerarm_l", "end": "hand_l" },
  { "bone": "lowerarm_twist_02_l", "segment": "lowerarm_l", "end": "hand_l" },
  { "bone": "thigh_twist_01_l", "segment": "thigh_l", "end": "calf_l", "mode": "undo" },
  { "bone": "thigh_twist_02_l", "segment": "thigh_l", "end": "calf_l", "mode": "undo" },
  { "bone": "calf_twist_01_l", "segment": "calf_l", "end": "foot_l" },
  { "bone": "calf_twist_02_l", "segment": "calf_l", "end": "foot_l" },
  { "bone": "upperarm_twist_01_r", "segment": "upperarm_r", "end": "lowerarm_r", "mode": "undo" },
  { "bone": "upperarm_twist_02_r", "segment": "upperarm_r", "end": "lowerarm_r", "mode": "undo" },
  { "bone": "lowerarm_twist_01_r", "segment": "lowerarm_r", "end": "hand_r" },
  { "bone": "lowerarm_twist_02_r", "segment": "lowerarm_r", "end": "hand_r" },
  { "bone": "thigh_twist_01_r", "segment": "thigh_r", "end": "calf_r", "mode": "undo" },
  { "bone": "thigh_twist_02_r", "segment": "thigh_r", "end": "calf_r", "mode": "undo" },
  { "bone": "calf_twist_01_r", "segment": "calf_r", "end": "foot_r" },
  { "bone": "calf_twist_02_r", "segment": "calf_r", "end": "foot_r" } ],
  "correctives": [
  { "bone": "lowerarm_correctiveRoot_l", "driver": "lowerarm_l", "follow": 0.5 },
  { "bone": "lowerarm_correctiveRoot_r", "driver": "lowerarm_r", "follow": 0.5 },
  { "bone": "upperarm_correctiveRoot_l", "driver": "upperarm_l", "follow": 0.5 },
  { "bone": "upperarm_correctiveRoot_r", "driver": "upperarm_r", "follow": 0.5 },
  { "bone": "calf_correctiveRoot_l", "driver": "calf_l", "follow": 0.5 },
  { "bone": "calf_correctiveRoot_r", "driver": "calf_r", "follow": 0.5 },
  { "bone": "thigh_correctiveRoot_l", "driver": "thigh_l", "follow": 0.5 },
  { "bone": "thigh_correctiveRoot_r", "driver": "thigh_r", "follow": 0.5 },
  { "bone": "lowerarm_bck_l", "driver": "lowerarm_l", "measure": { "type": "angle" }, "curve": [[0, 0], [140, 1]], "translate": [0, 0.01, 0] },
  { "bone": "lowerarm_fwd_l", "driver": "lowerarm_l", "measure": { "type": "angle" }, "curve": [[0, 0], [140, 1]], "translate": [0, -0.01, 0] },
  { "bone": "lowerarm_in_l", "driver": "lowerarm_l", "measure": { "type": "angle" }, "curve": [[0, 0], [140, 1]], "translate": [0, 0, 0.01] },
  { "bone": "lowerarm_out_l", "driver": "lowerarm_l", "measure": { "type": "angle" }, "curve": [[0, 0], [140, 1]], "translate": [0, 0, -0.01] },
  { "bone": "lowerarm_bck_r", "driver": "lowerarm_r", "measure": { "type": "angle" }, "curve": [[0, 0], [140, 1]], "translate": [0, 0.01, 0] },
  { "bone": "lowerarm_fwd_r", "driver": "lowerarm_r", "measure": { "type": "angle" }, "curve": [[0, 0], [140, 1]], "translate": [0, -0.01, 0] },
  { "bone": "lowerarm_in_r", "driver": "lowerarm_r", "measure": { "type": "angle" }, "curve": [[0, 0], [140, 1]], "translate": [0, 0, 0.01] },
  { "bone": "lowerarm_out_r", "driver": "lowerarm_r", "measure": { "type": "angle" }, "curve": [[0, 0], [140, 1]], "translate": [0, 0, -0.01] },
  { "bone": "calf_knee_l", "driver": "calf_l", "measure": { "type": "angle" }, "curve": [[0, 0], [120, 1]], "translate": [0, 0, 0.01] },
  { "bone": "calf_kneeBack_l", "driver": "calf_l", "measure": { "type": "angle" }, "curve": [[0, 0], [120, 1]], "translate": [0, 0, -0.01] },
  { "bone": "calf_knee_r", "driver": "calf_r", "measure": { "type": "angle" }, "curve": [[0, 0], [120, 1]], "translate": [0, 0, 0.01] },
  { "bone": "calf_kneeBack_r", "driver": "calf_r", "measure": { "type": "angle" }, "curve": [[0, 0], [120, 1]], "translate": [0, 0, -0.01] },
  { "bone": "upperarm_bck_l", "driver": "upperarm_l", "measure": { "type": "angle" }, "curve": [[0, 0], [90, 1]], "translate": [0, 0.01, 0] },
  { "bone": "upperarm_fwd_l", "driver": "upperarm_l", "measure": { "type": "angle" }, "curve": [[0, 0], [90, 1]], "translate": [0, -0.01, 0] },
  { "bone": "upperarm_bck_r", "driver": "upperarm_r", "measure": { "type": "angle" }, "curve": [[0, 0], [90, 1]], "translate": [0, 0.01, 0] },
  { "bone": "upperarm_fwd_r", "driver": "upperarm_r", "measure": { "type": "angle" }, "curve": [[0, 0], [90, 1]], "translate": [0, -0.01, 0] } ] })";

#if TARTARUS_ANIM_ALLOC_HOOK
long g_AllocCount = 0;
std::thread::id g_AllocThread;
bool g_AllocCounting = false;
int __cdecl CountAllocs(int type, void*, size_t, int, long, const unsigned char*, int) {
    if (g_AllocCounting && (type == _HOOK_ALLOC || type == _HOOK_REALLOC) && std::this_thread::get_id() == g_AllocThread) ++g_AllocCount;
    return 1;
}
#endif

void TestPipelineBenchmark() {
    const Skeleton s = Humanoid();
    MapClipProvider clips;
    float phase = 0.0f;
    for (const char* n : {"idle", "walk_f", "walk_r", "walk_b", "walk_l", "jog_f", "jog_r", "jog_b", "jog_l"}) {
        auto c = BusyClip(s, std::string(n).rfind("jog", 0) == 0 ? 0.7f : 1.1f, 30, 12.0f, phase += 0.7f);
        c->M.Speed = std::string(n) == "idle" ? 0.0f : (std::string(n).rfind("jog", 0) == 0 ? 3.5f : 1.5f);
        c->M.SyncMarkers = {{0.05f, 0}, {0.5f * c->M.Length, 1}};
        c->M.Contacts[0] = {{0.05f, 0.4f * c->M.Length}};
        c->M.Contacts[1] = {{0.5f * c->M.Length, 0.9f * c->M.Length}};
        c->M.Events = {{0.05f, "footstep_l"}, {0.5f * c->M.Length, "footstep_r"}};
        c->M.Finalize();
        clips.Add(n, std::move(c));
    }
    for (const char* n : {"aim_lu", "aim_cu", "aim_ru", "aim_lc", "aim_cc", "aim_rc", "aim_ld", "aim_cd", "aim_rd"})
        clips.Add(n, BusyClip(s, 1.0f, 2, 15.0f, phase += 0.9f));
    clips.Add("reload", BusyClip(s, 2.0f, 40, 20.0f, 1.0f));
    clips.Add("hit", BusyClip(s, 0.5f, 10, 8.0f, 2.0f));
    AnimGraphDef def;
    std::string err;
    CHECK(def.FromJson(kBenchGraph, &err));
    if (!err.empty()) std::printf("[UnitTest]   %s\n", err.c_str());
    HelperBoneSolver helpers;
    CHECK(helpers.FromJson(kBenchHelpers, &err));
    std::vector<std::string> problems;
    CHECK(helpers.Bind(s, &problems) == 40);
    for (const std::string& p : problems) std::printf("[UnitTest]   %s\n", p.c_str());
    constexpr int kChars = 20;
    using CharSet = std::vector<std::unique_ptr<AnimCharacter>>;
    auto makeSet = [&] {
        CharSet set;
        for (int i = 0; i < kChars; ++i) {
            set.push_back(std::make_unique<AnimCharacter>());
            std::vector<std::string> missing;
            CHECK(set.back()->Init(s, def, clips, &helpers, &missing));
            CHECK(missing.empty());
        }
        return set;
    };
    CharSet chars = makeSet();
    IK::PlaneGround ground;
    ground.Normal = glm::vec3(0.1f, 1.0f, 0.05f);
    const glm::mat4 grip = glm::translate(glm::mat4(1.0f), glm::vec3(0.1f, 1.25f, 0.35f));
    std::vector<AnimFrameInput> inputs((size_t)kChars);
    std::vector<CharacterUpdate> updates((size_t)kChars);
    auto fillInputs = [&](int f) {
        for (int i = 0; i < kChars; ++i) {
            AnimFrameInput& in = inputs[(size_t)i];
            in.Dt = 1.0f / 60.0f;
            const float t = (float)f / 60.0f + (float)i * 0.3f;
            in.Params.Speed = 2.0f + 1.5f * std::sin(t * 0.5f);
            in.Params.Direction = 60.0f * std::sin(t * 0.3f);
            in.Params.AimYaw = 40.0f * std::sin(t);
            in.Params.AimPitch = 20.0f * std::cos(t);
            in.ModelToWorld = glm::translate(glm::mat4(1.0f), glm::vec3((float)i * 2.0f, 0.1f * (float)i, t));
            in.VelocityWorld = glm::vec3(0.0f, 0.0f, in.Params.Speed);
            in.Ground = &ground;
            in.LeftHandIK = true;
            in.LeftHandTarget = grip;
        }
    };
    auto frame = [&](int f) {
        fillInputs(f);
        for (int i = 0; i < kChars; ++i) chars[(size_t)i]->Update(inputs[(size_t)i]);
    };
    for (int f = 0; f < 120; ++f) frame(f); // warm-up: every buffer at its size, every blend seen
#if TARTARUS_ANIM_ALLOC_HOOK
    g_AllocThread = std::this_thread::get_id();
    g_AllocCount = 0;
    _CRT_ALLOC_HOOK old = _CrtSetAllocHook(CountAllocs);
    g_AllocCounting = true;
#endif
    constexpr int kFrames = 600;
    const auto t0 = std::chrono::steady_clock::now();
    for (int f = 120; f < 120 + kFrames; ++f) frame(f);
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() / kFrames;
#if TARTARUS_ANIM_ALLOC_HOOK
    g_AllocCounting = false;
    _CrtSetAllocHook(old);
    std::printf("[UnitTest]   allocations in %d frames x %d characters: %ld\n", kFrames, kChars, g_AllocCount);
    CHECK(g_AllocCount == 0);
#endif
    {   // the character's one FK of the final pose (and of the graph's) is what FK of those poses gives
        std::vector<glm::mat4> fk;
        LocalToModel(s, chars[0]->Output(), fk);
        CHECK(fk == chars[0]->OutputGlobals());
        LocalToModel(s, chars[0]->GraphPose(), fk);
        CHECK(fk == chars[0]->GraphGlobals());
    }
    const Pose& out = chars[0]->Output();
    bool finite = true;
    for (const LocalTRS& l : out) finite = finite && std::isfinite(l.R.w) && std::isfinite(l.T.x) && std::isfinite(l.T.y);
    CHECK(finite);
    CHECK(chars[0]->Graph.LayerWeight(1) > 0.99f && chars[0]->Graph.LayerWeight(2) > 0.99f);
    std::printf("[UnitTest]   anim pipeline: %d characters (%d bones: %zu helpers), %.3f ms per 60 Hz frame (%.1f us each)\n",
                kChars, s.Count(), helpers.Covered().size(), ms, ms * 1000.0 / kChars);
    // The same characters as parallel jobs (UpdateCharacters): the same inputs from frame 0 on, so every one must end
    // exactly where its serial twin did; then serial and parallel timed interleaved in rounds (same inputs, in lockstep).
    {
        CharSet par = makeSet();
        auto parallelFrame = [&](int f) {
            fillInputs(f);
            for (int i = 0; i < kChars; ++i) updates[(size_t)i] = {par[(size_t)i].get(), &inputs[(size_t)i]};
            UpdateCharacters(updates.data(), updates.size());
        };
        for (int f = 0; f < 120 + kFrames; ++f) parallelFrame(f);
        bool same = true;
        for (int i = 0; i < kChars; ++i)
            same = same && par[(size_t)i]->OutputGlobals() == chars[(size_t)i]->OutputGlobals() &&
                   par[(size_t)i]->GraphGlobals() == chars[(size_t)i]->GraphGlobals();
        CHECK(same);
        double serialMs = 0.0, parallelMs = 0.0;
        constexpr int kRounds = 8, kRoundFrames = 60;
        int f = 120 + kFrames;
        for (int round = 0; round < kRounds; ++round) {
            auto t1 = std::chrono::steady_clock::now();
            for (int k = 0; k < kRoundFrames; ++k) frame(f + k);
            serialMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t1).count();
            auto t2 = std::chrono::steady_clock::now();
            for (int k = 0; k < kRoundFrames; ++k) parallelFrame(f + k);
            parallelMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t2).count();
            f += kRoundFrames;
        }
        for (int i = 0; i < kChars; ++i) same = same && par[(size_t)i]->Output().size() == chars[(size_t)i]->Output().size() &&
                                              par[(size_t)i]->OutputGlobals() == chars[(size_t)i]->OutputGlobals();
        CHECK(same);
        std::printf("[UnitTest]   anim pipeline, %d characters, interleaved: serial %.3f ms, parallel jobs %.3f ms per frame (%u threads)\n",
                    kChars, serialMs / (kRounds * kRoundFrames), parallelMs / (kRounds * kRoundFrames), Jobs::ThreadCount());
    }
#if defined(NDEBUG)
    CHECK(ms < 2.0); // the bar is well under 1 ms on the dev machine; 2 leaves room for a loaded CI runner
#endif
}

// The third-person grip: a fore-end out of the arm's reach brings the support shoulder forward (capped), and the fingers
// take the grip's rotations in the hand's frame.
void TestShoulderReachAndFingers() {
    const Skeleton s = Humanoid();
    MapClipProvider clips;
    float phase = 0.0f;
    for (const char* n : {"idle", "walk_f", "walk_r", "walk_b", "walk_l", "jog_f", "jog_r", "jog_b", "jog_l", "aim_lu", "aim_cu",
                          "aim_ru", "aim_lc", "aim_cc", "aim_rc", "aim_ld", "aim_cd", "aim_rd", "reload", "hit"})
        clips.Add(n, BusyClip(s, 1.0f, 2, 0.0f, phase += 0.5f));
    AnimGraphDef def;
    std::string err;
    CHECK(def.FromJson(kBenchGraph, &err));
    const int handL = s.Find("hand_l"), upperL = s.Find("upperarm_l"), clavL = s.Find("clavicle_l");
    std::vector<int> fingers;
    std::vector<glm::quat> inHand;
    for (int n = 0; n < s.Count(); ++n) {
        int up = s.Parents[(size_t)n];
        while (up > handL) up = s.Parents[(size_t)up];
        if (up != handL || n == handL) continue;
        fingers.push_back(n);
        inHand.push_back(glm::angleAxis(glm::radians(10.0f + 5.0f * (float)fingers.size()), glm::normalize(glm::vec3(0.2f, 0.3f, 1.0f))));
    }
    CHECK(fingers.size() == 19);
    // Each character's first frame: where the hand starts and where the shoulder is, then a target 0.15 m past straight.
    auto run = [&](float reachDegrees, bool withFingers, std::vector<glm::mat4>& g) {
        AnimCharacter c;
        CHECK(c.Init(s, def, clips, nullptr));
        AnimFrameInput in;
        in.Dt = 1.0f / 60.0f;
        c.Update(in);
        const glm::vec3 shoulder = Position(c.Globals()[(size_t)upperL]);
        const glm::vec3 target = shoulder + glm::vec3(0.0f, 0.0f, 0.54f + 0.15f);
        in.LeftHandIK = true;
        in.LeftHandWeight = 1.0f;
        in.LeftHandTarget = glm::translate(glm::mat4(1.0f), target);
        in.LeftHandReachDegrees = reachDegrees;
        if (withFingers) in.HandFingers[0] = {handL, &fingers, &inHand, 1.0f};
        c.Update(in);
        LocalToModel(s, c.Output(), g);
        return glm::length(Position(g[(size_t)handL]) - target);
    };
    std::vector<glm::mat4> plain, reached, fingered;
    const float missPlain = run(0.0f, false, plain), missReach = run(25.0f, false, reached);
    run(0.0f, true, fingered);
    std::printf("[UnitTest]   fore-end 0.15 m out of reach: hand short by %.3f m, %.3f m with the shoulder's reach\n", missPlain, missReach);
    CHECK(missPlain > 0.1f);
    CHECK(missReach < missPlain - 0.02f);
    // The clavicle turned, by no more than the cap.
    const glm::quat a = Rotation(plain[(size_t)clavL]), b = Rotation(reached[(size_t)clavL]);
    const float turned = glm::degrees(2.0f * std::acos(std::min(1.0f, std::abs(glm::dot(a, b)))));
    CHECK(turned > 1.0f && turned <= 25.5f);
    // The fingers: each at its grip rotation in the hand's frame; the fingerless run left them as the clip had them.
    float worst = 0.0f;
    const glm::quat hand = Rotation(fingered[(size_t)handL]);
    for (size_t k = 0; k < fingers.size(); ++k) {
        const glm::quat q = glm::inverse(hand) * Rotation(fingered[(size_t)fingers[k]]);
        worst = std::max(worst, glm::degrees(2.0f * std::acos(std::min(1.0f, std::abs(glm::dot(glm::normalize(q), inHand[k]))))));
    }
    CHECK(worst < 0.5f);
}

// The cheek weld: the upper chest, neck and head bring the eye onto a gun's sight line, within their caps, by weight,
// the face along the sights; nothing below the upper chest moves.
// An onHand clip's gun: the gun bone taken onto another bone x an offset, by weight x a layer's weight, then raised.
void TestFollowGun() {
    const Skeleton s = Humanoid();
    MapClipProvider clips;
    float phase = 0.0f;
    for (const char* n : {"idle", "walk_f", "walk_r", "walk_b", "walk_l", "jog_f", "jog_r", "jog_b", "jog_l", "aim_lu", "aim_cu",
                          "aim_ru", "aim_lc", "aim_cc", "aim_rc", "aim_ld", "aim_cd", "aim_rd", "reload", "hit"})
        clips.Add(n, BusyClip(s, 1.0f, 2, 0.0f, phase += 0.5f));
    AnimGraphDef def;
    std::string err;
    CHECK(def.FromJson(kBenchGraph, &err));
    const int gun = s.Find("ik_hand_gun"), hand = s.Find("hand_r");
    CHECK(gun >= 0 && hand >= 0);
    const glm::mat4 offset = glm::translate(glm::mat4(1.0f), glm::vec3(0.1f, -0.05f, 0.2f)) *
                             glm::mat4_cast(glm::angleAxis(glm::radians(40.0f), glm::normalize(glm::vec3(1, 2, 0))));
    auto run = [&](float weight, int layer, glm::vec3 raise, glm::mat4& before) {
        AnimCharacter c;
        CHECK(c.Init(s, def, clips, nullptr));
        AnimFrameInput in;
        in.Dt = 1.0f / 60.0f;
        in.Helpers = false;
        in.FootIK = false;
        c.Update(in);
        before = c.Globals()[(size_t)gun];
        in.FollowBone = gun;
        in.FollowTarget = hand;
        in.FollowOffset = offset;
        in.FollowWeight = weight;
        in.FollowLayer = layer;
        in.RaiseBone = gun;
        in.RaiseOnBone = raise;
        in.RaiseWeight = glm::length(raise) > 0.0f ? 1.0f : 0.0f;
        in.Dt = 0.0f; // the same pose again: only the follow differs
        c.Update(in);
        return std::make_pair(c.Globals()[(size_t)gun], c.Globals()[(size_t)hand] * offset);
    };
    glm::mat4 before(1.0f);
    auto [full, want] = run(1.0f, -1, glm::vec3(0.0f), before);
    const float mm = 1000.0f * glm::length(Position(full) - Position(want));
    const float deg = glm::degrees(glm::angle(Rotation(full) * glm::inverse(Rotation(want))));
    std::printf("[UnitTest]   follow: %.3f mm, %.3f deg off the hand x offset (was %.1f mm)\n", mm, deg,
                1000.0f * glm::length(Position(before) - Position(want)));
    CHECK(mm < 0.5f && deg < 0.1f);
    CHECK(glm::length(Position(before) - Position(want)) > 0.1f); // it really moved
    auto [half, want2] = run(0.5f, -1, glm::vec3(0.0f), before);
    CHECK(glm::length(Position(half) - 0.5f * (Position(before) + Position(want2))) < 1e-3f);
    auto [off, want3] = run(0.0f, -1, glm::vec3(0.0f), before);
    CHECK(glm::length(Position(off) - Position(before)) < 1e-5f);
    // By the layer's weight: the base layer is always on.
    auto [layered, want4] = run(1.0f, def.FindLayer("loco"), glm::vec3(0.0f), before);
    CHECK(glm::length(Position(layered) - Position(want4)) < 5e-4f);
    // Followed, then raised in its own (followed) frame.
    const glm::vec3 raise(0.0f, 0.1f, 0.0f);
    auto [raised, want5] = run(1.0f, -1, raise, before);
    CHECK(glm::length(Position(raised) - glm::vec3(want5 * glm::vec4(raise, 1.0f))) < 5e-4f);
}

// Aimed, a gun the clip holds canted rolls about its sights' line until their up is under the model's up (by weight).
void TestLevelGun() {
    const Skeleton s = Humanoid();
    MapClipProvider clips;
    float phase = 0.0f;
    for (const char* n : {"idle", "walk_f", "walk_r", "walk_b", "walk_l", "jog_f", "jog_r", "jog_b", "jog_l", "aim_lu", "aim_cu",
                          "aim_ru", "aim_lc", "aim_cc", "aim_rc", "aim_ld", "aim_cd", "aim_rd", "reload", "hit"})
        clips.Add(n, BusyClip(s, 1.0f, 2, 0.0f, phase += 0.5f));
    AnimGraphDef def;
    std::string err;
    CHECK(def.FromJson(kBenchGraph, &err));
    const int gun = s.Find("ik_hand_gun");
    CHECK(gun >= 0);
    // The sights 30 cm out along the gun, looking 10 degrees down and canted 30 degrees.
    const glm::quat look = glm::angleAxis(glm::pi<float>(), glm::vec3(0, 1, 0)) * glm::angleAxis(glm::radians(-10.0f), glm::vec3(1, 0, 0));
    const glm::quat cant = glm::angleAxis(glm::radians(30.0f), glm::vec3(0, 0, -1));
    struct Out {
        float Cant = 0.0f;
        glm::vec3 Sight{0.0f}, Line{0.0f};
    };
    auto run = [&](float weight) {
        AnimCharacter c;
        CHECK(c.Init(s, def, clips, nullptr));
        AnimFrameInput in;
        in.Dt = 1.0f / 60.0f;
        in.Helpers = false;
        in.FootIK = false;
        c.Update(in);
        const glm::mat4 g = c.Globals()[(size_t)gun];
        const glm::mat4 sightWorld = glm::translate(glm::mat4(1.0f), Position(g) + glm::vec3(0.0f, 0.0f, 0.3f)) * glm::mat4_cast(look * cant);
        in.CheekBone = gun;
        in.CheekSightOffset = glm::inverse(g) * sightWorld;
        in.LevelWeight = weight;
        in.Dt = 0.0f; // the same pose again: only the levelling differs
        c.Update(in);
        const glm::mat4 sw = c.Globals()[(size_t)gun] * in.CheekSightOffset;
        const glm::vec3 f = glm::normalize(-glm::vec3(sw[2])), up = glm::normalize(glm::vec3(sw[1]));
        const glm::vec3 ref = glm::normalize(glm::vec3(0, 1, 0) - f * f.y);
        Out o;
        o.Cant = glm::degrees(std::atan2(glm::dot(glm::cross(ref, up), f), glm::dot(ref, up)));
        o.Sight = glm::vec3(sw[3]);
        o.Line = f;
        return std::make_pair(o, std::make_pair(glm::vec3(sightWorld[3]), glm::normalize(-glm::vec3(sightWorld[2]))));
    };
    auto [off, was0] = run(0.0f);
    auto [full, was1] = run(1.0f);
    auto [half, was2] = run(0.5f);
    std::printf("[UnitTest]   level: cant %.2f deg -> %.3f deg (half weight %.2f); sights moved %.3f mm, line turned %.4f deg\n", off.Cant,
                full.Cant, half.Cant, 1000.0f * glm::length(full.Sight - was1.first), glm::degrees(std::acos(std::min(1.0f, glm::dot(full.Line, was1.second)))));
    CHECK(std::abs(std::abs(off.Cant) - 30.0f) < 0.1f);
    CHECK(std::abs(full.Cant) < 0.05f);
    CHECK(std::abs(std::abs(half.Cant) - 15.0f) < 0.1f);
    // A roll about the sights' own line: the sights stay where they were, looking where they looked.
    CHECK(glm::length(full.Sight - was1.first) < 1e-4f);
    CHECK(glm::dot(full.Line, was1.second) > 0.99999f);
}

void TestCheekWeld() {
    const Skeleton s = Humanoid();
    MapClipProvider clips;
    float phase = 0.0f;
    for (const char* n : {"idle", "walk_f", "walk_r", "walk_b", "walk_l", "jog_f", "jog_r", "jog_b", "jog_l", "aim_lu", "aim_cu",
                          "aim_ru", "aim_lc", "aim_cc", "aim_rc", "aim_ld", "aim_cd", "aim_rd", "reload", "hit"})
        clips.Add(n, BusyClip(s, 1.0f, 2, 0.0f, phase += 0.5f));
    AnimGraphDef def;
    std::string err;
    CHECK(def.FromJson(kBenchGraph, &err));
    const int head = s.Find("head"), neck1 = s.Find("neck_01"), pelvis = s.Find("pelvis"), spine4 = s.Find("spine_04");
    CHECK(head >= 0 && neck1 >= 0 && pelvis >= 0 && spine4 >= 0);
    // The sights `below` m under the eye and 2 cm to its side, 25 cm ahead, looking forward (-Z along the body's +z);
    // on the pelvis (a bone the bend doesn't move, as a carried gun's isn't). Returns the gaps before / after, and the pose.
    struct Run {
        float Before = -1.0f, After = -1.0f, Roll = 0.0f;
        std::vector<glm::mat4> G;
    };
    auto run = [&](float below, float weight, bool on, float gunToFace = 0.0f, float headRollMost = -1.0f, float side = 0.02f) {
        Run r;
        AnimCharacter c;
        CHECK(c.Init(s, def, clips, nullptr));
        AnimFrameInput in;
        in.Dt = 1.0f / 60.0f;
        in.Helpers = false;
        c.Update(in);
        const glm::mat4 h = c.Globals()[(size_t)head];
        in.CheekEyeInHead = glm::vec3(glm::inverse(h) * glm::vec4(Position(h) + glm::vec3(0.0f, 0.07f, 0.08f), 1.0f));
        const glm::vec3 eye = glm::vec3(h * glm::vec4(in.CheekEyeInHead, 1.0f));
        const glm::mat4 sight = glm::translate(glm::mat4(1.0f), eye + glm::vec3(side, -below, 0.25f)) *
                                glm::mat4_cast(glm::angleAxis(glm::pi<float>(), glm::vec3(0, 1, 0)));
        in.CheekWeld = on;
        in.CheekBone = pelvis;
        in.CheekSightOffset = glm::inverse(c.Globals()[(size_t)pelvis]) * sight;
        in.CheekWeight = weight;
        in.CheekRollMaxDegrees = -1.0f; // the weld alone (its upright and gun-to-face steps are checked below)
        in.CheekGunMaxMetres = gunToFace;
        in.CheekHeadRollMaxDegrees = headRollMost;
        in.Dt = 0.0f; // the same pose again: only the weld differs
        c.Update(in);
        r.Before = c.CheekGapBefore();
        r.After = c.CheekGapAfter();
        r.Roll = c.CheekHeadRoll();
        LocalToModel(s, c.Output(), r.G);
        return r;
    };
    const Run off = run(0.02f, 1.0f, false), full = run(0.02f, 1.0f, true), half = run(0.02f, 0.5f, true), far = run(0.30f, 1.0f, true);
    std::printf("[UnitTest]   cheek weld: eye %.1f mm off the sights -> %.1f mm (half weight %.1f mm; 30 cm below: %.1f -> %.1f mm)\n",
                full.Before * 1000.0f, full.After * 1000.0f, half.After * 1000.0f, far.Before * 1000.0f, far.After * 1000.0f);
    CHECK(off.Before < 0.0f && off.After < 0.0f);
    CHECK(full.Before > 0.02f && full.After < 0.003f);
    CHECK(half.After > full.After + 0.005f && half.After < full.Before - 0.005f);
    CHECK(far.After < far.Before - 0.01f && far.After > 0.05f);
    // Within the caps: the head turned no more than the bend + the face (26 + 30 degrees) from where it stood.
    auto turned = [](const glm::mat4& a, const glm::mat4& b) {
        return glm::degrees(2.0f * std::acos(std::min(1.0f, std::abs(glm::dot(Rotation(a), Rotation(b))))));
    };
    CHECK(turned(off.G[(size_t)head], far.G[(size_t)head]) <= 56.5f);
    // Nothing below the upper chest moved.
    float moved = 0.0f;
    for (int b : {spine4, pelvis, s.Find("thigh_l"), s.Find("foot_r")})
        if (b >= 0) moved = std::max(moved, glm::length(Position(off.G[(size_t)b]) - Position(full.G[(size_t)b])) + turned(off.G[(size_t)b], full.G[(size_t)b]));
    CHECK(moved < 1e-4f);
    CHECK(turned(off.G[(size_t)neck1], full.G[(size_t)neck1]) > 1.0f);
    // The face within the slack of the sights (forward, +z): not looking down at the gun.
    std::vector<glm::mat4> bind;
    LocalToModel(s, s.Bind, bind);
    const glm::vec3 face = Rotation(full.G[(size_t)head]) * glm::inverse(Rotation(bind[(size_t)head])) * glm::vec3(0, 0, 1);
    const float faceOff = glm::degrees(std::acos(std::clamp(glm::normalize(face).z, -1.0f, 1.0f)));
    std::printf("[UnitTest]   cheek weld: the face %.1f degrees off the sights\n", faceOff);
    CHECK(faceOff < 11.0f);
    // The gun the rest of the way to the face: past the neck's cap (30 cm below), it closes up to CheekGunMaxMetres
    // more of the gap.
    const Run farGun = run(0.30f, 1.0f, true, 0.03f);
    CHECK(Near(farGun.After, far.After - 0.03f, 2e-3f));
    // The head rolled back toward upright after the weld (a sight well to the side tips it onto its side): to the cap,
    // the gun taking up what that moves the eye.
    const Run tipped = run(0.10f, 1.0f, true, 0.0f, -1.0f, 0.12f), upright = run(0.10f, 1.0f, true, 0.06f, 8.0f, 0.12f);
    std::printf("[UnitTest]   cheek weld: head roll %.1f -> %.1f degrees (capped at 8), eye %.1f mm off\n", tipped.Roll, upright.Roll,
                upright.After * 1000.0f);
    CHECK(std::fabs(tipped.Roll) > 9.0f);
    CHECK(std::fabs(upright.Roll) <= 8.5f);
}

} // namespace

void RegisterAnimRuntimeTests(UnitTestSupport::TestList& tests) {
    tests.emplace_back("AnimRuntime: the weapon condition (one class, each gun its own states)", TestGraphWeaponParam);
    tests.emplace_back("AnimRuntime: blend weights normalize, order-free, hemisphere-safe", TestBlendWeights);
    tests.emplace_back("AnimRuntime: bone masks (descendants, override order) and masked blend", TestMask);
    tests.emplace_back("AnimRuntime: local additive (identity, rebuild, weight)", TestAdditiveIdentity);
    tests.emplace_back("AnimRuntime: mesh-space rotation additive turns about model axes", TestMeshSpaceAdditive);
    tests.emplace_back("AnimRuntime: 2D blend space corners, edges, seam, clamps, gaps", TestBlendSpace);
    tests.emplace_back("AnimRuntime: inertialization converges with no pop", TestInertialization);
    tests.emplace_back("AnimRuntime: state machine transitions, conditions, transition clips", TestGraphTransitions);
    tests.emplace_back("AnimRuntime: events across loop ends, play-rate matching, upper-body layer", TestGraphEventsAndRate);
    tests.emplace_back("AnimRuntime: blend-space events deduplicated, weight threshold", TestGraphBlendSpaceEvents);
    tests.emplace_back("AnimRuntime: graph JSON errors and missing clips", TestGraphParseErrors);
    tests.emplace_back("AnimRuntime: PlayerAnimParams map to AnimParams", TestPlayerParams);
    tests.emplace_back("AnimRuntime: two-bone IK reaches, clamps, keeps the bend plane", TestTwoBoneIK);
    tests.emplace_back("AnimRuntime: support shoulder reach (capped) and the grip's fingers", TestShoulderReachAndFingers);
    tests.emplace_back("AnimRuntime: cheek weld brings the eye onto the sights (capped, weighted, face along them)", TestCheekWeld);
    tests.emplace_back("AnimRuntime: aimed, a canted gun rolls level about its sights' line (weighted)", TestLevelGun);
    tests.emplace_back("AnimRuntime: an onHand clip's gun follows its hand (weighted, by layer, then raised)", TestFollowGun);
    tests.emplace_back("AnimRuntime: foot grounding on a slope, pelvis drop, foot lock, stride warp", TestFootGrounding);
    tests.emplace_back("AnimRuntime: heel plant (a raised heel down about its ball, toes kept; off; a step left alone)", TestHeelPlant);
    tests.emplace_back("AnimRuntime: sole plant (flat on the ground standing, part of the heel in a step, never sunk in)", TestSolePlant);
    tests.emplace_back("AnimRuntime: helper bone rules (twist, follow, curve)", TestHelperRules);
    tests.emplace_back("AnimRuntime: Quantum helper rules resolve on the body", TestQuantumHelperRules);
    tests.emplace_back("AnimRuntime: 20 characters through the whole pipeline (benchmark)", TestPipelineBenchmark);
}
