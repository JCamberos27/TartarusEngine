// The animation bake tool (--bake-anims): bone-map loading, the retarget on synthetic skeletons, contact detection and
// plant slide, the gait identity, loop seams, the packed clip format and its quantization, clip naming and globs.
// No source packs needed: everything runs on data made here.

#include "UnitTestSupport.h"

#include "../Tools/AnimBake.h"
#include "../Game/ClipAnalysis.h"
#include "../Animation/AnimClipPack.h"
#include "../Tools/AnimRetarget.h"
#include "../Animation/MotionMath.h"

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <random>
#include <string>
#include <vector>

namespace {

constexpr float kPi = 3.14159265358979f;

bool Near(const glm::vec3& a, const glm::vec3& b, float eps = 1e-4f) { return glm::length(a - b) <= eps; }
float AngleDeg(const glm::quat& a, const glm::quat& b) { return glm::degrees(MotionMath::QuatAngle(a, b)); }
glm::quat RotOfM(const glm::mat4& m) { return glm::normalize(glm::quat_cast(glm::mat3(m))); }

// --- Synthetic skeletons ---------------------------------------------------------------------------------------------

// A minimal biped (Y up, facing +Z, its left +X, like Quantum): root, pelvis, spine, head, both legs, the right arm.
// `scale` sizes it; `twist` adds a roll about each bone's own axis to every rest local (a different rest pose, the
// same shape: the children's offsets are turned back so the joints stay where they were).
struct Bone {
    const char* Name;
    int Parent;
    glm::vec3 Offset; // from the parent joint, model space at rest
};
const Bone kBiped[] = {
    {"root", -1, {0, 0, 0}},          {"pelvis", 0, {0, 1.0f, 0}},       {"spine_01", 1, {0, 0.15f, 0}},
    {"spine_03", 2, {0, 0.2f, 0}},    {"neck_01", 3, {0, 0.2f, 0}},      {"head", 4, {0, 0.1f, 0}},
    {"thigh_l", 1, {0.1f, 0, 0}},     {"calf_l", 6, {0, -0.45f, 0}},     {"foot_l", 7, {0, -0.45f, 0}},
    {"ball_l", 8, {0, -0.08f, 0.12f}}, {"thigh_r", 1, {-0.1f, 0, 0}},    {"calf_r", 10, {0, -0.45f, 0}},
    {"foot_r", 11, {0, -0.45f, 0}},   {"ball_r", 12, {0, -0.08f, 0.12f}}, {"upperarm_r", 3, {-0.2f, 0.15f, 0}},
    {"lowerarm_r", 14, {-0.28f, 0, 0}}, {"hand_r", 15, {-0.25f, 0, 0}},
};
constexpr int kBones = (int)(sizeof(kBiped) / sizeof(kBiped[0]));

std::vector<AnimNode> Biped(float scale, float twist) {
    std::vector<AnimNode> nodes(kBones);
    std::vector<glm::quat> worldRot(kBones);
    for (int i = 0; i < kBones; ++i) {
        AnimNode& n = nodes[(size_t)i];
        n.Name = kBiped[i].Name;
        n.Parent = kBiped[i].Parent;
        // Each bone's rest world rotation: a roll by `twist * (i + 1)` about Y (any rotation works: the shape is in
        // the offsets, set back in the parent's frame below).
        worldRot[(size_t)i] = glm::angleAxis(twist * float(i + 1), glm::vec3(0, 1, 0));
        const glm::quat parentRot = n.Parent >= 0 ? worldRot[(size_t)n.Parent] : glm::quat(1, 0, 0, 0);
        n.BindTRS.T = glm::inverse(parentRot) * (kBiped[i].Offset * scale);
        n.BindTRS.R = glm::inverse(parentRot) * worldRot[(size_t)i];
        n.BindLocal = n.BindTRS.ToMatrix();
    }
    return nodes;
}

// Model-space transforms of `nodes` with per-node extra world-space turns at their joints (a "pose") and a pelvis shift.
std::vector<glm::mat4> Posed(const std::vector<AnimNode>& nodes, const std::vector<glm::quat>& worldTurn, const glm::vec3& pelvisShift) {
    std::vector<glm::mat4> rest = AnimRestGlobals(nodes), g(nodes.size());
    for (size_t i = 0; i < nodes.size(); ++i) {
        const int p = nodes[i].Parent;
        // Rest world, turned by the accumulated turns from the root down (each joint turns its subtree).
        if (p < 0) {
            g[i] = rest[i];
            continue;
        }
        const glm::mat4 local = glm::inverse(rest[(size_t)p]) * rest[i];
        glm::mat4 parentNow = g[(size_t)p];
        g[i] = parentNow * local;
        const glm::vec3 at(g[i][3]);
        const glm::mat4 turn = glm::translate(glm::mat4(1.0f), at) * glm::mat4_cast(worldTurn[i]) * glm::translate(glm::mat4(1.0f), -at);
        g[i] = turn * g[i];
        if (nodes[i].Name == "pelvis") g[i] = glm::translate(glm::mat4(1.0f), pelvisShift) * g[i];
    }
    return g;
}

std::vector<std::pair<std::string, std::string>> SameNames() {
    std::vector<std::pair<std::string, std::string>> m;
    for (const Bone& b : kBiped) m.emplace_back(b.Name, b.Name);
    return m;
}

std::vector<glm::quat> SomePose() {
    std::vector<glm::quat> t((size_t)kBones, glm::quat(1, 0, 0, 0));
    t[1] = glm::angleAxis(0.2f, glm::vec3(0, 1, 0));                    // pelvis yaw
    t[2] = glm::angleAxis(0.15f, glm::vec3(1, 0, 0));                   // spine bend
    t[6] = glm::angleAxis(-0.6f, glm::vec3(1, 0, 0));                   // left thigh forward
    t[7] = glm::angleAxis(0.8f, glm::vec3(1, 0, 0));                    // left knee
    t[8] = glm::angleAxis(-0.3f, glm::normalize(glm::vec3(1, 0.2f, 0))); // left ankle
    t[10] = glm::angleAxis(0.4f, glm::vec3(1, 0, 0));                   // right thigh back
    t[14] = glm::angleAxis(0.9f, glm::vec3(0, 0, 1));                   // right arm down
    t[15] = glm::angleAxis(-0.7f, glm::vec3(0, 1, 0));                  // right elbow
    return t;
}

// --- Bone maps -------------------------------------------------------------------------------------------------------

void TestBoneMapParse() {
    AnimBake::BoneMap m;
    std::string err;
    CHECK(AnimBake::ParseBoneMap(R"({"family":"ue4","bones":{"pelvis":"pelvis","spine_03":"spine_02"},
        "prop":{"bone":"ik_hand_gun","target":"ik_hand_gun","anchor":"hand_r","frame":"f"}})", m, err));
    CHECK(m.Family == "ue4" && m.Bones.size() == 2);
    bool spine = false;
    for (const auto& [t, s] : m.Bones) spine = spine || (t == "spine_03" && s == "spine_02");
    CHECK(spine);
    CHECK(m.Prop.Present && !m.Prop.Offset && m.Prop.SourceBone == "ik_hand_gun" && m.Prop.Anchor == "hand_r");

    // An offset prop: Maya-style translate (cm) and rotate (degrees, X first).
    CHECK(AnimBake::ParseBoneMap(R"({"bones":{"head":"Head"},"prop":{"parent":"RightHandMiddle1",
        "translateCm":[-2.0,-4.0,1.0],"rotateDeg":[90,0,0],"rotateOrder":"xyz"}})", m, err));
    CHECK(m.Prop.Present && m.Prop.Offset && m.Prop.SourceBone == "RightHandMiddle1");
    CHECK(Near(glm::vec3(m.Prop.Local[3]), glm::vec3(-0.02f, -0.04f, 0.01f), 1e-6f));
    CHECK(Near(glm::mat3(m.Prop.Local) * glm::vec3(0, 1, 0), glm::vec3(0, 0, 1), 1e-5f)); // +90 about X: Y -> Z

    // The order: "xyz" applies X first, then Y, then Z.
    const glm::mat4 xyz = AnimBake::MayaLocal(glm::vec3(0), glm::vec3(90, 90, 0), "xyz");
    const glm::mat4 ref = glm::rotate(glm::mat4(1.0f), kPi / 2, glm::vec3(0, 1, 0)) * glm::rotate(glm::mat4(1.0f), kPi / 2, glm::vec3(1, 0, 0));
    CHECK(Near(glm::mat3(xyz) * glm::vec3(0, 1, 0), glm::mat3(ref) * glm::vec3(0, 1, 0), 1e-5f));

    // Malformed input is refused with a reason.
    CHECK(!AnimBake::ParseBoneMap("{", m, err) && !err.empty());
    CHECK(!AnimBake::ParseBoneMap(R"({"bones":{}})", m, err));
    CHECK(!AnimBake::ParseBoneMap(R"({"bones":{"head":3}})", m, err) && err.find("head") != std::string::npos);
    CHECK(!AnimBake::ParseBoneMap(R"({"bones":{"head":"head"},"prop":{"target":"ik_hand_gun"}})", m, err));

    // Rest-relative bones: a list of target bone names.
    CHECK(AnimBake::ParseBoneMap(R"({"bones":{"head":"head"},"restRelative":["clavicle_l","clavicle_r"]})", m, err));
    CHECK(m.RestRelative.size() == 2 && m.RestRelative[0] == "clavicle_l" && m.RestRelative[1] == "clavicle_r");
    CHECK(AnimBake::ParseBoneMap(R"({"bones":{"head":"head"}})", m, err) && m.RestRelative.empty());
    CHECK(!AnimBake::ParseBoneMap(R"({"bones":{"head":"head"},"restRelative":"clavicle_l"})", m, err) &&
          err.find("restRelative") != std::string::npos);
    CHECK(!AnimBake::ParseBoneMap(R"({"bones":{"head":"head"},"restRelative":[3]})", m, err));
}

void TestShippedBoneMapsLoad() {
    // The tracked maps parse (they are config, part of the repo). Skips when run outside a project checkout.
    const std::filesystem::path dir = std::filesystem::path("project") / "animations" / "bake";
    std::error_code ec;
    if (!std::filesystem::is_directory(dir, ec)) {
        UnitTestSupport::Skip("project/animations/bake not found from the working folder");
        return;
    }
    for (const char* f : {"bonemap_ue4.json", "bonemap_ue5.json", "bonemap_motusman.json"}) {
        AnimBake::BoneMap m;
        std::string err;
        CHECK(AnimBake::LoadBoneMap((dir / f).u8string(), m, err));
        CHECK(m.Bones.size() >= 50 && m.Prop.Present);
        // The UE4 mannequin's and MotusMan's clavicles point ~27 degrees further back at rest than Quantum's: they are
        // retargeted rest-relative (or Quantum's shoulders are held back). UE5 shares Quantum's rest and needs none.
        const bool clavicles = std::find(m.RestRelative.begin(), m.RestRelative.end(), "clavicle_l") != m.RestRelative.end() &&
                               std::find(m.RestRelative.begin(), m.RestRelative.end(), "clavicle_r") != m.RestRelative.end();
        CHECK(clavicles == (std::string(f) != "bonemap_ue5.json"));
    }
}

// --- Retarget --------------------------------------------------------------------------------------------------------

void TestRetargetIdentity() {
    const std::vector<AnimNode> s = Biped(1.0f, 0.0f);
    const std::vector<int> match = RetargetMatchByMap(s, s, SameNames());
    AnimRetargeter r;
    std::string err;
    CHECK(r.Init(s, s, match, err));
    CHECK(std::fabs(r.LegRatio() - 1.0f) < 1e-4f);
    const std::vector<glm::mat4> src = Posed(s, SomePose(), glm::vec3(0.1f, -0.05f, 0.3f));
    std::vector<glm::mat4> tgt;
    r.Apply(src, tgt);
    CHECK(tgt.size() == src.size());
    float worstPos = 0.0f, worstDeg = 0.0f;
    for (size_t i = 0; i < src.size(); ++i) {
        worstPos = std::max(worstPos, glm::length(glm::vec3(tgt[i][3]) - glm::vec3(src[i][3])));
        worstDeg = std::max(worstDeg, AngleDeg(RotOfM(tgt[i]), RotOfM(src[i])));
    }
    CHECK(worstPos < 1e-4f);
    CHECK(worstDeg < 0.01f);
}

void TestRetargetDifferentRest() {
    // The same shape with different bone rest rotations: the world turn of each bone from its rest is carried over, so
    // the joints land in the same places.
    const std::vector<AnimNode> s = Biped(1.0f, 0.0f), t = Biped(1.0f, 0.37f);
    AnimRetargeter r;
    std::string err;
    CHECK(r.Init(s, t, RetargetMatchByMap(s, t, SameNames()), err));
    const std::vector<glm::quat> pose = SomePose();
    const std::vector<glm::mat4> src = Posed(s, pose, glm::vec3(0.0f, -0.1f, 0.2f));
    std::vector<glm::mat4> tgt;
    r.Apply(src, tgt);
    const std::vector<glm::mat4> srcRest = AnimRestGlobals(s), tgtRest = AnimRestGlobals(t);
    float worstPos = 0.0f, worstDeg = 0.0f;
    for (size_t i = 0; i < src.size(); ++i) {
        worstPos = std::max(worstPos, glm::length(glm::vec3(tgt[i][3]) - glm::vec3(src[i][3])));
        const glm::quat ds = RotOfM(src[i]) * glm::inverse(RotOfM(srcRest[i]));
        const glm::quat dt = RotOfM(tgt[i]) * glm::inverse(RotOfM(tgtRest[i]));
        worstDeg = std::max(worstDeg, AngleDeg(ds, dt));
    }
    CHECK(worstPos < 1e-3f);
    CHECK(worstDeg < 0.05f);

    // A bigger target: the pelvis' travel scales with the legs, the joint turns stay the same.
    const std::vector<AnimNode> big = Biped(1.2f, 0.0f);
    AnimRetargeter rb;
    CHECK(rb.Init(s, big, RetargetMatchByMap(s, big, SameNames()), err));
    CHECK(std::fabs(rb.LegRatio() - 1.2f) < 1e-3f);
    std::vector<glm::mat4> tb;
    const glm::vec3 shift(0.0f, 0.0f, 0.5f);
    rb.Apply(Posed(s, std::vector<glm::quat>((size_t)kBones, glm::quat(1, 0, 0, 0)), shift), tb);
    const std::vector<glm::mat4> bigRest = AnimRestGlobals(big);
    CHECK(Near(glm::vec3(tb[1][3]) - glm::vec3(bigRest[1][3]), shift * 1.2f, 1e-3f));
    rb.Apply(src, tb);
    CHECK(AngleDeg(RotOfM(tb[7]) * glm::inverse(RotOfM(bigRest[7])), RotOfM(src[7]) * glm::inverse(RotOfM(srcRest[7]))) < 0.05f);

    // A source missing the core bones is refused.
    std::vector<int> few(t.size(), -1);
    few[1] = 1;
    AnimRetargeter bad;
    CHECK(!bad.Init(s, t, few, err) && !err.empty());
}

void TestRetargetRestRelative() {
    // A source whose forearm points 27 degrees further back at rest than the target's (a skeleton design difference, like
    // the UE4 mannequin's clavicles against Quantum's): by default the retarget swings the target's upperarm to point
    // where the source's does, so the source's REST comes out bent; listed rest-relative, the upperarm keeps the target's
    // own rest and carries only the source's turn from its rest.
    const std::vector<AnimNode> t = Biped(1.0f, 0.0f);
    std::vector<AnimNode> s = t;
    for (AnimNode& n : s)
        if (n.Name == "lowerarm_r") {
            n.BindTRS.T = glm::angleAxis(glm::radians(27.0f), glm::vec3(0, 1, 0)) * n.BindTRS.T; // -X arm, swung toward -Z
            n.BindLocal = n.BindTRS.ToMatrix();
        }
    const std::vector<int> match = RetargetMatchByMap(s, t, SameNames());
    int arm = -1;
    for (int i = 0; i < (int)t.size(); ++i)
        if (t[(size_t)i].Name == "upperarm_r") arm = i;
    CHECK(arm >= 0);
    if (arm < 0) return;
    const std::vector<glm::mat4> srcRest = AnimRestGlobals(s), tgtRest = AnimRestGlobals(t);
    std::string err;

    AnimRetargeter aligned, relative;
    CHECK(aligned.Init(s, t, match, err));
    CHECK(relative.Init(s, t, match, err, {"upperarm_r"}));
    std::vector<glm::mat4> outA, outR;
    aligned.Apply(srcRest, outA);
    relative.Apply(srcRest, outR);
    CHECK(AngleDeg(RotOfM(outA[(size_t)arm]), RotOfM(tgtRest[(size_t)arm])) > 20.0f); // the source's rest shape imposed
    CHECK(AngleDeg(RotOfM(outR[(size_t)arm]), RotOfM(tgtRest[(size_t)arm])) < 0.05f); // the target's own rest
    for (size_t i = 0; i < t.size(); ++i) // nothing else changes
        if ((int)i != arm && t[i].Name != "lowerarm_r" && t[i].Name != "hand_r")
            CHECK(AngleDeg(RotOfM(outA[i]), RotOfM(outR[i])) < 0.05f);

    // Posed: the rest-relative upperarm turns from the target's rest exactly as the source's turns from its rest.
    const std::vector<glm::mat4> src = Posed(s, SomePose(), glm::vec3(0.0f));
    relative.Apply(src, outR);
    const glm::quat ds = RotOfM(src[(size_t)arm]) * glm::inverse(RotOfM(srcRest[(size_t)arm]));
    const glm::quat dt = RotOfM(outR[(size_t)arm]) * glm::inverse(RotOfM(tgtRest[(size_t)arm]));
    CHECK(AngleDeg(ds, dt) < 0.05f);

    // A name that isn't a matched target bone is refused with a reason.
    AnimRetargeter bad;
    CHECK(!bad.Init(s, t, match, err, {"clavicle_r"}) && err.find("clavicle_r") != std::string::npos);
}

// --- Contacts, plants, gait, seams -----------------------------------------------------------------------------------

void TestContactDetection() {
    // A foot on a looping 60-frame step: down (0) for the first half, a 10 cm arc in the air for the second.
    const int n = 60;
    std::vector<float> h((size_t)n);
    for (int i = 0; i < n; ++i) h[(size_t)i] = i < 30 ? 0.0f : 0.1f * std::sin(kPi * float(i - 30) / 30.0f);
    ClipAnalysis::ContactParams p;
    p.Loop = true;
    p.MinRun = 3;
    std::vector<char> down = ClipAnalysis::DetectContacts(h, p);
    int count = 0;
    for (char d : down) count += d ? 1 : 0;
    // Down for the 30 flat frames plus the few frames of the arc within the band (2 cm of 10: about 2 at each end).
    CHECK(count >= 30 && count <= 36);
    const std::vector<ClipAnalysis::Window> w = ClipAnalysis::ContactWindows(down, true);
    CHECK(w.size() == 1);
    CHECK(w.size() == 1 && ClipAnalysis::WindowLength(w[0], n) == count);
    // The window wraps the loop's end (the contact runs from the arc's tail across frame 0).
    CHECK(w.size() == 1 && (w[0].End < w[0].Start || w[0].Start == 0));

    // A foot that never comes down (a jump's air loop) never plants; a foot that hardly moves is planted throughout.
    std::vector<float> air((size_t)n, 0.07f), still((size_t)n);
    for (int i = 0; i < n; ++i) still[(size_t)i] = 0.005f * std::sin(float(i));
    for (char d : ClipAnalysis::DetectContacts(air, p)) CHECK(!d);
    for (char d : ClipAnalysis::DetectContacts(still, p)) CHECK(d);

    // Flicker: a one-frame dip mid-swing is not a contact.
    std::vector<float> dip = h;
    dip[45] = 0.0f;
    const std::vector<char> dd = ClipAnalysis::DetectContacts(dip, p);
    CHECK(!dd[45]);
}

void TestPlantSlide() {
    // A planted foot creeping 1 cm/s forward at 30 fps, heel and toe at the ground.
    const int n = 30;
    const float fps = 30.0f;
    std::vector<glm::vec3> heel((size_t)n), toe((size_t)n);
    for (int i = 0; i < n; ++i) {
        heel[(size_t)i] = glm::vec3(0.0f, 0.0f, 0.01f * float(i) / fps);
        toe[(size_t)i] = heel[(size_t)i] + glm::vec3(0.0f, 0.004f, 0.15f);
    }
    const ClipAnalysis::PlantStats s = ClipAnalysis::MeasurePlant(heel, toe, 0.0f, 0.0f, {0, n - 1}, fps, false);
    CHECK(std::fabs(s.MeanSlide - 0.01f) < 1e-4f && std::fabs(s.MaxSlide - 0.01f) < 1e-4f);
    CHECK(s.MaxHeight < 1e-6f && s.Frames == n);
    // A window wrapping an in-place loop's end, positions continuous across it: the same speed.
    std::vector<glm::vec3> h2((size_t)n), t2((size_t)n);
    for (int i = 0; i < n; ++i) {
        h2[(size_t)i] = glm::vec3(0.02f * std::sin(2.0f * kPi * float(i) / float(n)), 0.01f, 0.0f);
        t2[(size_t)i] = h2[(size_t)i] + glm::vec3(0.0f, 0.02f, 0.1f);
    }
    const ClipAnalysis::PlantStats w = ClipAnalysis::MeasurePlant(h2, t2, 0.0f, 0.0f, {25, 4}, fps, true);
    CHECK(w.Frames == 10 && std::fabs(w.MeanHeight - 0.01f) < 1e-5f);
    // Near the sine's crossing at frame 0, the speed is its peak: 0.02 * 2 pi / 1 s.
    CHECK(w.MaxSlide > 0.1f && w.MaxSlide < 0.02f * 2.0f * kPi + 1e-3f);
}

void TestGaitIdentity() {
    CHECK(std::fabs(ClipAnalysis::GaitSpeed(1.6f, 100.0f) - 1.6f * 100.0f / 120.0f) < 1e-6f);
    for (float stride : {0.8f, 1.3f, 2.4f})
        for (float cadence : {60.0f, 110.0f, 170.0f})
            CHECK(std::fabs(ClipAnalysis::GaitStride(ClipAnalysis::GaitSpeed(stride, cadence), cadence) - stride) < 1e-5f);
    CHECK(ClipAnalysis::GaitStride(1.0f, 0.0f) == 0.0f);
}

void TestLoopSeam() {
    // A closed loop (its last frame repeats its first) and an open one (the frame after the last is the first), both
    // smooth: no seam. The open one with a 3 cm drift over the clip jumps back 3 cm at the wrap: a seam.
    const int n = 30;
    std::vector<glm::vec3> closed((size_t)n + 1), open((size_t)n), drift((size_t)n);
    auto at = [](float ph) { return glm::vec3(0.1f * std::sin(ph), 0.05f * std::cos(ph), 0.0f); };
    for (int i = 0; i <= n; ++i) closed[(size_t)i] = at(2.0f * kPi * float(i) / float(n));
    for (int i = 0; i < n; ++i) {
        open[(size_t)i] = at(2.0f * kPi * float(i) / float(n));
        drift[(size_t)i] = open[(size_t)i] + glm::vec3(0.0f, 0.0f, 0.03f * float(i) / float(n - 1));
    }
    CHECK(ClipAnalysis::ClosesOnItself({closed}));
    CHECK(!ClipAnalysis::ClosesOnItself({open}));
    CHECK(ClipAnalysis::LoopSeamError({closed}, true) < 1e-3f);
    CHECK(ClipAnalysis::LoopSeamError({open}, false) < 1e-3f);
    int worst = -1;
    const float e = ClipAnalysis::LoopSeamError({open, drift}, false, &worst);
    CHECK(e > 0.025f && e < 0.035f && worst == 1);
    CHECK(ClipAnalysis::LoopSeamGap({closed}) < 1e-6f);
}

// --- Packed clips ----------------------------------------------------------------------------------------------------

void TestQuantizationBound() {
    // 48-bit smallest-three: every rotation comes back within 0.02 degrees.
    std::mt19937 rng(1234);
    std::normal_distribution<float> nd;
    float worst = 0.0f;
    for (int i = 0; i < 20000; ++i) {
        const glm::quat q = glm::normalize(glm::quat(nd(rng), nd(rng), nd(rng), nd(rng)));
        worst = std::max(worst, AngleDeg(q, MotionMath::UnpackQuat(MotionMath::PackQuat(q))));
    }
    CHECK(worst < 0.02f);
}

void TestPackedClipRoundTrip() {
    BakedClip c;
    c.Fps = 30.0f;
    c.Loop = true;
    c.Resize(12, {"root", "pelvis", "thigh_l"});
    c.HasTranslation = {true, true, false};
    for (int f = 0; f < c.Frames; ++f)
        for (int b = 0; b < 3; ++b) {
            c.Rot(f, b) = glm::normalize(glm::angleAxis(0.1f * float(f * (b + 1)), glm::normalize(glm::vec3(1.0f, float(b), 0.5f))));
            c.Pos(f, b) = glm::vec3(0.01f * float(f), 1.0f + 0.001f * float(b), -0.5f);
        }
    const std::string path = (UnitTestSupport::TempDir("animbake") / UnitTestSupport::TempName("clip", ".tanim")).u8string();
    std::string err;
    CHECK(WriteBakedClip(path, c, err));
    BakedClip r;
    CHECK(ReadBakedClip(path, r, err));
    CHECK(r.Frames == c.Frames && r.Bones == c.Bones && r.Loop && r.Fps == c.Fps && r.HasTranslation == c.HasTranslation);
    float worst = 0.0f;
    bool posSame = true;
    for (int f = 0; f < c.Frames; ++f)
        for (int b = 0; b < 3; ++b) {
            worst = std::max(worst, AngleDeg(c.Rot(f, b), r.Rot(f, b)));
            if (c.HasTranslation[(size_t)b]) posSame = posSame && c.Pos(f, b) == r.Pos(f, b);
        }
    CHECK(worst < 0.02f && posSame);
    // As an engine clip: one tick per frame, bound to nodes by name, sampled between frames.
    const AnimationClip a = BakedClipToAnimation(r);
    CHECK(std::fabs(a.LengthSeconds() - 11.0f / 30.0f) < 1e-5f);
    const std::vector<int> bind = BindClipToNodes(a, {"pelvis", "nothing", "root"});
    CHECK(bind.size() == 3 && bind[0] == 1 && bind[1] == -1 && bind[2] == 0);
    std::vector<LocalTRS> rest(3), pose;
    SampleClipPose(a, bind, 2.5f / 30.0f, AnimationWrapMode::Loop, rest, pose);
    CHECK(Near(pose[0].T, glm::vec3(0.025f, 1.001f, -0.5f), 1e-4f));
    CHECK(Near(pose[1].T, rest[1].T)); // unbound: rest
    // Not a clip: refused.
    std::ofstream(std::filesystem::u8path(path), std::ios::binary | std::ios::trunc) << "nope";
    CHECK(!ReadBakedClip(path, r, err) && !err.empty());
    std::error_code ec;
    std::filesystem::remove(std::filesystem::u8path(path), ec);
}

// --- Names and globs -------------------------------------------------------------------------------------------------

void TestClipNames() {
    using AnimBake::ParseClipName;
    AnimBake::ClipName n = ParseClipName("MOB", "MOB1_CrouchWalk_F_Loop_IPC", "Relaxed", {"MOB1"});
    CHECK(n.Id == "MOB_CrouchRelaxed_Walk_F_Loop" && n.InPlace);
    n = ParseClipName("RFL", "W2_Stand_Aim_Reload_IPC", "Relaxed", {"Anim", "W2"});
    CHECK(n.Id == "RFL_StandAim_Static_N_Reload" && n.Kind == "Reload");
    n = ParseClipName("MOB", "MOB1_Stand_Relaxed_Jump_Start_IPC", "Relaxed", {"MOB1"});
    CHECK(n.Gait == "Jump" && n.Dir == "N" && n.Kind == "Start");
    n = ParseClipName("EPC", "Fire_Shotgun_Ironsights", "Hip", {});
    CHECK(n.Stance == "StandIronsights" && n.Kind == "FireShotgun");
    n = ParseClipName("MCC", "AM_Loco_Walk_Fwd_No_Rm", "Relaxed", {"AM"}, {"Loco", "No", "Rm"}, true);
    CHECK(n.Id == "MCC_StandRelaxed_Walk_F_Loop");
    n = ParseClipName("MCC", "AM_Loco_Jog_Bwd_Left_No_Rm", "Relaxed", {"AM"}, {"Loco", "No", "Rm"}, true);
    CHECK(n.Id == "MCC_StandRelaxed_Jog_BL_Loop"); // a diagonal
    n = ParseClipName("MOB", "MOB1_Stand_Relaxed_Turn_L90_IPC", "Relaxed", {"MOB1"});
    CHECK(n.Dir == "L90" && n.Kind == "Turn");
    n = ParseClipName("MOB", "MOB1_Stand_Relaxed_Idle_To_Crouch_Relaxed_Idle_IPC", "Relaxed", {"MOB1"});
    CHECK(n.Gait == "Idle" && n.Kind == "ToCrouchRelaxedIdle");
}

void TestGlobsAndWeights() {
    using AnimBake::GlobMatch;
    CHECK(GlobMatch("IPC/**/*.fbx", "IPC/Walk/a.fbx"));
    CHECK(GlobMatch("IPC/**/*.fbx", "IPC/a.fbx"));
    CHECK(GlobMatch("ipc/**/*.FBX", "IPC/x/y/a.fbx")); // case-insensitive
    CHECK(!GlobMatch("IPC/**/*.fbx", "Root_Motion/a.fbx"));
    CHECK(!GlobMatch("IPC/**/a.fbx", "IPC/ba.fbx")); // "**/" starts at a folder name
    CHECK(GlobMatch("Aim_Offsets/*.fbx", "Aim_Offsets/x.fbx"));
    CHECK(!GlobMatch("Aim_Offsets/*.fbx", "Aim_Offsets/sub/x.fbx")); // '*' stays in its folder
    CHECK(GlobMatch("Legacy/**", "Legacy/a/b.fbx"));
    CHECK(GlobMatch("?.fbx", "a.fbx") && !GlobMatch("?.fbx", "ab.fbx"));

    CHECK(AnimBake::LeftHandIkWeight("W2_Stand_Aim_Reload_IPC") == 0.0f);
    CHECK(AnimBake::LeftHandIkWeight("Equip_Rifle_Standing") == 0.0f);
    CHECK(AnimBake::LeftHandIkWeight("W2_Stand_Aim_Holster_IPC") == 0.0f);
    CHECK(AnimBake::LeftHandIkWeight("W2_Stand_Aim_Walk_F_Loop_IPC") == 1.0f);
    CHECK(AnimBake::LeftHandIkWeight("Reloaded_Pose") == 1.0f); // whole tokens only
}

// Loop closing (AnimBake::CloseLoop): a cyclic motion with a drift that leaves a jump at the wrap. Afterwards the jump
// from where the last frames are heading to the first frame is gone (position and rotation), the frames away from the
// seam are untouched, a Skip bone is untouched and a KeepHorizontal bone keeps its x / z.
void TestCloseLoop() {
    constexpr int kN = 24;
    const float tau = 6.2831853f;
    std::vector<std::vector<LocalTRS>> frames(kN, std::vector<LocalTRS>(3));
    for (int f = 0; f < kN; ++f) {
        const float a = tau * (float)f / (float)kN;
        for (int b = 0; b < 3; ++b) {
            LocalTRS& l = frames[(size_t)f][(size_t)b];
            l.T = glm::vec3(0.1f * std::sin(a) + 0.004f * f, 0.05f * std::cos(a) + 0.003f * f, 0.02f * f);
            l.R = glm::angleAxis(0.4f * std::sin(a) + 0.01f * f, glm::normalize(glm::vec3(0.2f, 1.0f, 0.1f)));
        }
    }
    const auto original = frames;
    auto seamT = [&](int b) {
        const glm::vec3 pred = 2.0f * frames[kN - 1][(size_t)b].T - frames[kN - 2][(size_t)b].T;
        return glm::length(frames[0][(size_t)b].T - pred);
    };
    auto seamR = [&](int b) {
        const glm::quat step = glm::inverse(frames[kN - 2][(size_t)b].R) * frames[kN - 1][(size_t)b].R;
        const glm::quat pred = frames[kN - 1][(size_t)b].R * step;
        return MotionMath::QuatAngle(pred, frames[0][(size_t)b].R);
    };
    const float beforeT = seamT(1), beforeR = seamR(1);
    CHECK(beforeT > 0.05f && beforeR > 0.15f);
    AnimBake::CloseLoop(frames, {AnimBake::LoopCloseMode::Skip, AnimBake::LoopCloseMode::Full, AnimBake::LoopCloseMode::KeepHorizontal}, 5);
    CHECK(seamT(1) < 0.15f * beforeT);
    CHECK(seamR(1) < 0.15f * beforeR);
    for (int f = 0; f < kN; ++f) {
        CHECK(glm::length(frames[(size_t)f][0].T - original[(size_t)f][0].T) < 1e-6f); // Skip
        CHECK(std::fabs(frames[(size_t)f][2].T.x - original[(size_t)f][2].T.x) < 1e-6f); // KeepHorizontal
        CHECK(std::fabs(frames[(size_t)f][2].T.z - original[(size_t)f][2].T.z) < 1e-6f);
        if (f >= 5 && f < kN - 5) CHECK(glm::length(frames[(size_t)f][1].T - original[(size_t)f][1].T) < 1e-6f);
    }
    // KeepHorizontal still closes its vertical translation and its rotation.
    CHECK(std::fabs(frames[0][2].T.y - (2.0f * frames[kN - 1][2].T.y - frames[kN - 2][2].T.y)) < 0.15f * 0.07f);
}

} // namespace

void RegisterAnimBakeTests(UnitTestSupport::TestList& tests) {
    tests.emplace_back("AnimBake: bone map parse, prop offsets, malformed maps", TestBoneMapParse);
    tests.emplace_back("AnimBake: the shipped bone maps load", TestShippedBoneMapsLoad);
    tests.emplace_back("AnimBake: retarget onto the same skeleton is the identity", TestRetargetIdentity);
    tests.emplace_back("AnimBake: retarget across rest poses keeps each bone's turn", TestRetargetDifferentRest);
    tests.emplace_back("AnimBake: rest-relative bones keep the target's rest shape", TestRetargetRestRelative);
    tests.emplace_back("AnimBake: foot contacts from a height curve", TestContactDetection);
    tests.emplace_back("AnimBake: plant slide and height", TestPlantSlide);
    tests.emplace_back("AnimBake: speed = stride x cadence", TestGaitIdentity);
    tests.emplace_back("AnimBake: loop seam error", TestLoopSeam);
    tests.emplace_back("AnimBake: loop closing joins the seam, leaves the rest", TestCloseLoop);
    tests.emplace_back("AnimBake: rotation quantization error bound", TestQuantizationBound);
    tests.emplace_back("AnimBake: packed clip write / read / sample", TestPackedClipRoundTrip);
    tests.emplace_back("AnimBake: clip names", TestClipNames);
    tests.emplace_back("AnimBake: globs and left-hand IK weights", TestGlobsAndWeights);
}
