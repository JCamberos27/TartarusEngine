// --npc-test attach: the AK's PBS-4 in tests/scenes/WeaponLab.json (slot 0). See NpcTest.h for the outline.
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
    m_FireHold += dt;
    const float t = m_FireHold;
    // The PBS-4 goes on, two suppressed rounds, back to the stock muzzle, and on again (a can put back on works like the
    // first time: suppressed sound, small flash, the can shown), one more round.
    auto cycle = [&](const char* want) {
        weapon.CycleAttachment(AttachmentKind::Muzzle);
        const auto* fx = weapon.MuzzleEffects();
        const std::string got = fx ? fx->FiringSoundProfile : std::string("(none)");
        Check(got == want, std::string("J: the muzzle's firing profile is ") + want + " (got " + got + ")");
    };
    if (Once(t, 2.4f, dt)) cycle("ak_suppressed");
    if (Once(t, 11.0f, dt)) cycle("ak");
    if (Once(t, 13.0f, dt)) cycle("ak_suppressed");
    const bool aim = t >= 5.5f && t < 9.8f;
    if (aim) m_Target = "attach";
    else m_Target.clear();
    m_Firing = (t >= 9.0f && t < 9.05f) || (t >= 9.5f && t < 9.55f) || (t >= 14.5f && t < 14.55f);
    m_Reload = false;
}

void NpcTest::AttachAfter(const Player& player) {
    // The Scene view off the player's right, level with the gun.
    const glm::vec3 eye = player.Cam.Position, front = player.Cam.Front();
    const glm::vec3 flat = glm::normalize(glm::vec3(front.x, 0.0f, front.z));
    const glm::vec3 right = glm::normalize(glm::cross(flat, glm::vec3(0.0f, 1.0f, 0.0f)));
    m_CamPos = eye + right * 0.75f + flat * 0.45f - glm::vec3(0.0f, 0.12f, 0.0f);
    LookAt(eye + flat * 0.45f - glm::vec3(0.0f, 0.2f, 0.0f));
    const float t = m_FireHold;
    static const struct { float At; const char* Name; } kShots[] = {
        {2.0f, "stock_hip"}, {5.0f, "pbs4_hip"}, {7.8f, "pbs4_ads"}, {9.02f, "fire_flash"}, {9.3f, "fire_after"},
        {12.5f, "stock_again"}, {14.0f, "pbs4_again"}, {14.52f, "fire_again"}};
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
