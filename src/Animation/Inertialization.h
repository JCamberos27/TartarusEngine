#pragma once
// Inertialization by dead blending (Holden, "Dead Blending", 2023), on a full Pose.
//
// At a transition the pose that was on screen doesn't snap: the outgoing pose and its velocity (per bone angular and
// linear velocity, from the last two output poses) are extrapolated forward with the velocity decaying (DecayHalflife),
// and the output cross-fades from that extrapolated pose to the new animation over the blend time with a smoothstep
// weight. Nothing is added to the new animation, so the result can't overshoot past either pose.
//
//   - a transition mid-blend starts from what's on screen (the last output), so chained transitions stay continuous
//   - the extrapolated angular / linear velocity is clamped, so a noisy last frame can't spin or fling a bone
//   - each bone's quaternion hemisphere is chosen once, at the blend's first update, and then kept continuous: a bone
//     whose source and target drift across 180 degrees apart mid-blend keeps going the way it went instead of jumping
//     to the other side
//
// No allocation after the first transition of a given bone count.
#include "AnimPose.h"

namespace Anim {

struct InertializationParams {
    float BlendTime = 0.2f;                          // s, the cross-fade from the extrapolated pose to the new animation
    float DecayHalflife = 0.05f;                     // s, the extrapolated velocity's decay
    float MaxAngularVelocity = 4.0f * 3.14159265f;   // rad/s
    float MaxLinearVelocity = 6.0f;                  // m/s
};

class Inertialization {
public:
    InertializationParams Params;

    // Start a blend: the output continues from what was shown (`last`, and `previous` one `dt` before it). `blendTime`
    // > 0: this blend's cross-fade lasts that long instead of Params.BlendTime.
    void Transition(const Pose& previous, const Pose& last, float dt, float blendTime = -1.0f);
    // Advance by dt and blend into `target` (the new animation's pose this frame) into `out` (`target` itself when no
    // blend is running). `out` may alias `target`.
    void Update(float dt, const Pose& target, Pose& out);
    bool Blending() const { return m_Active; }
    float BlendWeight() const; // 0 = all extrapolated source, 1 = all target
    void Reset() { m_Active = false; }

private:
    bool m_Active = false;
    bool m_GoalSet = false;
    float m_Time = 0.0f;
    float m_BlendTime = 0.2f;
    std::vector<glm::quat> m_Rot;
    std::vector<glm::vec3> m_AngVel; // scaled angle-axis per second, in the bone's parent space
    std::vector<glm::quat> m_Goal;   // the target as last blended into, its sign kept continuous
    std::vector<glm::vec3> m_Pos, m_LinVel;
    std::vector<glm::vec3> m_Scale;
};

namespace InertializationMath {
// Rotation <-> scaled angle-axis (the rotation vector: axis * angle).
glm::quat FromScaledAngleAxis(const glm::vec3& v);
glm::vec3 ToScaledAngleAxis(const glm::quat& q);
// The angular velocity (parent space) taking `a` to `b` in `dt`: b = FromScaledAngleAxis(w * dt) * a.
glm::vec3 AngularVelocity(const glm::quat& a, const glm::quat& b, float dt);
float Smoothstep(float x);
// Spherical interpolation along the arc from `a` to `b` as signed - no switch to the shorter way when dot(a, b) < 0 (the
// caller picks the hemisphere). `b` within a hair of `-a` (the same rotation a full turn round) is taken as `-b`.
glm::quat SlerpAsSigned(const glm::quat& a, const glm::quat& b, float t);
} // namespace InertializationMath

} // namespace Anim
