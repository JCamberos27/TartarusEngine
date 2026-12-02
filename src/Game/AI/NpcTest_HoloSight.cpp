// --npc-test holosight: the player's holographic sight (HoloSight.shader, Game/HoloSight.h), in the Arena with the
// first weapon. The player stands looking north: from the hip, then on the sights, then strafing on the sights, then
// from the hip again. The Game view is the first-person view; the Scene view is a second pair of eyes on the
// third-person copy of the same gun: from the side, then down its sight line from 10 cm in front of the aim point
// (where the eye is), first centred, then 8 and 15 mm to each side (the reticle must stay on the same point of the
// range: no parallax), then from off the axis (no reticle at all, just glass). Brightness is stepped to the dimmest
// night-vision step and the brightest, and back. With --smoke-shots <dir>, both views at each moment (holo_NN_name).
// Checked: both sights found and resolved to their aim point; on the sights, the view's centre inside the ring; the
// brightness steps. The first weapon must carry a holographic sight (an enabled Optic Attachment with a Holo Sight on
// its window glass): one that starts on its iron sights is switched to its next optic first (L); without one the run SKIPs.
#include "NpcTest.h"
#include "NpcTest_Common.h"

#include "Components.h"
#include "FirstPersonPresentation.h"
#include "HoloSight.h"
#include "Player.h"
#include "World.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

namespace {
struct HoloShot {
    float At;
    const char* Name;
    int Cam;        // 0 the third-person gun from its right side, 1 down its sight line, 2 off the sight line
    float OffsetMm; // Cam 1: the eye's offset to the right of the sight line (negative: left)
};
constexpr HoloShot kHoloShots[] = {
    {2.3f, "hip_side", 0, 0.0f},          {2.8f, "hip_down_center", 1, 0.0f},  {3.08f, "ads_raise_a", 1, 0.0f},
    {3.16f, "ads_raise_b", 1, 0.0f},      {4.6f, "ads_center", 1, 0.0f},       {5.2f, "ads_left_8mm", 1, -8.0f},
    {5.8f, "ads_right_8mm", 1, 8.0f},     {6.4f, "ads_left_15mm", 1, -15.0f},  {7.0f, "ads_right_15mm", 1, 15.0f},
    {7.6f, "ads_off_axis", 2, 0.0f},      {8.2f, "ads_nv_step1", 1, 0.0f},     {9.0f, "ads_step12", 1, 0.0f},
    {10.2f, "ads_strafe_left", 1, 0.0f},  {11.2f, "ads_strafe_right", 1, 0.0f}, {12.3f, "hip_end", 0, 0.0f},
};
constexpr float kAimFrom = 3.0f, kAimTo = 11.5f;
} // namespace

void NpcTest::HoloSightDrive(Player& player, FirstPersonPresentation& weapon, float dt) {
    m_FireHold += dt;
    const float t = m_FireHold;
    // A gun that starts on its iron sights (the AK): its next optic, as the player would pick it.
    if (t >= 0.6f && t - dt < 0.6f) {
        const auto* optic = weapon.Attachments().Selected(Gameplay::AttachmentKind::Optic);
        if (optic && optic->DefaultOptic && weapon.Attachments().Count(Gameplay::AttachmentKind::Optic) > 1)
            weapon.CycleAttachment(Gameplay::AttachmentKind::Optic);
    }
    if (t >= kAimFrom && t < kAimTo) m_Target = "holo"; // sights up
    else m_Target.clear();
    if (t >= 9.4f && t < 10.4f) player.ScriptMove = glm::vec2(-1.0f, 0.0f);
    if (t >= 10.4f && t < 11.4f) player.ScriptMove = glm::vec2(1.0f, 0.0f);
}

void NpcTest::HoloSightAfter(World& world, const Player& player) {
    const float t = m_FireHold;
    if (!m_HoloStarted) {
        m_HoloStarted = true;
        HoloSight::ResetPlayerSetting();
    }
    // The player's two copies of the sight: the first-person gun's and the world copy on the body.
    entt::entity fp = entt::null, tp = entt::null;
    for (auto e : world.Registry.view<HoloSightComponent, HoloSightDrawState>()) {
        if (world.Registry.any_of<InactiveTag>(e)) continue;
        if (world.Registry.all_of<HiddenFromOwnerTag>(e)) tp = e;
        else if (world.Registry.any_of<ViewModelTag, OwnerViewOnlyTag>(e)) fp = e;
    }
    if (world.Registry.valid(fp) && world.Registry.valid(tp)) m_HoloSeen = true;

    // The sight line in the world, from a copy's aim point (where the eye goes) along its resolved axis.
    struct Line { glm::vec3 Eye{0.0f}, Axis{0.0f, 0.0f, -1.0f}, Right{1.0f, 0.0f, 0.0f}; bool Ok = false; };
    auto lineOf = [&](entt::entity e) {
        Line l;
        if (!world.Registry.valid(e)) return l;
        const auto& c = world.Registry.get<HoloSightComponent>(e);
        const auto& s = world.Registry.get<HoloSightDrawState>(e);
        const entt::entity aim = HoloSight::AimPoint(world, e, c);
        if (!s.HasAxis || !world.Registry.valid(aim)) return l;
        l.Axis = glm::normalize(glm::mat3(world.ComposeWorldTransform(e)) * s.Axis);
        l.Eye = glm::vec3(world.ComposeWorldTransform(aim)[3]);
        const glm::vec3 r = glm::cross(l.Axis, glm::vec3(0.0f, 1.0f, 0.0f));
        l.Right = glm::dot(r, r) > 1e-8f ? glm::normalize(r) : glm::vec3(1.0f, 0.0f, 0.0f);
        l.Ok = true;
        return l;
    };
    const Line fpLine = lineOf(fp), tpLine = lineOf(tp);
    if (fpLine.Ok && tpLine.Ok) m_HoloResolved = true;

    // The Scene view for the next shot (set a little ahead of it, so it is in place when the shot is taken).
    int next = m_ShotIndex;
    const int shots = (int)(sizeof kHoloShots / sizeof kHoloShots[0]);
    if (next < shots && tpLine.Ok) {
        const HoloShot& s = kHoloShots[next];
        const glm::vec3 up = glm::cross(tpLine.Right, tpLine.Axis);
        const glm::vec3 window = tpLine.Eye + tpLine.Axis * 0.228f; // the window's centre, 22.8 cm ahead of the eye
        if (s.Cam == 0) {
            m_CamPos = window + tpLine.Right * 0.45f + up * 0.12f - tpLine.Axis * 0.15f;
            m_CamFov = 30.0f;
            LookAt(window);
        } else if (s.Cam == 1) {
            m_CamPos = tpLine.Eye + tpLine.Axis * 0.10f + tpLine.Right * (s.OffsetMm * 0.001f);
            m_CamFov = 12.0f;
            LookAt(m_CamPos + tpLine.Axis * 50.0f);
        } else {
            m_CamPos = tpLine.Eye + tpLine.Axis * 0.10f + tpLine.Right * 0.03f + up * 0.015f;
            m_CamFov = 12.0f;
            LookAt(window);
        }
    }

    // Brightness: the dimmest (night vision) step for one shot, the brightest for the next, then back.
    if (t >= 7.8f && m_HoloStep == 0 && m_HoloSeen) {
        m_HoloDefault = world.Registry.valid(fp) ? world.Registry.get<HoloSightComponent>(fp).Setting : 0;
        m_HoloStep = 1;
        const int got = HoloSight::StepPlayerSights(world, -64);
        Check(got == 1, "the brightness steps down to step 1 (" + std::to_string(got) + ")");
        if (world.Registry.valid(fp)) {
            const auto& c = world.Registry.get<HoloSightComponent>(fp);
            Check(HoloSight::IsNightVisionSetting(c, got), "step 1 is a night-vision step");
        }
    }
    if (t >= 8.5f && m_HoloStep == 1) {
        m_HoloStep = 2;
        const int got = HoloSight::StepPlayerSights(world, 64);
        const int steps = world.Registry.valid(fp) ? world.Registry.get<HoloSightComponent>(fp).Steps : -1;
        Check(got == steps, "the brightness steps up to the top step (" + std::to_string(got) + " of " + std::to_string(steps) + ")");
        if (world.Registry.valid(tp))
            Check(world.Registry.get<HoloSightComponent>(tp).Setting == got, "the world copy's sight follows the player's step");
    }
    if (t >= 9.2f && m_HoloStep == 2) {
        m_HoloStep = 3;
        const int got = HoloSight::StepPlayerSights(world, m_HoloDefault - HoloSight::PlayerSetting());
        Check(got == m_HoloDefault, "the brightness goes back to step " + std::to_string(m_HoloDefault));
    }

    // On the sights, at rest: the first-person sight line is the view's centre line.
    if (fpLine.Ok && t >= 4.4f && t < 4.8f) {
        const float c = std::clamp(glm::dot(fpLine.Axis, glm::normalize(player.Cam.Front())), -1.0f, 1.0f);
        m_HoloAdsOffDeg = std::max(m_HoloAdsOffDeg, glm::degrees(std::acos(c)));
    }

    if (next < shots && t >= kHoloShots[next].At) {
        char name[64];
        std::snprintf(name, sizeof name, "holo_%02d_%s", next, kHoloShots[next].Name);
        m_Shot = name;
        ++m_ShotIndex;
        if (world.Registry.valid(fp)) {
            const auto& s = world.Registry.get<HoloSightDrawState>(fp);
            std::printf("[NpcTest] holosight: %s  step %d  radiance %.4g  fp axis %s\n", name, HoloSight::PlayerSetting(), s.Brightness,
                        fpLine.Ok ? "resolved" : "-");
        }
    }

    if (t < m_Duration || m_Done) return;
    m_Done = true;
    if (!m_HoloSeen) {
        std::printf("[NpcTest] holosight: SKIP - the first weapon has no selected holographic sight (an Optic Attachment with a "
                    "Holo Sight on its window glass)\n");
        return;
    }
    Check(m_HoloResolved, "both copies of the sight resolved their sight line from the aim point");
    char buf[96];
    // The view's centre inside the ring (34 MOA = 0.57 deg): how close the ADS pose brings the sight line is the
    // weapon's own alignment (FirstPersonPresentation), not the sight's; logged for that.
    std::snprintf(buf, sizeof buf, "on the sights the view's centre is inside the ring (sight line %.3f deg off it)", m_HoloAdsOffDeg);
    Check(m_HoloAdsOffDeg >= 0.0f && m_HoloAdsOffDeg < 0.5f, buf);
}
