#pragma once
// One animated character's whole per-frame pipeline, the same for the player and NPCs:
//
//   AnimParams -> AnimGraphInstance (layers, blends, inertialization, events)
//              -> foot / pelvis grounding (contact-window foot locks, stride warp) at fixed 60 Hz sub-steps
//              -> the graph's carried bones re-placed (a gun bone follows the hand the pelvis moved)
//              -> the gun raised while aimed (a carried bone moved in its own frame), then the aim correction (the
//                 spine turns a held gun's bore the rest of the way onto the aim point)
//              -> cheek weld (aiming: the upper chest, neck and head bring the eye down onto the gun's sights)
//              -> right-hand IK (a held gun's grip), left-hand IK (target x the clips' IK weight curve)
//              -> taken arms (one body in first person: the arms posed onto another rig's, the hands IK'd onto its hands)
//              -> helper bones (twist, correctives)
//              -> the pose, ready for Model::SetLocalPose, and its forward kinematics (OutputGlobals), run once here
//
// Shared data (skeleton, graph, clips, helper rules) is borrowed and must outlive the character. Nothing allocates per
// frame once Init has run.
#include "AnimGraph.h"
#include "AnimIK.h"
#include "HelperBones.h"

namespace Anim {

// One body in first person: the character's arms take another rig's arm pose (the first-person view's arms, the same
// skeleton). Each listed bone's model-space rotation is set (parents first: the upper arm, its twist bones, the forearm,
// the hand, the fingers), then the hand is IK'd onto HandPos from the character's own shoulder and the elbow turned to
// point where the other rig's does: the hands land exactly where the other rig's do (its gun stays in them), the grip and
// fingers are its, and the arm hangs from this body's own shoulder. The other rig is a view model, posed for the camera,
// and its shoulders are not where a body's are: a hand out of reach is reached for as a person would, the clavicle
// pushing the shoulder forward (up to MaxClavicleDegrees) and then the chest leaning in (up to MaxLeanDegrees).
struct TakenArm {
    bool Valid = false;
    int Clavicle = -1;              // the upper arm's parent, when it is the clavicle (-1: no reach from the shoulder)
    int Upper = -1, Lower = -1, Hand = -1;
    std::vector<int> Nodes;         // parents first
    std::vector<glm::quat> Rot;     // each one's wanted model-space rotation
    // Each one's wanted model-space position (may be empty: rotations only). Below the hand (fingers, thumb,
    // metacarpals) each bone takes its offset from its parent as the other rig has it: a clip that moves a joint (a
    // thumb's base slid along the palm to close a grip) moves this body's too.
    std::vector<glm::vec3> Pos;
    glm::vec3 HandPos{0.0f};        // the other rig's hand (model space)
    glm::vec3 ElbowPos{0.0f};       // the other rig's elbow (model space): the bend's direction, from its shoulder
    glm::vec3 ShoulderPos{0.0f};    // the other rig's shoulder (its upper arm's joint, model space)
};
struct TakenArms {
    TakenArm Side[2];               // [0] left, [1] right
    float Weight = 1.0f;
    float MaxClavicleDegrees = 25.0f;
    float MaxLeanDegrees = 15.0f;
    float FollowShoulderDegrees = 0.0f; // the chest turned toward the other rig's shoulders first, up to this (0: off)
    float ReachFraction = 0.97f;    // of the arm's length: reached for past this (an arm short of straight)
    // Last, a hand still out of reach (the clavicle and the lean capped, the shoulders held): the shoulder's joint itself
    // moved toward it, at most this far (m; 0: off). Off screen in first person; it keeps a long gun's fore hand on it.
    float ReachShiftMax = 0.0f;
    // The shoulders held against the other rig (0..1), after the chest's follow and reach. A view model's shoulders are
    // not a body's, so the gap from each of the body's shoulders to the rig's (in the rig's frame) is the stance's own;
    // it is learned standing still (ShoulderRefSettle, over ShoulderRefSettleTime s), one per stance (crouched or not, at
    // the hip and in the sights, blended by ShoulderRefAim), and kept while moving. Each frame the chest turns back toward
    // that gap (the midpoint's direction and the twist across the shoulders, at most ShoulderHoldMaxDegrees), then each
    // upper arm's joint is moved the rest of the way (at most ShoulderHoldMax, m; the stretch taken up at the shoulder).
    // With the rig on the camera, the arms keep the one shape against it they have standing: the forearms hold still with
    // the hands and the gun however the walk, a strafe or a turn moves the chest.
    float ShoulderHold = 0.0f;
    float ShoulderHoldMax = 0.16f;
    float ShoulderHoldMaxDegrees = 40.0f;
    float ShoulderHoldClavicleDegrees = 20.0f;
    glm::quat RigInModel{1.0f, 0.0f, 0.0f, 0.0f}; // the other rig's rotation in the model frame
    bool ShoulderRefSettle = false;
    float ShoulderRefSettleTime = 0.15f;
    float ShoulderRefAim = 0.0f;
    bool ShoulderRefCrouched = false;
    std::uintptr_t ShoulderRefOwner = 0;          // a change (another rig) starts the stances over
    // Easing in or out (Weight under 1) with a gun in both hands: the left hand put back on it, at LeftInRight in the
    // right hand's frame as it ends up (the arms ease along their own arcs, the gun rides the right hand; apart, the fore
    // hand left the handguard by up to 25 cm).
    bool KeepGrip = false;
    glm::mat4 LeftInRight{1.0f};
};

struct AnimFrameInput {
    float Dt = 1.0f / 60.0f;
    AnimParams Params;
    glm::mat4 ModelToWorld{1.0f};        // places the character (model y = 0 is the capsule's base)
    const IK::GroundQuery* Ground = nullptr; // null: no foot grounding
    glm::vec3 VelocityWorld{0.0f};       // for the stride warp
    bool FootIK = true;
    float HeelPlant = 0.0f;              // 0..1, the foot IK's heel plant (IK::FootGroundingInput::HeelPlant)
    float SoleContact = 0.0f;            // 0..1, the foot IK's soles on the ground in a step (IK::FootGroundingInput::SoleContact)
    bool LeftHandIK = false;
    glm::mat4 LeftHandTarget{1.0f};      // model space (e.g. the weapon's grip socket in the character's frame)
    // Or a target on a bone as posed this frame (after grounding and carries): that bone's model matrix x the offset.
    int LeftHandTargetBone = -1;
    glm::mat4 LeftHandTargetOffset{1.0f};
    float LeftHandWeight = 1.0f;         // x the clips' left-hand IK curve
    // A left-hand target past the arm's reach is reached for: the clavicle turns the shoulder toward it (up to this many
    // degrees; 0: no reach), as a shooter's support shoulder comes forward to a long gun's fore-end.
    float LeftHandReachDegrees = 0.0f;
    bool LeftHandClipCurve = true;       // false: LeftHandWeight alone (the caller has its own curve)
    // Fingers onto a grip, after the hands' IK: each node's rotation in its hand's frame, by Weight. [0] left, [1] right.
    struct Fingers {
        int Hand = -1;
        const std::vector<int>* Nodes = nullptr;
        const std::vector<glm::quat>* InHand = nullptr;
        float Weight = 0.0f;
    };
    Fingers HandFingers[2];
    // The right hand onto a target on a bone (a gun's grip on the carried gun bone), solved before the left.
    bool RightHandIK = false;
    int RightHandTargetBone = -1;
    glm::mat4 RightHandTargetOffset{1.0f};
    float RightHandWeight = 1.0f;
    // ... or part of the way to a second place (RightHandTargetMix of the way: a gun carried to or from its holster by
    // hand). Then the target is the two places' gun roots (bone * root) blended, times the grip (the hand on the gun as
    // the gun itself is placed, so hand and gun stay together).
    int RightHandTargetBone2 = -1;
    glm::mat4 RightHandRoot1{1.0f}, RightHandRoot2{1.0f}, RightHandGrip{1.0f};
    float RightHandTargetMix = 0.0f;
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
    // A carried bone moved in its own frame by RaiseOnBone x RaiseWeight (a gun raised to the shoulder while aimed),
    // before the aim correction (which aims it raised) and again after its carries re-place it.
    int RaiseBone = -1;
    glm::vec3 RaiseOnBone{0.0f};
    float RaiseWeight = 0.0f;
    // A carried bone taken onto another (a gun bone onto the hand a clip carries that gun in): its model matrix moved
    // toward FollowTarget's x FollowOffset by FollowWeight x the graph layer FollowLayer's weight (-1: no layer), before
    // the raise. A clip authored for the gun on its hand plays over clips that carry it on the gun bone.
    int FollowBone = -1, FollowTarget = -1, FollowLayer = -1;
    glm::mat4 FollowOffset{1.0f};
    float FollowWeight = 0.0f;
    // The cheek on the stock (aiming a long gun): after the gun is placed and before the hands' IK, the upper chest and
    // neck bend (spine_05, neck_01, neck_02 sharing it; at most CheekNeckMaxDegrees in all) so the eye (CheekEyeInHead, in
    // the head bone's frame) comes onto the sights' line, and the head turns (at most CheekFaceMaxDegrees) so the face is
    // within CheekFaceSlackDegrees of looking down them. The sights' frame rides CheekBone (a carried bone) at
    // CheekSightOffset, -Z down the sights. Solved whole, then blended in by CheekWeight; the hands then reach the gun.
    bool CheekWeld = false;
    int CheekBone = -1;
    glm::mat4 CheekSightOffset{1.0f};
    glm::vec3 CheekEyeInHead{0.0f};
    float CheekWeight = 1.0f;
    // The sights levelled (aimed): after the raise, the gun bone (CheekBone) rolled about the sights' line (CheekSightOffset)
    // by LevelWeight of what puts their up under the model's up. The clips cant a gun as they hold it.
    float LevelWeight = 0.0f;
    // Measured only (ButtGap): the butt (ButtOnBone, a point on CheekBone) from the right upper arm's joint, aimed.
    glm::vec3 ButtOnBone{0.0f};
    bool ButtMeasure = false;
    float CheekNeckMaxDegrees = 20.0f;   // a tilt onto the stock: the gun comes up to the face (aimRaise), not the head down to it
    float CheekFaceMaxDegrees = 30.0f;
    float CheekFaceSlackDegrees = 10.0f;
    bool Helpers = true;
    const TakenArms* Arms = nullptr;     // one body in first person (null: the clips' arms)
    // The head looks along HeadLookDir (model space): the neck and head turn the rest of the way from where the pose
    // has the face (first person: the eyes, and the camera at them, look where the view does).
    bool HeadLook = false;
    glm::vec3 HeadLookDir{0.0f, 0.0f, 1.0f};
    float HeadLookMaxDegrees = 85.0f;
    // The upper body straightened (first person): the spine turns so the line from its base to the head leans forward
    // at most UprightMaxLeanDegrees (in the model's up / forward plane, +z forward), less UprightReachLeanDegrees (what
    // the arms' reach will lean it after: ReachLeanDegrees, the caller's smoothed last), by UprightWeight. After the
    // graph (the legs keep their stance) and before the head look and the arms. Weight 0: off.
    float UprightMaxLeanDegrees = 10.0f;
    float UprightReachLeanDegrees = 0.0f;
    float UprightWeight = 0.0f;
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
    // Forward kinematics of Output(), run once at the end of Update (after the helper bones): every model-space matrix a
    // consumer wants of the final pose. Model::SetLocalPose takes it for the skinning palette; the foot meters and bone
    // queries read it instead of running FK on the pose again.
    const std::vector<glm::mat4>& OutputGlobals() const { return m_OutGlobals; }
    // ... and of GraphPose() (the same FK Update ran before the IK), kept for the meters that compare against the animation.
    const std::vector<glm::mat4>& GraphGlobals() const { return m_GraphGlobals; }
    // The aim correction's turn this frame (degrees; 0 when off).
    float AimCorrectionDegrees() const { return m_AimDegrees; }
    // The cheek weld this frame: the eye's distance (m) from the sights' line before it and after it; -1 when off.
    float CheekGapBefore() const { return m_CheekGap[0]; }
    float CheekGapAfter() const { return m_CheekGap[1]; }
    // ...and before it, as a vector (model space): from the sights' line to the eye.
    const glm::vec3& CheekGapVector() const { return m_CheekVec; }
    // ...and the head's roll about the sights' line after it (degrees, + top toward the character's right).
    float CheekHeadRoll() const { return m_CheekRoll; }
    // The butt from the right upper arm's joint (model space, m) after the cheek weld; 0 when not measured.
    const glm::vec3& ButtGap() const { return m_ButtGap; }
    // Taken arms this frame: how far (m) each hand and elbow ended from the other rig's ([0] left, [1] right); -1 when off.
    float TakenHandError(int side) const { return m_TakenHandError[side & 1]; }
    float TakenReachShift(int side) const { return m_TakenReachShift[side & 1]; } // m, the shoulder moved for the hand
    float TakenElbowError(int side) const { return m_TakenElbowError[side & 1]; }
    // How far the shoulder hold moved each upper arm's joint this frame (m; -1: not taken).
    float ShoulderShift(int side) const { return m_ShoulderShift[side & 1]; }
    // The gap the hold closes (the other rig's shoulder less the body's, model space, before the hold).
    const glm::vec3& ShoulderMiss(int side) const { return m_ShoulderMiss[side & 1]; }
    // The head as it stood before the arms were taken (a lean to reach them moves it): the eyes for a camera the taken
    // arms' rig hangs from, which must not follow the lean made to reach that rig.
    const glm::mat4& HeadBeforeArms() const { return m_HeadBeforeArms; }
    // The taken arms' shoulders (their upper arms' joints, model space; the midpoint of those taken) before the arms were
    // taken: where the body's chest carries them, before any reach.
    const glm::vec3& ShouldersBeforeArms() const { return m_ShouldersBeforeArms; }
    // How far the arms' reach leaned the upper body this frame (degrees forward, the spine's base to the head; 0 without).
    float ReachLeanDegrees() const { return m_ReachLean; }

    AnimGraphInstance Graph;
    IK::FootGrounding Feet;
    IK::LimbChain LeftArm, RightArm;

private:
    void AimCorrect(const AnimFrameInput& in);
    void RaiseGun(const AnimFrameInput& in);
    void FollowGun(const AnimFrameInput& in);
    void LevelGun(const AnimFrameInput& in);
    void CheekWeld(const AnimFrameInput& in);
    void TakeArms(const TakenArms& arms);
    void HeadLook(const AnimFrameInput& in);
    void Straighten(const AnimFrameInput& in);
    void SetFingers(const AnimFrameInput::Fingers& fingers);
    void ReachShoulder(const IK::LimbChain& arm, const glm::vec3& target, float weight, float maxDegrees);
    void ReachFor(const TakenArms& arms);
    void HoldShoulders(const TakenArms& arms);

    const Skeleton* m_Skel = nullptr;
    const HelperBoneSolver* m_Helpers = nullptr;
    bool m_HaveFeet = false;
    std::vector<int> m_Spine;            // spine_01.. upward: the aim correction's chain
    std::vector<int> m_Neck;             // neck_01.. head: the head look's chain
    std::vector<int> m_NeckOnly, m_HeadOnly; // the cheek weld's bend (spine_05 and the neck below the head), the head
    std::vector<glm::quat> m_NeckSaved;  // those bones' local rotations before the cheek weld (blended back by weight)
    float m_CheekGap[2] = {-1.0f, -1.0f};
    glm::vec3 m_CheekVec{0.0f};
    float m_CheekRoll = 0.0f;
    glm::vec3 m_ButtGap{0.0f};
    glm::quat m_HeadBindRot{1.0f, 0.0f, 0.0f, 0.0f}; // the head's model-space rotation at bind (its face along +Z)
    glm::mat4 m_HeadBeforeArms{1.0f};
    glm::vec3 m_ShouldersBeforeArms{0.0f};
    float m_ReachLean = 0.0f;
    float SpineLean() const; // the spine's base to the head against up (radians, forward +; model frame)
    glm::quat m_AimTurn{1.0f, 0.0f, 0.0f, 0.0f};
    glm::quat m_AimFull{1.0f, 0.0f, 0.0f, 0.0f}; // the turn at full weight, as last solved (a hold re-weights it)
    float m_AimDegrees = 0.0f;
    float m_TakenHandError[2] = {-1.0f, -1.0f}, m_TakenElbowError[2] = {-1.0f, -1.0f};
    float m_TakenReachShift[2] = {0.0f, 0.0f};
    float m_ShoulderShift[2] = {-1.0f, -1.0f};
    glm::vec3 m_ShoulderMiss[2] = {glm::vec3(0.0f), glm::vec3(0.0f)};
    glm::vec3 m_ShoulderRef[2][2][2] = {};       // [crouched][in the sights][side]: the stance's gap, in the rig's frame
    bool m_ShoulderRefValid[2][2] = {};
    std::uintptr_t m_ShoulderRefOwner = 0;
    float m_Dt = 1.0f / 60.0f;
    float m_FootWeight = -1.0f; // foot IK eased in and out (off the ground and back), never switched; < 0: not yet
    Pose m_Pose;
    Pose m_GraphPose;
    std::vector<glm::mat4> m_Globals;      // the IK's working matrices (kept in step as the solvers move bones)
    std::vector<glm::mat4> m_GraphGlobals; // FK of m_GraphPose
    std::vector<glm::mat4> m_OutGlobals;   // FK of m_Pose as Update ends
};

// One character's update for a frame: the character and the input to give it.
struct CharacterUpdate {
    AnimCharacter* Character = nullptr;
    const AnimFrameInput* Input = nullptr;
};
// Calls Update on every character. A character's update reads its own state, its input and the shared (immutable)
// skeleton, graph and clips, so those that touch nothing else run as parallel jobs (Core/Jobs, the calling thread
// among the workers); a character grounded on a query that isn't ThreadSafe (a physics ray) runs on the calling thread
// afterwards, in the order given. Every character ends exactly as a serial loop of Update would leave it. Returns once
// all are done. A graph's OnEvent callback runs on whichever thread updates its character: it must touch only that
// character's own state (or be absent). Nothing allocates per call.
void UpdateCharacters(const CharacterUpdate* items, size_t count);

} // namespace Anim
