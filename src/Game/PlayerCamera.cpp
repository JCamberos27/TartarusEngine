#include "PlayerCamera.h"

#include <algorithm>
#include <cmath>

namespace {
float Smooth01(float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}
// `x` moved toward `goal` by at most `step`.
float Toward(float x, float goal, float step) { return x < goal ? std::min(goal, x + step) : std::max(goal, x - step); }

constexpr float kSideLegEnd = 0.5f;   // the dolly's sideways leg runs over t 0 .. 0.5
constexpr float kBackLegStart = 0.4f; // and the back leg over t 0.4 .. 1
constexpr float kEyeProbeRadius = 0.06f; // m, the sphere swept from the pivot to the body's eyes
} // namespace

float PlayerCameraRig::SideEase(float t) { return Smooth01(t / kSideLegEnd); }
float PlayerCameraRig::BackEase(float t) { return Smooth01((t - kBackLegStart) / (1.0f - kBackLegStart)); }

glm::vec3 PlayerCameraRig::PathOffset(float t, float side, float aim) const {
    const PlayerCameraSettings& s = Config;
    const float a = std::clamp(aim, 0.0f, 1.0f);
    const float shoulder = s.ShoulderOffset + (s.AimShoulderOffset - s.ShoulderOffset) * a;
    const float height = s.ShoulderHeight + (s.AimShoulderHeight - s.ShoulderHeight) * a;
    const float boom = std::max(0.0f, s.BoomLength + (s.AimBoomLength - s.BoomLength) * a);
    const float lateral = SideEase(t);
    return glm::vec3(side * shoulder * lateral, height * lateral, boom * BackEase(t));
}

void PlayerCameraRig::Update(const PlayerCameraFrame& in) {
    const PlayerCameraSettings& s = Config;
    const float dt = std::max(0.0f, in.Dt);
    const bool snap = m_Snap;
    if (snap) {
        m_T = m_WantThird ? 1.0f : 0.0f;
        m_SideLinear = m_SideTarget;
        m_AimLinear = in.Aim ? 1.0f : 0.0f;
        m_Snap = false;
    } else if (dt > 0.0f) {
        m_T = Toward(m_T, m_WantThird ? 1.0f : 0.0f, dt / std::max(s.DollyTime, 1e-3f));
        m_SideLinear = Toward(m_SideLinear, m_SideTarget, 2.0f * dt / std::max(s.ShoulderSwapTime, 1e-3f));
        m_AimLinear = Toward(m_AimLinear, in.Aim ? 1.0f : 0.0f, dt / std::max(s.AimBlendTime, 1e-3f));
    }
    // Linear progress, eased on the way out: each blend starts and stops gently and turns round mid-way without a jump.
    m_Side = -1.0f + 2.0f * Smooth01((m_SideLinear + 1.0f) * 0.5f);
    m_Aim = Smooth01(m_AimLinear);

    // First person at the body's eyes, as far as the way there is clear; the offset fades out as the boom goes back.
    glm::vec3 pivot = in.Pivot;
    const float headLen = glm::length(in.HeadEye) * (1.0f - Smooth01(m_T));
    if (headLen > 1e-4f) {
        const glm::vec3 dir = glm::normalize(in.HeadEye);
        const float clear = in.Probe ? in.Probe->Clearance(in.Pivot, dir, kEyeProbeRadius, headLen) : headLen;
        pivot += dir * std::clamp(clear, 0.0f, headLen);
    }
    if (m_T <= 0.0f) { // first person: the boom at length 0, the controller's own FOV
        m_Position = pivot;
        m_Fov = in.BaseFov;
        m_Distance = 0.0f;
        m_SideReach = m_BackReach = 1.0f;
        return;
    }

    const float yaw = glm::radians(in.Yaw), pitch = glm::radians(std::clamp(in.Pitch, -89.0f, 89.0f));
    const glm::vec3 front(std::cos(pitch) * std::cos(yaw), std::sin(pitch), std::cos(pitch) * std::sin(yaw));
    const glm::vec3 right(-std::sin(yaw), 0.0f, std::cos(yaw)), up(0.0f, 1.0f, 0.0f);
    const glm::vec3 offset = PathOffset(m_T, m_Side, m_Aim);

    // A leg's reach: cut to what's clear at once, eased back out once the way opens.
    auto reach = [&](float current, float allowed) {
        allowed = std::clamp(allowed, 0.0f, 1.0f);
        if (snap || allowed <= current) return allowed;
        if (dt <= 0.0f) return current;
        return std::min(allowed, current + (allowed - current) * (1.0f - std::exp(-dt / std::max(s.BoomReturnTime, 1e-3f))));
    };
    const float radius = std::max(0.0f, s.ProbeRadius);
    // Leg 1: pivot -> shoulder point (sideways and up).
    const glm::vec3 sideVec = right * offset.x + up * offset.y;
    const float sideLen = glm::length(sideVec);
    float sideAllowed = 1.0f;
    if (in.Probe && sideLen > 1e-4f) sideAllowed = in.Probe->Clearance(pivot, sideVec / sideLen, radius, sideLen) / sideLen;
    m_SideReach = reach(m_SideReach, sideAllowed);
    const glm::vec3 shoulder = pivot + sideVec * m_SideReach;
    // Leg 2: from where leg 1 got to, back along the view.
    const float backLen = offset.z;
    float backAllowed = 1.0f;
    if (in.Probe && backLen > 1e-4f) backAllowed = in.Probe->Clearance(shoulder, -front, radius, backLen) / backLen;
    m_BackReach = reach(m_BackReach, backAllowed);
    m_Position = shoulder - front * (backLen * m_BackReach);
    m_Distance = glm::length(m_Position - pivot);

    const float overShoulder = s.ThirdPersonFovScale * (1.0f + (s.AimFovScale - 1.0f) * m_Aim);
    m_Fov = in.BaseFov * (1.0f + (overShoulder - 1.0f) * Smooth01(m_T));
}
