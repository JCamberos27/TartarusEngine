// FirstPersonWeapon: posing the arms and gun rig (the base, movement and sights layers, the hands put back) and
// hanging it from the camera.

#include "FirstPersonWeapon.h"
#include "FirstPersonWeaponInternal.h"

#include "Renderer/Resources/AssetLibrary.h"
#include "Components.h"
#include "Core/Paths.h"
#include "Log.h"
#include "PhysicsTypes.h"
#include "PhysicsWorld.h"
#include "Renderer/Model.h"
#include "Animation/AnimIK.h"
#include "World.h"
#include "RotationMath.h"

#include <glm/gtc/matrix_transform.hpp>

#include <chrono>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtx/quaternion.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>

using namespace FpwDetail;

void FirstPersonWeapon::PoseRig(StringId action, float time, float aimWeight, float dt) {
    m_ArmsPose = m_ArmsBind;
    m_WeaponPose = m_WeaponBind;
    m_ActionGunWeight = 0.0f;
    const ActionClips* ac = nullptr;
    if (!action.Empty())
        if (auto it = m_Actions.find(action); it != m_Actions.end()) ac = &it->second;
    // A solver-only round: the gun's own clip (bolt, slide) plays, the arms stay on what they were doing.
    const bool armsIdle = action == kFire && !m_FireArms;
    const StringId armsAction = armsIdle ? StringId{} : action;
    const ActionClips* armsAc = armsIdle ? nullptr : ac;
    float clipTime = 0.0f;
    if (ac) clipTime = ac->Warp.ClipTime(time);
    // Emptied by a fire with a last-shot clip: the gun as that clip leaves it (the slide held open) until an action's
    // own weapon clip takes it; the fire that empties it plays that clip.
    const WeaponClipBinding* lastShot = nullptr;
    if (auto it = m_Actions.find(kFire); it != m_Actions.end() && it->second.LastShot.Valid()) lastShot = &it->second.LastShot;
    const bool open = lastShot && m_Controller.Ammo().Total() == 0;
    if (open) lastShot->Apply(lastShot->Clip()->Length(), m_WeaponPose);
    // The idle or an action taking over from the other (or one action from another): from the pose shown (as drawn:
    // the movement and the sights in it), over kBaseBlendSeconds, so the arms never jump to a clip's first frame, nor
    // drop an aimable action's motion off the sights at once. Not into a fire: its kick is the first frame. Back to the
    // idle it starts from its first frame (where the action clips end).
    if (armsAction != m_BaseAction) {
        // (Nor when the rig wasn't shown: a draw out of the holster, the view coming into first person. The pose it kept
        // posing out of sight was the idle's; faded from that, a draw showed the gun at the hip hold and dipped it away.)
        const bool fade = armsAction != kFire && m_Visible && m_BaseShownArms.size() == m_ArmsPose.size();
        if (fade) {
            m_BaseFromArms = m_BaseShownArms;
            m_BaseFromWeapon = m_BaseShownWeapon;
        }
        m_BaseFade = fade ? 0.0f : 1.0f;
        // Back from a look at the gun (an inspect, a mag check: the trigger cuts them with the gun turned away): over
        // kLookBackSeconds, not the snap of kBaseBlendSeconds (the controller holds the round as long).
        const WeaponAction* was = nullptr;
        if (const auto b = m_Actions.find(m_BaseAction); !m_BaseAction.Empty() && b != m_Actions.end()) was = b->second.Def;
        m_BaseBlend = armsAction.Empty() && was && was->FirstPersonOnly ? kLookBackSeconds : kBaseBlendSeconds;
        m_HandsFrom = m_HandsShown;
        if (armsAction.Empty()) m_IdleTime = -dt;
        m_BaseAction = armsAction;
    }
    if (armsAc && armsAc->Arms.Valid()) {
        armsAc->Arms.Apply(clipTime, m_ArmsPose);
        // The action's own gun motion (the clip alone: no walk, sights or idle in it), against the gun at rest (the
        // idle's first frame), not the action's own first frame: a holster and the draw after it, or a reload's loop
        // and its end, then meet where one leaves off, and every action that puts the gun back ends at nothing.
        if (armsAction != kFire && m_AnchorNode >= 0 && m_SocketNode >= 0) {
            const int framing = OldFraming ? 1 : 0;
            if (m_RestGunFraming != framing) {
                std::vector<LocalTRS> rest = m_ArmsBind;
                if (m_IdleClip.Valid()) m_IdleClip.Apply(0.0f, rest);
                m_RestGun = GunInView(rest);
                m_RestGunFraming = framing;
            }
            const glm::mat4 now = GunInView(m_ArmsPose);
            m_ActionGunTurn = glm::normalize(RotationOf(now) * glm::inverse(RotationOf(m_RestGun)));
            m_ActionGunMove = glm::vec3(now[3]) - glm::vec3(m_RestGun[3]);
            // Putting a gun away and drawing one take it off screen: the view dips after it, by half.
            m_ActionGunWeight = 1.0f;
            m_ActionGunShare = armsAction == kDraw || armsAction == kHolster ? kSwapViewShare : 1.0f;
        }
    } else if (m_IdleClip.Valid()) {
        m_IdleTime += dt;
        const float len = m_IdleClip.Clip()->Length();
        if (len > 0.0f) m_IdleTime = std::fmod(m_IdleTime, len);
        m_IdleClip.Apply(m_IdleTime, m_ArmsPose);
    }
    if (ac) {
        const bool ownLast = open && ac->LastShot.Valid();
        const WeaponClipBinding& weapon = ownLast ? ac->LastShot : ac->Weapon;
        if (weapon.Valid()) weapon.Apply(clipTime, m_WeaponPose);
        // Empty: an inspect, a mag check, a melee, a holster or a draw leaves the slide locked back (their clips were
        // keyed on a loaded gun: the slide snapped home). Only an action that works the action releases it.
        if (open && !ownLast && !ac->Racks) HoldOpen();
    }
    m_Mech.SlideOpen = -1.0f;
    if (!m_Mech.Locked.empty() && m_Mech.Locked[0].Travel > 0.0f) {
        const WeaponLockedNode& k = m_Mech.Locked[0];
        m_Mech.SlideOpen = glm::dot(m_WeaponPose[(size_t)k.Node].T - k.Rest.T, k.Dir) / k.Travel;
    }
    HandsOnGun hands = HandsInSocket(m_ArmsPose);
    // An action that holds the grip whatever its clip's hand does: the right hand back on it.
    if (armsAc && armsAc->KeepGrip) hands.R = m_IdleHands.R;
    const auto blendHands = [&hands](const HandsOnGun& to, float w) {
        hands.L = BlendRigidMat(hands.L, to.L, w);
        hands.R = BlendRigidMat(hands.R, to.R, w);
    };

    // Moving: the walk / sprint clips over the idle (or an action, while they ease out of its way).
    if (m_Move.Weight > 0.0f && m_MovePose.size() == m_ArmsPose.size()) {
        blendHands(HandsInSocket(m_MovePose), Smooth01(m_Move.Weight));
        BlendPose(m_ArmsPose, m_MovePose, Smooth01(m_Move.Weight));
    }

    // Sights up: the aim pose, with an aimable action's motion (its frames against its first) on top, so a fire's kick
    // and a pump's stroke read.
    if (aimWeight > 0.0f && m_AimClip.Valid()) {
        m_AdsPose = m_ArmsBind;
        m_AimClip.Apply(0.0f, m_AdsPose);
        const WeaponAction* playing = armsAc ? armsAc->Def : nullptr;
        if (playing && playing->Aimable && armsAc->Arms.Valid()) {
            std::vector<LocalTRS> first = m_ArmsBind;
            armsAc->Arms.Apply(0.0f, first);
            for (size_t i = 0; i < m_AdsPose.size(); ++i) {
                m_AdsPose[i].T += m_ArmsPose[i].T - first[i].T;
                m_AdsPose[i].R = glm::normalize(m_AdsPose[i].R * glm::inverse(first[i].R) * m_ArmsPose[i].R);
            }
        }
        // The grip on the gun is the aim pose's (the walk below moves the gun, the hands go with it): read before the
        // walk, as a share of each bone's motion moves the hands and the gun's socket by different amounts.
        const HandsOnGun adsGrip = HandsInSocket(m_AdsPose);
        m_AdsWalkGripShift = 0.0f;
        // Walking: a share of the walk's motion (each bone against its average over the loop) on top.
        const float walkShare = m_Def.FirstPerson.Move.AdsWalkScale * Smooth01(m_AdsWalk);
        const WeaponClipBinding& walk = m_MoveClips[(int)MovementLayer::Clip::Walk];
        if (walkShare > 0.0f && walk.Valid() && m_WalkMean.size() == m_AdsPose.size()) {
            m_Scratch = m_ArmsBind;
            walk.Apply(m_AdsWalkTime, m_Scratch);
            for (size_t i = 0; i < m_AdsPose.size(); ++i) {
                m_AdsPose[i].T += (m_Scratch[i].T - m_WalkMean[i].T) * walkShare;
                const glm::quat d = glm::normalize(glm::inverse(m_WalkMean[i].R) * m_Scratch[i].R);
                m_AdsPose[i].R = glm::normalize(m_AdsPose[i].R * glm::slerp(glm::quat(1.0f, 0.0f, 0.0f, 0.0f), d, walkShare));
            }
        }
        if (walkShare > 0.0f) { // what the walk would have done to the grip (mm, the larger hand's)
            const HandsOnGun walked = HandsInSocket(m_AdsPose);
            m_AdsWalkGripShift = 1000.0f * std::max(glm::length(glm::vec3(walked.L[3]) - glm::vec3(adsGrip.L[3])),
                                                    glm::length(glm::vec3(walked.R[3]) - glm::vec3(adsGrip.R[3])));
        }
        blendHands(adsGrip, Smooth01(aimWeight));
        BlendPose(m_ArmsPose, m_AdsPose, Smooth01(aimWeight));
    }
    if (m_BaseFade < 1.0f) {
        m_BaseFade = std::min(1.0f, m_BaseFade + (m_BaseBlend > 0.0f ? dt / m_BaseBlend : 1.0f));
        const float from = 1.0f - Smooth01(m_BaseFade);
        BlendPose(m_ArmsPose, m_BaseFromArms, from);
        BlendPose(m_WeaponPose, m_BaseFromWeapon, from);
        blendHands(m_HandsFrom, from);
        m_ActionGunWeight *= 1.0f - from;
    }
    // Blended joint by joint, the hands drift off the gun (the arms' chains and the gun socket's are separate
    // branches): put them back where the clips, blended alike, hold them.
    LockHands(hands);
    WorkMechanics(armsAction, armsAc, clipTime);
    m_HandsShown = hands;
    m_BaseShownArms = m_ArmsPose;
    m_BaseShownWeapon = m_WeaponPose;
    // The pose a fade starts from holds the cylinder as the clip had it: WorkMechanics adds the turned chambers on top of
    // whatever it is given, and a fade from a pose with them in would show them twice (a turn more, spinning back).
    if (m_Mech.CylinderNode >= 0 && m_Mech.CylinderShown != 0.0f) {
        LocalTRS& c = m_BaseShownWeapon[(size_t)m_Mech.CylinderNode];
        c.R = glm::normalize(c.R * glm::angleAxis(-glm::radians(m_Mech.CylinderShown), m_Mech.CylinderAxis));
    }
    m_Arms->SetLocalPose(m_ArmsPose);
    m_Weapon->SetLocalPose(m_WeaponPose);

    // The spare magazine shows only while the left hand is at it (it waits at the pouch otherwise).
    if (!m_SpareNodes.empty() && m_HandLNode >= 0) {
        glm::mat4 hand(1.0f), socket(1.0f), root(1.0f);
        m_Arms->NodeModelTransform(m_HandLNode, hand);
        m_Arms->NodeModelTransform(m_SocketNode, socket);
        m_Weapon->NodeModelTransform(m_WeaponRootNode, root);
        const glm::mat4 toArms = socket * m_Def.FirstPerson.Mount.Matrix() * glm::inverse(root);
        bool far = true;
        for (int n : m_SpareNodes) {
            glm::mat4 bone(1.0f);
            m_Weapon->NodeModelTransform(n, bone);
            if (glm::length(glm::vec3((toArms * bone)[3]) - glm::vec3(hand[3])) <= m_Def.FirstPerson.SpareMagazineGrabDistance)
                far = false;
        }
        if (far != m_SpareHidden) {
            m_SpareHidden = far;
            RefreshHiddenNodes();
        }
    }
}

void FirstPersonWeapon::PoseMovement() {
    if (m_MovePose.size() != m_ArmsBind.size()) m_MovePose = m_ArmsBind;
    // A switch fades from the pose shown until now (None holds it: the movement is easing out).
    if (m_Move.Switched) m_MoveFrom = m_MovePose;
    if (m_MoveFrom.size() != m_ArmsBind.size()) m_MoveFrom = m_ArmsBind;
    const WeaponClipBinding& b = m_MoveClips[(int)m_Move.Current];
    if (m_Move.Current == MovementLayer::Clip::None || !b.Valid()) {
        m_MovePose = m_MoveFrom;
        return;
    }
    m_MovePose = m_ArmsBind;
    b.Apply(m_Move.Time, m_MovePose);
    if (m_Move.Fade < 1.0f) {
        std::vector<LocalTRS> to = m_MovePose;
        m_MovePose = m_MoveFrom;
        BlendPose(m_MovePose, to, Smooth01(m_Move.Fade));
    }
}

glm::mat4 FirstPersonWeapon::HeldUp(const glm::mat4& eye) const {
    const glm::vec3 fwd = -glm::normalize(glm::vec3(eye[2]));
    const float pitch = glm::degrees(std::asin(std::clamp(fwd.y, -1.0f, 1.0f)));
    const float knee = std::max(HoldPitchUpKnee, 0.0f);
    if (!(HoldPitchUpLag > 0.0f) || pitch <= knee) return eye;
    const float held = knee + HoldPitchUpLag * std::tanh((pitch - knee) / HoldPitchUpLag);
    // Turned back down about the eye, round the view's right.
    const glm::vec3 right = glm::normalize(glm::vec3(eye[0]));
    const glm::mat4 r = glm::rotate(glm::mat4(1.0f), glm::radians(held - pitch), right);
    glm::mat4 out = r * glm::mat4(glm::mat3(eye));
    out[3] = eye[3];
    return out;
}

glm::mat4 FirstPersonWeapon::RigWorld(const glm::mat4& camera, float aimWeight, const glm::mat4& hipFrom) const {
    const WeaponFirstPersonView& v = m_Def.FirstPerson;
    glm::mat4 kick(1.0f);
    if (m_Kick != 0.0f) kick = glm::rotate(glm::mat4(1.0f), glm::radians(m_Kick), glm::vec3(1.0f, 0.0f, 0.0f));
    // The anchor as posed this frame: the clips' head is the eye they were authored through (its turn is not followed,
    // as the old first-person view did: the camera keeps the mouse's).
    glm::vec3 anchor = m_HipAnchor;
    glm::mat4 posed(1.0f);
    if (m_Arms && m_Arms->NodeModelTransform(m_AnchorNode, posed)) anchor = glm::vec3(posed[3]);
    anchor += m_EyeFromAnchor;
    glm::mat4 held = v.View.Matrix() * glm::translate(glm::mat4(1.0f), -anchor);
    // The authored camera: it rides the posed anchor bone (its turn too), so the game camera sees the rig exactly as the
    // clips' camera did.
    if (v.HasCamera) held = glm::inverse(posed * v.Camera.Matrix());
    // The old hold: the posed anchor (the head) on the camera, turned and moved as the old view model was.
    const bool old = OldFraming && v.HasHipFraming;
    if (old)
        held = glm::translate(glm::mat4(1.0f), v.HipFramingOffset) * v.View.Matrix() *
               glm::mat4_cast(QuaternionFromEulerYXZ(v.HipFramingRotation)) * glm::translate(glm::mat4(1.0f), -glm::vec3(posed[3]));
    glm::mat4 hip = hipFrom * kick * RecoilKick(held) * held;
    // One body: the hip hold hangs from the body's chest (ChestAnchor, in the view's yaw frame), turning with the view;
    // the sights below stay the camera's, so the anchor fades out as they come up.
    glm::vec3 chest(0.0f);
    if (!old && BodyWearsArms && glm::length(ChestAnchor) > 0.0f) {
        glm::vec3 forward = -glm::vec3(camera[2]);
        forward.y = 0.0f;
        if (glm::length(forward) > 1e-4f) {
            forward = glm::normalize(forward);
            const glm::vec3 right = glm::cross(forward, glm::vec3(0.0f, 1.0f, 0.0f));
            chest = ChestAnchor.x * right + ChestAnchor.y * glm::vec3(0.0f, 1.0f, 0.0f) + ChestAnchor.z * forward;
            hip = glm::translate(glm::mat4(1.0f), chest) * hip;
        }
    }
    m_AnchorApplied = chest;
    if (!(aimWeight > 0.0f) || v.Sight.Bone.empty()) return hip;
    const glm::mat4 sights = glm::translate(glm::mat4(1.0f), v.AimViewOffset) * glm::inverse(m_SightRef);
    const glm::mat4 ads = camera * kick * RecoilKick(sights) * sights;
    const float s = Smooth01(aimWeight);
    m_AnchorApplied = chest * (1.0f - s);
    return Rigid(glm::mix(glm::vec3(hip[3]), glm::vec3(ads[3]), s), glm::slerp(RotationOf(hip), RotationOf(ads), s));
}

glm::mat4 FirstPersonWeapon::RecoilKick(const glm::mat4& rigInCamera) const {
    if (!m_HasRecoil && !m_HasSway) return glm::mat4(1.0f);
    // The solver's axes are Unity's (+Z forward): reflected into the camera's (-Z forward). It turns about the gun (the
    // pivot offsets are already in its position), so the kick is round the hand's gun bone as it sits in the view. The
    // sway and breathing go on the same way, under the kick.
    glm::vec3 loc(0.0f);
    glm::quat rot(1.0f, 0.0f, 0.0f, 0.0f);
    if (m_HasRecoil) {
        loc = m_Recoil.OutLoc * glm::vec3(1.0f, 1.0f, -1.0f);
        rot = glm::quat(m_Recoil.OutRot.w, -m_Recoil.OutRot.x, -m_Recoil.OutRot.y, m_Recoil.OutRot.z);
    }
    if (m_HasSway && SwayOn) {
        loc += m_Sway.Position();
        rot = rot * m_Sway.Rotation();
    }
    glm::mat4 socket(1.0f);
    if (m_Arms) m_Arms->NodeModelTransform(m_SocketNode, socket);
    const glm::vec3 gun(rigInCamera * socket[3]);
    return glm::translate(glm::mat4(1.0f), gun + loc) * glm::mat4_cast(rot) * glm::translate(glm::mat4(1.0f), -gun);
}

void FirstPersonWeapon::PlaceEntities(World& world, const glm::mat4& rigWorld, bool visible, const glm::mat4* fromWorld, float held) {
    glm::mat4 socket(1.0f), root(1.0f);
    m_Arms->NodeModelTransform(m_SocketNode, socket);
    m_Weapon->NodeModelTransform(m_WeaponRootNode, root);
    m_RigWorld = rigWorld;
    m_WeaponWorld = rigWorld * socket * m_Def.FirstPerson.Mount.Matrix() * glm::inverse(root);
    m_WeaponWorldRig = m_WeaponWorld;
    // Into first person with the gun out: from the body's hands, as the body's arms come up to the rig's (the body eases
    // its arms over by the same weight), so the gun never leaves them.
    if (fromWorld && held < 1.0f) m_WeaponWorld = BlendRigidMat(*fromWorld, m_WeaponWorld, std::clamp(held, 0.0f, 1.0f));
    glm::mat4 muzzleBone(1.0f);
    m_Weapon->NodeTransform(m_Def.Muzzle.Bone, muzzleBone);
    m_MuzzleWorld = m_WeaponWorld * muzzleBone * FittedMuzzleOffset();

    if (world.Registry.valid(m_ArmsEntity)) world.SetWorldPose(m_ArmsEntity, glm::vec3(rigWorld[3]), RotationOf(rigWorld));
    if (world.Registry.valid(m_WeaponEntity))
        world.SetWorldPose(m_WeaponEntity, glm::vec3(m_WeaponWorld[3]), RotationOf(m_WeaponWorld));
    m_Attach.Place(world, m_WeaponWorld, *m_Weapon, m_Fitted, visible);
    m_RigLive = visible;
    if (visible != m_Visible) {
        SetShown(world, m_WeaponEntity, visible);
        m_Visible = visible;
    }
    const bool arms = visible && (!BodyWearsArms || DrawRigArms);
    if (arms != m_ArmsShown) {
        SetShown(world, m_ArmsEntity, arms);
        m_ArmsShown = arms;
    }
}

glm::mat4 FirstPersonWeapon::ShotMuzzle() const {
    glm::mat4 muzzle = m_MuzzleWorld;
    if (ThirdPersonMuzzle) {
        glm::mat4 tp(1.0f);
        if (ThirdPersonMuzzle(tp)) muzzle = tp;
    }
    return muzzle;
}

glm::mat4 FirstPersonWeapon::DrawnMuzzle(const Frame& f) const {
    glm::mat4 m = f.FirstPersonView ? m_MuzzleWorld : ShotMuzzle();
    for (int c = 0; c < 3; ++c) m[c] = glm::vec4(glm::normalize(glm::vec3(m[c])), 0.0f); // a frame: no scale
    return m;
}
