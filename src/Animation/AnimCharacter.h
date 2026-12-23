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

// A held gun kept out of the torso (AnimFrameInput::Guard*): the torso's own surface points, skinned as the GPU skins
// them, against the gun's solid (its cross-sections across the bore, riding the gun bone); a point inside moves the gun
// out, by the least along the push's line that clears every point. Both are measured once, from the meshes at bind.
struct TorsoPoints {
    // A point of the torso's mesh: in each of its (up to six) joints' frames, so posed it is sum W x globals[Bone] x Local.
    // (Six: the chest's skin carries the arm's helpers, the pec and the upper arm's front, at a tenth to a fifth each.)
    static constexpr int kInfluences = 6;
    struct Point {
        glm::vec3 Local[kInfluences]{};
        int Bone[kInfluences] = {-1, -1, -1, -1, -1, -1};
        float W[kInfluences] = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
    };
    // Points near each other on one strongest joint: a sphere on that joint (Centre in its frame), wide enough for the
    // blend's give, tested first so only the points near the gun are skinned.
    struct Cluster {
        int Bone = -1;
        glm::vec3 Centre{0.0f};
        float Radius = 0.0f;
        std::uint32_t First = 0, Count = 0;
    };
    std::vector<Point> Points; // grouped by cluster
    std::vector<Cluster> Clusters;
    int ChestBone = -1;                          // the push's line comes from this bone's frame:
    glm::vec3 ForwardInChest{0.0f, 0.0f, 1.0f};  // the model's +Z (forward) at bind, in its frame
    glm::vec3 OutInChest{-1.0f, 0.0f, 0.0f};     // and the side the gun is held on (the model's -X, its right), likewise
    // Groups Points into Clusters (cells of `cell` m on each point's strongest joint, the joints' globals at bind given),
    // each sphere grown by `slack` m (how far the skin's blend takes a point off its strongest joint's rigid path).
    void BuildClusters(const std::vector<glm::mat4>& bindGlobals, float cell = 0.06f, float slack = 0.05f);
};
// A gun's solid on its bone: in the gun's axes (Axes, unit columns, column 2 along the bore), a grid of cells `Cell` m
// square across y (up) and z (the bore), each holding the gun's extent along x there (Span: lo, hi; lo > hi where the
// gun is not). Inside: x within its cell's span. A long gun's cross-sections are one piece side to side (stock, receiver,
// barrel, tube, fore-end), so this is the gun itself, not a hull round it.
struct GunShape {
    glm::mat3 Axes{1.0f};
    glm::vec3 Lo{0.0f}, Hi{0.0f}; // the box round it (Axes' coordinates)
    float Cell = 0.003f;
    int NY = 0, NZ = 0;
    std::vector<glm::vec2> Span; // NY x NZ, y fastest
    bool Empty() const { return Span.empty(); }
    // From points on the gun's surface in the bone's frame (its triangles sampled closer than `cell`), the gun's axes
    // there.
    static GunShape FromPoints(const std::vector<glm::vec3>& points, const glm::mat3& axes, float cell = 0.003f);
    // From the gun's triangles (corners in the bone's frame, three indices a triangle), sampled two thirds of a cell apart.
    static GunShape FromTriangles(const std::vector<glm::vec3>& corners, const std::vector<std::uint32_t>& tris, const glm::mat3& axes,
                                  float cell = 0.003f);
    // Whether a point (bone frame) is in the gun grown by `margin` m (each way; the margin under a cell).
    bool Inside(const glm::vec3& p, float margin) const;
    // Whether a point (bone frame) is in the gun by at least `depth` m every way (across, and up and along the bore its
    // cells that far off it too): a point on the skin, or a cell off it, is not (a gun resting on a body is not in it).
    bool InsideBy(const glm::vec3& p, float depth) const;
    // How far from its box a point (bone frame) is (0 inside it).
    float BoxDistance(const glm::vec3& p) const;
    // How far a point (bone frame) must go along `dir` (unit, bone frame) to be out (0: not inside); `most` if it is not
    // out by then.
    float ExitAlong(const glm::vec3& p, const glm::vec3& dir, float margin, float most = 0.25f) const;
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
    // The fore-end grip the stock's reach (blade, swing) is measured to, on LeftHandTargetBone (StockReachGripSet; else
    // LeftHandTargetOffset): the grip at rest, so a pump sliding the hand back and forth doesn't blade the torso with it.
    bool StockReachGripSet = false;
    glm::mat4 StockReachGrip{1.0f};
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
    // The stock's corrections (StockToShoulder: the pocket, the upright, the lean, the blade, the swing) not solved but
    // held as last solved and faded by StockWeight against the weight then: an action's clip taking the gun (a draw, a
    // holster) re-solved them on a gun swinging away, the spine turning 10 degrees in a step.
    bool StockHold = false;
    // The right elbow's swing about shoulder->wrist taken as the pose gives it (0..1; SteadyElbow's limit off at 1): an
    // action's clip at full weight swings it as authored (the 870's draw and holster 20-27 degrees a step; followed, the
    // upper arm lagged up to 25 degrees, 9-18 mm into the gun). The limit stays for the layer's fades.
    float ElbowFollowPose = 0.0f;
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
    // The action is over and its layer fading out: the follow's part holds the gun where the action left it (model
    // space) rather than on the hand, which blends joint by joint through an arc (the gun dipped 4-7 cm on its way back
    // to the aim); the hand's IK then takes the hand to the gun.
    bool FollowFreeze = false;
    // The same follow from a layer under FollowLayer (the hold: a gun's own hip idle): FollowHoldWeight x its layer's
    // weight, where FollowLayer's layer doesn't cover it (an action that carries the gun on the gun bone wins).
    int FollowHoldLayer = -1;
    float FollowHoldWeight = 0.0f;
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
    // Measured (ButtGap): the butt (ButtOnBone, a point on CheekBone) from the shoulder pocket (or, with no pocket, the
    // right upper arm's joint).
    glm::vec3 ButtOnBone{0.0f};
    bool ButtMeasure = false;
    // The stock in the shoulder pocket: after the aim correction and before the cheek weld, the gun bone (CheekBone)
    // moved, its rotation kept, by StockWeight of what puts the butt (ButtOnBone) on the pocket (PocketInBone, a point on
    // PocketBone: the clavicle, so it rises as the arm comes up). The head then comes to the stock, not the stock to it.
    float StockWeight = 0.0f;
    int PocketBone = -1;
    glm::vec3 PocketInBone{0.0f};
    // The pocket rides the upper arm by PocketArmShare (the front of the deltoid bunches up as the arm comes up to the
    // gun): PocketInArm, the same point at bind in PocketArmBone's frame.
    int PocketArmBone = -1;
    glm::vec3 PocketInArm{0.0f};
    float PocketArmShare = 0.35f;
    // Aimed (StockLiftWeight): first the shoulder into the stock, the clavicle turned by up to StockLiftMaxDegrees toward
    // the butt (where the raise put the gun, under the eye), so the head need not come all the way down and over.
    float StockLiftWeight = 0.0f;
    float StockLiftMaxDegrees = 20.0f;
    float StockLeanDegrees = 8.0f;
    bool StockKeepAimLine = true;      // the gun keeps the aim correction's line through the torso turns below
    float StockUprightDegrees = 6.0f; // aimed: of the chest's forward lean taken out (the clips hunch over the gun)...
    float StockMinLeanDegrees = 12.0f; // ...never below this (a fighting stance leans into the gun)
    // The weight of that straightening, negative: as the lift's (StockLiftWeight). A hip shot (the aim stance, not
    // shouldered) straightens the chest without the shoulder lift.
    float StockUprightWeight = -1.0f;
    // At the hip (StockSwingWeight): then the gun swung about the pocket toward the support shoulder, the muzzle down
    // and across, until the left hand's grip (LeftHandTargetOffset on CheekBone) is within StockReach of the arm's
    // length: with the butt brought out of the chest to the pocket, the fore-end went past the arm's reach.
    float StockSwingWeight = 0.0f;
    float StockReach = 0.96f;
    float StockBlade = 0.6f;            // of the hip swing's yaw taken back by the torso turning (bladed), the gun with it
    float StockBladeMaxDegrees = 32.0f; // aimed: the most the torso blades to bring the fore-end into reach
    float StockAimReach = -1.0f;        // aimed, the support arm's reach for that blade (negative: StockReach)
    float StockSupportMaxDegrees = 0.0f; // aimed, then the support clavicle forward toward the grip by at most this (0: off)
    float CheekNeckMaxDegrees = 26.0f;   // a tilt onto the stock: the gun comes up to the face (aimRaise), not the head down to it
    float CheekFaceMaxDegrees = 30.0f;
    float CheekFaceSlackDegrees = 10.0f;
    float CheekHeadRollMaxDegrees = -1.0f; // after the weld, the head rolled back to this on the sights (negative: off)
    float CheekRollMaxDegrees = 15.0f;   // the head's roll on the sights kept to this before the weld (negative: off)
    float CheekGunMaxMetres = 0.035f;     // after the weld, the gun the rest of the way to the eye, at most this far
    // The gun out of the torso (GuardWeight > 0): after the stock is placed and again after the cheek weld (it bends the
    // upper chest), before the hands. GuardGun rides GuardBone; every GuardTorso point inside it (grown by GuardMargin)
    // is cleared. At the hip (whole to GuardAlongBore 0.5, then out to none at 1), first turned about the support hand's grip (LeftHandTargetOffset,
    // when the left hand goes to GuardBone), the butt out to the chest's front and right, by the least turn that clears
    // the torso, at most GuardTurnMaxDegrees: the butt sits at the shoulder pocket and the hip swing points the gun across
    // the body, so the stock lies along the pec, 6-11 cm of it inside; a turn lifts it off where a shift would carry the
    // fore-end out of the support hand's reach. Then whatever is left by moving the gun, its rotation kept: aimed along
    // the bore (the sights stay on the eye), at the hip out to the right, square to the bore; at most GuardMaxPush m.
    const TorsoPoints* GuardTorso = nullptr;
    const GunShape* GuardGun = nullptr;
    int GuardBone = -1;
    float GuardWeight = 0.0f;
    float GuardMargin = 0.003f;
    float GuardMaxPush = 0.08f;
    float GuardTurnMaxDegrees = 14.0f;
    float GuardAlongBore = 0.0f;
    glm::mat4 GuardBoreOffset{1.0f}; // the bore's frame on GuardBone (-Z down it)
    // The gun's hand's arm out of the gun (GuardArm set, the gun guarded): the stock, out of the torso, lies against the
    // inside of the forearm and the elbow. After the right hand reaches the gun, its elbow swings out about the line from
    // the shoulder to the wrist (the hand kept where and as it is) by the least turn that leaves no GuardArm point inside
    // the gun, at most GuardElbowMaxDegrees, let go of at most kGuardElbowReleaseDegrees a second.
    const TorsoPoints* GuardArm = nullptr;
    float GuardElbowMaxDegrees = 30.0f;
    bool Helpers = true;
    const TakenArms* Arms = nullptr;     // one body in first person (null: the clips' arms)
    // The head looks along HeadLookDir (model space): the neck and head turn the rest of the way from where the pose
    // has the face (first person: the eyes, and the camera at them, look where the view does).
    bool HeadLook = false;
    glm::vec3 HeadLookDir{0.0f, 0.0f, 1.0f};
    float HeadLookMaxDegrees = 85.0f;
    float HeadLookWeight = 1.0f;
    bool HeadLookAtPoint = false;        // look at HeadLookPoint (model space) from the head instead of along HeadLookDir
    glm::vec3 HeadLookPoint{0.0f};
    // The upper body straightened (first person): the spine turns so the line from its base to the head leans forward
    // at most UprightMaxLeanDegrees (in the model's up / forward plane, +z forward), less UprightReachLeanDegrees (what
    // the arms' reach will lean it after: ReachLeanDegrees, the caller's smoothed last), by UprightWeight. After the
    // graph (the legs keep their stance) and before the head look and the arms. Weight 0: off.
    float UprightMaxLeanDegrees = 10.0f;
    float UprightReachLeanDegrees = 0.0f;
    float UprightWeight = 0.0f;
    // Locomotion lean (model space, the ground's x / z): the body tilted over its feet toward Lean's way by its length
    // (radians), as a runner leans into a start, back against a stop and into a turn. The pelvis takes LeanPelvisShare
    // of it, turned about the ground under it (the legs IK'd back onto the feet as the clips put them), and the spine
    // the rest, bending the chest further over. Right after the graph: the foot grounding then plants the feet, the
    // carries and the hands' IK put the gun back in the hands. Zero: off. The caller works it out (and smooths it).
    glm::vec2 Lean{0.0f};
    float LeanPelvisShare = 0.65f;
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
    float CheekHeadRollBefore() const { return m_CheekRoll0; } // the head's roll on the sights before the weld (the clip's)
    float CheekNeckTurn() const { return m_CheekNeckTurn; }    // degrees the weld turned the neck
    // The butt from the right upper arm's joint (model space, m) after the cheek weld; 0 when not measured.
    const glm::vec3& ButtGap() const { return m_ButtGap; }
    // How far (m) the gun was moved out of the torso this frame (the two passes' sum, before the weight; 0: clear).
    float GuardPush() const { return m_GuardPush; }
    // The guard's last frame: each pass's push (m), the points it found inside, and the one that set the push (in the
    // gun's axes, m; its strongest joint).
    struct GuardInfo {
        float Pass[2] = {0.0f, 0.0f};
        float TurnDegrees = 0.0f;
        float ElbowDegrees = 0.0f;
        int Inside = 0;
        glm::vec3 Worst{0.0f};
        int WorstBone = -1;
    };
    const GuardInfo& GuardLast() const { return m_GuardInfo; }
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
    void ApplyLean(const AnimFrameInput& in);
    void AimCorrect(const AnimFrameInput& in);
    void RaiseGun(const AnimFrameInput& in);
    void FollowGun(const AnimFrameInput& in);
    void LevelGun(const AnimFrameInput& in);
    void CheekWeld(const AnimFrameInput& in);
    void StockToShoulder(const AnimFrameInput& in);
    glm::vec3 PocketAt(const AnimFrameInput& in) const; // the shoulder pocket now (model space)
    // The gun out of the torso; returns the push (m, before the weight) beyond `before` (an earlier pass's, this frame).
    float GuardGun(const AnimFrameInput& in, float before, float floor = 0.0f);
    float GuardTurn(const AnimFrameInput& in, const std::vector<glm::vec3>& points, float floor);
    float ElbowClear(const AnimFrameInput& in, float floor);
    void SteadyElbow(bool solved, float dt, float followPose); // the right elbow's swing about shoulder->wrist followed, not snapped (see .cpp)
    static constexpr float kElbowFreeDegPerSec = 180.0f, kElbowFollowSeconds = 0.05f;
    glm::vec3 m_ElbowSide{0.0f}; // the right elbow's side of the shoulder->wrist line last frame (model space, unit)
    bool m_ElbowLive = false;
    float m_GuardElbowSign = 0.0f; // the side the guard's held elbow swing took (+-1; 0 none yet), kept while it is held
    static constexpr float kGuardElbowReleaseDegrees = 60.0f; // a second
    static constexpr float kGuardElbowRiseDegrees = 180.0f;   // a second
    static constexpr float kElbowWristClear = 0.08f;          // m: the arm's points nearer the wrist are not the swing's
    float m_GuardHeldElbow = 0.0f;                            // (radians)
    static constexpr float kGuardPushRelease = 0.08f;        // m a second
    static constexpr float kGuardTurnReleaseDegrees = 40.0f; // a second
    float m_GuardHeld[2] = {0.0f, 0.0f};                     // last frame's push before the hands, and after them
    float m_GuardHeldTurn = 0.0f;                            // and turn (radians)
    glm::quat m_GuardTurnQ{1.0f, 0.0f, 0.0f, 0.0f};          // the turn this frame (model space), about m_GuardTurnPivot
    glm::vec3 m_GuardTurnPivot{0.0f};
    void HandsToGun(const AnimFrameInput& in, bool first);
    std::vector<glm::vec3> m_GuardPoints; // the torso's points near the gun (model space), this pass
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
    float m_CheekRoll = 0.0f, m_CheekRoll0 = 0.0f, m_CheekNeckTurn = 0.0f;
    glm::vec3 m_ButtGap{0.0f};
    float m_GuardPush = 0.0f;
    GuardInfo m_GuardInfo;
    bool m_GuardSecond = false;
    glm::quat m_HeadBindRot{1.0f, 0.0f, 0.0f, 0.0f}; // the head's model-space rotation at bind (its face along +Z)
    glm::mat4 m_HeadBeforeArms{1.0f};
    glm::vec3 m_ShouldersBeforeArms{0.0f};
    float m_ReachLean = 0.0f;
    float SpineLean() const; // the spine's base to the head against up (radians, forward +; model frame)
    glm::quat m_AimTurn{1.0f, 0.0f, 0.0f, 0.0f};
    glm::quat m_AimFull{1.0f, 0.0f, 0.0f, 0.0f}; // the turn at full weight, as last solved (a hold re-weights it)
    float m_AimRelease = 1.0f; // 0..1 through kAimReleaseSeconds after a hold: the held turn eased into the solved one
    // StockToShoulder as last solved (StockHold): each bone's local turn, the gun's move and turn, at weight m_StockHeldW.
    void StockToShoulderHeld(const AnimFrameInput& in);
    std::vector<std::pair<int, glm::quat>> m_StockTurns;
    glm::vec3 m_StockGunMove{0.0f};
    glm::quat m_StockGunTurn{1.0f, 0.0f, 0.0f, 0.0f};
    float m_StockHeldW = 0.0f;
    std::vector<glm::quat> m_StockBefore;
    static constexpr float kAimReleaseSeconds = 0.2f;
    float m_AimDegrees = 0.0f;
    float m_TakenHandError[2] = {-1.0f, -1.0f}, m_TakenElbowError[2] = {-1.0f, -1.0f};
    float m_TakenReachShift[2] = {0.0f, 0.0f};
    float m_ShoulderShift[2] = {-1.0f, -1.0f};
    glm::vec3 m_ShoulderMiss[2] = {glm::vec3(0.0f), glm::vec3(0.0f)};
    glm::vec3 m_ShoulderRef[2][2][2] = {};       // [crouched][in the sights][side]: the stance's gap, in the rig's frame
    bool m_ShoulderRefValid[2][2] = {};
    std::uintptr_t m_ShoulderRefOwner = 0;
    float m_Dt = 1.0f / 60.0f;
    glm::mat4 m_FollowLast{1.0f}; // the action follow's last live target (model space), held by FollowFreeze
    bool m_HaveFollowLast = false;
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
