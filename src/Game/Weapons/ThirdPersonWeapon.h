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
    // Seconds after a shot the body stays in the aim stance (the gun up, the facing on the camera).
    static constexpr float kReadySeconds = 1.0f;
    // The recoil clips: FireContinuous kicks 4 times in its 0.433 s loop, the first 0.03 s in; FireSingle kicks
    // 0.05 - 0.10 s in and has recovered by 1 s.
    static constexpr float kAutoClipKickSpacing = 0.4333f / 4.0f;
    static constexpr float kAutoClipFirstKick = 0.03f;
    static constexpr float kSingleClipSeconds = 1.0f;
    static constexpr float kSingleClipLead = 0.03f; // the single clip starts this far in, so its kick follows the round
    // Rounds closer than this many cycles apart are a burst (FireContinuous).
    static constexpr float kBurstCycles = 1.6f;
    static constexpr float kInsertSeconds = 0.3f; // the left hand on the magazine's insert path before mag_in
    static constexpr float kLeftReachDegrees = 25.0f; // the support shoulder comes forward this far for a fore-end out of reach
    static constexpr float kSwapSeconds = 0.15f;
    // A holster or draw clip that never takes the gun to its holster (the pistols': they lower it and raise it in front):
    // the hand carries it. Holstered, once the clip is over the hand takes the gun down to the holster over kStowSeconds
    // and lets go there; drawn, it reaches the holster first (kReachSeconds) and lifts the gun into the clip's hold over
    // kLiftSeconds. Neither glides on its own.
    static constexpr float kStowSeconds = 0.3f, kReachSeconds = 0.14f, kLiftSeconds = 0.26f;
    static constexpr float kAimCorrectSeconds = 0.25f; // the aim correction eased in / out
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
    // The muzzle in the world as last placed (the bore along its -Z). False before the first Place.
    bool MuzzleWorld(glm::mat4& out) const;
    const glm::mat4& GunWorld() const { return m_GunWorld; }
    // The first-person sights' frame on the gun as last placed (x right, y up, -z down the sights); false without sights.
    bool SightWorld(glm::mat4& out) const;

    // Measures, from the last Place: the hands against where the gun wants them (mm; -1 when that hand isn't on it),
    // and the barrel against the line from the muzzle to the aim point (degrees).
    float RightGripErrorMm = -1.0f, LeftGripErrorMm = -1.0f, AimErrorDeg = 0.0f;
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
        bool OnHand = false;                 // it carries the gun on thirdPerson.actionAttach (measured in that frame)
    };
    const ClipData* FindClipData(const std::string& id) const;
    static float GripCurveAt(const ClipData& c, float t);
    static float RightCurveAt(const ClipData& c, float t);
    // An action's third-person warp (standing / crouched); null when it has no third-person clip.
    const WeaponTimeWarp* Warp(const std::string& action, bool crouched) const;

    // The attachment on (an index into the definition's Attachments, -1 none): the first-person gun's, copied each frame.
    int Fitted = -1;

private:
    WeaponAttachmentRig m_Fittings;
    int m_HiddenFitted = -1;
    struct TpAction {
        Anim::AnimAction Kind = Anim::AnimAction::None;
        const ClipData* Clip[2] = {nullptr, nullptr}; // standing, crouched
        WeaponTimeWarp Warp[2];
        bool HasShell = false;           // it loads a round (the data's shellInHand)
        glm::mat4 ShellInHand{1.0f};     // the round in the left hand's frame
        glm::mat4 SeatInRoot{1.0f};      // where the rig has the round at round_in (the gun root's frame)
    };
    struct RigAction {
        WeaponClipBinding Clip; // the weapon rig's clip (first-person timing)
        WeaponTimeWarp Warp;
    };
    glm::mat4 GunRootInBody(const std::vector<glm::mat4>& globals, bool inHand) const;

    bool m_Spawned = false;
    const WeaponDefinition* m_Def = nullptr;
    std::uint32_t m_ClassHash = 0, m_IdHash = 0; // AnimHash of m_Def's class and id, for AnimParams (hashed at spawn)
    const Anim::Skeleton* m_Skel = nullptr;
    std::shared_ptr<Model> m_Gun;
    entt::entity m_Entity = entt::null;
    std::uint64_t m_SceneLoads = 0;
    int m_IkHandGun = -1, m_HolsterBone = -1, m_HandL = -1, m_HandR = -1;
    int m_RootNode = -1, m_MuzzleNode = -1, m_MagNode = -1, m_ShellNode = -1;
    std::vector<int> m_SpareNodes, m_AllNodes;
    glm::mat4 m_Attach{1.0f}, m_Holster{1.0f}, m_GripL{1.0f}, m_GripR{1.0f};
    int m_ActionBone = -1;            // thirdPerson.actionAttach's bone (-1: none): the onHand clips carry the gun there
    glm::mat4 m_ActionAttach{1.0f};
    bool m_FollowHand = false;        // the action layer's clip is an onHand one (kept while it fades out)
    glm::mat4 m_LeftGripOffset{1.0f}; // the left hand in the grip bone's frame (the socket's offset, or the grip's)
    std::vector<int> m_FingerNodes[2];        // the grip's fingers on the body ([0] left, [1] right), parents first
    std::vector<glm::quat> m_FingerRot[2];    // each in its hand's frame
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
