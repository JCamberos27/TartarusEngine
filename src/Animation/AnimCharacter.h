#pragma once
// One animated character's whole per-frame pipeline, the same for the player and NPCs:
//
//   AnimParams -> AnimGraphInstance (layers, blends, inertialization, events)
//              -> foot / pelvis grounding (contact-window foot locks, stride warp) at fixed 60 Hz sub-steps
//              -> the graph's carried bones re-placed (a gun bone follows the hand the pelvis moved)
//              -> aim correction (the spine turns a held gun's bore the rest of the way onto the aim point)
//              -> right-hand IK (a held gun's grip), left-hand IK (target x the clips' IK weight curve)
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
    // Or a target on a bone as posed this frame (after grounding and carries): that bone's model matrix x the offset.
    int LeftHandTargetBone = -1;
    glm::mat4 LeftHandTargetOffset{1.0f};
    float LeftHandWeight = 1.0f;         // x the clips' left-hand IK curve
    bool LeftHandClipCurve = true;       // false: LeftHandWeight alone (the caller has its own curve)
    // The right hand onto a target on a bone (a gun's grip on the carried gun bone), solved before the left.
    bool RightHandIK = false;
    int RightHandTargetBone = -1;
    glm::mat4 RightHandTargetOffset{1.0f};
    float RightHandWeight = 1.0f;
    // Aim correction, before the hands: what the aim offset's poses leave between a held gun's bore and the aim point,
    // closed by turning the spine (capped). The muzzle rides AimBone (a carried bone) at AimMuzzleOffset, bore down its
    // -z. AimHold re-applies last frame's turn instead of solving (a recoil's kick isn't aimed away).
    bool AimCorrect = false;
    int AimBone = -1;
    glm::mat4 AimMuzzleOffset{1.0f};
    glm::vec3 AimTarget{0.0f};           // model space
    float AimWeight = 1.0f;
    float AimMaxDegrees = 25.0f;
    bool AimHold = false;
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
    // The aim correction's turn this frame (degrees; 0 when off).
    float AimCorrectionDegrees() const { return m_AimDegrees; }

    AnimGraphInstance Graph;
    IK::FootGrounding Feet;
    IK::LimbChain LeftArm, RightArm;

private:
    void AimCorrect(const AnimFrameInput& in);

    const Skeleton* m_Skel = nullptr;
    const HelperBoneSolver* m_Helpers = nullptr;
    bool m_HaveFeet = false;
    std::vector<int> m_Spine;            // spine_01.. upward: the aim correction's chain
    glm::quat m_AimTurn{1.0f, 0.0f, 0.0f, 0.0f};
    glm::quat m_AimFull{1.0f, 0.0f, 0.0f, 0.0f}; // the turn at full weight, as last solved (a hold re-weights it)
    float m_AimDegrees = 0.0f;
    float m_FootWeight = -1.0f; // foot IK eased in and out (off the ground and back), never switched; < 0: not yet
    Pose m_Pose;
    Pose m_GraphPose;
    std::vector<glm::mat4> m_Globals;
};

} // namespace Anim
