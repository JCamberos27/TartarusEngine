// Editor smoke suite: Skinning. Included by src/Tests/EditorUiTests.cpp inside its anonymous namespace
// (see README.md in this folder).
//
// A skinned character in the Scene view: the Quantum body at its bind pose, then with one bone turned
// (upperarm_l, 45 degrees) so the arm must deform on the GPU and its shadow with it, then the debug
// skeleton overlay. Shots land in the editor-test-shots folder for a person to look at; the checks
// assert what can be asserted without eyes (the model is skinned, the bone exists, the hand moved,
// the posed bounds grew to hold it). The character is an asset CI doesn't have: without it the test
// passes having checked nothing.

namespace smoke_skinning {

const char* kBody = "assets/Characters/Quantum/Models/European/Quantum_Body_Full.fbx";

struct State {
    bool Absent = false;
    std::shared_ptr<Model> Body;
    glm::vec3 HandBind{0.0f};
    glm::vec3 BoundsMin{0.0f}, BoundsMax{0.0f};
};
std::shared_ptr<State> g_S;

glm::vec3 NodePosition(const Model& m, const char* name) {
    glm::mat4 t(1.0f);
    m.NodeModelTransform(m.NodeIndex(name), t);
    return glm::vec3(t[3]);
}

// Looks at `target` from `eye` (the editor camera's yaw / pitch convention: yaw -90 looks down -Z).
void LookAt(Camera& cam, glm::vec3 eye, glm::vec3 target) {
    const glm::vec3 d = glm::normalize(target - eye);
    cam.Orthographic = false;
    cam.Position = eye;
    cam.Pitch = glm::degrees(std::asin(glm::clamp(d.y, -1.0f, 1.0f)));
    cam.Yaw = glm::degrees(std::atan2(d.z, d.x));
}

Step Scene() {
    return Do("a sun, a floor and the Quantum body", [](Ctx& c) {
        g_S = std::make_shared<State>();
        if (!std::filesystem::exists(std::filesystem::u8path(ProjectPaths::Resolve(kBody)))) { g_S->Absent = true; return; }
        // FreshScene's two point lights sit at the origin, inside the body: off.
        for (const char* n : {"Beta", "Gamma"}) c.W.Registry.get<LightComponent>(ByName(c.W, n)).Intensity = 0.0f;
        const glm::vec3 zero(0.0f), one(1.0f);
        const entt::entity sun = c.W.CreateEmptyEntity(glm::vec3(0, 8, 0), glm::vec3(-55, -45, 0), one, "Sun");
        auto& l = c.W.Registry.emplace<LightComponent>(sun);
        l.Kind = LightComponent::Type::Directional;
        l.Intensity = 6.0f;
        l.Shadow.Enabled = true;
        c.W.Render.Sky.TimeOfDayEnabled = false; // the sun follows the light above, not the clock
        g_S->Body = c.A.InstantiateModel(ProjectPaths::Resolve(kBody));
        if (!g_S->Body) { Fail(std::string("could not load ") + kBody); return; }
        const entt::entity body = c.W.CreateModelEntity(g_S->Body, zero, zero, one, "Quantum");
        // The body's .meta maps its Unreal material slots to the Quantum .mat files, as a drag-drop does.
        if (auto* rc = c.W.Registry.try_get<RenderableComponent>(body); rc && c.W.ModelOf(*rc)) {
            MaterialSlots slots = c.W.MaterialsOf(*rc);
            c.A.ApplyMaterialRemap(*c.W.ModelOf(*rc), slots);
            c.W.SetMaterials(*rc, std::move(slots));
        }
        g_S->Body->PosedBounds(g_S->BoundsMin, g_S->BoundsMax);
        c.W.CreateModelEntity(c.A.CreatePrimitive("plane"), glm::vec3(0, g_S->BoundsMin.y, 0), zero, glm::vec3(8, 1, 8), "Floor");
        c.E.SetShadingModeIndex(0); // Shaded
        c.E.SetShowGrid(false);
        const glm::vec3 lo = g_S->BoundsMin, hi = g_S->BoundsMax;
        const glm::vec3 centre = (lo + hi) * 0.5f;
        const float h = hi.y - lo.y;
        LookAt(c.Cam, centre + glm::vec3(0.45f, 0.35f, 0.95f) * h, centre);
    });
}
bool Absent() { return !g_S || g_S->Absent; }

void Register() {
    Add("skinning: Quantum body at bind pose, upperarm_l turned 45 degrees, skeleton overlay", {
        FreshScene(), Wait(2),
        Scene(),
        ChromeUi::BringToFront(EditorPanels::Scene), Wait(10),
        Expect("the body is skinned, with upperarm_l and hand_l", [](Ctx&) {
            if (Absent()) return std::string();
            const Model& m = *g_S->Body;
            if (!m.IsSkinned()) return std::string("not skinned");
            if (m.NodeIndex("upperarm_l") < 0 || m.NodeIndex("hand_l") < 0) return std::string("no upperarm_l / hand_l");
            g_S->HandBind = NodePosition(m, "hand_l");
            return std::string();
        }),
        CleanShot("bind", {kScene}),
        Do("turn upperarm_l 45 degrees", [](Ctx&) {
            if (Absent()) return;
            Model& m = *g_S->Body;
            const int node = m.NodeIndex("upperarm_l");
            // 45 degrees about the model's forward axis (+Z, toward the camera), expressed in the bone's own frame:
            // the arm swings up in the picture plane instead of twisting about its length.
            glm::mat4 g(1.0f);
            m.NodeModelTransform(node, g);
            const glm::vec3 axis = glm::normalize(glm::inverse(glm::mat3(g)) * glm::vec3(0, 0, 1));
            LocalTRS t = m.LocalPose()[node];
            t.R = glm::normalize(t.R * glm::angleAxis(glm::radians(45.0f), axis));
            m.SetNodeLocal(node, t);
        }), Wait(4),
        Expect("the hand moved and the posed bounds still hold it", [](Ctx&) {
            if (Absent()) return std::string();
            const Model& m = *g_S->Body;
            const glm::vec3 hand = NodePosition(m, "hand_l");
            const float moved = glm::length(hand - g_S->HandBind);
            const float h = g_S->BoundsMax.y - g_S->BoundsMin.y;
            if (moved < 0.05f * h) return "hand_l moved only " + std::to_string(moved);
            glm::vec3 lo, hi;
            m.PosedBounds(lo, hi);
            if (glm::any(glm::lessThan(hand, lo)) || glm::any(glm::greaterThan(hand, hi))) return std::string("hand_l outside the posed bounds");
            return std::string();
        }),
        CleanShot("posed", {kScene}),
        Do("show the skeleton", [](Ctx&) { if (!Absent()) g_S->Body->SetShowSkeleton(true); }), Wait(3),
        Shot("skeleton", {kScene}),
        Do("hide the skeleton", [](Ctx&) { if (!Absent()) g_S->Body->SetShowSkeleton(false); }),
    }, [](Ctx& c) {
        if (g_S && g_S->Body) g_S->Body->SetShowSkeleton(false);
        g_S.reset();
        c.E.SetShowGrid(true);
    });
}

} // namespace smoke_skinning

void RegisterSkinningEditorTests() { smoke_skinning::Register(); }
