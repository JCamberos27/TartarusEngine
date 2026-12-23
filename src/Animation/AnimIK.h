#pragma once
// Inverse kinematics on a Pose: the two-bone solver (restored from the old IK.cpp), twist spreading, left-hand IK to a
// target transform, and foot / pelvis grounding with stride warping and contact-window foot locks.
//
// Spaces: the solvers work in MODEL space (the skeleton's, Anim::LocalToModel) on a pose and its model matrices kept in
// step (`globals`); grounding takes the character's model->world matrix to talk to the ground query in world space.
// Parent scale is assumed uniform (true for imported rigs).
#include "AnimPose.h"

#include <string>
#include <vector>

namespace Anim {
namespace IK {

// Recomputes `from` and every bone below it after pose[from] changed.
void RefreshGlobals(const Pose& pose, const std::vector<int>& parents, std::vector<glm::mat4>& globals, int from);
// Recomputes the globals on the parent path down to `node`, starting below `from` when `from` is one of its ancestors
// (whose own global is current), else from the root.
void RefreshPath(const Pose& pose, const std::vector<int>& parents, std::vector<glm::mat4>& globals, int from, int node);
// Sets bone `i`'s local translation / rotation so its model-space global lands on (pos, rot); its local scale is kept.
// Refreshes the globals below it.
void SetGlobal(Pose& pose, const std::vector<int>& parents, std::vector<glm::mat4>& globals, int i, const glm::vec3& pos,
               const glm::quat& rot);
// The shortest rotation taking unit `from` onto unit `to` (exact down to parallel, unlike glm::rotation).
glm::quat RotationBetween(const glm::vec3& from, const glm::vec3& to);
// One bone turned in model space about its own position (TurnChain of one, without a chain to build).
void TurnBone(Pose& pose, const std::vector<int>& parents, std::vector<glm::mat4>& globals, int bone, const glm::quat& turn);
// Turns a chain (root first, e.g. the spine) by the model-space rotation `turn`, spread evenly over its bones (each
// about its own pivot); the globals below it are refreshed.
void TurnChain(Pose& pose, const std::vector<int>& parents, std::vector<glm::mat4>& globals, const std::vector<int>& chain,
               const glm::quat& turn);

// Two-bone IK (shoulder-elbow-hand, hip-knee-foot). Bends `upper` and `lower` so `end` reaches `targetPos`, keeping the
// bend plane the pose already has (the animated elbow is the pole). Out-of-reach targets are reached for along the
// straightened chain. With `targetRot`, the end bone's model-space rotation is set too (else it keeps its model-space
// rotation). `weight` blends from the input pose (0) to the solved one (1). `swivel` (radians) turns the solved limb about
// the root->target line. With `pole`, the side the middle joint bends toward (model space) takes over from the pose's
// own as the limb nears straight (bent under ~15 degrees), where the pose's bend plane is noise and flips the elbow.
// Returns false when the chain is degenerate (zero-length bones) or invalid.
bool SolveTwoBone(Pose& pose, const std::vector<int>& parents, std::vector<glm::mat4>& globals, int upper, int lower,
                  int end, const glm::vec3& targetPos, const glm::quat* targetRot, float weight, float swivel = 0.0f,
                  const glm::vec3* pole = nullptr);

// A goal never asked for more than `most` x `length` from `root` (a two-bone chain asked past its reach snaps straight
// and its knee flips): up to `knee` x length it is left alone, past that it is drawn in along the root->target line,
// easing (no corner) toward `most`.
glm::vec3 ClampReach(const glm::vec3& root, const glm::vec3& target, float length, float knee = 0.98f, float most = 0.995f);

// ---- twist bones ----
// A limb segment's roll beyond its bind pose is measured about the segment's own axis (toward its child `end`, along
// the bind offset) and spread over its twist bones (children of the segment), each by its share.
struct TwistBone {
    int Node = -1;
    float Share = 0.0f; // 0 at the segment's root, 1 at its end
};
// The angle (radians, (-pi, pi]) of `q`'s twist about unit `axis` (swing-twist decomposition).
float TwistAngle(const glm::quat& q, const glm::vec3& axis);
// The roll (radians) about `segment`'s axis of `end` relative to `segment`, beyond the bind pose's: the forearm's share
// of a hand's turn.
float EndRoll(const Pose& pose, const Pose& bind, int segment, int end);
// The roll (radians) of `segment` itself about its axis (toward `end`) relative to its parent, beyond the bind pose's:
// the upper arm's turn in the shoulder.
float SegmentRoll(const Pose& pose, const Pose& bind, int segment, int end);
// Each twist bone at its bind local, turned about the segment's axis by `roll` x its share (`carry`: a forearm's twist
// bones carry the hand's roll) or by `roll` x (1 - share) the other way (`!carry`: an upper arm's undo its own roll
// toward the shoulder).
void SpreadTwist(Pose& pose, const Pose& bind, int segment, int end, const std::vector<TwistBone>& twists, float roll, bool carry);
// The twist bones of `segment` (children whose names contain "twist", not "twistCor"), each with its share along the
// segment toward `end`, from the bind pose.
std::vector<TwistBone> FindTwistBones(const Pose& bind, const std::vector<int>& parents, const std::vector<std::string>& names,
                                      int segment, int end);

// ---- limbs ----
struct LimbChain {
    int Upper = -1, Lower = -1, End = -1;
    bool Valid() const { return Upper >= 0 && Lower >= 0 && End >= 0; }
    static LimbChain Find(const Skeleton& skel, const char* upper, const char* lower, const char* end);
};

// Left-hand (any limb) IK to a model-space target transform: the hand's position and rotation go to `target` by
// `weight` (0..1, the clip's IK curve times the caller's). The model matrices are refreshed.
bool SolveLimbToTarget(const Skeleton& skel, Pose& pose, std::vector<glm::mat4>& globals, const LimbChain& limb,
                       const glm::mat4& target, float weight);

// ---- ground ----
struct GroundHit {
    float Height = 0.0f;           // world y of the ground
    glm::vec3 Normal{0.0f, 1.0f, 0.0f};
};
// Where the ground is under a world (x, z), probed from `fromY` downward (and a little above it). Injected by the caller:
// a plane, the terrain grid, a physics raycast.
class GroundQuery {
public:
    virtual ~GroundQuery() = default;
    virtual bool Probe(float x, float z, float fromY, GroundHit& out) const = 0;
    // True when Probe may run on several threads at once: it reads fixed data only (a plane, a heightfield), never a
    // physics scene. A character grounded on one can be updated as a parallel job (UpdateCharacters).
    virtual bool ThreadSafe() const { return false; }
};
// An infinite plane through `Point` with normal `Normal` (world).
class PlaneGround : public GroundQuery {
public:
    glm::vec3 Point{0.0f}, Normal{0.0f, 1.0f, 0.0f};
    bool Probe(float x, float z, float fromY, GroundHit& out) const override;
    bool ThreadSafe() const override { return true; }
};

// ---- foot / pelvis grounding ----
struct LegChain {
    int Thigh = -1, Calf = -1, Foot = -1;
    int Ball = -1; // optional (ball_l / ball_r): with it a foot lock holds the ball once the heel is up
    bool Valid() const { return Thigh >= 0 && Calf >= 0 && Foot >= 0; }
};

struct FootGroundingSettings {
    float MaxPelvisDrop = 0.4f;    // m the pelvis may go down to let the lower foot reach its ground
    float MaxFootRaise = 0.45f;    // m a foot may be lifted above its animated height
    float PelvisHalflife = 0.05f;  // s, the pelvis offset's smoothing toward its goal
    float FootHalflife = 0.03f;    // s, each foot's ground height smoothing
    float AlignMaxDegrees = 35.0f; // the most a foot tilts to the ground's normal
    float AlignFadeHeight = 0.15f; // m a foot lifts over its rest height (the ankle's at bind) by which tilting has faded out
    float LockReleaseTime = 0.2f;  // s a released foot lock takes to catch up with the animation (eased in and out)
    float MaxLockDistance = 0.35f; // m a locked foot may fall behind the animated one before it lets go
    float LockReachSlack = 0.02f;  // m a locked foot may be held past the leg's reach before it lets go
    float ProbeUp = 0.6f;          // m above the animated foot the ground probe starts
    float SubStep = 1.0f / 60.0f;  // s, the fixed step the smoothing and lock release run at
    // Heel plant (FootGroundingInput::HeelPlant): a heel the animation holds up over its ball is brought down to within
    // HeelPlantTolerance of flat (as at bind), the foot turned about the ball, the toes kept as they were. Only a foot
    // whose ball is within HeelPlantBallHeight of the ground (one standing on it, not one stepping).
    float HeelPlantTolerance = 0.004f;  // m
    float HeelPlantBallHeight = 0.03f;  // m over the ball's rest height
    float HeelPlantHalflife = 0.06f;    // s, each foot's plant eased in and out
    // With soles (FootGrounding::SetSole) the plant measures the mesh itself: the heel's lowest point is brought down to
    // the toes' (the foot turned about the ball), then the whole sole set on its ground, by at most this much either way.
    float SoleContactMax = 0.03f;       // m
    // FootGroundingInput::SoleContact: a foot its clip has on the ground (moving too) gets its sole on it - toes sunk in
    // raised out, a sole hovering brought down by at most SoleStanceDrop - and up to SoleStanceHeel of its heel's lift
    // over its toes taken off (the clips walk toe-down; past that the heel still rolls up for the step).
    float SoleStanceDrop = 0.01f;       // m
    float SoleStanceHeel = 0.025f;      // m
};

struct FootGroundingInput {
    // Each foot inside its clip's contact window this frame (AnimGraphInstance::FootContact): the lock holds only then.
    bool Contact[2] = {false, false};
    float Weight = 1.0f;       // the whole effect, 0..1
    // Stride warp: the feet's offsets from the pelvis along the velocity are scaled by this (1 = none). The animation
    // plays within +-10% of the motion's speed (play-rate matching); the rest is made up here.
    float StrideScale = 1.0f;
    glm::vec3 VelocityDirWorld{0.0f}; // horizontal; zero = no stride warp
    // 0..1: standing still, raised heels are planted (see FootGroundingSettings::HeelPlant*). The caller eases it.
    float HeelPlant = 0.0f;
    // 0..1: each foot's sole kept on the ground while its clip has it in contact (needs soles; see
    // FootGroundingSettings::SoleStance*). The caller eases it.
    float SoleContact = 0.0f;
};

// Per character: grounding state (pelvis offset, the feet's smoothed ground heights, foot locks).
class FootGrounding {
public:
    FootGroundingSettings Settings;
    LegChain Legs[2];   // 0 left, 1 right
    int Pelvis = -1;

    // Finds the UE5 mannequin names (pelvis, thigh_l / calf_l / foot_l, thigh_r / ..., and ball_l / ball_r when there).
    // False when one of the legs' is missing.
    bool Setup(const Skeleton& skel);
    void Reset();
    // Grounds the pose: `globals` must match `pose` on entry and still does on return. `modelToWorld` places the
    // character (its model space's y = 0 is the ground the animation stands on: the capsule's base).
    void Solve(const Skeleton& skel, Pose& pose, std::vector<glm::mat4>& globals, const glm::mat4& modelToWorld,
               const GroundQuery* ground, const FootGroundingInput& in, float dt);

    float PelvisOffset() const { return m_PelvisOffset; } // world m (<= 0)
    glm::vec3 FootTarget(int foot) const { return m_Foot[foot].Target; } // world, last solve
    bool Locked(int foot) const { return m_Foot[foot].Locked; }
    float HeelPlant(int foot) const { return m_Foot[foot].Plant; } // each foot's plant weight, last solve

    // The sole of each foot, from its mesh: points rigid on a joint (`Local` in that joint's model-space frame at bind,
    // i.e. the inverse bind applied), each in the heel (rear) or the toes (front). Empty: the plant goes by the joints.
    struct SolePoint {
        int Joint = -1;
        glm::vec3 Local{0.0f};
        bool Heel = false;
    };
    void SetSole(int foot, std::vector<SolePoint> points) { m_Sole[foot] = std::move(points); }
    // The lowest heel and toe points of a foot over the animation's ground (model space y = 0; model units).
    bool SoleLows(int foot, const std::vector<glm::mat4>& globals, glm::vec3& heel, glm::vec3& toe) const;

private:
    struct FootState {
        bool Have = false, Locked = false;
        bool Dragged = false;          // let go for falling too far behind: no new lock until it has caught up
        glm::vec3 Pin{0.0f};          // world position a locked foot's weight-bearing point is held at
        bool OnBall = false;           // ... that point is the ball (the heel is up), not the ankle
        glm::vec3 ReleaseOffset{0.0f}; // a released lock's remaining offset (world), eased out
        glm::vec3 ReleaseFrom{0.0f};   // ... what it was when the lock let go
        float ReleaseAge = 0.0f;       // s since then
        float GroundY = 0.0f;          // smoothed ground height under the foot
        glm::vec3 Normal{0.0f, 1.0f, 0.0f};
        glm::vec3 Target{0.0f};
        float Plant = 0.0f;            // the heel plant, eased
        float Stance = 0.0f;           // the sole contact in a step, eased
    };
    FootState m_Foot[2];
    float m_RestHeight[2] = {0.0f, 0.0f}; // each ankle's height over the ground at bind (model space)
    float m_BallRest[2] = {0.0f, 0.0f};   // each ball's
    std::vector<SolePoint> m_Sole[2];
    float m_PelvisOffset = 0.0f;
    float m_Accum = 0.0f;
    bool m_HavePelvis = false;
};

} // namespace IK
} // namespace Anim
