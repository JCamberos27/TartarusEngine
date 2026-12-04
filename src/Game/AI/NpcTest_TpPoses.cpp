// --npc-test tpposes: one weapon (TARTARUS_POSES_WEAPON=ak|870|rev) through every state the third-person body holds it in,
// on a fixed script so a before and an after run line up frame for frame. The Scene view orbits the world body (front,
// side, three-quarter, behind: a turn every 12 s); the Game view is the third-person shoulder (TARTARUS_POSES_VIEW=fp: the
// eye, for the first-person-unchanged check). Runs on its own clock (m_FireHold).
//   0-2 idle | 2-4 walk | 4-6.5 jog | 6.5-9 sprint | 9-10.5 stop | 10.5-12 crouch | 12-13.5 crouch walk | 13.5-15 jump
//   15-17 hip fire | 17-22 sights: fire, look up 60, down 60 | 22-26 tac reload | 26-31 empty reload | 31-35 inspect
//   35-37.5 mag check | 37.5-39.5 melee | 39.5-41.5 holster | 41.5-43.5 draw | 43.5-47 swap away and back
#include "NpcTest.h"
#include "FirstPersonPresentation.h"
#include "GameModuleAPI.h"
#include "PhysicsWorld.h"
#include "Player.h"
#include "Core/Env.h"
#include "FirstPersonBody.h"
#include <filesystem>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

namespace {
bool Once(float t, float at, float dt) { return t >= at && t - dt < at; }
int PosesKey() {
    static const std::string w = Env::Str(Env::Var::PosesWeapon);
    return w == "870" ? 1 : w == "rev" ? 2 : 0;
}
constexpr float kSettle = 2.5f; // s: the weapon drawn and resting before the script's clock starts
} // namespace

float NpcTest::TpPosesSeconds() const { return kSettle + 48.0f; }

void NpcTest::TpPosesDrive(Player& player, FirstPersonPresentation& weapon, float dt, float& wantYaw, float& wantPitch) {
    static const bool fp = Env::Str(Env::Var::PosesView) == "fp";
    if (!m_TpYawSet) { // down the longest open line (TpViewDrive's search), once
        float y = wantYaw, p = wantPitch;
        TpViewDrive(player, weapon, 0.0f, y, p);
        m_FireHold = 0.0f;
    }
    m_TpWant = fp ? 0 : 1;
    m_TpSide = 1.0f;
    m_FireHold += dt;
    const float t = m_FireHold - kSettle; // the script's clock (negative: settling)
    m_PosesT = t;
    m_PosesSpeed = glm::length(glm::vec2(player.Velocity.x, player.Velocity.z));
    player.ScriptedMove = true;
    player.ScriptMove = glm::vec2(0.0f);
    player.ScriptSprint = player.ScriptRun = player.ScriptWalk = player.ScriptCrouch = false;
    m_Action.clear();
    m_Target.clear();
    m_Firing = false;
    m_Reload = false;
    wantYaw = m_TpYaw;
    wantPitch = -3.0f;

    const int slot = weapon.SlotForKey(PosesKey());
    if (t < 0.0f) { // the weapon in hand, full, resting
        if (slot >= 0 && weapon.Slot() != slot) weapon.SelectSlot(slot);
        else if (!weapon.IsEquipped()) weapon.SetEquipped(true);
        if (Once(m_FireHold, 1.0f, dt)) weapon.RefillAmmo();
        return;
    }
    auto in = [&](float a, float b) { return t >= a && t < b; };
    const glm::vec2 fwd(0.0f, 1.0f);
    if (in(2.0f, 4.0f)) { player.ScriptMove = fwd; player.ScriptWalk = true; }
    if (in(4.0f, 6.5f)) { player.ScriptMove = fwd; player.ScriptSprint = true; }
    if (in(6.5f, 9.0f)) { player.ScriptMove = fwd; player.ScriptSprint = player.ScriptRun = true; }
    if (in(10.5f, 13.5f)) player.ScriptCrouch = true;
    if (in(12.0f, 13.5f)) { player.ScriptMove = -fwd; player.ScriptWalk = true; } // back toward the start
    if (Once(t, 13.8f, dt)) player.ScriptJump = true;
    if (Once(t, 15.5f, dt) || Once(t, 16.3f, dt)) m_Firing = true; // hip
    if (in(17.0f, 22.0f)) m_Target = "tpposes";                     // the sights
    if (Once(t, 18.0f, dt)) m_Firing = true;
    if (in(18.5f, 19.5f)) wantPitch = -3.0f + 63.0f * (t - 18.5f);  // up to +60
    if (in(19.5f, 20.5f)) wantPitch = 60.0f - 120.0f * (t - 19.5f); // down to -60
    if (in(20.5f, 21.5f)) wantPitch = -60.0f + 57.0f * (t - 20.5f); // level
    if (Once(t, 22.0f, dt)) { weapon.SetAmmo(std::max(1, weapon.MagazineSize() / 2)); m_Reload = true; }
    if (Once(t, 26.0f, dt)) { weapon.SetAmmo(0); m_Reload = true; }
    if (Once(t, 31.0f, dt)) m_Action = "Inspect";
    if (Once(t, 35.0f, dt)) m_Action = "MagCheck";
    if (Once(t, 37.5f, dt)) m_Action = "Melee";
    if (Once(t, 39.5f, dt)) weapon.SetEquipped(false);
    if (Once(t, 41.5f, dt)) weapon.SetEquipped(true);
    if (Once(t, 43.5f, dt)) {
        const int other = weapon.SlotForKey(PosesKey() == 0 ? 2 : 0);
        if (other >= 0) weapon.SelectSlot(other);
    }
    if (Once(t, 45.5f, dt) && slot >= 0) weapon.SelectSlot(slot);
    if (Once(t, 0.0f, dt) || Once(t, 15.0f, dt) || Once(t, 22.0f, dt) || Once(t, 31.0f, dt) || Once(t, 43.5f, dt))
        std::printf("[NpcTest] tpposes %.1f s: %s\n", t, weapon.CurrentState().c_str());
}

// The Scene view: around the world body at chest height, 2.3 m out, a full turn every 12 s starting in front of it.
void NpcTest::TpPosesAfter(const Player& player) {
    if (m_FireHold >= m_Duration && !m_Done) m_Done = true;
    const glm::vec3 feet = player.Cam.Position - glm::vec3(0.0f, player.EyeHeight, 0.0f);
    const float t = std::max(0.0f, m_PosesT);
    const float ang = glm::radians(m_TpYaw) + 6.2831853f * t / 12.0f;
    const glm::vec3 out(std::cos(ang), 0.0f, std::sin(ang));
    m_CamPos = feet + out * 2.3f + glm::vec3(0.0f, 1.45f, 0.0f);
    LookAt(feet + glm::vec3(0.0f, 1.2f, 0.0f));
}

// The pose trace (NPC_TEST_RECORD / NPC_TEST_TRACE: poses.csv), every frame of the script, the world body against the world
// gun: the butt off the right shoulder joint (right / up / forward of the script's heading, cm), the muzzle's pitch, the
// gun's bore against the shot line, both elbows' bend, the support hand off the bore line, the hands' height off the head.
void NpcTest::TpPosesPose(const World& world, const FirstPersonBody& body, const FirstPersonPresentation& weapon) {
    if (m_PosesT < 0.0f || TraceDir().empty() || !weapon.IsActive()) return;
    if (!m_PosesTrace) {
        std::error_code ec;
        std::filesystem::create_directories(TraceDir(), ec);
        if (fopen_s(&m_PosesTrace, (std::filesystem::path(TraceDir()) / "poses.csv").string().c_str(), "w") != 0) m_PosesTrace = nullptr;
        if (!m_PosesTrace) return;
        std::fprintf(m_PosesTrace, "t,state,butt_r,butt_u,butt_f,muzzle_pitch,bore_vs_shot,elbow_r,elbow_l,support_off_bore,hand_r_below_head,speed\n");
    }
    glm::vec3 buttFp(0.0f), fwdFp(0.0f);
    if (!weapon.StockWorld(buttFp, fwdFp)) return;
    const glm::mat4& d = weapon.WorldWeaponDelta();
    const glm::vec3 butt = glm::vec3(d * glm::vec4(buttFp, 1.0f));
    const glm::vec3 fwd = glm::normalize(glm::vec3(d * glm::vec4(fwdFp, 0.0f)));
    glm::vec3 sh(0.0f), elR(0.0f), haR(0.0f), shL(0.0f), elL(0.0f), haL(0.0f), head(0.0f);
    if (!body.BoneWorld(world, "upperarm_r", sh) || !body.BoneWorld(world, "lowerarm_r", elR) || !body.BoneWorld(world, "hand_r", haR) ||
        !body.BoneWorld(world, "upperarm_l", shL) || !body.BoneWorld(world, "lowerarm_l", elL) || !body.BoneWorld(world, "hand_l", haL) ||
        !body.BoneWorld(world, "head", head))
        return;
    const float yaw = glm::radians(m_TpYaw);
    const glm::vec3 f(std::cos(yaw), 0.0f, std::sin(yaw)), up(0.0f, 1.0f, 0.0f), r = glm::normalize(glm::cross(f, up));
    const glm::vec3 b = butt - sh;
    auto bend = [](const glm::vec3& s, const glm::vec3& e, const glm::vec3& h) { // the elbow's inside angle, deg (180 straight)
        const glm::vec3 a = glm::normalize(s - e), c = glm::normalize(h - e);
        return glm::degrees(std::acos(std::clamp(glm::dot(a, c), -1.0f, 1.0f)));
    };
    const glm::vec3 toL = haL - butt;
    const float offBore = glm::length(toL - fwd * glm::dot(toL, fwd));
    const glm::vec3 shot = glm::length(weapon.ShotDir()) > 1e-4f ? glm::normalize(weapon.ShotDir()) : fwd;
    std::fprintf(m_PosesTrace, "%.3f,%s,%.1f,%.1f,%.1f,%.1f,%.1f,%.0f,%.0f,%.1f,%.1f,%.2f\n", m_PosesT, weapon.CurrentState().c_str(),
                 glm::dot(b, r) * 100.0f, glm::dot(b, up) * 100.0f, glm::dot(b, f) * 100.0f,
                 glm::degrees(std::asin(std::clamp(fwd.y, -1.0f, 1.0f))),
                 glm::degrees(std::acos(std::clamp(glm::dot(fwd, shot), -1.0f, 1.0f))), bend(sh, elR, haR), bend(shL, elL, haL),
                 offBore * 100.0f, (head.y - haR.y) * 100.0f, m_PosesSpeed);
}
