// --npc-test attach: the AK's attachments in tests/scenes/WeaponLab.json (slot 0). See NpcTest.h for the outline.
// Everything runs on the scenario's own clock (m_FireHold): without a squad the director's clock stands still.
#include "NpcTest.h"

#include "FirstPersonPresentation.h"
#include "GameModuleAPI.h"
#include "PhysicsWorld.h"
#include "Player.h"
#include "WeaponAttachments.h"

#include <cmath>
#include <cstdio>

namespace {
bool Once(float t, float at, float dt) { return t >= at && t - dt < at; }
} // namespace

void NpcTest::AttachDrive(Player& player, FirstPersonPresentation& weapon, float dt, float& wantYaw, float& wantPitch) {
    // Look down the longest open line from where the player stands (a spawn facing a wall shows neither the beam nor
    // the light), level.
    if (!m_AttachYawSet) {
        float best = -1.0f;
        for (int i = 0; i < 16; ++i) {
            const float yaw = wantYaw + 22.5f * (float)i; // from the default view (-90)
            const glm::vec3 d(std::cos(glm::radians(yaw)), 0.0f, std::sin(glm::radians(yaw)));
            const float o[3] = {player.Cam.Position.x, player.Cam.Position.y - 0.2f, player.Cam.Position.z}, dv[3] = {d.x, d.y, d.z};
            QueryFilter filter;
            filter.HitTriggers = 0;
            RaycastHit hit;
            const float reach = PhysicsWorld::RaycastFiltered(o, dv, 60.0f, filter, hit) && hit.Hit ? hit.Distance : 60.0f;
            if (reach > best + 0.5f) { best = reach; m_AttachYaw = yaw; }
        }
        m_AttachYawSet = true;
    }
    wantYaw = m_AttachYaw;
    wantPitch = -2.0f;
    using Gameplay::AttachmentKind;
    using Gameplay::DeviceMode;
    m_FireHold += dt;
    const float t = m_FireHold;
    // The kit goes on: the PBS-4, the TF-74 with the LLM-2 (the grip's third choice), the HS-1.
    if (Once(t, 2.4f, dt)) weapon.CycleAttachment(AttachmentKind::Muzzle);
    if (Once(t, 2.8f, dt) || Once(t, 3.0f, dt)) weapon.CycleAttachment(AttachmentKind::Grip);
    if (Once(t, 3.4f, dt)) weapon.CycleAttachment(AttachmentKind::Optic);
    // The module: laser, light, both, off.
    for (float at : {9.0f, 13.0f, 14.5f, 19.5f})
        if (Once(t, at, dt)) weapon.CycleDeviceMode();
    // ...and back to the stock parts (the grip's 2 -> 0 wraps).
    if (Once(t, 21.0f, dt)) {
        weapon.CycleAttachment(AttachmentKind::Muzzle);
        weapon.CycleAttachment(AttachmentKind::Grip);
        weapon.CycleAttachment(AttachmentKind::Optic);
    }
    const bool aim = (t >= 5.5f && t < 8.5f) || (t >= 10.5f && t < 12.5f) || (t >= 16.0f && t < 19.0f);
    if (aim) m_Target = "attach";
    else m_Target.clear();
    m_Firing = (t >= 18.0f && t < 18.05f) || (t >= 18.5f && t < 18.55f);
    m_Reload = false;

    // What each moment should show.
    FirstPersonPresentation::Laser laser;
    FirstPersonPresentation::WeaponLight light;
    if (Once(t, 2.2f, dt)) {
        Check(!weapon.LaserBeam(laser) && !weapon.WeaponLightOn(light), "stock AK: no laser, no light");
    }
    if (Once(t, 8.8f, dt)) {
        Check(weapon.DeviceModeNow() == DeviceMode::Off, "the LLM-2 starts off");
    }
    if (Once(t, 11.8f, dt)) {
        const bool fp = weapon.LaserBeam(laser);
        Check(fp && glm::length(laser.To - laser.From) > 0.5f, "laser mode: the beam leaves the module and reaches out");
        Check(weapon.WorldLaserBeam(laser), "laser mode: the world gun (third person) has a beam too");
        Check(!weapon.WeaponLightOn(light), "laser mode: the light is off");
    }
    if (Once(t, 13.8f, dt)) {
        Check(weapon.WeaponLightOn(light) && light.HotIntensity > 0.0f, "light mode: the weapon light is on");
        Check(!weapon.LaserBeam(laser), "light mode: no beam");
    }
    if (Once(t, 17.0f, dt)) {
        Check(weapon.LaserBeam(laser) && weapon.WeaponLightOn(light), "both: beam and light");
    }
    if (Once(t, 20.0f, dt)) {
        Check(!weapon.LaserBeam(laser) && !weapon.WeaponLightOn(light), "off: neither");
    }
    if (Once(t, 22.0f, dt)) {
        Check(weapon.DeviceModeNow() == DeviceMode::Off && !weapon.LaserBeam(laser), "stock again: no module");
    }
}

void NpcTest::AttachAfter(const Player& player) {
    // The Scene view off the player's right, level with the gun: the LLM-2's side.
    const glm::vec3 eye = player.Cam.Position, front = player.Cam.Front();
    const glm::vec3 flat = glm::normalize(glm::vec3(front.x, 0.0f, front.z));
    const glm::vec3 right = glm::normalize(glm::cross(flat, glm::vec3(0.0f, 1.0f, 0.0f)));
    m_CamPos = eye + right * 0.75f + flat * 0.45f - glm::vec3(0.0f, 0.12f, 0.0f);
    LookAt(eye + flat * 0.45f - glm::vec3(0.0f, 0.2f, 0.0f));
    const float t = m_FireHold;
    static const struct { float At; const char* Name; } kShots[] = {
        {2.0f, "stock_hip"}, {5.0f, "kit_hip"}, {7.8f, "kit_ads"}, {10.0f, "laser_hip"}, {12.0f, "laser_ads"},
        {14.0f, "light_hip"}, {15.5f, "both_hip"}, {17.5f, "both_ads"}, {18.02f, "fire_flash"}, {18.3f, "fire_after"},
        {20.5f, "off_hip"}, {22.5f, "stock_again"}};
    if (m_ShotIndex < (int)(sizeof kShots / sizeof kShots[0]) && t >= kShots[m_ShotIndex].At) {
        char name[64];
        std::snprintf(name, sizeof name, "attach_%02d_%s", m_ShotIndex, kShots[m_ShotIndex].Name);
        m_Shot = name;
        ++m_ShotIndex;
    }
    if (m_FireHold >= m_Duration && !m_Done) {
        m_Done = true;
        Check(m_PlayerShots > 0, "the player fired the suppressed AK (" + std::to_string(m_PlayerShots) + " rounds)");
    }
}
