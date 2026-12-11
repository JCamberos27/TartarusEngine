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

// The dolly's path: one eased move along the view into the eyes (or out of them). The sideways and up part leads a little
// mid-way (by kSideLead x b (1 - b)^2 of the way, b the back part's): over the shoulder, and still a straight line in
// from behind and beside the eyes at the end. The back part's ease is the square of a smoothstep: slow near the eyes
// (the view model's zoom and scale fade there, with the distance), quick through the middle, settling at the shoulder.
constexpr float kSideLead = 1.0f;
constexpr float kEyeProbeRadius = 0.06f; // m, the sphere swept from the pivot to the body's eyes
} // namespace

float PlayerCameraRig::SideEase(float t) {
    const float b = BackEase(t);
    return b + kSideLead * b * (1.0f - b) * (1.0f - b);
}
float PlayerCameraRig::BackEase(float t) {
    const float s = Smooth01(t);
    return s * s;
}

glm::vec3 PlayerCameraRig::PathOffset(float t, float side, float aim) const {
    const PlayerCameraSettings& s = Config;
    const float a = std::clamp(aim, 0.0f, 1.0f);
    const float shoulder = s.ShoulderOffset + (s.AimShoulderOffset - s.ShoulderOffset) * a;
    const float height = s.ShoulderHeight + (s.AimShoulderHeight - s.ShoulderHeight) * a;
    const float boom = std::max(0.0f, s.BoomLength + (s.AimBoomLength - s.BoomLength) * a);
    const float lateral = SideEase(t);
    return glm::vec3(side * shoulder * lateral, height * lateral - BackDrop(t, aim), boom * BackEase(t));
}

float PlayerCameraRig::BackDrop(float t, float aim) const {
    return std::max(0.0f, Config.BoomDrop) * (1.0f - std::clamp(aim, 0.0f, 1.0f)) * BackEase(t);
}

float PlayerCameraRig::AutoFollowYaw(const PlayerCameraSettings& s, float viewYaw, float moveYaw, float speed, float sinceLook,
                                     float dt) {
    if (!s.AutoFollow || !(dt > 0.0f) || speed < s.AutoFollowMinSpeed || sinceLook < s.AutoFollowDelay) return viewYaw;
    float gap = std::fmod(moveYaw - viewYaw + 540.0f, 360.0f) - 180.0f; // -180 .. 180
    if (std::abs(gap) >= s.AutoFollowMaxAngle) return viewYaw;
    const float pace = std::clamp(speed / std::max(s.AutoFollowFullSpeed, 1e-3f), 0.0f, 1.0f);
    // Eased in over the half second after the delay, so the swing never starts with a jerk; faded out toward the side.
    const float ramp = Smooth01((sinceLook - s.AutoFollowDelay) / 0.5f);
    const float fade = 1.0f - Smooth01((std::abs(gap) - s.AutoFollowFadeAngle) /
                                       std::max(s.AutoFollowMaxAngle - s.AutoFollowFadeAngle, 1e-3f));
    const float k = pace * ramp * fade;
    const float step = gap * (1.0f - std::exp(-std::max(s.AutoFollowRate, 0.0f) * k * dt));
    const float most = std::max(s.AutoFollowMaxTurnRate, 0.0f) * k * dt;
    return viewYaw + std::clamp(step, -most, most);
}

void PlayerCameraRig::Update(const PlayerCameraFrame& in) {
    const PlayerCameraSettings& s = Config;
    const float dt = std::max(0.0f, in.Dt);
    bool snap = m_Snap;
    // The blink: closing, then the cut to the other view while shut (no dolly: it lands there), held, then opening.
    m_BlinkCut = false;
    if (snap) {
        m_BlinkPhase = 0;
        m_Lid = 0.0f;
    } else if (dt > 0.0f && m_BlinkPhase != 0) {
        if (m_BlinkPhase == 1) {
            m_Lid = std::min(1.0f, m_Lid + dt / std::max(s.BlinkCloseTime, 1e-3f));
            if (m_Lid >= 1.0f) {
                m_WantThird = !m_WantThird;
                m_BlinkCut = true;
                m_BlinkPhase = 2;
                m_BlinkHeld = 0.0f;
                // Cut: landed in the other view this frame, as a snap does (the shoulder and aim where they are going).
                snap = true;
            }
        } else if (m_BlinkPhase == 2) {
            m_BlinkHeld += dt;
            if (m_BlinkHeld >= s.BlinkHoldTime) m_BlinkPhase = 3;
        } else if (m_BlinkPhase == 3) {
            m_Lid = std::max(0.0f, m_Lid - dt / std::max(s.BlinkOpenTime, 1e-3f));
            if (m_Lid <= 0.0f) m_BlinkPhase = 0;
        }
    }
    if (snap) {
        m_T = m_WantThird ? 1.0f : 0.0f;
        m_TRate = 0.0f;
        m_SideLinear = m_SideTarget;
        m_AimLinear = in.Aim ? 1.0f : 0.0f;
        m_Snap = false;
    } else if (dt > 0.0f) {
        // At the dolly's own rate from rest (the path eases its start); turned round mid-way, the rate eases over to the
        // other way in kDollyTurnSeconds, so the camera slows, stops and comes back instead of bouncing off.
        const float target = m_WantThird ? 1.0f : 0.0f, full = 1.0f / std::max(s.DollyTime, 1e-3f);
        const float want = target > m_T ? full : target < m_T ? -full : 0.0f;
        if (want == 0.0f) m_TRate = 0.0f;
        else if (m_TRate * want <= 0.0f && (m_T <= 0.0f || m_T >= 1.0f)) m_TRate = want; // from rest at an end
        else if (m_TRate * want < 0.0f || std::fabs(m_TRate) < std::fabs(want)) {
            const float step = 2.0f * full * dt / kDollyTurnSeconds;
            m_TRate = want > 0.0f ? std::min(want, m_TRate + step) : std::max(want, m_TRate - step);
        } else m_TRate = want;
        const float before = m_T;
        m_T = std::clamp(m_T + m_TRate * dt, 0.0f, 1.0f);
        // Arrived (or passed it on the turn): stop there.
        if ((before - target) * (m_T - target) <= 0.0f && m_TRate * (target - before) >= 0.0f) {
            m_T = target;
            m_TRate = 0.0f;
        }
        m_SideLinear = Toward(m_SideLinear, m_SideTarget, 2.0f * dt / std::max(s.ShoulderSwapTime, 1e-3f));
        m_AimLinear = Toward(m_AimLinear, in.Aim ? 1.0f : 0.0f, dt / std::max(s.AimBlendTime, 1e-3f));
    }
    // Linear progress, eased on the way out: each blend starts and stops gently and turns round mid-way without a jump.
    m_Side = -1.0f + 2.0f * Smooth01((m_SideLinear + 1.0f) * 0.5f);
    m_Aim = Smooth01(m_AimLinear);

    // The trailing pivot's lag behind the pivot: the pivot's move added, then eased out (across quickly, up and down
    // softer), at most FollowMaxLag. A snap, a teleport (2 m in a frame) or first person starts it over; paused, it holds.
    {
        const glm::vec3 moved = in.Pivot - m_LastPivot;
        if (snap || !m_HaveLastPivot || glm::length(moved) > 2.0f || m_T <= 0.0f) {
            m_Lag = glm::vec3(0.0f);
        } else if (dt > 0.0f) {
            m_Lag -= moved;
            const float across = s.FollowTime > 0.0f ? std::exp(-dt / s.FollowTime) : 0.0f;
            const float upDown = s.FollowTimeVertical > 0.0f ? std::exp(-dt / s.FollowTimeVertical) : 0.0f;
            m_Lag = glm::vec3(m_Lag.x * across, m_Lag.y * upDown, m_Lag.z * across);
        }
        if (const float len = glm::length(m_Lag); len > std::max(s.FollowMaxLag, 0.0f) && len > 0.0f)
            m_Lag *= std::max(s.FollowMaxLag, 0.0f) / len;
        m_LastPivot = in.Pivot;
        m_HaveLastPivot = true;
    }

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
    // The trailing pivot, faded in with the dolly and out with the aim, only as far as the way back to it is clear.
    {
        const glm::vec3 lag = m_Lag * (Smooth01(m_T) * (1.0f - m_Aim));
        const float lagLen = glm::length(lag);
        if (lagLen > 1e-4f) {
            const float clear = in.Probe ? in.Probe->Clearance(pivot, lag / lagLen, std::max(0.0f, s.ProbeRadius), lagLen) : lagLen;
            pivot += lag / lagLen * std::clamp(clear, 0.0f, lagLen);
        }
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
    const float drop = BackDrop(m_T, m_Aim);
    const glm::vec3 sideVec = right * offset.x + up * (offset.y + drop);
    const float sideLen = glm::length(sideVec);
    float sideAllowed = 1.0f;
    if (in.Probe && sideLen > 1e-4f) sideAllowed = in.Probe->Clearance(pivot, sideVec / sideLen, radius, sideLen) / sideLen;
    m_SideReach = reach(m_SideReach, sideAllowed);
    const glm::vec3 shoulder = pivot + sideVec * m_SideReach;
    // Leg 2: from where leg 1 got to, back along the view (and down by the drop).
    const glm::vec3 backVec = -front * offset.z - up * drop;
    const float backLen = glm::length(backVec);
    float backAllowed = 1.0f;
    if (in.Probe && backLen > 1e-4f) backAllowed = in.Probe->Clearance(shoulder, backVec / backLen, radius, backLen) / backLen;
    m_BackReach = reach(m_BackReach, backAllowed);
    m_Position = shoulder + backVec * m_BackReach;
    m_Distance = glm::length(m_Position - pivot);

    const float overShoulder = s.ThirdPersonFovScale * (1.0f + (s.AimFovScale - 1.0f) * m_Aim);
    m_Fov = in.BaseFov * (1.0f + (overShoulder - 1.0f) * Smooth01(m_T));
}
