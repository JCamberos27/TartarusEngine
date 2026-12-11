#include "ThirdPersonWeapon.h"

#include "Animation/AnimPose.h"
#include "Animation/LibraryClips.h"
#include "Renderer/Resources/AssetLibrary.h"
#include "Components.h"
#include "Core/Paths.h"
#include "Log.h"
#include "Renderer/Model.h"
#include "World.h"

#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <string>

namespace {

float Smooth01(float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

glm::quat RotationOf(const glm::mat4& m) {
    return glm::normalize(glm::quat_cast(glm::mat3(glm::normalize(glm::vec3(m[0])), glm::normalize(glm::vec3(m[1])),
                                                   glm::normalize(glm::vec3(m[2])))));
}

glm::mat4 Rigid(const glm::vec3& t, const glm::quat& r) {
    glm::mat4 m = glm::mat4_cast(r);
    m[3] = glm::vec4(t, 1.0f);
    return m;
}

glm::mat4 BlendRigid(const glm::mat4& a, const glm::mat4& b, float s) {
    return Rigid(glm::mix(glm::vec3(a[3]), glm::vec3(b[3]), s), glm::slerp(RotationOf(a), RotationOf(b), s));
}

// The action the body leaves out: shown by the first-person rig only.
constexpr const char* kFirstPersonOnly = "regrip";

bool FileOnDisk(const std::string& rel) {
    std::error_code ec;
    return std::filesystem::is_regular_file(ProjectPaths::Resolve(rel), ec);
}

float EventTime(const WeaponClipTiming& t, const char* name) {
    for (const WeaponEvent& e : t.Events)
        if (e.Name == name) return e.Time;
    return -1.0f;
}


} // namespace

bool ThirdPersonWeapon::TrackBone(const Anim::ClipSource& clip, const Anim::Skeleton& skel, int frameBone,
                                  const glm::mat4& frameOffset, int bone, ClipEvents::HandTrack& out, float rate) {
    out.Points.clear();
    out.SampleRate = rate;
    if (frameBone < 0 || bone < 0 || frameBone >= skel.Count() || bone >= skel.Count() || !(rate > 0.0f)) return false;
    const float length = clip.Meta().Length;
    Anim::Pose pose;
    std::vector<glm::mat4> g;
    for (int i = 0; (float)i / rate <= length + 1e-4f; ++i) {
        clip.Sample(std::min((float)i / rate, length), pose);
        Anim::LocalToModel(skel, pose, g);
        const glm::mat4 frame = g[(size_t)frameBone] * frameOffset;
        out.Points.push_back(glm::vec3(AffineInverse(frame) * g[(size_t)bone][3]));
    }
    return !out.Points.empty();
}

float ThirdPersonWeapon::GripWeight(float distance) { return 1.0f - Smooth01((distance - 0.03f) / 0.07f); }

namespace {
float CurveAt(const std::vector<float>& curve, float t) {
    if (curve.empty()) return 1.0f;
    const float x = std::clamp(t * 30.0f, 0.0f, (float)(curve.size() - 1));
    const size_t i = (size_t)x;
    const size_t j = std::min(i + 1, curve.size() - 1);
    return glm::mix(curve[i], curve[j], x - (float)i);
}
} // namespace

float ThirdPersonWeapon::RightCurveAt(const ClipData& c, float t) { return CurveAt(c.RightCurve, t); }

float ThirdPersonWeapon::GripCurveAt(const ClipData& c, float t) {
    if (c.GripCurve.empty()) return 1.0f;
    const float x = std::clamp(t * 30.0f, 0.0f, (float)(c.GripCurve.size() - 1));
    const size_t i = (size_t)x;
    const size_t j = std::min(i + 1, c.GripCurve.size() - 1);
    return glm::mix(c.GripCurve[i], c.GripCurve[j], x - (float)i);
}

const ThirdPersonWeapon::ClipData* ThirdPersonWeapon::FindClipData(const std::string& id) const {
    const auto it = m_ClipData.find(id);
    return it == m_ClipData.end() ? nullptr : &it->second;
}

const WeaponTimeWarp* ThirdPersonWeapon::Warp(const std::string& action, bool crouched) const {
    const auto it = m_Tp.find(action);
    if (it == m_Tp.end()) return nullptr;
    return &it->second.Warp[crouched ? 1 : 0];
}

bool ThirdPersonWeapon::MuzzleWorld(glm::mat4& out) const {
    if (!m_Spawned || !m_Placed) return false;
    out = m_MuzzleWorld;
    return true;
}

bool ThirdPersonWeapon::SightWorld(glm::mat4& out) const {
    if (!m_Placed || !m_HaveSight) return false;
    glm::mat4 sight(1.0f);
    if (!m_Gun || !m_Gun->NodeModelTransform(m_SightNode, sight)) return false;
    out = m_GunWorld * sight * m_Def->FirstPerson.Sight.Offset.Matrix();
    return true;
}

bool ThirdPersonWeapon::Spawn(World& world, AssetLibrary& assets, const WeaponDefinition& def, const Anim::Skeleton& skel,
                              const Anim::LibraryClipProvider& clips, std::string* why, const WeaponHandGrip* handGrip) {
    Despawn(nullptr);
    auto fail = [&](const std::string& w) {
        if (why) *why = w;
        m_Gun.reset();
        m_ClipData.clear();
        m_Tp.clear();
        m_Rig.clear();
        return false;
    };
    if (!FileOnDisk(def.WeaponModel)) return fail(def.WeaponModel + " is not on disk");
    m_Skel = &skel;
    m_Gun = assets.InstantiateModel(ProjectPaths::Resolve(def.WeaponModel));
    if (!m_Gun || !m_Gun->IsSkinned()) return fail("the weapon model did not import as a skinned rig");
    m_Def = &def;
    m_ClassHash = Anim::AnimHash(WeaponClassName(def.Class));
    m_IdHash = Anim::AnimHash(def.Id);
    m_IkHandGun = skel.Find(def.ThirdPersonAttach.Bone);
    m_HolsterBone = skel.Find(def.Holster.Bone);
    m_HandL = skel.Find("hand_l");
    m_HandR = skel.Find("hand_r");
    m_ActionBone = def.ThirdPersonActionAttach.Bone.empty() ? -1 : skel.Find(def.ThirdPersonActionAttach.Bone);
    m_ActionAttach = def.ThirdPersonActionAttach.Offset.Matrix();
    m_FollowHand = false;
    if (!def.ThirdPersonActionAttach.Bone.empty() && m_ActionBone < 0)
        return fail("the body has no " + def.ThirdPersonActionAttach.Bone + " (thirdPerson.actionAttach)");
    if (m_IkHandGun < 0 || m_HolsterBone < 0 || m_HandL < 0 || m_HandR < 0)
        return fail("the body has no " + def.ThirdPersonAttach.Bone + " / " + def.Holster.Bone + " / hand bones");
    m_RootNode = m_Gun->NodeIndex(def.FirstPerson.WeaponRoot);
    m_MuzzleNode = m_Gun->NodeIndex(def.Muzzle.Bone);
    m_MagNode = def.MagazineBone.empty() ? -1 : m_Gun->NodeIndex(def.MagazineBone);
    m_ShellNode = def.ShellBone.empty() ? -1 : m_Gun->NodeIndex(def.ShellBone);
    const int gripNode = m_Gun->NodeIndex(def.LeftHandGrip.Bone);
    m_GripNode = gripNode;
    m_FireLead = def.Class == WeaponClass::Shotgun ? 0.0f : kSingleClipLead;
    if (m_RootNode < 0 || m_MuzzleNode < 0 || gripNode < 0) return fail("the weapon rig has no root / muzzle / grip bone");
    m_SpareNodes.clear();
    for (const std::string& b : def.FirstPerson.SpareMagazineBones)
        if (const int n = m_Gun->NodeIndex(b); n >= 0) m_SpareNodes.push_back(n);
    m_AllNodes.assign(1, 0); // the root node's subtree is the whole gun
    m_Gun->BindLocalPose(m_Bind);
    m_Gun->SetLocalPose(m_Bind);
    glm::mat4 rootBind(1.0f), gripBind(1.0f), magBind(1.0f);
    m_Gun->NodeModelTransform(m_RootNode, rootBind);
    m_Gun->NodeModelTransform(gripNode, gripBind);
    if (m_MagNode >= 0) m_Gun->NodeModelTransform(m_MagNode, magBind);
    const glm::mat4 toRoot = AffineInverse(rootBind);
    m_Attach = def.ThirdPersonAttach.Offset.Matrix();
    m_Holster = def.Holster.Offset.Matrix();
    m_LeftGripOffset = def.LeftHandGrip.Offset.Matrix();
    const bool fpGrip = handGrip && handGrip->Valid;
    for (int s = 0; s < 2; ++s) {
        m_FingerNodes[s].clear();
        m_FingerRot[s].clear();
    }
    if (fpGrip) {
        // The gun stays where the clips carry it (the gun bone's frame x the weapon's attach: upright, its bore down the
        // clips' prop's). The hands come to it as the first-person grip holds it: the clips' own wrists were authored
        // around another gun's grip (the Rifle pack's M4: the AK's grip sits ~70 degrees round from that hand's roll).
        m_LeftGripOffset = handGrip->LeftInGrip;
        const int hands[2] = {m_HandL, m_HandR};
        for (int s = 0; s < 2; ++s)
            for (const WeaponHandGrip::Finger& fg : handGrip->Fingers[s]) {
                const int n = skel.Find(fg.Bone);
                if (n < 0) continue;
                int up = skel.Parents[(size_t)n];
                while (up > hands[s]) up = skel.Parents[(size_t)up];
                if (up != hands[s]) continue; // not below this hand on the body
                m_FingerNodes[s].push_back(n);
                m_FingerRot[s].push_back(fg.InHand);
            }
    }
    if (fpGrip)
        Log::Info("[ThirdPersonWeapon] " + def.Id + ": the first-person grip, fingers " + std::to_string(m_FingerNodes[0].size()) +
                  " left / " + std::to_string(m_FingerNodes[1].size()) + " right");
    m_GripL = glm::translate(glm::mat4(1.0f), def.ThirdPersonLeftHandShift) * toRoot * gripBind * m_LeftGripOffset;
    m_GripLNow = m_GripL;
    {
        glm::mat4 muzzleBind(1.0f);
        m_Gun->NodeModelTransform(m_MuzzleNode, muzzleBind);
        m_MuzzleOnBone = m_Attach * toRoot * muzzleBind * def.Muzzle.Offset.Matrix();
        // The sights: their eye point, on the gun's own bone (the cheek weld brings the eye onto their line).
        const int sightNode = def.FirstPerson.Sight.Bone.empty() ? -1 : m_Gun->NodeIndex(def.FirstPerson.Sight.Bone);
        glm::mat4 sightBind(1.0f);
        m_HaveSight = sightNode >= 0 && m_Gun->NodeModelTransform(sightNode, sightBind);
        m_SightNode = sightNode;
        if (m_HaveSight) m_SightOnBone = m_Attach * toRoot * sightBind * def.FirstPerson.Sight.Offset.Matrix();
        m_RaiseOnBone = glm::vec3(0.0f);
        if (m_HaveSight)
            for (int a = 0; a < 3; ++a) // the sights' axes, unit length (the attach may scale)
                if (const glm::vec3 axis(m_SightOnBone[a]); glm::length(axis) > 1e-6f)
                    m_RaiseOnBone += glm::normalize(axis) * def.ThirdPersonAimOffset[a];
    }
    const glm::mat4 magInRoot = toRoot * magBind;
    const glm::vec3 magwell(magInRoot[3]), grip(m_GripL[3]);

    // The third-person clips, measured.
    m_ClipData.clear();
    m_Tp.clear();
    std::vector<glm::mat4> g;
    Anim::Pose pose;
    // The bone a clip carries the gun on, and the gun root's offset there.
    auto carrier = [&](bool onHand) { return onHand ? m_ActionBone : m_IkHandGun; };
    auto carried = [&](bool onHand) { return onHand ? m_ActionAttach : m_Attach; };
    auto measure = [&](const std::string& id, const WeaponClipTiming& timing, bool onHand) -> const ClipData* {
        if (auto it = m_ClipData.find(id); it != m_ClipData.end()) return &it->second;
        const Anim::ClipSource* c = clips.FindClip(id);
        if (!c) return nullptr;
        ClipData& d = m_ClipData[id];
        d.Clip = c;
        d.Length = c->Meta().Length;
        d.OnHand = onHand;
        ClipEvents::HandTrack hand;
        TrackBone(*c, skel, carrier(onHand), carried(onHand), m_HandL, hand);
        d.GripCurve.clear();
        for (const glm::vec3& p : hand.Points) d.GripCurve.push_back(GripWeight(glm::length(p - grip)));
        d.RightCurve.clear();
        if (onHand && m_ActionBone != m_HandR) { // a set carried on its own gun bone (the AK's)
            ClipEvents::HandTrack right;
            TrackBone(*c, skel, carrier(onHand), carried(onHand), m_HandR, right);
            bool lets = false;
            for (const glm::vec3& p : right.Points) {
                d.RightCurve.push_back(GripWeight(glm::length(p - right.Points.front())));
                lets = lets || d.RightCurve.back() < 1.0f;
            }
            if (!lets) d.RightCurve.clear();
        }
        d.Grab = EventTime(timing, "grab");
        d.Release = EventTime(timing, "release");
        d.MagOut = EventTime(timing, "mag_out");
        d.MagIn = EventTime(timing, "mag_in");
        d.RoundIn = EventTime(timing, "round_in");
        if (d.MagOut >= 0.0f) { // the magazine as the hand takes it: seated, in the hand's frame
            c->Sample(d.MagOut, pose);
            Anim::LocalToModel(skel, pose, g);
            d.HandToMag = AffineInverse(g[(size_t)m_HandL]) * g[(size_t)carrier(onHand)] * carried(onHand) * magInRoot;
        }
        return &d;
    };
    bool haveGripR = false;
    for (const WeaponAction& a : def.Actions) {
        const WeaponThirdPersonClips& tp = a.ThirdPerson;
        if (tp.Body.empty() || a.Id == "fire") continue; // fire is the recoil layer, at the round's cadence
        // The regrip is first person only: the body's clip twitched the whole upper body for a hand's shift on the grip.
        if (a.Id == kFirstPersonOnly) continue;
        if (tp.OnHand && m_ActionBone < 0) return fail("actions." + a.Id + ".thirdPerson.onHand: no thirdPerson.actionAttach");
        TpAction& t = m_Tp[a.Id];
        t.Kind = Anim::AnimActionForWeaponAction(a.Id);
        for (int crouched = 0; crouched < 2; ++crouched) {
            const std::string& id = tp.BodyFor(crouched != 0);
            const WeaponClipTiming& timing = tp.TimingFor(crouched != 0);
            const ClipData* d = measure(id, timing, tp.OnHand);
            if (!d) return fail("actions." + a.Id + ": third-person clip " + id + " is not in the library");
            t.Clip[crouched] = d;
            const float length = timing.Length > 0.0f ? timing.Length : d->Length;
            std::string err;
            if (!WeaponTimeWarp::Build(a.Duration, a.Events, length, timing.Events, t.Warp[crouched], &err))
                return fail("actions." + a.Id + ".thirdPerson: " + err);
            // The aim poses (the reloads start in one) hold the gun where the right hand's grip is, and the muzzle
            // the aim takes its line from.
            if (t.Kind == Anim::AnimAction::Reload || t.Kind == Anim::AnimAction::ReloadStart) {
                d->Clip->Sample(0.0f, pose);
                Anim::LocalToModel(skel, pose, g);
                const glm::mat4 root = g[(size_t)carrier(d->OnHand)] * carried(d->OnHand);
                glm::mat4 muzzleBind(1.0f);
                m_Gun->NodeModelTransform(m_MuzzleNode, muzzleBind);
                m_AimMuzzle[crouched] = root * toRoot * muzzleBind * def.Muzzle.Offset.Matrix();
                if (!haveGripR) m_GripR = fpGrip ? handGrip->RightInRoot : AffineInverse(root) * g[(size_t)m_HandR];
                haveGripR = true;
            }
        }
    }
    if (!haveGripR) return fail("no reload names a third-person clip (the aim pose's grip comes from it)");

    // The weapon rig's own clips (the bolt, the magazine), on the first-person timing.
    m_Rig.clear();
    for (const WeaponAction& a : def.Actions) {
        if (a.FirstPerson.Weapon.empty() || !FileOnDisk(a.FirstPerson.Weapon) || a.Id == kFirstPersonOnly) continue;
        std::string err;
        auto clip = WeaponClip::Load(ProjectPaths::Resolve(a.FirstPerson.Weapon), err);
        if (!clip) return fail(a.FirstPerson.Weapon + ": " + err);
        RigAction& r = m_Rig[a.Id];
        if (!r.Clip.Bind(clip, *m_Gun)) return fail(a.FirstPerson.Weapon + " names no node of the weapon");
        const float length = a.FirstPerson.Timing.Length > 0.0f ? a.FirstPerson.Timing.Length : clip->Length();
        if (!WeaponTimeWarp::Build(a.Duration, a.Events, length, a.FirstPerson.Timing.Events, r.Warp, &err))
            return fail("actions." + a.Id + ".firstPerson: " + err);
    }

    // The parts that load a round: the round in the left hand as the first-person clip holds it (the data), and where
    // the weapon rig seats it at round_in (its first-person clip's event).
    if (m_ShellNode >= 0) {
        for (const WeaponAction& a : def.Actions) {
            const auto tp = m_Tp.find(a.Id);
            const auto rig = m_Rig.find(a.Id);
            if (tp == m_Tp.end() || rig == m_Rig.end() || !a.FirstPerson.HasShellInHand) continue;
            float rigRoundIn = EventTime(a.FirstPerson.Timing, "round_in");
            if (rigRoundIn < 0.0f)
                for (const WeaponEvent& e : a.Events)
                    if (e.Name == "round_in") rigRoundIn = rig->second.Warp.ClipTime(e.Time);
            if (rigRoundIn < 0.0f) continue;
            m_Pose = m_Bind;
            rig->second.Clip.Apply(rigRoundIn, m_Pose);
            m_Gun->SetLocalPose(m_Pose);
            glm::mat4 root(1.0f), shell(1.0f);
            m_Gun->NodeModelTransform(m_RootNode, root);
            m_Gun->NodeModelTransform(m_ShellNode, shell);
            tp->second.HasShell = true;
            tp->second.ShellInHand = a.FirstPerson.ShellInHand.Matrix();
            tp->second.SeatInRoot = AffineInverse(root) * shell;
        }
        m_Gun->SetLocalPose(m_Bind);
    }

    m_Entity = world.CreateModelEntity(m_Gun, glm::vec3(0.0f), glm::vec3(0.0f), glm::vec3(1.0f), "Quantum's gun (runtime)");
    world.Registry.emplace_or_replace<PlayerBodyTag>(m_Entity);
    if (auto* rc = world.Registry.try_get<RenderableComponent>(m_Entity); rc && world.ModelOf(*rc)) {
        MaterialSlots slots = world.MaterialsOf(*rc);
        assets.ApplyMaterialRemap(*world.ModelOf(*rc), slots);
        world.SetMaterials(*rc, std::move(slots));
    }
    m_Fittings.Spawn(world, assets, def, *m_Gun, 0.0f);
    m_SceneLoads = world.SceneLoads;
    m_Shown = nullptr;
    m_Live = false;
    m_Drawn = m_InHand = false;
    m_HandBlend = 0.0f;
    m_SinceShot = 1e3f;
    m_Auto = false;
    m_Swap = 0.0f;
    m_Placed = false;
    m_HiddenFromCamera = false;
    m_InsertWeight = 0.0f;
    m_Spawned = true;
    return true;
}

void ThirdPersonWeapon::Despawn(World* world) {
    if (world && m_Spawned && world->SceneLoads == m_SceneLoads && world->Registry.valid(m_Entity))
        world->DestroyEntityAndChildren(m_Entity);
    if (world) m_Fittings.Despawn(*world);
    m_Entity = entt::null;
    m_Gun.reset();
    m_ClipData.clear();
    m_Tp.clear();
    m_Rig.clear();
    m_Shown = nullptr;
    m_Spawned = false;
    m_Placed = false;
}

void ThirdPersonWeapon::Drive(const Input& in, Anim::AnimParams& p, Anim::AnimFrameInput& f) {
    f.LeftHandIK = f.RightHandIK = false;
    f.FollowWeight = 0.0f;
    LeftHandWeight = 0.0f;
    LeftOnMagazine = false;
    ActionClipTime = -1.0f;
    ActionClip.clear();
    if (!m_Spawned || !in.Controller) {
        m_Drawn = m_InHand = false;
        return;
    }
    const float dt = std::max(in.Dt, 0.0f);
    const WeaponController& c = *in.Controller;
    const WeaponActionTimeline& tl = c.Timeline();
    const WeaponAction* action = tl.Playing() ? tl.Action() : nullptr;
    m_Drawn = !c.Holstered();
    p.WeaponClass = m_Drawn ? m_ClassHash : 0u;
    p.Weapon = m_Drawn ? m_IdHash : 0u;

    // The action shown: the playing one's clip at its warped time; once it is over, the rest of its clip at 1x until
    // anything else starts (or the posture changes).
    const TpAction* tp = nullptr;
    if (action)
        if (auto it = m_Tp.find(action->Id); it != m_Tp.end()) tp = &it->second;
    if (tp) {
        m_Shown = tp;
        m_Live = true;
        m_ShownCrouched = in.Crouched;
        m_ClipTime = tp->Warp[in.Crouched ? 1 : 0].ClipTime(tl.Time());
    } else if (m_Shown && m_Live) {
        m_Live = false;
        m_ClipTime = m_Shown->Warp[m_ShownCrouched ? 1 : 0].ClipLength();
    } else if (m_Shown) {
        m_ClipTime += dt;
    }
    if (m_Shown && !m_Live) {
        const ClipData* d = m_Shown->Clip[m_ShownCrouched ? 1 : 0];
        if (tl.Playing() || in.Crouched != m_ShownCrouched || !d || m_ClipTime >= d->Length) m_Shown = nullptr;
    }
    const ClipData* clip = m_Shown ? m_Shown->Clip[m_ShownCrouched ? 1 : 0] : nullptr;
    p.Action = clip ? m_Shown->Kind : Anim::AnimAction::None;
    p.ActionTime = clip ? m_ClipTime : 0.0f;
    if (clip) {
        ActionClipTime = m_ClipTime;
        for (const auto& [id, d] : m_ClipData)
            if (&d == clip) ActionClip = id;
    }

    // In the hand: drawn, from the draw's grab to the holster's release.
    bool inHand = m_Drawn;
    if (clip && m_Shown->Kind == Anim::AnimAction::Draw && m_Live) inHand = m_ClipTime >= (clip->Grab >= 0.0f ? clip->Grab : 0.0f);
    if (clip && m_Shown->Kind == Anim::AnimAction::Holster)
        inHand = m_Live && m_ClipTime < (clip->Release >= 0.0f ? clip->Release : clip->Length);
    // A clip that never takes the gun to the holster (no grab, no release): carried there by hand (see kStowSeconds).
    {
        const bool carryHolster = clip && m_Shown->Kind == Anim::AnimAction::Holster && m_Live && clip->Release < 0.0f;
        const bool carryDraw = clip && m_Shown->Kind == Anim::AnimAction::Draw && clip->Grab < 0.0f;
        if (m_CarryClip && !carryHolster && !m_Drawn && !clip) m_StowTime = 0.0f; // the holster clip just ended: stow
        m_CarryClip = carryHolster;
        if (m_Drawn || clip) m_StowTime = -1.0f;
        if (m_Drawn || clip || m_HandBlend <= 0.0f) m_LettingGo = false;
        m_StowMix = m_LettingGo ? 1.0f : 0.0f;
        if (carryHolster) {
            inHand = true;
        } else if (m_StowTime >= 0.0f) {
            m_StowTime += dt;
            const float s = std::min(m_StowTime / kStowSeconds, 1.0f);
            m_StowMix = s * s * (3.0f - 2.0f * s);
            inHand = s < 1.0f;
            if (!inHand) {
                m_StowTime = -1.0f;
                m_StowMix = 1.0f; // let go at the holster: the hand eases off it there
                m_LettingGo = true;
            }
        } else if (carryDraw) {
            const float s = std::clamp((m_ClipTime - kReachSeconds) / kLiftSeconds, 0.0f, 1.0f);
            m_StowMix = 1.0f - s * s * (3.0f - 2.0f * s);
            inHand = true;
        }
    }
    // Carried to or from the holster, the gun is where the hand has it: no glide of its own.
    if (inHand != m_InHand) m_Swap = m_StowMix > 0.0f || m_StowTime >= 0.0f || m_LettingGo ? 0.0f : 1.0f;
    m_InHand = inHand;
    m_Swap = std::max(0.0f, m_Swap - dt / kSwapSeconds);
    m_HandBlend = std::clamp(m_HandBlend + (m_InHand ? 1.0f : -1.0f) * dt / kSwapSeconds, 0.0f, 1.0f);

    // Recoil: the rounds' cadence picks the clip and its time.
    const float cycle = std::max(1e-3f, m_Def->Fire.CycleSeconds());
    const float loop = 4.0f * kAutoClipKickSpacing;
    m_SinceShot += dt;
    if (m_Auto) m_AutoTime = std::fmod(m_AutoTime + dt * kAutoClipKickSpacing / cycle, loop);
    if (c.ShotsThisStep() > 0) {
        const bool burst = c.Mode() == WeaponFireMode::Auto && m_SinceShot <= kBurstCycles * cycle;
        if (burst && !m_Auto) m_AutoTime = kAutoClipFirstKick;
        m_Auto = burst;
        m_SinceShot = 0.0f;
    }
    if (m_Auto && m_SinceShot > kBurstCycles * cycle) m_Auto = false;
    if (!m_Drawn) {
        m_Auto = false;
        m_SinceShot = 1e3f;
    }
    p.Fire = m_Auto ? Anim::AnimFire::Auto : (m_SinceShot < kSingleClipSeconds ? Anim::AnimFire::Single : Anim::AnimFire::None);
    p.FireTime = m_Auto ? m_AutoTime : m_SinceShot + m_FireLead;

    // The aim: from the muzzle (where it was last frame; the aim pose's before then) to the aim point, body frame.
    // Last frame's muzzle only where the point is far enough that the aim pose's own swing of the muzzle can't swing the
    // aim back: near (the crosshair on a tree at the shoulder), along the crosshair's own ray, which no pose moves. The
    // two fed each other: backing into a tree, the aim flipped +-80 degrees every frame and the gun with it. (Not from
    // the stance's fixed muzzle: a post a hand in front of the eye is behind the muzzle, and the aim turned round.)
    m_AimPoint = in.AimPoint;
    m_Aiming = in.Aiming;
    {
        // (A ray that starts inside what it hits has no length: a point along its direction instead, near, so it is
        // measured from the ray's start as near points are: from the live muzzle, the aim swung it and flickered.)
        glm::vec3 aimAt = in.AimPoint;
        if (in.HaveAimFrom && glm::length(in.AimDir) > 0.5f && glm::length(in.AimPoint - in.AimFrom) < 0.05f)
            aimAt = in.AimFrom + glm::normalize(in.AimDir) * (0.5f * kAimNearMetres);
        const glm::vec3 target = glm::vec3(AffineInverse(in.BodyToWorld) * glm::vec4(aimAt, 1.0f));
        const glm::vec3 fixed = in.HaveAimFrom ? glm::vec3(AffineInverse(in.BodyToWorld) * glm::vec4(in.AimFrom, 1.0f))
                                               : glm::vec3(m_AimMuzzle[in.Crouched ? 1 : 0][3]);
        const float live =
            m_Placed && m_Aiming ? Smooth01((glm::length(target - fixed) - kAimNearMetres) / kAimNearMetres) : 0.0f;
        const glm::vec3 muzzle = glm::mix(fixed, glm::vec3(m_MuzzleInBody[3]), live);
        const glm::vec3 d = target - muzzle;
        const float len = glm::length(d);
        if (len > 0.05f) {
            p.AimYaw = glm::degrees(std::atan2(-d.x, d.z));
            p.AimPitch = glm::degrees(std::asin(std::clamp(d.y / len, -1.0f, 1.0f)));
        }
    }

    // The weapon rig's pose on the action timeline (the first-person clip's warp: its events are the timeline's).
    m_Pose = m_Bind;
    // (Not inspect's: with no third-person clip the body just holds the gun, so its bolt and magazine stay put.)
    if (action && (tp || action->Id == "fire"))
        if (auto it = m_Rig.find(action->Id); it != m_Rig.end()) it->second.Clip.Apply(it->second.Warp.ClipTime(tl.Time()), m_Pose);
    for (int n : m_SpareNodes) m_Pose[(size_t)n].S = glm::vec3(0.0f); // the first-person pouch's magazine
    // The shell: on the left hand from when the rig's clip takes it out of the gun until round_in (Place puts it there);
    // otherwise where the gun keeps it out of sight (the rig's clip walks it along the first-person hand's path).
    ShellOnHand = false;
    const bool loads = m_ShellNode >= 0 && clip && m_Live && m_Shown->HasShell && clip->RoundIn > 0.0f;
    glm::mat4 shellPath(1.0f); // the rig's round this frame (the gun root's frame): its way into the gun
    if (loads) {
        const bool out = glm::length(m_Pose[(size_t)m_ShellNode].T - m_Bind[(size_t)m_ShellNode].T) > 1e-3f;
        ShellOnHand = out && m_InHand && m_ClipTime < clip->RoundIn;
    }
    m_Gun->SetLocalPose(m_Pose);
    if (loads) {
        glm::mat4 root(1.0f), shell(1.0f);
        m_Gun->NodeModelTransform(m_RootNode, root);
        m_Gun->NodeModelTransform(m_ShellNode, shell);
        shellPath = m_ClipTime < clip->RoundIn ? AffineInverse(root) * shell : m_Shown->SeatInRoot;
    }
    if (m_ShellNode >= 0 && !ShellOnHand) m_Gun->SetNodeLocal(m_ShellNode, m_Bind[(size_t)m_ShellNode]);
    // The left hand's grip as the rig is posed: it rides its bone (the 870's pump slides under the hand).
    m_GripLNow = m_GripL;
    if (m_GripNode >= 0 && m_GripNode != m_RootNode) {
        glm::mat4 root(1.0f), grip(1.0f);
        m_Gun->NodeModelTransform(m_RootNode, root);
        m_Gun->NodeModelTransform(m_GripNode, grip);
        m_GripLNow = glm::translate(glm::mat4(1.0f), m_Def->ThirdPersonLeftHandShift) * AffineInverse(root) * grip * m_LeftGripOffset;
    }

    // An onHand clip carries the gun on its hand: the gun bone taken there by the action layer's weight (the body sets the
    // layer), until a clip that carries it on the gun bone shows.
    if (clip && m_Shown->Kind != Anim::AnimAction::Pump) m_FollowHand = clip->OnHand; // (a pump is the cycle layer's)
    f.FollowBone = m_IkHandGun;
    f.FollowTarget = m_ActionBone;
    f.FollowOffset = m_ActionAttach * AffineInverse(m_Attach);
    f.FollowWeight = m_FollowHand && m_ActionBone >= 0 ? 1.0f : 0.0f;

    // The hands.
    f.RightHandIK = m_HandBlend > 0.0f;
    f.RightHandTargetBone = m_IkHandGun;
    f.RightHandTargetOffset = m_Attach * m_GripR;
    f.RightHandWeight = Smooth01(m_HandBlend);
    f.RightHandTargetBone2 = m_HolsterBone;
    f.RightHandRoot1 = m_Attach;
    f.RightHandRoot2 = m_Holster;
    f.RightHandGrip = m_GripR;
    f.RightHandTargetMix = m_StowMix;
    // A clip whose right hand lets go of the gun (it carries the gun on its own bone): the hand goes with the clip there.
    if (clip && m_Shown->Kind != Anim::AnimAction::Pump && !clip->RightCurve.empty())
        f.RightHandWeight *= glm::mix(1.0f, RightCurveAt(*clip, m_ClipTime), std::clamp(in.ActionLayerWeight, 0.0f, 1.0f));
    float left = m_InHand ? 1.0f : 0.0f;
    // (A pump is added over the hold, not an action-layer clip: the hand stays on the pump through it.)
    if (clip && m_Shown->Kind != Anim::AnimAction::Pump)
        left = glm::mix(left, m_InHand ? GripCurveAt(*clip, m_ClipTime) : 0.0f, std::clamp(in.ActionLayerWeight, 0.0f, 1.0f));
    left *= Smooth01(m_HandBlend) * (1.0f - m_StowMix); // (not onto a gun still at the holster)
    f.LeftHandIK = true;
    f.LeftHandClipCurve = false;
    f.LeftHandTargetBone = m_IkHandGun;
    f.LeftHandTargetOffset = m_Attach * m_GripLNow;
    // A reload's insert: the hand onto the magazine's path, over the last kInsertSeconds before mag_in (and off again
    // just after), the magazine where the weapon rig's clip has it.
    m_InsertWeight = 0.0f;
    if (clip && m_Live && m_MagNode >= 0 && clip->MagIn > 0.0f && clip->MagOut >= 0.0f) {
        const float t = m_ClipTime;
        if (t > clip->MagIn - kInsertSeconds && t < clip->MagIn + kSwapSeconds)
            m_InsertWeight = t <= clip->MagIn ? Smooth01((t - (clip->MagIn - kInsertSeconds)) / kInsertSeconds)
                                              : 1.0f - Smooth01((t - clip->MagIn) / kSwapSeconds);
        if (m_InsertWeight > 0.0f) {
            glm::mat4 root(1.0f), mag(1.0f);
            m_Gun->NodeModelTransform(m_RootNode, root);
            m_Gun->NodeModelTransform(m_MagNode, mag);
            f.LeftHandTargetOffset = m_Attach * AffineInverse(root) * mag * AffineInverse(clip->HandToMag);
            left = m_InsertWeight;
            LeftOnMagazine = true;
        }
    }
    // A round's insert, the same way: over the last kInsertSeconds before round_in the hand onto the round's path into
    // the gun (the round in the hand as the first-person clip holds it), held on the seat just after.
    if (loads && m_InHand) {
        const float t = m_ClipTime, at = clip->RoundIn;
        float w = 0.0f;
        if (t > at - kInsertSeconds && t < at + kSwapSeconds)
            w = t <= at ? Smooth01((t - (at - kInsertSeconds)) / kInsertSeconds) : 1.0f - Smooth01((t - at) / kSwapSeconds);
        if (w > 0.0f) {
            f.LeftHandTargetOffset = m_Attach * shellPath * AffineInverse(m_Shown->ShellInHand);
            left = w;
            LeftOnMagazine = true;
        }
    }
    f.LeftHandWeight = left;
    f.LeftHandReachDegrees = kLeftReachDegrees;
    LeftHandWeight = left;
    // The fingers close on the gun as the first-person grip's do, while the hand holds it (not on a magazine or a round).
    f.HandFingers[0] = {m_HandL, &m_FingerNodes[0], &m_FingerRot[0], LeftOnMagazine ? 0.0f : left};
    f.HandFingers[1] = {m_HandR, &m_FingerNodes[1], &m_FingerRot[1], Smooth01(m_HandBlend)};

    // The aim correction: the spine turns the bore the rest of the way onto the aim point (the aim offset's poses get it
    // close; their grid's gaps and the clips' own sway leave a few degrees). Off through an action (the clip moves the
    // gun), held through a recoil (its kick stays), eased in and out. Through the hold it can only ease out: the turn is
    // not solved then, and a weight grown under it would land all at once when the hold ends (a hip shot's ready hold
    // starts at 0: the gun snapped 13 degrees onto the target 1 s after the shot).
    const float aimTarget = (m_Aiming && m_InHand) ? 1.0f - std::clamp(in.ActionLayerWeight, 0.0f, 1.0f) : 0.0f;
    const bool hold = p.Fire != Anim::AnimFire::None;
    m_AimCorrectWeight += std::clamp(aimTarget - m_AimCorrectWeight, -dt / kAimCorrectSeconds, hold ? 0.0f : dt / kAimCorrectSeconds);
    f.AimCorrect = m_AimCorrectWeight > 0.0f;
    f.AimBone = m_IkHandGun;
    f.AimMuzzleOffset = m_MuzzleOnBone;
    // Its target no nearer the eye than kAimCorrectMinMetres along the crosshair's ray: a point a hand from the muzzle
    // has no line, and the capped turn flipped side to side as the gun swayed past it.
    // The ray's own direction, not the point's: standing with a trunk at the shoulder the ray starts inside it, its
    // point is its start, and aimed at that the capped turn flipped the gun 30 cm every frame.
    glm::vec3 correctAt = in.AimPoint;
    if (in.HaveAimFrom && glm::length(in.AimDir) > 0.5f) {
        const float len = glm::length(in.AimPoint - in.AimFrom);
        if (len < kAimCorrectMinMetres) correctAt = in.AimFrom + glm::normalize(in.AimDir) * kAimCorrectMinMetres;
    }
    f.AimTarget = glm::vec3(AffineInverse(in.BodyToWorld) * glm::vec4(correctAt, 1.0f));
    f.AimWeight = Smooth01(m_AimCorrectWeight) * Smooth01(m_HandBlend);
    f.AimHold = hold;
    // The cheek on the stock while aimed: the head comes down onto the sights as the spine brings the gun on target.
    // The gun at the shoulder and the cheek on it: aimed and through no action but an aimable one (a reload, an inspect
    // take it down; a weapon-rig-only action has no body clip, so the action layer's weight alone doesn't show it).
    const bool shouldered = m_Aiming && m_InHand && !in.FirstPerson && (!action || action->Aimable);
    const float shoulderTarget = shouldered ? 1.0f - std::clamp(in.ActionLayerWeight, 0.0f, 1.0f) : 0.0f;
    m_ShoulderWeight += std::clamp(shoulderTarget - m_ShoulderWeight, -dt / kAimCorrectSeconds, dt / kAimCorrectSeconds);
    const float shoulderW = Smooth01(m_ShoulderWeight) * Smooth01(m_HandBlend);
    f.CheekWeld = m_Def && m_Def->ThirdPersonCheekWeld && m_HaveSight && shoulderW > 0.0f;
    f.CheekBone = m_IkHandGun;
    f.CheekSightOffset = m_SightOnBone;
    f.CheekWeight = shoulderW;
    f.RaiseBone = m_IkHandGun;
    f.RaiseOnBone = m_RaiseOnBone;
    f.RaiseWeight = shoulderW;
    f.LevelWeight = m_Def && m_Def->ThirdPersonLevelSights && m_HaveSight ? shoulderW : 0.0f;
    f.ButtMeasure = m_Def && m_HaveSight && m_Def->ThirdPersonButt != glm::vec3(0.0f) && shoulderW > 0.0f;
    if (f.ButtMeasure) f.ButtOnBone = glm::vec3(m_SightOnBone * glm::vec4(m_Def->ThirdPersonButt, 1.0f));
}

glm::mat4 ThirdPersonWeapon::GunRootInBody(const std::vector<glm::mat4>& globals, bool inHand) const {
    return inHand ? globals[(size_t)m_IkHandGun] * m_Attach : globals[(size_t)m_HolsterBone] * m_Holster;
}

void ThirdPersonWeapon::Stow() {
    m_Shown = nullptr;
    m_Live = m_ShownCrouched = false;
    m_ClipTime = 0.0f;
    m_Drawn = m_InHand = false;
    m_HandBlend = m_Swap = m_InsertWeight = m_AimCorrectWeight = m_ShoulderWeight = 0.0f;
    m_StowMix = 0.0f;
    m_StowTime = -1.0f;
    m_CarryClip = m_LettingGo = false;
    m_Aiming = m_Auto = m_FollowHand = false;
    m_SinceShot = 1e3f;
    LeftHandWeight = 0.0f;
    LeftOnMagazine = MagazineOnHand = ShellOnHand = false;
    ActionClipTime = -1.0f;
    ActionClip.clear();
    if (m_Gun && !m_Bind.empty()) {
        m_Pose = m_Bind;
        for (int n : m_SpareNodes) m_Pose[(size_t)n].S = glm::vec3(0.0f); // the first-person pouch's magazine stays hidden
        m_Gun->SetLocalPose(m_Pose);
    }
}

void ThirdPersonWeapon::Place(World& world, const glm::mat4& bodyToWorld, const std::vector<glm::mat4>& globals,
                              bool firstPerson, const glm::mat4* heldWorld, float heldWeight) {
    if (!m_Spawned) return;
    if (world.SceneLoads != m_SceneLoads || !world.Registry.valid(m_Entity)) { // the world was reloaded under us
        Despawn(nullptr);
        return;
    }
    if (globals.size() <= (size_t)std::max({m_IkHandGun, m_HolsterBone, m_HandL, m_HandR})) return;
    // Hand or back; across a swap, from the other one (each where its bone is now) eased over.
    glm::mat4 rootModel(1.0f);
    m_Gun->NodeModelTransform(m_RootNode, rootModel);
    const auto rootAt = [&](bool inHand) {
        if (inHand && m_StowMix > 0.0f && !heldWorld) // carried by hand to or from the holster
            return BlendRigid(GunRootInBody(globals, true), GunRootInBody(globals, false), std::min(m_StowMix, 1.0f));
        if (!inHand || !heldWorld) return GunRootInBody(globals, inHand);
        const glm::mat4 held = AffineInverse(bodyToWorld) * *heldWorld * rootModel;
        return heldWeight >= 1.0f ? held : BlendRigid(GunRootInBody(globals, true), held, std::max(heldWeight, 0.0f));
    };
    glm::mat4 root = rootAt(m_InHand);
    if (m_Swap > 0.0f) root = BlendRigid(rootAt(!m_InHand), root, Smooth01(1.0f - m_Swap));
    const glm::mat4 gunInBody = root * AffineInverse(rootModel);

    // The magazine rides the left hand from mag_out to mag_in (where it was in the hand as it left the gun).
    MagazineOnHand = false;
    const ClipData* clip = m_Shown ? m_Shown->Clip[m_ShownCrouched ? 1 : 0] : nullptr;
    if (clip && m_Live && m_MagNode >= 0 && clip->MagOut >= 0.0f && m_ClipTime >= clip->MagOut && m_ClipTime < clip->MagIn) {
        const glm::mat4 magInGun = AffineInverse(gunInBody) * globals[(size_t)m_HandL] * clip->HandToMag;
        const int parent = m_Gun->NodeParent(m_MagNode);
        glm::mat4 parentModel(1.0f);
        if (parent >= 0) m_Gun->NodeModelTransform(parent, parentModel);
        m_Gun->SetNodeLocal(m_MagNode, LocalTRS::FromMatrix(AffineInverse(parentModel) * magInGun));
        MagazineOnHand = true;
    }

    if (ShellOnHand && m_Shown) {
        const glm::mat4 shellInGun = AffineInverse(gunInBody) * globals[(size_t)m_HandL] * m_Shown->ShellInHand;
        const int parent = m_Gun->NodeParent(m_ShellNode);
        glm::mat4 parentModel(1.0f);
        if (parent >= 0) m_Gun->NodeModelTransform(parent, parentModel);
        m_Gun->SetNodeLocal(m_ShellNode, LocalTRS::FromMatrix(AffineInverse(parentModel) * shellInGun));
    }

    m_GunWorld = bodyToWorld * gunInBody;
    glm::mat4 muzzle(1.0f);
    m_Gun->NodeModelTransform(m_MuzzleNode, muzzle);
    m_MuzzleInBody = gunInBody * muzzle * m_Fittings.MuzzleOffset(Fitted);
    m_MuzzleWorld = bodyToWorld * m_MuzzleInBody;
    world.SetWorldPose(m_Entity, glm::vec3(m_GunWorld[3]), RotationOf(m_GunWorld));
    // First person: off the camera (the first-person rig's gun is the one seen), still in the shadows.
    // A fitted part rides its bone; first person it, too, is only in the shadows.
    m_Fittings.Place(world, m_GunWorld, *m_Gun, Fitted, true, firstPerson);
    if (firstPerson != m_HiddenFromCamera || Fitted != m_HiddenFitted) {
        m_Gun->SetCameraHiddenNodes(firstPerson ? m_AllNodes : m_Fittings.HiddenNodes(Fitted), true);
        m_HiddenFromCamera = firstPerson;
        m_HiddenFitted = Fitted;
    }
    m_Placed = true;

    // The measures.
    RightGripErrorMm = LeftGripErrorMm = -1.0f;
    HandToHolsterGripMm = glm::length(glm::vec3(globals[(size_t)m_HandR][3]) - glm::vec3((GunRootInBody(globals, false) * m_GripR)[3])) * 1000.0f;
    if (m_InHand && m_Swap <= 0.0f) {
        RightGripErrorMm = glm::length(glm::vec3(globals[(size_t)m_HandR][3]) - glm::vec3((root * m_GripR)[3])) * 1000.0f;
        if (LeftHandWeight >= 0.999f && !LeftOnMagazine)
            LeftGripErrorMm = glm::length(glm::vec3(globals[(size_t)m_HandL][3]) - glm::vec3((root * m_GripLNow)[3])) * 1000.0f;
    }
    AimErrorDeg = 0.0f;
    if (m_Aiming) {
        const glm::vec3 from(m_MuzzleWorld[3]), bore = -glm::normalize(glm::vec3(m_MuzzleWorld[2]));
        const glm::vec3 to = m_AimPoint - from;
        if (glm::length(to) > 0.05f)
            AimErrorDeg = glm::degrees(std::acos(std::clamp(glm::dot(bore, glm::normalize(to)), -1.0f, 1.0f)));
    }
}

glm::vec2 ThirdPersonWeapon::GripDriftMm(const Anim::Pose& animated) const {
    glm::vec2 out(-1.0f);
    if (!m_Placed || !m_Skel || !m_InHand || m_Swap > 0.0f || animated.size() != (size_t)m_Skel->Count()) return out;
    std::vector<glm::mat4> g;
    Anim::LocalToModel(*m_Skel, animated, g);
    const glm::mat4 root = GunRootInBody(g, true);
    out.x = glm::length(glm::vec3(g[(size_t)m_HandR][3]) - glm::vec3((root * m_GripR)[3])) * 1000.0f;
    if (LeftHandWeight >= 0.999f && !LeftOnMagazine)
        out.y = glm::length(glm::vec3(g[(size_t)m_HandL][3]) - glm::vec3((root * m_GripLNow)[3])) * 1000.0f;
    return out;
}
