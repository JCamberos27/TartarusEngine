#include "Tests/CameraShots.h"

#include "Log.h"
#include "PhysicsTypes.h"
#include "PhysicsWorld.h"
#include "Player.h"

#include <cmath>
#include <cstdio>
#include <iostream>

namespace {
const char* const kNames[] = {"fp", "tp_right", "tp_left", "tp_aim", "dolly_mid", "tp_wall"};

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

void CameraShots::BeforeFrame(Player& p) {
    if (!Enabled() || Done()) return;
    if (m_Frame == 0) {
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
}

void CameraShots::AfterFrame(Player& p, const Capture& capture) {
    if (!Enabled() || Done()) return;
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
        if (!ok) ++m_Failures;
    }
    if (frame + 1 >= kFramesPerShot) {
        ++m_Step;
        m_Frame = 0;
        if (Done()) { p.ScriptedMove = false; p.ScriptAim = false; }
    }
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
