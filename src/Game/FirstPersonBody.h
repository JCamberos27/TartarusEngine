#pragma once

#include <entt/entt.hpp>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include "FirstPersonBodyContract.h"
#include "FirstPersonBodyMotion.h" // the motion matching pose source
#include "IK.h" // IK::SpineDistribution
#include "ModelVertex.h" // MAX_BONE_INFLUENCE
#include "Player.h" // Player::DirectionalSpeeds

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

class AssetLibrary;
class Camera;
class Model;
class Player;
class World;
struct FirstPersonBodyComponent;
struct AnimatorControllerComponent;
struct LocalTRS;

// One body node's arm-shape link to the arms rig (FirstPersonBodyArmShapeLinksFrom).
struct FirstPersonArmShapeLink { int Body, Rig; bool Clavicle; };

// The world gun this frame (FirstPersonPresentation::WorldGunInput): the first-person gun's butt and
// bore (world), and how the world copy is placed off it - its butt into the body's right shoulder
// pocket while shouldered, and always clear of the neck and head (see ArmsLateUpdate).
struct FirstPersonWorldGunInput {
    glm::vec3 ButtWorld{0.0f};
    glm::vec3 ForwardWorld{0.0f, 0.0f, -1.0f};
    float Shouldered = 0.0f;       // 0..1 (eased): the pocket lock's weight
    glm::vec3 Pocket{0.0f};        // from the right upper arm, chest frame (x right, y up, z forward), m
    float MaxShift = 0.3f;         // the most the world gun is moved off the first-person one, m
    float HeadTiltDegrees = 0.0f;  // the world head's tilt over the stock, at most
    float NeckRadius = 0.09f;      // keep-outs around the neck and head bones, m
    float HeadRadius = 0.14f;
    float GunLength = 0.45f;       // how much of the gun, from the butt forward, is kept clear, m
    float MeshClearance = 0.05f;   // ... and how far from the drawn head / neck / hood vertices, m (0 = off)
    float TorsoKeepOut = 0.0f;     // 0..1: how much the gun also keeps MeshClearance from the drawn torso (1 - Shouldered)
    float CheekWeld = 0.0f;        // 0..1 (eased): the head's tilt over the stock - on the sights only
    float Action = 0.0f;           // 0..1: a reload / inspect / mag check / melee off the sights - the world gun takes less of the view pitch
};

// The weapon's hand anchor (FirstPersonPresentation::HandAnchor), for the world body: the free hand's trip off the gun
// - the pouch, the shells - goes where it is on the body rather than with the gun.
struct FirstPersonHandAnchor {
    std::string Hand, Socket;              // the free hand and the gun socket it is measured from (arms rig nodes)
    glm::mat4 Mount{1.0f};                 // the weapon root on the socket
    glm::vec3 BoxMin{0.0f}, BoxMax{0.0f};  // the gun's box, in the weapon root's space
    float Near = 0.05f, Far = 0.15f;       // off the box: with the gun within Near, on the body from Far
    bool Active = false;                   // a state whose free hand reaches off the gun (FirstPersonPresentation::HoldsOnBody)
    float Off = 1.0f;                      // ... and how far off its grip the clips' free hand is now (0 on it, 1 well off)
};

// True first person (#405): the player's own body, drawn in the world under the play camera.
//
// The scene authors the body as ordinary objects: a root with the First Person Body component
// (Components.h) and its pieces as children - head, torso, legs, feet, later clothing - rigged
// models on one skeleton. In Play this class takes it over: it stands the body at the capsule's
// feet facing the view, poses the piece with the whole skeleton by motion matching
// (FirstPersonBodyMotion; the capsule leads, at the mocap's gait speeds) and the other pieces with
// it, and puts the camera in the head. Like FirstPersonPresentation it owns nothing persistent:
// everything it changes on the scene's objects is play-time state the Stop snapshot restores.
//
// Frame order, per simulated step:
//   BeforePlayerMove  camera back to the player's own eye; last step's root motion to the Player
//   Player::Update    look, capsule sweep
//   Tick              body to the feet / view yaw, controller parameters     (before the animators)
//   LateUpdate        this step's root motion, camera into the head          (after the animators)
// The arms' twist bones after an arm solve (the player's body, its world twins, the soldiers): IK re-rolls a hand and
// the twist bones spread that roll along the forearm, and undo the upper arm's own toward the shoulder (IK::SpreadTwist).
class FirstPersonArmTwist {
public:
    // On `m`'s applied pose. `roll` / `residual` (optional, [2]): each hand's roll about its forearm and what is left at
    // the wrist, degrees. False when `m` has no arms with twist bones.
    bool Apply(Model& m, float* roll = nullptr, float* residual = nullptr);
private:
    struct Rig {
        int Nodes = 0;
        IK::Pose Bind;
        int Upper[2] = {-1, -1}, Lower[2] = {-1, -1}, Hand[2] = {-1, -1};
        std::vector<IK::TwistBone> UpperTwist[2], LowerTwist[2];
    };
    std::map<const Model*, Rig> m_Rigs;
};

// A gait's phase read off the feet, every frame: 0 as the left foot reaches its furthest ahead (its heel strike), 0.5 the right.

// Over a stride the feet's spread along the travel and their height difference trace a loop a quarter cycle apart - the
// angle round it is the phase. Nothing to detect or miss (counting plants, a missed or doubled one halved or doubled the
// rate for steps on end), it runs at the legs' own pace whatever clip they play, and it turns back the right way walking
// backwards or sideways (the spread is measured along the travel). Followed by a smoothed rate and an eased catch-up, so
// whatever follows it never jerks.
struct FirstPersonGaitPhase {
    float Phase = 0.0f;
    float Rate = 0.0f;       // cycles a second
    bool Locked = false;     // moving, with a steady reading
    float SpreadAmp = 0.1f;  // the running size of each signal (m), to read them as a circle
    float LiftAmp = 0.05f;
    float PrevAngle = -1.0f;
    float Still = 0.0f;      // seconds not moving
    float Reading = 0.0f;    // seconds of readings since moving off (the first are taken quickly)
    // `spread`: (left foot - right foot) along the travel (m); `lift`: left foot height - right's (m).
    void Update(float spread, float lift, bool moving, float dt);
};

class FirstPersonBody {
public:
    // Finds the scene's First Person Body and takes it over. False (and every call below a
    // no-op) when there is none or it can't run (the reason is logged). Sets the player's move speeds
    // to the body's Run / Sprint speeds, so the input asks the blend tree for what it has.
    // `carry`: a stopped body's motion to play on from (Restart).
    bool Start(World& world, Player& player, const FirstPersonBodyMotion* carry = nullptr);
    // Stop + Start, the motion playing on from where it was (OutfitChanged: the new pieces, the same motion).
    bool Restart(World& world, Player& player);
    // The scene's body (the first active First Person Body) and its pieces as Start takes them: the body itself and its
    // active children, each with a loaded rigged model. Null / empty when there is none.
    static entt::entity FindBody(const entt::registry& reg);
    static std::vector<entt::entity> RiggedPieces(const entt::registry& reg, entt::entity body);
    // Start's driver: the first piece with the whole skeleton (the pelvis, the head, a hand) through the Bone Map.
    static entt::entity PickDriver(const entt::registry& reg, const std::vector<entt::entity>& pieces,
                                   const std::map<std::string, std::string>& boneMap, const std::string& headBone);
    // The driver's model of the scene's body as Start would pick it now (null: no body, or its models aren't loaded yet).
    static const Model* SceneDriverModel(const entt::registry& reg);
    // The motion matching database was rebaked while playing (MotionRebake): Restart takes the new one.
    bool MotionStale() const { return m_Mm.Stale(); }
    // The motion matching pose source, read only (the animation debug overlay reads the matcher's frame and searches).
    const FirstPersonBodyMotion& Motion() const { return m_Mm; }
    // Harness only (--npc-test animreplay): FirstPersonBodyMotion::SeedForReplay, right after Start.
    void SeedMotionForReplay(std::uint32_t frame) { m_Mm.SeedForReplay(frame); }
    // The foot lock's whole state, read only: the animation debug overlay keeps it with each recorded frame, so a saved
    // moment's replay can start with the feet held where they were. Harness only: SeedFootLockForReplay puts one back
    // right after Start (no logic of its own; never called in play).
    const IK::FootLock& FootLockState() const { return m_Lock; }
    void SeedFootLockForReplay(const IK::FootLock& lock) { m_Lock = lock; m_LockPrev.Have = false; }
    // The entities the body places each frame - its root, its pieces and their world twins - appended to `out`, read only
    // (the animation debug overlay's rewind records them as drawn and, paused, puts a recorded frame back).
    void PlacedEntities(std::vector<entt::entity>& out) const {
        out.push_back(m_Body);
        out.insert(out.end(), m_Pieces.begin(), m_Pieces.end());
        out.insert(out.end(), m_Twins.begin(), m_Twins.end());
    }
    // The rig's name for a standard bone (the Bone Map; the standard name when unmapped).
    const std::string& Bone(const std::string& standard) const { return FPBody::MappedBone(m_BoneMap, standard); }
    void Stop(World& world);
    bool IsActive() const { return m_Body != entt::null; }
    // The body's Character Outfit changed its pieces since Start (Stop + Start again to take them).
    bool OutfitChanged(const World& world) const;
    // ... or only a piece's look (a colourway) since Start or the last SyncLook: SyncLook takes it, no restart.
    bool OutfitLookChanged(const World& world) const;
    // Each world twin takes its piece's look again (materials, outfit hiding and layer pull, layer). The twins stay.
    void SyncLook(World& world);

    void BeforePlayerMove(Player& player, Camera& camera);
    void Tick(World& world, const Player& player, const Camera& camera, float dt);
    // `weaponArms` / `rigCameraBone`: the presentation's arms rig entity and the node its camera
    // is pinned to (see ArmsLateUpdate) - with Weapon Arms the eye is put where the rig's is
    // relative to the body's shoulders, so the rig's hands are within the body's reach.
    void LateUpdate(World& world, Camera& camera, float dt, entt::entity weaponArms = entt::null,
                    const std::string& rigCameraBone = std::string());
    // Phase 2, after FirstPersonPresentation::LateUpdate has seated the arms rig and gun: the
    // body's arms take that rig's arm pose and reach their hands onto its hands (Weapon Arms).
    // `weaponArms` is the presentation's arms entity (null = none), `viewModelFov` its sub-pass
    // FOV in degrees. The arms rig stops being drawn while this holds; the gun still is.
    // `camera` (optional) is the view it's drawn from: the Scene overlay's frustum and the eye distances.
    //
    // Split poses (Weapon Arms): the body's pieces are what the player's own camera shows. Each piece has a world
    // twin - the same model, its own pose - which every other view and every shadow shows. The twins are the same body
    // (the pieces' pose as LateUpdate left it) and take the same arm solve; only the targets differ: the world gun's hold.
    // That is the first-person gun moved by `thirdPersonGun` (the rig's model space; FirstPersonPresentation::
    // ThirdPersonGunCorrection: the 3P clips' gun against the 1P clips'), and with `thirdPersonRig` (the 3P clips' pose,
    // FirstPersonPresentation::ThirdPersonArms) its grip on the gun at `gunSocket` - the hands, fingers and elbows -
    // instead of the first-person rig's.
    void ArmsLateUpdate(World& world, entt::entity weaponArms, float viewModelFov, float dt, const Camera* camera = nullptr,
                        const glm::mat4& thirdPersonGun = glm::mat4(1.0f), const Model* thirdPersonRig = nullptr,
                        const std::string& gunSocket = {});
    bool SplitPoses() const { return !m_Twins.empty(); }
    // Where the world gun is off the first-person one this frame (rigid, world): the third-person hold. Identity with no
    // split.
    const glm::mat4& WorldGunDelta() const { return m_WorldGunDelta; }
    // The body's own motion in that: the shoulders' ride past the steadied eye that the world gun is given (Eye Ride (world)
    // against Eye Ride; world, m), as the hold asks for it - before a draw or holster eases it in or out.
    const glm::vec3& WorldRideFull() const { return m_WorldRideFull; }
    float TwinHandGap(int side) const { return m_TwinHandGap[side & 1]; }
    // A body bone's socket frame (world, rigid): the bone's place, the body's model axes turned as the bone has turned from
    // its bind pose. The world twins' when poses are split.
    bool StowFrame(const World& world, const std::string& standard, glm::mat4& out) const;

    // A standard bone's world position as last posed - from the arms
    // piece when it has the bone (the arms after ArmsLateUpdate), else the driver. The world twins' (what every
    // other view shows) when poses are split, unless `worldTwins` is false: then the pieces' (the player's own view).
    bool BoneWorld(const World& world, const std::string& standard, glm::vec3& out, bool worldTwins = true) const;
    // ... and its whole world matrix (the world twins' when poses are split).
    bool BoneWorldMatrix(const World& world, const std::string& standard, glm::mat4& out, bool worldTwins = true) const;
    // Each foot's height above the body's feet as last posed (m; [0] left, [1] right), for the footsteps
    // (FoleyAudio). False with no body or no foot bones.
    bool FootHeights(const World& world, float (&out)[2]) const;
    // The gait's phase from the body's own foot plants (0 = the left foot down, 0.5 = the right), what the weapon's walk and
    // run sway and the view bob follow so they dip on the footfalls. False until the feet have planted.
    bool GaitPhase(float& phase) const { phase = m_Gait.Phase; return IsActive() && m_Gait.Locked; }
    // This frame's share of the body's own motion the camera rides: MM Head Ride unarmed, Eye Ride armed (by the arms' weight):
    // the presentation drops that share of its camera bob.
    float CameraRide() const { return m_CameraRide; }
    // The body's own motion, for the gun and view (Body Motion): the eye's velocity against the feet (world, m/s - the
    // gait's bob and sway, a crouch; not the walk itself), and the clips' shoulder line's roll about its slow average
    // (radians, + = the left shoulder up). Both from the last LateUpdate.
    glm::vec3 EyeMotion() const { return m_EyeMotion; }
    float ShoulderRoll() const { return m_ShoulderRoll; }
    // The sights' blend this frame (0 at the hip, 1 aimed): the armed eye rides Eye Ride ADS by it. Set before LateUpdate.
    void SetAdsBlend(float blend) { m_AdsBlend = blend; }
    // Third person: how far the view is out over the shoulder (0 the player's own eye .. 1 there), and the world gun's
    // bore lift onto the shot line - `shotDir` where rounds go, `firstPersonBore` the first-person gun's bore (world), by
    // `weight` (the sights' blend, or a hip shot just fired). Set before ArmsLateUpdate. 0 leaves the world gun as the
    // clips hold it, as in every frame the player's own view draws (its shadows included).
    void SetThirdPersonBoreLift(float glide, const glm::vec3& shotDir, const glm::vec3& firstPersonBore, float weight) {
        m_TpGlide = glide; m_TpShotDir = shotDir; m_TpFpBore = firstPersonBore; m_TpLiftWant = weight;
    }
    // A gun with a place on the body, on its way between it and the hands (a draw, a holster): the world gun is carried from
    // the hold (`travel` 0) to `stowGun` (1, the gun model's world matrix on the body) around the torso, the right hand on
    // its grip and the left letting go. `firstPersonGun` is the first-person gun's matrix the world gun is moved from;
    // `frame` the body frame it rides (FirstPersonStowSettings). Set before ArmsLateUpdate; travel < 0: none under way.
    // Whether the hands are working the gun this frame (a reload, an inspect, a mag check): the world body's head bows
    // to them by Third Person Work Look, eased. Set before ArmsLateUpdate.
    void SetThirdPersonWorkLook(bool working) { m_TpWorkWant = working ? 1.0f : 0.0f; }
    void SetStowTravel(const glm::mat4& stowGun, const glm::mat4& firstPersonGun, const glm::mat4& frame, float travel) {
        m_StowGun = stowGun; m_StowFpGun = firstPersonGun; m_StowFrame = frame; m_StowTravel = travel;
    }
    // The view pitch (degrees) the world body's chest takes on top of the first-person view's: Body Motion's nod that the
    // first-person view leaves out (WeaponProceduralPose::WorldViewNod). Set before LateUpdate.
    void SetWorldViewNod(float degrees) { m_WorldViewNod = glm::radians(degrees); }
    // The world body's rig against the first-person one (FirstPersonPresentation::WorldRigCorrection): the world gun goes
    // on it. Set before LateUpdate.
    void SetWorldRigCorrection(const glm::mat4& rig, const glm::mat4& bob) { m_WorldRigCorrection = rig; m_WorldBobCorrection = bob; }

private:
    bool FootPoints(const World& world, glm::vec3 (&out)[2]) const; // the feet in the driver's model space (x right, y up, z forward)
    // Motion matching's Tick (after the body's feet and the view's heading are worked out).
    void TickMotionMatching(World& world, const Player& player, const FirstPersonBodyComponent& cfg, float dt);
    void UpdateGaitPhase(const Player& player, float dt);
    FirstPersonBodyMotion m_Mm;
    Player::DirectionalSpeeds m_MmSpeeds; // the gait table's speeds, for the capsule (BeforePlayerMove)
    void Fail(const std::string& message);
    void ApplySpineAim(const Camera& camera, float amount, float twist);
    // Arm Hang (unarmed): the spine's pitch at the view carried the arms round with the chest - looking down they swung
    // back, stiff, behind a body bent over. Each piece's upper arms' model-space rotations are taken before the pitch and
    // turned back `weight` of the way after it, so the arms keep hanging as the chest bends.
    struct ArmHangPose { glm::quat Rot[2]; bool Have[2] = {false, false}; };
    void CaptureArms(std::vector<ArmHangPose>& out) const;
    void HangArms(const std::vector<ArmHangPose>& saved, float weight);
    float ArmDownDeg() const; // the driver's upper arms off straight down (deg, the worse; BodyDebug)
    // Unarmed: each hand is kept at least kHandEyeMin (eased) from the eye (model space), the arm re-solved (two-bone IK,
    // the hand's orientation kept), by `weight`. Running looking down, the swing brought a hand up to the lens.
    void KeepHandsFromEye(const glm::vec3& eyeModel, float weight);
    const Model* DriverModel() const;
    // The chest's (spine_05's) turn off the bind pose, model space; false without the bones. Pitch + forward, roll + left.
    bool ChestTurn(glm::quat& out) const;
    float ChestPitchDeg() const;
    // The trunk now (BodyDebug::Snapshot::TrunkDeg's layout): pelvis, chest, chest against pelvis - yaw / roll / pitch each.
    bool TrunkAngles(float (&out)[9]) const;
    // The matcher's pose as posed (before every layer after it), per stream bone, for BodyDebug::LayerDeg.
    void CaptureMmClip();
    std::vector<int> m_MmLayerNodes; // the driver's node per stream bone (-1: none)
    std::vector<glm::quat> m_MmClipRot;
    // The rest of the posture metrics (BodyDebug), on the pose as drawn and the camera where it ends up.
    void PostureMetrics(const World& world, const Camera& camera, float dt);
    // Turns the chest by `modelDelta` (model space), spread evenly down the spine bones, on every piece.
    void ApplySpineRotation(const glm::quat& modelDelta);
    // The spine's per-bone turn, applied bone by bone on every piece. `stepFor(divisor)` gives the turn a bone takes:
    // the whole turn divided by `divisor` (the bone count for the even spread; see IK::ChainDivisors).
    void RotateSpine(const std::function<glm::quat(float)>& stepFor);
    // The same over any chain of (standard-named) bones, root first - on `models` (default: the pieces). With
    // `dist` (spine chains) the bones take weighted shares, per-bone limits and a pelvis share; null = even.
    void RotateChain(const std::vector<std::string>& bones, const std::function<glm::quat(float)>& stepFor,
                     const std::vector<std::shared_ptr<Model>>* models = nullptr, const IK::SpineDistribution* dist = nullptr);
    IK::SpineDistribution m_Spine; // the body component's Spine fields, as of the last update
    void MakeTwins(World& world);
    // Each twin onto its piece: transform, and the pose as posed so far (one body: the twins differ only in the arms).
    void SyncTwins(World& world);
    // Third person, armed and standing: the twins' shooting stance (hips bladed and dropped, feet apart and staggered).
    void ApplyThirdPersonStance(World& world, const FirstPersonBodyComponent& cfg, float dt);
    float m_StanceWeight = 0.0f; // its eased weight
    // m_ArmsDrawIn / m_ArmsDrawWeight one step on (`follow`: the arms rig is up) or off, over `seconds`.
    void StepArmsDraw(bool follow, float dt, float seconds);
    // Twin k takes piece k's look (SyncLook), copying only what differs.
    void CopyLook(World& world, size_t k);
    friend struct FirstPersonBodyTestAccess; // unit tests: twins without motion matching (CI has no licensed assets)
    // Rigid head wear's twins (a balaclava, glasses) onto the head twin's head bone, once the twins are posed.
    void PlaceHeadAttachedTwins(World& world);
    void ApplyFootIK(World& world, const FirstPersonBodyComponent& cfg, float dt);

    entt::entity m_Body = entt::null;   // the root: placed at the feet, its pieces ride along
    entt::entity m_Driver = entt::null; // the piece whose Animator Controller runs the body
    std::vector<std::shared_ptr<Model>> m_Models; // every piece's model (Stop un-hides their bones)
    std::vector<entt::entity> m_Pieces;           // ... and its entity, in step with m_Models
    float m_ArmsWeight = 0.0f;                   // 0..1: how much the arms follow the weapon's
    std::map<std::string, std::string> m_BoneMap; // the Bone Map, parsed at Start
    int m_ShoulderNode[2] = {-1, -1};             // upperarm_l / upperarm_r on the driver
    glm::vec3 m_Shoulders{0.0f};                  // their midpoint in model space as the eye follows it (FirstPersonBodyFollowShoulders)
    bool m_HaveShoulders = false;
    glm::vec3 m_ShoulderAnchor[2] = {glm::vec3(0.0f), glm::vec3(0.0f)}; // Arm Steadiness: each upper arm in m_ChestView's frame (slow)
    bool m_HaveShoulderAnchor[2] = {false, false};
    glm::vec3 m_ChestRideAnchor{0.0f}; // Arm Steady Ride: the chest in m_ChestView's frame (slow, as the shoulder anchors)
    bool m_HaveChestRideAnchor = false;
    glm::vec3 m_ElbowAim[2] = {glm::vec3(0.0f), glm::vec3(0.0f)}; // Weapon Arms: where each elbow heads, in m_ChestView's frame (eased)
    bool m_HaveElbowAim[2] = {false, false};
    glm::mat4 m_ChestView{1.0f};     // LateUpdate's camera (eye + view punch), facing the view's heading at the chest's pitch (columns: right, up, front, camera)
    bool m_HaveChestView = false;
    glm::vec3 m_RigEyeToShoulders{0.0f};          // rig: camera bone to its shoulders, in the camera's frame (smoothed)
    bool m_HaveRigOffset = false;
    glm::vec3 m_RigShoulderLine{1.0f, 0.0f, 0.0f}; // rig: right to left upper arm, in the camera's frame (smoothed) - its stance
    bool m_HaveRigShoulderLine = false;
    std::vector<entt::entity> m_ArmsTagged;       // pieces given the ViewModelTag
    float m_ProbeLogTimer = 0.0f, m_ProbeLogged = 1e9f; // CameraProbe's log throttle
    void CameraProbe(World& world, const Camera& camera, float viewModelFov, float dt);
    // The probe's ray grid (BodyDebug::ProbeInsideRays): the world pass's drawn body triangles, the view's rays.
    void InsideProbe(World& world, const Camera& camera);
    int m_InsideProbeTick = 0;
    // Looking down, the eye moves forward (along `flat`, the view's flat forward; 5 mm steps up to kEyeBodyPushMax) as far as
    // it takes for the body not to be seen open: the torso's neck opening (its open border round the neck - the head is a
    // Hidden Part) out of the view while the eye is above it, and the drawn upper torso (vertices on spine_03..neck_01) at
    // least kEyeBodyClearance past the near plane. Returns the push. (Under motion matching the chest no longer bends toward
    // the view on the move: jogging and looking straight down, the eye looked into the neck - "I can see through my body".)
    // `lookLimitDeg`: the steepest pitch (Camera::Pitch, -89..kLookLimitHighest) from which the eye, pushed, sees neither.
    float EyeBodyPush(World& world, const Camera& camera, const glm::vec3& eye, const glm::vec3& flat, float& lookLimitDeg);
    // The look-down limit (Player::MinPitch, set in BeforePlayerMove): the steepest pitch held over kLookLimitHold s (a stride
    // - it rises and falls with the bob), eased.
    float m_LookLimit = -89.0f, m_LookLimitHeld = -89.0f, m_LookLimitAge = 0.0f;
    // Radians the world twins' spine pitches less than the pieces' (this frame's LateUpdate; ArmsLateUpdate puts it on the
    // twins): armed, the twins take the capped spine aim the unarmed body has.
    float m_TwinSpineFix = 0.0f;
    glm::mat4 m_TwinChestMove{1.0f}; // world: what m_TwinSpineFix did to the twins' chest (the world gun goes with it)
    float m_CameraRide = 0.0f; // CameraRide: MM Head Ride x unarmed + Eye Ride x armed
    glm::vec3 m_EyeMotion{0.0f}, m_EyeFromFeet{0.0f}; // EyeMotion; the eye against the feet last frame
    bool m_HaveEyeFromFeet = false;
    float m_ShoulderRoll = 0.0f, m_ShoulderRollAvg = 0.0f; // ShoulderRoll; its slow average
    bool m_HaveShoulderRoll = false;
    float m_AdsBlend = 0.0f; // SetAdsBlend
    float m_TpGlide = 0.0f, m_TpLiftWant = 0.0f, m_TpLift = 0.0f; // SetThirdPersonBoreLift; m_TpLift eased
    glm::vec3 m_TpShotDir{0.0f, 0.0f, -1.0f}, m_TpFpBore{0.0f, 0.0f, -1.0f};
    glm::mat4 m_StowGun{1.0f}, m_StowFpGun{1.0f}, m_StowFrame{1.0f}; // SetStowTravel
    float m_TpWorkWant = 0.0f, m_TpWork = 0.0f; // SetThirdPersonWorkLook; m_TpWork eased
    float m_StowTravel = -1.0f; // < 0: no gun on its way to or from the body
    float m_WorldViewNod = 0.0f; // SetWorldViewNod (radians)
    // The share of m_TwinSpineFix that is the nod (radians: the pieces' share of the view's pitch, of it) - the world gun's view
    // nods already (WorldBobCorrection), so the gun and the shoulders' frame follow the chest without it (m_TwinChestMoveGun).
    float m_TwinNodFix = 0.0f;
    glm::mat4 m_TwinChestMoveGun{1.0f};
    glm::mat4 m_WorldRigCorrection{1.0f}, m_WorldBobCorrection{1.0f}; // SetWorldRigCorrection
    // The world body's gun against the first-person eye's (world): the shoulders' motion Eye Ride (world) rides past Eye
    // Ride. LateUpdate; ArmsLateUpdate moves the world gun by it.
    glm::vec3 m_WorldRideShift{0.0f};
    glm::vec3 m_WorldRideFull{0.0f}; // m_WorldRideShift before the arms' draw weight (WorldRideFull)
    struct EyeClearPoint { size_t Piece; int Mesh; std::uint32_t Vertex; bool Rim; };
    std::vector<EyeClearPoint> m_EyeClearPoints;
    int m_NeckNode = -1, m_HeadRimNode = -1; // the driver's neck_01 / head (the opening's axis, posed)
    bool m_EyeClearBuilt = false;
    float m_EyeClear = 0.0f; // m the eye is moved forward by it (eased)
    int m_OutfitVersion = 0;       // CharacterOutfitComponent::Version at Start
    int m_OutfitLookVersion = 0;   // ... LookVersion at Start or the last SyncLook
    float m_ViewYaw = 0.0f;        // the view's heading, radians (the body's turns aim at it)
    bool m_HaveHeading = false;
    float m_CrouchHeight = 0.0f, m_CrouchSpeed = 0.42f; // the component's, from Start
    float m_IdleTime = 1.0f;       // seconds standing still (BodyDebug)
    bool m_Grounded = false;       // at the last Tick
    glm::vec3 m_ArmedEyeDelta{0.0f}; // the shoulder-anchored eye minus the head's, in the body's frame (as of the last armed frame)
    bool m_HaveArmedEye = false;
    entt::entity m_PoseSource = entt::null; // the arms rig while it carries PoseSourceTag (not drawn, no shadow)
    // The arms pieces hidden while they ease off a holstered gun, each with its RenderableComponent::CastShadows before that.
    std::vector<std::pair<entt::entity, int>> m_ArmsEasedOut;
    // Whether piece `e` is part of the arms (FPBody::IsArmsPiece on its name, with this body's settings).
    bool IsArmsPiece(const entt::registry& reg, entt::entity e) const;
    float m_FootWeight = 0.0f;     // 0..1: how much foot IK is on (eases at the edges of grounded)
    bool m_HaveFoot = false;
    // The body's own height. Stairs: the capsule climbs a step at a time; the body follows the ground's ramp under it
    // instead (and its hips the lower foot), on one critically damped spring fed the ramp's own climb - so the camera on
    // the head rides stairs as a slope, without lag or kinks.
    float m_BodyY = 0.0f, m_BodyVy = 0.0f; // the body's feet height (world) and its rate
    bool m_HaveBodyY = false;
    float m_StepOffset = 0.0f;     // ... off the capsule's (m_BodyY - the capsule's foot)
    float m_FootGround[2] = {0.0f, 0.0f}; // each foot's ground off the capsule's, smoothed (foot IK, last frame)
    bool m_HaveFootGround = false;
    float m_LastCapsuleY = 0.0f;
    bool m_HaveCapsule = false;
    glm::vec3 m_GroundVelocity{0.0f};           // the capsule's horizontal velocity
    IK::FootLock m_Lock;                        // planted feet held in the world
    // Last frame's foot-lock inputs and the legs' ground offsets (ApplyFootIK sub-steps a frame over 1/60 s through them:
    // IK::FootLockSubStep). `Have` false: none (the lock off or reset, a replay seeded) - the frame is one step.
    struct FootLockPrev {
        bool Have = false;
        IK::FootLockPose Pose;
        float LegOffset[2] = {0.0f, 0.0f};
    };
    FootLockPrev m_LockPrev;
    float m_WalkingOn = 0.0f;                   // s the body has walked on without turning (ApplyFootIK: a step at full stretch lets go flat)
    float m_MovingFor = 0.0f;                   // s the capsule has moved on (ApplyFootIK: the single-support slack)
    float m_WalkTurn = 0.0f;                    // the body's turn rate (rad/s, its size) eased over 0.2 s: walking on (ApplyFootIK)
    float m_FootOffset[2] = {0.0f, 0.0f};                 // ground under each foot minus the capsule's, smoothed
    glm::vec3 m_FootNormal[2] = {glm::vec3(0, 1, 0), glm::vec3(0, 1, 0)};
    float m_MoveTime = 0.0f;       // seconds moving in a row (BodyDebug)
    bool m_Still = false;          // standing still at the last Tick (the view's turn is then limited)
    float m_MaxTurnRate = 0.0f;    // the component's, from the last Tick
    float m_TurnThreshold = 0.0f;
    bool m_Turning = false;        // a turn-in-place clip is carrying the body round
    bool m_CatchUp = false;        // MM Body Catch-Up, from the last Tick (the component's, or TARTARUS_MM_CATCHUP)
    float m_Twist = 0.0f;          // view heading minus body heading, radians, wrapped
    float m_TwistEased = 0.0f;     // the unarmed chest's twist as drawn (FirstPersonBodyEaseTwist; 0 while not drawn)
    int m_HeadNode = -1;
    std::string m_HeadBone;        // the component's Head Bone through the Bone Map (Start)
    glm::vec3 m_RestHead{0.0f};   // head bone, model space, in the bind pose
    // Posture metrics (BodyDebug): spine_05's and the head's model-space rotations in the bind pose; the heading last frame.
    glm::quat m_BindChest{1.0f, 0.0f, 0.0f, 0.0f}, m_BindHead{1.0f, 0.0f, 0.0f, 0.0f};
    bool m_HaveBindPosture = false;
    glm::quat m_BindPelvis{1.0f, 0.0f, 0.0f, 0.0f}; // the pelvis's rotation in the bind pose (model space)
    float m_MetricYaw = 0.0f;
    bool m_HaveMetricYaw = false;
    glm::vec3 m_Eye{0.0f};        // the smoothed eye, model space
    bool m_HaveEye = false;
    // Split poses: each piece's world twin (m_Twins[k] for m_Pieces[k]) and its model instance.
    std::vector<entt::entity> m_Twins;
    std::vector<std::shared_ptr<Model>> m_TwinModels;
    // Per model: does it skin anything the arms' solve moves (under its top spine bone or the clavicles)?
    // Legs, feet and rigid pieces don't, so the solve leaves them be (nothing of theirs it moves is drawn).
    std::map<const Model*, bool> m_SkinsUpperBody;
    // The body / arms-rig node pairs CopyArmShape works out by name, per (piece model, rig): the same pairs every
    // frame, so found once. Keyed by model addresses and node counts; cleared at Stop.
    struct ArmShapeCache { const Model* Body; const Model* Rig; int BodyNodes, RigNodes; std::vector<FirstPersonArmShapeLink> Links; };
    std::vector<ArmShapeCache> m_ArmShapeCache;
    void CopyArmShapeCached(const Model& m, const Model& rig, float weight, std::vector<LocalTRS>& pose, const std::vector<int>& parents,
                            float clavicleWeight);
    bool SkinsUpperBody(const Model& m);
    // The same question for any set of roots (a chain's bones), cached by the chain's first name.
    std::map<std::pair<const Model*, std::string>, bool> m_SkinsUnder;
    static bool SameAncestry(const Model& ma, int a, const Model& mb, int b); // the same parents, by name, to the root
    bool SkinsUnder(const Model& m, const std::vector<int>& roots, const std::string& key);
    float m_TwinHandGap[2] = {0.0f, 0.0f}; // m each world hand ended up off the world gun's grip (the twins' solve)
    FirstPersonArmTwist m_ArmTwist;
    void ArmTwist(const std::vector<std::shared_ptr<Model>>& models);
    glm::mat4 m_WorldGunDelta{1.0f};
    mutable std::map<std::pair<const Model*, int>, glm::quat> m_BindRotation; // StowFrame: a bone's bind rotation (model space)
    // The twins' own Arm Steadiness / elbow state (the pieces' is m_ShoulderAnchor ... m_ElbowAim).
    glm::vec3 m_WorldShoulderAnchor[2] = {glm::vec3(0.0f), glm::vec3(0.0f)};
    bool m_WorldHaveShoulderAnchor[2] = {false, false};
    glm::vec3 m_WorldElbowAim[2] = {glm::vec3(0.0f), glm::vec3(0.0f)};
    bool m_WorldHaveElbowAim[2] = {false, false};
    glm::vec3 m_CameraApplied{0.0f}; // what LateUpdate added to the camera (BeforePlayerMove takes it off)
    glm::vec3 m_CameraBase{0.0f};    // the player's own eye at Tick (no body, no view punch): LateUpdate's kick is off it
    bool m_HaveCameraBase = false;
    glm::vec3 m_HeadEased{0.0f}; // unarmed: the clips' head as the eye follows it (FirstPersonBodyFollowShoulders)
    float m_ArmsWeightPrev = 0.0f;   // ... and before LateUpdate eased it (ArmsLateUpdate re-decides from it)
    bool m_ArmsWeightEased = false;  // LateUpdate has eased m_ArmsWeight this frame
    // The body's armed pose and the world twins' arms: eased in over Arms Ease In on a draw (first person takes the rig's
    // hands and the eye at once, m_ArmsWeight), and out over Arms Ease Off once the gun is holstered. Set in LateUpdate (StepArmsDraw).
    float m_ArmsDrawIn = -1.0f;      // its linear progress 0..1 (smoothstepped into m_ArmsDrawWeight); < 0 = not run yet
    float m_ArmsDrawInPrev = -1.0f;  // ... before LateUpdate stepped it (ArmsLateUpdate re-decides from it)
    float m_ArmsDrawWeight = 0.0f;
    // A weapon swap: the twins' arms cross-fade over Arms Ease In from their pose on the last frame with no gun in hand (the
    // old gun's holster end) onto the new gun's draw. Their weight stays near 1 through a swap's one holstered frame, so the
    // draw-in above has nothing to ease while the clips' hands jump from one gun's holster end to the other's draw start.
    std::vector<IK::Pose> m_TwinArmsFrom; // each twin model's local pose then (empty: none to fade from)
    float m_TwinSwapIn = 1.0f;            // the fade's linear progress 0..1 (1 = none running)
    bool m_ArmsFollowPrev = false;        // the last ArmsLateUpdate had the gun in hand (the rig followed)
    bool m_ViewModelFovOk = true;    // the last ArmsLateUpdate had a view-model FOV (LateUpdate's guess at the rig)
    glm::vec3 m_GaitFeet[2] = {glm::vec3(0.0f), glm::vec3(0.0f)}; // the clips' feet before foot IK (driver model space)
    bool m_HaveGaitFeet = false;
    glm::vec3 m_Feet{0.0f};
    float m_Yaw = 0.0f;           // body heading, radians about +Y (model +Z faces the view)
    glm::vec2 m_Move{0.0f};
    float m_RunSpeed = 0.0f;       // the blend tree's (the clips') run speed
    float m_PlayerRunSpeed = 0.0f; // the capsule's run / sprint speeds (Player Run / Sprint Speed, else the clips')
    float m_PlayerWalkSpeed = 0.0f; // the capsule's walk (the default gait); Shift is the jog (m_PlayerRunSpeed)
    FirstPersonGaitPhase m_Gait;
};

// --- The maths, exposed for tests ------------------------------------------------------------

// The heading (radians about +Y) that turns a model facing +Z to look along `front`'s flat
// direction. 0 when `front` is (near) vertical.
float FirstPersonBodyYaw(const glm::vec3& front, float fallback = 0.0f);
// An angle wrapped to (-pi, pi].
float FirstPersonBodyWrapAngle(float radians);
// The chest's twist toward the view (unarmed Spine Twist), eased: returns `eased` (radians) moved toward the view's offset
// off the body `twist` (wrapped, (-pi, pi]) clamped to +-`limit`, with half-life `halflife` (s; 0: at once). A flick no
// longer slams the chest round in a frame or two, and a flick past straight behind - where the wrapped offset changes sign
// and the capped target jumps from one side to the other - swings the chest across over the half-life, not in a frame.
float FirstPersonBodyEaseTwist(float eased, float twist, float limit, float halflife, float dt);
// Standing still, the most the view may turn past the Turn Threshold (Player::MaxYawRate, degrees a second; 0 = no limit):
// the turn clips' rate (`turnInPlaceRate`, capped by `maxTurnRate` when that is set) - or none with the body catching up
// (`catchUp`: the view turns as the mouse does and the body follows it), moving, or with no Turn Threshold.
float FirstPersonBodyStandingYawLimit(bool catchUp, bool still, float turnThreshold, float turnInPlaceRate, float maxTurnRate);
// A world velocity in the frame of a body at heading `yaw`: x = to its right, y = forward.
glm::vec2 FirstPersonBodyLocalMove(const glm::vec3& worldVelocity, float yaw);
// The eye in model space: the head's standing position, plus `bob` of the head's motion away
// from it, plus `offset` given in the body's frame (x right, y up, z forward).
// How far the pelvis moves (metres, + up) to put the feet on ground `offL` / `offR` above the
// capsule's: down to the lower foot (at most `maxDrop`), up a little (`maxRaise`) when both are higher.
// How far into the look-down push the view is: 0 until it pitches `startDegrees` below level, 1 straight
// down, rising as a sine between (fast at first, like a head pitching forward). `pitchRadians` is + up.
float FirstPersonBodyLookDown(float pitchRadians, float startDegrees);
// The turn (model space) that brings the body's shoulder line `bodyAcross` (right to left upper arm) onto
// the arms rig's `rigAcross`, `weight` of the way (0..1). Identity when either is degenerate.
glm::quat FirstPersonBodyShoulderLineTurn(const glm::vec3& bodyAcross, const glm::vec3& rigAcross, float weight);
// The rig's shoulder line `rigAcross` (model space, +Y up) with its tilt out of the horizontal taken only by
// `tilt` (0..1, the rest the body's own `bodyAcross` tilt); its heading (the blade) and length are kept.
glm::vec3 FirstPersonBodyShoulderLineTilt(const glm::vec3& bodyAcross, const glm::vec3& rigAcross, float tilt);
// How much of Armed Eye Offset applies at view pitch `pitchRadians` (+ = up): all of it within 25 degrees of
// level, none from 60 degrees up or down, eased between.
float FirstPersonBodyArmedEyeLift(float pitchRadians);
// The share of the view's pitch the spine takes: Spine Aim looking up, Spine Aim Down looking down.
float FirstPersonBodySpineAim(float pitchRadians, float spineAim, float spineAimDown);
// The spine's aim with the chest's pitch capped at `maxRadians` (eased in; 0 = no cap), by `weight` (the unarmed share).
float FirstPersonBodyCappedSpineAim(float pitchRadians, float spineAim, float maxRadians, float weight);
// Motion matching: the share of Spine Aim kept at capsule speed `speed` (m/s) - 1 up to `from`, eased to 0 at `to`.
float FirstPersonBodyMmAimFade(float speed, float from, float to);
// Arm Steadiness's hold on a shoulder, `trail` (m) being how far the steadied shoulder is from the pose's: exact up to
// `knee` (Arm Steady Max), then eased toward twice it (tanh, the slope still 1 at the knee) - not cut off there. A hard
// cut at the knee let every step's sway past it through in full, the jog's at a kink each time. 0 = no hold.
glm::vec3 FirstPersonBodySteadyHold(const glm::vec3& trail, float knee);
// How far segment `a`-`b` must move along unit `dir` for every one of `points` to be at least `clearance` from it:
// the first of 0, `step`, 2 `step` ... that clears, and `maxPush` when none up to it does. 0 when already clear.
float FirstPersonBodyClearPush(const std::vector<glm::vec3>& points, const glm::vec3& a, const glm::vec3& b, const glm::vec3& dir,
                               float clearance, float maxPush, float step);
// The hand anchor's share for something `distance` off the gun's box: 0 within `nearDist`, 1 from `farDist`, smoothstep between.
float FirstPersonAnchorWeight(float distance, float nearDist, float farDist);
// `m` (any frame, scale kept) moved `weight` of the way by the rigid world move `move`: its origin along the straight line,
// its turn by slerp. 0 = `m`, 1 = `move` * `m`.
glm::mat4 FirstPersonPartialMove(const glm::mat4& move, const glm::mat4& m, float weight);
// Third Person Bore On View: `move` (a rigid world move) with `weight` of its turn taken back out about `pivot`, where
// `pivot` still goes as `move` takes it. 1 = a pure carry of the pivot; 0 = `move` itself.
glm::mat4 FirstPersonBodyBoreOnView(const glm::mat4& move, const glm::vec3& pivot, float weight);
// Grip Inset's direction: the way `rig`'s hand on `side` (0 left, 1 right) closes, world - from its knuckle toward its
// curled middle fingertip, across the hand's length. Zero when the rig has no such bones or the hand is open.
glm::vec3 FirstPersonBodyPalmDirection(const Model& rig, const glm::mat4& rigWorld, int side);
// Finger Curl Extra: every finger joint of `m` (index / middle / ring / pinky 01-03, not the thumb) turned `degrees`
// further about the axis it has already turned on from its rest - the way the grip closes it.
void FirstPersonBodyCurlFingers(const Model& m, std::vector<LocalTRS>& pose, float degrees);
// The arms rig's arm shapes onto `pose` (rotations of every linked node under the clavicles, the body keeping its bone
// lengths), by `weight`; the clavicles by `weight * clavicleWeight`. What the player's arms take before reaching the
// rig's hands. `links`: the body / rig node pairs (FirstPersonBodyArmShapeLinksFrom), worked out once.
void FirstPersonBodyCopyArmShape(const std::vector<FirstPersonArmShapeLink>& links, const Model& rig, float weight,
                                 std::vector<LocalTRS>& pose, float clavicleWeight);
// The arm solve's steps (FirstPersonBody::LateUpdate), kept as free functions for reuse; where callers differ, the
// difference is a parameter.
// Frame-rate independent approach toward a target over `seconds`: the share of the way to go this step. 1 (a snap) at
// `snapBelow` seconds or less.
float FirstPersonBodyFollow(float dt, float seconds, float snapBelow = 1e-4f);
float FirstPersonBodySmoothStep(float t);         // 3t^2 - 2t^3 on [0, 1]
float FirstPersonBodyInverseSmoothStep(float s);  // the t whose smoothstep is s
// One step of the body's linear progress onto a drawn gun (`armed`) or off a holstered one, over `seconds` each way.
float FirstPersonBodyStepArmsDrawIn(float in, bool armed, float dt, float seconds);
// A rotation's angle, radians (0..pi).
float FirstPersonBodyAngleOf(const glm::quat& q);
// The collarbone turned about its inner end so the upper arm heads for `want` (model space), by at most `maxAngle` -
// never slid, which stretched the skin between neck and shoulder. Returns the turn made (model space).
glm::quat FirstPersonBodyTurnClavicle(std::vector<LocalTRS>& pose, const std::vector<int>& parents, std::vector<glm::mat4>& globals,
                                      int clav, int upper, const glm::vec3& want, float maxAngle);
// Reach Lean: the turn (model space) the chest at node `chest` takes toward the hand furthest out of reach once its
// collarbone has turned all it may (`shoulderMax`), at most `leanMax`, `weight` of it. Per side the arm's nodes (-1 none),
// whether it holds the gun and the hand's target (world, `toModel` into model space). False when no hand is out of reach.
bool FirstPersonBodyReachLean(const std::vector<glm::mat4>& globals, const int (&upper)[2], const int (&lower)[2], const int (&hand)[2],
                              const int (&clav)[2], const bool (&haveHand)[2], const glm::vec3 (&handPos)[2], const glm::mat4& toModel,
                              int chest, float shoulderMax, float leanMax, float weight, glm::quat& turn);
// The arms rig's shoulders off its camera bone (the upper arms' and the camera bone's model-space nodes, the rig's world
// transform), in the view's frame (x right, y up, z forward).
glm::vec3 FirstPersonBodyRigEyeToShoulders(const glm::mat4& rigWorld, const glm::mat4& upperL, const glm::mat4& upperR,
                                           const glm::mat4& cameraBone, const Camera& cam);
// Seconds the eye's anchor (the shoulders armed, the head unarmed) takes to follow the clips': the one smoothing on it.
// The walk's sway and bob stay out of the view (the bob is the procedural camera's); a crouch, a stop's lean come through.
constexpr float kFirstPersonEyeFollowSeconds = 0.5f;
// The shoulders (or head) the eye hangs off (model space), a step on: `eased` follows the clips' `animated` over
// kFirstPersonEyeFollowSeconds and never trails them by more than `eyeSlack` - pulled back in over `slackSeconds`, or
// snapped there at 0 (the arms' reach: past it a hand comes off the gun). `have` false starts it on `animated`.
void FirstPersonBodyFollowShoulders(glm::vec3& eased, bool& have, const glm::vec3& animated, float eyeSlack, float slackSeconds, float dt);
// Armed Eye Offset (the body's frame: x right, y up, z forward) in model space, by how much of it applies at `pitchRadians`.
glm::vec3 FirstPersonBodyArmedEyeOffset(const glm::vec3& offset, float pitchRadians);
// FirstPersonBodyArmShapeLinks' core, by node index: `rigOf(i)` is body node i's counterpart in the rig (-1 none),
// `clavicles` the body's two collarbone nodes (-1 none). The nodes under a clavicle (parents come first), in order.
void FirstPersonBodyArmShapeLinksFrom(int count, const std::vector<int>& parents, const int (&clavicles)[2],
                                      const std::function<int(int)>& rigOf, std::vector<FirstPersonArmShapeLink>& out);
float FirstPersonBodyFootPelvis(float offL, float offR, float maxDrop, float maxRaise);
// One step of the body's height spring: critically damped toward `target`, fed its rate `targetRate` (so a steady
// ramp is followed without lag); `lag` seconds is how softly it takes a jump.
void FirstPersonBodyStepSpring(float& value, float& velocity, float target, float targetRate, float lag, float dt);
// The ground as a ramp: `heights` sampled evenly along a window of `span` metres (centre to centre), the travel's
// way. The mean is the ramp's height at the middle; a least-squares fit, its slope (rise per metre).
void FirstPersonBodyGroundRamp(const float* heights, int count, float span, float& height, float& slope);
glm::vec3 FirstPersonBodyEye(const glm::vec3& restHead, const glm::vec3& head, float bob, const glm::vec3& offset);
// A piece's Near Hide: the body's, and for clothing at least Clothing Near Hide.
float FirstPersonBodyPieceNearHide(float nearHide, float clothingNearHide, bool clothing);
// Whether world point `p` is inside the near-eye hide (as ModelFragment.glsl tests it): within `radius` of
// `eye`, stretched to `width` along `right` (a unit vector, the view's flat right). width <= 0: a sphere.
bool FirstPersonBodyNearHidden(const glm::vec3& p, const glm::vec3& eye, const glm::vec3& right, float radius, float width);
// A clothing piece's vertices around the neck in its bind pose (model space): at or above the shoulder
// joints less `drop`, between them (a little past, for the shoulder tops) and within 30 cm of the neck
// front to back. 1 = hide. Empty when `drop` < 0 or the shoulders are degenerate.
std::vector<std::uint8_t> FirstPersonBodyCollarVertices(const std::vector<glm::vec3>& bindPositions, const glm::vec3& neck,
                                                        const glm::vec3& shoulderL, const glm::vec3& shoulderR, float drop);
