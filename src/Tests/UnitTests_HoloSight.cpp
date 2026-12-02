#include "UnitTestSupport.h"
#include "../Game/HoloSight.h"
#include "../Game/World.h"
#include "../Game/Components.h"
#include "../Game/SceneSerializer.h"
#include "../Renderer/HoloSightMath.h"
#include "../Core/InputMap.h"
#include "AssetLibrary.h"
#include "WeaponPrefab.h"
#include <GLFW/glfw3.h>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <json.hpp>

// The HS-1 holographic sight's reticle (HoloSight.shader / HoloSightMath.h) and its component (HoloSight.h). The
// GPU side - the shader rendering a test window - is the smoke_holo_sight scene's check (SmokeChecks::HoloSight).

namespace {

using namespace HoloSightMath;

bool Near(float a, float b, float tol) { return std::abs(a - b) <= tol; }

// The brightness steps: log-spaced from Min to Max, the dimmest ones night-vision settings, clamped at both ends.
void HoloSightBrightnessSteps() {
    HoloSightComponent c;
    CHECK(Near(HoloSight::SettingBrightness(c, 1), c.MinBrightness, 1e-7f));
    CHECK(Near(HoloSight::SettingBrightness(c, c.Steps), c.MaxBrightness, 1e-3f));
    const float ratio = HoloSight::SettingBrightness(c, 2) / HoloSight::SettingBrightness(c, 1);
    CHECK(ratio > 2.0f && ratio < 4.0f); // about 1.4 stops a press across 16 stops in 12 steps
    for (int s = 2; s <= c.Steps; ++s) // the same number of stops each press
        CHECK(Near(HoloSight::SettingBrightness(c, s) / HoloSight::SettingBrightness(c, s - 1), ratio, ratio * 1e-3f));
    for (int s = 1; s <= c.Steps; ++s) CHECK(HoloSight::IsNightVisionSetting(c, s) == (s <= c.NightVisionSteps));
    // Night vision is really dim: well below a day setting, under a hundredth of the default.
    CHECK(HoloSight::SettingBrightness(c, c.NightVisionSteps) < HoloSight::SettingBrightness(c, HoloSightComponent{}.Setting) * 0.01f);
    CHECK(HoloSight::ClampSetting(c, 0) == 1 && HoloSight::ClampSetting(c, 99) == c.Steps);
    CHECK(HoloSight::SettingBrightness(c, -5) == HoloSight::SettingBrightness(c, 1));
    HoloSightComponent one;
    one.Steps = 1;
    CHECK(HoloSight::SettingBrightness(one, 1) == one.MaxBrightness);
}

// The reticle: a 68 MOA ring and a 1 MOA dot, sized in angle, crisp when a pixel is small.
void HoloSightReticleShape() {
    const Reticle r; // 68 MOA ring, 1 MOA line, 1 MOA dot
    const float px = 0.1f; // ADS-like: a tenth of a MOA a pixel
    CHECK(Near(Coverage(r, 0.0f, px), 1.0f, 1e-4f));  // the dot's centre
    CHECK(Near(Coverage(r, 34.0f, px), 1.0f, 1e-4f)); // on the ring
    CHECK(Coverage(r, 20.0f, px) == 0.0f);            // between ring and dot: clear
    CHECK(Coverage(r, 40.0f, px) == 0.0f);            // outside the ring
    CHECK(Near(Coverage(r, 34.5f, px), 0.5f, 0.02f)); // the ring's edge: half a pixel covered
    CHECK(Near(Coverage(r, 0.5f, px), 0.5f, 0.02f));  // the dot's edge
    CHECK(Coverage(r, 1.0f, px) == 0.0f);
}

// No shimmer: a reticle line or the dot keeps the same total light wherever it lands on the pixel grid, and whatever
// a pixel's angular size (a 1 MOA dot at ~3 MOA a pixel at the hip, ~0.3 MOA when aiming).
void HoloSightReticleNoShimmer() {
    for (float px : {0.25f, 1.0f, 3.0f, 8.0f}) {
        // A line (1D): the sum over a row of pixels, for sub-pixel shifts.
        float lo = 1e9f, hi = 0.0f;
        for (int k = 0; k < 16; ++k) {
            const float shift = (float)k / 16.0f * px;
            float sum = 0.0f;
            for (int i = -400; i <= 400; ++i) sum += LineCoverage((float)i * px + shift, 0.5f, px) * px;
            lo = std::min(lo, sum);
            hi = std::max(hi, sum);
        }
        CHECK(Near(lo, 1.0f, 0.02f) && Near(hi, 1.0f, 0.02f)); // the line's width, 1 MOA, at every shift
        // The dot (2D): the sum over a patch of pixels.
        lo = 1e9f; hi = 0.0f;
        for (int k = 0; k < 9; ++k) {
            const glm::vec2 shift = glm::vec2((float)(k % 3), (float)(k / 3)) / 3.0f * px;
            float sum = 0.0f;
            for (int y = -12; y <= 12; ++y)
                for (int x = -12; x <= 12; ++x)
                    sum += DotCoverage(glm::length(glm::vec2((float)x, (float)y) * px + shift), 0.5f, px) * px * px;
            lo = std::min(lo, sum);
            hi = std::max(hi, sum);
        }
        const float area = 3.14159265f * 0.25f; // a 1 MOA disc
        CHECK(hi / lo < 1.03f);                  // steady as it moves
        CHECK(lo > area * 0.85f && hi < area * 1.15f);
    }
}

// Parallax-free: the reticle is a direction, not a point on the glass. As the eye moves across the window the reticle
// stays on the sight line; a target 100 m down that line stays under it within the eye's own shift (1.5 cm at 100 m
// is half a MOA, the physics of any sight), and a target at infinity exactly.
void HoloSightParallaxFree() {
    const glm::vec3 window(0.0f, 0.0f, -0.12f); // the window 12 cm ahead of the centred eye
    const glm::vec3 axis = glm::normalize(glm::vec3(0.002f, -0.001f, -1.0f));
    const glm::vec3 target = window + axis * 100.0f;
    for (glm::vec3 eye : {glm::vec3(0.0f), glm::vec3(0.015f, 0.0f, 0.0f), glm::vec3(-0.015f, 0.0f, 0.0f),
                          glm::vec3(0.0f, 0.012f, 0.0f), glm::vec3(0.01f, -0.01f, 0.03f)}) {
        // Where the eye sees the reticle's centre: looking along the sight line itself.
        const Offset centre = AngularOffset(axis, axis);
        CHECK(centre.Moa() < 1e-3f);
        // The target, seen from this eye, sits within the eye's offset of it.
        const Offset onTarget = AngularOffset(target - eye, axis);
        const float shift = glm::length(glm::cross(eye - window, axis)); // the eye's offset across the sight line
        CHECK(onTarget.Moa() <= shift / 100.0f * kMoaPerRadian + 0.01f);
        CHECK(onTarget.Moa() < 0.6f);
        // A target at infinity: exactly under it.
        CHECK(AngularOffset(axis * 1e6f - eye, axis).Moa() < 1e-2f);
        // The point of the window the eye looks through to see the centre moves with the eye: it is not painted on.
        auto hitFrom = [&](glm::vec3 e) { return e + axis * ((window.z - e.z) / axis.z); };
        if (eye.z == 0.0f) CHECK(glm::length((hitFrom(eye) - hitFrom(glm::vec3(0.0f))) - eye) < 1e-5f);
    }
    // Only looking down the sight: from the muzzle end (or square across) there is no reticle.
    CHECK(AngularOffset(-axis, axis).Along < 0.0f);
    CHECK(AngularOffset(glm::vec3(1, 0, 0), axis).Moa() > 1000.0f);
}

// The view model draws at its own FOV. The reticle is measured through the same stretch the world's projection puts
// on it, so the ring is 68 MOA of the world (not of the view model) and its centre lands on the world point the
// sight line covers - the projection of the same stretched line FirstPersonPresentation aims along.
void HoloSightViewModelStretch() {
    const float worldFov = glm::radians(70.0f), vmFov = glm::radians(50.0f);
    const float k = std::tan(worldFov * 0.5f) / std::tan(vmFov * 0.5f);
    const glm::mat4 Pw = glm::perspective(worldFov, 16.0f / 9.0f, 0.05f, 500.0f);
    const glm::mat4 Pvm = glm::perspective(vmFov, 16.0f / 9.0f, 0.05f, 500.0f);
    CHECK(Near(Pvm[1][1] / Pw[1][1], k, 1e-4f)); // what SceneViewPass hands the shader
    const glm::vec3 a = glm::normalize(glm::vec3(0.03f, -0.02f, -1.0f)); // the sight line in view space (hip, off centre)
    auto ndc = [](const glm::mat4& P, glm::vec3 v) { const glm::vec4 c = P * glm::vec4(v, 1.0f); return glm::vec2(c) / c.w; };
    // The reticle's centre: the view-model fragment whose (stretched) ray is the (stretched) line.
    const glm::vec2 centre = ndc(Pvm, a);
    // The world point the stretched line points at, through the world projection: the same place on screen.
    CHECK(glm::length(ndc(Pw, Seen(a, k) * 100.0f) - centre) < 1e-4f);
    // The ring: a view-model fragment 34 MOA of the world from that point (world projection) reads 34 MOA.
    const glm::vec3 aw = glm::normalize(Seen(a, k));
    const glm::vec3 side = glm::normalize(glm::cross(aw, glm::vec3(0, 1, 0)));
    const glm::vec3 worldRay = glm::mat3(glm::rotate(glm::mat4(1.0f), 34.0f / kMoaPerRadian, side)) * aw;
    const glm::vec2 screen = ndc(Pw, worldRay);
    // The view-model fragment at that pixel: un-project through the view model's projection.
    const glm::vec4 vmClip = glm::inverse(Pvm) * glm::vec4(screen, 0.5f, 1.0f);
    const glm::vec3 vmRay = glm::vec3(vmClip) / vmClip.w;
    CHECK(Near(AngularOffset(Seen(vmRay, k), Seen(a, k)).Moa(), 34.0f, 0.05f));
    // Without the stretch it would read the view model's angle: the ring k times too small on screen.
    CHECK(std::abs(AngularOffset(vmRay, a).Moa() - 34.0f) > 5.0f);
}

// The component: registered, saved and loaded; Update resolves the sight line from the enclosing Optic Attachment's
// Aim Point (its -Z in the glass's own frame) and the brightness from the step; off = no reticle.
void HoloSightComponentUpdate() {
    UnitTestSupport::EnsureEngineComponents();
    HoloSight::ResetPlayerSetting();
    World world;
    auto weapon = world.CreateEmptyEntity({1, 2, 3}, {0, 30, 0}, {1, 1, 1}, "Weapon");
    auto optic = world.CreateEmptyEntity({0, 0.07f, 0.1f}, {0, 0, 0}, {1, 1, 1}, "HS-1");
    world.AttachChildRaw(optic, weapon);
    world.Registry.emplace<OpticAttachmentComponent>(optic).AimPoint = "Aim Point";
    auto aim = world.CreateEmptyEntity({0, 0.02f, 0}, {0, 0, 0}, {1, 1, 1}, "Aim Point");
    world.AttachChildRaw(aim, optic);
    // The aim point tipped a touch down and right of the glass's own frame (the weapon prefabs' aim points face +Z).
    world.Registry.get<TransformComponent>(aim).SetRotationQuaternion(
        glm::angleAxis(glm::radians(0.05f), glm::vec3(1, 0, 0)) * glm::angleAxis(glm::radians(0.3f), glm::vec3(0, 1, 0)));
    auto glass = world.CreateEmptyEntity({0, 0.03f, 0.02f}, {0, 0, 0}, {1.2f, 1.0f, 1.0f}, "HS1_Glass");
    world.AttachChildRaw(glass, optic);
    world.Registry.get<TransformComponent>(glass).SetRotationQuaternion(glm::angleAxis(glm::radians(4.0f), glm::vec3(0, 0, 1)));
    auto& c = world.Registry.emplace<HoloSightComponent>(glass);
    c.Setting = 7;
    HoloSight::Update(world);
    const auto* s = world.Registry.try_get<HoloSightDrawState>(glass);
    CHECK(s && s->HasAxis);
    if (s) {
        // The shader's sight line, mat3(uModel) * axis, is the aim point's -Z in the world.
        const glm::vec3 worldAxis = glm::normalize(glm::mat3(world.ComposeWorldTransform(glass)) * s->Axis);
        const glm::vec3 aimForward = glm::normalize(glm::vec3(world.ComposeWorldTransform(aim)[2]));
        CHECK(glm::dot(worldAxis, aimForward) > 0.999999f);
        CHECK(Near(s->Brightness, HoloSight::SettingBrightness(c, 7), 1e-6f));
    }
    // An explicit Aim Point path wins over the optic's; a camera-style one (looking down its -Z) says so.
    auto other = world.CreateEmptyEntity({0, 0, 0}, {0, 0, 0}, {1, 1, 1}, "Side");
    world.AttachChildRaw(other, glass);
    world.Registry.get<TransformComponent>(other).SetRotationQuaternion(glm::angleAxis(glm::radians(170.0f), glm::vec3(0, 1, 0)));
    c.AimPoint = "Side";
    c.AimFacing = (int)HoloSightComponent::Facing::MinusZ;
    HoloSight::Update(world);
    s = world.Registry.try_get<HoloSightDrawState>(glass);
    CHECK(s && s->HasAxis);
    if (s) CHECK(glm::dot(glm::normalize(glm::mat3(world.ComposeWorldTransform(glass)) * s->Axis),
                          -glm::normalize(glm::vec3(world.ComposeWorldTransform(other)[2]))) > 0.999999f);
    // Nothing to resolve: the material's own sight line.
    c.AimPoint = "Missing";
    c.Enabled = false;
    HoloSight::Update(world);
    s = world.Registry.try_get<HoloSightDrawState>(glass);
    CHECK(s && !s->HasAxis && s->Brightness == 0.0f);
    // The component removed: so is the draw state (the glass falls back to its material).
    world.Registry.remove<HoloSightComponent>(glass);
    HoloSight::Update(world);
    CHECK(!world.Registry.all_of<HoloSightDrawState>(glass));

    // Saved and loaded with its fields.
    using Json = nlohmann::json;
    AssetLibrary assets;
    World loaded;
    const Json e = {{"id", 0}, {"name", "Glass"},
                    {"Holo Sight", {{"Setting", 3}, {"Steps", 20}, {"Night Vision Steps", 10}, {"Max Brightness", 12.5},
                                    {"Aim Point", "../Aim Point"}, {"Aim Facing", "-Z"}}}};
    CHECK(SceneSerializer::LoadFromString(loaded, assets, Json{{"formatVersion", 4}, {"empties", Json::array({e})}}.dump()));
    auto view = loaded.Registry.view<HoloSightComponent>();
    CHECK(view.size() == 1);
    for (auto ent : view) {
        const auto& h = view.get<HoloSightComponent>(ent);
        CHECK(h.Setting == 3 && h.Steps == 20 && h.NightVisionSteps == 10 && Near(h.MaxBrightness, 12.5f, 1e-5f));
        CHECK(h.AimPoint == "../Aim Point" && h.Enabled && h.AimFacing == (int)HoloSightComponent::Facing::MinusZ);
        const std::string saved = SceneSerializer::SaveEntitiesToString(loaded, {ent});
        CHECK(saved.find("Holo Sight") != std::string::npos && saved.find("../Aim Point") != std::string::npos);
    }
}

// The ReticleBrightness action steps the player's sights (the first-person gun and its world copy) together, not an
// NPC's; the step sticks for sights built later (a weapon switch) and stops at both ends.
void HoloSightPlayerStepping() {
    HoloSight::ResetPlayerSetting();
    World world;
    auto make = [&](const char* name) {
        auto e = world.CreateEmptyEntity({0, 0, 0}, {0, 0, 0}, {1, 1, 1}, name);
        world.Registry.emplace<HoloSightComponent>(e).Setting = 10;
        return e;
    };
    auto fp = make("FP glass"), copy = make("World copy glass"), npc = make("NPC glass");
    world.Registry.emplace<ViewModelTag>(fp);
    world.Registry.emplace<HiddenFromOwnerTag>(copy);
    CHECK(HoloSight::PlayerOwned(world, fp) && HoloSight::PlayerOwned(world, copy) && !HoloSight::PlayerOwned(world, npc));
    CHECK(HoloSight::StepPlayerSights(world, -1) == 9);
    CHECK(world.Registry.get<HoloSightComponent>(fp).Setting == 9);
    CHECK(world.Registry.get<HoloSightComponent>(copy).Setting == 9);
    CHECK(world.Registry.get<HoloSightComponent>(npc).Setting == 10);
    for (int i = 0; i < 30; ++i) HoloSight::StepPlayerSights(world, -1);
    CHECK(HoloSight::PlayerSetting() == 1 && world.Registry.get<HoloSightComponent>(fp).Setting == 1);
    CHECK(HoloSight::StepPlayerSights(world, +1) == 2);
    // A sight built afresh (the next weapon) takes the player's step on the next Update.
    auto fresh = make("Next weapon glass");
    world.Registry.emplace<OwnerViewOnlyTag>(fresh);
    HoloSight::Update(world);
    CHECK(world.Registry.get<HoloSightComponent>(fresh).Setting == 2);
    CHECK(world.Registry.get<HoloSightComponent>(npc).Setting == 10);
    // No player sight: nothing to step.
    World empty;
    CHECK(HoloSight::StepPlayerSights(empty, 1) == 0);
    HoloSight::ResetPlayerSetting();
    CHECK(HoloSight::PlayerSetting() == 0);
}

// The input action: N brighter, M dimmer, and no other default action uses either key.
void HoloSightInputAction() {
    const auto defaults = InputMap::Defaults();
    int found = 0;
    for (const InputMap::Action& a : defaults) {
        if (a.Name == "ReticleBrightness") {
            ++found;
            CHECK(a.Positive == GLFW_KEY_N && a.Negative == GLFW_KEY_M);
            continue;
        }
        for (int code : {a.Positive, a.Negative, a.AltPositive, a.AltNegative}) CHECK(code != GLFW_KEY_N && code != GLFW_KEY_M);
    }
    CHECK(found == 1);
}

// The weapon prefab's attachments come into Play with the gun (WeaponPrefab's fragment), the window glass's Holo Sight
// with them: without it the player's sight would draw on the material's own values and the action would step nothing.
void HoloSightWeaponPrefab() {
    using Json = nlohmann::json;
    const auto path = std::filesystem::temp_directory_path() / "tartarus-holo-sight-test.prefab";
    const Json data = {{"formatVersion", 4}, {"models", Json::array()}, {"empties", Json::array({
        {{"id", 0}, {"parentId", -1}, {"name", "Weapon"}, {"Weapon Definition", {{"Animation Set", "test.fpsanim"}}}},
        {{"id", 1}, {"parentId", 0}, {"name", "Holo"}, {"Optic Attachment", {{"Aim Point", "Aim"}}}},
        {{"id", 2}, {"parentId", 1}, {"name", "Aim"}, {"position", {0, 0.1, -0.2}}},
        {{"id", 3}, {"parentId", 1}, {"name", "Glass"}, {"Holo Sight", {{"Setting", 3}, {"Steps", 8}}}},
    })}};
    { std::ofstream file(path); file << data.dump(); }
    World world; AssetLibrary assets;
    std::vector<entt::entity> emitters;
    std::string error;
    const auto root = Gameplay::InstantiateWeaponParticles(world, assets, path.u8string(), emitters, error, false);
    std::filesystem::remove(path);
    CHECK(error.empty() && world.Registry.valid(root));
    auto sights = world.Registry.view<HoloSightComponent>();
    CHECK(sights.size() == 1);
    for (auto e : sights) {
        const auto& c = sights.get<HoloSightComponent>(e);
        CHECK(c.Setting == 3 && c.Steps == 8);
        glm::vec3 axis(0.0f);
        CHECK(HoloSight::ResolveAxis(world, e, c, axis) && glm::length(axis - glm::vec3(0, 0, 1)) < 1e-5f);
    }
}

} // namespace

void RegisterHoloSightTests(UnitTestSupport::TestList& tests) {
    tests.push_back({"HoloSight: brightness steps are log-spaced, night-vision steps dim, clamped", HoloSightBrightnessSteps});
    tests.push_back({"HoloSight: the reticle is a 68 MOA ring and a 1 MOA dot", HoloSightReticleShape});
    tests.push_back({"HoloSight: reticle lines keep their light at any sub-pixel shift (no shimmer)", HoloSightReticleNoShimmer});
    tests.push_back({"HoloSight: the reticle is collimated at infinity (parallax-free)", HoloSightParallaxFree});
    tests.push_back({"HoloSight: the view model's FOV stretch keeps the reticle in world angles", HoloSightViewModelStretch});
    tests.push_back({"HoloSight: the component resolves the sight line and brightness, saves and loads", HoloSightComponentUpdate});
    tests.push_back({"HoloSight: the action steps the player's sights together and sticks", HoloSightPlayerStepping});
    tests.push_back({"HoloSight: ReticleBrightness is N / M and no other default uses them", HoloSightInputAction});
    tests.push_back({"HoloSight: a weapon prefab's sight comes into Play with the gun", HoloSightWeaponPrefab});
}
