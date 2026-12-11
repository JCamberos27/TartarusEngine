#pragma once

#include "Animation.h"

#include <string>
#include <utility>
#include <vector>

// Pose retargeting between humanoid skeletons that differ in proportions, rest poses, bone axes, naming and spine
// counts: a UE4 mannequin, a MotusMan (HumanIK) rig or a UE5 mannequin pack onto Quantum's UE5 Manny core skeleton.
// The bake tool (Tools/AnimBake) drives it frame by frame:
//
//   - Each matched bone takes the source's world-space turn from its rest, applied to the target's rest after the
//     target bone is swung to point where the source's rest bone points (so A-pose vs T-pose and differing bone axes
//     don't matter).
//   - Target bones with no source counterpart between matched ones (spine_02 / spine_04 under a three-bone source
//     spine, neck_02, the metacarpals) take a share of the turn of the matched bones either side of them.
//   - Only the top matched bones (root, pelvis) carry the source's translation, scaled by the ratio of leg lengths;
//     every other bone keeps the target's bone lengths.
//   - The two files' world frames (up axis, facing, unit scale) are aligned from the rest skeletons: up = pelvis to
//     head, right = thigh_l to thigh_r.

// Model-space transforms of a node list at its authored (BindLocal) pose.
std::vector<glm::mat4> AnimRestGlobals(const std::vector<AnimNode>& nodes);

// Per target node, the source node it takes its motion from (-1 none), from (target name, source name) pairs. A name
// missing on either side is skipped (and listed in `missing` as "target <- source" when given).
std::vector<int> RetargetMatchByMap(const std::vector<AnimNode>& source, const std::vector<AnimNode>& target,
                                    const std::vector<std::pair<std::string, std::string>>& targetFromSource,
                                    std::vector<std::string>* missing = nullptr);

class AnimRetargeter {
public:
    // `source` / `target` at their rest poses (BindLocal); `match` per target node (RetargetMatchByMap). The target
    // must have pelvis, head, thigh_l / thigh_r, calf_l and foot_l matched. False (with `error`) otherwise.
    // `restRelative`: target bones that carry the source's turn from ITS rest onto the target's own rest (they keep
    // their matched ancestor's alignment instead of being swung to point where the source's rest bone points): bones
    // whose rest direction is a skeleton design choice rather than a pose (a clavicle's sternal end placed further
    // forward on one rig than another), so the source's rest shape isn't imposed on the target.
    bool Init(const std::vector<AnimNode>& source, const std::vector<AnimNode>& target, const std::vector<int>& match,
              std::string& error, const std::vector<std::string>& restRelative = {});

    // One frame: the source's model-space node transforms -> the target's (every target node; the ones the clip
    // doesn't drive follow their parents at their bind locals).
    void Apply(const std::vector<glm::mat4>& sourceGlobals, std::vector<glm::mat4>& targetGlobals) const;

    // A target node that has no source bone of its own but rides on one: its turn is the source frame's turn from
    // `sourceRest` (the same world-delta rule as a matched bone, aligned like target node `anchor`), and its position
    // the anchor's retargeted position plus the source frame's offset from the anchor's source bone, in meters
    // (not scaled: a held prop keeps its size). Used for ik_hand_gun (Epic's own bone, or Rifle Pro's prop frame).
    glm::mat4 AttachedFrame(int anchor, const glm::mat4& sourceFrame, const glm::mat4& sourceFrameRest,
                            const glm::mat4& targetRestOfAttached, const std::vector<glm::mat4>& sourceGlobals,
                            const std::vector<glm::mat4>& targetGlobals) const;

    // Source world direction -> target world direction (the two rest body frames).
    const glm::mat3& SourceToTarget() const { return m_Fm; }
    float LegRatio() const { return m_K; } // target leg length / source leg length
    float SourceLegLength() const { return m_SrcLeg; }
    float TargetLegLength() const { return m_TgtLeg; }
    // Whether the clip drives target node i (a matched bone or one filled in between matched ones).
    bool Drives(int i) const { return i >= 0 && i < (int)m_Driven.size() && m_Driven[(size_t)i]; }
    // Whether target node i carries translation (root, pelvis or any matched bone with no matched ancestor).
    bool Moves(int i) const { return i >= 0 && i < (int)m_Moves.size() && m_Moves[(size_t)i]; }
    int MatchedCount() const { return m_Matched; }
    const std::vector<int>& Match() const { return m_Match; }

private:
    std::vector<AnimNode> m_Target;
    std::vector<int> m_Match;
    std::vector<glm::mat4> m_SrcRest, m_TgtRest;
    glm::mat3 m_Fm{1.0f};
    glm::quat m_F{1.0f, 0.0f, 0.0f, 0.0f};
    float m_K = 1.0f, m_SrcLeg = 0.0f, m_TgtLeg = 0.0f;
    int m_Matched = 0;
    std::vector<int> m_MatchedAncestor, m_Lower;
    std::vector<float> m_Frac;
    std::vector<glm::quat> m_Off, m_Align, m_TgtRot;
    std::vector<glm::vec3> m_TgtScale;
    std::vector<bool> m_Driven, m_Moves;
};
