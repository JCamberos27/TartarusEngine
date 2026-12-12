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

bool FirstPersonWeapon::Load(const std::string& weaponFile, std::string& error) {
    m_DefLoaded = false;
    WeaponDefinition def;
    if (!WeaponDefinition::LoadFile(ProjectPaths::Resolve(weaponFile), def, error)) return false;
    m_Def = std::move(def);
    m_File = weaponFile;
    m_DefLoaded = true;
    // Gun feel: the recoil tuning. A missing or bad file leaves the gun without recoil (logged), not unloaded.
    m_HasRecoil = false;
    if (!m_Def.Feel.Recoil.empty()) {
        std::ifstream in(ProjectPaths::Resolve(m_Def.Feel.Recoil), std::ios::binary);
        nlohmann::json j = in ? nlohmann::json::parse(in, nullptr, false) : nlohmann::json();
        std::string why;
        if (!in) why = "can't open it";
        else if (j.is_discarded() || !j.is_object() || !j.contains("recoil")) why = "not a recoil file";
        else if (RecoilAnimData::FromJson(j["recoil"], m_RecoilData, &why)) m_HasRecoil = true;
        if (!m_HasRecoil) Log::Warn("[Weapon] " + m_Def.DisplayName + ": no recoil, " + m_Def.Feel.Recoil + ": " + why);
    }
    m_HasSway = false;
    if (!m_Def.Feel.Sway.empty()) {
        std::string why;
        m_HasSway = WeaponSwayAsset::LoadFile(ProjectPaths::Resolve(m_Def.Feel.Sway), m_SwayData, &why);
        if (!m_HasSway) Log::Warn("[Weapon] " + m_Def.DisplayName + ": no sway, " + why);
    }
    m_HasShake = false;
    if (!m_Def.Feel.CameraShake.empty()) {
        std::string why;
        m_HasShake = CameraShakeAsset::LoadFile(ProjectPaths::Resolve(m_Def.Feel.CameraShake), m_ShakeData, &why);
        if (!m_HasShake) Log::Warn("[Weapon] " + m_Def.DisplayName + ": no camera shake, " + why);
    }
    m_HasMuzzleFx = false;
    if (!m_Def.Feel.MuzzleFx.empty()) {
        std::string why;
        m_HasMuzzleFx = MuzzleFxAsset::LoadFile(ProjectPaths::Resolve(m_Def.Feel.MuzzleFx), m_MuzzleData, &why);
        if (!m_HasMuzzleFx) Log::Warn("[Weapon] " + m_Def.DisplayName + ": no muzzle fx, " + why);
    }
    // The muzzle devices' own effects (a suppressor's smoke): played in place of the gun's bore bursts while fitted.
    m_DeviceFx.assign(m_Def.Attachments.size(), std::nullopt);
    for (size_t i = 0; i < m_Def.Attachments.size(); ++i) {
        const WeaponAttachment& a = m_Def.Attachments[i];
        if (a.MuzzleFx.empty()) continue;
        std::string why;
        MuzzleFxAsset fx;
        if (MuzzleFxAsset::LoadFile(ProjectPaths::Resolve(a.MuzzleFx), fx, &why)) m_DeviceFx[i] = std::move(fx);
        else Log::Warn("[Weapon] " + m_Def.DisplayName + ": " + a.Name + " has no muzzle fx (the gun's, scaled), " + why);
    }
    return true;
}

std::vector<std::string> FirstPersonWeapon::ClipFiles() const {
    std::vector<std::string> out;
    if (!m_DefLoaded) return out;
    const WeaponFirstPersonView& v = m_Def.FirstPerson;
    auto add = [&](const std::string& rel) {
        if (!rel.empty() && FileOnDisk(rel)) out.push_back(ProjectPaths::Resolve(rel));
    };
    for (const std::string* rel : {&v.IdleClip, &v.AimClip, &v.Move.WalkClip, &v.Move.SprintInClip, &v.Move.SprintClip,
                                   &v.Move.SprintOutClip})
        add(*rel);
    for (const WeaponAction& a : m_Def.Actions) {
        add(a.FirstPerson.Arms);
        add(a.FirstPerson.Weapon);
        add(a.FirstPerson.LastShotWeapon);
    }
    return out;
}

bool FirstPersonWeapon::BindClip(const std::string& rel, const Model& target, WeaponClipBinding& out,
                                 std::string& error) const {
    if (rel.empty()) return true;
    std::string why;
    auto clip = WeaponClip::Load(ProjectPaths::Resolve(rel), why);
    if (!clip) {
        error = rel + ": " + why;
        return false;
    }
    if (!out.Bind(clip, target)) {
        error = rel + ": names no node of " + target.Path();
        return false;
    }
    return true;
}

bool FirstPersonWeapon::Spawn(World& world, AssetLibrary& assets) {
    if (m_Spawned) return true;
    if (!m_DefLoaded || m_SpawnFailed) return false;
    m_Hits.reserve(256); // the most a step keeps (FirstPersonWeaponFire): a shot allocates nothing for its hits and cases
    m_Ejections.reserve(64);
    auto fail = [&](const std::string& why) {
        Log::Info("[Weapon] " + m_Def.Id + ": first-person weapon off (" + why + ")");
        m_SpawnFailed = true;
        m_Arms.reset();
        m_Weapon.reset();
        m_Actions.clear();
        return false;
    };
    // The models and clips are asset payloads, not in git: a checkout without them plays on without the gun.
    for (const std::string* rel : {&m_Def.ArmsModel, &m_Def.WeaponModel, &m_Def.FirstPerson.IdleClip})
        if (!FileOnDisk(*rel)) return fail(*rel + " is not on disk");

    m_Arms = assets.InstantiateModel(ProjectPaths::Resolve(m_Def.ArmsModel));
    m_Weapon = assets.InstantiateModel(ProjectPaths::Resolve(m_Def.WeaponModel));
    if (!m_Arms || !m_Weapon || !m_Arms->IsSkinned() || !m_Weapon->IsSkinned())
        return fail("the arms or the weapon model did not import as a skinned rig");
    const WeaponFirstPersonView& v = m_Def.FirstPerson;
    m_SocketNode = m_Arms->NodeIndex(v.Socket);
    m_AnchorNode = m_Arms->NodeIndex(v.AnchorBone);
    m_WeaponRootNode = m_Weapon->NodeIndex(v.WeaponRoot);
    m_HandLNode = m_Arms->NodeIndex("hand_l");
    m_HandRNode = m_Arms->NodeIndex("hand_r");
    m_UpperLNode = m_Arms->NodeIndex("upperarm_l");
    m_LowerLNode = m_Arms->NodeIndex("lowerarm_l");
    m_UpperRNode = m_Arms->NodeIndex("upperarm_r");
    m_LowerRNode = m_Arms->NodeIndex("lowerarm_r");
    m_ArmsParents.assign((size_t)m_Arms->NodeCount(), -1);
    for (int i = 0; i < m_Arms->NodeCount(); ++i) m_ArmsParents[(size_t)i] = m_Arms->NodeParent(i);
    if (m_SocketNode < 0 || m_AnchorNode < 0 || m_WeaponRootNode < 0)
        return fail("the socket, anchor or weapon root bone is missing from the rigs");

    std::string err;
    if (!BindClip(v.IdleClip, *m_Arms, m_IdleClip, err) || !BindClip(v.AimClip, *m_Arms, m_AimClip, err)) return fail(err);
    // The movement clips are optional: one not on disk leaves that movement on the idle.
    m_Move = MovementLayer{};
    m_Move.BlendTime = v.Move.BlendTime;
    m_Move.PhaseOffset = v.Move.PhaseOffset;
    {
        using C = MovementLayer::Clip;
        const std::pair<C, const std::string*> moves[] = {{C::Walk, &v.Move.WalkClip},
                                                          {C::SprintIn, &v.Move.SprintInClip},
                                                          {C::Sprint, &v.Move.SprintClip},
                                                          {C::SprintOut, &v.Move.SprintOutClip}};
        for (const auto& [c, rel] : moves) {
            WeaponClipBinding& b = m_MoveClips[(int)c];
            b = WeaponClipBinding{};
            if (rel->empty() || !FileOnDisk(*rel)) continue;
            if (!BindClip(*rel, *m_Arms, b, err)) return fail(err);
            m_Move.Length[(int)c] = b.Valid() ? b.Clip()->Length() : 0.0f;
        }
    }
    m_Actions.clear();
    for (const WeaponAction& a : m_Def.Actions) {
        // Looked up by the id's hash from here on: two ids that hash alike would share a rig, so refuse them.
        auto [slot, added] = m_Actions.try_emplace(StringId{a.Id});
        ActionClips& c = slot->second;
        if (!added && c.Id != a.Id) return fail("actions '" + c.Id + "' and '" + a.Id + "' hash to the same id");
        c.Id = a.Id;
        c.Def = &a;
        c.KeepGrip = a.KeepGrip;
        for (const WeaponEvent& e : a.Events)
            c.Racks |= e.Name == "chamber" || e.Name == "bolt_release" || e.Name == "round_in";
        if (!a.FirstPerson.Arms.empty() && FileOnDisk(a.FirstPerson.Arms) && !BindClip(a.FirstPerson.Arms, *m_Arms, c.Arms, err))
            return fail(err);
        if (!a.FirstPerson.Weapon.empty() && FileOnDisk(a.FirstPerson.Weapon) &&
            !BindClip(a.FirstPerson.Weapon, *m_Weapon, c.Weapon, err))
            return fail(err);
        if (!a.FirstPerson.LastShotWeapon.empty() && FileOnDisk(a.FirstPerson.LastShotWeapon) &&
            !BindClip(a.FirstPerson.LastShotWeapon, *m_Weapon, c.LastShot, err))
            return fail(err);
        float length = a.FirstPerson.Timing.Length;
        if (!(length > 0.0f))
            length = c.Arms.Valid() ? c.Arms.Clip()->Length() : c.Weapon.Valid() ? c.Weapon.Clip()->Length() : a.Duration;
        std::string why;
        if (!WeaponTimeWarp::Build(a.Duration, a.Events, length, a.FirstPerson.Timing.Events, c.Warp, &why))
            return fail("actions." + a.Id + ": " + why);
    }

    m_Arms->BindLocalPose(m_ArmsBind);
    // The walk's average pose over its loop (rotations: the sign-aligned mean, renormalised).
    m_WalkMean.clear();
    m_AdsWalk = 0.0f;
    if (const WeaponClipBinding& walk = m_MoveClips[(int)MovementLayer::Clip::Walk]; walk.Valid() && m_Move.Has(MovementLayer::Clip::Walk)) {
        constexpr int kSamples = 48;
        const float len = m_Move.Length[(int)MovementLayer::Clip::Walk];
        std::vector<LocalTRS> sample, sum = m_ArmsBind;
        std::vector<glm::vec4> rot(m_ArmsBind.size(), glm::vec4(0.0f));
        for (LocalTRS& t : sum) t.T = glm::vec3(0.0f);
        for (int k = 0; k < kSamples; ++k) {
            sample = m_ArmsBind;
            walk.Apply(len * (float)k / (float)kSamples, sample);
            for (size_t i = 0; i < sample.size(); ++i) {
                sum[i].T += sample[i].T / (float)kSamples;
                glm::vec4 q(sample[i].R.x, sample[i].R.y, sample[i].R.z, sample[i].R.w);
                if (k > 0 && glm::dot(q, rot[i]) < 0.0f) q = -q;
                rot[i] += q;
            }
        }
        for (size_t i = 0; i < sum.size(); ++i)
            if (glm::length(rot[i]) > 1e-6f) sum[i].R = glm::normalize(glm::quat(rot[i].w, rot[i].x, rot[i].y, rot[i].z));
        m_WalkMean = std::move(sum);
    }
    m_Weapon->BindLocalPose(m_WeaponBind);
    FindLockedNodes();
    FindMechanics();
    // The references the rig hangs by: the anchor in the idle's first frame, the sight in the aim's first frame.
    {
        std::vector<LocalTRS> pose = m_ArmsBind;
        m_IdleClip.Apply(0.0f, pose);
        m_Arms->SetLocalPose(pose);
        glm::mat4 anchor(1.0f);
        m_Arms->NodeModelTransform(m_AnchorNode, anchor);
        m_HipAnchor = glm::vec3(anchor[3]);
        m_IdleHands = HandsInSocket(pose);
        m_RestGunFraming = -1;
        // Each loop's step dip: where the gun is lowest on screen, from its rise and fall twice a loop (the loop's second
        // harmonic; the first is the sway from side to side, once a stride).
        {
            const glm::mat4 held = v.HasCamera ? glm::inverse(anchor * v.Camera.Matrix()) : v.View.Matrix();
            const glm::vec3 up = glm::normalize(glm::inverse(glm::mat3(held)) * glm::vec3(0.0f, 1.0f, 0.0f));
            for (MovementLayer::Clip c : {MovementLayer::Clip::Walk, MovementLayer::Clip::Sprint}) {
                const WeaponClipBinding& b = m_MoveClips[(int)c];
                const float len = m_Move.Length[(int)c];
                m_Move.Dip[(int)c] = 0.0f;
                if (!b.Valid() || !(len > 0.0f)) continue;
                constexpr int kSamples = 64;
                float re = 0.0f, im = 0.0f;
                for (int k = 0; k < kSamples; ++k) {
                    std::vector<LocalTRS> p = m_ArmsBind;
                    b.Apply(len * (float)k / (float)kSamples, p);
                    m_Arms->SetLocalPose(p);
                    glm::mat4 s(1.0f);
                    m_Arms->NodeModelTransform(m_SocketNode, s);
                    const float y = glm::dot(glm::vec3(s[3]), up);
                    const float a = 4.0f * glm::pi<float>() * (float)k / (float)kSamples;
                    re += y * std::cos(a);
                    im += y * std::sin(a);
                }
                // y ~ A cos(4 pi u - phi), phi = atan2(im, re): highest at u = phi / 4 pi, lowest a quarter loop on.
                float dip = (std::atan2(im, re) + glm::pi<float>()) / (4.0f * glm::pi<float>());
                dip -= 0.5f * std::floor(dip / 0.5f);
                m_Move.Dip[(int)c] = dip;
            }
            m_Arms->SetLocalPose(pose);
            Log::Info("[Weapon] " + m_Def.DisplayName + " step dips: walk " + std::to_string(m_Move.Dip[(int)MovementLayer::Clip::Walk]) +
                      ", sprint " + std::to_string(m_Move.Dip[(int)MovementLayer::Clip::Sprint]) + " of the loop");
        }
        if (m_HandRNode >= 0) {
            glm::mat4 socket(1.0f), hand(1.0f);
            m_Arms->NodeModelTransform(m_SocketNode, socket);
            m_Arms->NodeModelTransform(m_HandRNode, hand);
            m_GripRef = glm::vec3(glm::inverse(socket) * hand[3]);
            // Which actions let go of the grip (an inspect turning the gun over in the other hand): sampled at 30 Hz.
            for (auto& [key, ac] : m_Actions) {
                ac.HoldsGrip = true;
                if (!ac.Arms.Valid()) continue;
                const float len = ac.Arms.Clip()->Length();
                for (float t = 0.0f; t <= len + 1e-4f && ac.HoldsGrip; t += 1.0f / 30.0f) {
                    std::vector<LocalTRS> p = m_ArmsBind;
                    ac.Arms.Apply(std::min(t, len), p);
                    m_Arms->SetLocalPose(p);
                    glm::mat4 s(1.0f), hr(1.0f);
                    m_Arms->NodeModelTransform(m_SocketNode, s);
                    m_Arms->NodeModelTransform(m_HandRNode, hr);
                    if (glm::length(glm::vec3(glm::inverse(s) * hr[3]) - m_GripRef) > 0.002f) ac.HoldsGrip = false;
                }
                if (!ac.HoldsGrip) Log::Info("[Weapon] " + m_Def.Id + " " + ac.Id + ": the right hand lets go of the grip");
            }
            m_Arms->SetLocalPose(pose);
            MeasureHandGrip();
        }
        if (m_AimClip.Valid()) {
            pose = m_ArmsBind;
            m_AimClip.Apply(0.0f, pose);
            m_Arms->SetLocalPose(pose);
        }
        m_SightRef = glm::mat4(1.0f);
        m_EyeFromAnchor = glm::vec3(0.0f);
        if (!v.Sight.Bone.empty()) {
            m_Weapon->SetLocalPose(m_WeaponBind);
            glm::mat4 socket(1.0f), root(1.0f), bone(1.0f);
            m_Arms->NodeModelTransform(m_SocketNode, socket);
            m_Weapon->NodeModelTransform(m_WeaponRootNode, root);
            if (!m_Weapon->NodeTransform(v.Sight.Bone, bone)) return fail("sight bone '" + v.Sight.Bone + "' is missing");
            m_SightRef = socket * v.Mount.Matrix() * glm::inverse(root) * bone * v.Sight.Offset.Matrix();
            // The eye the clips were authored around: where the aim pose lines the sights up, from its anchor bone.
            glm::mat4 aimAnchor(1.0f);
            m_Arms->NodeModelTransform(m_AnchorNode, aimAnchor);
            m_EyeFromAnchor = glm::vec3(m_SightRef[3]) - glm::vec3(aimAnchor[3]);
        }
    }
    m_SpareNodes.clear();
    for (const std::string& b : v.SpareMagazineBones)
        if (const int n = m_Weapon->NodeIndex(b); n >= 0) m_SpareNodes.push_back(n);
    m_SpareHidden = false;
    m_Arms->SetViewModelDepth(ViewModelDepth);
    m_Weapon->SetViewModelDepth(ViewModelDepth);

    auto make = [&](const std::shared_ptr<Model>& model, const char* name) {
        const entt::entity e = world.CreateModelEntity(model, glm::vec3(0.0f), glm::vec3(0.0f), glm::vec3(1.0f), name);
        auto& rc = world.Registry.get<RenderableComponent>(e);
        MaterialSlots slots = world.MaterialsOf(rc);
        assets.ApplyMaterialRemap(*model, slots);
        world.SetMaterials(rc, std::move(slots));
        rc.CastShadows = RenderableComponent::ShadowCasting::Off; // shadows come from the third-person body only
        world.Registry.emplace<HiddenInSceneTag>(e);  // the Scene view shows the world, not the player's hands
        world.Registry.emplace<SceneLockedTag>(e);
        world.Registry.emplace<DeactivatedTag>(e);    // shown by the first Update that wants it
        return e;
    };
    m_ArmsEntity = make(m_Arms, "FP Arms (runtime)");
    m_WeaponEntity = make(m_Weapon, "FP Weapon (runtime)");
    m_Attach.Spawn(world, assets, m_Def, *m_Weapon, ViewModelDepth);
    m_Attach.SetViewModelScale(m_ViewModelScale);
    if (m_Fitted >= (int)m_Def.Attachments.size()) m_Fitted = -1;
    RefreshHiddenNodes();
    m_SceneLoads = world.SceneLoads;
    m_Visible = false;
    m_ArmsShown = false;
    m_RigLive = false;
    m_Spawned = true;
    m_Controller.Reset(m_Def, /*draw=*/true);
    m_IdleTime = 0.0f;
    m_Aim = 0.0f;
    m_Zoom = m_ZoomRate = 0.0f;
    m_Kick = 0.0f;
    m_FireArms = true;
    m_HaveEyeLead = false;
    m_Recoil = RecoilAnimation{};
    m_SemiRelease = -1.0f;
    m_SinceShot = 1e9f;
    m_PutAway = false;
    m_ViewKick = glm::vec2(0.0f);
    m_Shake.Reset();
    m_ShakePose = CameraEffectPose{};
    if (m_HasMuzzleFx) {
        m_MuzzleFx.Load(m_MuzzleData, &assets);
        m_DeviceIndex.assign(m_DeviceFx.size(), 0);
        for (size_t i = 0; i < m_DeviceFx.size(); ++i)
            if (m_DeviceFx[i]) m_DeviceIndex[i] = m_MuzzleFx.AddDevice(*m_DeviceFx[i], &assets);
        m_MuzzleFx.Spawn(world);
    }
    FitMuzzleFx();
    m_Shots.clear();
    m_Tracers.Clear();
    m_Hits.clear();
    m_Ejections.clear();
    m_Spent = m_EjectSlot = 0;
    m_BaseAction = StringId{};
    m_BaseFade = 1.0f;
    m_BaseShownArms.clear();
    Log::Info("[Weapon] " + m_Def.DisplayName + " (" + m_Def.Id + ") ready: " + std::to_string(m_Controller.Ammo().Total()) +
              " rounds");
    return true;
}

void FirstPersonWeapon::Despawn(World& world) {
    if (!m_Spawned) return;
    // A scene load since the spawn cleared the registry (and the handles with it).
    if (world.SceneLoads == m_SceneLoads) {
        if (world.Registry.valid(m_ArmsEntity)) world.DestroyEntityAndChildren(m_ArmsEntity);
        if (world.Registry.valid(m_WeaponEntity)) world.DestroyEntityAndChildren(m_WeaponEntity);
    }
    m_ArmsEntity = m_WeaponEntity = entt::null;
    m_Attach.Despawn(world);
    m_MuzzleFx.Despawn(world);
    m_Arms.reset();
    m_Weapon.reset();
    m_Actions.clear();
    m_Spawned = false;
    m_SpawnFailed = false;
    m_Holding = false;
    m_Shots.clear();
    m_Tracers.Clear();
    m_Hits.clear();
    m_Ejections.clear();
    m_Spent = m_EjectSlot = 0;
}

void FirstPersonWeapon::Hold(const std::string& action, float time, float aim) {
    m_Holding = true;
    m_HoldAction = StringId{action};
    m_HoldTime = time;
    m_HoldAim = std::clamp(aim, 0.0f, 1.0f);
}

float FirstPersonWeapon::ViewModelScaleFor(float worldFov) const {
    const WeaponFirstPersonView& v = m_Def.FirstPerson;
    if (!OldFraming || !(v.ViewModelFov > 0.0f) || !(worldFov > 0.0f && worldFov < 179.0f)) return 1.0f;
    // The old ZoomedFov: the half-angle's tangent narrowed by the zoom as the sights come up.
    const float own = std::tan(glm::radians(v.ViewModelFov) * 0.5f);
    const float zoomed = own + (own / v.AimViewModelZoom - own) * Smooth01(m_Aim);
    return std::tan(glm::radians(worldFov) * 0.5f) / zoomed;
}

void FirstPersonWeapon::SetViewModelScale(float scale) {
    if (!std::isfinite(scale) || !(scale > 0.0f)) scale = 1.0f;
    m_ViewModelScale = scale;
    if (m_Arms) m_Arms->SetViewModelScale(scale);
    if (m_Weapon) m_Weapon->SetViewModelScale(scale);
    m_MuzzleFx.ViewModelScale = scale;
    m_Attach.SetViewModelScale(scale);
}

float WeaponZoomedFov(float fov, float zoom, float t) {
    if (t <= 0.0f || zoom <= 1.0f) return fov;
    const float full = std::tan(glm::radians(fov) * 0.5f);
    const float half = glm::mix(full, full / zoom, std::min(t, 1.0f));
    return glm::degrees(2.0f * std::atan(half));
}

void WeaponZoomSpring(float& zoom, float& rate, float target, float time, float dt) {
    if (!(time > 0.0f)) {
        zoom = target;
        rate = 0.0f;
        return;
    }
    if (!(dt > 0.0f)) return;
    const float w = 4.7f / time; // about 98% settled after `time`
    const float x = zoom - target;
    const float e = std::exp(-w * dt);
    const float next = (x + (rate + w * x) * dt) * e;
    rate = (rate - (rate + w * x) * w * dt) * e;
    zoom = std::clamp(target + next, 0.0f, 1.0f);
}

float FirstPersonWeapon::FovScale(float baseFov) const {
    const WeaponFirstPersonView& v = m_Def.FirstPerson;
    if (v.AimZoom > 0.0f) return baseFov > 0.0f ? WeaponZoomedFov(baseFov, v.AimZoom, m_Zoom) / baseFov : 1.0f;
    return 1.0f + (v.AimFovScale - 1.0f) * Smooth01(m_Aim);
}

float FirstPersonWeapon::LookScale(float baseFov) const {
    if (!(baseFov > 0.0f)) return 1.0f;
    const float fov = baseFov * FovScale(baseFov);
    return std::tan(glm::radians(fov) * 0.5f) / std::tan(glm::radians(baseFov) * 0.5f);
}

void FirstPersonWeapon::LogEvent(const WeaponEventRecord& e) const {
    char line[160];
    std::snprintf(line, sizeof(line), "[Weapon] %s %s @ %.3f s  ammo %d", e.Action.c_str(), e.Event.c_str(), e.Time,
                  e.AmmoAfter);
    Log::Info(line);
}

bool FirstPersonWeapon::FillFromBox(const std::string& caliber) {
    if (caliber.empty() || m_Def.Caliber != caliber) return false;
    WeaponAmmo a = m_Controller.Ammo();
    a.Magazine = m_Def.Fire.Magazine;
    m_Controller.SetAmmo(a);
    Log::Info("[Weapon] " + m_Def.DisplayName + " filled from a box of " + caliber + ": " + std::to_string(a.Total()) + " rounds");
    return true;
}

void FirstPersonWeapon::RefreshHiddenNodes() {
    if (!m_Weapon) return;
    std::vector<int> nodes = m_SpareHidden ? m_SpareNodes : std::vector<int>{};
    for (int n : m_Attach.HiddenNodes(m_Fitted)) nodes.push_back(n);
    m_Weapon->SetCameraHiddenNodes(nodes);
}

void FirstPersonWeapon::FitMuzzleFx() {
    const bool on = m_Fitted >= 0 && m_Fitted < (int)m_DeviceIndex.size();
    m_MuzzleFx.Fit(on ? m_DeviceIndex[(size_t)m_Fitted] : 0, m_Attach.FlashScale(m_Fitted), m_Attach.MuzzleAdvance(m_Fitted));
}

void FirstPersonWeapon::SetFitted(int index) {
    if (index < -1 || index >= (int)m_Def.Attachments.size()) index = -1;
    if (index == m_Fitted) return;
    m_Fitted = index;
    FitMuzzleFx();
    RefreshHiddenNodes();
    Log::Info("[Weapon] " + m_Def.DisplayName + ": " +
              (m_Fitted < 0 ? std::string("nothing fitted") : m_Def.Attachments[(size_t)m_Fitted].Name + " on"));
}

bool FirstPersonWeapon::ToggleSlot(const std::string& slot) {
    for (int i = 0; i < (int)m_Def.Attachments.size(); ++i)
        if (m_Def.Attachments[(size_t)i].Slot == slot) {
            const bool on = m_Fitted >= 0 && m_Def.Attachments[(size_t)m_Fitted].Slot == slot;
            SetFitted(on ? -1 : i);
            return true;
        }
    return false;
}

std::string FirstPersonWeapon::ShotSound() const {
    return m_Fitted >= 0 ? m_Def.Attachments[(size_t)m_Fitted].ShotSound : std::string();
}
