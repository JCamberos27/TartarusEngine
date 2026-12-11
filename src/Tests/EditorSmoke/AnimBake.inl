// Editor smoke suite: AnimBake. Included by src/Tests/EditorUiTests.cpp inside its anonymous namespace
// (see README.md in this folder).
//
// Baked library clips (--bake-anims) on the Quantum body in the Scene view: the Mobility walk loop at four phases and
// the Rifle Pro reload at three, from the side, then each with the debug skeleton. The checks assert what can be
// asserted without eyes (the clips read and bind to the body's bones, the lower foot is on the floor through the walk,
// the gun bone stays in the right hand through the reload). The body and the library are not in git (licensed data,
// rebuilt by the bake): without them the test passes having checked nothing.

namespace smoke_animbake {

const char* kBody = "assets/Characters/Quantum/Models/European/Quantum_Body_Full.fbx";
const char* kWalk = "assets/Animations/Library/MOB/MOB_StandRelaxed_Walk_F_Loop.tanim";
const char* kReload = "assets/Animations/Library/RFL/RFL_StandAim_Static_N_Reload.tanim";

struct Clip {
    AnimationClip Anim;
    std::vector<int> Bind;
    float Length = 0.0f;
};

struct State {
    bool Absent = false;
    std::shared_ptr<Model> Body;
    std::vector<LocalTRS> BindPose;
    Clip Walk, Reload;
    float FloorY = 0.0f, Height = 1.8f;
    float WorstLowFoot = 0.0f;   // the lower foot's highest point above the floor over the walk's phases (m)
    float WorstGunOffset = 0.0f; // ik_hand_gun's furthest from hand_r over the reload's phases (m)
};
std::shared_ptr<State> g_S;

bool Absent() { return !g_S || g_S->Absent; }

bool LoadClip(const char* rel, const Model& m, Clip& out, std::string& err) {
    BakedClip bc;
    if (!ReadBakedClip(ProjectPaths::Resolve(rel), bc, err)) return false;
    out.Anim = BakedClipToAnimation(bc);
    out.Length = out.Anim.LengthSeconds();
    std::vector<std::string> names((size_t)m.NodeCount());
    for (int i = 0; i < m.NodeCount(); ++i) names[(size_t)i] = m.NodeName(i);
    out.Bind = BindClipToNodes(out.Anim, names);
    int bound = 0;
    for (int b : out.Bind) bound += b >= 0 ? 1 : 0;
    if (bound < (int)out.Anim.Channels.size()) {
        err = std::string(rel) + ": only " + std::to_string(bound) + " of " + std::to_string(out.Anim.Channels.size()) +
              " channels bound to the body's nodes";
        return false;
    }
    return true;
}

void Pose(const Clip& clip, float fraction) {
    std::vector<LocalTRS> pose;
    SampleClipPose(clip.Anim, clip.Bind, fraction * clip.Length, AnimationWrapMode::Loop, g_S->BindPose, pose);
    g_S->Body->SetLocalPose(pose);
}

glm::vec3 At(const char* node) {
    glm::mat4 t(1.0f);
    g_S->Body->NodeTransform(node, t);
    return glm::vec3(t[3]);
}

// From the body's left side (it faces +Z, its left is +X), level with the hips.
void SideView(Camera& cam) {
    const glm::vec3 centre(0.0f, g_S->FloorY + 0.5f * g_S->Height, 0.0f);
    smoke_skinning::LookAt(cam, centre + glm::vec3(1.35f * g_S->Height, 0.0f, 0.0f), centre);
}

Step Scene() {
    return Do("a sun, a floor, the Quantum body and two baked clips", [](Ctx& c) {
        g_S = std::make_shared<State>();
        for (const char* f : {kBody, kWalk, kReload})
            if (!std::filesystem::exists(std::filesystem::u8path(ProjectPaths::Resolve(f)))) { g_S->Absent = true; return; }
        for (const char* n : {"Beta", "Gamma"}) c.W.Registry.get<LightComponent>(ByName(c.W, n)).Intensity = 0.0f;
        const glm::vec3 zero(0.0f), one(1.0f);
        const entt::entity sun = c.W.CreateEmptyEntity(glm::vec3(0, 8, 0), glm::vec3(-50, 60, 0), one, "Sun");
        auto& l = c.W.Registry.emplace<LightComponent>(sun);
        l.Kind = LightComponent::Type::Directional;
        l.Intensity = 6.0f;
        l.Shadow.Enabled = true;
        c.W.Render.Sky.TimeOfDayEnabled = false;
        g_S->Body = c.A.InstantiateModel(ProjectPaths::Resolve(kBody));
        if (!g_S->Body) { Fail(std::string("could not load ") + kBody); return; }
        const entt::entity body = c.W.CreateModelEntity(g_S->Body, zero, zero, one, "Quantum");
        if (auto* rc = c.W.Registry.try_get<RenderableComponent>(body); rc && c.W.ModelOf(*rc)) {
            MaterialSlots slots = c.W.MaterialsOf(*rc);
            c.A.ApplyMaterialRemap(*c.W.ModelOf(*rc), slots);
            c.W.SetMaterials(*rc, std::move(slots));
        }
        g_S->Body->BindLocalPose(g_S->BindPose);
        glm::vec3 lo, hi;
        g_S->Body->PosedBounds(lo, hi);
        g_S->FloorY = lo.y;
        g_S->Height = hi.y - lo.y;
        std::string err;
        if (!LoadClip(kWalk, *g_S->Body, g_S->Walk, err) || !LoadClip(kReload, *g_S->Body, g_S->Reload, err)) {
            Fail(err);
            return;
        }
        c.W.CreateModelEntity(c.A.CreatePrimitive("plane"), glm::vec3(0, g_S->FloorY, 0), zero, glm::vec3(8, 1, 8), "Floor");
        c.E.SetShadingModeIndex(0); // Shaded
        c.E.SetShowGrid(false);
        SideView(c.Cam);
    });
}

// The lowest point of a foot: the lower of its ankle and ball joints, less their bind height (the joints sit above
// the sole).
float FootAboveFloor(const char* foot, const char* ball, float footBind, float ballBind) {
    return std::min(At(foot).y - footBind, At(ball).y - ballBind);
}

std::vector<Step> WalkPhase(int i) {
    const float f = 0.25f * (float)i;
    const std::string name = "walk_" + std::to_string(i * 25);
    return {
        Do("walk at " + std::to_string(i * 25) + "%", [f](Ctx&) {
            if (Absent()) return;
            g_S->Body->ResetPose();
            const float fl = At("foot_l").y, bl = At("ball_l").y, fr = At("foot_r").y, br = At("ball_r").y;
            Pose(g_S->Walk, f);
            const float low = std::min(FootAboveFloor("foot_l", "ball_l", fl, bl), FootAboveFloor("foot_r", "ball_r", fr, br));
            g_S->WorstLowFoot = std::max(g_S->WorstLowFoot, std::fabs(low));
        }), Wait(4),
        CleanShot(name, {kScene}),
    };
}

std::vector<Step> ReloadPhase(int i) {
    const float f = 0.3f * (float)i;
    const std::string name = "reload_" + std::to_string(i * 30);
    return {
        Do("reload at " + std::to_string(i * 30) + "%", [f](Ctx&) {
            if (Absent()) return;
            Pose(g_S->Reload, f);
            g_S->WorstGunOffset = std::max(g_S->WorstGunOffset, glm::length(At("ik_hand_gun") - At("hand_r")));
        }), Wait(4),
        CleanShot(name, {kScene}),
    };
}

void Register() {
    std::vector<Step> steps = {FreshScene(), Wait(2), Scene(), ChromeUi::BringToFront(EditorPanels::Scene), Wait(10)};
    for (int i = 0; i < 4; ++i)
        for (Step& s : WalkPhase(i)) steps.push_back(std::move(s));
    steps.push_back(Expect("the lower foot stays on the floor through the walk", [](Ctx&) {
        if (Absent()) return std::string();
        if (g_S->WorstLowFoot > 0.03f) return "the lower foot is " + std::to_string(g_S->WorstLowFoot * 100.0f) + " cm off the floor";
        return std::string();
    }));
    steps.push_back(Do("walk at 25% with the skeleton", [](Ctx&) {
        if (Absent()) return;
        Pose(g_S->Walk, 0.25f);
        g_S->Body->SetShowSkeleton(true);
    }));
    steps.push_back(Wait(3));
    steps.push_back(Shot("walk_25_skeleton", {kScene}));
    steps.push_back(Do("hide the skeleton", [](Ctx&) { if (!Absent()) g_S->Body->SetShowSkeleton(false); }));
    for (int i = 0; i < 3; ++i)
        for (Step& s : ReloadPhase(i)) steps.push_back(std::move(s));
    steps.push_back(Expect("the gun bone stays in the right hand through the reload", [](Ctx&) {
        if (Absent()) return std::string();
        if (g_S->WorstGunOffset > 0.25f) return "ik_hand_gun is " + std::to_string(g_S->WorstGunOffset) + " m from hand_r";
        return std::string();
    }));
    steps.push_back(Do("reload at 30% with the skeleton", [](Ctx&) {
        if (Absent()) return;
        Pose(g_S->Reload, 0.3f);
        g_S->Body->SetShowSkeleton(true);
    }));
    steps.push_back(Wait(3));
    steps.push_back(Shot("reload_30_skeleton", {kScene}));
    steps.push_back(Do("hide the skeleton", [](Ctx&) { if (!Absent()) g_S->Body->SetShowSkeleton(false); }));
    Add("animbake: baked walk loop and reload on the Quantum body, side view, skeleton overlay", std::move(steps), [](Ctx& c) {
        if (g_S && g_S->Body) {
            g_S->Body->SetShowSkeleton(false);
            g_S->Body->ResetPose();
        }
        g_S.reset();
        c.E.SetShowGrid(true);
    });
}

} // namespace smoke_animbake

void RegisterAnimBakeEditorTests() { smoke_animbake::Register(); }
