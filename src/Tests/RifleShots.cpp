// TARTARUS_RIFLE_SHOTS: the locomotion harness (LocomotionShots.h) with the body armed. The segments, and the per-step
// log of the gun's measures the proof's numbers come from.
#include "Tests/LocomotionShots.h"

#include "Animation/AnimGraph.h"
#include "Game/Weapons/FirstPersonWeapon.h"
#include "Game/ViewMotion.h"
#include "Renderer/FxSpriteRenderer.h"
#include "SceneRender/Renderer.h"
#include "Core/Env.h"
#include "Core/Profiler.h"
#include "Components.h"
#include "World.h"
#include "PhysicsTypes.h"
#include "PhysicsWorld.h"
#include "Player.h"
#include "PlayerBody.h"
#include "Renderer/Model.h"
#include "Renderer/ModelMesh.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>

namespace {
// shoulder: how far the camera sits off the shoulder (wide, it sees the gun side on past the back).
void Boom(Player& p, float back, float pitch, float shoulder = 0.35f) {
    p.View.Config.BoomLength = p.View.Config.AimBoomLength = back;
    p.View.Config.ShoulderOffset = p.View.Config.AimShoulderOffset = shoulder;
    p.View.Config.ShoulderHeight = p.View.Config.AimShoulderHeight = 0.0f;
    p.Cam.Pitch = pitch;
}

void Move(Player& p, glm::vec2 move, bool walk = false, bool sprint = false, bool crouch = false, bool aim = false) {
    p.ScriptedMove = true;
    p.ScriptMove = move;
    p.ScriptWalk = walk;
    p.ScriptSprint = sprint;
    p.ScriptCrouch = crouch;
    p.ScriptJump = false;
    p.ScriptAim = aim;
    p.ScriptToggleView = p.ScriptSwapShoulder = false;
}

// The 8 ways, clockwise from forward (x right, y forward).
glm::vec2 Way(int i) {
    const float a = glm::radians(45.0f * (float)i);
    return glm::vec2(std::sin(a), std::cos(a));
}
const char* WayName(int i) {
    static const char* names[] = {"F", "FR", "R", "BR", "B", "BL", "L", "FL"};
    return names[i & 7];
}
// The order the 8-way segments walk them: each way then its opposite, so the body ends where it began.
const int kWayOrder[8] = {2, 6, 0, 4, 1, 5, 3, 7};
} // namespace

bool LocomotionShots::FaceTree(Player& p, float distance) {
    if (!PhysicsWorld::IsActive()) return false;
    QueryFilter f;
    f.HitTriggers = 0;
    // A thin collider (a trunk, a post) at chest height whose right edge the camera's line clears while the muzzle's
    // runs into it: looked for from rings of spots around the runway (which is chosen clear).
    const glm::vec3 home = p.Feet;
    auto hitWithin = [&](const glm::vec3& from, const glm::vec3& dir, float range, float& d) {
        RaycastHit h;
        if (!PhysicsWorld::RaycastFiltered(&from.x, &dir.x, range, f, h) || !h.Hit) return false;
        d = h.Distance;
        return true;
    };
    for (int ring = 0; ring <= 8; ++ring)
        for (int s = 0; s < (ring == 0 ? 1 : 12); ++s) {
            const float b = glm::radians(30.0f * (float)s);
            const glm::vec3 eye = home + glm::vec3(std::cos(b), 0.0f, std::sin(b)) * (3.0f * (float)ring) + glm::vec3(0.0f, 1.4f, 0.0f);
            for (int k = 0; k < 72; ++k) {
                const float a = glm::radians(5.0f * (float)k);
                const glm::vec3 dir(std::cos(a), 0.0f, std::sin(a)), right(-dir.z, 0.0f, dir.x);
                float d = 0.0f, side = 0.0f, back = 0.0f;
                if (!hitWithin(eye + right * 0.2f, dir, 6.0f, d) || d < distance + 0.5f) continue; // on the muzzle's line
                if (hitWithin(eye + right * 0.42f, dir, d + 3.0f, side)) continue;               // the camera's line: clear
                const glm::vec3 feetEye = eye + dir * (d - distance);
                if (hitWithin(feetEye, -dir, distance + 2.5f, back)) continue;                  // room behind for the camera
                if (hitWithin(feetEye - right * 0.3f, dir, distance + 0.5f, side) && side < distance - 0.2f) continue;
                glm::vec3 feet(feetEye.x, home.y, feetEye.z);
                const glm::vec3 from = feet + glm::vec3(0.0f, 2.0f, 0.0f), down(0.0f, -1.0f, 0.0f);
                RaycastHit ground;
                if (!PhysicsWorld::RaycastFiltered(&from.x, &down.x, 6.0f, f, ground) || !ground.Hit) continue;
                feet.y = ground.Point[1] + 0.05f;
                PhysicsWorld::SetCharacterFootPosition(&feet.x);
                p.Feet = feet;
                p.Pivot = feet + glm::vec3(0.0f, p.EyeHeight, 0.0f);
                p.Velocity = glm::vec3(0.0f);
                p.Cam.Yaw = p.FacingYaw = glm::degrees(std::atan2(dir.z, dir.x));
                std::cout << "[RifleShots] facing a thin collider " << distance << " m off (" << d << " m from a spot "
                          << 3.0f * (float)ring << " m from the runway)" << std::endl;
                return true;
            }
        }
    return false;
}

void LocomotionShots::BuildRifle() {
    const glm::vec2 right(1.0f, 0.0f), left(-1.0f, 0.0f), fwd(0.0f, 1.0f), none(0.0f);
    auto seg = [&](const char* name, int frames, std::function<void(Player&, PlayerBody*, int)> drive, std::vector<Shot> shots = {}) {
        m_Segs.push_back({name, frames, true, std::move(drive), std::move(shots)});
    };
    // The gun's input this step (presses for one step).
    auto gun = [this]() -> WeaponInput* { return m_Weapon ? &m_Weapon->ScriptInput : nullptr; };
    auto mode = [this](WeaponFireMode m) {
        if (m_Weapon && m_Weapon->Controller().Mode() != m) m_Weapon->ScriptInput.ModePressed = true;
    };
    auto drawn = [this]() { return m_Weapon && !m_Weapon->Controller().Holstered(); };
    auto full = [this]() {
        if (m_Weapon) m_Weapon->Controller().SetAmmo({m_Weapon->Definition().Fire.Magazine, m_Weapon->Definition().Fire.Chamber});
    };
    // Down the runway (the aim segments: the facing is the camera's, so the camera looks the way the moves go).
    auto downRunway = [this](Player& p, float back, float pitch) {
        GoHome(p);
        p.Cam.Yaw = p.FacingYaw = m_Heading + 90.0f;
        p.View.SetThirdPerson(true);
        p.View.SetShoulder(1.0f);
        Boom(p, back, pitch);
        p.View.Snap();
    };

    // ---- Relaxed, from the side ----
    seg("rifle setup", 140, [=](Player& p, PlayerBody* b, int f) {
        if (f == 0) {
            p.View.SetThirdPerson(true);
            p.View.SetShoulder(1.0f);
            Boom(p, 3.4f, -10.0f);
            FindRunway(p);
            p.View.Snap();
            if (b) b->ResetMeters();
            if (b) b->FirstPersonRelaxedIdle = Env::Int(Env::Var::FpRelaxedIdle, 1) != 0;
            if (m_Weapon) m_Weapon->SetStrideLock(Env::Int(Env::Var::FpStrideLock, 1) != 0);
            if (b) b->FirstPersonShoulderHoldHip = Env::Float(Env::Var::FpShoulderHoldHip, b->FirstPersonShoulderHoldHip);
            if (const std::string up = Env::Str(Env::Var::FpHoldUp); m_Weapon && up.find(',') != std::string::npos) {
                // knee,lag; a part that isn't a number keeps its value (strtof: never throws)
                char* end = nullptr;
                const std::string knee = up.substr(0, up.find(',')), lag = up.substr(up.find(',') + 1);
                if (const float v = std::strtof(knee.c_str(), &end); end != knee.c_str()) m_Weapon->HoldPitchUpKnee = v;
                if (const float v = std::strtof(lag.c_str(), &end); end != lag.c_str()) m_Weapon->HoldPitchUpLag = v;
            }
        }
        if (f == 1 && !drawn())
            if (WeaponInput* w = gun()) w->HolsterPressed = true; // draw
        if (f == 2) full();
        Move(p, none);
    }, {{130, "rifle_relaxed_idle"}});
    seg("rifle walk", 210, [=](Player& p, PlayerBody*, int) { Move(p, right, true); }, {{190, "rifle_relaxed_walk"}});
    seg("rifle jog", 180, [=](Player& p, PlayerBody*, int) { Move(p, right); }, {{14, "rifle_relaxed_jog_start"}, {160, "rifle_relaxed_jog"}});
    seg("rifle run", 180, [=](Player& p, PlayerBody*, int) { Move(p, right, false, true); }, {{160, "rifle_relaxed_run"}});
    seg("rifle stop", 100, [=](Player& p, PlayerBody*, int) { Move(p, none); }, {{20, "rifle_relaxed_stop"}, {90, "rifle_relaxed_stopped"}});
    // Third-person gaits with any gun (TARTARUS_SHOTS_FROM / _UNTIL "tp gaits", TARTARUS_WEAPON the gun): walk, jog and
    // sprint, each from home, from the side and the front right (*_q34); then from standing into a sprint (still every 6
    // steps through the hold's sprint start) and let go to a stop (through its sprint stop); and one settled sprint cycle.
    {
        std::vector<Shot> shots;
        for (const auto& [at, gait] : {std::pair{150, "walk"}, std::pair{310, "jog"}, std::pair{470, "sprint"}}) {
            shots.push_back({at, std::string("tp_") + gait + "_cs"});
            shots.push_back({at + 4, std::string("tp_") + gait + "_q34"});
        }
        for (int k = 0; k <= 60; k += 6) {
            char n[48];
            std::snprintf(n, sizeof(n), "tp_tosprint_%02d_cs", k);
            shots.push_back({560 + k, n});
            std::snprintf(n, sizeof(n), "tp_tostop_%02d_cs", k);
            shots.push_back({700 + k, n});
        }
        for (int k = 0; k <= 72; k += 8) { // one whole sprint cycle, settled
            char n[48];
            std::snprintf(n, sizeof(n), "tp_sprintcyc_%02d_cs", k);
            shots.push_back({400 + k, n});
        }
        seg("tp gaits", 820, [=](Player& p, PlayerBody*, int f) {
            if (f == 0 || f == 160 || f == 320 || f == 480) {
                GoHome(p);
                p.View.SetThirdPerson(true);
                p.View.SetShoulder(1.0f);
                Boom(p, 3.4f, -8.0f);
                p.View.Snap();
            }
            if (f < 160) Move(p, right, true);
            else if (f < 320) Move(p, right);
            else if (f < 480) Move(p, right, false, true);
            else Move(p, f >= 560 && f < 700 ? right : none, false, f >= 560 && f < 700);
        }, std::move(shots));
        m_Segs.back().Video = false;
    }

    // ---- Aim ----
    seg("aim idle", 200, [=](Player& p, PlayerBody*, int f) {
        if (f == 0) downRunway(p, 3.0f, -8.0f);
        if (f == 110 || f == 155) { // then wide off either shoulder: the gun side on
            p.View.SetShoulder(f == 110 ? 1.0f : -1.0f);
            Boom(p, 1.9f, -10.0f, 1.3f);
            p.View.Snap();
        }
        Move(p, none, false, false, false, true);
    }, {{100, "rifle_aim_idle"}, {150, "rifle_aim_idle_right"}, {195, "rifle_aim_idle_left"}});
    for (int gait = 0; gait < 2; ++gait) {
        const int per = gait == 0 ? 80 : 64;
        std::vector<Shot> shots;
        for (int k = 0; k < 8; ++k)
            shots.push_back({k * per + per - 12, std::string("rifle_aim_") + (gait ? "jog_" : "walk_") + WayName(kWayOrder[k])});
        seg(gait == 0 ? "aim walk 8-way" : "aim jog 8-way", per * 8, [=](Player& p, PlayerBody*, int f) {
            if (f == 0) downRunway(p, 3.0f, -8.0f);
            Move(p, Way(kWayOrder[std::min(7, f / per)]), gait == 0, false, false, true);
        }, shots);
    }
    seg("aim sweep", 420, [=](Player& p, PlayerBody*, int f) {
        if (f == 0) downRunway(p, 3.0f, 0.0f);
        // Pitch down to up and back over 3 s, then the view yaws 75 degrees either way of the facing (the body holds
        // until its turn in place).
        const float t = (float)f / 60.0f;
        if (f < 180) p.Cam.Pitch = -60.0f * std::cos(6.2831853f * t / 3.0f);
        else {
            p.Cam.Pitch = -5.0f;
            p.Cam.Yaw = m_Heading + 90.0f + 75.0f * std::sin(6.2831853f * (t - 3.0f) / 4.0f);
        }
        Move(p, none, false, false, false, true);
    }, {{2, "rifle_aim_down"}, {90, "rifle_aim_up"}, {240, "rifle_aim_right"}, {360, "rifle_aim_left"}});

    // ---- Fire ----
    seg("fire single", 180, [=](Player& p, PlayerBody*, int f) {
        if (f == 0) {
            downRunway(p, 3.0f, -5.0f);
            full();
        }
        if (f == 1) mode(WeaponFireMode::Semi);
        if (WeaponInput* w = gun(); w && (f == 30 || f == 70 || f == 110 || f == 125))
            w->FirePressed = w->FireHeld = true;
        Move(p, none, false, false, false, true);
    }, {{33, "rifle_fire_single_kick"}, {60, "rifle_fire_single_recovered"}});
    seg("fire auto", 160, [=](Player& p, PlayerBody*, int f) {
        if (f == 1) mode(WeaponFireMode::Auto);
        if (WeaponInput* w = gun(); w && f >= 20 && f < 80) {
            w->FireHeld = true;
            w->FirePressed = f == 20;
        }
        Move(p, none, false, false, false, true);
    }, {{50, "rifle_fire_auto"}, {79, "rifle_fire_auto_end"}});
    seg("fire auto from the hip", 230, [=](Player& p, PlayerBody*, int f) { // (to the gun lowered: kReadySeconds after the last shot)
        if (f == 0) full();
        if (WeaponInput* w = gun(); w && f >= 30 && f < 80) {
            w->FireHeld = true;
            w->FirePressed = f == 30;
        }
        Move(p, none); // no Aim: the shot brings the gun up for a second
    }, {{20, "rifle_hip_before_fire"}, {55, "rifle_fire_from_hip"}, {220, "rifle_hip_after_hold"}});
    seg("fire jogging", 240, [=](Player& p, PlayerBody*, int f) {
        if (f == 0) {
            downRunway(p, 3.4f, -8.0f);
            full();
        }
        if (WeaponInput* w = gun()) {
            if (f >= 40 && f < 100) {
                w->FireHeld = true;
                w->FirePressed = f == 40;
            }
            if (f == 150) mode(WeaponFireMode::Semi);
            if (f == 170 || f == 200) w->FirePressed = w->FireHeld = true;
        }
        Move(p, fwd, false, false, false, f >= 20 && f < 120);
    }, {{70, "rifle_fire_jog_auto"}, {173, "rifle_fire_jog_single"}});

    // ---- Reloads ----
    seg("tac reload", 240, [=](Player& p, PlayerBody*, int f) {
        if (f == 0) {
            downRunway(p, 1.9f, -14.0f);
            p.View.SetShoulder(-1.0f); // the left side: the left hand's work on the magazine
            Boom(p, 1.9f, -14.0f, 1.3f);
            p.View.Snap();
            mode(WeaponFireMode::Auto);
            if (m_Weapon) m_Weapon->Controller().SetAmmo({12, true});
        }
        if (WeaponInput* w = gun(); w && f == 10) w->ReloadPressed = true;
        Move(p, none, false, false, false, true);
    }, {{10 + 30, "rifle_tac_reading"}, {10 + 56, "rifle_tac_mag_out"}, {10 + 80, "rifle_tac_insert"}, {10 + 94, "rifle_tac_mag_in"},
        {10 + 150, "rifle_tac_end"}});
    seg("empty reload", 280, [=](Player& p, PlayerBody*, int f) {
        if (f == 0) {
            downRunway(p, 1.9f, -14.0f);
            Boom(p, 1.9f, -14.0f, 1.3f); // the right side, wide
            p.View.Snap();
            if (m_Weapon) m_Weapon->Controller().SetAmmo({0, false});
        }
        if (WeaponInput* w = gun(); w && f == 10) w->ReloadPressed = true;
        Move(p, none, false, false, false, true);
    }, {{10 + 31, "rifle_empty_mag_out"}, {10 + 92, "rifle_empty_insert"}, {10 + 103, "rifle_empty_mag_in"}, {10 + 150, "rifle_empty_bolt"}});
    seg("tac reload jogging", 260, [=](Player& p, PlayerBody*, int f) {
        if (f == 0) {
            downRunway(p, 3.4f, -8.0f);
            if (m_Weapon) m_Weapon->Controller().SetAmmo({12, true});
        }
        if (WeaponInput* w = gun(); w && f == 30) w->ReloadPressed = true;
        Move(p, f < 220 ? fwd : none);
    }, {{30 + 56, "rifle_reload_jog_mag_out"}, {30 + 94, "rifle_reload_jog_mag_in"}});
    seg("reload crouched", 260, [=](Player& p, PlayerBody*, int f) {
        if (f == 0) {
            downRunway(p, 1.9f, -14.0f);
            p.View.SetShoulder(-1.0f);
            Boom(p, 1.9f, -14.0f, 1.3f);
            p.View.Snap();
            if (m_Weapon) m_Weapon->Controller().SetAmmo({0, false});
        }
        if (WeaponInput* w = gun(); w && f == 40) w->ReloadPressed = true;
        Move(p, none, false, false, true, true);
    }, {{30, "rifle_crouch_aim"}, {40 + 31, "rifle_crouch_reload_mag_out"}, {40 + 103, "rifle_crouch_reload_mag_in"}});
    seg("crouch aim walk", 260, [=](Player& p, PlayerBody*, int f) {
        if (f == 0) full();
        Move(p, f < 40 ? none : (f < 150 ? right : left), true, false, true, true);
    }, {{120, "rifle_crouch_aim_walk_R"}, {230, "rifle_crouch_aim_walk_L"}});
    // Seen from the front: not aiming (so the facing holds while the camera goes round), a tac reload from his front
    // left, then an empty one from his front right.
    seg("reloads from the front", 520, [=](Player& p, PlayerBody*, int f) {
        if (f == 0 || f == 260) {
            if (f == 0) GoHome(p);
            p.FacingYaw = m_Heading + 90.0f;
            p.Cam.Yaw = m_Heading + 90.0f + (f == 0 ? 150.0f : -150.0f);
            p.View.SetShoulder(1.0f);
            Boom(p, 2.0f, -12.0f);
            p.View.Snap();
            if (m_Weapon) m_Weapon->Controller().SetAmmo(f == 0 ? WeaponAmmo{12, true} : WeaponAmmo{0, false});
        }
        if (WeaponInput* w = gun(); w && (f == 20 || f == 280)) w->ReloadPressed = true;
        Move(p, none);
    }, {{20 + 30, "rifle_front_tac_reading"}, {20 + 56, "rifle_front_tac_mag_out"}, {20 + 72, "rifle_front_tac_to_pouch"},
        {20 + 80, "rifle_front_tac_insert"}, {20 + 94, "rifle_front_tac_mag_in"}, {20 + 160, "rifle_front_tac_end"},
        {280 + 31, "rifle_front_empty_mag_out"}, {280 + 92, "rifle_front_empty_insert"}, {280 + 103, "rifle_front_empty_mag_in"},
        {280 + 150, "rifle_front_empty_bolt"}});

    // ---- Holster, unarmed, draw ----
    seg("holster", 200, [=](Player& p, PlayerBody*, int f) {
        if (f == 0) {
            GoHome(p);
            p.Cam.Yaw = p.FacingYaw = m_Heading + 45.0f; // from behind: the gun goes onto the back
            p.View.SetShoulder(1.0f);
            Boom(p, 2.8f, -10.0f);
            p.View.Snap();
        }
        if (WeaponInput* w = gun(); w && f == 20 && drawn()) w->HolsterPressed = true;
        Move(p, none);
    }, {{20 + 14, "rifle_holster_reach"}, {20 + 28, "rifle_holster_release"}, {20 + 60, "rifle_holster_arm_back"}, {190, "unarmed_gun_on_back"}});
    seg("unarmed jog", 200, [=](Player& p, PlayerBody*, int f) {
        if (f == 0) {
            GoHome(p);
            p.View.Snap();
        }
        Move(p, f < 160 ? right : none);
    }, {{140, "unarmed_jog_gun_on_back"}});
    seg("draw", 220, [=](Player& p, PlayerBody*, int f) {
        if (f == 0) {
            GoHome(p);
            p.Cam.Yaw = p.FacingYaw = m_Heading + 45.0f;
            p.View.Snap();
        }
        if (WeaponInput* w = gun(); w && f == 20 && !drawn()) w->HolsterPressed = true;
        Move(p, none);
    }, {{20 + 12, "rifle_draw_reach"}, {20 + 26, "rifle_draw_grab"}, {20 + 46, "rifle_draw_end"}, {20 + 90, "rifle_draw_settled"}});
    seg("draw and idle", 360, [=](Player& p, PlayerBody*, int f) { // holstered at 1, drawn at 100, then 3 s standing still
        if (f == 0) {
            GoHome(p);
            p.Cam.Yaw = p.FacingYaw = m_Heading;
            Boom(p, 3.4f, -10.0f);
            p.View.Snap();
        }
        if (WeaponInput* w = gun(); w && ((f == 1 && drawn()) || (f == 100 && !drawn()))) w->HolsterPressed = true;
        Move(p, none);
    }, {{100 + 30, "rifle_drawidle_grab"}, {100 + 70, "rifle_drawidle_end"}, {100 + 120, "rifle_drawidle_1s"}, {355, "rifle_drawidle_3s"}});
    // Crouched: the holster pressed once the crouch has settled (the body still lowers for over a second after it starts),
    // the draw from the crouch, and a crouch mid-holster / stand mid-draw. From behind and to the right, lower and wider.
    seg("crouched holster", 170, [=](Player& p, PlayerBody*, int f) {
        if (f == 0) {
            GoHome(p);
            p.Cam.Yaw = p.FacingYaw = m_Heading + 45.0f;
            Boom(p, 2.8f, -20.0f);
            p.View.Snap();
        }
        if (WeaponInput* w = gun(); w && f == 100 && drawn()) w->HolsterPressed = true;
        Move(p, none, false, false, true);
    }, {{100 + 14, "rifle_crouch_holster_reach"}, {100 + 28, "rifle_crouch_holster_release"}, {166, "rifle_crouch_on_back"}});
    seg("crouched draw", 170, [=](Player& p, PlayerBody*, int f) {
        if (f == 0) {
            GoHome(p);
            p.Cam.Yaw = p.FacingYaw = m_Heading + 45.0f;
            Boom(p, 2.8f, -20.0f);
            p.View.Snap();
        }
        if (WeaponInput* w = gun(); w && f == 20 && !drawn()) w->HolsterPressed = true;
        Move(p, none, false, false, true);
    }, {{20 + 18, "rifle_crouch_draw_grab"}, {20 + 46, "rifle_crouch_draw_end"}, {20 + 120, "rifle_crouch_draw_settled"}});
    seg("crouch mid-holster, stand mid-draw", 260, [=](Player& p, PlayerBody*, int f) {
        if (f == 0) {
            GoHome(p);
            p.Cam.Yaw = p.FacingYaw = m_Heading + 45.0f;
            Boom(p, 2.8f, -20.0f);
            p.View.Snap();
        }
        // standing holster at 20, crouch at 32 (mid-holster); crouched draw at 120, stand at 140 (mid-draw)
        if (WeaponInput* w = gun(); w && ((f == 20 && drawn()) || (f == 120 && !drawn()))) w->HolsterPressed = true;
        Move(p, none, false, false, (f >= 32 && f < 140));
    }, {{40, "rifle_crouch_mid_holster"}, {150, "rifle_stand_mid_draw"}, {250, "rifle_mid_settled"}});
    seg("holster and draw walking", 260, [=](Player& p, PlayerBody*, int f) {
        if (f == 0) {
            GoHome(p);
            p.Cam.Yaw = p.FacingYaw = m_Heading;
            Boom(p, 3.4f, -10.0f);
            p.View.Snap();
        }
        if (WeaponInput* w = gun(); w && (f == 30 || f == 140)) w->HolsterPressed = true;
        Move(p, f < 240 ? right : none, true);
    }, {{30 + 30, "rifle_holster_walking"}, {140 + 30, "rifle_draw_walking"}});

    // ---- Transitions: walking fire, turns in place, stand <-> crouch, sprint -> aim ----
    // Walking aimed (strafing right) from 20: a single at 40, an auto burst 100-130, walking on after it, stopped at 160
    // while the recoil still fades (it holds a second past the last shot), the aim held to the end.
    seg("aim walk fire", 260, [=](Player& p, PlayerBody*, int f) {
        if (f == 0) {
            downRunway(p, 3.0f, -8.0f);
            full();
        }
        if (f == 1) mode(WeaponFireMode::Semi);
        if (f == 90) mode(WeaponFireMode::Auto);
        if (WeaponInput* w = gun()) {
            if (f == 40) w->FirePressed = w->FireHeld = true;
            if (f >= 100 && f <= 130) {
                w->FireHeld = true;
                w->FirePressed = f == 100;
            }
        }
        Move(p, f >= 20 && f < 160 ? right : none, true, false, false, true);
    }, {{42, "rifle_aimwalk_single_kick"}, {115, "rifle_aimwalk_auto"}, {175, "rifle_aimwalk_stopped"}});
    // Turns in place, standing then crouched. Relaxed, the facing holds while the view swings (third person relaxed has
    // no turn in place): the view goes 110 degrees right at 20-40, aim is pressed at 70 (the body turns to it from a
    // still stance) and let go at 150; then 110 left at 170-190, aim at 220, let go at 300.
    for (int crouch = 0; crouch < 2; ++crouch) {
        const bool c = crouch == 1;
        seg(c ? "relaxed turn, crouched" : "relaxed turn", 330, [=](Player& p, PlayerBody*, int f) {
            if (f == 0) downRunway(p, 3.0f, -8.0f);
            if (f >= 20 && f < 40) p.Cam.Yaw += 110.0f / 20.0f;
            if (f >= 170 && f < 190) p.Cam.Yaw -= 110.0f / 20.0f;
            Move(p, none, false, false, c, (f >= 70 && f < 150) || (f >= 220 && f < 300));
        }, {{c ? 90 : 88, c ? "rifle_relturn_c_right" : "rifle_relturn_right"}, {c ? 240 : 238, c ? "rifle_relturn_c_left" : "rifle_relturn_left"}});
        // Aimed: the view 110 degrees right at 20-40 (the body turns in place after it), back left at 150-170.
        seg(c ? "aim turn right, crouched" : "aim turn right", 260, [=](Player& p, PlayerBody*, int f) {
            if (f == 0) downRunway(p, 3.0f, -8.0f);
            if (f >= 20 && f < 40) p.Cam.Yaw += 110.0f / 20.0f;
            if (f >= 150 && f < 170) p.Cam.Yaw -= 110.0f / 20.0f;
            Move(p, none, false, false, c, true);
        }, {{c ? 62 : 60, c ? "rifle_aimturn_c_right" : "rifle_aimturn_right"}});
    }
    // Stand <-> crouch in place: relaxed (down at 30, up at 110, down at 190, up at 250), then the same aimed.
    for (int aimed = 0; aimed < 2; ++aimed) {
        const bool a = aimed == 1;
        seg(a ? "aimed stand crouch" : "relaxed stand crouch", 320, [=](Player& p, PlayerBody*, int f) {
            if (f == 0) downRunway(p, 3.0f, -8.0f);
            Move(p, none, false, false, (f >= 30 && f < 110) || (f >= 190 && f < 250), a);
        }, {{a ? 50 : 48, a ? "rifle_aim_crouch_down" : "rifle_rel_crouch_down"}, {a ? 130 : 128, a ? "rifle_aim_crouch_up" : "rifle_rel_crouch_up"}});
    }
    // Sprint -> aim: sprinting from 20, aim pressed at 100 (jogging on aimed), stopped at 160, aim let go at 200.
    seg("sprint to aim", 230, [=](Player& p, PlayerBody*, int f) {
        if (f == 0) downRunway(p, 3.4f, -8.0f);
        Move(p, f >= 20 && f < 160 ? fwd : none, false, f < 100, false, f >= 100 && f < 200);
    }, {{106, "rifle_sprint_to_aim"}});
    // Sprinting, then aim and the key let go together at 100 (aimed to a stop), aim let go at 170.
    seg("sprint to aim, stopping", 200, [=](Player& p, PlayerBody*, int f) {
        if (f == 0) downRunway(p, 3.4f, -8.0f);
        Move(p, f >= 20 && f < 100 ? fwd : none, false, f < 100, false, f >= 100 && f < 170);
    }, {{110, "rifle_sprint_to_aim_stop"}});

    // ---- Views and the shot ----
    seg("first / third person dolly", 260, [=](Player& p, PlayerBody*, int f) {
        if (f == 0) {
            downRunway(p, 2.2f, -6.0f);
            full();
        }
        Move(p, none);
        p.ScriptToggleView = f == 20 || f == 150; // into first person, and back out
    }, {{24, "rifle_dolly_in_mid"}, {120, "rifle_fp_idle"}, {156, "rifle_dolly_out_mid"}, {162, "rifle_dolly_out_2"},
        {168, "rifle_dolly_out_3"}, {176, "rifle_dolly_out_4"}, {190, "rifle_dolly_out_5"}, {250, "rifle_tp_again"}});
    // The same walking, and V again mid-way (the camera turns round): in at 30, out at 150, in at 230 and back out at 245.
    seg("view switch walking", 360, [=](Player& p, PlayerBody*, int f) {
        if (f == 0) {
            downRunway(p, 2.2f, -6.0f);
            full();
        }
        Move(p, f >= 10 && f < 330 ? glm::vec2(0.0f, 1.0f) : none, true);
        p.ScriptToggleView = f == 30 || f == 150 || f == 230 || f == 245;
    }, {{40, "view_walk_in_mid"}, {160, "view_walk_out_mid"}, {250, "view_walk_turned"}});
    // First person at the hip, the mouse looking round: pitch all the way down to up and back (3 s), yaw 75 degrees either way (4 s),
    // then quick 30 degree flicks (2 s). The view model should hold its pose on the camera (rig_cam_* in rifle_frames.csv).
    seg("first person look around", 540, [=](Player& p, PlayerBody*, int f) {
        if (f == 0) {
            downRunway(p, 3.0f, 0.0f);
            p.View.SetThirdPerson(false);
            p.View.Snap();
        }
        const float t = (float)f / 60.0f;
        if (f < 180) p.Cam.Pitch = -89.0f * std::cos(6.2831853f * t / 3.0f);
        else if (f < 420) {
            p.Cam.Pitch = -5.0f;
            p.Cam.Yaw = m_Heading + 90.0f + 75.0f * std::sin(6.2831853f * (t - 3.0f) / 4.0f);
        } else {
            const int k = (f - 420) / 20, i = (f - 420) % 20;
            const float a = std::min(1.0f, (float)i / 6.0f) * 30.0f;
            p.Cam.Yaw = m_Heading + 90.0f + ((k % 2) == 0 ? a - 15.0f : 15.0f - a);
        }
        Move(p, none, false, false, false, false);
    }, {{2, "rifle_fp_look_down"}, {90, "rifle_fp_look_up"}, {240, "rifle_fp_look_right"}, {360, "rifle_fp_look_left"},
        {424, "rifle_fp_flick"}});
    // Then all the way up and held there (2 s), and at 75 degrees (1 s): the hold must sit still.
    seg("first person look up hold", 210, [=](Player& p, PlayerBody*, int f) {
        if (f == 0) {
            p.View.SetThirdPerson(false);
            p.View.Snap();
        }
        p.Cam.Yaw = m_Heading + 90.0f;
        p.Cam.Pitch = f < 30 ? -5.0f + 94.0f * glm::smoothstep(0.0f, 1.0f, (float)f / 30.0f) : (f < 150 ? 89.0f : 75.0f);
        Move(p, none, false, false, false, false);
    }, {{100, "rifle_fp_up_hold"}, {190, "rifle_fp_up75_hold"}});
    seg("first person fire", 200, [=](Player& p, PlayerBody*, int f) {
        if (f == 0) {
            p.View.SetThirdPerson(false);
            p.View.Snap();
        }
        if (WeaponInput* w = gun(); w && f >= 40 && f < 90) {
            w->FireHeld = true;
            w->FirePressed = f == 40;
        }
        if (WeaponInput* w = gun(); w && f == 120) w->ReloadPressed = true;
        Move(p, none, false, false, false, f < 100);
    }, {{60, "rifle_fp_fire"}, {120 + 60, "rifle_fp_reload"}});
    // The last round: a gun with a last-shot pose (the pistol's slide) stays open on the empty gun until the reload.
    seg("first person last shot", 420, [=](Player& p, PlayerBody*, int f) {
        if (f == 0) {
            p.View.SetThirdPerson(false);
            p.View.Snap();
            mode(WeaponFireMode::Semi);
            if (m_Weapon) m_Weapon->Controller().SetAmmo({0, true});
        }
        if (WeaponInput* w = gun(); w && f == 30) w->FirePressed = w->FireHeld = true;
        if (WeaponInput* w = gun(); w && f == 120) w->ReloadPressed = true;
        Move(p, none, false, false, false, false);
    }, {{28, "fp_last_shot_before"}, {90, "fp_last_shot_open"}, {119, "fp_last_shot_open_idle"}, {120 + 200, "fp_last_shot_reload"},
        {410, "fp_last_shot_closed"}});
    // Recoil: hip semi taps, a hip auto burst, an aimed auto burst; the view is left to climb (no look held).
    seg("first person recoil", 330, [=](Player& p, PlayerBody*, int f) {
        if (f == 0) {
            p.View.SetThirdPerson(false);
            p.View.Snap();
            p.Cam.Yaw = m_Heading + 90.0f;
            p.Cam.Pitch = 0.0f;
            full();
            mode(WeaponFireMode::Semi);
        }
        if (f == 90) mode(WeaponFireMode::Auto);
        if (f == 200) full();
        if (WeaponInput* w = gun(); w && (f == 20 || f == 50)) w->FirePressed = w->FireHeld = true;
        if (WeaponInput* w = gun(); w && ((f >= 110 && f < 150) || (f >= 240 && f < 280))) {
            w->FireHeld = true;
            w->FirePressed = f == 110 || f == 240;
        }
        Move(p, none, false, false, false, f >= 210);
    }, {{24, "rifle_recoil_semi_kick"}, {149, "rifle_recoil_hip_auto"}, {279, "rifle_recoil_ads_auto"}});
    // The muzzle flash and smoke: a hip tap, a tap with the sights up, then one in third person. Stills on the shot's own
    // frame (the flash lives ~4 frames) and once the smoke has risen.
    seg("muzzle fx", 210, [=](Player& p, PlayerBody*, int f) {
        if (f == 0) {
            p.View.SetThirdPerson(false);
            p.View.Snap();
            p.Cam.Yaw = m_Heading + 90.0f;
            p.Cam.Pitch = 0.0f;
            full();
            mode(WeaponFireMode::Semi);
        }
        if (f == 140) {
            p.View.SetThirdPerson(true);
            p.View.Snap();
        }
        if (WeaponInput* w = gun(); w && (f == 20 || f == 100 || f == 170)) w->FirePressed = w->FireHeld = true;
        Move(p, none, false, false, false, f >= 70 && f < 140);
    }, {{20, "muzzle_hip_flash"}, {21, "muzzle_hip_flash_2"}, {23, "muzzle_hip_tracer"}, {32, "muzzle_hip_smoke"},
        {100, "muzzle_ads_flash"}, {102, "muzzle_ads_tracer"}, {112, "muzzle_ads_smoke"}, {170, "muzzle_tp_flash"},
        {172, "muzzle_tp_tracer"}, {174, "muzzle_tp_tracer_2"}, {182, "muzzle_tp_smoke"}});
    // Tracers into the sky: bursts 22 degrees up from the hip (a press every 5 frames), in first person then third. The
    // rounds strike nothing: they fly on, slowing and arcing down, until they burn out. Logs the most tracers live and
    // the most CPU their flight (rays included) took in a frame.
    // The suppressor (Toggle Suppressor): on in third person from behind and side on, fired; first person aimed and at
    // the hip, fired; then off again (the gun's own muzzle back).
    seg("suppressor", 250, [=](Player& p, PlayerBody*, int f) {
        if (f == 0) {
            full();
            if (m_Weapon) {
                m_Weapon->SetFitted(-1);
                if (!m_Weapon->ToggleSlot("muzzle")) Log::Warn("[LocoShots] suppressor: this gun has no muzzle attachment");
                Log::Info("[LocoShots] suppressor: shot sound '" + m_Weapon->ShotSound() + "'");
            }
            downRunway(p, 3.0f, -8.0f);
        }
        if (f == 60) {
            p.View.SetShoulder(1.0f);
            Boom(p, 1.9f, -10.0f, 1.3f);
            p.View.Snap();
        }
        if (f == 120) {
            p.View.SetThirdPerson(false);
            p.View.Snap();
            p.Cam.Pitch = 0.0f;
        }
        if (WeaponInput* w = gun(); w && (f == 100 || f == 190)) {
            w->FireHeld = true;
            w->FirePressed = true;
        }
        if (f == 210 && m_Weapon) m_Weapon->SetFitted(-1);
        Move(p, none, false, false, false, f < 160);
    }, {{58, "supp_3p_back"}, {95, "supp_3p_side"}, {101, "supp_3p_side_fire"}, {155, "supp_fp_ads"}, {185, "supp_fp_hip"},
        {191, "supp_fp_hip_fire"}, {240, "supp_fp_off"}});

    // The kitchen's ammo boxes (the Forest's house): in front of one, first person; Interact opens it, the next takes it
    // and the gun of its caliber is filled.
    // The guns in the kitchen (Weapon Pickup): the island from the front and from the 870's side, then each gun picked
    // up with Interact from where it lies (run with TARTARUS_START_UNARMED: the player starts with none, as the game does).
    seg("kitchen guns", 560, [=](Player& p, PlayerBody*, int f) {
        static std::vector<entt::entity> s_Guns;
        static entt::entity s_Island = entt::null;
        if (!m_World) return;
        auto at = [&](const glm::vec3& local) { return glm::vec3(m_World->GetCachedWorldTransform(s_Island) * glm::vec4(local, 1.0f)); };
        // Stand at `standLocal` (island frame, on the floor) looking at `lookWorld`: first person, or over the shoulder with
        // the crosshair (the camera's ray) on it.
        auto stand = [&](const glm::vec3& standLocal, const glm::vec3& lookWorld, bool third = false) {
            glm::vec3 feet = at(standLocal);
            feet.y += 0.05f;
            PhysicsWorld::SetCharacterFootPosition(&feet.x);
            p.Feet = feet;
            p.Pivot = feet + glm::vec3(0.0f, p.EyeHeight, 0.0f);
            p.Velocity = glm::vec3(0.0f);
            const glm::vec3 to = lookWorld - p.Pivot;
            p.Cam.Yaw = p.FacingYaw = glm::degrees(std::atan2(to.z, to.x));
            p.Cam.Pitch = glm::degrees(std::atan2(to.y, glm::length(glm::vec2(to.x, to.z))));
            p.View.SetThirdPerson(third);
            p.View.Snap();
        };
        // The crosshair (the camera's ray) on `lookWorld`, from where the camera is now: over the shoulder it moves with
        // the turn, and in first person it is the body's head, forward of the pivot looking down at the counter (a few
        // frames running, each from where the last left it).
        auto aimCamera = [&](const glm::vec3& lookWorld) {
            const glm::vec3 c = lookWorld - p.Cam.Position;
            p.Cam.Yaw = glm::degrees(std::atan2(c.z, c.x));
            p.Cam.Pitch = glm::degrees(std::atan2(c.y, glm::length(glm::vec2(c.x, c.z))));
            p.View.Snap();
        };
        if (f == 0) {
            s_Guns.clear();
            s_Island = entt::null;
            // Each suppressor picked up with its gun in hand: it goes on at once.
            const std::pair<const char*, const char*> order[] = {
                {"weapons/aks74u.weapon.json", ""}, {"weapons/aks74u.weapon.json", "pbs4"}, {"weapons/makarov.weapon.json", ""},
                {"weapons/revolver38.weapon.json", ""}, {"weapons/revolver38.weapon.json", "pbs9"},
                {"weapons/remington870.weapon.json", ""}};
            for (const auto& [w, part] : order)
                for (auto e : m_World->Registry.view<WeaponPickupComponent>())
                    if (const auto& c = m_World->Registry.get<WeaponPickupComponent>(e); c.Weapon == w && c.Attachment == part) {
                        s_Guns.push_back(e);
                        if (const auto* h = m_World->Registry.try_get<HierarchyComponent>(e)) s_Island = h->Parent;
                    }
            Log::Info("[LocoShots] kitchen guns: " + std::to_string(s_Guns.size()) + " pickups");
            if (s_Guns.size() != 6 || s_Island == entt::null) return;
            stand({0.1f, 0.0f, 1.9f}, at({0.2f, 0.924f, 0.2f}));
            Log::Info(std::string("[LocoShots] kitchen guns: armed at the start: ") + (m_Weapon && m_Weapon->Spawned() ? "yes" : "no"));
        }
        if (s_Guns.size() != 6 || s_Island == entt::null) return;
        if (f == 40) stand({1.75f, 0.0f, 1.45f}, at({0.72f, 0.5f, 0.85f})); // the 870 against the island
        // Pick each up: stand in front of it, look at it, Interact.
        for (int k = 0; k < 6; ++k) {
            const int t = 80 + k * 70;
            const entt::entity g = s_Guns[k];
            const glm::vec3 gw(m_World->GetCachedWorldTransform(g)[3]);
            const glm::vec3 gl(glm::inverse(m_World->GetCachedWorldTransform(s_Island)) * glm::vec4(gw, 1.0f));
            // The Makarov and the .38 over the shoulder, the rest first person.
            const bool third = k == 2 || k == 3;
            if (f == t) stand({gl.x, 0.0f, std::max(gl.z, 0.676f) + 0.55f}, gw, third);
            if (f > t && f < t + 5) aimCamera(gw);
            if (f == t + 5) p.ScriptInteract = true;
            if (f == t + 60)
                Log::Info("[LocoShots] kitchen guns: after picking up #" + std::to_string(k + 1) + ": in hand " +
                          (m_Weapon && m_Weapon->Spawned() ? m_Weapon->Definition().DisplayName : std::string("nothing")) +
                          (m_Weapon && m_Weapon->Spawned() && m_Weapon->Fitted() >= 0
                               ? " with " + m_Weapon->Definition().Attachments[m_Weapon->Fitted()].Name : std::string()) +
                          (m_World->Registry.all_of<DeactivatedTag>(g) ? ", gone from the island" : ", STILL ON THE ISLAND"));
        }
        if (f == 515) stand({0.1f, 0.0f, 1.9f}, at({0.2f, 0.924f, 0.2f}));
        Move(p, none, false, false, false, false);
    }, {{30, "guns_island"}, {75, "guns_870"}, {140, "guns_got_1"}, {210, "guns_got_2"}, {280, "guns_got_3"}, {350, "guns_got_4"},
        {420, "guns_got_5"}, {490, "guns_got_6"}, {555, "guns_island_after"}});

    seg("kitchen ammo boxes", 200, [=](Player& p, PlayerBody*, int f) {
        static entt::entity s_Box = entt::null;
        if (f == 0) {
            s_Box = entt::null;
            if (m_World)
                for (auto e : m_World->Registry.view<AmmoBoxComponent>())
                    if (m_World->Registry.get<AmmoBoxComponent>(e).Caliber == m_Weapon->Definition().Caliber) { s_Box = e; break; }
            if (s_Box == entt::null) {
                Log::Warn("[LocoShots] kitchen ammo boxes: no box of " + (m_Weapon ? m_Weapon->Definition().Caliber : std::string("?")) + " in the scene");
            } else {
                const glm::mat4 x = m_World->GetCachedWorldTransform(s_Box);
                const glm::vec3 box(x[3]);
                glm::vec3 front(x[2]);
                front.y = 0.0f;
                front = glm::normalize(front);
                glm::vec3 feet = box + front * 0.75f;
                feet.y = box.y - 0.955f + 0.05f; // the island's floor
                PhysicsWorld::SetCharacterFootPosition(&feet.x);
                p.Feet = feet;
                p.Pivot = feet + glm::vec3(0.0f, p.EyeHeight, 0.0f);
                p.Velocity = glm::vec3(0.0f);
                const glm::vec3 to = box - p.Pivot;
                p.Cam.Yaw = p.FacingYaw = glm::degrees(std::atan2(to.z, to.x));
                p.Cam.Pitch = glm::degrees(std::atan2(to.y, glm::length(glm::vec2(to.x, to.z))));
                p.View.SetThirdPerson(false);
                p.View.Snap();
                Log::Info("[LocoShots] kitchen ammo boxes: box at " + std::to_string(box.x) + ", " + std::to_string(box.y) + ", " +
                          std::to_string(box.z));
            }
        }
        if (s_Box != entt::null && m_World && (f == 30 || f == 50 || f == 80 || f == 110 || f == 150)) {
            const auto& b = m_World->Registry.get<AmmoBoxComponent>(s_Box);
            Log::Info("[LocoShots] kitchen ammo boxes f" + std::to_string(f) + ": progress " + std::to_string(b.Progress) +
                      (m_World->Registry.all_of<DeactivatedTag>(s_Box) ? ", taken" : ""));
        }
        if (f == 20 && m_Weapon) m_Weapon->Controller().SetAmmo({3, true});
        if (f == 40) p.ScriptInteract = true; // take (a shut box goes at once; one that opens, opens)
        if (f == 130) p.ScriptInteract = true; // take, if it opened
        if (f == 199 && m_Weapon) Log::Info("[LocoShots] kitchen ammo boxes: the gun holds " + std::to_string(m_Weapon->Controller().Ammo().Total()));
        Move(p, none, false, false, false, false);
    }, {{35, "ammobox_shut"}, {60, "ammobox_after_e"}, {160, "ammobox_taken"}});

    // Bullet holes at their true size (TARTARUS_SHOTS_FROM="kitchen holes"): from ~1 m, first person, each gun in hand
    // puts a round into the wood floor, the island's cabinet front and its granite top; each new hole's decal and width
    // logged. A rifle round leaves a 3-4 cm mark in hard surfaces, a pistol's a little wider (Bullets.impacts).
    seg("kitchen holes", 420, [=](Player& p, PlayerBody*, int f) {
        static entt::entity s_Island = entt::null;
        static std::set<entt::entity> s_Seen;
        if (!m_World) return;
        if (f == 0) {
            s_Island = entt::null;
            for (auto e : m_World->Registry.view<WeaponPickupComponent>())
                if (const auto* h = m_World->Registry.try_get<HierarchyComponent>(e); h && h->Parent != entt::null) s_Island = h->Parent;
            s_Seen.clear();
            for (auto e : m_World->Registry.view<DecalComponent>()) s_Seen.insert(e);
        }
        if (s_Island == entt::null) return;
        const glm::mat4 isl = m_World->GetCachedWorldTransform(s_Island);
        auto at = [&](const glm::vec3& local) { return glm::vec3(isl * glm::vec4(local, 1.0f)); };
        auto look = [&](const glm::vec3& w) {
            const glm::vec3 c = w - p.Cam.Position;
            p.Cam.Yaw = p.FacingYaw = glm::degrees(std::atan2(c.z, c.x));
            p.Cam.Pitch = glm::degrees(std::atan2(c.y, glm::length(glm::vec2(c.x, c.z))));
        };
        // Two guns (slot 0, slot 1), three targets each, a round every 35 frames; each gun's holes a little apart.
        const int gunIdx = f < 210 ? 0 : 1, local = f % 210;
        const float dx = gunIdx == 0 ? -0.12f : 0.12f;
        const glm::vec3 targets[3] = {at({0.2f + dx, 0.0f, 1.45f}), at({0.2f + dx, 0.5f, 0.67f}), at({0.2f + dx, 0.924f, 0.45f})};
        if (local == 0) {
            if (SelectWeapon) SelectWeapon(gunIdx);
            glm::vec3 feet = at({0.2f, 0.0f, 1.75f});
            feet.y += 0.05f;
            PhysicsWorld::SetCharacterFootPosition(&feet.x);
            p.Feet = feet;
            p.Pivot = feet + glm::vec3(0.0f, p.EyeHeight, 0.0f);
            p.Velocity = glm::vec3(0.0f);
            p.View.SetThirdPerson(false);
        }
        if (local == 20) full();
        if (local >= 60) {
            const int k = std::min((local - 60) / 35, 2);
            look(targets[k]);
            p.View.Snap();
            if (WeaponInput* w = gun(); w && (local - 60) % 35 == 10 && local < 170) {
                mode(WeaponFireMode::Semi);
                w->FirePressed = w->FireHeld = true;
            }
            if ((local - 60) % 35 == 30) {
                for (auto e : m_World->Registry.view<DecalComponent>()) {
                    if (!s_Seen.insert(e).second) continue;
                    const DecalComponent* d = &m_World->Registry.get<DecalComponent>(e);
                    Log::Info("[LocoShots] kitchen holes: " + (m_Weapon && m_Weapon->Spawned() ? m_Weapon->Definition().DisplayName : std::string("?")) +
                              " target " + std::to_string(k) + ": " + d->AssetPath + " " + std::to_string(d->Size.x * 100.0f) + " x " +
                              std::to_string(d->Size.y * 100.0f) + " cm");
                }
            }
        }
        Move(p, none, false, false, false, false);
    }, {{89, "holes_a_floor"}, {124, "holes_a_cabinet"}, {159, "holes_a_counter"}, {299, "holes_b_floor"}, {334, "holes_b_cabinet"},
        {369, "holes_b_counter"}});

    seg("tracers", 330, [=](Player& p, PlayerBody*, int f) {
        static float s_Ms = 0.0f;
        static int s_Live = 0;
        if (f == 0) {
            p.View.SetThirdPerson(false);
            p.View.Snap();
            p.Cam.Yaw = m_Heading + 90.0f;
            p.Cam.Pitch = 22.0f;
            full();
            s_Ms = 0.0f;
            s_Live = 0;
        }
        if (f == 150) {
            p.View.SetThirdPerson(true);
            p.View.SetShoulder(1.0f);
            p.View.Snap();
            p.Cam.Yaw = m_Heading + 90.0f;
            p.Cam.Pitch = 22.0f;
            full();
        }
        if (WeaponInput* w = gun(); w && ((f >= 20 && f < 70) || (f >= 170 && f < 220))) {
            w->FireHeld = true;
            w->FirePressed = (f - 20) % 5 == 0;
        }
        if (m_Weapon && f > 0) {
            s_Ms = std::max(s_Ms, m_Weapon->TracerMs);
            s_Live = std::max(s_Live, m_Weapon->RoundTracers().Live());
        }
        if (f == 329) Log::Info("[LocoShots] tracers: most live " + std::to_string(s_Live) + ", most CPU " + std::to_string(s_Ms) + " ms");
        Move(p, none, false, false, false, false);
    }, {{40, "tracer_sky_fp_burst"}, {80, "tracer_sky_fp_after"}, {130, "tracer_sky_fp_late"},
        {190, "tracer_sky_tp_burst"}, {240, "tracer_sky_tp_after"}, {300, "tracer_sky_tp_late"}});
    // Where rounds land: a crate made for the test (wood: holes, chips, dust; dynamic: pushed, its holes ride it), the
    // floor just ahead, a far wall. One round each, spaced for the 870's pump.
    seg("impacts", 260, [=](Player& p, PlayerBody*, int f) {
        static entt::entity crate = entt::null;
        static glm::vec3 crateStart(0.0f), crateRest(0.0f);
        const float yaw = m_Heading + 90.0f;
        const glm::vec3 fwd3(std::cos(glm::radians(yaw)), 0.0f, std::sin(glm::radians(yaw)));
        auto aimAt = [&](const glm::vec3& t) {
            const glm::vec3 d = t - p.Pivot;
            p.Cam.Yaw = p.FacingYaw = glm::degrees(std::atan2(d.z, d.x));
            p.Cam.Pitch = glm::degrees(std::asin(std::clamp(d.y / std::max(glm::length(d), 1e-4f), -1.0f, 1.0f)));
        };
        if (f == 0) {
            GoHome(p);
            p.View.SetThirdPerson(false);
            p.View.Snap();
            p.Cam.Yaw = p.FacingYaw = yaw;
            p.Cam.Pitch = 0.0f;
            full();
            mode(WeaponFireMode::Semi);
            if (m_World) {
                crateStart = p.Feet + fwd3 * 1.6f + glm::vec3(0.0f, 0.25f, 0.0f);
                crate = m_World->CreateModelEntity(Model::CreatePrimitive("cube", "primitive://cube#impact-test"), crateStart,
                                                   glm::vec3(0.0f), glm::vec3(0.5f), "Wooden Crate (impact test)");
                ColliderComponent c;
                c.Kind = ColliderComponent::Shape::Box;
                m_World->Registry.emplace_or_replace<ColliderComponent>(crate, c);
                RigidbodyComponent rb;
                rb.Mass = 6.0f;
                m_World->Registry.emplace_or_replace<RigidbodyComponent>(crate, rb);
            }
        }
        glm::vec3 cratePos = crateStart;
        if (m_World && m_World->Registry.valid(crate)) cratePos = m_World->Registry.get<TransformComponent>(crate).Position;
        if (f == 29) crateRest = cratePos; // settled (it is made a little above the floor)
        if (f < 120) aimAt(cratePos + glm::vec3(0.0f, 0.05f, 0.0f));
        else if (f < 180) aimAt(p.Feet + fwd3 * 5.0f + glm::vec3(1.2f * fwd3.z, 0.0f, -1.2f * fwd3.x));
        else p.Cam.Pitch = 2.0f, p.Cam.Yaw = p.FacingYaw = yaw;
        if (WeaponInput* w = gun(); w && (f == 30 || f == 80 || f == 140 || f == 200)) w->FirePressed = w->FireHeld = true;
        if (m_World && (f == 29 || f == 79 || f == 119 || f == 139 || f == 179 || f == 259)) {
            int holes = 0;
            for (auto e : m_World->Registry.view<DecalComponent, HiddenInSceneTag>()) (void)e, ++holes;
            std::cout << "[RifleShots] impacts f" << f << " crate moved " << glm::length(cratePos - crateStart) * 100.0f << " cm from where made, " << glm::length(cratePos - crateRest) * 100.0f << " cm since settling, holes " << holes
                      << ", fx sprites " << Renderer::Get().Fx().Queued() << std::endl;
        }
        if (f == 259 && m_World && m_World->Registry.valid(crate)) {
            m_World->DestroyEntityAndChildren(crate);
            crate = entt::null;
        }
        Move(p, none, false, false, false, false);
    }, {{31, "impact_crate_burst"}, {36, "impact_crate_chips"}, {118, "impact_crate_holes"}, {141, "impact_floor_burst"},
        {150, "impact_floor_dust"}, {178, "impact_floor_holes"}, {201, "impact_wall_burst"}});
    // Hip against the sights: eight rounds from the hip at the wall ahead, then eight down the sights 4 degrees to the
    // right, a round every 30 frames (the kick settles). Logs each round's angle off the crosshair's line (the spread).
    seg("hip grouping", 560, [=](Player& p, PlayerBody*, int f) {
        static glm::vec3 s_Last(0.0f);
        static float s_Sum[2] = {0.0f, 0.0f}, s_Max[2] = {0.0f, 0.0f};
        static int s_N[2] = {0, 0};
        const float yaw = m_Heading + 90.0f;
        if (f == 0) {
            GoHome(p);
            p.View.SetThirdPerson(false);
            p.View.Snap();
            full();
            mode(WeaponFireMode::Semi);
            s_Last = glm::vec3(0.0f);
            s_Sum[0] = s_Sum[1] = s_Max[0] = s_Max[1] = 0.0f;
            s_N[0] = s_N[1] = 0;
        }
        const bool ads = f >= 290;
        if ((f % 30) == 0 || f == 289) full();
        p.Cam.Yaw = p.FacingYaw = yaw + (ads ? 4.0f : 0.0f);
        p.Cam.Pitch = 2.0f;
        if (WeaponInput* w = gun(); w && f >= 30 && f < 550 && f != 270 && (f % 30) == 0) w->FirePressed = w->FireHeld = true;
        if (m_Weapon && !m_Weapon->Shots().empty() && m_Weapon->Shots().back().Impact != s_Last) {
            const WeaponShot& s = m_Weapon->Shots().back();
            s_Last = s.Impact;
            const float off = glm::degrees(std::acos(std::clamp(glm::dot(glm::normalize(s.Impact - s.Muzzle), glm::normalize(s.AimPoint - s.Muzzle)), -1.0f, 1.0f)));
            const int k = ads ? 1 : 0;
            s_Sum[k] += off;
            s_Max[k] = std::max(s_Max[k], off);
            ++s_N[k];
            char m[160];
            std::snprintf(m, sizeof(m), "[LocoShots] grouping %s round %d: %.2f deg off the crosshair%s", ads ? "sights" : "hip", s_N[k], off, s.Hit ? "" : " (struck nothing)");
            Log::Info(m);
        }
        if (f == 559)
            for (int k = 0; k < 2; ++k) {
                char m[160];
                std::snprintf(m, sizeof(m), "[LocoShots] grouping %s: %d rounds, mean %.2f deg, most %.2f deg off", k ? "sights" : "hip", s_N[k], s_N[k] ? s_Sum[k] / s_N[k] : 0.0f, s_Max[k]);
                Log::Info(m);
            }
        Move(p, none, false, false, false, ads);
    }, {{265, "grouping_hip"}, {545, "grouping_sights"}});
    // Spent cases: three rounds from the hip (the AK throws one a shot; the 870 one each pump), the sights, then look
    // down and right at where they lie; a third-person round last. Logs where each case is (right / ahead of the
    // player, height off the floor) and how many sleep.
    seg("casings", 300, [=](Player& p, PlayerBody*, int f) {
        const float yaw = m_Heading + 90.0f;
        if (f == 0) {
            GoHome(p);
            p.View.SetThirdPerson(false);
            p.View.Snap();
            p.Cam.Yaw = p.FacingYaw = yaw;
            p.Cam.Pitch = 0.0f;
            full();
            mode(WeaponFireMode::Semi);
            if (m_Weapon) m_Weapon->DebugEjections = true;
        }
        if (f == 299 && m_Weapon) m_Weapon->DebugEjections = false;
        if (f == 175) p.Cam.Pitch = -30.0f, p.Cam.Yaw = p.FacingYaw = yaw + 70.0f;
        if (f == 220) {
            p.Cam.Pitch = 0.0f, p.Cam.Yaw = p.FacingYaw = yaw;
            p.View.SetThirdPerson(true);
        }
        if (WeaponInput* w = gun(); w && (f == 20 || f == 70 || f == 120 || f == 240)) w->FirePressed = w->FireHeld = true;
        if (m_World && (f == 24 || f == 60 || f == 110 || f == 170 || f == 299)) {
            const glm::vec3 fwd3(std::cos(glm::radians(yaw)), 0.0f, std::sin(glm::radians(yaw)));
            const glm::vec3 right3(-fwd3.z, 0.0f, fwd3.x);
            int n = 0;
            std::cout << "[RifleShots] casings f" << f << ":";
            for (auto e : m_World->Registry.view<RenderableComponent, HiddenInSceneTag, TransformComponent>(entt::exclude<DecalComponent>)) {
                const glm::vec3 d = m_World->Registry.get<TransformComponent>(e).Position - p.Feet;
                std::cout << " [r " << glm::dot(d, right3) << " f " << glm::dot(d, fwd3) << " up " << d.y << "]";
                ++n;
            }
            std::cout << " (" << n << ")" << std::endl;
        }
        Move(p, none, false, false, false, f >= 100 && f < 140);
    }, {{22, "casing_hip_out"}, {24, "casing_hip_flight"}, {28, "casing_hip_fall"}, {74, "casing_hip2_out"},
        {124, "casing_ads_out"}, {200, "casing_on_ground"}, {244, "casing_tp_out"}, {270, "casing_tp_ground"}});
    // Sway and breathing: standing still (the breath), a quick turn right then left (the look sway lags it), a strafe
    // right (the movement sway), the sights up still (calmer), a sprint and stop (winded). Logs the gun's offset.
    seg("sway", 600, [=](Player& p, PlayerBody*, int f) {
        const float yaw = m_Heading + 90.0f;
        if (f == 0) {
            GoHome(p);
            p.View.SetThirdPerson(false);
            p.View.Snap();
            p.Cam.Yaw = p.FacingYaw = yaw;
            p.Cam.Pitch = 0.0f;
            full();
        }
        if (f >= 240 && f < 255) p.ScriptLook = glm::vec2(0.0f, 3.0f);  // 45 degrees right in a quarter second
        if (f >= 300 && f < 315) p.ScriptLook = glm::vec2(0.0f, -3.0f); // and back
        if (m_Weapon && (f % 10 == 0 || (f >= 238 && f < 270) || (f >= 298 && f < 330))) {
            const WeaponSway& s = m_Weapon->Sway();
            const glm::vec3 e = glm::degrees(glm::eulerAngles(s.Rotation()));
            std::cout << "[RifleShots] sway f" << f << " pos_mm " << s.Position().x * 1000.0f << " " << s.Position().y * 1000.0f << " "
                      << s.Position().z * 1000.0f << " rot_deg " << e.x << " " << e.y << " " << e.z << " breath " << s.BreathPhase()
                      << " winded " << s.Exertion() << " aim " << m_Weapon->AimWeight() << std::endl;
        }
        const glm::vec2 strafe(1.0f, 0.0f);
        Move(p, f >= 340 && f < 400 ? strafe : (f >= 470 && f < 540 ? fwd : none), false, f >= 470 && f < 540, false, f >= 400 && f < 460);
    }, {{120, "sway_breath_in"}, {170, "sway_breath_out"}, {250, "sway_turn_right"}, {310, "sway_turn_left"}, {380, "sway_strafe"},
        {450, "sway_ads"}, {560, "sway_winded"}});
    // A pistol's third person (the .38's own clips over the rifle legs): the hip hold from his front right, the sights and
    // a shot over the shoulder, a reload dumping the cylinder from the front, then holstered on the hip.
    seg("pistol third person", 720, [=](Player& p, PlayerBody*, int f) {
        if (f == 0 || f == 180) {
            if (f == 0) GoHome(p);
            p.View.SetThirdPerson(true);
            p.FacingYaw = m_Heading + 90.0f;
            p.Cam.Yaw = m_Heading + 90.0f + 150.0f;
            p.View.SetShoulder(1.0f);
            Boom(p, 2.0f, -12.0f);
            p.View.Snap();
            if (m_Weapon)
                // A round in the chamber where the gun has one (the Makarov's shot needs it; the .38's cylinder has none).
                m_Weapon->Controller().SetAmmo(f == 0 ? WeaponAmmo{m_Weapon->Definition().Fire.Magazine, m_Weapon->Definition().Fire.Chamber}
                                                      : WeaponAmmo{2, false});
        }
        if (f == 80) {
            p.Cam.Yaw = p.FacingYaw = m_Heading + 90.0f;
            Boom(p, 1.6f, -4.0f, 0.6f);
            p.View.Snap();
        }
        WeaponInput* w = gun();
        if (w && f == 100) w->FirePressed = w->FireHeld = true;
        if (w && f == 200) w->ReloadPressed = true;
        if (w && f == 620 && drawn()) w->HolsterPressed = true;
        Move(p, none, false, false, false, f >= 80 && f < 180);
    }, {{40, "pistol_tp_hip"}, {96, "pistol_tp_aim_side"}, {98, "pistol_tp_aim"}, {104, "pistol_tp_fire"}, {200 + 40, "pistol_tp_crane_open"},
        {200 + 64, "pistol_tp_dump"}, {200 + 200, "pistol_tp_loading"}, {200 + 340, "pistol_tp_closed"}, {640, "pistol_tp_holster_mid"}, {710, "pistol_tp_holstered"}});
    // A pistol put away and drawn in third person, from its right side: the hand takes it to the hip and back (its clips
    // only lower and raise it in front).
    seg("pistol holster and draw", 260, [=](Player& p, PlayerBody*, int f) {
        if (f == 0) {
            GoHome(p);
            p.View.SetThirdPerson(true);
            p.FacingYaw = m_Heading;
            p.Cam.Yaw = m_Heading + 60.0f;
            p.View.SetShoulder(1.0f);
            Boom(p, 1.8f, -12.0f);
            p.View.Snap();
            full();
        }
        WeaponInput* w = gun();
        if (w && f == 30 && drawn()) w->HolsterPressed = true;
        if (w && f == 140 && !drawn()) w->HolsterPressed = true;
        Move(p, none);
    }, {{30 + 18, "pistol_holster_carry"}, {30 + 40, "pistol_holster_stowed"}, {140 + 6, "pistol_draw_reach"}, {140 + 22, "pistol_draw_lift"}, {250, "pistol_drawn"}});
    // The old hold against today's, the same pose: hip (old, then today's: F10 in Play), sights, looking down, walking.
    seg("framing", 260, [=](Player& p, PlayerBody*, int f) {
        if (f == 0) {
            p.View.SetThirdPerson(false);
            p.View.Snap();
            p.Cam.Yaw = m_Heading + 90.0f;
            p.Cam.Pitch = 0.0f;
            full();
            if (m_Weapon) m_Weapon->OldFraming = true;
        }
        // The pistol's segment before this one ends holstered: drawn again (the sights at f 90 need the gun out).
        if (f == 1 && !drawn())
            if (WeaponInput* w = gun()) w->HolsterPressed = true;
        if (m_Weapon && f == 40) m_Weapon->OldFraming = false;
        if (m_Weapon && f == 80) m_Weapon->OldFraming = true;
        if (f == 150) p.Cam.Pitch = -55.0f;
        if (f == 200) p.Cam.Pitch = 0.0f;
        if (m_Weapon && (f == 30 || f == 70 || f == 130 || f == 190 || f == 250))
            std::cout << "[RifleShots] framing f" << f << " old=" << m_Weapon->OldFraming << " vm_scale=" << m_Weapon->ViewModelScale()
                      << " aim=" << m_Weapon->AimWeight() << std::endl;
        Move(p, f >= 200 ? fwd : none, false, false, false, f >= 90 && f < 140);
    }, {{30, "framing_old_hip"}, {56, "fp_hip_feetR"}, {62, "fp_hip_feetL"}, {70, "framing_today_hip"}, {76, "framing_hip_side"},
        {116, "fp_ads_feetR"}, {122, "fp_ads_feetL"}, {130, "framing_old_ads"}, {134, "framing_ads_side"}, {170, "fp_down_feetR"},
        {176, "fp_down_feetL"}, {182, "framing_down_side"}, {190, "framing_old_down"}, {246, "framing_walk_side"}, {250, "framing_old_walk"}});
    // Looking all the way down in first person, the chest's pitch-down limit swept: where the legs land on screen (degrees
    // from the view's centre, + up / + right; the view is +-30 tall), the eye over the toes, the lean; stills each.
    seg("look down", 360, [=](Player& p, PlayerBody* b, int f) {
        static const float kChest[6] = {-15.0f, -20.0f, -25.0f, -30.0f, -35.0f, -89.0f};
        static float kept = 0.0f;
        const int v = f / 60, k = f % 60;
        if (f == 0) {
            p.View.SetThirdPerson(false);
            p.Cam.Yaw = p.FacingYaw = m_Heading + 90.0f;
            p.View.Snap();
            if (b) kept = b->FirstPersonChestPitchDown;
        }
        if (b && k == 0) b->FirstPersonChestPitchDown = kChest[v];
        p.Cam.Pitch = -89.0f;
        if (b && k == 54) {
            const Anim::AnimCharacter* ch = b->Character();
            auto at = [&](const char* bone) {
                const int i = b->BoneIndex(bone);
                return i >= 0 && ch ? glm::vec3(b->ModelToWorld() * ch->Globals()[(size_t)i][3]) : glm::vec3(0.0f);
            };
            const Camera cam = p.EyeCamera();
            const glm::vec3 front = cam.Front(), right = glm::normalize(glm::cross(front, glm::vec3(0.0f, 1.0f, 0.0f))),
                            up = glm::cross(right, front), eye = cam.Position;
            auto onScreen = [&](const char* bone) {
                const glm::vec3 d = at(bone) - eye;
                char buf[64];
                std::snprintf(buf, sizeof(buf), " %s %.0f/%.0f", bone, glm::degrees(std::atan2(glm::dot(d, up), glm::dot(d, front))),
                              glm::degrees(std::atan2(glm::dot(d, right), glm::dot(d, front))));
                return std::string(buf);
            };
            const glm::vec3 fwd = glm::normalize(glm::vec3(b->ModelToWorld()[2]));
            const glm::vec3 toes = 0.5f * (at("ball_l") + at("ball_r")), pelvis = at("pelvis"), neck = at("neck_01");
            const glm::vec3 dl = neck - pelvis;
            std::printf("[RifleShots] look down chest %.0f: eye ahead of toes %.0f mm, %.0f mm up; lean %.1f;%s%s%s%s%s%s\n", kChest[v],
                        1000.0f * glm::dot(eye - toes, fwd), 1000.0f * (eye.y - toes.y),
                        glm::degrees(std::atan2(glm::dot(dl, fwd), dl.y)), onScreen("thigh_l").c_str(), onScreen("calf_l").c_str(),
                        onScreen("foot_l").c_str(), onScreen("ball_l").c_str(), onScreen("calf_r").c_str(), onScreen("ball_r").c_str());
        }
        if (b && f == 359) b->FirstPersonChestPitchDown = kept;
        Move(p, none);
    }, {{56, "look_c15_fp"}, {58, "look_c15_side"}, {116, "look_c20_fp"}, {118, "look_c20_side"}, {176, "look_c25_fp"},
        {178, "look_c25_side"}, {236, "look_c30_fp"}, {238, "look_c30_side"}, {296, "look_c35_fp"}, {298, "look_c35_side"},
        {356, "look_c89_fp"}, {358, "look_c89_side"}});
    // First person in the sights, firing: full auto for 1.5 s, then two single shots; first person stills through it.
    seg("ads fire", 240, [=](Player& p, PlayerBody*, int f) {
        if (f == 0) {
            p.View.SetThirdPerson(false);
            p.Cam.Yaw = p.FacingYaw = m_Heading + 90.0f;
            p.Cam.Pitch = 0.0f;
            p.View.Snap();
            full();
            mode(WeaponFireMode::Auto);
        }
        if (f == 150) mode(WeaponFireMode::Semi);
        if (WeaponInput* w = gun()) {
            const bool held = (f >= 40 && f < 130) || (f >= 160 && f < 164) || (f >= 190 && f < 194);
            w->FireHeld = held;
            w->FirePressed = f == 40 || f == 160 || f == 190;
        }
        Move(p, none, false, false, false, true);
    }, {{38, "ads_fire_before"}, {44, "ads_fire_a44"}, {50, "ads_fire_a50"}, {56, "ads_fire_a56"}, {62, "ads_fire_a62"},
        {68, "ads_fire_a68"}, {80, "ads_fire_a80"}, {100, "ads_fire_a100"}, {128, "ads_fire_a128"}, {136, "ads_fire_after"},
        {162, "ads_fire_s162"}, {164, "ads_fire_s164"}, {166, "ads_fire_s166"}, {192, "ads_fire_s192"}});
    // First person inspect, from the press to the end hold and back (the clip's 360 frames; stills cover a 30 or 60 fps
    // clip's end hold, frames 316-359).
    seg("fp inspect", 800, [=](Player& p, PlayerBody*, int f) {
        if (f == 0) {
            p.View.SetThirdPerson(false);
            p.Cam.Yaw = p.FacingYaw = m_Heading + 90.0f;
            p.Cam.Pitch = 0.0f;
            p.View.Snap();
            full();
        }
        if (WeaponInput* w = gun()) w->InspectPressed = f == 10;
        Move(p, none);
    }, {{8, "inspect_before"}, {200, "inspect_f200"}, {340, "inspect_f340"}, {360, "inspect_f360"},
        {650, "inspect_f650"}, {690, "inspect_f690"}, {725, "inspect_f725"}, {790, "inspect_after"}});
    // First person in the sights, moving: still, walking forward, strafing right, still, then turning; the body's
    // forearms against the camera (the elbow_cam columns) should hold with the hands and the gun.
    seg("ads walk", 720, [=](Player& p, PlayerBody*, int f) {
        if (f == 0) {
            p.View.SetThirdPerson(false);
            p.Cam.Yaw = p.FacingYaw = m_Heading + 90.0f;
            p.Cam.Pitch = 0.0f;
            p.View.Snap();
            full();
        }
        if (f >= 600) p.Cam.Yaw += 0.5f;
        Move(p, f < 120 ? none : f < 300 ? fwd : f < 480 ? right : none, false, false, false, true);
    }, {{100, "ads_walk_still"}, {200, "ads_walk_fwd_a"}, {230, "ads_walk_fwd_b"}, {260, "ads_walk_fwd_c"},
        {380, "ads_walk_right_a"}, {410, "ads_walk_right_b"}, {560, "ads_walk_stopped"}, {680, "ads_walk_turn"}});
    // First person, the arms' walk and sprint loops against the legs: still, walk, jog, walk and jog in turn, stop; back
    // to the start, run, stop; back, then walk and jog in the sights, stop (each leg of it inside the 36 m runway).
    seg("fp locomotion", 1720, [=](Player& p, PlayerBody*, int f) {
        if (f == 0 || f == 860 || f == 1180) {
            GoHome(p);
            p.View.SetThirdPerson(false);
            p.Cam.Yaw = p.FacingYaw = m_Heading + 90.0f;
            p.Cam.Pitch = 0.0f;
            p.View.Snap();
            full();
        }
        glm::vec2 dir = none;
        bool walk = false, run = false;
        if (f >= 60 && f < 360) dir = fwd, walk = true;
        else if (f >= 360 && f < 600) dir = fwd;
        else if (f >= 600 && f < 780) dir = fwd, walk = ((f - 600) / 45) % 2 == 0;
        else if (f >= 920 && f < 1100) dir = fwd, run = true;
        else if (f >= 1240 && f < 1440) dir = fwd, walk = true;
        else if (f >= 1440 && f < 1640) dir = fwd;
        Move(p, dir, walk, run, false, f >= 1180);
    }, {{300, "fp_loco_walk"}, {550, "fp_loco_jog"}, {1050, "fp_loco_run"}, {1400, "fp_loco_ads_walk"}, {1600, "fp_loco_ads_jog"}});
    // The view's own motion on the moves "fp locomotion" leaves out (TARTARUS_VIEW_MOTION=0 to compare): a jog strafing
    // right, then left, stops between; a jump standing; a jump jogging forward.
    seg("fp moves", 960, [=](Player& p, PlayerBody*, int f) {
        if (f == 0) {
            GoHome(p);
            p.View.SetThirdPerson(false);
            p.Cam.Yaw = p.FacingYaw = m_Heading + 90.0f;
            p.Cam.Pitch = 0.0f;
            p.View.Snap();
            p.JumpEnabled = true;
            full();
        }
        glm::vec2 dir = none;
        if (f >= 60 && f < 300) dir = right;
        else if (f >= 360 && f < 600) dir = left;
        else if (f >= 780 && f < 930) dir = fwd;
        Move(p, dir);
        if (f == 680 || f == 820) p.ScriptJump = true;
        if (f == 959) p.JumpEnabled = false;
    }, {{200, "fp_moves_strafe_right"}, {500, "fp_moves_strafe_left"}});
    // Switching guns in first person (keys 1 / 2): to the next slot and back standing, then again walking.
    seg("weapon switch", 720, [=](Player& p, PlayerBody*, int f) {
        if (f == 0) {
            GoHome(p);
            p.View.SetThirdPerson(false);
            p.Cam.Yaw = p.FacingYaw = m_Heading + 90.0f;
            p.Cam.Pitch = 0.0f;
            p.View.Snap();
        }
        if (SelectWeapon && (f == 30 || f == 210 || f == 390 || f == 570)) SelectWeapon(f == 30 || f == 390 ? 1 : 0);
        Move(p, f >= 360 && f < 690 ? fwd : none, true);
    }, {{60, "fp_switch_away"}, {120, "fp_switch_draw"}});
    // The trigger abused, first person (TARTARUS_SHOTS_FROM="fire abuse"): what the gun and the view do when no round
    // comes out, and when firing meets a reload, a switch, the sights, an inspect, a sprint and a holster.
    //   30-150 auto held through the last 5 rounds and on, empty | 180, 200 semi taps on empty | 230 reload, the
    //   trigger held 260-300 (let go before it ends) | 420 full, auto held 420-470, reload pressed at 440 mid-burst |
    //   540 auto held, switch at 550, held to 600 | 700 back | 800 sights held, reload at 810 | 970 inspect, fire at
    //   1000 | 1040 sprint, fire held 1050-1100 | 1170 holster, fire at 1190 | 1260 draw.
    seg("fire abuse", 1320, [=](Player& p, PlayerBody*, int f) {
        if (f == 0) {
            GoHome(p);
            p.View.SetThirdPerson(false);
            p.Cam.Yaw = p.FacingYaw = m_Heading + 90.0f;
            p.Cam.Pitch = 0.0f;
            p.View.Snap();
            mode(WeaponFireMode::Auto);
            if (m_Weapon) m_Weapon->Controller().SetAmmo({4, true});
        }
        if (f == 175) mode(WeaponFireMode::Semi);
        if (f == 410) {
            full();
            mode(WeaponFireMode::Auto);
        }
        if (SelectWeapon && f == 550) SelectWeapon(1);
        if (SelectWeapon && f == 700) SelectWeapon(0);
        if (WeaponInput* w = gun()) {
            const bool held = (f >= 30 && f < 150) || (f >= 260 && f < 300) || (f >= 420 && f < 470) || (f >= 540 && f < 600) ||
                              (f >= 1050 && f < 1100);
            w->FireHeld = held;
            w->FirePressed = f == 30 || f == 180 || f == 200 || f == 260 || f == 420 || f == 540 || f == 1000 || f == 1050 ||
                             f == 1190;
            if (f == 1000 || f == 1190) w->FireHeld = true;
            w->ReloadPressed = f == 230 || f == 440 || f == 810;
            w->InspectPressed = f == 970;
            w->HolsterPressed = f == 1170 || f == 1260;
            w->AimHeld = f >= 800 && f < 900;
        }
        Move(p, f >= 1040 && f < 1110 ? fwd : none, false, f >= 1040 && f < 1110, false, f >= 800 && f < 900);
    }, {{100, "fire_abuse_empty_held"}, {280, "fire_abuse_reload_held"}, {575, "fire_abuse_switch_firing"}});
    // Empty, the slide locked back (a gun with a last-shot clip): an inspect, a melee, a holster and a draw keep it back
    // (TARTARUS_SHOTS_FROM="empty inspect").
    seg("empty inspect", 800, [=](Player& p, PlayerBody*, int f) {
        if (f == 0) {
            p.View.SetThirdPerson(false);
            p.View.Snap();
            if (m_Weapon) m_Weapon->Controller().SetAmmo({0, false});
        }
        if (WeaponInput* w = gun()) {
            w->InspectPressed = f == 30;
            w->MeleePressed = f == 460;
            w->HolsterPressed = f == 560 || f == 660;
        }
        Move(p, none, false, false, false, false);
    }, {{20, "empty_inspect_before"}, {90, "empty_inspect_a"}, {160, "empty_inspect_b"}, {240, "empty_inspect_c"},
        {320, "empty_inspect_d"}, {480, "empty_inspect_melee"}, {760, "empty_inspect_drawn"}});
    // First person standing: what moves the camera besides the look (TARTARUS_SHOTS_FROM="fp stance"). A shot at 60
    // (its ready hold ends ~1 s after), the sights 320-480, a walk 560-680, then still to the end.
    seg("fp stance", 820, [=](Player& p, PlayerBody*, int f) {
        if (f == 0) {
            GoHome(p);
            p.View.SetThirdPerson(false);
            p.Cam.Yaw = p.FacingYaw = m_Heading + 90.0f;
            p.Cam.Pitch = 0.0f;
            p.View.Snap();
            full();
            mode(WeaponFireMode::Semi);
        }
        if (WeaponInput* w = gun(); w && f == 60) w->FirePressed = w->FireHeld = true;
        Move(p, f >= 560 && f < 680 ? fwd : none, false, false, false, f >= 320 && f < 480);
    }, {{50, "fp_stance_rest"}, {100, "fp_stance_after_shot"}, {300, "fp_stance_relaxed_again"}, {420, "fp_stance_sights"}});
    // The trigger mid-inspect (TARTARUS_SHOTS_FROM="inspect fire"): held at 150 (the gun comes back up, then fires),
    // and tapped at 380 in a second inspect (the inspect cut, nothing fired).
    seg("inspect fire", 520, [=](Player& p, PlayerBody*, int f) {
        if (f == 0) {
            p.View.SetThirdPerson(false);
            p.Cam.Pitch = 0.0f;
            p.View.Snap();
            full();
            mode(WeaponFireMode::Semi);
        }
        if (WeaponInput* w = gun()) {
            w->InspectPressed = f == 30 || f == 290;
            w->FirePressed = f == 150 || f == 380;
            w->FireHeld = (f >= 150 && f < 190) || f == 380;
        }
        Move(p, none, false, false, false, false);
    }, {{149, "inspect_fire_before"}, {152, "inspect_fire_cut"}, {160, "inspect_fire_shot"}});
    // The gun's rigs surveyed into the log (TARTARUS_SHOTS_FROM="rig survey"): nodes, finger nodes, what each clip moves.
    seg("rig survey", 4, [=](Player& p, PlayerBody*, int f) {
        if (f == 1 && m_Weapon) std::cout << "[RigSurvey] " << m_Weapon->Definition().Id << '\n' << m_Weapon->DescribeRig() << std::flush;
        Move(p, none, false, false, false, false);
    }, {});
    // A first-person reload after three shots, every round counted in (TARTARUS_SHOTS_FROM="fp reload"): the pistol and
    // the revolver's cylinder in view, slightly down.
    seg("fp reload", 900, [=](Player& p, PlayerBody*, int f) {
        if (f == 0) {
            p.View.SetThirdPerson(false);
            p.Cam.Pitch = -8.0f;
            p.View.Snap();
            full();
            mode(WeaponFireMode::Semi);
        }
        if (WeaponInput* w = gun()) {
            w->FirePressed = w->FireHeld = f == 30 || f == 60 || f == 90;
            w->ReloadPressed = f == 150;
        }
        Move(p, none, false, false, false, false);
    }, {{40, "fp_reload_after_shot"}, {300, "fp_reload_open"}, {500, "fp_reload_loading"}});
    // The gun's working parts (TARTARUS_SHOTS_FROM="trigger"): three taps, a shot held down for half a second, then
    // (auto where the gun has it) a held burst, the gun emptied and pulled dry; the sights up for the last taps.
    seg("trigger", 900, [=](Player& p, PlayerBody*, int f) {
        if (f == 0) {
            p.View.SetThirdPerson(false);
            p.Cam.Pitch = 0.0f;
            p.View.Snap();
            full();
            mode(WeaponFireMode::Semi);
        }
        if (f == 300) mode(WeaponFireMode::Auto);
        if (WeaponInput* w = gun()) {
            const bool tap = f == 40 || f == 80 || f == 120;
            const bool held = f >= 180 && f < 210;
            const bool burst = f >= 320 && f < 360;
            const bool empty = f >= 420 && f < 640 && (f - 420) % 20 < 3; // taps until it runs dry, then dry pulls
            const bool ads = f >= 700 && ((f - 700) % 40 < 3);
            w->FireHeld = tap || held || burst || empty || ads;
            w->FirePressed = tap || f == 180 || f == 320 || (empty && (f - 420) % 20 == 0) || (ads && (f - 700) % 40 == 0);
            w->AimHeld = f >= 680;
        }
        Move(p, none, false, false, false, false);
    }, {{40, "trigger_shot"}, {44, "trigger_after"}, {195, "trigger_held"}, {230, "trigger_released"}});
    // The reload walked through, first person (TARTARUS_SHOTS_FROM="fp reload walking"): three shots standing, then
    // walking forward from just before the reload to its end. The emptied cases and the rounds going in should look as
    // they do standing.
    seg("fp reload walking", 900, [=](Player& p, PlayerBody*, int f) {
        if (f == 0) {
            GoHome(p);
            p.View.SetThirdPerson(false);
            p.Cam.Yaw = p.FacingYaw = m_Heading + 90.0f;
            p.Cam.Pitch = -8.0f;
            p.View.Snap();
            full();
            mode(WeaponFireMode::Semi);
        }
        if (WeaponInput* w = gun()) {
            w->FirePressed = w->FireHeld = f == 30 || f == 60 || f == 90;
            w->ReloadPressed = f == 150;
        }
        Move(p, f >= 120 && f < 800 ? fwd : none, false, false, false, false);
    }, {{215, "fp_reload_walk_dump"}, {300, "fp_reload_walk_open"}, {500, "fp_reload_walk_loading"}});
    seg("third person shot", 120, [=](Player& p, PlayerBody*, int f) {
        if (f == 0) {
            downRunway(p, 2.6f, -4.0f);
            full();
            mode(WeaponFireMode::Semi);
            if (m_Weapon) m_Weapon->ShowShotLines = true; // what these stills are of (off by default: F9)
        }
        if (f == 119 && m_Weapon) m_Weapon->ShowShotLines = false;
        if (WeaponInput* w = gun(); w && (f == 30 || f == 70)) w->FirePressed = w->FireHeld = true;
        Move(p, none, false, false, false, true);
    }, {{34, "rifle_tp_shot_line"}, {74, "rifle_tp_shot_line_2"}});
    seg("muzzle blocked", 160, [=](Player& p, PlayerBody*, int f) {
        if (f == 0) {
            GoHome(p);
            if (!FaceTree(p, 1.05f)) std::cout << "[RifleShots] no collider near: the blocked shot is skipped" << std::endl;
            p.View.SetThirdPerson(true);
            p.View.SetShoulder(1.0f);
            Boom(p, 2.4f, -6.0f);
            p.View.Snap();
            full();
        }
        if (WeaponInput* w = gun(); w && f == 100) w->FirePressed = w->FireHeld = true;
        Move(p, none, false, false, false, true);
        if (f == 159) p.ScriptedMove = false;
    }, {{90, "rifle_muzzle_blocked"}, {104, "rifle_muzzle_blocked_shot"}});
    // The extra actions: the mag check (R held half a second), the melee (Q), the regrip (started at once: standing
    // idle it waits 10..20 s), first person and then third (where R held and T start nothing: first person only).
    seg("extra actions", 1000, [=](Player& p, PlayerBody*, int f) {
        if (f == 0 || f == 500) {
            if (f == 0) GoHome(p);
            p.View.SetThirdPerson(f == 500);
            p.Cam.Yaw = p.FacingYaw = m_Heading + 90.0f;
            p.Cam.Pitch = 0.0f;
            if (f == 500) {
                p.Cam.Yaw = m_Heading + 90.0f + 150.0f;
                p.View.SetShoulder(1.0f);
                Boom(p, 2.0f, -10.0f);
            }
            p.View.Snap();
            full();
        }
        WeaponInput* w = gun();
        const int g = f % 500;
        if (w && f == 560) w->InspectPressed = true; // third person: nothing
        if (w && g >= 10 && g < 40) {
            w->ReloadPressed = g == 10;
            w->ReloadHeld = true;
        }
        if (w && g == 320) w->MeleePressed = true;
        if (m_Weapon && g == 430 && !m_Weapon->Controller().TryStart("regrip"))
            std::cout << "[RifleShots] extra actions f" << f << ": no regrip on this gun" << std::endl;
        if (m_Weapon && (g == 60 || g == 150 || g == 345 || g == 450))
            std::cout << "[RifleShots] extra actions f" << f << ": "
                      << (m_Weapon->Controller().Timeline().Playing() ? m_Weapon->Controller().Timeline().Action()->Id : "idle")
                      << std::endl;
        Move(p, none);
    }, {{60, "extra_mag_check_start"}, {150, "extra_mag_check_mid"}, {250, "extra_mag_check_late"}, {335, "extra_melee_wind"},
        {345, "extra_melee_hit"}, {450, "extra_regrip"}, {650, "extra_tp_no_check"},
        {345 + 500, "extra_tp_melee"}, {450 + 500, "extra_tp_regrip"}});
    // The third-person follow camera as Play has it (the defaults: 2.5 m back, the lag, auto-follow): standing, then
    // running to the camera's right with the mouse left alone (after 1 s the view swings round behind the run), stopping,
    // and aiming (the pull-in over the shoulder).
    seg("follow camera", 600, [=](Player& p, PlayerBody*, int f) {
        if (f == 0) {
            GoHome(p);
            const PlayerCameraSettings d;
            PlayerCameraSettings& c = p.View.Config;
            c.BoomLength = d.BoomLength;
            c.ShoulderOffset = d.ShoulderOffset;
            c.ShoulderHeight = d.ShoulderHeight;
            c.AimBoomLength = d.AimBoomLength;
            c.AimShoulderOffset = d.AimShoulderOffset;
            c.AimShoulderHeight = d.AimShoulderHeight;
            p.View.SetThirdPerson(true);
            p.View.SetShoulder(1.0f);
            p.Cam.Yaw = p.FacingYaw = m_Heading + 90.0f;
            p.Cam.Pitch = -5.0f;
            p.View.Snap();
            full();
        }
        if (f % 60 == 0)
            std::cout << "[RifleShots] follow camera f" << f << ": view yaw " << WrapDegrees(p.Cam.Yaw - (m_Heading + 90.0f))
                      << " facing " << WrapDegrees(p.FacingYaw - (m_Heading + 90.0f)) << " lag "
                      << glm::length(p.View.FollowLag()) << " distance " << p.View.Distance() << std::endl;
        Move(p, f >= 60 && f < 360 ? right : none, false, false, false, f >= 420 && f < 560);
    }, {{30, "tp_idle_feetR"}, {36, "tp_idle_feetL"}, {50, "follow_idle"}, {90, "follow_run_start"}, {200, "follow_run_swing"},
        {340, "follow_run_behind"}, {410, "follow_stopped"}, {500, "follow_aim"}, {530, "tp_aim_feetR"}, {536, "tp_aim_feetL"}});
}

void LocomotionShots::LogRifle(const Player& p, const PlayerBody* body) {
    const Segment& s = m_Segs[(size_t)m_Seg];
    const ThirdPersonWeapon* g = body ? &body->Gun() : nullptr;
    const Anim::AnimCharacter* ch = body ? body->Character() : nullptr;
    auto layer = [&](int l) {
        return ch && l < ch->Graph.LayerCount() ? ch->Graph.CurrentStateName(l) : std::string("-");
    };
    // By name: the columns are named for these layers (by index they drifted as layers were added: the "action" column
    // was the pump's layer, "aim" the hold's).
    auto named = [&](const char* name) {
        const int l = ch && ch->Graph.Def() ? ch->Graph.Def()->FindLayer(name) : -1;
        return l >= 0 ? layer(l) : std::string("-");
    };
    std::string events;
    std::string tlAction = "-";
    float tlTime = 0.0f;
    int ammo = 0;
    bool blocked = false;
    if (m_Weapon) {
        for (const WeaponEventRecord& e : m_Weapon->Controller().Events()) events += (events.empty() ? "" : "|") + e.Action + ":" + e.Event;
        const WeaponActionTimeline& tl = m_Weapon->Controller().Timeline();
        if (tl.Playing()) {
            tlAction = tl.Action()->Id;
            tlTime = tl.Time();
        }
        ammo = m_Weapon->Controller().Ammo().Total();
        blocked = m_Weapon->MuzzleBlocked();
    }
    const Anim::AnimParams a = body ? body->LastParams() : Anim::AnimParams{};
    const glm::vec2 drift = g && ch ? g->GripDriftMm(ch->GraphPose()) : glm::vec2(-1.0f);
    // The gun in the body's frame (its jumps are the gun's, not the camera's or the walk's).
    const glm::vec3 gunInBody = g && body ? glm::vec3(glm::inverse(body->ModelToWorld()) * g->GunWorld()[3]) : glm::vec3(0.0f);
    // The sights against the body and the camera: yaw (degrees, + to the character's left) of the line down them, from
    // the body's forward and from the camera's; cant (degrees, + the top rolled to the character's left).
    float boreYaw = 0.0f, boreVsCam = 0.0f, cant = 0.0f;
    if (glm::mat4 sw(1.0f); g && body && g->InHand() && g->SightWorld(sw)) {
        const glm::mat4 toBody = glm::inverse(body->ModelToWorld());
        const glm::vec3 f = glm::normalize(glm::vec3(toBody * -sw[2])), up = glm::normalize(glm::vec3(toBody * sw[1]));
        const glm::vec3 cam = glm::vec3(toBody * glm::vec4(p.Cam.Front(), 0.0f));
        boreYaw = glm::degrees(std::atan2(f.x, f.z));
        boreVsCam = glm::degrees(std::atan2(f.x, f.z) - std::atan2(cam.x, cam.z));
        while (boreVsCam > 180.0f) boreVsCam -= 360.0f;
        while (boreVsCam < -180.0f) boreVsCam += 360.0f;
        const glm::vec3 ref = glm::vec3(0, 1, 0) - f * f.y;
        if (glm::length(ref) > 1e-3f) {
            const glm::vec3 r = glm::normalize(ref);
            cant = -glm::degrees(std::atan2(glm::dot(glm::cross(r, up), f), glm::dot(r, up)));
        }
    }
    // First person: the rig against the camera (mm; x right, y up, z back) and its forward's yaw / pitch there (degrees),
    // and the chest anchor's size (mm). Holding still on the camera, these stay put however the view turns.
    glm::vec3 rigCam(0.0f);
    float rigYaw = 0.0f, rigPitch = 0.0f, anchorMm = 0.0f;
    if (m_Weapon && m_Weapon->RigLive()) {
        const glm::mat4 rc = p.Cam.ViewMatrix() * m_Weapon->RigWorldNow();
        rigCam = glm::vec3(rc[3]) * 1000.0f;
        const glm::vec3 fw = glm::normalize(glm::vec3(rc[2]));
        rigYaw = glm::degrees(std::atan2(fw.x, -fw.z));
        rigPitch = glm::degrees(std::asin(std::clamp(fw.y, -1.0f, 1.0f)));
        anchorMm = glm::length(m_Weapon->AnchorApplied()) * 1000.0f;
    }
    // The body's left hand and the rig's against the camera (mm): still while the view holds still.
    glm::vec3 bodyHl(0.0f), rigHl(0.0f);
    if (m_Weapon && m_Weapon->RigLive() && body && ch) {
        const glm::mat4 view = p.Cam.ViewMatrix();
        if (const int b = body->BoneIndex("hand_l"); b >= 0)
            bodyHl = glm::vec3(view * body->ModelToWorld() * ch->Globals()[(size_t)b][3]) * 1000.0f;
        glm::mat4 h(1.0f);
        if (const Model* arms = m_Weapon->ArmsModel(); arms && arms->NodeTransform("hand_l", h))
            rigHl = glm::vec3(view * m_Weapon->RigWorldNow() * h[3]) * 1000.0f;
    }
    char line[1300];
    std::snprintf(line, sizeof(line),
                  "%d,%s,%d,%s,%s,%s,%s,%s,%.4f,%.3f,%.2f,%.2f,%.2f,%d,%.2f,%.2f,%.3f,%.2f,%.2f,%.3f,%d,%d,%d,%d,%d,%d,%d,%s,%.4f,%s,%.2f,%.2f,%d,%.2f,%.2f,%.2f,%.4f,%.4f,%.4f,%.1f,%.1f,%.1f,%.1f,%.1f,%.2f,%.2f,%.2f,%.1f,%.1f,%.1f,%.2f,%.1f,%.1f,%.1f,%.2f,%.2f,%.1f,%.1f,%.1f,%.1f,%.1f,%.1f,%.1f,%.1f,%.1f,%.1f,%.1f",
                  m_TotalFrames, s.Name.c_str(), m_Frame, layer(0).c_str(), named("action").c_str(), named("aim").c_str(), named("recoil").c_str(),
                  g && !g->ActionClip.empty() ? g->ActionClip.c_str() : "-", g ? g->ActionClipTime : -1.0f,
                  std::hypot(p.Velocity.x, p.Velocity.z), p.FacingYaw, p.Cam.Yaw, p.Cam.Pitch, body ? (int)body->AimStance() : 0,
                  a.AimYaw, a.AimPitch, g ? g->AimErrorDeg : 0.0f, g ? g->RightGripErrorMm : -1.0f, g ? g->LeftGripErrorMm : -1.0f,
                  g ? g->LeftHandWeight : 0.0f, g ? (int)g->LeftOnMagazine : 0, g ? (int)(g->MagazineOnHand || g->ShellOnHand) : 0, g ? (int)g->InHand() : 0,
                  g ? (int)g->Drawn() : 0, (int)p.HideThirdPersonHeadFromCamera(), (int)blocked, ammo, tlAction.c_str(), tlTime,
                  events.empty() ? "-" : events.c_str(), body ? body->LastSlide(0) : -1.0f, body ? body->LastSlide(1) : -1.0f,
                  (int)p.Crouched, ch ? ch->AimCorrectionDegrees() : 0.0f, drift.x, drift.y, gunInBody.x, gunInBody.y, gunInBody.z,
                  ch && ch->CheekGapBefore() >= 0.0f ? ch->CheekGapBefore() * 1000.0f : -1.0f,
                  ch && ch->CheekGapAfter() >= 0.0f ? ch->CheekGapAfter() * 1000.0f : -1.0f,
                  ch ? ch->CheekGapVector().x * 1000.0f : 0.0f, ch ? ch->CheekGapVector().y * 1000.0f : 0.0f,
                  ch ? ch->CheekGapVector().z * 1000.0f : 0.0f, boreYaw, boreVsCam, cant, ch ? ch->ButtGap().x * 1000.0f : 0.0f,
                  ch ? ch->ButtGap().y * 1000.0f : 0.0f, ch ? ch->ButtGap().z * 1000.0f : 0.0f, ch ? ch->CheekHeadRoll() : 0.0f,
                  rigCam.x, rigCam.y, rigCam.z, rigYaw, rigPitch, anchorMm,
                  ch ? ch->TakenHandError(0) * 1000.0f : -1.0f, ch ? ch->TakenHandError(1) * 1000.0f : -1.0f,
                  ch ? ch->TakenElbowError(0) * 1000.0f : -1.0f, ch ? ch->TakenElbowError(1) * 1000.0f : -1.0f,
                  bodyHl.x, bodyHl.y, bodyHl.z, rigHl.x, rigHl.y, rigHl.z);
    // The recoil: the gun-model kick (camera frame: mm, and degrees pitch / yaw / roll) and the climb owed to the view.
    std::string recoil = ",0,0,0,0,0,0";
    if (m_Weapon && m_Weapon->HasRecoil()) {
        const RecoilAnimation& r = m_Weapon->Recoil();
        const glm::vec3 e = glm::degrees(glm::eulerAngles(r.OutRot));
        char rb[160];
        std::snprintf(rb, sizeof(rb), ",%.2f,%.2f,%.2f,%.3f,%.3f,%.3f", r.OutLoc.x * 1000.0f, r.OutLoc.y * 1000.0f,
                      -r.OutLoc.z * 1000.0f, -e.x, -e.y, e.z);
        recoil = rb;
    }
    // The camera shake this frame (degrees pitch / yaw / roll as the camera's own, and its offset in mm).
    std::string shake = ",0,0,0,0";
    if (m_Weapon && m_Weapon->HasShake()) {
        const CameraEffectPose& sh = m_Weapon->Shake();
        const glm::mat3 r = glm::mat3_cast(sh.Rotation);
        const glm::vec3 fwd = -r[2];
        char sb[128];
        std::snprintf(sb, sizeof(sb), ",%.3f,%.3f,%.3f,%.2f", glm::degrees(std::asin(std::clamp(fwd.y, -1.0f, 1.0f))),
                      glm::degrees(std::atan2(-fwd.x, -fwd.z)), glm::degrees(std::atan2(r[0].y, r[0].x)),
                      glm::length(sh.Position) * 1000.0f);
        shake = sb;
    }
    // The muzzle effects: sprites live, sprites queued for drawing, the light's intensity now.
    // And the first-person gun's muzzle in the camera's frame (mm; x right, y up, z back).
    const glm::vec3 mz = m_Weapon ? glm::vec3(p.Cam.ViewMatrix() * m_Weapon->MuzzleWorld()[3]) * 1000.0f : glm::vec3(0.0f);
    // The sprites' GPU time and the whole frame's (the latest frames read back since the last row; lagged a few frames).
    static unsigned s_GpuSerial = 0;
    float fxGpu = 0.0f, fxResolve = 0.0f, frameGpu = 0.0f;
    Profiler::ForEachGpuFrameAfter(s_GpuSerial, [&](const Profiler::GpuFrameResult& r) {
        s_GpuSerial = r.Serial;
        frameGpu = r.FrameMs;
        fxGpu = fxResolve = 0.0f;
        if (r.Scopes)
            for (const Profiler::Entry& e : *r.Scopes)
                if (e.Name == "FX Sprites") fxGpu += e.Milliseconds;
                else if (e.Name == "FX Depth Resolve") fxResolve += e.Milliseconds;
    });
    char fb[200];
    std::snprintf(fb, sizeof(fb), ",%d,%d,%.3f,%.1f,%.1f,%.1f,%.3f,%.3f,%.2f", m_Weapon && m_Weapon->HasMuzzleFx() ? m_Weapon->Muzzle().Live() : 0,
                  Renderer::Get().Fx().Queued(), m_Weapon && m_Weapon->HasMuzzleFx() ? m_Weapon->Muzzle().LightIntensity() : 0.0f,
                  mz.x, mz.y, mz.z, fxGpu, fxResolve, frameGpu);
    // The first-person hands on the gun: how far each (left, right) had drifted in the blends, and is off after the lock.
    const glm::vec2 slip = m_Weapon ? m_Weapon->HandSlipMm() : glm::vec2(-1.0f), left = m_Weapon ? m_Weapon->HandResidualMm() : glm::vec2(-1.0f);
    // The body's arms, how straight (left, right): shoulder to hand over the arm's length (1: locked out; -1: no body).
    glm::vec2 reach(-1.0f);
    if (body && ch)
        for (int i = 0; i < 2; ++i) {
            const char* sd = i == 0 ? "l" : "r";
            const int u = body->BoneIndex(std::string("upperarm_") + sd), lo = body->BoneIndex(std::string("lowerarm_") + sd),
                      h = body->BoneIndex(std::string("hand_") + sd);
            if (u < 0 || lo < 0 || h < 0) continue;
            const glm::vec3 pu(ch->Globals()[(size_t)u][3]), pl(ch->Globals()[(size_t)lo][3]), ph(ch->Globals()[(size_t)h][3]);
            const float len = glm::length(pl - pu) + glm::length(ph - pl);
            if (len > 1e-4f) reach[i] = glm::length(ph - pu) / len;
        }
    // The body's forward lean (degrees; pelvis to head against up, in the body's own frame, + forward): as posed, and in
    // first person with the arms taken also before the chest reached for them (-999: no reach this frame).
    float lean = 0.0f, leanBefore = -999.0f;
    if (body && ch) {
        const int pv = body->BoneIndex("pelvis"), hd = body->BoneIndex("head");
        if (pv >= 0 && hd >= 0) {
            const glm::vec3 pp(ch->Globals()[(size_t)pv][3]);
            const auto leanOf = [&](const glm::vec3& head) { const glm::vec3 d = head - pp; return glm::degrees(std::atan2(d.z, d.y)); };
            lean = leanOf(glm::vec3(ch->Globals()[(size_t)hd][3]));
            if (m_Weapon && m_Weapon->BodyWearsArms && p.HideThirdPersonHeadFromCamera()) leanBefore = leanOf(glm::vec3(ch->HeadBeforeArms()[3]));
        }
    }
    // Each heel over its ball against rest (mm; + on the toes): as drawn, and as the clips had it.
    const glm::vec2 heel = body ? body->HeelLiftMm(false) : glm::vec2(0.0f), heelClip = body ? body->HeelLiftMm(true) : glm::vec2(0.0f);
    // The foot IK's pelvis drop (mm, - down) and the heel plant's weight on each foot.
    const Anim::AnimCharacter* fc = body ? body->Character() : nullptr;
    const float pelvisMm = fc ? 1000.0f * fc->Feet.PelvisOffset() : 0.0f;
    const glm::vec2 plant = fc ? glm::vec2(fc->Feet.HeelPlant(0), fc->Feet.HeelPlant(1)) : glm::vec2(0.0f);
    // The soles over the floor (the mesh's own heel and toes, mm): what the eye sees, not a bone against bind.
    const glm::vec4 sole = body ? body->SoleHeightsMm() : glm::vec4(0.0f);
    char hb[320];
    std::snprintf(hb, sizeof(hb), ",%.2f,%.2f,%.2f,%.2f,%.3f,%.3f,%.1f,%.1f,%.1f,%.1f,%.1f,%.1f,%.1f,%.2f,%.2f,%.1f,%.1f,%.1f,%.1f", slip.x,
                  slip.y, left.x, left.y, reach.x, reach.y, lean, leanBefore, heel.x, heel.y, heelClip.x, heelClip.y, pelvisMm, plant.x,
                  plant.y, sole.x, sole.y, sole.z, sole.w);
    // The aim layer's state (the armed graph's fifth layer), whether first person stands in the relaxed idle, and the
    // camera's eyes from the pivot (mm): the view rides the head, so a stance change moves it.
    char st[200];
    std::snprintf(st, sizeof(st), ",%s,%d,%.1f,%.1f,%.1f", named("aim").c_str(), body ? (int)body->RelaxedIdle() : 0,
                  1000.0f * p.HeadEyeOffset.x, 1000.0f * p.HeadEyeOffset.y, 1000.0f * p.HeadEyeOffset.z);
    // The body's elbows and right hand against the camera (mm; x right, y up, z back): with the hands held on the gun,
    // an elbow moving here is the forearm swinging on screen.
    glm::vec3 elbowCam[2] = {glm::vec3(0.0f), glm::vec3(0.0f)}, handRCam(0.0f);
    if (body && ch) {
        const glm::mat4 vm = p.Cam.ViewMatrix() * body->ModelToWorld();
        for (int i = 0; i < 2; ++i)
            if (const int b = body->BoneIndex(i == 0 ? "lowerarm_l" : "lowerarm_r"); b >= 0)
                elbowCam[i] = glm::vec3(vm * ch->Globals()[(size_t)b][3]) * 1000.0f;
        if (const int b = body->BoneIndex("hand_r"); b >= 0) handRCam = glm::vec3(vm * ch->Globals()[(size_t)b][3]) * 1000.0f;
    }
    // Each shoulder (the upper arm's joint) against the camera: the body's, and the first-person rig's (mm).
    glm::vec3 shBody[2] = {glm::vec3(0.0f), glm::vec3(0.0f)}, shRig[2] = {glm::vec3(0.0f), glm::vec3(0.0f)};
    for (int i = 0; i < 2; ++i) {
        const char* bn = i == 0 ? "upperarm_l" : "upperarm_r";
        if (body && ch)
            if (const int b = body->BoneIndex(bn); b >= 0)
                shBody[i] = glm::vec3(p.Cam.ViewMatrix() * body->ModelToWorld() * ch->Globals()[(size_t)b][3]) * 1000.0f;
        glm::mat4 h(1.0f);
        if (m_Weapon && m_Weapon->RigLive())
            if (const Model* arms = m_Weapon->ArmsModel(); arms && arms->NodeTransform(bn, h))
                shRig[i] = glm::vec3(p.Cam.ViewMatrix() * m_Weapon->RigWorldNow() * h[3]) * 1000.0f;
    }
    char ec[200];
    std::snprintf(ec, sizeof(ec), ",%.1f,%.1f,%.1f,%.1f,%.1f,%.1f,%.1f,%.1f,%.1f", elbowCam[0].x, elbowCam[0].y, elbowCam[0].z,
                  elbowCam[1].x, elbowCam[1].y, elbowCam[1].z, handRCam.x, handRCam.y, handRCam.z);
    glm::vec3 miss[2] = {glm::vec3(0.0f), glm::vec3(0.0f)};
    if (body && ch)
        for (int i = 0; i < 2; ++i) miss[i] = glm::vec3(p.Cam.ViewMatrix() * body->ModelToWorld() * glm::vec4(ch->ShoulderMiss(i), 0.0f)) * 1000.0f;
    char ss[200];
    std::snprintf(ss, sizeof(ss), ",%.1f,%.1f,%.1f,%.1f,%.1f,%.1f,%.1f,%.1f", ch ? ch->ShoulderShift(0) * 1000.0f : -1.0f,
                  ch ? ch->ShoulderShift(1) * 1000.0f : -1.0f, miss[0].x, miss[0].y, miss[0].z, miss[1].x, miss[1].y, miss[1].z);
    // The drawn gun in the body's right hand (mm, and degrees off the first frame's turn): still while the grip holds;
    // and the drawn gun against the first-person rig's gun now (mm).
    glm::vec3 gunInHand(0.0f);
    float gunInHandDeg = 0.0f, gunVsRig = -1.0f;
    if (g && body && ch && g->InHand())
        if (const int b = body->BoneIndex("hand_r"); b >= 0) {
            const glm::mat4 rel = glm::inverse(body->ModelToWorld() * ch->Globals()[(size_t)b]) * g->GunWorld();
            gunInHand = glm::vec3(rel[3]) * 1000.0f;
            static glm::quat s_First(1.0f, 0.0f, 0.0f, 0.0f);
            const glm::quat q = glm::normalize(glm::quat_cast(glm::mat3(rel)));
            if (m_Frame == 0) s_First = q;
            gunInHandDeg = glm::degrees(2.0f * std::acos(std::clamp(std::fabs(glm::dot(q, s_First)), 0.0f, 1.0f)));
            if (m_Weapon) gunVsRig = glm::length(glm::vec3(g->GunWorld()[3]) - glm::vec3(m_Weapon->WeaponWorldNow()[3])) * 1000.0f;
        }
    char gh[256];
    std::snprintf(gh, sizeof(gh), ",%.2f,%.2f,%.2f,%.3f,%.2f,%.3f,%.3f,%.2f,%.2f,%.2f,%.2f", gunInHand.x, gunInHand.y, gunInHand.z,
                  gunInHandDeg, gunVsRig, m_Weapon ? m_Weapon->SlideOpen() : -1.0f, m_Weapon ? m_Weapon->TriggerPull() : 0.0f,
                  m_Weapon ? m_Weapon->FingerCurlDegrees() : 0.0f, m_Weapon ? m_Weapon->FingerOffTriggerMm() : 0.0f,
                  m_Weapon ? m_Weapon->HammerDegrees() : -1.0f, m_Weapon ? m_Weapon->CylinderDegrees() : -1.0f);
    char aw[320];
    {
        const FirstPersonWeapon::MovementLayer* mv = m_Weapon ? &m_Weapon->MoveLayer() : nullptr;
        std::snprintf(aw, sizeof(aw), ",%.3f,%.1f,%d,%.4f,%.3f,%.4f,%.4f,%.3f,%.3f,%.4f", m_Weapon ? m_Weapon->AdsWalkWeight() : 0.0f,
                      m_Weapon ? m_Weapon->AdsWalkGripShiftMm() : 0.0f, mv ? (int)mv->Current : -1, mv ? mv->Time : 0.0f,
                      mv ? mv->Weight : 0.0f, body ? body->StridePhase() : -1.0f, body ? body->StrideRate() : 0.0f,
                      ch ? ch->Graph.FootContact(0) : 0.0f, ch ? ch->Graph.FootContact(1) : 0.0f,
                      m_Weapon ? m_Weapon->AdsWalkTime() : 0.0f);
        const size_t used = std::strlen(aw);
        std::snprintf(aw + used, sizeof(aw) - used, ",%.1f,%.1f", ch ? ch->TakenReachShift(0) * 1000.0f : 0.0f,
                      ch ? ch->TakenReachShift(1) * 1000.0f : 0.0f);
        const glm::vec3 vl = Motion ? Motion->LocomotionDegrees() : glm::vec3(0.0f);
        const glm::vec3 va = Motion ? Motion->ActionDegrees() : glm::vec3(0.0f);
        const size_t used2 = std::strlen(aw);
        std::snprintf(aw + used2, sizeof(aw) - used2, ",%.3f,%.3f,%.1f,%.3f,%.3f,%.3f,%.2f", vl.x, vl.z,
                      Motion ? Motion->LandDip() * 1000.0f : 0.0f, va.x, va.y, va.z, m_Weapon ? m_Weapon->ActionGunWeight() : 0.0f);
    }
    char sh[220];
    std::snprintf(sh, sizeof(sh), ",%.1f,%.1f,%.1f,%.1f,%.1f,%.1f,%.1f,%.1f,%.1f,%.1f,%.1f,%.1f", shBody[0].x, shBody[0].y, shBody[0].z,
                  shBody[1].x, shBody[1].y, shBody[1].z, shRig[0].x, shRig[0].y, shRig[0].z, shRig[1].x, shRig[1].y, shRig[1].z);
    // The view between first and third person, and the gun as it shows on screen (whichever of the two is drawn): the
    // muzzle's direction off the view's centre (degrees, the view model's FOV scale in), and its distance (mm).
    char vx[640];
    {
        const float fovScaleNow = m_Weapon && m_Weapon->Visible() ? m_Weapon->ViewModelScale() : 1.0f;
        int shown = 0;
        glm::mat4 shownMz(1.0f);
        if (m_Weapon && m_Weapon->Visible()) {
            shownMz = m_Weapon->MuzzleWorld();
            shown = 1;
        } else if (body && body->MuzzleWorld(shownMz) && !p.HideThirdPersonHeadFromCamera()) {
            shown = 2;
        }
        const glm::vec3 c = glm::vec3(p.Cam.ViewMatrix() * shownMz[3]);
        const float sx = shown ? glm::degrees(std::atan(fovScaleNow * c.x / std::max(-c.z, 1e-3f))) : 0.0f;
        const float sy = shown ? glm::degrees(std::atan(fovScaleNow * c.y / std::max(-c.z, 1e-3f))) : 0.0f;
        std::snprintf(vx, sizeof(vx), ",%.4f,%.4f,%.4f,%.4f,%.3f,%.4f,%d,%.3f,%.3f,%.1f,%.4f,%.4f,%.4f", p.View.Dolly(),
                      p.View.FirstPersonWeight(), m_Weapon ? m_Weapon->HandoverWeight() : 0.0f,
                      body ? body->TakenArmsWeight() : 0.0f, p.Cam.Fov, p.View.Distance(), shown, sx, sy,
                      shown ? glm::length(c) * 1000.0f : 0.0f, p.Cam.Position.x, p.Cam.Position.y, p.Cam.Position.z);
        const size_t used = std::strlen(vx);
        std::snprintf(vx + used, sizeof(vx) - used, ",%.1f", body && body->Active() ? body->Gun().HandToHolsterGripMm : -1.0f);
        // The body's hands in the shown gun's frame (mm): steady while they hold it, whichever gun shows.
        glm::vec3 inGun[2] = {glm::vec3(0.0f), glm::vec3(0.0f)};
        if (shown && body && ch) {
            const glm::mat4 toGun = glm::inverse(shownMz) * body->ModelToWorld();
            const char* names[2] = {"hand_l", "hand_r"};
            for (int k = 0; k < 2; ++k)
                if (const int b = body->BoneIndex(names[k]); b >= 0) inGun[k] = glm::vec3(toGun * ch->Globals()[(size_t)b][3]) * 1000.0f;
        }
        const size_t used2 = std::strlen(vx);
        std::snprintf(vx + used2, sizeof(vx) - used2, ",%.1f,%.1f,%.1f,%.1f,%.1f,%.1f,%.1f,%.1f", inGun[0].x, inGun[0].y, inGun[0].z,
                      inGun[1].x, inGun[1].y, inGun[1].z, ch ? ch->CheekHeadRollBefore() : 0.0f, ch ? ch->CheekNeckTurn() : 0.0f);
        const size_t used3 = std::strlen(vx);
        const Anim::AnimCharacter::GuardInfo gi = ch ? ch->GuardLast() : Anim::AnimCharacter::GuardInfo();
        std::snprintf(vx + used3, sizeof(vx) - used3, ",%.1f,%.1f,%.1f,%d,%.1f,%.1f,%.1f,%d", ch ? ch->GuardPush() * 1000.0f : 0.0f, gi.Pass[0] * 1000.0f,
                      gi.Pass[1] * 1000.0f, gi.Inside, gi.Worst.x * 1000.0f, gi.Worst.y * 1000.0f, gi.Worst.z * 1000.0f, gi.WorstBone);
        const size_t used4 = std::strlen(vx);
        std::snprintf(vx + used4, sizeof(vx) - used4, ",%.2f,%.2f,%.2f,%.2f,%.2f", gi.TurnDegrees, gi.ElbowDegrees, g ? g->TransitTurnDegrees : 0.0f,
                      g ? g->RightGripErrorDeg : -1.0f, g ? g->RightWristDeg : 0.0f);
    }
    m_RifleLog.push_back(std::string(line) + recoil + shake + fb + hb + st + ec + sh + ss + aw + gh + vx);

    // The hands in the gun root's frame, for an offline check of the hand mesh against the gun mesh.
    static const bool dump = Env::Flag(Env::Var::ShotsHandDump);
    if (dump && body && ch && g && g->InHand() && g->Definition()) {
        glm::mat4 rootModel(1.0f), pump(1.0f);
        if (g->NodeModel(g->Definition()->FirstPerson.WeaponRoot, rootModel)) {
            const glm::mat4 rootInBody = glm::inverse(body->ModelToWorld()) * g->GunWorld() * rootModel;
            const glm::mat4 toRoot = glm::inverse(rootInBody);
            std::string row = std::to_string(m_VideoFrames) + "," + s.Name + "," + tlAction + "," + std::to_string(tlTime);
            auto put = [&](const glm::mat4& m) {
                char b[16 * 16];
                std::snprintf(b, sizeof(b), ",%.5f,%.5f,%.5f,%.5f,%.5f,%.5f,%.5f,%.5f,%.5f,%.5f,%.5f,%.5f,%.5f,%.5f,%.5f,%.5f",
                              m[0][0], m[0][1], m[0][2], m[0][3], m[1][0], m[1][1], m[1][2], m[1][3], m[2][0], m[2][1], m[2][2],
                              m[2][3], m[3][0], m[3][1], m[3][2], m[3][3]);
                row += b;
            };
            put(g->NodeModel("Pump", pump) ? glm::inverse(rootModel) * pump : glm::mat4(1.0f));
            static const char* kHandDumpBones[] = {"hand_l", "lowerarm_l", "upperarm_l", "thumb_01_l", "thumb_02_l", "thumb_03_l",
                "index_01_l", "index_02_l", "index_03_l", "middle_01_l", "middle_02_l", "middle_03_l", "ring_01_l", "ring_02_l",
                "ring_03_l", "pinky_01_l", "pinky_02_l", "pinky_03_l", "hand_r", "lowerarm_r", "upperarm_r", "clavicle_r",
                "clavicle_l", "spine_05", "spine_03", "pelvis", "head", "ik_hand_gun"};
            for (const char* name : kHandDumpBones) {
                const int b = body->BoneIndex(name);
                put(b >= 0 ? toRoot * ch->Globals()[(size_t)b] : glm::mat4(0.0f));
            }
            // the same bones as the graph posed them (before the IK and the gun's own moves), in the body's frame, then
            // the gun root in the body's frame
            for (const char* name : kHandDumpBones) {
                const int b = body->BoneIndex(name);
                put(b >= 0 && (size_t)b < ch->GraphGlobals().size() ? ch->GraphGlobals()[(size_t)b] : glm::mat4(0.0f));
            }
            put(rootInBody);
            // then (after a T) the left hand's target in the gun root's frame, the hand's weight, the clip's time, the
            // action layer's weight and how far the hand is on the pump
            row += ",T";
            put(g->LeftTargetInRoot);
            row += "," + std::to_string(g->LeftHandWeight) + "," + std::to_string(g->LeftClipTime) + "," +
                   std::to_string(g->LeftLayerWeight) + "," + std::to_string(g->LeftOnPump);
            m_HandLog.push_back(row);
        }
    }

    // TARTARUS_SHOTS_CONTACT: the skin palettes of the body and the third-person gun as drawn this step (model space at
    // bind -> posed), with each model's meshes written once, so tools/anim/contact_check.py can skin both exactly as the
    // GPU does and test every body vertex against the gun and its props (the shell, the magazine) on every step.
    static const bool contact = Env::Flag(Env::Var::ShotsContact);
    if (contact && body && g && g->InHand() && g->Definition() && body->BodyModel() && g->GunModel()) {
        auto str = [](std::ofstream& o, const std::string& v) {
            const std::uint16_t n = (std::uint16_t)std::min<size_t>(v.size(), 65535);
            o.write((const char*)&n, 2);
            o.write(v.data(), n);
        };
        auto i32 = [](std::ofstream& o, std::int32_t v) { o.write((const char*)&v, 4); };
        // contact_model_<tag>.bin: "TCM1", the bone names by bone id, then per mesh: skinned, vertices (model space at
        // bind), the 8 influences per vertex (when skinned), the triangle indices; then the inverse bind matrices
        static std::set<std::string> written;
        auto model = [&](const Model& m, const std::string& tag) {
            if (!written.insert(tag).second) return;
            std::ofstream o(std::filesystem::u8path(m_Dir + "/contact_model_" + tag + ".bin"), std::ios::binary);
            o.write("TCM1", 4);
            i32(o, m.BoneCount());
            for (int b = 0; b < m.BoneCount(); ++b) str(o, m.BoneNode(b) >= 0 ? m.NodeName(m.BoneNode(b)) : std::string());
            i32(o, m.MeshCount());
            for (int k = 0; k < m.MeshCount(); ++k) {
                const ModelMesh& mesh = m.Mesh(k);
                const std::uint8_t skinned = mesh.Skinned() ? 1 : 0;
                o.write((const char*)&skinned, 1);
                str(o, mesh.Mat.Name);
                i32(o, (std::int32_t)mesh.LocalPositions().size());
                o.write((const char*)mesh.LocalPositions().data(), (std::streamsize)(mesh.LocalPositions().size() * sizeof(glm::vec3)));
                if (skinned) o.write((const char*)mesh.Skin().data(), (std::streamsize)(mesh.Skin().size() * sizeof(SkinInfluence)));
                i32(o, (std::int32_t)mesh.LocalIndices().size());
                o.write((const char*)mesh.LocalIndices().data(), (std::streamsize)(mesh.LocalIndices().size() * sizeof(unsigned int)));
            }
            // then the inverse bind matrix by bone id (palette * its inverse = the bone's posed model transform)
            i32(o, m.BoneCount());
            for (int b = 0; b < m.BoneCount(); ++b) {
                const glm::mat4 ibm = m.InverseBindMatrix(b);
                o.write((const char*)&ibm[0][0], 64);
            }
        };
        const std::string gunTag = g->Definition()->Id;
        model(*body->BodyModel(), "body");
        model(*g->GunModel(), gunTag);
        // contact_frames.bin, one record per step: video frame, segment, action, time, gun tag, flags (1 shell on the hand,
        // 2 magazine on the hand, 4 left hand on the magazine / round, 8 first person), the first-person weight, body model
        // -> world, gun model -> world, the body's palette, the gun's palette
        static std::ofstream frames(std::filesystem::u8path(m_Dir + "/contact_frames.bin"), std::ios::binary);
        i32(frames, m_VideoFrames);
        str(frames, s.Name);
        str(frames, tlAction);
        frames.write((const char*)&tlTime, 4);
        str(frames, gunTag);
        const float fpw = p.View.FirstPersonWeight();
        const std::uint8_t flags = (std::uint8_t)((g->ShellOnHand ? 1 : 0) | (g->MagazineOnHand ? 2 : 0) |
                                                  (g->LeftOnMagazine ? 4 : 0) | (fpw > 0.5f ? 8 : 0));
        frames.write((const char*)&flags, 1);
        frames.write((const char*)&fpw, 4);
        frames.write((const char*)&body->ModelToWorld()[0][0], 64);
        frames.write((const char*)&g->GunWorld()[0][0], 64);
        for (const Model* m : {body->BodyModel(), g->GunModel()}) {
            const std::vector<glm::mat4>& pal = m->SkinPalette();
            i32(frames, (std::int32_t)pal.size());
            frames.write((const char*)pal.data(), (std::streamsize)(pal.size() * sizeof(glm::mat4)));
        }
        frames.flush();
    }
}
