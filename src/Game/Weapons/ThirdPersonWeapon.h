#pragma once
// The gun on the third-person body: the weapon model the first-person rig holds, hung off the body's ik_hand_gun
// (thirdPerson.attach; the graph carries that bone with the right hand) or the holster on its back (thirdPerson.holster),
// posed by the weapon rig's own clips on the action timeline (the bolt, the magazine), so both views show one gun.
//
// Per frame, before the body is posed (Drive):
//   the weapon's action -> the graph's action and its clip time: the action's third-person clip (standing or crouched,
//     as the body is now: the graph picks the same) warped onto the action's timeline (WeaponTimeWarp: its mag_out /
//     mag_in land on the timeline's). A third-person clipLength short of the clip's end (a draw's settle, a holster's
//     arm coming back) is the part warped; the rest plays at its own pace once the action is over, until anything else
//     starts. An action with no third-person clip (inspect) leaves the body holding the gun as it was.
//   the shots -> the recoil clip: one round kicks FireSingle from its start; rounds coming at the auto cadence run
//     FireContinuous at the rate that puts its kicks on the rounds (its own spacing measured: 4 kicks in 0.433 s); when
//     they stop, FireSingle's recovery from the kick.
//   the aim -> aimYaw / aimPitch: the way from the muzzle to what the crosshair is on, in the body's frame (the aim
//     offset's samples sit at the barrel angles their poses hold, so these put the barrel on it).
//   the hands: the right onto the gun's grip (where the aim poses hold it: the relaxed clips carry the gun 22 mm and 27
//     degrees off their hand), the left onto leftHandGrip, weighted by the third-person clip's own curve (measured at
//     Spawn: on while the hand is within 3 cm of the grip in the clip, off past 10 cm). During a reload the left hand
//     carries the magazine from mag_out; over the last 0.3 s before mag_in it is pulled onto the magazine's insert path
//     (the weapon rig's track, warped like the first-person clip), so the magazine seats where the weapon's own clip
//     seats it, at the timeline's mag_in.
// After (Place): the gun in the hand from the draw clip's grab to the holster clip's release, on the back otherwise
// (the swap eased over 0.15 s so the measured hand-to-holster mismatch never pops); the magazine on the left hand
// between mag_out and mag_in; the spare magazine (the first-person pouch's) hidden. First person the gun is off the
// camera but in the shadows (the body's chest is too), and its muzzle is still where the shot leaves from.
#include "ClipEventExtraction.h"
#include "WeaponActionTimeline.h"
#include "WeaponClip.h"
#include "WeaponAttachments.h"
#include "WeaponDefinition.h"
#include "WeaponHandGrip.h"
#include "WeaponTimeWarp.h"

#include "Animation/AnimCharacter.h"

#include <entt/entt.hpp>
#include <glm/glm.hpp>

#include <map>
#include <memory>
#include <string>
#include <vector>

class AssetLibrary;
class Model;
class World;
namespace Anim {
class LibraryClipProvider;
}

class ThirdPersonWeapon {
public:
    // A slung gun's layer: this far out from the back (another gun under it), eased; and what the gun is.
    void SetSlingLayer(float metres, float dt) { m_SlingLayer = metres; m_FrameDt = dt; }
    // The body's torso (its skin's points): the gun on its way between the hand and the back is kept out of it (null: not).
    void SetGuardTorso(const Anim::TorsoPoints* torso) { m_GuardTorso = torso; }
    const WeaponDefinition* Definition() const { return m_Def; }
    // Seconds after a shot the body stays in the aim stance (the gun up, the facing on the camera): through the pump and
    // a grace after it (at 1 s, a shot 1.1-1.4 s after the last dropped the gun to the carry and threw it straight back
    // up between the shots: the head 20 cm forward and back).
    static constexpr float kReadySeconds = 1.8f;
    // The aim stance's weights ease out (the gun lowered) over this, slower than they come in (kAimCorrectSeconds): the
    // graph's aim-out fades are the same (gen_armed_graph.py AIM_OUT).
    static constexpr float kAimOutSeconds = 0.35f;
    // The recoil clips: FireContinuous kicks 4 times in its 0.433 s loop, the first 0.03 s in; FireSingle kicks
    // 0.05 - 0.10 s in and has recovered by 1 s.
    static constexpr float kAutoClipKickSpacing = 0.4333f / 4.0f;
    static constexpr float kAutoClipFirstKick = 0.03f;
    static constexpr float kSingleClipSeconds = 1.0f;
    static constexpr float kSingleClipLead = 0.03f; // the single clip starts this far in, so its kick follows the round
    // Rounds closer than this many cycles apart are a burst (FireContinuous).
    static constexpr float kBurstCycles = 1.6f;
    static constexpr float kInsertSeconds = 0.3f; // the left hand on the magazine's insert path before mag_in
    static constexpr float kHandRate = 60.0f; // a leftHandOnGun clip's hand track, samples per second
    // The pump gate and the take's finger track softened in time at bake (samples at kHandRate): see the bake.
    static constexpr int kPumpWiden = 4, kPumpSoften = 6, kFingerSoften = 3;
    static constexpr float kLeftReachDegrees = 40.0f; // the support shoulder comes forward this far for a fore-end out of reach (25 left the 870 hand 8 mm short of the pump for 2 frames as the gun rose back to aim after a reload)
    static constexpr float kSwapSeconds = 0.15f;
    // The draw's end: the left hand onto the gun over this long, done kDrawGripEndLead before the clip lets go.
    static constexpr float kDrawGripSeconds = 0.35f, kDrawGripEndLead = 0.02f;
    // The holster's left-hand let-go: the smooth time of its follow of the clip's curve (~0.35 s for the 870's 0.13 s drop).
    static constexpr float kHolsterReleaseSmooth = 0.1f;
    // A melee clip stops moving (both hands under kMotionEndSpeed, m/s) before its timeline ends: the body is let go
    // kMotionEndLead before that.
    static constexpr float kMotionEndSpeed = 0.1f, kMotionEndLead = 0.05f;
    static constexpr float kGuardFadeSeconds = 0.25f; // the torso guard eased off ahead of the holster's release
    // A holster or draw clip that never takes the gun to its holster (the pistols': they lower it and raise it in front):
    // the hand carries it. Holstered, once the clip is over the hand takes the gun down to the holster over kStowSeconds
    // and lets go there; drawn, it reaches the holster first (kReachSeconds) and lifts the gun into the clip's hold over
    // kLiftSeconds. Neither glides on its own.
    static constexpr float kStowSeconds = 0.3f, kReachSeconds = 0.14f, kLiftSeconds = 0.26f;
    static constexpr float kAimCorrectSeconds = 0.25f; // the aim correction eased in / out
    static constexpr float kHipLevel = 0.75f;          // of the sights' cant taken out at the hip (stock to the shoulder)
    static constexpr float kCheekHeadRoll = 16.0f, kCheekGunMetres = 0.045f;
    // The aimed chest upright, the stock up to the face (the aim clips hunch 33 degrees over the gun, the head down on the
    // stock): up to kStockUpright of the lean taken out (to AnimFrameInput's StockMinLeanDegrees), the shoulder shrugged
    // up into the stock by up to kStockLift, the neck bending at most kCheekNeck onto it (the eye stays a little over the
    // sights rather than the head going down to them; 26 had it 37 degrees down on the stock), and the support side's
    // shoulder forward by up to kStockSupport toward the forend (the raised gun straightened the left arm to 155 degrees).
    static constexpr float kStockUpright = 25.0f, kStockLift = 35.0f, kCheekNeck = 13.0f, kStockSupport = 12.0f;
    static constexpr float kCheekNeckCrouched = 22.0f; // crouched the head goes further down onto the stock (at 13 the eye
                                                       // stayed 6-7 cm off the sights)
    static constexpr float kHipLookMaxDegrees = 60.0f; // a hip shot: the head turned up to the aim point by at most this
    static constexpr float kAimCorrectMinMetres = 3.0f; // the aim correction's target, pushed out along the crosshair's ray
    static constexpr float kAimNearMetres = 1.5f;     // aim point nearer: the aim along the crosshair's ray (then from the live muzzle by 2x)

    // ---- measuring the clips (Spawn, the unit tests) ----
    // `bone`'s path through `clip` at `rate`, in the frame of frameBone x frameOffset (the gun: ik_hand_gun x attach).
    static bool TrackBone(const Anim::ClipSource& clip, const Anim::Skeleton& skel, int frameBone,
                          const glm::mat4& frameOffset, int bone, ClipEvents::HandTrack& out, float rate = 30.0f);
    // Left-hand IK weight for a hand `distance` m from the grip in its clip: 1 within 3 cm, 0 past 10 cm.
    static float GripWeight(float distance);

    // ---- the gun ----
    // Makes the gun entity and measures the third-person clips. False (and `why`) when the weapon model is not on disk,
    // a bone is missing or a clip the actions name is not in the library.
    // With `grip` (the first-person clips' hands on this gun) the hands take its grip: the gun stays where the clips
    // carry it, both hands go where that grip holds it and the fingers close as its do.
    bool Spawn(World& world, AssetLibrary& assets, const WeaponDefinition& def, const Anim::Skeleton& skel,
               const Anim::LibraryClipProvider& clips, std::string* why = nullptr, const WeaponHandGrip* grip = nullptr);
    // Forgets the gun; destroys its entity when `world` is given and still holds it (Play's snapshot restore removes it
    // with the body otherwise).
    void Despawn(World* world);
    bool Spawned() const { return m_Spawned; }
    // The gun on its holster slot, out of the body's hands (a weapon switch: the gun put away, or never drawn). Its
    // rig back at rest, nothing riding a hand; Place keeps it on the back until it is driven again.
    void Stow();

    struct Input {
        float Dt = 0.0f;
        const WeaponController* Controller = nullptr;
        bool Crouched = false;
        bool Aiming = false;            // the aim stance (the aim offset on)
        // The sights to the eye (Aim held): the raise, the shoulder into the stock and the cheek weld. A hip shot's
        // ready hold (Aiming without it) points the gun from the pocket with the head up.
        bool Shouldered = true;
        bool FirstPerson = false;       // the view is the body's eyes: the gun isn't shouldered (eased out, not cut)
        float ActionLayerWeight = 0.0f; // the graph's action layer as it was last frame
        glm::mat4 BodyToWorld{1.0f};
        glm::vec3 AimPoint{0.0f};       // what the crosshair is on (world)
        glm::vec3 AimFrom{0.0f};        // where the crosshair's ray starts (world), if HaveAimFrom
        glm::vec3 AimDir{0.0f};         // and its direction (world, unit; with HaveAimFrom)
        bool HaveAimFrom = false;
    };
    // Before the body's pose: the graph's weapon parameters (weapon class, action, action time, fire, fire time,
    // aimYaw / aimPitch) and the hands' IK.
    void Drive(const Input& in, Anim::AnimParams& params, Anim::AnimFrameInput& frame);
    // After: the gun's place and pose. `globals` are the body's final model matrices.
    // heldWorld (first person, one body): the gun model's world transform where the first-person rig holds it. The
    // body's hands hold that gun, so in hand this one goes there too (it is off the camera, but its shadow and its muzzle
    // must be the hands' gun's). heldWeight under 1: only that share of the way from this gun's own hold (the body's arms
    // easing out of the rig's pose as the view goes to third person: the gun goes with them).
    void Place(World& world, const glm::mat4& bodyToWorld, const std::vector<glm::mat4>& globals, bool firstPerson,
               const glm::mat4* heldWorld = nullptr, float heldWeight = 1.0f);

    bool Drawn() const { return m_Drawn; }     // the body holds the rifle (weapon class rifle): drawn, or drawing / holstering
    bool InHand() const { return m_InHand; }
    bool ReadyHold() const { return m_Drawn && m_SinceShot < kReadySeconds; }
    float AimStanceWeight() const { // the aim stance (shouldered or a hip shot), eased in and out
        const float t = std::clamp(m_UprightWeight, 0.0f, 1.0f);
        return t * t * (3.0f - 2.0f * t);
    }
    float HipAimWeight() const { return m_HipAimWeight; } // the aim stance without the shoulder (a hip shot), as last driven
    // The gun up on the aim point: aimed, in hand, its bore within `degrees` of the point (as last placed).
    // The bore within `degrees` of the aim point, or within twice that and no longer closing (still for kAimStillSeconds:
    // the hip's torso guard leaves a few degrees the gun never closes, and holding the shot longer would gain nothing).
    bool OnTarget(float degrees) const {
        return m_Aiming && m_InHand && m_Placed &&
               (AimErrorDeg <= degrees || (AimErrorDeg <= 2.0f * degrees && m_AimStillSeconds >= kAimStillSeconds));
    }
    static constexpr float kAimStillSeconds = 0.05f, kAimStillDegreesPerSecond = 6.0f;
    // The muzzle in the world as last placed (the bore along its -Z). False before the first Place.
    bool MuzzleWorld(glm::mat4& out) const;
    const glm::mat4& GunWorld() const { return m_GunWorld; }
    // A node of the gun as posed, in the gun model's frame (false: no such node). For the capture harness's hand dump.
    bool NodeModel(const std::string& name, glm::mat4& out) const;
    const Model* GunModel() const { return m_Gun.get(); } // the gun as posed (the capture harness's contact dump)
    // The first-person sights' frame on the gun as last placed (x right, y up, -z down the sights); false without sights.
    bool SightWorld(glm::mat4& out) const;

    // Measures, from the last Place: the hands against where the gun wants them (mm; -1 when that hand isn't on it),
    // and the barrel against the line from the muzzle to the aim point (degrees).
    float RightGripErrorMm = -1.0f, LeftGripErrorMm = -1.0f, AimErrorDeg = 0.0f;
    float RightGripErrorDeg = -1.0f; // the right hand's turn off its grip (in hand, not swapping; -1 otherwise)
    float RightWristDeg = 0.0f;      // the right wrist's bend (the hand against the forearm), degrees
    float HandToHolsterGripMm = -1.0f; // the right hand from where the gun's grip sits holstered (a draw's grab, a holster's release)
    // The animation's own grip drift, before the hands' IK: `animated` (the graph's pose this frame) against where its
    // gun wants the hands (mm; x right, y left; -1 when that hand isn't on the gun). For the proof's numbers.
    glm::vec2 GripDriftMm(const Anim::Pose& animated) const;
    float LeftHandWeight = 0.0f;   // the left hand's IK weight this frame
    bool LeftOnMagazine = false;   // the left hand is IK'd onto the magazine / the round (the insert window)
    bool MagazineOnHand = false;   // the magazine rides the left hand
    bool ShellOnHand = false;      // the shell rides the left hand (a per-round reload, up to round_in)
    float ActionClipTime = -1.0f;  // the third-person clip's time this frame (-1 none)
    std::string ActionClip;        // and its id

    // The left hand's target this frame in the gun root's frame, the clip's time and the action layer's weight (tests).
    glm::mat4 LeftTargetInRoot{1.0f};
    float LeftClipTime = -1.0f, LeftLayerWeight = 0.0f, LeftOnPump = 0.0f;

    // Per third-person clip, measured at Spawn (tests read them).
    struct ClipData {
        const Anim::ClipSource* Clip = nullptr;
        float Length = 0.0f;                 // the clip's full length
        std::vector<float> GripCurve;        // left-hand weight per 1/30 s
        // Right-hand weight per 1/30 s: 1 while the clip's right hand stays where it holds the gun at the clip's start
        // (in the carried gun's frame), easing to 0 as it lets go (an inspect passing the gun to the left hand). Always 1
        // for any clip but an onHand one carried on a gun bone (the right hand's own carry, the
        // Rifle pack's). Empty: 1.
        std::vector<float> RightCurve;
        float Grab = -1.0f, Release = -1.0f; // the draw's grab / the holster's release (clip s), from the data
        float MagOut = -1.0f, MagIn = -1.0f; // from the data
        glm::mat4 HandToMag{1.0f};           // the magazine in the left hand's frame at mag_out
        float RoundIn = -1.0f;               // a per-round reload's round_in (clip s), from the data
        // The third-person take's own moments for the round, when they differ from round_in (an empty start racks the
        // round in long after the hand let it go): shell_grab, the hand takes it (shown from then); shell_in, it goes
        // into the gun (the hand's insert onto the round's path ends there). -1: none (round_in, shown from the start).
        float ShellGrab = -1.0f, ShellIn = -1.0f;
        float InsertAt() const { return ShellIn >= 0.0f ? ShellIn : RoundIn; }
        bool OnHand = false;                 // it carries the gun on thirdPerson.actionAttach (measured in that frame)
        std::vector<float> Speed;            // both hands' speed in the body's frame (m/s) per 1/30 s: paces its warp
        // The left hand in the carried gun root's frame per 1/kHandRate s, and how far it is on the pump (1: on the grip, slid
        // along the bore within the pump's travel; the gun's own pump then carries it): for a thirdPerson.leftHandOnGun.
        std::vector<glm::mat4> HandInRoot;
        std::vector<float> OnPump;
        std::vector<std::vector<glm::quat>> FingersInHand; // the left grip's fingers (m_FingerNodes[0]) in the hand's frame
    };
    const ClipData* FindClipData(const std::string& id) const;
    static float GripCurveAt(const ClipData& c, float t);
    static float RightCurveAt(const ClipData& c, float t);
    static float MotionEnd(const ClipData& c); // clip s where both hands stop for good (its length if they never do)
    // An action's third-person warp (standing / crouched); null when it has no third-person clip.
    const WeaponTimeWarp* Warp(const std::string& action, bool crouched) const;

    // The attachment on (an index into the definition's Attachments, -1 none): the first-person gun's, copied each frame.
    int Fitted = -1;
    // The transit guard's turn now (degrees; Place: the gun on its way between the hand and the back).
    float TransitTurnDegrees = 0.0f;

private:
    void OverrideFingers(int side, const std::vector<std::pair<std::string, glm::quat>>& fingers, const Anim::Skeleton& skel);
    WeaponAttachmentRig m_Fittings;
    float m_CheekLift = 0.0f;           // thirdPerson.cheekLift
    float m_CrouchUpright = -1.0f;      // thirdPerson.crouchUpright (< 0: kStockUpright)
    // 0 standing .. 1 crouched, eased over kCrouchMixSeconds: the crouched cheek / upright values follow it (switched
    // on the posture's flag, aimed crouch -> stand jumped the head, gun and hands 17-21 cm in a step).
    float m_CrouchMix = -1.0f;
    static constexpr float kCrouchMixSeconds = 0.35f;
    static constexpr float kElbowPoseFrom = 0.85f; // the action layer's weight from which the elbow is the clip's (to 1)
    int m_HiddenFitted = -1;
    struct TpAction {
        Anim::AnimAction Kind = Anim::AnimAction::None;
        const ClipData* Clip[2] = {nullptr, nullptr}; // standing, crouched
        WeaponTimeWarp Warp[2];
        bool HasShell = false;           // it loads a round (the data's shellInHand)
        glm::mat4 ShellInHand{1.0f};     // the round in the left hand's frame
        glm::mat4 SeatInRoot{1.0f};      // where the rig has the round at round_in (the gun root's frame)
        bool OwnInsert = false;      // the body's clip carries the round into the gun itself (thirdPerson.shellInHand)
        bool LeftOnGun = false;      // the left hand held to the clip's own hand on the gun (thirdPerson.leftHandOnGun)
    };
    struct RigAction {
        WeaponClipBinding Clip; // the weapon rig's clip (first-person timing)
        WeaponTimeWarp Warp;
    };
    glm::mat4 GunRootInBody(const std::vector<glm::mat4>& globals, bool inHand) const;
    glm::vec3 m_SlingOut{0.0f};     // straight back off the body, in the holster bone's frame (at bind)
    float m_SlingLayer = 0.0f, m_SlingLayerNow = 0.0f; // m out from the back: a second slung gun over the first
    float m_FrameDt = 0.0f;
    int m_FoldNode = -1;            // the folding stock (WeaponDefinition::HolsterSlingFoldNode), folded when slung
    glm::mat4 m_FoldBind{1.0f}, m_FoldParent{1.0f}, m_FoldSights{1.0f}; // its bind local, its parent and the sights (model)
    float m_FoldSide = 0.025f, m_Fold = 0.0f;
    // A slung gun swings on its sling: a damped pendulum about the grip, side to side, driven by how the holster bone
    // accelerates across the body (strides, stops, turns).
    static constexpr float kSwayHz = 1.4f, kSwayDamping = 0.3f, kSwayLength = 0.45f, kSwayVertical = 0.5f;
    static constexpr float kSwayMaxDegrees = 9.0f, kSwayMaxAccel = 25.0f;
    glm::vec3 m_SwayPrev{0.0f}, m_SwayVel{0.0f};
    bool m_SwayLive = false;
    float m_Sway = 0.0f, m_SwayRate = 0.0f; // radians about the body's forward axis, and its rate
    // The holster offset for thirdPerson.holster.sling (on the holster bone, from the body's bind pose).
    glm::mat4 SlingOffset(const WeaponDefinition& def, const Anim::Skeleton& skel) const;

    bool m_Spawned = false;
    const WeaponDefinition* m_Def = nullptr;
    std::uint32_t m_ClassHash = 0, m_IdHash = 0; // AnimHash of m_Def's class and id, for AnimParams (hashed at spawn)
    const Anim::Skeleton* m_Skel = nullptr;
    std::shared_ptr<Model> m_Gun;
    entt::entity m_Entity = entt::null;
    std::uint64_t m_SceneLoads = 0;
    int m_IkHandGun = -1, m_HolsterBone = -1, m_HandL = -1, m_HandR = -1, m_LowerArmR = -1;
    int m_RootNode = -1, m_MuzzleNode = -1, m_MagNode = -1, m_ShellNode = -1;
    std::vector<int> m_SpareNodes, m_AllNodes;
    glm::mat4 m_Attach{1.0f}, m_Holster{1.0f}, m_GripL{1.0f}, m_GripR{1.0f};
    Anim::GunShape m_Shape; // the gun's shape on the gun bone (AnimFrameInput::GuardGun)
    // A folding stock's gun in two (on the same frame): all but the stock, and the stock alone (it moves with its node).
    Anim::GunShape m_ShapeNoStock, m_StockShape;
    glm::mat4 m_ShapeFromModel{1.0f}; // the gun model -> the shapes' frame (the bone's)
    glm::mat4 m_StockAtBind{1.0f};    // the folding stock's node at bind (model)
    const Anim::TorsoPoints* m_GuardTorso = nullptr;
    // The transit guard: on the way between the hand and the back, the gun as drawn is turned (about the right hand's
    // grip, in the body's frame) out of the torso: the least turn that clears, let go at a rate.
    glm::quat m_TransitTurn{1.0f, 0.0f, 0.0f, 0.0f};
    static constexpr float kGuardHipOffFrom = 0.75f; // thirdPerson.torsoGuardHip false: the guard from this shoulder weight
    static constexpr bool kTransitGuardOn = false;          // (in progress: the AK draw's post-grab glide)
    static constexpr float kTransitDepth = 0.003f;          // m in (every way) before a point counts: resting contact is not
    static constexpr float kTransitMostDegrees = 15.0f;
    static constexpr float kTransitStepDegrees = 0.5f;
    static constexpr float kTransitReleaseDegrees = 90.0f;  // a second
    static constexpr float kTransitReach = 0.75f;           // m from the grip: the torso's clusters further off are not tested
    glm::quat TransitGuard(const glm::mat4& root, const glm::mat4& rootModel, const std::vector<glm::mat4>& globals) const;
    int m_ActionBone = -1;            // thirdPerson.actionAttach's bone (-1: none): the onHand clips carry the gun there
    glm::mat4 m_ActionAttach{1.0f};
    bool m_FollowHand = false;        // the action layer's clip is an onHand one (kept while it fades out)
    glm::mat4 m_LeftGripOffset{1.0f}; // the left hand in the grip bone's frame (the socket's offset, or the grip's)
    glm::vec3 m_LeftHandShift{0.0f}; // thirdPerson.leftHandShift, or none under the weapon's own thirdPerson.leftHand
    std::vector<int> m_FingerNodes[2];        // the grip's fingers on the body ([0] left, [1] right), parents first
    std::vector<glm::quat> m_FingerRot[2];    // each in its hand's frame
    std::vector<glm::quat> m_FingerNow;       // the left fingers this frame through a leftHandOnGun clip (its own, or the grip's)
    std::vector<glm::quat> m_FingerAim;       // the right fingers aimed (thirdPerson.rightHand.aimFingers), as m_FingerRot[1]; empty: none
    std::vector<glm::quat> m_FingerAimNow;    // blended by the shoulder weight this frame
    glm::mat4 m_GripLNow{1.0f}; // the left grip on the rig as posed this frame (its bone may move: the 870's pump)
    int m_GripNode = -1;
    float m_FireLead = kSingleClipLead; // s into the single-shot clip at the round (the 870's kicks on its first frame)
    glm::mat4 m_AimMuzzle[2]{glm::mat4(1.0f), glm::mat4(1.0f)}; // the muzzle in the aim pose (body space), stand / crouch
    glm::mat4 m_MuzzleOnBone{1.0f}; // the muzzle on the carried gun bone (the aim correction's)
    glm::mat4 m_SightOnBone{1.0f};  // the first-person sights' eye point on the carried gun bone (the cheek weld's)
    bool m_HaveSight = false;
    int m_SightNode = -1;
    glm::vec3 m_RaiseOnBone{0.0f};  // the aimed offset (thirdPerson.aimOffset, in the sights' frame) in the gun bone's frame
    std::map<std::string, ClipData> m_ClipData;
    std::map<std::string, TpAction> m_Tp;
    std::map<std::string, RigAction> m_Rig;
    std::vector<LocalTRS> m_Bind, m_Pose;

    // The third-person action shown: live (its action playing) or its tail.
    const TpAction* m_Shown = nullptr;
    bool m_Live = false, m_ShownCrouched = false;
    float m_ClipTime = 0.0f;
    bool m_Drawn = false, m_InHand = false;
    float m_HandBlend = 0.0f;      // the right hand's IK weight, eased with InHand
    // Recoil.
    float m_SinceShot = 1e3f, m_AutoTime = 0.0f;
    bool m_Auto = false;
    // The swap between hand and back: 1 at the swap, eased to 0.
    float m_Swap = 0.0f;
    glm::quat m_SwapTurn{1.0f, 0.0f, 0.0f, 0.0f}; // the glide's rotation last frame (its way round is kept)
    bool m_SwapTurnLive = false;
    float m_LeftEased = 0.0f, m_LeftEasedRate = 0.0f; // the holster's let-go of the left hand, eased (see Drive)
    bool m_AfterDraw = false; // a draw's clip shown, the left hand not yet eased onto the gun (drawLeftEase)
    const TpAction* m_Cut = nullptr; // the playing action let go of early (a melee whose clip stopped), and when
    float m_CutAt = 0.0f;
    float m_StockWeight = 0.0f; // the butt in the shoulder pocket (stockToShoulder), eased
    float m_HipAimWeight = 0.0f;  // see HipAimWeight
    float m_AimStillSeconds = 0.0f; // see OnTarget
    float m_UprightWeight = 0.0f; // the aim stance's chest straightened (shouldered or a hip shot), eased
    float m_StowMix = 0.0f;     // the gun in hand this much of the way to its holster (carried by the hand)
    float m_StowTime = -1.0f;   // s into a stow by hand after a holster clip (-1 none)
    bool m_CarryClip = false;   // the clip shown last frame was a holster that leaves the gun in hand (a stow follows)
    bool m_LettingGo = false;   // stowed by hand: the hand easing off the gun at the holster
    bool m_Placed = false;
    bool m_HiddenFromCamera = false;
    float m_InsertWeight = 0.0f;
    glm::mat4 m_GunWorld{1.0f}, m_MuzzleWorld{1.0f}, m_MuzzleInBody{1.0f};
    glm::vec3 m_AimPoint{0.0f};
    bool m_Aiming = false;
    float m_AimCorrectWeight = 0.0f; // eased in with the aim, out for actions and the hands off the gun
    float m_ShoulderWeight = 0.0f;   // the gun raised to the shoulder and the cheek on it: aimed, through no action but
                                     // an aimable one (fire), eased in and out over kAimCorrectSeconds
};
