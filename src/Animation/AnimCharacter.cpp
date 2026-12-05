#include "AnimCharacter.h"

#include <algorithm>
#include <cmath>

namespace Anim {

bool AnimCharacter::Init(const Skeleton& skel, const AnimGraphDef& graph, const ClipProvider& clips,
                         const HelperBoneSolver* helpers, std::vector<std::string>* problems) {
    m_Skel = &skel;
    m_Helpers = helpers;
    m_Pose = skel.Bind;
    m_Globals.resize((size_t)skel.Count());
    LocalToModel(skel, m_Pose, m_Globals);
    m_HaveFeet = Feet.Setup(skel);
    LeftArm = IK::LimbChain::Find(skel, "upperarm_l", "lowerarm_l", "hand_l");
    RightArm = IK::LimbChain::Find(skel, "upperarm_r", "lowerarm_r", "hand_r");
    m_Spine.clear();
    for (const char* name : {"spine_01", "spine_02", "spine_03", "spine_04", "spine_05"})
        if (const int b = skel.Find(name); b >= 0) m_Spine.push_back(b);
    return Graph.Bind(graph, skel, clips, problems);
}

void AnimCharacter::Update(const AnimFrameInput& in) {
    if (!m_Skel) return;
    Graph.Update(in.Dt, in.Params, m_Pose);
    m_GraphPose = m_Pose;
    LocalToModel(*m_Skel, m_Pose, m_Globals);
    // Foot IK eases out as the feet leave the ground and back in on landing: the pelvis drop held on a rock's rim or a
    // slope would otherwise vanish in one frame (the whole body and the gun jumping with it).
    constexpr float kFootFadeSeconds = 0.15f;
    const float footGoal = in.FootIK && m_HaveFeet && in.Ground ? 1.0f : 0.0f;
    if (m_FootWeight < 0.0f) m_FootWeight = footGoal; // the first frame: as it stands
    m_FootWeight += std::clamp(footGoal - m_FootWeight, -in.Dt / kFootFadeSeconds, in.Dt / kFootFadeSeconds);
    if (m_FootWeight <= 0.0f && footGoal <= 0.0f && m_HaveFeet) Feet.Reset(); // fully off: start over where it lands
    if (m_FootWeight > 0.0f && m_HaveFeet && in.Ground) {
        IK::FootGroundingInput g;
        g.Weight = m_FootWeight;
        g.Contact[0] = Graph.FootContact(0) > 0.5f;
        g.Contact[1] = Graph.FootContact(1) > 0.5f;
        g.StrideScale = Graph.StrideWarp();
        const glm::vec3 v(in.VelocityWorld.x, 0.0f, in.VelocityWorld.z);
        g.VelocityDirWorld = glm::length(v) > 1e-3f ? glm::normalize(v) : glm::vec3(0.0f);
        Feet.Solve(*m_Skel, m_Pose, m_Globals, in.ModelToWorld, in.Ground, g, in.Dt);
    }
    if (Graph.CarryCount() > 0) Graph.ApplyCarries(m_Pose, m_Globals);
    AimCorrect(in);
    if (in.RightHandIK && RightArm.Valid() && in.RightHandTargetBone >= 0 && in.RightHandTargetBone < m_Skel->Count()) {
        const float w = std::clamp(in.RightHandWeight, 0.0f, 1.0f);
        const glm::mat4 target = m_Globals[(size_t)in.RightHandTargetBone] * in.RightHandTargetOffset;
        if (w > 0.0f) IK::SolveLimbToTarget(*m_Skel, m_Pose, m_Globals, RightArm, target, w);
    }
    if (in.LeftHandIK && LeftArm.Valid()) {
        float w = std::clamp(in.LeftHandWeight, 0.0f, 1.0f);
        if (in.LeftHandClipCurve) w *= Graph.LeftHandIKWeight();
        const bool onBone = in.LeftHandTargetBone >= 0 && in.LeftHandTargetBone < m_Skel->Count();
        const glm::mat4 target = onBone ? m_Globals[(size_t)in.LeftHandTargetBone] * in.LeftHandTargetOffset : in.LeftHandTarget;
        if (w > 0.0f) IK::SolveLimbToTarget(*m_Skel, m_Pose, m_Globals, LeftArm, target, w);
    }
    if (in.Helpers && m_Helpers) m_Helpers->Apply(*m_Skel, m_Pose);
}

void AnimCharacter::AimCorrect(const AnimFrameInput& in) {
    m_AimDegrees = 0.0f;
    const int hand = RightArm.End;
    const float w = std::clamp(in.AimWeight, 0.0f, 1.0f);
    if (!in.AimCorrect || w <= 0.0f || m_Spine.empty() || hand < 0 || in.AimBone < 0 || in.AimBone >= m_Skel->Count()) {
        m_AimTurn = m_AimFull = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
        return;
    }
    if (!in.AimHold) {
        // The muzzle in the hand's frame (the gun bone is carried by it, so it turns with the spine); two passes, as
        // turning about the spine also moves the muzzle a little.
        const glm::mat4 muzzleInHand = AffineInverse(m_Globals[(size_t)hand]) * m_Globals[(size_t)in.AimBone] * in.AimMuzzleOffset;
        const float most = glm::radians(std::max(0.0f, in.AimMaxDegrees));
        m_AimTurn = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
        for (int pass = 0; pass < 2; ++pass) {
            const glm::mat4 muzzle = m_Globals[(size_t)hand] * muzzleInHand;
            const glm::vec3 to = in.AimTarget - glm::vec3(muzzle[3]);
            if (glm::length(to) < 0.3f) break; // too close to have a line
            const glm::vec3 bore = -glm::normalize(glm::vec3(muzzle[2]));
            glm::quat q = IK::RotationBetween(bore, glm::normalize(to));
            const glm::quat total = q * m_AimTurn;
            const float angle = 2.0f * std::acos(std::clamp(std::fabs(total.w), 0.0f, 1.0f));
            if (angle > most && angle > 1e-6f) // cap the whole turn, not each pass
                q = glm::slerp(glm::quat(1.0f, 0.0f, 0.0f, 0.0f), total, most / angle) * glm::inverse(m_AimTurn);
            q = glm::slerp(glm::quat(1.0f, 0.0f, 0.0f, 0.0f), q, w);
            IK::TurnChain(m_Pose, m_Skel->Parents, m_Globals, m_Spine, q);
            m_AimTurn = glm::normalize(q * m_AimTurn);
        }
        // The same turn at full weight (its angle / w about the same axis), for a hold to re-weight.
        const glm::quat t = m_AimTurn.w < 0.0f ? -m_AimTurn : m_AimTurn;
        const float angle = 2.0f * std::acos(std::clamp(t.w, -1.0f, 1.0f));
        const glm::vec3 axis(t.x, t.y, t.z);
        m_AimFull = angle > 1e-6f && glm::length(axis) > 1e-9f
                        ? glm::angleAxis(std::min(angle / w, most), glm::normalize(axis))
                        : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
    } else {
        // Held through a recoil (its kick stays): the turn as last solved, at this frame's weight, so a weight that
        // eases (the hands leaving the gun) eases the turn rather than dropping it on the frame it reaches 0.
        m_AimTurn = glm::slerp(glm::quat(1.0f, 0.0f, 0.0f, 0.0f), m_AimFull, w);
        IK::TurnChain(m_Pose, m_Skel->Parents, m_Globals, m_Spine, m_AimTurn);
    }
    m_AimDegrees = glm::degrees(2.0f * std::acos(std::clamp(std::fabs(m_AimTurn.w), 0.0f, 1.0f)));
    if (Graph.CarryCount() > 0) Graph.ApplyCarries(m_Pose, m_Globals); // the gun back onto the hand the spine moved
}

} // namespace Anim
