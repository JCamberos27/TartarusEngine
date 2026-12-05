#pragma once
// One animated character's whole per-frame pipeline, the same for the player and NPCs:
//
//   AnimParams -> AnimGraphInstance (layers, blends, inertialization, events)
//              -> foot / pelvis grounding (contact-window foot locks, stride warp) at fixed 60 Hz sub-steps
//              -> left-hand IK (target x the clips' IK weight curve)
//              -> helper bones (twist, correctives)
//              -> the pose, ready for Model::SetLocalPose
//
// Shared data (skeleton, graph, clips, helper rules) is borrowed and must outlive the character. Nothing allocates per
// frame once Init has run.
#include "AnimGraph.h"
#include "AnimIK.h"
#include "HelperBones.h"

namespace Anim {

struct AnimFrameInput {
    float Dt = 1.0f / 60.0f;
    AnimParams Params;
    glm::mat4 ModelToWorld{1.0f};        // places the character (model y = 0 is the capsule's base)
    const IK::GroundQuery* Ground = nullptr; // null: no foot grounding
    glm::vec3 VelocityWorld{0.0f};       // for the stride warp
    bool FootIK = true;
    bool LeftHandIK = false;
    glm::mat4 LeftHandTarget{1.0f};      // model space (e.g. the weapon's grip socket in the character's frame)
    float LeftHandWeight = 1.0f;         // x the clips' left-hand IK curve
    bool Helpers = true;
};

class AnimCharacter {
public:
    // Binds the graph to the skeleton and clips; `helpers` (optional) must already be bound to `skel`. Problems (missing
    // clips, bones) are appended to `problems`. False when the graph can't run.
    bool Init(const Skeleton& skel, const AnimGraphDef& graph, const ClipProvider& clips, const HelperBoneSolver* helpers,
              std::vector<std::string>* problems = nullptr);
    void Update(const AnimFrameInput& in);
    const Pose& Output() const { return m_Pose; }
    // The graph's pose this frame, before grounding, IK and helpers (the animation as played).
    const Pose& GraphPose() const { return m_GraphPose; }
    // Model-space matrices of the output before the helper bones were driven (what IK saw last).
    const std::vector<glm::mat4>& Globals() const { return m_Globals; }

    AnimGraphInstance Graph;
    IK::FootGrounding Feet;
    IK::LimbChain LeftArm;

private:
    const Skeleton* m_Skel = nullptr;
    const HelperBoneSolver* m_Helpers = nullptr;
    bool m_HaveFeet = false;
    Pose m_Pose;
    Pose m_GraphPose;
    std::vector<glm::mat4> m_Globals;
};

} // namespace Anim
