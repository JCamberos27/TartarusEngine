#include "ViewMotion.h"

#include <algorithm>
#include <cmath>

namespace {

constexpr float kTwoPi = 6.2831853f;

float Clamp01(float x) { return std::clamp(x, 0.0f, 1.0f); }

// The turn's rotation vector (degrees about x, y, z).
glm::vec3 TurnDegrees(const glm::quat& q) {
    glm::quat n = glm::normalize(q);
    if (n.w < 0.0f) n = -n;
    const float s = std::sqrt(std::max(0.0f, 1.0f - n.w * n.w));
    if (s < 1e-6f) return glm::vec3(0.0f);
    const float angle = 2.0f * std::acos(std::clamp(n.w, -1.0f, 1.0f));
    return glm::vec3(n.x, n.y, n.z) / s * glm::degrees(angle);
}

} // namespace

void ViewSpring3::Step(const glm::vec3& target, float frequency, float damping, float dt) {
    if (!(dt > 0.0f)) return;
    const float w = kTwoPi * std::max(frequency, 0.01f);
    // Semi-implicit, in steps no longer than 1/240 s, so a long frame stays stable.
    const int n = std::max(1, (int)std::ceil(dt * 240.0f));
    const float h = dt / (float)n;
    for (int i = 0; i < n; ++i) {
        Velocity += (w * w * (target - Value) - 2.0f * damping * w * Velocity) * h;
        Value += Velocity * h;
    }
}

void ViewMotion::Reset() {
    const ViewMotionTuning keep = Tuning;
    *this = ViewMotion{};
    Tuning = keep;
}

void ViewMotion::UpdateAction(const ViewMotionAction& in) {
    const ViewMotionTuning& t = Tuning;
    glm::vec3 target(0.0f);
    const float w = in.On ? Clamp01(in.Weight) : 0.0f;
    if (w > 0.0f) {
        // A share of the gun's own turn (pitch, yaw, roll: about the camera's x, y, z).
        target = TurnDegrees(in.Turn) * t.ActionTurnShare;
        // And a look toward where it went: up for a gun raised, right (yaw down) for one moved right.
        const float depth = std::max(t.ActionDepth, 0.05f);
        target.x += glm::degrees(std::atan2(in.Move.y, depth)) * t.ActionLookShare;
        target.y += glm::degrees(std::atan2(-in.Move.x, depth)) * t.ActionLookShare;
        target *= 1.0f + (t.ActionAimScale - 1.0f) * Clamp01(in.Aim);
        // A soft limit (a hard clamp holds flat and lets go with a corner), then the weight: an action fading, or one
        // that counts for less (a draw), scales what shows.
        for (int i = 0; i < 3; ++i) target[i] = t.ActionMax[i] * std::tanh(target[i] / std::max(t.ActionMax[i], 0.01f));
        target *= std::max(in.Share, 0.0f);
    }
    // What was shown lets go over ActionRelease; an action fading in or out blends from (or into) that, never from
    // nothing: an action cut off, or one gun's holster and the next one's draw, carry on from the angle shown.
    if (in.Dt > 0.0f) m_ActionHeld *= std::exp(-in.Dt / std::max(t.ActionRelease, 0.01f));
    if (w > 0.0f) m_ActionHeld = target = m_ActionHeld + (target - m_ActionHeld) * w;
    else target = m_ActionHeld;
    m_ActionTarget = target;
    m_Action.Step(target, t.ActionFrequency, t.ActionDamping, in.Dt);
}

void ViewMotion::UpdateLocomotion(const ViewMotionLocomotion& in) {
    const ViewMotionTuning& t = Tuning;
    if (!(in.Dt > 0.0f)) return;
    glm::vec3 fwd(in.Forward.x, 0.0f, in.Forward.z);
    fwd = glm::length(fwd) > 1e-4f ? glm::normalize(fwd) : glm::vec3(0.0f, 0.0f, -1.0f);
    const glm::vec3 right = glm::cross(fwd, glm::vec3(0.0f, 1.0f, 0.0f));
    const glm::vec3 flat(in.Velocity.x, 0.0f, in.Velocity.z);
    const float aimScale = 1.0f + (t.LocoAimScale - 1.0f) * Clamp01(in.Aim);
    const float on = in.On ? 1.0f : 0.0f;

    // The body's acceleration (forward, right), smoothed over ~0.1 s: a stop or a start, not a frame's noise.
    if (m_HaveVelocity && in.Grounded) {
        const glm::vec3 a = (flat - glm::vec3(m_LastVelocity.x, 0.0f, m_LastVelocity.z)) / in.Dt;
        const glm::vec2 now(glm::dot(a, fwd), glm::dot(a, right));
        m_Accel += (now - m_Accel) * (1.0f - std::exp(-in.Dt / 0.1f));
    } else {
        m_Accel *= std::exp(-in.Dt / 0.1f);
    }
    m_LastVelocity = in.Velocity;
    m_HaveVelocity = true;

    // The lean: the nod (speeding up, the head lags back and the view tips up; slowing, it tips forward) and the roll
    // into a strafe (moving right, the right side down).
    const float side = glm::dot(flat, right);
    glm::vec3 lean(0.0f);
    lean.x = std::clamp(m_Accel.x * t.NodPerAccel, -t.NodMax, t.NodMax);
    lean.z = -t.StrafeRoll * std::clamp(side / std::max(t.RunSpeed, 0.1f), -1.0f, 1.0f);
    if (!in.Grounded) lean = glm::vec3(0.0f);
    m_Lean.Step(lean * aimScale * on, t.LocoFrequency, t.LocoDamping, in.Dt);

    // The stride: onto the right foot after it lands (right side down), the left after it. Its size by speed, eased
    // in and out (a stop, a jump) so it never pops.
    const float speed = glm::length(flat);
    float amp = 0.0f;
    if (speed > 0.2f) {
        const float u = Clamp01((speed - t.WalkSpeed) / std::max(t.RunSpeed - t.WalkSpeed, 0.1f));
        amp = (t.StrideRollWalk + (t.StrideRollRun - t.StrideRollWalk) * u) * Clamp01(speed / std::max(t.WalkSpeed, 0.1f));
    }
    // Through a spring (a phase that jumps or drops out, a stop, mustn't pop the roll); led by its lag at the stride's
    // rate so the peak still lands StridePeak after the footfall.
    const bool stride = in.On && in.Grounded && in.StridePhase >= 0.0f && amp > 0.0f;
    {
        // A critically damped spring's lag at the stride's rate: atan2(2 w wn, wn^2 - w^2), as a share of a stride.
        const float wn = kTwoPi * std::max(t.StrideFrequency, 0.01f), ws = kTwoPi * std::max(in.StrideRate, 0.0f);
        m_StrideLead = std::atan2(2.0f * ws * wn, wn * wn - ws * ws) / kTwoPi;
    }
    float rollTarget = 0.0f;
    if (stride) rollTarget = -amp * aimScale * std::cos(kTwoPi * (in.StridePhase - t.StridePeak + m_StrideLead));
    m_Stride.Step(glm::vec3(rollTarget, 0.0f, 0.0f), t.StrideFrequency, 1.0f, in.Dt);
    m_StrideRoll = m_Stride.Value.x;

    // Landing: the fall's speed at touchdown kicks the dip (down, and the view nods down), which springs back.
    if (!in.Grounded) m_FallSpeed = std::max(0.0f, -in.Velocity.y);
    if (in.Grounded && !m_WasGrounded && in.On && m_FallSpeed > t.LandMinSpeed) {
        const float over = m_FallSpeed - t.LandMinSpeed;
        const float dip = std::min(over * t.LandDipPerSpeed, t.LandDipMax);
        const float nod = std::min(over * t.LandNodPerSpeed, t.LandNodMax);
        // A push on the spring that decays (not a kick of velocity: the view would be fastest on the first frame),
        // sized so the spring peaks at the dip. The peak for a unit push is found once per tuning, by running it.
        const glm::vec3 key(t.LandFrequency, t.LandDamping, t.LandPulseTime);
        if (key != m_LandPeakKey) {
            ViewSpring3 s;
            float pulse = 1.0f, push = 0.0f, peak = 0.0f;
            const float step = 1.0f / 240.0f, tau = std::max(t.LandPulseTime, 0.005f);
            for (int i = 0; i < 480; ++i) {
                pulse *= std::exp(-step / tau);
                push += (pulse - push) * (1.0f - std::exp(-step / tau));
                s.Step(glm::vec3(push, 0.0f, 0.0f), t.LandFrequency, t.LandDamping, step);
                peak = std::max(peak, s.Value.x);
            }
            m_LandPeakPerUnit = peak;
            m_LandPeakKey = key;
        }
        m_LandPulse += glm::vec3(dip, nod, 0.0f) / std::max(m_LandPeakPerUnit, 1e-4f) * aimScale;
    }
    if (in.Grounded) m_FallSpeed = 0.0f;
    m_WasGrounded = in.Grounded;
    {
        // Sub-stepped as the peak was found, so a frame's length doesn't change the dip.
        const float tau = std::max(t.LandPulseTime, 0.005f);
        const int n = std::max(1, static_cast<int>(std::ceil(in.Dt * 240.0f)));
        const float h = in.Dt / static_cast<float>(n);
        for (int i = 0; i < n; ++i) {
            m_LandPulse *= std::exp(-h / tau);
            m_LandPush += (m_LandPulse - m_LandPush) * (1.0f - std::exp(-h / tau));
            m_Land.Step(m_LandPush, t.LandFrequency, t.LandDamping, h);
        }
    }
}

CameraEffectPose ViewMotion::Locomotion() const {
    const glm::vec3 deg(m_Lean.Value.x - m_Land.Value.y, 0.0f, m_Lean.Value.z + m_StrideRoll);
    return ViewMotionPose(deg, glm::vec3(0.0f, -m_Land.Value.x, 0.0f));
}

CameraEffectPose ViewMotion::Action() const { return ViewMotionPose(m_Action.Value); }

CameraEffectPose ViewMotionPose(const glm::vec3& degrees, const glm::vec3& move) {
    CameraEffectPose p;
    p.Position = move;
    p.Rotation = glm::normalize(glm::angleAxis(glm::radians(degrees.y), glm::vec3(0.0f, 1.0f, 0.0f)) *
                                glm::angleAxis(glm::radians(degrees.x), glm::vec3(1.0f, 0.0f, 0.0f)) *
                                glm::angleAxis(glm::radians(degrees.z), glm::vec3(0.0f, 0.0f, 1.0f)));
    return p;
}
