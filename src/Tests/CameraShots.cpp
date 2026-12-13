#include "Tests/CameraShots.h"

#include "Core/Env.h"

#include "Game/Weapons/FirstPersonWeapon.h"
#include "Log.h"
#include "PhysicsTypes.h"
#include "PhysicsWorld.h"
#include "Player.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <iostream>

namespace {
const char* const kNames[] = {"fp",          "tp_right",   "tp_left",         "tp_aim",
                              "dolly_mid",   "tp_wall",    "weapon_fp_idle",  "weapon_fp_tac_reload_mag_out",
                              "weapon_fp_empty_reload", "weapon_fp_ads", "weapon_tp_shot", "weapon_fp_wall",
                              "weapon_fp_walk", "weapon_fp_sprint", "weapon_fp_ads_pump"};

// TARTARUS_CAMERA_SHOTS_ORBIT: with the sights up (weapon_fp_ads), the hands and cuffs filmed from round them (and from
// about the eye, down the backs of the hands, as first person sees the wrists) as well, on
// frames of the shot's settled tail: side, up, forward (m, the body's frame) off a point between the eye and the muzzle.
struct OrbitView {
    const char* name;
    glm::vec3 offset;
};
const OrbitView kOrbit[] = {{"left", {-0.45f, 0.05f, 0.0f}},  {"right", {0.45f, 0.05f, 0.0f}},
                            {"below", {0.05f, -0.42f, 0.12f}}, {"front", {0.08f, 0.04f, 0.55f}},
                            {"low_left", {-0.32f, -0.22f, 0.32f}}, {"over_shoulder", {0.18f, 0.3f, -0.3f}},
                            {"eye", {0.0f, 0.1f, -0.42f}},     {"eye_low", {0.03f, 0.03f, -0.34f}}};
constexpr int kOrbitFirst = 24, kOrbitStride = 2; // frames of the shot (its own capture is the last, 44)
int OrbitIndex(int frame) {
    if (frame < kOrbitFirst || (frame - kOrbitFirst) % kOrbitStride) return -1;
    const int k = (frame - kOrbitFirst) / kOrbitStride;
    return k < (int)(sizeof(kOrbit) / sizeof(kOrbit[0])) ? k : -1;
}
bool Orbiting() { return Env::Int(Env::Var::CameraShotsOrbit, 0) != 0; }

// Mid-way between two of an action's events (its timeline seconds); 0 when the action or an event is missing.
float Between(const FirstPersonWeapon& w, const char* action, const char* a, const char* b) {
    const WeaponAction* act = w.Definition().FindAction(action);
    if (!act) return 0.0f;
    const WeaponEvent* ea = act->FindEvent(a);
    const WeaponEvent* eb = act->FindEvent(b);
    return ea && eb ? 0.5f * (ea->Time + eb->Time) : 0.0f;
}

void Pose(Player& p, bool third, float side, bool aim) {
    p.ScriptedMove = true; // stands still, the aim scripted
    p.ScriptMove = glm::vec2(0.0f);
    p.ScriptAim = aim;
    p.ScriptToggleView = p.ScriptSwapShoulder = false;
    p.View.SetThirdPerson(third);
    p.View.SetShoulder(side);
    p.View.Snap();
}
} // namespace

void CameraShots::BeforeFrame(Player& p, FirstPersonWeapon* w) {
    if (!Enabled() || Done()) return;
    const bool weaponStep = m_Step >= kFirstWeaponStep;
    if (weaponStep && (!w || !w->Spawned())) return; // AfterFrame skips it
    if (m_Frame == 0 && weaponStep) {
        p.Cam.Pitch = Env::Float(Env::Var::CameraShotsPitch, -4.0f);
        switch (m_Step) {
            case 6: Pose(p, false, 1.0f, false); w->Hold("", 0.0f, 0.0f); break;
            // The reloads: a magazine gun between mag out and in; a per-round gun with a shell at the loading port (just
            // before it goes in), and the dry start with the shell going into the open port.
            case 7:
                Pose(p, false, 1.0f, false);
                if (w->Definition().FindAction("tac_reload"))
                    w->Hold("tac_reload", Between(*w, "tac_reload", "mag_out", "mag_in"), 0.0f);
                else
                    w->Hold("reload_loop", std::max(0.0f, Between(*w, "reload_loop", "round_in", "round_in") - 0.15f), 0.0f);
                break;
            case 8:
                Pose(p, false, 1.0f, false);
                if (w->Definition().FindAction("empty_reload"))
                    w->Hold("empty_reload", Between(*w, "empty_reload", "mag_out", "mag_in"), 0.0f);
                else
                    w->Hold("reload_start_empty", Between(*w, "reload_start_empty", "pump_back", "round_in"), 0.0f);
                break;
            case 9: Pose(p, false, 1.0f, true); w->Hold("", 0.0f, 1.0f); break;
            case 10: w->ClearHold(); Pose(p, true, 1.0f, false); break;
            case 11:
                // Facing the wall from 0.35 m: the gun reaches into it and must still draw whole (view model depth).
                if (PlaceAgainstWall(p) && FaceNearestWall(p, 0.35f)) {
                } else {
                    Log::Error("[CameraShots] weapon_fp_wall: no wall to face");
                    ++m_Failures;
                }
                Pose(p, false, 1.0f, false);
                w->Hold("", 0.0f, 0.0f);
                break;
            case 12:
            case 13:
                // Moving forward in first person: walking (Walk held), then jogging (the sprint clips). The gun first
                // comes to rest (the third-person shot's fire may still be chaining into a pump).
                if (w->Controller().Timeline().Playing()) {
                    const WeaponAmmo ammo = w->Controller().Ammo();
                    w->Controller().Reset(w->Definition(), false);
                    w->Controller().SetAmmo(ammo);
                }
                w->ClearHold();
                Pose(p, false, 1.0f, false);
                p.ScriptMove = glm::vec2(0.0f, 1.0f);
                p.ScriptWalk = m_Step == 12;
                break;
            case 14:
                // A pump gun with the sights up, the pump back: the stroke over the aim pose (the AK has no pump: idle).
                p.ScriptWalk = false;
                Pose(p, false, 1.0f, true);
                w->Hold(w->Definition().FindAction("pump") ? "pump" : "", Between(*w, "pump", "pump_back", "pump_back"), 1.0f);
                break;
        }
    }
    // The third-person shot: the trigger once the boom has settled; captured while its line still shows.
    if (m_Step == 10 && m_Frame == 25) w->ScriptTrigger();
    if (m_Frame == 0 && !weaponStep) {
        switch (m_Step) {
            case 0: p.Cam.Pitch = -4.0f; Pose(p, false, 1.0f, false); break;
            case 1: Pose(p, true, 1.0f, false); break;
            case 2: Pose(p, true, -1.0f, false); break;
            case 3: Pose(p, true, 1.0f, true); break;
            case 4: Pose(p, false, 1.0f, false); m_DollyCaught = false; break;
            case 5:
                if (!PlaceAgainstWall(p)) {
                    Log::Error("[CameraShots] no wall or tree within reach of the player to back the camera into");
                    ++m_Failures;
                }
                Pose(p, true, 1.0f, false);
                break;
        }
    }
    // The dolly shot: V pressed (no snap) once the first-person frame has settled; caught mid-way in AfterFrame.
    if (m_Step == 4 && m_Frame == 20) p.View.SetThirdPerson(true);
    if (Orbiting()) {
        p.Spectate = p.SpectateAtPoint = false;
        if (const int k = m_Step == 9 && w ? OrbitIndex(m_Frame) : -1; k >= 0) {
            const glm::vec3 eye = p.Cam.Position, muzzle(w->MuzzleWorld()[3]);
            p.Spectate = p.SpectateAtPoint = true;
            p.SpectatePoint = glm::mix(eye, muzzle, 0.55f) - glm::vec3(0.0f, 0.06f, 0.0f);
            p.SpectateOffset = kOrbit[k].offset;
        }
    }
}

void CameraShots::AfterFrame(Player& p, FirstPersonWeapon* w, const Capture& capture) {
    if (!Enabled() || Done()) return;
    if (m_Step >= kFirstWeaponStep && (!w || !w->Spawned())) {
        std::cout << "[CameraShots] " << kNames[m_Step] << ": skipped (the weapon's assets are not on disk)" << std::endl;
        if (++m_Step >= kSteps) { p.ScriptedMove = false; p.ScriptAim = false; }
        m_Frame = 0;
        return;
    }
    const int frame = m_Frame++;
    bool shoot = false;
    if (m_Step == 4) {
        const float t = p.View.Dolly();
        if (!m_DollyCaught && frame > 20 && t >= 0.25f && t <= 0.5f) shoot = m_DollyCaught = true;
        if (!m_DollyCaught && frame + 1 >= kFramesPerShot) {
            Log::Error("[CameraShots] dolly_mid: never caught the dolly between 0.25 and 0.5 (at " + std::to_string(t) + ")");
            ++m_Failures;
        }
    } else {
        shoot = frame + 1 == kFramesPerShot;
    }
    if (const int k = Orbiting() && m_Step == 9 && w ? OrbitIndex(frame) : -1; k >= 0) {
        const std::string name = std::string(kNames[m_Step]) + "_orbit_" + kOrbit[k].name;
        const bool ok = capture(m_Dir, name);
        std::cout << "[CameraShots] " << name << (ok ? "" : " FAILED to capture") << std::endl;
        if (!ok) ++m_Failures;
    }
    if (shoot) {
        char info[256];
        std::snprintf(info, sizeof(info),
                      "d=%.3f dolly=%.2f side=%.2f aim=%.2f sideReach=%.2f backReach=%.2f fov=%.1f facing=%.1f camYaw=%.1f "
                      "fpRig=%d tpUpper=%d hideHead=%d",
                      p.View.Distance(), p.View.Dolly(), p.View.Side(), p.View.AimBlend(), p.View.SideReach(),
                      p.View.BackReach(), p.Cam.Fov, p.FacingYaw, p.Cam.Yaw, (int)p.ShowFirstPersonRig(),
                      (int)p.ShowThirdPersonUpperBody(), (int)p.HideThirdPersonHeadFromCamera());
        const bool ok = capture(m_Dir, kNames[m_Step]);
        std::cout << "[CameraShots] " << kNames[m_Step] << (ok ? "" : " FAILED to capture") << ": " << info << std::endl;
        if (m_Step == 11 && w) {
            // How far the crosshair's wall is, against the gun's reach.
            QueryFilter f;
            f.HitTriggers = 0;
            const glm::vec3 eye = p.Cam.Position, look = p.Cam.Front();
            RaycastHit hit;
            const bool wall = PhysicsWorld::RaycastFiltered(&eye.x, &look.x, 5.0f, f, hit) && hit.Hit;
            const glm::vec3 muzzle(w->MuzzleWorld()[3]);
            std::cout << "[CameraShots]   wall " << (wall ? hit.Distance : -1.0f) << " m ahead, muzzle "
                      << glm::dot(muzzle - eye, look) << " m ahead of the eye" << std::endl;
        }
        if (m_Step >= kFirstWeaponStep && w) {
            const WeaponAmmo& ammo = w->Controller().Ammo();
            const FirstPersonWeapon::MovementLayer& mv = w->MoveLayer();
            std::cout << "[CameraShots]   weapon: aim=" << w->AimWeight() << " fovScale=" << w->FovScale()
                      << " ammo=" << ammo.Total() << " shots=" << w->Shots().size() << " move clip=" << (int)mv.Current
                      << " t=" << mv.Time << " weight=" << mv.Weight << std::endl;
            const FirstPersonWeapon::MovementLayer::Clip want =
                m_Step == 12 ? FirstPersonWeapon::MovementLayer::Clip::Walk : FirstPersonWeapon::MovementLayer::Clip::Sprint;
            if ((m_Step == 12 || m_Step == 13) && mv.Has(want) && (mv.Current != want || mv.Weight < 0.99f)) {
                Log::Error(std::string("[CameraShots] ") + kNames[m_Step] + ": the arms are not on the movement clip");
                ++m_Failures;
            }
            if (m_Step == 10 && w->Shots().empty()) {
                Log::Error("[CameraShots] weapon_tp_shot: the scripted trigger fired no shot");
                ++m_Failures;
            }
        }
        if (!ok) ++m_Failures;
    }
    if (frame + 1 >= kFramesPerShot) {
        ++m_Step;
        m_Frame = 0;
        if (Done()) {
            p.ScriptedMove = false;
            p.ScriptAim = false;
            p.ScriptWalk = false;
            if (w) w->ClearHold();
        }
    }
}

bool CameraShots::FaceNearestWall(Player& p, float distance) {
    QueryFilter f;
    f.HitTriggers = 0;
    const glm::vec3 eye = p.Pivot;
    float best = 1e9f;
    glm::vec3 bestDir(0.0f);
    for (int k = 0; k < 144; ++k) {
        const float a = glm::radians(2.5f * k);
        const glm::vec3 dir(std::cos(a), 0.0f, std::sin(a));
        RaycastHit hit;
        if (PhysicsWorld::RaycastFiltered(&eye.x, &dir.x, 4.0f, f, hit) && hit.Hit && std::abs(hit.Normal[1]) < 0.5f &&
            hit.Distance < best) {
            best = hit.Distance;
            bestDir = dir;
        }
    }
    if (best > 4.0f) return false;
    const glm::vec3 feet = p.Feet + bestDir * (best - distance);
    PhysicsWorld::SetCharacterFootPosition(&feet.x);
    p.Feet = feet;
    p.Pivot = feet + glm::vec3(0.0f, p.EyeHeight, 0.0f);
    p.Velocity = glm::vec3(0.0f);
    p.Cam.Yaw = glm::degrees(std::atan2(bestDir.z, bestDir.x));
    p.Cam.Pitch = 0.0f;
    p.FacingYaw = WrapDegrees(p.Cam.Yaw);
    return true;
}

bool CameraShots::PlaceAgainstWall(Player& p) {
    if (!PhysicsWorld::IsActive() || !PhysicsWorld::HasCharacter()) return false;
    constexpr float kReach = 40.0f; // m: the nearest wall or trunk round the spawn (not the ground: steep faces only)
    QueryFilter f;
    f.HitTriggers = 0;
    const glm::vec3 eye = p.Pivot;
    float best = 1e9f;
    glm::vec3 bestDir(0.0f);
    for (int k = 0; k < 72; ++k) {
        const float a = glm::radians(5.0f * k);
        const glm::vec3 dir(std::cos(a), 0.0f, std::sin(a));
        RaycastHit hit;
        if (PhysicsWorld::RaycastFiltered(&eye.x, &dir.x, kReach, f, hit) && hit.Hit && hit.Distance > 1.0f &&
            std::abs(hit.Normal[1]) < 0.5f && hit.Distance < best) {
            best = hit.Distance;
            bestDir = dir;
        }
    }
    if (best > kReach) return false;
    // Facing away from it, with the point that was hit 0.75 m straight behind the right shoulder point (so the boom's
    // back leg runs into it even when it is a thin trunk), on whatever is underfoot there.
    const float yaw = std::atan2(-bestDir.z, -bestDir.x);
    const glm::vec3 right(-std::sin(yaw), 0.0f, std::cos(yaw));
    glm::vec3 feet = p.Feet + bestDir * (best - 0.75f) - right * p.View.Config.ShoulderOffset;
    const glm::vec3 from = feet + glm::vec3(0.0f, 2.0f, 0.0f), down(0.0f, -1.0f, 0.0f);
    RaycastHit ground;
    if (PhysicsWorld::RaycastFiltered(&from.x, &down.x, 6.0f, f, ground) && ground.Hit) feet.y = ground.Point[1] + 0.02f;
    PhysicsWorld::SetCharacterFootPosition(&feet.x);
    p.Feet = feet;
    p.Pivot = feet + glm::vec3(0.0f, p.EyeHeight, 0.0f);
    p.Velocity = glm::vec3(0.0f);
    p.Cam.Yaw = glm::degrees(yaw);
    p.Cam.Pitch = -4.0f;
    p.FacingYaw = WrapDegrees(p.Cam.Yaw);
    std::cout << "[CameraShots] tp_wall: a wall " << best << " m from the spawn's eye; the player stands 0.75 m short "
              << "of it, facing away" << std::endl;
    return true;
}
