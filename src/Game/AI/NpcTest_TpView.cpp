// --npc-test tpview: the gameplay third-person view (V / X, ThirdPersonView) driven through a short course - standing, the
// glide out, walking, a jog with the view turning, a strafe, the other shoulder, the sights up with rounds, and the glide
// back into the head and out again on the move. NPC_TEST_RECORD gives the Game view as the player sees it.
// Everything runs on the scenario's own clock (m_FireHold): without a squad the director's clock stands still.
#include "NpcTest.h"
#include "FirstPersonPresentation.h"
#include "GameModuleAPI.h"
#include "PhysicsWorld.h"
#include "Player.h"
#include "Core/Env.h"
#include <string>
#include <algorithm>
#include <cmath>
#include <cstdio>

namespace {
bool Once(float t, float at, float dt) { return t >= at && t - dt < at; }
} // namespace

void NpcTest::TpViewDrive(Player& player, FirstPersonPresentation& weapon, float dt, float& wantYaw, float& wantPitch) {
    // Down the longest open line from the spawn (room to walk and jog), level.
    if (!m_TpYawSet) {
        float best = -1.0f;
        for (int i = 0; i < 16; ++i) {
            const float yaw = wantYaw + 22.5f * (float)i;
            const glm::vec3 d(std::cos(glm::radians(yaw)), 0.0f, std::sin(glm::radians(yaw)));
            const float o[3] = {player.Cam.Position.x, player.Cam.Position.y - 0.6f, player.Cam.Position.z}, dv[3] = {d.x, d.y, d.z};
            QueryFilter filter;
            filter.HitTriggers = 0;
            RaycastHit hit;
            const float reach = PhysicsWorld::RaycastFiltered(o, dv, 60.0f, filter, hit) && hit.Hit ? hit.Distance : 60.0f;
            if (reach > best + 0.5f) { best = reach; m_TpYaw = yaw; }
        }
        m_TpYawSet = true;
        std::printf("[NpcTest] tpview: looking down %.0f deg, %.1f m open\n", m_TpYaw, best);
    }
    m_FireHold += dt;
    const float t = m_FireHold;
    wantYaw = m_TpYaw;
    wantPitch = -4.0f;
    // The view: on at 2 s, the left shoulder 12-17 s, off at 18.5 s (jogging) and on again at 20 s.
    m_TpWant = (t >= 2.0f && t < 18.5f) || t >= 20.0f ? 1 : 0;
    m_TpSide = t >= 12.0f && t < 17.0f ? -1.0f : 1.0f;
    // The move.
    player.ScriptedMove = true;
    player.ScriptMove = glm::vec2(0.0f);
    player.ScriptSprint = false;
    player.ScriptWalk = false;
    if (t >= 4.0f && t < 7.0f) { player.ScriptMove = glm::vec2(0.0f, 1.0f); player.ScriptWalk = true; } // walk on
    if (t >= 7.0f && t < 10.0f) { // a jog, the view swinging 70 deg left and back
        player.ScriptMove = glm::vec2(0.0f, 1.0f);
        player.ScriptSprint = true;
        wantYaw = m_TpYaw - 70.0f * std::sin((t - 7.0f) / 3.0f * 3.14159265f);
    }
    if (t >= 10.0f && t < 12.0f) player.ScriptMove = glm::vec2(1.0f, 0.0f); // strafe right
    if (t >= 14.0f && t < 17.0f) wantPitch = 2.0f;                         // the sights up, a little over level
    if (t >= 17.5f && t < 21.5f) { player.ScriptMove = glm::vec2(0.0f, 1.0f); player.ScriptSprint = true; } // the switches on the move
    // The sights and the rounds: up 14-17 s, two single shots.
    if (t >= 14.0f && t < 17.0f) m_Target = "tpview";
    else m_Target.clear();
    m_Firing = (t >= 15.4f && t < 15.45f) || (t >= 16.2f && t < 16.25f);
    m_Reload = false;
    (void)weapon;
    if (Once(t, 2.0f, dt) || Once(t, 18.5f, dt) || Once(t, 20.0f, dt)) std::printf("[NpcTest] tpview %.1f s: V\n", t);
    if (Once(t, 12.0f, dt) || Once(t, 17.0f, dt)) std::printf("[NpcTest] tpview %.1f s: X\n", t);
}

// --npc-test decide (TARTARUS_DECIDE): the takes behind Jacob's feel calls, the same input every run so an A/B is the
// setting alone (TARTARUS_ARM_STEADY_RIDE, TARTARUS_GROUND_ACCEL, TARTARUS_MM_CATCHUP). TARTARUS_DECIDE_VIEW=tp: from the
// shoulder (ThirdPersonView), else the eye.
//   ride     armed: stand, walk, jog, walk looking down, stop (the shoulders against the chest's bounce)
//   accel    two walk starts and stops, then two jog starts and stops (the capsule against the mocap's own)
//   catchup  standing: a 180 flick right, a pause, a 180 flick back, then a 90 and a 90 back (the view against the body)
void NpcTest::DecideDrive(Player& player, FirstPersonPresentation& weapon, float dt, float& wantYaw, float& wantPitch) {
    static const std::string take = Env::Str(Env::Var::Decide);
    static const bool tp = Env::Str(Env::Var::DecideView) == "tp";
    m_TpWant = tp ? 1 : 0;
    m_TpSide = 1.0f;
    if (!m_TpYawSet) { // down the longest open line (TpViewDrive's search), once
        float discardYaw = wantYaw, discardPitch = wantPitch;
        const float hold = m_FireHold;
        TpViewDrive(player, weapon, 0.0f, discardYaw, discardPitch);
        m_FireHold = hold;
        m_TpWant = tp ? 1 : 0;
        m_TpSide = 1.0f;
        m_DecideYaw = m_TpYaw;
    }
    m_FireHold += dt;
    const float t = m_FireHold;
    player.ScriptedMove = true;
    player.ScriptMove = glm::vec2(0.0f);
    player.ScriptSprint = false;
    player.ScriptWalk = false;
    m_Target.clear();
    m_Firing = false;
    m_Reload = false;
    wantYaw = m_DecideYaw;
    wantPitch = -4.0f;
    if (take == "ride") {
        if (t >= 1.5f && t < 5.0f) { player.ScriptMove = glm::vec2(0.0f, 1.0f); player.ScriptWalk = true; }
        if (t >= 5.0f && t < 9.0f) { player.ScriptMove = glm::vec2(0.0f, 1.0f); player.ScriptSprint = true; }
        if (t >= 9.0f && t < 12.5f) { player.ScriptMove = glm::vec2(0.0f, 1.0f); player.ScriptWalk = true; wantPitch = -40.0f; }
    } else if (take == "accel") {
        // Walk 1.0-3.5 and 5.5-8.0; jog 10.0-12.5 and 14.5-17.0; standing between.
        auto in = [&](float a, float b) { return t >= a && t < b; };
        if (in(1.0f, 3.5f) || in(5.5f, 8.0f)) { player.ScriptMove = glm::vec2(0.0f, 1.0f); player.ScriptWalk = true; }
        if (in(10.0f, 12.5f) || in(14.5f, 17.0f)) { player.ScriptMove = glm::vec2(0.0f, 1.0f); player.ScriptSprint = true; }
        if (t >= 8.0f) wantYaw = m_DecideYaw + 180.0f; // back the way it came (turned while standing, before the jogs)
        if (t >= 8.0f && t < 9.5f) wantYaw = m_DecideYaw + 180.0f * std::min(1.0f, (t - 8.0f) / 1.2f);
    } else if (take == "catchup") {
        // Through the look input (Player::ScriptLookYaw: the standing throttle applies), 720 deg/s.
        auto flick = [&](float at, float deg) {
            const float dur = std::fabs(deg) / 720.0f;
            if (t >= at && t < at + dur) player.ScriptLookYaw += deg / dur * dt;
        };
        flick(2.0f, 180.0f);
        flick(5.0f, -180.0f);
        flick(8.0f, 90.0f);
        flick(10.0f, -90.0f);
        wantYaw = player.Cam.Yaw; // the look is the flicks' alone (no harness turn)
        wantPitch = player.Cam.Pitch;
    }
}
