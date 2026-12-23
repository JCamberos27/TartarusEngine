#pragma once
// The Play-mode player's body: Quantum, posed every frame by the animation runtime (AnimCharacter) from what the player
// does, standing at the capsule's feet facing Player::FacingYaw.
//
// Per frame, after Player::Update:
//   the player's move -> AnimParams (speed and the input as gait coordinates from the clips' measured speeds) ->
//   the graph (project/animations/graphs/quantum_armed.graph.json) -> foot grounding on the ground under it (the
//   terrain grid, else a physics ray) with foot locks in contact windows -> the gun's hands -> helper bones -> the
//   skinned body, and the gun (ThirdPersonWeapon) placed on it.
// The gun picks the locomotion set: holstered, the unarmed (Mobility) loops with the gun on the back; drawn, the Rifle
// pack's relaxed loops (the gun low, the body turning to the move), or its aim loops (the gun up, the facing on the
// camera, strafing; no run) while Aim is held, for a moment after a shot, and first person unless sprinting. Each set
// has its own measured speeds (Player::Gaits is the one in use). Holstering hands back to the unarmed graph because
// the Rifle pack's relaxed loops all carry the gun in the hands: there is no rifle-on-the-back locomotion to play.
// While an authored clip with root motion plays (a start, stop, pivot or turn in place) the body hands the player that
// clip's motion for the next frame (Player::BodyMotion), so the capsule goes where the clip goes; the loops move by the
// player's own speed, the gaits' measured ones (Player::Gaits).
//
// First person is this one body. The camera is at its eyes (Player::HeadEyeOffset, smoothed; the rig sweeps the way
// there): the chest leans only part way with the view (FirstPersonChestPitch*) and the neck and head look the rest, so
// looking down the eyes come out over the chest. Armed, its arms take the first-person rig's (the same skeleton): each
// arm bone turned to the rig's and the hands IK'd onto the rig's hands from the body's own shoulders (the clavicles and
// then the chest reaching when the rig's hands are farther), so the first-person gun sits in the body's hands; the
// third-person gun's aim, actions and recoil stay off the body. Only the head and neck are hidden from the camera
// (collapsed onto the neck's base); the shadows keep everything.
//
// Without the body's assets (CI) Start fails quietly and the player stays the bodiless walker.
#include "Animation/AnimCharacter.h"
#include "Animation/LibraryClips.h"
#include "Animation/LocomotionGaits.h"
#include "Game/Weapons/ThirdPersonWeapon.h"

#include <entt/entt.hpp>
#include <glm/glm.hpp>

#include <functional>
#include <memory>
#include <string>
#include <vector>

class AssetLibrary;
class FirstPersonWeapon;
class Model;
class Player;
class World;

class PlayerBody {
public:
    // Project-relative assets.
    // Quantum dressed from his own modular clothes: the leather jacket (over a black tee), classic black pants and shoes,
    // and the Crime balaclava, merged on his skeleton with only the head and hands of the body (one skinned model, one
    // skinning pass). Built by tools/assets/build_quantum_kit.py; the bare body is Models/European/Quantum_Body_Full.fbx.
    static constexpr const char* kBody = "assets/Characters/Quantum/Models/Outfits/Quantum_LeatherJacket_Balaclava.fbx";
    static constexpr const char* kHelpers = "assets/Characters/Quantum/Rig/Quantum_Body.helpers.json";
    static constexpr const char* kManifest = "animations/library.manifest.json";
    static constexpr const char* kGraph = "animations/graphs/quantum_armed.graph.json";

    // Loads the body, the clip library and the graph, spawns the body in `world` and hands the player its gaits. False
    // (nothing changed) when an asset is missing or doesn't bind; `why` says which.
    bool Start(World& world, AssetLibrary& assets, Player& player, std::string* why = nullptr);
    // Forgets the body (Play's snapshot restore removes its entity) and gives the player back its own speeds.
    void Stop(Player& player);
    // The guns the body carries: one in hand (driven by the weapon's gameplay), the others on their holster slots.
    static constexpr int kGunSlots = 4;
    static constexpr float kSlingLayer = 0.05f; // a secondary slung over a primary: this far out from it
    // A gun on the body (after Start) in `slot`: its model, the third-person clips measured. False (that slot stays
    // empty) when the weapon's assets are missing; `why` says which. A slot other than the one in hand starts stowed.
    bool Arm(World& world, AssetLibrary& assets, const WeaponDefinition& weapon, std::string* why = nullptr, int slot = 0,
             const WeaponHandGrip* grip = nullptr);
    bool Armed(int slot) const { return slot >= 0 && slot < kGunSlots && m_Guns[slot].Spawned(); }
    // Which slot the weapon's gameplay drives (a weapon switch, once the old gun is holstered): the other goes to its
    // holster slot and stays there.
    void SetGunInHand(int slot);
    // The first-person gun's view-model FOV stretch (FirstPersonWeapon::SetViewModelScale) on the arms holding it.
    void SetViewModelScale(float scale);
    int GunInHand() const { return m_Hand; }
    // The weapon's state this frame: its gameplay (stepped already) and what the crosshair is on.
    struct WeaponFrame {
        const WeaponController* Controller = nullptr;
        glm::vec3 AimPoint{0.0f};
        glm::vec3 AimFrom{0.0f}; // the crosshair ray's start
        glm::vec3 AimDir{0.0f};  // and its direction
        const FirstPersonWeapon* FirstPersonArms = nullptr; // first person, one body: the rig whose arms the body takes
        bool FireWanted = false; // the trigger pulled (or a press held back: FireHold): the gun comes up to the aim point
    };
    // Third person, the gun in hand and nothing playing but an aimable action, and its bore not yet within
    // kFireOnTargetDegrees of the aim point: the trigger waits (FirstPersonWeapon::Frame::HoldFire) as the gun comes up.
    bool FireHold(const Player& player, const WeaponController* controller);
    static constexpr float kFireOnTargetDegrees = 6.0f;
    static constexpr float kFireSettledDegrees = 3.0f;
    // The gun in hand where the body last held it in its own hands (not the first-person rig's), moved with the body to
    // where the player is now: where a gun coming into first person starts from. False when it isn't in hand.
    bool HandGunWorldNow(const Player& player, glm::mat4& out) const;
    // Switching views with the gun in both hands: where it rides the right hand this frame (false otherwise).
    bool GripGunWorld(glm::mat4& out) const { if (m_GripGunLive) out = m_GripGunWorld; return m_GripGunLive; }
    float TakenArmsWeight() const { return m_TakenHeld ? m_TakenWeight : 0.0f; } // the hand-over's (linear) weight
    void Update(World& world, Player& player, float dt, const WeaponFrame* weapon = nullptr);
    // One body: where the first-person rig's hip hold must move (FirstPersonWeapon::ChestAnchor) so its shoulders hang
    // from this body's chest, smoothed; used for the next frame's rig.
    const glm::vec3& FirstPersonChestAnchor() const { return m_ChestAnchor; }
    // How far each heel (left, right) is up over its ball against their rest heights (mm; + on the toes): as drawn, or
    // as the clips had it (before the feet were grounded). Zero without a body.
    glm::vec2 HeelLiftMm(bool asAnimated) const;
    // The soles against the floor, from the skinned mesh itself (each foot's vertices, as drawn): the lowest point of the
    // rear third (the heel) and of the front third (the toes), mm over the ground under each (terrain or a physics ray
    // down, as the foot IK probes it). x / y the left heel / toes, z / w the right's. A foot flat on the floor reads
    // about the same at both ends; on tiptoe the heel is well up.
    glm::vec4 SoleHeightsMm() const;
    // ... the same at bind, standing on model y = 0: whether the mesh's own feet are flat (the reference).
    glm::vec4 BindSoleHeightsMm() const { return m_BindSole; }
    const ThirdPersonWeapon& Gun() const { return m_Guns[m_Hand]; }
    const ThirdPersonWeapon& GunInSlot(int slot) const { return m_Guns[slot]; }
    // The attachment fitted to slot `slot`'s gun (the first-person gun's, as ThirdPersonWeapon::Fitted).
    void SetFitted(int slot, int fitted) {
        if (slot >= 0 && slot < kGunSlots) m_Guns[slot].Fitted = fitted;
    }
    bool AimStance() const { return m_AimStance; }
    bool RelaxedIdle() const { return m_RelaxedIdle; }
    // The body's model -> world as last posed (where its root was put this frame).
    const glm::mat4& ModelToWorld() const { return m_ToWorld; }
    // The gun's muzzle in the world (where the shot leaves from in both views). False without a gun.
    bool MuzzleWorld(glm::mat4& out) const { return m_Active && Gun().MuzzleWorld(out); }
    bool Active() const { return m_Active; }

    // The debug panel (F7 in Play): state per layer, blend weights, clip vs capsule speed, foot contacts and locks, the
    // slide meters.
    bool DebugOpen = false;
    void DrawDebugPanel();

    // One body in first person: the body wears the first-person rig's arms (off: the rig draws its own arms mesh).
    bool WearsFirstPersonArms = true;
    // What first person draws of the arms (TARTARUS_FP_ARMS_VIEW): the body's (Body), the rig's own with the body's off
    // the camera (Rig: the reference), or both. Everything else (camera, gun, the body's pose) is the same in all three.
    enum class ArmsViewMode { Body, Rig, Both };
    ArmsViewMode ArmsView = ArmsViewMode::Body;
    // First person: how far the body's aim may pitch the chest (degrees, + up); the neck and head look the rest of the way.
    // Down to -20 (the aim poses bend it as third person aimed), the head bows the rest: looking all the way down the
    // shorts, a leg and the feet are in the frame (swept, harness "look down": -25 loses the shorts, -30 and past put the
    // knees under the frame's bottom, -89 showed only the toes; -8 left the belly in the way and the body standing still
    // while the view turned). The gun covers the right leg at any bend: it hangs from the camera.
    float FirstPersonChestPitchDown = -20.0f;
    float FirstPersonChestPitchUp = 89.0f;
    // First person: the upper body stands up to at most this forward lean (degrees, the spine's base to the head) plus
    // the view's pitch down (looking down it bends down with it), and never leans for the reach to the rig's arms. The
    // aimed stance first person plays moving and in the sights leans 22-29 degrees: kept, the eye sat 15 cm lower
    // walking or aiming than standing (the view dipped at every start). Eased in and out over UprightFadeTime (s) as the
    // view goes in and out of the head. Negative: off.
    float FirstPersonUprightLean = 5.0f;
    // First person standing still (not aiming, not just fired): the relaxed rifle idle, not the aimed one (a crouched
    // combat stance). The chest still turns to the view; moving plays the aimed set as before.
    bool FirstPersonRelaxedIdle = true;
    float UprightFadeTime = 0.25f;
    // Third person on the ground: the body leans into its acceleration (Anim::AnimFrameInput::Lean), as a runner leans
    // into a start, back against a stop and into a turn: atan(a / g) x the gain, capped (degrees). The stop clips lean
    // back on their own (they now play their whole brake), so braking takes a smaller share. Followed with a critically
    // damped spring of LeanHalflife (s): the mover's frame-to-frame acceleration is noisy. Aiming x LeanAimScale,
    // crouched x LeanCrouchScale; none in the air or first person (the camera is in the head).
    float LeanForwardGain = 0.25f, LeanForwardMaxDegrees = 10.0f;
    float LeanBrakeGain = 0.1f, LeanBrakeMaxDegrees = 4.0f;
    float LeanSideGain = 0.3f, LeanSideMaxDegrees = 12.0f;
    float LeanHalflife = 0.12f;
    float LeanAimScale = 0.4f, LeanCrouchScale = 0.6f;
    float LeanPelvisShare = 0.65f;
    // Standing still (grounded, not crouched): the idles' raised heels (the aimed idle's back heel 4 cm up: on tiptoe)
    // planted flat by the foot IK, eased in and out over HeelPlantFadeTime (s) as the body stops and starts. A foot that
    // steps (turning in place) is left alone while its ball is up.
    bool PlantHeelsStanding = true;
    float HeelPlantFadeTime = 0.3f;
    float HeelPlantMaxSpeed = 0.3f; // m/s
    bool SoleContactMoving = true;  // the soles kept on the ground in each step too (not crouched)
    // The camera's way to the body's eyes: the smoothing's time constants (s; across, and up and down) and the farthest
    // the eyes may be from the capsule's pivot (m).
    float EyeFollowTime = 0.06f;
    float EyeFollowTimeVertical = 0.15f;
    float EyeMaxOffset = 1.5f; // a guard only: the camera rig sweeps a sphere from the pivot to the eyes (walls)
    // The rig's shoulders against the body's at hip, level, in the view's yaw frame (m; x right, y up, z forward): the
    // view model's own framing, kept (measured: the body's shoulders 10.5 cm left of, 5 cm under and 1.4 cm behind the
    // rig's). The anchor carries the rest, so the rig no longer swings its shoulders about the eye. FollowTime: s.
    glm::vec3 FirstPersonAnchorFraming{-0.105f, -0.052f, -0.014f};
    float FirstPersonAnchorFollowTime = 0.08f;
    // How much of that the view model takes (0: the hip hold is fixed to the camera, as the clips were authored, and the
    // body's arms reach for it; 1: it hangs from the body's chest, which doesn't turn or pitch with the view as fast or as
    // far, so the arms swung about the screen as the mouse moved).
    float FirstPersonAnchorWeight = 0.0f;
    // The other way round: the body's chest twists and leans (spine_01..05) toward the rig's shoulders, up to this many
    // degrees, before its arms reach for the rig's hands (Anim::TakenArms::FollowShoulderDegrees; 0: off).
    float FirstPersonFollowShoulderDegrees = 30.0f;
    // In the sights (by the first-person gun's aim weight; the hip by 1 - it): the body's shoulders held against the rig
    // where they stand when standing still (Anim::TakenArms::ShoulderHold), so the forearms keep still with the hands and
    // the gun as the walk, a strafe or a turn moves the chest. Max: how far an upper arm's joint may be moved for it. At
    // the hip too: turning hard or looking up, the shoulders go with the gun, so a long gun's fore hand stays on it.
    float FirstPersonShoulderHoldAim = 1.0f;
    float FirstPersonShoulderHoldHip = 1.0f;
    float FirstPersonShoulderHoldMax = 0.16f; // m
    // A hand the arm still can't reach (a long gun's fore hand, looking up): its shoulder moved toward it, at most (m).
    float FirstPersonReachShiftMax = 0.08f;
    // Where the eyes are, from the head joint, in the body's model frame at bind (y up, +z forward); measured off the
    // mesh (the eyes' centre is 7 cm over the joint and 8 cm in front of it).
    glm::vec3 EyeFromHeadAtBind{0.0f, 0.069f, 0.078f};
    // The right shoulder pocket (where a long gun's butt sits: the hollow inside the deltoid, under the collarbone) from
    // the right shoulder joint at bind (m): in toward the chest, up, forward (to the skin, and 1 cm for the jacket).
    // Measured on Quantum_Body_Full, 12 cm out from the sternum (where the user marked it on the body).
    glm::vec3 PocketFromShoulderAtBind{0.07f, -0.046f, 0.124f}; // (z: a fallback; the mesh's surface sets it)
    float PocketProbeRadius = 0.03f; // the surface in front of the pocket: the mesh's points within this of its line
    float HipRecoilCut = 0.5f;       // of the recoil layer taken off for a hip shot (ThirdPersonWeapon::HipAimWeight)
    float PocketCarryClearance = -0.03f; // at the hip (the carry's own; PocketClearance is the aim stance's)
    float PocketClearance = -0.06f;  // the butt at most this far off that surface (negative: pressed into it; the jacket's leather gives)
    // The aiming eye (the right) from the eyes' centre, toward the right shoulder (m): the one the cheek weld puts on the sights.
    float AimingEyeFromCentre = 0.032f;

    // Footsteps: every footstep event the graph fires, with the foot (0 left, 1 right) and where it is in the world.
    std::function<void(int foot, const glm::vec3& world)> OnFootstep;
    bool LogFootsteps = false;
    int FootstepCount = 0;

    // Plant slide, cm/s, over frames a foot is in its clip's contact window on the ground, at the point bearing its
    // weight (the lower of ankle and ball over their rest heights): the body as drawn (foot locks and IK on) and the
    // animation as played (before IK). Flat: ground under 4 degrees; slope: over 8.
    struct SlideMeter {
        double Sum = 0.0;
        int Frames = 0;
        float Max = 0.0f;
        void Add(float v) { Sum += v; ++Frames; Max = v > Max ? v : Max; }
        float Mean() const { return Frames ? (float)(Sum / Frames) : 0.0f; }
    };
    SlideMeter Slide[2], RawSlide[2]; // [0] flat, [1] slope
    void ResetMeters();
    // This frame's slide of a foot (as drawn), cm/s, at the point bearing its weight (the lower of ankle and ball); -1
    // when the foot wasn't planted this frame and the last. The ankle's and the ball's own, the same way.
    float LastSlide(int foot) const { return m_Measured[foot] ? m_LastSlide[foot] : -1.0f; }
    float LastAnkleSlide(int foot) const { return m_Measured[foot] ? m_LastAnkleSlide[foot] : -1.0f; }
    float LastBallSlide(int foot) const { return m_Measured[foot] ? m_LastBallSlide[foot] : -1.0f; }

    // Read-only views for tests and the harness.
    const Anim::AnimCharacter* Character() const { return m_Character.get(); }
    int BoneIndex(const std::string& name) const { return m_Skel.Find(name); } // -1: no such bone
    const Model* BodyModel() const { return m_Body.get(); } // the shown body (the capture harness's contact dump)
    const Anim::LocomotionGaits& Gaits() const { return m_Gaits; }            // unarmed
    const Anim::LocomotionGaits& RifleGaits(bool aim) const { return aim ? m_AimGaits : m_RifleGaits; }
    const Anim::LibraryClipProvider& Clips() const { return m_Clips; }
    std::string LeadClipName() const;
    // The legs' stride, from the leading locomotion clip's foot landings (ClipMeta::StridePhaseAt): 0..1, 0 the right
    // foot landing and 0.5 the left's; -1 when it has none (standing, airborne, a clip without landings). As of the last
    // Update. The rate: strides per second, smoothed (0 without a phase).
    float StridePhase() const { return m_StridePhase; }
    float StrideRate() const { return m_StrideRate; }
    const Anim::AnimParams& LastParams() const { return m_LastParams; } // what the graph read last frame
    std::string StateName() const;
    entt::entity Entity() const { return m_Entity; }
    // The in-place loops' travel measured from their feet, against the direction their blend-space sample says.
    struct TravelCheck {
        std::string Clip;
        float Labelled = 0.0f, Measured = 0.0f, Speed = 0.0f;
        bool Ok = true;
    };
    const std::vector<TravelCheck>& TravelChecks() const { return m_Travel; }

private:
    std::string IdOf(const Anim::ClipSource* c) const;

    bool m_Active = false;
    std::shared_ptr<Model> m_Body;
    entt::entity m_Entity = entt::null;
    Anim::Skeleton m_Skel;
    Anim::AnimGraphDef m_Graph;
    Anim::LibraryClipProvider m_Clips;
    Anim::HelperBoneSolver m_Helpers;
    Anim::LocomotionGaits m_Gaits, m_RifleGaits, m_AimGaits;
    ThirdPersonWeapon m_Guns[kGunSlots];
    int m_Hand = 0;
    glm::mat4 m_ToWorld{1.0f};
    ThirdPersonWeapon& HandGun() { return m_Guns[m_Hand]; }
    int m_ActionLayer = -1;
    int m_RecoilLayer = -1;
    int m_HoldLayer = -1; // "holdOnHand": a gun's own hip idle, the gun on the right hand by its weight
    bool m_AimStance = false;
    bool m_RelaxedIdle = false; // first person standing still: the relaxed idle under the aimed chest
    std::unique_ptr<Anim::AnimCharacter> m_Character;
    std::vector<TravelCheck> m_Travel;
    int m_HidingUpper = 0; // 0 nothing, 1 the head, 2 the head and arms
    bool m_ArmsViewModel = false; // the arms draw in the first-person gun's view-model depth
    // One body's hand-over: the taken arms' weight (linear; eased as applied), and whether m_Taken holds a pose to ease
    // out of (the rig's last, in the body's frame, kept once the rig stops showing: a holster put away, the view out).
    float m_TakenWeight = 0.0f;
    bool m_TakenHeld = false;
    // The gun in hand as the body itself last held it (body frame; HandGunWorldNow).
    glm::mat4 m_HandGunInBody{1.0f};
    bool m_HandGunHeld = false;
    glm::mat4 m_RigGunInBody{1.0f}; // the first-person rig's gun as last shown, in the body's frame (eased out of)
    // The body's own grip in third person, in the right hand's frame: the left hand and the gun (kept while the hands hold
    // it there); easing between the two views both ride the right hand, blended to the rig's grip by the arms' weight.
    bool m_TpGripValid = false;
    glm::mat4 m_TpLeftInRight{1.0f}, m_TpGunInRight{1.0f};
    bool m_KeepGrip = false, m_GripGunLive = false;
    glm::mat4 m_GunInRight{1.0f}, m_GripGunWorld{1.0f};
    float m_AirTime = 0.0f;
    bool m_Jumping = false; // from a jump's take-off until the feet are down
    // The camera's eyes: in the head bone's frame, and their offset from the pivot as last smoothed (world).
    int m_HeadBone = -1;
    glm::vec3 m_EyeInHead{0.0f};
    glm::vec3 m_AimEyeInHead{0.0f}; // the right eye, in the head bone's frame
    int m_PocketBone = -1;          // clavicle_r: the shoulder pocket rides it
    glm::vec3 m_PocketInBone{0.0f}; // the pocket in its frame
    int m_PocketArmBone = -1;       // upperarm_r: the pocket rides it in part
    glm::vec3 m_PocketInArm{0.0f};
    glm::vec3 m_PocketCarryInBone{0.0f}, m_PocketCarryInArm{0.0f}; // the hip carry's pocket (PocketCarryClearance)
    Anim::TorsoPoints m_TorsoGuard; // the torso's surface, for keeping a held gun out of it (AnimFrameInput::GuardTorso)
    Anim::TorsoPoints m_ArmGuard;   // the right arm's, for keeping the gun's arm off it (AnimFrameInput::GuardArm)
    glm::vec3 m_EyeOffset{0.0f};
    bool m_HaveEye = false;
    // Taken arms: the body's arm bones matched by name to a first-person rig's (built once per rig model).
    struct ArmLink {
        int BodyNode = -1, FpNode = -1, FpBone = -1;
        glm::mat4 BodyBind{1.0f}; // the body bone's bind global (the inverse of its inverse bind)
    };
    struct ArmMap {
        const Model* Fp = nullptr;
        std::vector<ArmLink> Side[2];
        int Clavicle[2] = {-1, -1}, Upper[2] = {-1, -1}, Lower[2] = {-1, -1}, Hand[2] = {-1, -1};
        bool Valid = false;
    } m_ArmMap;
    glm::vec3 m_ChestAnchor{0.0f};
    float m_Upright = 0.0f; // FirstPersonUprightLean's weight now (0 third person .. 1 first)
    float m_SoleContact = 0.0f; // SoleContactMoving's weight now
    float m_HeelPlant = 0.0f; // the heel plant's weight now (0 moving .. 1 standing)
    float m_HoldLastYaw = 0.0f; // the view's yaw last frame (the shoulder hold learns its stance not turning)
    float m_ReachLean = 0.0f; // the arms' reach's lean of the upper body, smoothed (degrees; the upright allows for it)
    Anim::TakenArms m_Taken;
    void MapArms(const Model& fp);
    float m_LastDirection = 0.0f; // the move direction while it moved (held through a stop)
    // The heading the armed blend spaces are given: followed, not snapped (see Update).
    static constexpr float kDirSmoothSlow = 0.15f; // s, the follow's smooth time near standing (a reversal sweeps ~0.4 s)
    static constexpr float kDirSmoothFast = 0.08f; // s, at kDirFastSpeed and over
    static constexpr float kDirFastSpeed = 2.5f;   // m/s
    static constexpr float kDirSnapStill = 0.25f;  // s standing before a start takes its heading at once
    float m_DirNow = 0.0f, m_DirRate = 0.0f, m_DirStill = 0.0f; // degrees, degrees/s, s
    bool m_DirLive = false;
    // The locomotion lean (LocomotionLean): last step's horizontal velocity, and the lean (model x / z, radians) and its
    // rate, a critically damped follow of what the acceleration asks.
    glm::vec3 m_LeanPrevVel{0.0f};
    bool m_LeanHaveVel = false;
    glm::vec2 m_Lean{0.0f}, m_LeanRate{0.0f}, m_LeanGoal{0.0f};
    struct PendingStep {
        int Foot = 0;
    };
    std::vector<PendingStep> m_Steps;
    int m_FootBone[2] = {-1, -1}, m_BallBone[2] = {-1, -1};
    glm::vec3 m_LastFoot[2]{}, m_LastRaw[2]{};
    bool m_HaveLast = false;
    bool m_Measured[2] = {false, false};
    glm::vec3 m_LastCapsule{0.0f};
    glm::vec3 m_PrevCapsule{0.0f};
    bool m_HaveCapsule = false;
    glm::vec3 m_LastAnkle[2]{}, m_LastBall[2]{};
    float m_LastAnkleSlide[2] = {0.0f, 0.0f}, m_LastBallSlide[2] = {0.0f, 0.0f};
    float m_AnkleRest[2] = {0.0f, 0.0f}, m_BallRest[2] = {0.0f, 0.0f};
    struct SoleVertex {
        glm::vec3 P{0.0f};
        int Node[4] = {-1, -1, -1, -1};
        glm::mat4 InvBind[4];
        float W[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    };
    std::vector<SoleVertex> m_Sole[2];
    glm::vec4 m_BindSole{0.0f};
    std::shared_ptr<const struct TerrainGrid> m_SoleGrid; // the ground the sole meter probes (last frame's terrain)
    glm::vec3 m_SoleGridOrigin{0.0f};
    // floorY: one flat floor (bind); ground: probe under each heel and toe instead (when given).
    glm::vec4 SoleHeights(const std::vector<glm::mat4>& globals, const glm::mat4& toWorld, float floorY,
                          const Anim::IK::GroundQuery* ground) const;
    bool m_OnBall[2] = {false, false}; // the drawn foot's weight is on its ball (the heel is up)
    bool m_WasContact[2] = {false, false};
    float m_GroundSlopeDeg = 0.0f;
    float m_LastSlide[2] = {0.0f, 0.0f}, m_LastRawSlide[2] = {0.0f, 0.0f};
    Anim::AnimParams m_LastParams;
    float m_CapsuleSpeed = 0.0f, m_ClipSpeed = 0.0f;
    float m_StridePhase = -1.0f, m_StrideRate = 0.0f;
    bool m_RootMotion = false;
    std::vector<glm::mat4> m_Scratch;
    Anim::Pose m_RawPose;
};
