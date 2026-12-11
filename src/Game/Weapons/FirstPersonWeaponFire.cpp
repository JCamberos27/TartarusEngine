// FirstPersonWeapon: the shot (pellets, the ray, the hit), the tracers and spent cases, the muzzle effects and the
// debug shot lines.

#include "FirstPersonWeapon.h"
#include "FirstPersonWeaponInternal.h"

#include "Renderer/Resources/AssetLibrary.h"
#include "Components.h"
#include "Core/Paths.h"
#include "Log.h"
#include "PhysicsTypes.h"
#include "PhysicsWorld.h"
#include "Renderer/Model.h"
#include "Animation/AnimIK.h"
#include "World.h"
#include "RotationMath.h"

#include <glm/gtc/matrix_transform.hpp>

#include <chrono>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtx/quaternion.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>

using namespace FpwDetail;

bool WeaponFireClipShown(const WeaponDefinition& def, bool hasRecoil, bool aiming) {
    return !hasRecoil || (def.FirstPerson.HipFireClip && !aiming);
}

float SemiClimbHold(const WeaponDefinition& def) {
    const float cycle = def.Fire.CycleSeconds();
    return cycle > 0.0f ? std::min(cycle, kSemiClimbHoldSeconds) : kSemiClimbHoldSeconds;
}

glm::vec3 PelletDirection(const glm::vec3& dir, float halfAngleDegrees, float u1, float u2) {
    if (!(halfAngleDegrees > 0.0f)) return dir;
    const float cosMax = std::cos(glm::radians(halfAngleDegrees));
    const float c = 1.0f - u1 * (1.0f - cosMax), s = std::sqrt(std::max(0.0f, 1.0f - c * c));
    const float phi = 6.28318530718f * u2;
    const glm::vec3 a = std::abs(dir.y) < 0.9f ? glm::vec3(0.0f, 1.0f, 0.0f) : glm::vec3(1.0f, 0.0f, 0.0f);
    const glm::vec3 x = glm::normalize(glm::cross(a, dir)), y = glm::cross(dir, x);
    return glm::normalize(dir * c + (x * std::cos(phi) + y * std::sin(phi)) * s);
}

void FirstPersonWeapon::FireShots(int count, const Frame& f) {
    if (count <= 0) return;
    const glm::mat4 muzzle = ShotMuzzle();
    const WeaponFire& fire = m_Def.Fire;
    const float range = f.Range > 0.0f ? f.Range : fire.Range;
    QueryFilter filter;
    filter.HitTriggers = 0;
    const glm::vec3 aim = m_AimPoint; // the crosshair's point: the camera's ray (Step)
    const bool physics = PhysicsWorld::IsActive();
    const int pellets = std::max(1, fire.Pellets);
    const float spread = m_WantAim ? fire.SpreadAim : fire.SpreadHip;
    std::uniform_real_distribution<float> unit(0.0f, 1.0f);
    for (int i = 0; i < count; ++i) {
        const glm::vec3 from(muzzle[3]);
        glm::vec3 line = aim - from;
        const float len = glm::length(line);
        if (!(len > 1e-4f)) continue;
        line /= len;
        float pushed = 0.0f;
        for (int p = 0; p < pellets; ++p) {
            // A pellet's own line inside the cone; one round with no spread flies dead on the crosshair (and stops just
            // past it: the aim point is on the surface the camera's ray found).
            const bool straight = pellets == 1 && !(spread > 0.0f);
            const glm::vec3 dir = straight ? line : PelletDirection(line, spread, unit(m_ShotRng), unit(m_ShotRng));
            const float reach = straight ? std::min(len + 0.05f, range) : range;
            WeaponShot s;
            s.Muzzle = from;
            s.AimPoint = aim;
            s.Impact = straight ? aim : from + dir * reach;
            RaycastHit h;
            if (physics && PhysicsWorld::RaycastFiltered(&s.Muzzle.x, &dir.x, reach, filter, h) && h.Hit) {
                s.Impact = glm::vec3(h.Point[0], h.Point[1], h.Point[2]);
                s.Hit = true;
                if (m_Hits.size() < 256) {
                    WeaponHit w;
                    w.Point = s.Impact;
                    w.Normal = glm::vec3(h.Normal[0], h.Normal[1], h.Normal[2]);
                    w.Dir = dir;
                    w.Entity = h.Entity;
                    w.HoleRadius = fire.HoleRadius;
                    w.Pellets = pellets;
                    m_Hits.push_back(w);
                }
                // The shove: the round's, shared between its pellets (each capped as the whole round's would be).
                if (fire.Impulse > 0.0f) {
                    const glm::vec3 j = dir * (fire.Impulse / (float)pellets);
                    pushed += PhysicsWorld::AddImpulseAtPoint(h.Entity, &j.x, h.Point, fire.MaxPushSpeed / (float)pellets);
                }
            }
            m_Shots.push_back(s);
        }
        const WeaponShot& s = m_Shots.back();
        char msg[220];
        std::snprintf(msg, sizeof(msg), "[Weapon] shot from (%.2f %.2f %.2f) to (%.2f %.2f %.2f)%s%s", s.Muzzle.x,
                      s.Muzzle.y, s.Muzzle.z, s.Impact.x, s.Impact.y, s.Impact.z, s.Hit ? " hit" : "",
                      pellets > 1 ? " (last pellet)" : "");
        Log::Info(msg);
        if (pushed > 0.0f) {
            std::snprintf(msg, sizeof(msg), "[Weapon] pushed %.2f N*s", pushed);
            Log::Info(msg);
        }
    }
}

bool FirstPersonWeapon::BlockedShot(const glm::vec3& muzzle, const glm::vec3& aimPoint, glm::vec3& at) {
    if (!PhysicsWorld::IsActive()) return false;
    glm::vec3 dir = aimPoint - muzzle;
    const float len = glm::length(dir);
    if (!(len > 0.15f)) return false;
    dir /= len;
    QueryFilter filter;
    filter.HitTriggers = 0;
    RaycastHit h;
    if (!PhysicsWorld::RaycastFiltered(&muzzle.x, &dir.x, len - 0.1f, filter, h) || !h.Hit) return false;
    at = glm::vec3(h.Point[0], h.Point[1], h.Point[2]);
    return true;
}

void FirstPersonWeapon::PresentShots(const Frame& f) {
    if (!m_PosedThisFrame) return;
    m_PosedThisFrame = false;
    // The muzzle against the aim point: a wall the barrel is up against takes the shot short of the crosshair.
    m_Blocked = false;
    if (!m_Controller.Holstered()) {
        m_BlockedMuzzle = glm::vec3(ShotMuzzle()[3]);
        m_Blocked = BlockedShot(m_BlockedMuzzle, m_AimPoint, m_BlockedPoint);
    }
    // The muzzle effects: what is live ages and follows the muzzle as drawn, then this step's rounds, then the light.
    const int rounds = m_Controller.ShotsThisStep();
    const glm::mat4 drawn = DrawnMuzzle(f);
    if (m_HasMuzzleFx) m_MuzzleFx.Update(f.dt, drawn, f.FirstPersonView ? ViewModelDepth : 0.0f);
    // The tracers in flight: one that struck nothing flies on until it meets the world (a ray along this frame's flight).
    const auto tracerStart = std::chrono::steady_clock::now();
    {
        QueryFilter filter;
        filter.HitTriggers = 0;
        const bool physics = PhysicsWorld::IsActive();
        m_Tracers.Update(f.dt, [&](const glm::vec3& a, const glm::vec3& b, glm::vec3& hit) {
            const glm::vec3 d = b - a;
            const float len = glm::length(d);
            if (!physics || !(len > 1e-4f)) return false;
            const glm::vec3 dir = d / len;
            RaycastHit h;
            if (!PhysicsWorld::RaycastFiltered(&a.x, &dir.x, len, filter, h) || !h.Hit) return false;
            hit = glm::vec3(h.Point[0], h.Point[1], h.Point[2]);
            return true;
        });
    }
    const size_t shotsBefore = m_Shots.size();
    FireShots(rounds, f);
    // Every round's (pellet's) tracer: out of the barrel as seen (the view model is drawn at its own FOV), on its line to
    // the crosshair's point (a pellet's to its own), ending where the shot struck.
    if (m_Shots.size() > shotsBefore) {
        glm::vec3 from(drawn[3]);
        if (f.FirstPersonView && m_ViewModelScale != 1.0f) {
            const glm::mat4 toView = glm::inverse(f.CameraWorld);
            from = glm::vec3(f.CameraWorld * glm::scale(glm::mat4(1.0f), glm::vec3(m_ViewModelScale, m_ViewModelScale, 1.0f)) *
                             toView * glm::vec4(from, 1.0f));
        }
        const bool pellets = m_Def.Fire.Pellets > 1;
        for (size_t i = shotsBefore; i < m_Shots.size(); ++i) {
            const WeaponShot& s = m_Shots[i];
            m_Tracers.Fire(m_Def.Fire.Tracer, m_Def.Fire.Ballistics, from, s.Impact, s.Hit ? &s.Impact : nullptr, pellets,
                           0.5f * f.dt);
        }
    }
    TracerMs = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - tracerStart).count();
    // The spent cases: one a round as it fires, or the hulls left in the gun as the action's event works them out. A
    // cylinder (a live model) dumps every chamber at once: the hulls fired since it was filled, then the live rounds.
    if (m_Def.Eject.Enabled) {
        const WeaponEject& ej = m_Def.Eject;
        if (ej.On == "shot") {
            for (int i = 0; i < rounds; ++i) Eject(f);
        } else {
            m_Spent = std::min(m_Spent + rounds, std::max(1, (int)ej.Origins.size()));
            for (const WeaponEventRecord& e : m_Controller.Events())
                if (e.Event == ej.On && m_Spent > 0) {
                    const int chambers = (int)ej.Origins.size();
                    if (!ej.LiveModel.empty()) {
                        m_EjectSlot = 0;
                        for (int n = 0; n < chambers; ++n) Eject(f, n >= m_Spent);
                    } else {
                        if (chambers > 0 && m_Spent == chambers) m_EjectSlot = 0;
                        for (int n = chambers == 0 ? 1 : m_Spent; n > 0; --n) Eject(f);
                    }
                    m_Spent = 0;
                }
        }
    }
    if (m_HasMuzzleFx) {
        // Drawn at its own FOV, the gun is seen stretched about the view axis: what leaves it into the world (the smoke)
        // leaves the barrel as seen, as the old view model's did.
        glm::mat4 seen = drawn;
        if (f.FirstPersonView && m_ViewModelScale != 1.0f) {
            const glm::mat4 toView = glm::inverse(f.CameraWorld);
            seen = f.CameraWorld * glm::scale(glm::mat4(1.0f), glm::vec3(m_ViewModelScale, m_ViewModelScale, 1.0f)) * toView * drawn;
        }
        for (int i = 0; i < rounds; ++i) m_MuzzleFx.Fire(drawn, &seen);
        m_MuzzleFx.PlaceLight();
    }
}

void FirstPersonWeapon::Eject(const Frame& f, bool live) {
    const WeaponEject& ej = m_Def.Eject;
    if (!m_Weapon || ej.Model.empty()) return;
    glm::mat4 bone(1.0f), muzzleBone(1.0f);
    if (!m_Weapon->NodeTransform(ej.Bone, bone)) {
        if (!m_EjectWarned) Log::Warn("[Weapon] " + m_Def.DisplayName + ": eject.bone '" + ej.Bone + "' is not in the gun model.");
        m_EjectWarned = true;
        return;
    }
    m_Weapon->NodeTransform(m_Def.Muzzle.Bone, muzzleBone);
    // The gun as the player sees it: first person, this rig's, stretched about the view axis as it is drawn (the old
    // view model's port); third person, the body's, found from its muzzle.
    glm::mat4 R;
    if (f.FirstPersonView) {
        R = m_WeaponWorld * bone;
        if (m_ViewModelScale != 1.0f)
            R = f.CameraWorld * glm::scale(glm::mat4(1.0f), glm::vec3(m_ViewModelScale, m_ViewModelScale, 1.0f)) * glm::inverse(f.CameraWorld) * R;
    } else {
        R = ShotMuzzle() * glm::inverse(muzzleBone * FittedMuzzleOffset()) * bone;
    }
    const int slot = m_EjectSlot++;
    const glm::vec3 local = ej.Origins.empty() ? ej.Origin : ej.Origins[(size_t)slot % ej.Origins.size()];
    const glm::vec3 port(R * glm::vec4(local, 1.0f));
    const glm::vec3 out = glm::normalize(glm::mat3(R) * ej.Direction);
    const glm::vec3 muzzle(R * glm::inverse(bone) * muzzleBone * FittedMuzzleOffset()[3]);
    glm::vec3 bore = muzzle - port;
    bore = glm::dot(bore, bore) > 1e-8f ? glm::normalize(bore) : -glm::normalize(glm::vec3(f.CameraWorld[2]));
    // Out along the eject direction inside a small cone; the case leaves lying down the bore, base first, tumbling end
    // over end about the axis across the bore and the throw (the mesh's long axis is its local +Y).
    std::uniform_real_distribution<float> u(0.0f, 1.0f), s(-1.0f, 1.0f);
    const glm::vec3 dir = PelletDirection(out, ej.Spread, u(m_EjectRng), u(m_EjectRng));
    CasingSpawn c;
    c.Model = live && !ej.LiveModel.empty() ? ej.LiveModel : ej.Model;
    c.Material = ej.Material;
    c.Position = port;
    c.Velocity = dir * ej.Speed * (1.0f + ej.SpeedJitter * s(m_EjectRng));
    glm::vec3 across = glm::cross(bore, dir);
    if (glm::dot(across, across) < 1e-6f) across = glm::vec3(0.0f, 1.0f, 0.0f);
    const glm::vec3 a = glm::normalize(across);
    const glm::vec3 y = -bore, x = glm::normalize(glm::cross(y, a)), z = glm::cross(x, y);
    c.Rotation = glm::quat_cast(glm::mat3(x, y, z));
    c.AngularVelocity = a * ej.Spin * (0.75f + 0.5f * u(m_EjectRng)) + glm::vec3(s(m_EjectRng), s(m_EjectRng), s(m_EjectRng)) * ej.Spin * 0.2f;
    if (DebugEjections) {
        const glm::vec3 cf = -glm::normalize(glm::vec3(f.CameraWorld[2])), cr = glm::normalize(glm::vec3(f.CameraWorld[0]));
        const glm::vec3 rel = port - glm::vec3(f.CameraWorld[3]);
        std::printf("[EjectDbg] fp=%d port(r %.3f f %.3f u %.3f) out(r %.2f f %.2f u %.2f) bore(r %.2f f %.2f u %.2f)\n", (int)f.FirstPersonView,
                    glm::dot(rel, cr), glm::dot(rel, cf), rel.y, glm::dot(out, cr), glm::dot(out, cf), out.y, glm::dot(bore, cr), glm::dot(bore, cf), bore.y);
    }
    if (m_Ejections.size() < 64) m_Ejections.push_back(c);
}

void FirstPersonWeapon::GatherShotLines(std::vector<float>& out) const {
    auto seg = [&](const glm::vec3& a, const glm::vec3& b, const glm::vec4& c) {
        out.insert(out.end(), {a.x, a.y, a.z, c.r, c.g, c.b, c.a, b.x, b.y, b.z, c.r, c.g, c.b, c.a});
    };
    // The blocked cue: a red ring facing the muzzle where the shot would really land, and the line to it.
    if (ShowBlockedCue && m_Blocked) {
        const glm::vec3 n = glm::normalize(m_BlockedMuzzle - m_BlockedPoint);
        const glm::vec3 u = glm::normalize(std::fabs(n.y) < 0.9f ? glm::cross(n, glm::vec3(0, 1, 0)) : glm::cross(n, glm::vec3(1, 0, 0)));
        const glm::vec3 w = glm::cross(n, u), c = m_BlockedPoint + n * 0.01f;
        const glm::vec4 red(1.0f, 0.2f, 0.15f, 1.0f);
        const float r = 0.05f;
        for (int i = 0; i < 16; ++i) {
            const float a0 = 6.2831853f * (float)i / 16.0f, a1 = 6.2831853f * (float)(i + 1) / 16.0f;
            seg(c + (u * std::cos(a0) + w * std::sin(a0)) * r, c + (u * std::cos(a1) + w * std::sin(a1)) * r, red);
        }
        seg(c - u * r * 0.6f, c + u * r * 0.6f, red);
        seg(c - w * r * 0.6f, c + w * r * 0.6f, red);
        seg(m_BlockedMuzzle, m_BlockedPoint, glm::vec4(1.0f, 0.2f, 0.15f, 0.35f));
    }
    if (!ShowShotLines) return;
    for (const WeaponShot& s : m_Shots) {
        const float fade = 1.0f - s.Age / kShotLineSeconds;
        seg(s.Muzzle, s.Impact, glm::vec4(1.0f, 0.85f, 0.2f, fade));
        if (s.AimPoint != s.Impact) seg(s.Impact, s.AimPoint, glm::vec4(0.5f, 0.5f, 0.5f, 0.5f * fade));
        const float r = 0.06f;
        const glm::vec4 red(1.0f, 0.25f, 0.2f, fade);
        seg(s.Impact - glm::vec3(r, 0, 0), s.Impact + glm::vec3(r, 0, 0), red);
        seg(s.Impact - glm::vec3(0, r, 0), s.Impact + glm::vec3(0, r, 0), red);
        seg(s.Impact - glm::vec3(0, 0, r), s.Impact + glm::vec3(0, 0, r), red);
    }
}
