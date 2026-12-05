#include "AnimCharacter.h"

#include <algorithm>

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
    return Graph.Bind(graph, skel, clips, problems);
}

void AnimCharacter::Update(const AnimFrameInput& in) {
    if (!m_Skel) return;
    Graph.Update(in.Dt, in.Params, m_Pose);
    m_GraphPose = m_Pose;
    LocalToModel(*m_Skel, m_Pose, m_Globals);
    if (in.FootIK && m_HaveFeet && in.Ground) {
        IK::FootGroundingInput g;
        g.Contact[0] = Graph.FootContact(0) > 0.5f;
        g.Contact[1] = Graph.FootContact(1) > 0.5f;
        g.StrideScale = Graph.StrideWarp();
        const glm::vec3 v(in.VelocityWorld.x, 0.0f, in.VelocityWorld.z);
        g.VelocityDirWorld = glm::length(v) > 1e-3f ? glm::normalize(v) : glm::vec3(0.0f);
        Feet.Solve(*m_Skel, m_Pose, m_Globals, in.ModelToWorld, in.Ground, g, in.Dt);
    }
    if (in.LeftHandIK && LeftArm.Valid()) {
        const float w = std::clamp(in.LeftHandWeight, 0.0f, 1.0f) * Graph.LeftHandIKWeight();
        if (w > 0.0f) IK::SolveLimbToTarget(*m_Skel, m_Pose, m_Globals, LeftArm, in.LeftHandTarget, w);
    }
    if (in.Helpers && m_Helpers) m_Helpers->Apply(*m_Skel, m_Pose);
}

} // namespace Anim
