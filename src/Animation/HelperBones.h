#pragma once
// The helper-bone solver: MetaHuman bodies carry helper bones (twist bones, *_correctiveRoot, *_bck / *_fwd / *_in /
// *_out, ...) that Unreal drives with pose drivers. Clips don't animate them (the bake keeps the core skeleton only), so
// left alone they sit at bind and the skin around elbows, shoulders and knees collapses. This drives them from data,
// after IK, on the final pose:
//
//   twist      a bone takes a fraction of a limb segment's roll about the segment's axis: "carry" (the forearm's twist
//              bones follow the hand's roll) or "undo" (the upper arm's twist bones cancel the upper arm's own roll
//              toward the shoulder).
//   corrective a bone is driven by a driver bone's angle off its bind: "follow" takes a fraction of the driver's
//              rotation (the half-angle joint that keeps an elbow's inside from pinching), and a piecewise-linear curve
//              of the driver's angle scales an extra rotation and translation (push a helper out as the joint bends).
//
// Every bone a rule names is reset to its bind transform first, then the rules apply in skeleton order (parents first).
//
// JSON (see project/assets/Characters/Quantum/Rig/Quantum_Body.helpers.json):
// {
//   "twist": [
//     { "bone": "lowerarm_twist_01_l", "segment": "lowerarm_l", "end": "hand_l", "mode": "carry", "fraction": 0.33 },
//     { "bone": "upperarm_twist_01_l", "segment": "upperarm_l", "end": "lowerarm_l", "mode": "undo" }  // fraction omitted:
//   ],                                                     // from the bone's place along the segment
//   "correctives": [
//     { "bone": "lowerarm_correctiveRoot_l", "driver": "lowerarm_l", "follow": 0.5,
//       "measure": { "type": "twist", "axis": [0, 0, 1] },  // the driver's angle: about an axis of its own (a hinge's
//                                                         // flex), or "angle" (the whole turn, unsigned)
//       "curve": [[0, 0], [120, 1]],                       // driver degrees -> 0..1 (clamped at the ends)
//       "rotate": { "axis": [0, 0, 1], "degrees": 10 },    // the bone's own axis, degrees at curve 1
//       "translate": [0, 0.01, 0],                         // metres at curve 1, in the bone's parent space
//       "push": 0.005 }                                    // metres at curve 1 along the bone's own bind offset
//                                                         // (outward from its parent: mirrors itself left / right)
//   ]
// }
#include "AnimPose.h"

#include <string>
#include <vector>

namespace Anim {

struct HelperTwistRule {
    std::string Bone, Segment, End;
    bool Carry = true;
    float Fraction = -1.0f; // < 0: from the bone's place along the segment
    int BoneIndex = -1, SegmentIndex = -1, EndIndex = -1;
};

struct HelperCorrectiveRule {
    std::string Bone, Driver;
    float Follow = 0.0f;                  // 0..1 of the driver's rotation off bind
    bool MeasureTwist = true;             // about MeasureAxis (else the unsigned whole angle)
    glm::vec3 MeasureAxis{0.0f, 0.0f, 1.0f};
    std::vector<glm::vec2> Curve;         // (driver degrees, weight), ascending degrees
    glm::vec3 RotateAxis{0.0f, 0.0f, 1.0f};
    float RotateDegrees = 0.0f;
    glm::vec3 Translate{0.0f};
    float Push = 0.0f;                    // metres along the bind offset (folded into Translate by Bind)
    int BoneIndex = -1, DriverIndex = -1;
    bool ParentIsDriver = false;          // else (for Follow) the bone is the driver's sibling (shares its parent)
};

class HelperBoneSolver {
public:
    std::vector<HelperTwistRule> Twist;
    std::vector<HelperCorrectiveRule> Correctives;

    // Parses rules (replacing any). False with a message on bad JSON.
    bool FromJson(const std::string& text, std::string* error = nullptr);
    bool LoadFile(const std::string& path, std::string* error = nullptr);
    // Resolves names on `skel`. Rules naming a bone the skeleton lacks, a twist bone that isn't its segment's child, or
    // a corrective that follows a driver it is neither the child nor the sibling of, are dropped (listed in
    // `problems`). Returns the number of rules kept.
    int Bind(const Skeleton& skel, std::vector<std::string>* problems = nullptr);
    // Drives the helpers on `pose` (the skeleton Bind was given).
    void Apply(const Skeleton& skel, Pose& pose) const;
    // The bones some rule drives (after Bind), ascending.
    const std::vector<int>& Covered() const { return m_Covered; }
    // Piecewise-linear lookup, clamped at the ends (empty = 1).
    static float CurveAt(const std::vector<glm::vec2>& curve, float x);

private:
    std::vector<int> m_Covered;
    // Apply order: (is corrective, rule index) sorted by bone index.
    std::vector<std::pair<int, int>> m_Order;
};

} // namespace Anim
