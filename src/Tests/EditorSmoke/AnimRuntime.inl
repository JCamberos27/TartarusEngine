// Editor smoke suite: AnimRuntime. Included by src/Tests/EditorUiTests.cpp inside its anonymous namespace
// (see README.md in this folder).
//
// The animation runtime (src/Animation) driving the Quantum body in the Scene view through the whole per-frame
// pipeline (AnimCharacter: graph -> foot grounding -> left-hand IK -> helper bones), each pose a one-key clip:
//   (a) left-hand IK reaching a target sphere at three places
//   (b) the feet grounded on a tilted plane: the left foot higher, the right lower, the pelvis dropped to reach it
//   (c) the helper-bone solver off and on with the upper arm raised and the elbow bent 120 degrees, close on the
//       elbow and the shoulder
// The checks assert the numbers (the hand on the target, the ankles over the slope, the pelvis down, the helpers
// moving only helper bones, which way the elbow and knee flex); the shots are for a person to look at. The character
// is an asset CI doesn't have: without it the tests pass having checked nothing.

namespace smoke_animruntime {

const char* kBody = "assets/Characters/Quantum/Models/European/Quantum_Body_Full.fbx";
const char* kHelpers = "assets/Characters/Quantum/Rig/Quantum_Body.helpers.json";

// One state playing the clip "pose": whatever pose the test put in it.
const char* kGraph = R"({ "layers": [ { "name": "base", "states": [ { "name": "Pose", "clip": "pose" } ] } ] })";

struct State {
    bool Absent = false;
    std::shared_ptr<Model> Body;
    entt::entity Floor = entt::null, Target = entt::null;
    Anim::Skeleton Skel;
    Anim::AnimGraphDef Graph;
    Anim::KeyedPoseClip* Clip = nullptr; // owned by Clips
    Anim::MapClipProvider Clips;
    Anim::HelperBoneSolver Helpers;
    std::unique_ptr<Anim::AnimCharacter> Character;
    Anim::IK::PlaneGround Slope;
    std::vector<std::string> Problems;
    glm::vec3 BoundsMin{0.0f}, BoundsMax{0.0f};
};
std::shared_ptr<State> g_S;
bool Absent() { return !g_S || g_S->Absent; }

// The editor frames a newly loaded scene with a short eased glide that would carry the camera off the place a step
// puts it: wait it out first.
Step NoGlide() {
    return UntilSeconds("the Scene view has stopped gliding", [](Ctx& c) { return !EditorSmokeAccess_SceneTools::Gliding(c.E); }, 5.0);
}

void LookAt(Camera& cam, glm::vec3 eye, glm::vec3 target) {
    const glm::vec3 d = glm::normalize(target - eye);
    cam.Orthographic = false;
    cam.Position = eye;
    cam.Pitch = glm::degrees(std::asin(glm::clamp(d.y, -1.0f, 1.0f)));
    cam.Yaw = glm::degrees(std::atan2(d.z, d.x));
}

glm::vec3 BonePos(const std::vector<glm::mat4>& g, const char* name) {
    const int b = g_S->Skel.Find(name);
    return b >= 0 ? Anim::Position(g[(size_t)b]) : glm::vec3(0.0f);
}

// The pose the clip holds (one key).
void SetClipPose(const Anim::Pose& pose) {
    g_S->Clip->Keys.assign(1, pose);
    g_S->Clip->Times.assign(1, 0.0f);
}

// Runs the pipeline for `frames` 60 Hz frames (the smoothing settles) and shows the result on the body.
void Run(Anim::AnimFrameInput in, int frames) {
    for (int i = 0; i < frames; ++i) g_S->Character->Update(in);
    g_S->Body->SetLocalPose(g_S->Character->Output());
}

std::vector<glm::mat4> OutputGlobals() {
    std::vector<glm::mat4> g;
    Anim::LocalToModel(g_S->Skel, g_S->Character->Output(), g);
    return g;
}

// `bone`'s local rotation turned `degrees` about the model-space `axis` (taken into the bone's frame).
void TurnInModel(Anim::Pose& pose, const char* bone, glm::vec3 axis, float degrees) {
    const int b = g_S->Skel.Find(bone);
    if (b < 0) return;
    std::vector<glm::mat4> g;
    Anim::LocalToModel(g_S->Skel, pose, g);
    const glm::vec3 local = glm::normalize(glm::inverse(glm::mat3(g[(size_t)b])) * axis);
    pose[(size_t)b].R = glm::normalize(pose[(size_t)b].R * glm::angleAxis(glm::radians(degrees), local));
}

Step Scene() {
    return Do("a sun, a floor, the Quantum body and its animation runtime", [](Ctx& c) {
        g_S = std::make_shared<State>();
        if (!std::filesystem::exists(std::filesystem::u8path(ProjectPaths::Resolve(kBody)))) { g_S->Absent = true; return; }
        for (const char* n : {"Beta", "Gamma"}) c.W.Registry.get<LightComponent>(ByName(c.W, n)).Intensity = 0.0f;
        const glm::vec3 zero(0.0f), one(1.0f);
        const entt::entity sun = c.W.CreateEmptyEntity(glm::vec3(0, 8, 0), glm::vec3(-55, -35, 0), one, "Sun");
        auto& l = c.W.Registry.emplace<LightComponent>(sun);
        l.Kind = LightComponent::Type::Directional;
        l.Intensity = 6.0f;
        l.Shadow.Enabled = true;
        c.W.Render.Sky.TimeOfDayEnabled = false;
        // Still clouds, no cloud shadows: the off / on pairs differ only in the pose.
        c.W.Render.Sky.CloudWindSpeed = 0.0f;
        c.W.Render.Sky.CloudShadows = false;
        g_S->Body = c.A.InstantiateModel(ProjectPaths::Resolve(kBody));
        if (!g_S->Body) { Fail(std::string("could not load ") + kBody); return; }
        const entt::entity body = c.W.CreateModelEntity(g_S->Body, zero, zero, one, "Quantum");
        if (auto* rc = c.W.Registry.try_get<RenderableComponent>(body); rc && c.W.ModelOf(*rc)) {
            MaterialSlots slots = c.W.MaterialsOf(*rc);
            c.A.ApplyMaterialRemap(*c.W.ModelOf(*rc), slots);
            c.W.SetMaterials(*rc, std::move(slots));
        }
        g_S->Body->PosedBounds(g_S->BoundsMin, g_S->BoundsMax);
        g_S->Floor = c.W.CreateModelEntity(c.A.CreatePrimitive("plane"), zero, zero, glm::vec3(8, 1, 8), "Floor");
        g_S->Target = c.W.CreateModelEntity(c.A.CreatePrimitive("sphere"), glm::vec3(0, -10, 0), zero, glm::vec3(0.08f), "Target");
        c.E.SetShadingModeIndex(0); // Shaded
        c.E.SetShowGrid(false);

        // The runtime: the body's skeleton, a one-state graph, a one-key clip, the Quantum helper rules.
        State& s = *g_S;
        s.Skel = s.Body->MakeSkeleton();
        std::string err;
        if (!s.Graph.FromJson(kGraph, &err)) { Fail("graph: " + err); return; }
        auto clip = std::make_unique<Anim::KeyedPoseClip>();
        clip->M.Length = 1.0f;
        clip->M.Loop = true;
        clip->M.Finalize();
        s.Clip = clip.get();
        SetClipPose(s.Skel.Bind);
        s.Clips.Add("pose", std::move(clip));
        if (!s.Helpers.LoadFile(ProjectPaths::Resolve(kHelpers), &err)) { Fail("helpers: " + err); return; }
        s.Helpers.Bind(s.Skel, &s.Problems);
        s.Character = std::make_unique<Anim::AnimCharacter>();
        if (!s.Character->Init(s.Skel, s.Graph, s.Clips, &s.Helpers, &s.Problems)) { Fail("the character didn't initialise"); return; }
    });
}

Step NoProblems() {
    return Expect("the rig binds: no missing bones, clips or rules", [](Ctx&) {
        if (Absent()) return std::string();
        std::string out;
        for (const std::string& p : g_S->Problems) out += p + "; ";
        if (!g_S->Character->LeftArm.Valid()) out += "no left arm chain; ";
        if (!g_S->Character->Feet.Legs[0].Valid() || !g_S->Character->Feet.Legs[1].Valid()) out += "no leg chains; ";
        return out;
    });
}

void Cleanup(Ctx& c) {
    g_S.reset();
    c.E.SetShowGrid(true);
}

// ---------------------------------------------------------------- (a) left-hand IK
// Model space = world here (the body sits at the origin unrotated); the left side is +X, the face +Z.
const glm::vec3 kReach[3] = {{0.15f, 1.25f, 0.40f}, {0.36f, 1.45f, 0.25f}, {0.0f, 1.12f, 0.30f}};

Step ReachTo(int k) {
    return Do("the left hand to target " + std::to_string(k + 1), [k](Ctx& c) {
        if (Absent()) return;
        const glm::vec3 p = kReach[k];
        c.W.Registry.get<TransformComponent>(g_S->Target).Position = p;
        // The hand's rotation: its bind rotation swung by the turn that takes the bind arm onto the line to the target.
        std::vector<glm::mat4> bind;
        Anim::LocalToModel(g_S->Skel, g_S->Skel.Bind, bind);
        const glm::vec3 shoulder = BonePos(bind, "upperarm_l"), hand = BonePos(bind, "hand_l");
        const glm::quat swing = Anim::IK::RotationBetween(glm::normalize(hand - shoulder), glm::normalize(p - shoulder));
        const glm::quat rot = swing * Anim::Rotation(bind[(size_t)g_S->Skel.Find("hand_l")]);
        Anim::AnimFrameInput in;
        in.FootIK = false;
        in.LeftHandIK = true;
        in.LeftHandTarget = glm::translate(glm::mat4(1.0f), p) * glm::mat4_cast(rot);
        Run(in, 5);
    });
}

Step HandOnTarget(int k) {
    return Expect("hand_l is on target " + std::to_string(k + 1), [k](Ctx&) {
        if (Absent()) return std::string();
        const glm::vec3 hand = BonePos(OutputGlobals(), "hand_l");
        const float d = glm::length(hand - kReach[k]);
        // On the skinned instance too: what the Scene view draws.
        glm::mat4 m(1.0f);
        g_S->Body->NodeModelTransform(g_S->Body->NodeIndex("hand_l"), m);
        const float shown = glm::length(glm::vec3(m[3]) - kReach[k]);
        if (d > 0.005f || shown > 0.005f) return "hand_l " + std::to_string(d) + " m (drawn " + std::to_string(shown) + " m) off the target";
        return std::string();
    });
}

Step ReachCamera() {
    return Do("camera on the upper body, front left", [](Ctx& c) {
        if (Absent()) return;
        const glm::vec3 centre(0.14f, 1.22f, 0.18f);
        LookAt(c.Cam, centre + glm::normalize(glm::vec3(0.6f, 0.25f, 0.8f)) * 0.95f, centre);
    });
}

// ---------------------------------------------------------------- (b) feet on a slope
constexpr float kSlopeDegrees = 20.0f; // about +Z: the ground rises toward +X, the left foot's side

float SlopeHeight(glm::vec3 p) {
    Anim::IK::GroundHit h;
    g_S->Slope.Probe(p.x, p.z, p.y, h);
    return h.Height;
}

// `grounded` false: the same pose with the foot IK off (the left foot sunk in the slope, the right in the air).
Step OnSlope(bool grounded) {
    return Do(std::string("tilt the floor 20 degrees, foot IK ") + (grounded ? "on" : "off"), [grounded](Ctx& c) {
        if (Absent()) return;
        auto& t = c.W.Registry.get<TransformComponent>(g_S->Floor);
        t.SetRotationEuler(glm::vec3(0, 0, kSlopeDegrees));
        t.Scale = glm::vec3(3, 1, 1.0f); // its front edge half a metre ahead of the toes: the slope shows as a line
        g_S->Slope.Point = glm::vec3(0.0f);
        g_S->Slope.Normal = glm::vec3(-std::sin(glm::radians(kSlopeDegrees)), std::cos(glm::radians(kSlopeDegrees)), 0.0f);
        c.W.Registry.get<TransformComponent>(g_S->Target).Position = glm::vec3(0, -10, 0);
        SetClipPose(g_S->Skel.Bind);
        g_S->Character->Feet.Reset();
        Anim::AnimFrameInput in;
        in.Ground = &g_S->Slope;
        in.FootIK = grounded;
        Run(in, 60);
        const glm::vec3 centre(0.0f, 0.4f, 0.0f);
        LookAt(c.Cam, glm::vec3(0.0f, 0.3f, 1.4f), centre);
    });
}

Step FeetOnSlope() {
    return Expect("each ankle over the slope at its rest height, the left higher, the pelvis dropped", [](Ctx&) {
        if (Absent()) return std::string();
        std::vector<glm::mat4> bind;
        Anim::LocalToModel(g_S->Skel, g_S->Skel.Bind, bind);
        const std::vector<glm::mat4> g = OutputGlobals();
        std::string out;
        float ankle[2];
        const char* feet[2] = {"foot_l", "foot_r"};
        for (int f = 0; f < 2; ++f) {
            const glm::vec3 p = BonePos(g, feet[f]);
            const float rest = BonePos(bind, feet[f]).y;
            ankle[f] = p.y;
            const float over = p.y - SlopeHeight(p);
            // A foot tilted to the slope stands its ankle a little off its flat rest height.
            if (std::fabs(over - rest) > 0.02f) out += std::string(feet[f]) + " " + std::to_string(over) + " m over the slope (rest " + std::to_string(rest) + "); ";
        }
        if (ankle[0] - ankle[1] < 0.06f) out += "the left ankle only " + std::to_string(ankle[0] - ankle[1]) + " m above the right; ";
        const float drop = g_S->Character->Feet.PelvisOffset();
        if (drop > -0.03f) out += "pelvis offset " + std::to_string(drop) + "; ";
        const float pelvis = BonePos(g, "pelvis").y - BonePos(bind, "pelvis").y;
        if (std::fabs(pelvis - drop) > 0.005f) out += "pelvis moved " + std::to_string(pelvis) + " vs offset " + std::to_string(drop) + "; ";
        // Each foot tilted toward the slope's normal (its bind up turned by up to AlignMaxDegrees).
        for (int f = 0; f < 2; ++f) {
            const int b = g_S->Skel.Find(feet[f]);
            const glm::quat turn = Anim::Rotation(g[(size_t)b]) * glm::inverse(Anim::Rotation(bind[(size_t)b]));
            const glm::vec3 up = turn * glm::vec3(0, 1, 0);
            const float deg = glm::degrees(std::acos(glm::clamp(glm::dot(up, g_S->Slope.Normal), -1.0f, 1.0f)));
            if (deg > 6.0f) out += std::string(feet[f]) + " " + std::to_string(deg) + " deg off the slope's normal; ";
        }
        return out;
    });
}

// ---------------------------------------------------------------- (c) helpers off / on
// The upper arm raised 45 degrees out to the side and the elbow bent to 120 degrees (bind is bent 39 already).
Anim::Pose BentArm() {
    Anim::Pose pose = g_S->Skel.Bind;
    TurnInModel(pose, "upperarm_l", glm::vec3(0, 0, 1), 45.0f);
    const int lower = g_S->Skel.Find("lowerarm_l");
    if (lower >= 0) pose[(size_t)lower].R = glm::angleAxis(glm::radians(-120.0f), glm::vec3(0, 0, 1));
    return pose;
}

Step ArmHelpers(bool on) {
    return Do(std::string("bend the elbow 120 degrees, helpers ") + (on ? "on" : "off"), [on](Ctx& c) {
        if (Absent()) return;
        auto& t = c.W.Registry.get<TransformComponent>(g_S->Floor);
        t.SetRotationEuler(glm::vec3(0.0f));
        t.Scale = glm::vec3(8, 1, 8);
        SetClipPose(BentArm());
        Anim::AnimFrameInput in;
        in.FootIK = false;
        in.Helpers = on;
        Run(in, 3);
    });
}

Step ElbowFlexesForward() {
    return Expect("the elbow bends 120 degrees with the forearm forward; the knee flexes the shin back", [](Ctx&) {
        if (Absent()) return std::string();
        std::string out;
        const std::vector<glm::mat4> g = OutputGlobals();
        const glm::vec3 s = BonePos(g, "upperarm_l"), e = BonePos(g, "lowerarm_l"), h = BonePos(g, "hand_l");
        const float inner = glm::degrees(std::acos(glm::clamp(glm::dot(glm::normalize(s - e), glm::normalize(h - e)), -1.0f, 1.0f)));
        if (std::fabs(inner - 60.0f) > 3.0f) out += "elbow inner angle " + std::to_string(inner) + "; ";
        if (h.z - e.z < 0.1f) out += "the forearm isn't forward (" + std::to_string(h.z - e.z) + "); ";
        // The rules' sign (more negative about the joint's local Z is flexion) holds for the knee too: the shin swings back.
        Anim::Pose knee = g_S->Skel.Bind;
        const int calf = g_S->Skel.Find("calf_l");
        knee[(size_t)calf].R = glm::angleAxis(glm::radians(-60.0f), glm::vec3(0, 0, 1));
        std::vector<glm::mat4> kg;
        Anim::LocalToModel(g_S->Skel, knee, kg);
        if (BonePos(kg, "foot_l").z - BonePos(kg, "calf_l").z > -0.2f) out += "knee flexion doesn't swing the shin back; ";
        return out;
    });
}

Step HelpersMoveOnlyHelpers() {
    return Expect("the helpers moved, and only helper bones", [](Ctx&) {
        if (Absent()) return std::string();
        Anim::Pose off = g_S->Character->Output(); // helpers on (the last run)
        Anim::Pose raw = BentArm();
        const std::vector<int>& covered = g_S->Helpers.Covered();
        std::string out;
        int moved = 0;
        for (size_t i = 0; i < raw.size(); ++i) {
            const bool helper = std::binary_search(covered.begin(), covered.end(), (int)i);
            const float dq = 1.0f - std::fabs(glm::dot(off[i].R, raw[i].R));
            const float dt = glm::length(off[i].T - raw[i].T);
            if (!helper && (dq > 1e-5f || dt > 1e-4f)) out += g_S->Skel.Names[i] + " (not a helper) moved; ";
            if (helper && (dq > 1e-5f || dt > 1e-4f)) ++moved;
        }
        if (moved < 6) out += "only " + std::to_string(moved) + " helper bones moved";
        return out;
    });
}

Step CloseOn(const char* bone, glm::vec3 from, float distance) {
    return Do(std::string("camera close on ") + bone, [bone, from, distance](Ctx& c) {
        if (Absent()) return;
        const glm::vec3 p = BonePos(OutputGlobals(), bone);
        LookAt(c.Cam, p + glm::normalize(from) * distance, p);
    });
}

// The elbow from outside and from the front above (its inside, where it would pinch), the shoulder from above behind
// (the forearm is across the front).
const glm::vec3 kElbowView(0.55f, 0.1f, 0.85f), kElbowInsideView(-0.3f, 0.7f, 0.9f), kShoulderView(0.55f, 0.75f, -0.35f);

void Register() {
    Add("animruntime: left-hand IK reaches a target sphere at three places", {
        FreshScene(), Wait(2),
        Scene(), NoProblems(),
        ChromeUi::BringToFront(EditorPanels::Scene), Wait(6), NoGlide(),
        ReachCamera(),
        ReachTo(0), Wait(3), HandOnTarget(0), CleanShot("target 1", {kScene}),
        ReachTo(1), Wait(3), HandOnTarget(1), CleanShot("target 2", {kScene}),
        ReachTo(2), Wait(3), HandOnTarget(2), CleanShot("target 3", {kScene}),
    }, Cleanup);

    Add("animruntime: feet grounded on a tilted plane, pelvis dropped", {
        FreshScene(), Wait(2),
        Scene(), NoProblems(),
        ChromeUi::BringToFront(EditorPanels::Scene), Wait(6), NoGlide(),
        OnSlope(false), Wait(3), CleanShot("slope foot ik off", {kScene}),
        OnSlope(true), Wait(3), FeetOnSlope(), CleanShot("slope foot ik on", {kScene}),
        Do("camera low and close on the feet", [](Ctx& c) {
            if (Absent()) return;
            const glm::vec3 centre(0.0f, 0.05f, 0.05f);
            LookAt(c.Cam, glm::vec3(0.05f, 0.18f, 0.75f), centre);
        }), Wait(2),
        CleanShot("slope feet close", {kScene}),
    }, Cleanup);

    Add("animruntime: helper bones off and on, elbow bent 120 degrees", {
        FreshScene(), Wait(2),
        Scene(), NoProblems(),
        ChromeUi::BringToFront(EditorPanels::Scene), Wait(6), NoGlide(),
        ArmHelpers(false), Wait(2), ElbowFlexesForward(),
        CloseOn("lowerarm_l", kElbowView, 0.32f), Wait(2), CleanShot("elbow helpers off", {kScene}),
        CloseOn("lowerarm_l", kElbowInsideView, 0.32f), Wait(2), CleanShot("elbow inside helpers off", {kScene}),
        CloseOn("upperarm_l", kShoulderView, 0.38f), Wait(2), CleanShot("shoulder helpers off", {kScene}),
        ArmHelpers(true), Wait(2), HelpersMoveOnlyHelpers(),
        CloseOn("lowerarm_l", kElbowView, 0.32f), Wait(2), CleanShot("elbow helpers on", {kScene}),
        CloseOn("lowerarm_l", kElbowInsideView, 0.32f), Wait(2), CleanShot("elbow inside helpers on", {kScene}),
        CloseOn("upperarm_l", kShoulderView, 0.38f), Wait(2), CleanShot("shoulder helpers on", {kScene}),
    }, Cleanup);
}

} // namespace smoke_animruntime

void RegisterAnimRuntimeEditorTests() { smoke_animruntime::Register(); }
