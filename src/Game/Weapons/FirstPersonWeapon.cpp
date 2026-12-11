#include "FirstPersonWeapon.h"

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

namespace {
constexpr float kShotLineSeconds = 1.5f;

float Smooth01(float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

void BlendPose(std::vector<LocalTRS>& a, const std::vector<LocalTRS>& b, float w) {
    const size_t n = std::min(a.size(), b.size());
    for (size_t i = 0; i < n; ++i) {
        a[i].T = glm::mix(a[i].T, b[i].T, w);
        a[i].R = glm::slerp(a[i].R, b[i].R, w);
        a[i].S = glm::mix(a[i].S, b[i].S, w);
    }
}

glm::mat4 Rigid(const glm::vec3& t, const glm::quat& r) {
    glm::mat4 m = glm::mat4_cast(r);
    m[3] = glm::vec4(t, 1.0f);
    return m;
}

glm::quat RotationOf(const glm::mat4& m) {
    return glm::normalize(glm::quat_cast(glm::mat3(glm::normalize(glm::vec3(m[0])), glm::normalize(glm::vec3(m[1])),
                                                   glm::normalize(glm::vec3(m[2])))));
}

// A node's model transform in a local pose (its chain only).
glm::mat4 ModelOf(const std::vector<LocalTRS>& pose, const std::vector<int>& parents, int i) {
    glm::mat4 m(1.0f);
    for (; i >= 0; i = parents[(size_t)i]) m = pose[(size_t)i].ToMatrix() * m;
    return m;
}

glm::mat4 BlendRigidMat(const glm::mat4& a, const glm::mat4& b, float w) {
    return Rigid(glm::mix(glm::vec3(a[3]), glm::vec3(b[3]), w), glm::slerp(RotationOf(a), RotationOf(b), w));
}

bool FileOnDisk(const std::string& rel) {
    std::error_code ec;
    return std::filesystem::is_regular_file(ProjectPaths::Resolve(rel), ec);
}

void SetShown(World& world, entt::entity e, bool shown) {
    if (!world.Registry.valid(e)) return;
    if (shown) world.Registry.remove<DeactivatedTag>(e);
    else world.Registry.emplace_or_replace<DeactivatedTag>(e);
}

// A loop of `len` s (two steps: a dip each half) at `time`, moved on `dt` in step with the legs: at their stride rate,
// and drawn toward the phase that puts its dip (`dip`, a share of the loop) on a footfall (`phase`, 0..1, plus the
// rate's share of this frame: the body's phase is a frame old). Either footfall will do (the loop's two steps look
// alike), so the pull is never more than a quarter loop. `snap` jumps there (a switch, under its fade; or unseen).
float StrideLockedTime(float time, float len, float dip, float phase, float rate, float dt, bool snap) {
    if (!(len > 0.0f)) return 0.0f;
    float u = time / len;
    const float step = rate * dt;
    const float want = dip + phase + step;
    float err = want - (u + step);
    err -= 0.5f * std::floor(err / 0.5f + 0.5f); // to the nearer footfall: [-0.25, 0.25)
    if (snap) u += step + err;
    else u += step + std::clamp(err * std::min(1.0f, dt / 0.25f), -0.35f * step, 0.35f * step);
    u -= std::floor(u);
    return u * len;
}
} // namespace

void FirstPersonWeapon::MovementLayer::Step(Movement want, bool free, float dt, float stridePhase, float strideRate) {
    using C = Clip;
    Switched = false;
    dt = std::max(dt, 0.0f);
    const bool stride = StrideLock && stridePhase >= 0.0f && strideRate > 0.0f;
    bool snap = Weight <= 0.0f; // unseen: straight into step
    auto to = [&](C c) {
        if (c == Current) return;
        Current = c;
        Time = 0.0f;
        Fade = Weight > 0.0f && BlendTime > 0.0f ? 0.0f : 1.0f;
        Switched = true;
        snap = true; // under the switch's fade
    };
    const bool sprinting = Current == C::SprintIn || Current == C::Sprint;
    const C out = Has(C::SprintOut) ? C::SprintOut : C::None;
    // What the legs ask for (a clip that isn't bound shows the idle: None).
    if (want == Movement::Sprint && Has(C::Sprint)) {
        if (!sprinting) to(Has(C::SprintIn) ? C::SprintIn : C::Sprint);
    } else if (want == Movement::Walk && Has(C::Walk)) {
        if (sprinting) to(out == C::None ? C::Walk : out);
        else if (Current != C::SprintOut) to(C::Walk);
    } else if (sprinting) {
        to(out);
    }
    // Play on; the one-shots hand over at their end (the overflow carried into the next clip). The loops keep step with
    // the legs when there is a stride to keep to.
    const bool loopNow = Current == C::Walk || Current == C::Sprint;
    if (stride && loopNow) {
        Time = StrideLockedTime(Time, Length[(int)Current], Dip[(int)Current], stridePhase - PhaseOffset, strideRate, dt, snap);
    } else {
        Time += dt;
        for (int guard = 0; guard < 4; ++guard) {
            const float len = Length[(int)Current];
            if (Current == C::None || !(len > 0.0f) || Time < len) break;
            if (Current == C::Walk || Current == C::Sprint) {
                Time = std::fmod(Time, len);
                break;
            }
            const float over = Time - len;
            if (Current == C::SprintIn) to(C::Sprint);
            else to(want == Movement::Walk && Has(C::Walk) ? C::Walk : C::None);
            Time = over;
            if (stride && (Current == C::Walk || Current == C::Sprint)) {
                // Handed over to a loop: straight into step (under the switch's fade).
                Time = StrideLockedTime(0.0f, Length[(int)Current], Dip[(int)Current], stridePhase - PhaseOffset, strideRate, dt, true);
                break;
            }
        }
    }
    if (Fade < 1.0f) Fade = BlendTime > 0.0f ? std::min(1.0f, Fade + dt / BlendTime) : 1.0f;
    // In while the arms are free and a clip is wanted (SprintOut runs to its end); out otherwise.
    const bool wanted = Current == C::SprintOut || (Current == C::Walk && want == Movement::Walk) ||
                        ((Current == C::SprintIn || Current == C::Sprint) && want == Movement::Sprint);
    const float goal = free && Current != C::None && wanted ? 1.0f : 0.0f;
    const float step = BlendTime > 0.0f ? dt / BlendTime : 1.0f;
    Weight = goal > Weight ? std::min(goal, Weight + step) : std::max(goal, Weight - step);
    // Eased out with nothing to come back to: rest.
    if (Weight <= 0.0f && free && !wanted && Current != C::None) to(C::None);
}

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
        ActionClips& c = m_Actions[a.Id];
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
            for (auto& [id, ac] : m_Actions) {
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
                if (!ac.HoldsGrip) Log::Info("[Weapon] " + m_Def.Id + " " + id + ": the right hand lets go of the grip");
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
        assets.ApplyMaterialRemap(*model, rc.Materials);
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
    m_MuzzleFx.FlashScale = m_Attach.FlashScale(m_Fitted);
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
        m_MuzzleFx.Spawn(world);
    }
    m_Shots.clear();
    m_Tracers.Clear();
    m_Hits.clear();
    m_Ejections.clear();
    m_Spent = m_EjectSlot = 0;
    m_BaseAction.clear();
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
    m_HoldAction = action;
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

namespace {
const std::string kNoAction;
}



std::string FirstPersonWeapon::DescribeRig() const {
    std::string out;
    char line[256];
    const auto moved = [&](const char* what, const WeaponClipBinding& b, const std::vector<LocalTRS>& bind, const Model& m) {
        if (!b.Valid()) return;
        const float len = b.Clip()->Length();
        std::vector<LocalTRS> first = bind, pose = bind;
        b.Apply(0.0f, first);
        std::vector<float> mm(first.size(), 0.0f), deg(first.size(), 0.0f);
        for (int k = 1; k <= 60; ++k) {
            pose = bind;
            b.Apply(len * (float)k / 60.0f, pose);
            for (size_t i = 0; i < pose.size(); ++i) {
                mm[i] = std::max(mm[i], 1000.0f * glm::length(pose[i].T - first[i].T));
                deg[i] = std::max(deg[i], glm::degrees(2.0f * std::acos(std::clamp(std::fabs(glm::dot(pose[i].R, first[i].R)), 0.0f, 1.0f))));
            }
        }
        std::snprintf(line, sizeof(line), "  %s (%.2f s):", what, len);
        out += line;
        for (size_t i = 0; i < mm.size(); ++i)
            if (mm[i] > 0.5f || deg[i] > 1.0f) {
                std::snprintf(line, sizeof(line), " %s %.0fmm/%.0fdeg;", m.NodeName((int)i).c_str(), mm[i], deg[i]);
                out += line;
            }
        out += '\n';
    };
    if (m_Weapon) {
        out += "weapon nodes:";
        for (int i = 0; i < m_Weapon->NodeCount(); ++i) out += " " + m_Weapon->NodeName(i);
        out += '\n';
    }
    if (m_Arms) {
        out += "arms finger nodes:";
        for (int i = 0; i < m_Arms->NodeCount(); ++i) {
            std::string n = m_Arms->NodeName(i), low = n;
            for (char& ch : low) ch = (char)std::tolower((unsigned char)ch);
            if (low.find("index") != std::string::npos || low.find("finger") != std::string::npos || low.find("thumb") != std::string::npos)
                out += " " + n + "(bone " + std::to_string(m_Arms->NodeBoneId(i)) + ", parent " +
                       (m_Arms->NodeParent(i) >= 0 ? m_Arms->NodeName(m_Arms->NodeParent(i)) : std::string("-")) + ")";
        }
        out += '\n';
    }
    for (const auto& [id, c] : m_Actions) {
        if (m_Weapon) moved((id + " weapon").c_str(), c.Weapon, m_WeaponBind, *m_Weapon);
        if (m_Weapon) moved((id + " last shot").c_str(), c.LastShot, m_WeaponBind, *m_Weapon);
        if (m_Arms) moved((id + " arms").c_str(), c.Arms, m_ArmsBind, *m_Arms);
    }
    if (m_Arms && m_IdleClip.Valid()) moved("idle arms", m_IdleClip, m_ArmsBind, *m_Arms);
    // The working parts through each clip that moves them, against the gun's bind pose (the idle's gun): every 1/30 s,
    // mm along their travel and degrees turned.
    if (m_Weapon) {
        for (const auto& [id, c] : m_Actions)
            for (const WeaponClipBinding* b : {&c.Weapon, &c.LastShot}) {
                if (!b->Valid()) continue;
                const float len = b->Clip()->Length();
                for (const char* part : {"Hammer", "Trigger", "Cylinder", "Slide"}) {
                    const int n = m_Weapon->NodeIndex(part);
                    if (n < 0) continue;
                    std::string row;
                    float most = 0.0f;
                    for (float t = 0.0f; t <= len + 1e-4f; t += 1.0f / 30.0f) {
                        std::vector<LocalTRS> pose = m_WeaponBind;
                        b->Apply(t, pose);
                        const LocalTRS& a = pose[(size_t)n];
                        const LocalTRS& r = m_WeaponBind[(size_t)n];
                        const float deg = glm::degrees(2.0f * std::acos(std::clamp(std::fabs(glm::dot(a.R, r.R)), 0.0f, 1.0f)));
                        const float mm = 1000.0f * glm::length(a.T - r.T);
                        most = std::max(most, std::max(deg, mm));
                        std::snprintf(line, sizeof(line), " %.0f", mm > 0.5f ? mm : deg);
                        row += line;
                    }
                    if (most < 0.5f) continue;
                    std::snprintf(line, sizeof(line), "  curve %s%s %s (%s):", id.c_str(), b == &c.LastShot ? " last shot" : "", part,
                                  std::string(part) == "Slide" ? "mm" : "deg");
                    out += line + row + '\n';
                }
            }
    }
    return out;
}
namespace {
float AngleOf(const glm::quat& q) { return 2.0f * std::acos(std::clamp(std::fabs(q.w), 0.0f, 1.0f)); }
int NodeNamed(const Model& m, const char* want) { // case-insensitive
    for (int i = 0; i < m.NodeCount(); ++i) {
        const std::string& n = m.NodeName(i);
        if (n.size() == std::strlen(want) &&
            std::equal(n.begin(), n.end(), want, [](char a, char b) { return std::tolower((unsigned char)a) == std::tolower((unsigned char)b); }))
            return i;
    }
    return -1;
}
} // namespace

void FirstPersonWeapon::FindMechanics() {
    m_TriggerNode = m_HammerNode = m_CylinderNode = -1;
    m_TriggerFull = m_HammerCock = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
    m_CylinderStep = 0.0f;
    m_TriggerPull = 0.0f;
    m_HammerFall = m_CylinderIndex = 1.0f;
    m_CylinderTurns = 0;
    m_MechanicsAction = nullptr;
    m_WasPulling = false;
    m_HaveHandover = m_HandoverFromBody = false;
    m_Handover = 0.0f;
    m_HammerBack = 0.0f;
    m_WeaponParents.assign((size_t)m_Weapon->NodeCount(), -1);
    for (int i = 0; i < m_Weapon->NodeCount(); ++i) m_WeaponParents[(size_t)i] = m_Weapon->NodeParent(i);
    const char* index[3] = {"index_01_r", "index_02_r", "index_03_r"};
    for (int k = 0; k < 3; ++k) m_IndexNodes[k] = m_Arms->NodeIndex(index[k]);
    if (m_IndexNodes[2] >= 0) { // the distal joint's length taken as the middle one's (no end bone); the pad 0.6 along it
        const LocalTRS& d = m_ArmsBind[(size_t)m_IndexNodes[2]];
        m_IndexPad = glm::inverse(d.R) * d.T * 0.6f;
    }
    const int trigger = NodeNamed(*m_Weapon, "trigger");
    const int hammer = m_Def.Fire.Cylinder ? NodeNamed(*m_Weapon, "hammer") : -1;
    const int cylinder = m_Def.Fire.Cylinder ? NodeNamed(*m_Weapon, "cylinder") : -1;
    const auto fit = m_Actions.find("fire");
    const WeaponClipBinding* fire = fit != m_Actions.end() && fit->second.Weapon.Valid() ? &fit->second.Weapon : nullptr;
    // Each part's furthest turn from its rest over the fire clip (the full pull, the full cock); the cylinder's turn from
    // the clip's first frame to its last (a chamber).
    float most[2] = {0.0f, 0.0f};
    if (fire) {
        const float len = fire->Clip()->Length();
        std::vector<LocalTRS> pose;
        glm::quat cylFirst(1.0f, 0.0f, 0.0f, 0.0f);
        for (int k = 0; k <= 120; ++k) {
            pose = m_WeaponBind;
            fire->Apply(len * (float)k / 120.0f, pose);
            const int parts[2] = {trigger, hammer};
            glm::quat* full[2] = {&m_TriggerFull, &m_HammerCock};
            for (int p = 0; p < 2; ++p) {
                if (parts[p] < 0) continue;
                const glm::quat d = glm::normalize(glm::inverse(m_WeaponBind[(size_t)parts[p]].R) * pose[(size_t)parts[p]].R);
                if (AngleOf(d) > most[p]) {
                    most[p] = AngleOf(d);
                    *full[p] = d;
                }
            }
            if (cylinder >= 0 && k == 0) cylFirst = pose[(size_t)cylinder].R;
            if (cylinder >= 0 && k == 120) {
                glm::quat step = glm::normalize(glm::inverse(cylFirst) * pose[(size_t)cylinder].R);
                if (step.w < 0.0f) step = -step;
                const float a = AngleOf(step);
                if (a > glm::radians(10.0f)) {
                    m_CylinderStep = a;
                    m_CylinderAxis = glm::normalize(glm::vec3(step.x, step.y, step.z));
                }
            }
        }
    }
    if (trigger >= 0 && most[0] > glm::radians(2.0f)) m_TriggerNode = trigger;
    else if (trigger >= 0) {
        // The fire clip leaves the trigger alone (the 870): a pull about the gun's side axis, the blade's foot going back.
        m_Weapon->SetLocalPose(m_WeaponBind);
        glm::mat4 muzzle(1.0f), trig(1.0f);
        if (m_Weapon->NodeTransform(m_Def.Muzzle.Bone, muzzle) && m_Weapon->NodeModelTransform(trigger, trig)) {
            muzzle = muzzle * m_Def.Muzzle.Offset.Matrix();
            const glm::vec3 bore = -glm::normalize(glm::vec3(muzzle[2])), up = glm::normalize(glm::vec3(muzzle[1]));
            glm::vec3 side = glm::normalize(glm::cross(bore, up));
            // A point under the pivot must go rearward (against the bore) for a positive turn about `side`.
            if (glm::dot(glm::cross(side, -up), -bore) < 0.0f) side = -side;
            const glm::vec3 local = glm::normalize(glm::inverse(glm::mat3(trig)) * side);
            m_TriggerFull = glm::angleAxis(glm::radians(kTriggerFallbackDegrees), local);
            m_TriggerNode = trigger;
        }
    }
    if (hammer >= 0 && most[1] > glm::radians(5.0f)) m_HammerNode = hammer;
    if (m_CylinderStep > 0.0f) m_CylinderNode = cylinder;
}

void FirstPersonWeapon::StepMechanics(const WeaponInput& input, float dt) {
    const WeaponActionTimeline& tl = m_Controller.Timeline();
    const int shots = m_Controller.ShotsThisStep();
    // The finger is on the trigger at the ready (or firing): held fire holds it back.
    const bool ready = !m_Controller.Holstered() && (!tl.Playing() || tl.Is("fire"));
    // A double action (WeaponFire::DoubleActionPull): the pull's own clock is the controller's; the trigger draws the
    // hammer back and turns the cylinder before the round goes.
    const bool doubleAction = m_Def.Fire.DoubleActionPull > 0.0f;
    // A pull on an empty gun: the trigger goes back all the same, and a double action works the hammer and cylinder.
    bool dry = false;
    if (doubleAction) {
        for (const WeaponEventRecord& e : m_Controller.Events()) dry = dry || e.Event == "dry_fire";
    } else {
        dry = shots == 0 && ready && input.FirePressed && m_Controller.Ammo().Total() == 0;
    }
    const float target = ready && input.FireHeld ? 1.0f : 0.0f;
    m_HammerBack = doubleAction ? m_Controller.Hammer() : 0.0f;
    // A reload that empties the cylinder starts it from its own pose again. Its rounds hang off the cylinder, and a
    // turn kept under the reload clip would swing the one in the hand round the cylinder's axis, away from the fingers
    // (a whole number of chambers: the closed cylinder looks the same either way).
    const WeaponAction* doing = tl.Action();
    if (m_CylinderNode >= 0 && doing && doing != m_MechanicsAction &&
        std::any_of(doing->Events.begin(), doing->Events.end(), [](const WeaponEvent& e) { return e.Name == "mag_out"; })) {
        m_CylinderTurns = 0;
        m_CylinderIndex = 1.0f;
    }
    m_MechanicsAction = doing;
    if (shots > 0 || dry) m_TriggerPull = 1.0f;
    else if (doubleAction && m_Controller.Pulling()) m_TriggerPull = std::max(m_TriggerPull, m_HammerBack);
    else if (m_TriggerPull < target) m_TriggerPull = std::min(target, m_TriggerPull + dt / kTriggerPressSeconds);
    else m_TriggerPull = std::max(target, m_TriggerPull - dt / kTriggerReleaseSeconds);
    if (doubleAction) {
        // The cylinder indexes as the pull starts and is locked by the let-off (kCylinderLockShare of the pull).
        const bool started = m_Controller.Pulling() && !m_WasPulling;
        m_WasPulling = m_Controller.Pulling();
        if (started && m_CylinderNode >= 0) {
            const bool unfinished = m_CylinderIndex >= 0.0f && m_CylinderIndex < CylinderIndexSeconds();
            m_CylinderTurns = (m_CylinderTurns + (unfinished ? 1 : 0)) % 6 + 1;
            m_CylinderIndex = 0.0f;
        } else if (m_CylinderIndex >= 0.0f) {
            m_CylinderIndex = std::min(m_CylinderIndex + dt, 1.0f);
        }
        if (shots > 0 || dry) m_HammerFall = 0.0f;
        else m_HammerFall = std::min(1.0f, m_HammerFall + dt / kHammerFallSeconds);
    } else if (shots > 0 || dry) {
        m_HammerFall = 0.0f;
        if (m_CylinderNode >= 0) {
            const bool unfinished = m_CylinderIndex < CylinderIndexSeconds(); // a turn cut short finishes
            m_CylinderTurns = (m_CylinderTurns + (unfinished ? 1 : 0)) % 6 + 1;
            m_CylinderIndex = -1.0f;
        }
    } else {
        m_HammerFall = std::min(1.0f, m_HammerFall + dt / kHammerFallSeconds);
        // The cylinder turns as the trigger comes forward (the shot was on the press), and stays turned.
        if (m_CylinderIndex < 0.0f) {
            if (m_TriggerPull < kCylinderIndexPull) m_CylinderIndex = 0.0f;
        } else {
            m_CylinderIndex = std::min(m_CylinderIndex + dt, 1.0f);
        }
    }
}

void FirstPersonWeapon::WorkMechanics(const std::string& action, const ActionClips* armsAc, float clipTime) {
    const bool ready = action.empty() || action == "fire";
    const float pull = Smooth01(m_TriggerPull);
    // The cylinder: every chamber turned so far on top of whatever the clip does with it (a fire clip's own pull-turn
    // dropped: it starts on its hammer fall, the turn already made).
    m_CylinderShown = -1.0f;
    if (m_CylinderNode >= 0) {
        LocalTRS& c = m_WeaponPose[(size_t)m_CylinderNode];
        if (action == "fire") c.R = m_WeaponBind[(size_t)m_CylinderNode].R;
        const float index = m_CylinderIndex < 0.0f ? 0.0f
                                                    : RevolverCylinderIndex(m_CylinderIndex, CylinderIndexSeconds(),
                                                                            glm::radians(kCylinderOvertravelDegrees) / m_CylinderStep);
        const float turned = ((float)m_CylinderTurns - 1.0f + index) * m_CylinderStep;
        const float a = m_CylinderTurns > 0 ? turned : 0.0f;
        c.R = glm::normalize(c.R * glm::angleAxis(a, m_CylinderAxis));
        m_CylinderShown = glm::degrees(a);
    }
    m_HammerShown = -1.0f;
    if (m_HammerNode >= 0) {
        LocalTRS& h = m_WeaponPose[(size_t)m_HammerNode];
        // Back as far as the trigger has drawn it (a double action's pull), or falling from full cock after the let-off.
        const float back = std::max(m_HammerBack, m_HammerFall < 1.0f ? 1.0f - Smooth01(m_HammerFall) : 0.0f);
        if (back > 0.0f && ready)
            h.R = glm::normalize(m_WeaponBind[(size_t)m_HammerNode].R * glm::slerp(glm::quat(1.0f, 0.0f, 0.0f, 0.0f), m_HammerCock, back));
        m_HammerShown = glm::degrees(AngleOf(glm::inverse(m_WeaponBind[(size_t)m_HammerNode].R) * h.R));
    }
    m_FingerCurl = m_FingerOff = 0.0f;
    if (m_TriggerNode < 0 || !ready) return;
    const size_t t = (size_t)m_TriggerNode;
    const LocalTRS trigRest = m_WeaponBind[t]; // forward: where the finger's own pose has it (a fire clip's pull is replaced)
    m_WeaponPose[t].R = glm::normalize(m_WeaponBind[t].R * glm::slerp(glm::quat(1.0f, 0.0f, 0.0f, 0.0f), m_TriggerFull, pull));
    if (m_IndexNodes[0] < 0 || m_IndexNodes[1] < 0 || m_IndexNodes[2] < 0 || m_SocketNode < 0) return;
    // The finger: the fire clip's own twitch taken out (each clip keyed its own, from none to a 24 degree flick a round),
    // so every gun's finger is the trigger's.
    if (action == "fire" && armsAc && armsAc->Arms.Valid()) {
        m_Scratch = m_ArmsBind;
        armsAc->Arms.Apply(0.0f, m_Scratch);
        std::vector<glm::quat> first(3);
        for (int k = 0; k < 3; ++k) first[k] = m_Scratch[(size_t)m_IndexNodes[k]].R;
        m_Scratch = m_ArmsBind;
        armsAc->Arms.Apply(clipTime, m_Scratch);
        for (int k = 0; k < 3; ++k) {
            LocalTRS& j = m_ArmsPose[(size_t)m_IndexNodes[k]];
            j.R = glm::normalize(j.R * glm::inverse(m_Scratch[(size_t)m_IndexNodes[k]].R) * first[k]);
        }
    }
    if (pull <= 1e-4f) return;
    // Where the trigger carries the pad: the gun hung in the arms' frame as PoseRig hangs it, the trigger at the clips'
    // rest and as pulled.
    m_ArmsGlobals.resize(m_ArmsPose.size());
    Anim::IK::RefreshGlobals(m_ArmsPose, m_ArmsParents, m_ArmsGlobals, 0);
    const glm::mat4 toArms = m_ArmsGlobals[(size_t)m_SocketNode] * m_Def.FirstPerson.Mount.Matrix() *
                             glm::inverse(ModelOf(m_WeaponPose, m_WeaponParents, m_WeaponRootNode));
    const int tp = m_WeaponParents[t];
    const glm::mat4 parent = tp >= 0 ? ModelOf(m_WeaponPose, m_WeaponParents, tp) : glm::mat4(1.0f);
    const glm::mat4 carry = toArms * parent * m_WeaponPose[t].ToMatrix() * glm::inverse(parent * trigRest.ToMatrix()) * glm::inverse(toArms);
    const size_t d = (size_t)m_IndexNodes[2];
    const auto pad = [&] { return glm::vec3(m_ArmsGlobals[d] * glm::vec4(m_IndexPad, 1.0f)); };
    const glm::vec3 target = glm::vec3(carry * glm::vec4(pad(), 1.0f));
    std::vector<glm::quat> before(3);
    for (int k = 0; k < 3; ++k) before[k] = m_ArmsPose[(size_t)m_IndexNodes[k]].R;
    // Cyclic coordinate descent, the tip joint first; the knuckle takes a third of its share (it is the stiff one).
    for (int it = 0; it < 4; ++it) {
        for (int k = 2; k >= 0; --k) {
            const size_t j = (size_t)m_IndexNodes[k];
            const glm::vec3 at(m_ArmsGlobals[j][3]);
            const glm::vec3 a = pad() - at, b = target - at;
            if (glm::length(a) < 1e-5f || glm::length(b) < 1e-5f) continue;
            glm::quat turn = glm::rotation(glm::normalize(a), glm::normalize(b));
            if (k == 0) turn = glm::slerp(glm::quat(1.0f, 0.0f, 0.0f, 0.0f), turn, 0.35f);
            const int p = m_ArmsParents[j];
            const glm::quat parentR = p >= 0 ? RotationOf(m_ArmsGlobals[(size_t)p]) : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
            m_ArmsPose[j].R = glm::normalize(glm::inverse(parentR) * turn * parentR * m_ArmsPose[j].R);
            Anim::IK::RefreshGlobals(m_ArmsPose, m_ArmsParents, m_ArmsGlobals, (int)j);
        }
        if (glm::length(pad() - target) < 1e-4f) break;
    }
    m_FingerOff = 1000.0f * glm::length(pad() - target);
    for (int k = 0; k < 3; ++k) m_FingerCurl += glm::degrees(AngleOf(glm::inverse(before[k]) * m_ArmsPose[(size_t)m_IndexNodes[k]].R));
}

void FirstPersonWeapon::FindLockedNodes() {
    m_Locked.clear();
    const auto it = m_Actions.find("fire");
    if (it == m_Actions.end() || !it->second.LastShot.Valid()) return;
    std::vector<LocalTRS> open = m_WeaponBind, home = m_WeaponBind;
    it->second.LastShot.Apply(it->second.LastShot.Clip()->Length(), open);
    if (it->second.Weapon.Valid()) it->second.Weapon.Apply(it->second.Weapon.Clip()->Length(), home);
    for (size_t i = 0; i < open.size() && i < home.size(); ++i) {
        LockedNode k;
        k.Node = (int)i;
        k.Rest = home[i];
        k.Open = open[i];
        const glm::vec3 d = open[i].T - home[i].T;
        k.Travel = glm::length(d);
        if (k.Travel > 1e-6f) k.Dir = d / k.Travel;
        k.Turn = 2.0f * std::acos(std::clamp(std::fabs(glm::dot(open[i].R, home[i].R)), 0.0f, 1.0f));
        // Moved more than a millimetre or a degree: a part the lock holds (the slide, the slide stop, the hammer).
        if (k.Travel < 0.001f) k.Travel = 0.0f;
        if (k.Turn < glm::radians(1.0f)) k.Turn = 0.0f;
        if (k.Travel > 0.0f || k.Turn > 0.0f) m_Locked.push_back(k);
    }
    // The one that travels furthest first (the slide: the SlideOpen meter).
    std::sort(m_Locked.begin(), m_Locked.end(), [](const LockedNode& a, const LockedNode& b) { return a.Travel > b.Travel; });
}

void FirstPersonWeapon::HoldOpen() {
    for (const LockedNode& k : m_Locked) {
        if (k.Node < 0 || (size_t)k.Node >= m_WeaponPose.size()) continue;
        LocalTRS& p = m_WeaponPose[(size_t)k.Node];
        if (k.Travel > 0.0f) {
            const float t = glm::dot(p.T - k.Rest.T, k.Dir);
            if (t < k.Travel) p.T += k.Dir * (k.Travel - t);
        }
        if (k.Turn > 0.0f) {
            const float a = 2.0f * std::acos(std::clamp(std::fabs(glm::dot(p.R, k.Rest.R)), 0.0f, 1.0f));
            if (a < k.Turn) p.R = k.Open.R;
        }
    }
}

void FirstPersonWeapon::PoseRig(const std::string& action, float time, float aimWeight, float dt) {
    m_ArmsPose = m_ArmsBind;
    m_WeaponPose = m_WeaponBind;
    m_ActionGunWeight = 0.0f;
    const ActionClips* ac = nullptr;
    if (!action.empty())
        if (auto it = m_Actions.find(action); it != m_Actions.end()) ac = &it->second;
    // A solver-only round: the gun's own clip (bolt, slide) plays, the arms stay on what they were doing.
    const bool armsIdle = action == "fire" && !m_FireArms;
    const std::string& armsAction = armsIdle ? kNoAction : action;
    const ActionClips* armsAc = armsIdle ? nullptr : ac;
    float clipTime = 0.0f;
    if (ac) clipTime = ac->Warp.ClipTime(time);
    // Emptied by a fire with a last-shot clip: the gun as that clip leaves it (the slide held open) until an action's
    // own weapon clip takes it; the fire that empties it plays that clip.
    const WeaponClipBinding* lastShot = nullptr;
    if (auto it = m_Actions.find("fire"); it != m_Actions.end() && it->second.LastShot.Valid()) lastShot = &it->second.LastShot;
    const bool open = lastShot && m_Controller.Ammo().Total() == 0;
    if (open) lastShot->Apply(lastShot->Clip()->Length(), m_WeaponPose);
    // The idle or an action taking over from the other (or one action from another): from the pose shown (as drawn:
    // the movement and the sights in it), over kBaseBlendSeconds, so the arms never jump to a clip's first frame, nor
    // drop an aimable action's motion off the sights at once. Not into a fire: its kick is the first frame. Back to the
    // idle it starts from its first frame (where the action clips end).
    if (armsAction != m_BaseAction) {
        // (Nor when the rig wasn't shown: a draw out of the holster, the view coming into first person. The pose it kept
        // posing out of sight was the idle's; faded from that, a draw showed the gun at the hip hold and dipped it away.)
        const bool fade = armsAction != "fire" && m_Visible && m_BaseShownArms.size() == m_ArmsPose.size();
        if (fade) {
            m_BaseFromArms = m_BaseShownArms;
            m_BaseFromWeapon = m_BaseShownWeapon;
        }
        m_BaseFade = fade ? 0.0f : 1.0f;
        // Back from a look at the gun (an inspect, a mag check: the trigger cuts them with the gun turned away): over
        // kLookBackSeconds, not the snap of kBaseBlendSeconds (the controller holds the round as long).
        const WeaponAction* was = m_BaseAction.empty() ? nullptr : m_Def.FindAction(m_BaseAction);
        m_BaseBlend = armsAction.empty() && was && was->FirstPersonOnly ? kLookBackSeconds : kBaseBlendSeconds;
        m_HandsFrom = m_HandsShown;
        if (armsAction.empty()) m_IdleTime = -dt;
        m_BaseAction = armsAction;
    }
    if (armsAc && armsAc->Arms.Valid()) {
        armsAc->Arms.Apply(clipTime, m_ArmsPose);
        // The action's own gun motion (the clip alone: no walk, sights or idle in it), against the gun at rest (the
        // idle's first frame), not the action's own first frame: a holster and the draw after it, or a reload's loop
        // and its end, then meet where one leaves off, and every action that puts the gun back ends at nothing.
        if (armsAction != "fire" && m_AnchorNode >= 0 && m_SocketNode >= 0) {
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
            m_ActionGunShare = armsAction == "draw" || armsAction == "holster" ? kSwapViewShare : 1.0f;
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
    m_SlideOpen = -1.0f;
    if (!m_Locked.empty() && m_Locked[0].Travel > 0.0f) {
        const LockedNode& k = m_Locked[0];
        m_SlideOpen = glm::dot(m_WeaponPose[(size_t)k.Node].T - k.Rest.T, k.Dir) / k.Travel;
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
        const WeaponAction* playing = armsAc ? m_Def.FindAction(action) : nullptr;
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
    if (m_CylinderNode >= 0 && m_CylinderShown != 0.0f) {
        LocalTRS& c = m_BaseShownWeapon[(size_t)m_CylinderNode];
        c.R = glm::normalize(c.R * glm::angleAxis(-glm::radians(m_CylinderShown), m_CylinderAxis));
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

float RevolverCylinderIndex(float t, float seconds, float overtravel) {
    if (!(t > 0.0f)) return 0.0f;
    if (!(seconds > 0.0f)) return 1.0f;
    const float p = t / seconds;
    if (p < 1.0f) {
        const float a = 0.3f, top = 1.0f / (1.0f - 0.5f * a); // speed ramps up over [0, a], then holds: 1 at p = 1
        return p < a ? top * p * p / (2.0f * a) : top * (p - 0.5f * a);
    }
    // At the stop: carried past it by the turn's own speed, back off the stop, and still.
    const float s = t - seconds;
    if (s > 0.12f) return 1.0f;
    return 1.0f + overtravel * std::exp(-s / 0.018f) * std::cos(2.0f * glm::pi<float>() * s / 0.05f);
}

glm::mat4 WeaponHandInSocket(const std::vector<LocalTRS>& pose, const std::vector<int>& parents, int socket, int hand) {
    return glm::inverse(ModelOf(pose, parents, socket)) * ModelOf(pose, parents, hand);
}

float WeaponLockHand(std::vector<LocalTRS>& pose, const std::vector<int>& parents, std::vector<glm::mat4>& globals, int socket,
                     int upper, int lower, int hand, const glm::mat4& handInSocket, float* after) {
    globals.resize(pose.size());
    Anim::IK::RefreshGlobals(pose, parents, globals, 0);
    const glm::mat4 target = globals[(size_t)socket] * handInSocket;
    const float off = glm::length(glm::vec3(globals[(size_t)hand][3]) - glm::vec3(target[3]));
    const glm::quat rot = RotationOf(target);
    Anim::IK::SolveTwoBone(pose, parents, globals, upper, lower, hand, glm::vec3(target[3]), &rot, 1.0f);
    if (after) *after = glm::length(glm::vec3(ModelOf(pose, parents, hand)[3]) - glm::vec3(target[3]));
    return off;
}

glm::mat4 FirstPersonWeapon::GunInView(const std::vector<LocalTRS>& pose) const {
    if (m_SocketNode < 0 || m_AnchorNode < 0 || pose.size() != m_ArmsParents.size()) return glm::mat4(1.0f);
    glm::mat4 gun = ModelOf(pose, m_ArmsParents, m_SocketNode);
    gun[3] -= glm::vec4(glm::vec3(ModelOf(pose, m_ArmsParents, m_AnchorNode)[3]), 0.0f);
    // The hold's turn, model -> camera: RigWorld's in the old framing (the default), without its moves. With OldFraming
    // off RigWorld also turns by the posed anchor bone; that turn isn't in here (the view would follow it only roughly).
    const WeaponFirstPersonView& v = m_Def.FirstPerson;
    glm::mat4 turn = v.View.Matrix();
    if (OldFraming && v.HasHipFraming) turn = turn * glm::mat4_cast(QuaternionFromEulerYXZ(v.HipFramingRotation));
    turn[3] = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
    return turn * gun;
}

FirstPersonWeapon::HandsOnGun FirstPersonWeapon::HandsInSocket(const std::vector<LocalTRS>& pose) const {
    HandsOnGun h;
    if (m_SocketNode < 0 || m_HandLNode < 0 || m_HandRNode < 0 || pose.size() != m_ArmsParents.size()) return h;
    h.L = WeaponHandInSocket(pose, m_ArmsParents, m_SocketNode, m_HandLNode);
    h.R = WeaponHandInSocket(pose, m_ArmsParents, m_SocketNode, m_HandRNode);
    return h;
}

void FirstPersonWeapon::LockHands(const HandsOnGun& want) {
    m_HandSlip = m_HandResidual = glm::vec2(0.0f);
    if (m_SocketNode < 0 || m_ArmsParents.size() != m_ArmsPose.size()) return;
    const int chains[2][3] = {{m_UpperLNode, m_LowerLNode, m_HandLNode}, {m_UpperRNode, m_LowerRNode, m_HandRNode}};
    const glm::mat4* rel[2] = {&want.L, &want.R};
    for (int s = 0; s < 2; ++s)
        if (chains[s][0] >= 0 && chains[s][1] >= 0 && chains[s][2] >= 0)
            m_HandSlip[s] = WeaponLockHand(m_ArmsPose, m_ArmsParents, m_ArmsGlobals, m_SocketNode, chains[s][0], chains[s][1],
                                           chains[s][2], *rel[s], &m_HandResidual[s]);
}

void FirstPersonWeapon::MeasureHandGrip() {
    // The arms as posed now (the idle's first frame), the gun at rest: each hand in the gun's frame, each finger in its hand's.
    m_HandGrip = WeaponHandGrip{};
    const int gripNode = m_Weapon->NodeIndex(m_Def.LeftHandGrip.Bone);
    if (m_HandLNode < 0 || m_HandRNode < 0 || gripNode < 0) return;
    m_Weapon->SetLocalPose(m_WeaponBind);
    glm::mat4 socket(1.0f), root(1.0f), grip(1.0f), handL(1.0f), handR(1.0f);
    m_Arms->NodeModelTransform(m_SocketNode, socket);
    m_Arms->NodeModelTransform(m_HandLNode, handL);
    m_Arms->NodeModelTransform(m_HandRNode, handR);
    m_Weapon->NodeModelTransform(m_WeaponRootNode, root);
    m_Weapon->NodeModelTransform(gripNode, grip);
    const glm::mat4 rootInArms = socket * m_Def.FirstPerson.Mount.Matrix(); // the gun's root node, as PresentPose hangs it
    const glm::mat4 gripInArms = rootInArms * glm::inverse(root) * grip;
    m_HandGrip.RightInRoot = glm::inverse(rootInArms) * handR;
    m_HandGrip.LeftInGrip = glm::inverse(gripInArms) * handL;
    const int hands[2] = {m_HandLNode, m_HandRNode};
    for (int s = 0; s < 2; ++s) {
        glm::mat4 hand(1.0f);
        m_Arms->NodeModelTransform(hands[s], hand);
        const glm::mat3 hr(hand);
        const glm::quat handRot = glm::normalize(glm::quat_cast(glm::mat3(glm::normalize(hr[0]), glm::normalize(hr[1]), glm::normalize(hr[2]))));
        for (int n = hands[s] + 1; n < m_Arms->NodeCount(); ++n) {
            int up = m_Arms->NodeParent(n);
            while (up > hands[s]) up = m_Arms->NodeParent(up);
            if (up != hands[s]) continue;
            glm::mat4 m(1.0f);
            m_Arms->NodeModelTransform(n, m);
            const glm::mat3 r(m);
            const glm::quat q = glm::normalize(glm::quat_cast(glm::mat3(glm::normalize(r[0]), glm::normalize(r[1]), glm::normalize(r[2]))));
            m_HandGrip.Fingers[s].push_back({m_Arms->NodeName(n), glm::normalize(glm::inverse(handRot) * q)});
        }
    }
    m_HandGrip.Valid = true;
}

float FirstPersonWeapon::RightGripError() const {
    if (!m_Spawned || !m_Arms || m_HandRNode < 0 || m_SocketNode < 0) return -1.0f;
    glm::mat4 socket(1.0f), hand(1.0f);
    if (!m_Arms->NodeModelTransform(m_SocketNode, socket) || !m_Arms->NodeModelTransform(m_HandRNode, hand)) return -1.0f;
    return glm::length(glm::vec3(glm::inverse(socket) * hand[3]) - m_GripRef);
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

bool WeaponFireClipShown(const WeaponDefinition& def, bool hasRecoil, bool aiming) {
    return !hasRecoil || (def.FirstPerson.HipFireClip && !aiming);
}

float SemiClimbHold(const WeaponDefinition& def) {
    const float cycle = def.Fire.CycleSeconds();
    return cycle > 0.0f ? std::min(cycle, kSemiClimbHoldSeconds) : kSemiClimbHoldSeconds;
}

glm::vec3 PelletDirection(const glm::vec3& dir, float halfAngleDegrees, float u1, float u2) {
    if (!(halfAngleDegrees > 0.0f)) return dir;
    const float cosMax = std::cos(glm::radians(halfAngleDegrees));
    const float c = 1.0f - u1 * (1.0f - cosMax), s = std::sqrt(std::max(0.0f, 1.0f - c * c));
    const float phi = 6.28318530718f * u2;
    const glm::vec3 a = std::abs(dir.y) < 0.9f ? glm::vec3(0.0f, 1.0f, 0.0f) : glm::vec3(1.0f, 0.0f, 0.0f);
    const glm::vec3 x = glm::normalize(glm::cross(a, dir)), y = glm::cross(dir, x);
    return glm::normalize(dir * c + (x * std::cos(phi) + y * std::sin(phi)) * s);
}

void FirstPersonWeapon::FireShots(int count, const Frame& f) {
    if (count <= 0) return;
    const glm::mat4 muzzle = ShotMuzzle();
    const WeaponFire& fire = m_Def.Fire;
    const float range = f.Range > 0.0f ? f.Range : fire.Range;
    QueryFilter filter;
    filter.HitTriggers = 0;
    const glm::vec3 aim = m_AimPoint; // the crosshair's point: the camera's ray (Step)
    const bool physics = PhysicsWorld::IsActive();
    const int pellets = std::max(1, fire.Pellets);
    const float spread = m_WantAim ? fire.SpreadAim : fire.SpreadHip;
    std::uniform_real_distribution<float> unit(0.0f, 1.0f);
    for (int i = 0; i < count; ++i) {
        const glm::vec3 from(muzzle[3]);
        glm::vec3 line = aim - from;
        const float len = glm::length(line);
        if (!(len > 1e-4f)) continue;
        line /= len;
        float pushed = 0.0f;
        for (int p = 0; p < pellets; ++p) {
            // A pellet's own line inside the cone; one round with no spread flies dead on the crosshair (and stops just
            // past it: the aim point is on the surface the camera's ray found).
            const bool straight = pellets == 1 && !(spread > 0.0f);
            const glm::vec3 dir = straight ? line : PelletDirection(line, spread, unit(m_ShotRng), unit(m_ShotRng));
            const float reach = straight ? std::min(len + 0.05f, range) : range;
            WeaponShot s;
            s.Muzzle = from;
            s.AimPoint = aim;
            s.Impact = straight ? aim : from + dir * reach;
            RaycastHit h;
            if (physics && PhysicsWorld::RaycastFiltered(&s.Muzzle.x, &dir.x, reach, filter, h) && h.Hit) {
                s.Impact = glm::vec3(h.Point[0], h.Point[1], h.Point[2]);
                s.Hit = true;
                if (m_Hits.size() < 256) {
                    WeaponHit w;
                    w.Point = s.Impact;
                    w.Normal = glm::vec3(h.Normal[0], h.Normal[1], h.Normal[2]);
                    w.Dir = dir;
                    w.Entity = h.Entity;
                    w.HoleRadius = fire.HoleRadius;
                    w.Pellets = pellets;
                    m_Hits.push_back(w);
                }
                // The shove: the round's, shared between its pellets (each capped as the whole round's would be).
                if (fire.Impulse > 0.0f) {
                    const glm::vec3 j = dir * (fire.Impulse / (float)pellets);
                    pushed += PhysicsWorld::AddImpulseAtPoint(h.Entity, &j.x, h.Point, fire.MaxPushSpeed / (float)pellets);
                }
            }
            m_Shots.push_back(s);
        }
        const WeaponShot& s = m_Shots.back();
        char msg[220];
        std::snprintf(msg, sizeof(msg), "[Weapon] shot from (%.2f %.2f %.2f) to (%.2f %.2f %.2f)%s%s", s.Muzzle.x,
                      s.Muzzle.y, s.Muzzle.z, s.Impact.x, s.Impact.y, s.Impact.z, s.Hit ? " hit" : "",
                      pellets > 1 ? " (last pellet)" : "");
        Log::Info(msg);
        if (pushed > 0.0f) {
            std::snprintf(msg, sizeof(msg), "[Weapon] pushed %.2f N*s", pushed);
            Log::Info(msg);
        }
    }
}

bool FirstPersonWeapon::BlockedShot(const glm::vec3& muzzle, const glm::vec3& aimPoint, glm::vec3& at) {
    if (!PhysicsWorld::IsActive()) return false;
    glm::vec3 dir = aimPoint - muzzle;
    const float len = glm::length(dir);
    if (!(len > 0.15f)) return false;
    dir /= len;
    QueryFilter filter;
    filter.HitTriggers = 0;
    RaycastHit h;
    if (!PhysicsWorld::RaycastFiltered(&muzzle.x, &dir.x, len - 0.1f, filter, h) || !h.Hit) return false;
    at = glm::vec3(h.Point[0], h.Point[1], h.Point[2]);
    return true;
}

void FirstPersonWeapon::Step(World& world, const Frame& f) {
    m_Stepped = false;
    if (!m_Spawned) return;
    if (world.SceneLoads != m_SceneLoads) { // the world was reloaded under us: the entities are gone
        Despawn(world);
        return;
    }
    const float dt = std::max(f.dt, 0.0f);
    for (WeaponShot& s : m_Shots) s.Age += dt;
    m_Shots.erase(std::remove_if(m_Shots.begin(), m_Shots.end(), [](const WeaponShot& s) { return s.Age > kShotLineSeconds; }),
                  m_Shots.end());

    // Gameplay.
    WeaponInput input = f.Input;
    if (m_ScriptFire) {
        input.FirePressed = input.FireHeld = true;
        m_ScriptFire = false;
    }
    input.FireHeld |= ScriptInput.FireHeld;
    input.FirePressed |= ScriptInput.FirePressed;
    input.ReloadPressed |= ScriptInput.ReloadPressed;
    input.ReloadHeld |= ScriptInput.ReloadHeld;
    input.MeleePressed |= ScriptInput.MeleePressed;
    input.HolsterPressed |= ScriptInput.HolsterPressed;
    input.InspectPressed |= ScriptInput.InspectPressed;
    input.ModePressed |= ScriptInput.ModePressed;
    input.AimHeld |= ScriptInput.AimHeld;
    ScriptInput = WeaponInput{};
    m_Controller.Update(dt, input);
    for (const WeaponEventRecord& e : m_Controller.Events()) LogEvent(e);
    StepMechanics(input, dt);
    const WeaponFirstPersonView& v = m_Def.FirstPerson;
    m_WantAim = f.Input.AimHeld && m_Controller.AimAllowed() && f.FirstPersonView && !f.LeavingFirstPerson;
    const float rate = v.AimBlendTime > 0.0f ? dt / v.AimBlendTime : 1.0f;
    m_Aim = std::clamp(m_Aim + (m_WantAim ? rate : -rate), 0.0f, 1.0f);
    // The sights' zoom: a critically damped spring; a re-press mid-way turns round smoothly instead of restarting.
    WeaponZoomSpring(m_Zoom, m_ZoomRate, m_WantAim ? 1.0f : 0.0f, v.AimZoomTime, dt);
    if (m_Controller.ShotsThisStep() > 0) m_Kick += v.RecoilKickDegrees * (float)m_Controller.ShotsThisStep();
    m_SinceShot = m_Controller.ShotsThisStep() > 0 ? 0.0f : m_SinceShot + dt;
    // Put away: its recoil, kick and shake end here. A gun in the holster isn't stepped, so anything left running froze
    // and played out on its next draw (a burst's climb drifting the view down as it came up).
    if (m_Controller.Holstered() && !m_PutAway) {
        m_Recoil = RecoilAnimation{};
        m_SemiRelease = -1.0f;
        m_ViewKick = glm::vec2(0.0f);
        m_Kick = 0.0f;
        m_Shake.Reset();
        m_ShakePose = CameraEffectPose{};
    }
    m_PutAway = m_Controller.Holstered();
    // Whose kick the round is (the old rule): with a recoil file the solver's alone, the arms staying in their idle, walk
    // or sights; with HipFireClip a hip round is the Fire clip's instead.
    if (m_Controller.ShotsThisStep() > 0) m_FireArms = WeaponFireClipShown(m_Def, m_HasRecoil, m_WantAim);
    m_Kick *= std::exp(-12.0f * dt);
    // The recoil: each round plays a kick (the gun model, about the gun) and climbs the view; held auto loops, and the
    // trigger's release (a semi round: once its climb has peaked, SemiClimbHold) lets it settle. The player's pull-down counts against the climb.
    if (m_HasRecoil) {
        const bool aiming = m_WantAim;
        const bool automatic = m_Controller.Mode() == WeaponFireMode::Auto;
        m_Recoil.UpdateDeltaInput(glm::vec2(f.LookDelta.y, f.LookDelta.x)); // the solver's order: horizontal, vertical
        for (int i = 0; i < m_Controller.ShotsThisStep() && !m_FireArms; ++i) {
            m_Recoil.Play(m_RecoilData, aiming, m_Def.Fire.Rpm, automatic ? RecoilFireMode::Auto : RecoilFireMode::Semi, m_Rng,
                          -1.0, dt);
            m_SemiRelease = automatic ? -1.0f : SemiClimbHold(m_Def);
        }
        if (m_SemiRelease >= 0.0f) {
            m_SemiRelease -= dt;
            if (m_SemiRelease <= 0.0f) {
                m_Recoil.Stop();
                m_SemiRelease = -1.0f;
            }
        } else if (!input.FireHeld || m_SinceShot > m_Def.Fire.CycleSeconds() * 1.5f + 0.02f) {
            // Held auto loops only while rounds come out: the trigger let go, or none for a cycle and a half (the mag
            // empty, the gun cut off by a reload, a sprint or a switch) and it settles. Held on empty it used to go on
            // kicking and climbing the view with nothing firing. Not by the mode: switched to semi mid-burst, it stops too.
            m_Recoil.Stop();
        }
        m_Recoil.Update(m_RecoilData, aiming, std::min(dt, 0.1f), m_Rng); // a hitch must not fling the springs
        m_ViewKick += glm::vec2(m_Recoil.RecoilDelta.y, m_Recoil.RecoilDelta.x);
    }
    // The sway and breathing: the look and the movement keys, calmer with the sights up (a hitch must not fling the springs).
    if (m_HasSway) m_Sway.Update(m_SwayData, f.MoveInput, f.LookDelta, m_Aim, f.Sprinting, std::min(dt, 0.1f));
    // The camera shake: one per round, summed while they last.
    if (m_HasShake) {
        for (int i = 0; i < m_Controller.ShotsThisStep(); ++i)
            m_Shake.Trigger(m_ShakeData, m_WantAim, f.FirstPersonView ? 1.0f : ThirdPersonShakeScale);
        m_ShakePose = m_Shake.Update(dt);
    }

    // The crosshair's point: the camera's ray, to the range's end when it meets nothing. It starts level with the
    // player's eye: in third person the camera is behind them, and a tree between the camera and the player (backing
    // into it) is not something they aim at - the body turned round to aim at it.
    const float range = f.Range > 0.0f ? f.Range : m_Def.Fire.Range;
    const glm::vec3 look = -glm::normalize(glm::vec3(f.CameraWorld[2]));
    const glm::vec3 eye = glm::vec3(f.CameraWorld[3]) +
                          look * std::max(0.0f, glm::dot(glm::vec3(f.EyeWorld[3]) - glm::vec3(f.CameraWorld[3]), look));
    m_AimFrom = eye;
    m_AimDir = look;
    m_AimPoint = eye + look * range;
    QueryFilter filter;
    filter.HitTriggers = 0;
    RaycastHit hit;
    if (PhysicsWorld::IsActive() && PhysicsWorld::RaycastFiltered(&eye.x, &look.x, range, filter, hit) && hit.Hit)
        m_AimPoint = glm::vec3(hit.Point[0], hit.Point[1], hit.Point[2]);
    m_Stepped = true;
}

void FirstPersonWeapon::PresentPose(World& world, const Frame& f) {
    if (!m_Spawned || !m_Stepped) return;
    m_Stepped = false;
    m_PosedThisFrame = true;
    const float dt = std::max(f.dt, 0.0f);
    const WeaponActionTimeline& tl = m_Controller.Timeline();
    std::string action = tl.Playing() ? tl.Action()->Id : std::string();
    float time = tl.Time();
    float aim = m_Aim;
    if (m_Holding) {
        action = m_HoldAction;
        time = m_HoldTime;
        aim = m_HoldAim;
        m_Aim = aim;
    }
    // The arms follow the legs only while nothing else has them: no action, sights down, the gun out. A held pose
    // (tests, shots) shows no movement.
    if (m_Holding) {
        m_Move.Weight = 0.0f;
    } else {
        // Firing has them too, with a recoil file as with the fire clip: a round in the last 0.3 s (else a jog fired
        // full auto from the lowered sprint carry, the flash from that muzzle).
        const bool armsFree = (action.empty() || (action == "fire" && !m_FireArms)) && m_SinceShot > 0.3f;
        const bool free = armsFree && !m_WantAim && !(aim > 0.0f) && !m_Controller.Holstered();
        m_Move.Step(f.Move, free, dt, f.StridePhase, f.StrideRate);
        PoseMovement();
        // Moving in the sights (any pace: the faster gaits too, the sights slow nothing): the walk clip in step with the
        // legs (as the movement layer), or without a stride on its own clock, at its pace at a walk (kWalkPace) and up to
        // half again faster; in over the movement's blend time, out the same.
        constexpr float kWalkPace = 1.8f; // m/s: Player::MoveSpeed, the pace the walk clips were made at
        const bool adsWalk = aim > 0.0f && f.Move != Movement::None && !m_WalkMean.empty();
        const float step = m_Move.BlendTime > 0.0f ? dt / m_Move.BlendTime : 1.0f;
        const bool adsWalkWasOff = m_AdsWalk <= 0.0f;
        m_AdsWalk = adsWalk ? std::min(1.0f, m_AdsWalk + step) : std::max(0.0f, m_AdsWalk - step);
        if (const float len = m_Move.Length[(int)MovementLayer::Clip::Walk]; m_AdsWalk > 0.0f && len > 0.0f) {
            if (m_Move.StrideLock && f.StridePhase >= 0.0f && f.StrideRate > 0.0f)
                m_AdsWalkTime = StrideLockedTime(m_AdsWalkTime, len, m_Move.Dip[(int)MovementLayer::Clip::Walk],
                                                 f.StridePhase - m_Move.PhaseOffset, f.StrideRate, dt, adsWalkWasOff);
            else
                m_AdsWalkTime = std::fmod(m_AdsWalkTime + dt * std::clamp(f.GroundSpeed / kWalkPace, 0.6f, 1.5f), len);
        }
    }
    if (m_Holding) m_AdsWalk = 0.0f;
    PoseRig(action, time, aim, m_Holding ? 0.0f : dt);
    const bool holstered = m_Controller.Holstered() && action.empty();
    // One body: the hip hold hangs from the body's eyes, so the arms stay in its hands when the camera can't be there;
    // reached from the camera by a spring, so a camera pulled in for a frame or two doesn't jump the gun on screen.
    const glm::mat4& view = f.FirstPersonView ? f.CameraWorld : f.EyeWorld;
    glm::mat4 hipFrom = view;
    if (BodyWearsArms && !(OldFraming && m_Def.FirstPerson.HasHipFraming)) { // the old hold hangs from the camera itself
        hipFrom = HeldUp(f.EyeWorld);
        const glm::vec3 cam(view[3]), lead = glm::vec3(f.EyeWorld[3]) - cam;
        if (!m_HaveEyeLead || EyeLeadFrequency <= 0.0f) {
            m_EyeLead = lead;
            m_EyeLeadVel = glm::vec3(0.0f);
            m_HaveEyeLead = true;
        } else if (dt > 0.0f) {
            // Critically damped, exact for the step: x(t) = (x0 + (v0 + w x0) t) e^-wt toward the target.
            const float w = EyeLeadFrequency, e = std::exp(-w * dt);
            const glm::vec3 x0 = m_EyeLead - lead, j = m_EyeLeadVel + w * x0;
            m_EyeLead = lead + (x0 + j * dt) * e;
            m_EyeLeadVel = (m_EyeLeadVel - w * j * dt) * e;
        }
        hipFrom[3] = glm::vec4(cam + m_EyeLead, 1.0f);
    }
    // The hand-over (one body; see HandoverWeight). Shown again after being away it starts over from 0: from the body's
    // hands when the view brings it in with the gun already out, from where the clip has it on a draw.
    const bool inHands = f.FirstPersonView && !holstered;
    if (inHands && !m_Visible) {
        m_HandoverFromBody = m_HaveHandover && f.BodyGunWorld && action != "draw";
        m_HandoverDraw = action == "draw";
        // (A view switch turned back mid-way: on from where it had eased out to, as the body's arms do; a draw starts over.)
        if (action == "draw") m_Handover = 0.0f;
    }
    if (!m_HaveHandover) {
        if (action != "draw") m_Handover = inHands ? 1.0f : 0.0f;
        m_HaveHandover = true;
    } else if (f.ViewCut && action != "draw") {
        // A cut (the blink): the gun lands where this view has it while the eyes are shut, not flown there from the body's
        // hands after they open (the hand-over eases a dolly through the head).
        m_Handover = inHands ? 1.0f : 0.0f;
    } else if (dt > 0.0f) {
        m_Handover = inHands ? std::min(1.0f, m_Handover + dt / HandoverInSeconds()) : std::max(0.0f, m_Handover - dt / kHandoverOutSeconds);
    }
    if (!inHands || m_Handover >= 1.0f) m_HandoverFromBody = false;
    PlaceEntities(world, RigWorld(view, aim, hipFrom), inHands, m_HandoverFromBody ? f.BodyGunWorld : nullptr, HandoverWeight());
}

void FirstPersonWeapon::PresentShots(const Frame& f) {
    if (!m_PosedThisFrame) return;
    m_PosedThisFrame = false;
    // The muzzle against the aim point: a wall the barrel is up against takes the shot short of the crosshair.
    m_Blocked = false;
    if (!m_Controller.Holstered()) {
        m_BlockedMuzzle = glm::vec3(ShotMuzzle()[3]);
        m_Blocked = BlockedShot(m_BlockedMuzzle, m_AimPoint, m_BlockedPoint);
    }
    // The muzzle effects: what is live ages and follows the muzzle as drawn, then this step's rounds, then the light.
    const int rounds = m_Controller.ShotsThisStep();
    const glm::mat4 drawn = DrawnMuzzle(f);
    if (m_HasMuzzleFx) m_MuzzleFx.Update(f.dt, drawn, f.FirstPersonView ? ViewModelDepth : 0.0f);
    // The tracers in flight: one that struck nothing flies on until it meets the world (a ray along this frame's flight).
    const auto tracerStart = std::chrono::steady_clock::now();
    {
        QueryFilter filter;
        filter.HitTriggers = 0;
        const bool physics = PhysicsWorld::IsActive();
        m_Tracers.Update(f.dt, [&](const glm::vec3& a, const glm::vec3& b, glm::vec3& hit) {
            const glm::vec3 d = b - a;
            const float len = glm::length(d);
            if (!physics || !(len > 1e-4f)) return false;
            const glm::vec3 dir = d / len;
            RaycastHit h;
            if (!PhysicsWorld::RaycastFiltered(&a.x, &dir.x, len, filter, h) || !h.Hit) return false;
            hit = glm::vec3(h.Point[0], h.Point[1], h.Point[2]);
            return true;
        });
    }
    const size_t shotsBefore = m_Shots.size();
    FireShots(rounds, f);
    // Every round's (pellet's) tracer: out of the barrel as seen (the view model is drawn at its own FOV), on its line to
    // the crosshair's point (a pellet's to its own), ending where the shot struck.
    if (m_Shots.size() > shotsBefore) {
        glm::vec3 from(drawn[3]);
        if (f.FirstPersonView && m_ViewModelScale != 1.0f) {
            const glm::mat4 toView = glm::inverse(f.CameraWorld);
            from = glm::vec3(f.CameraWorld * glm::scale(glm::mat4(1.0f), glm::vec3(m_ViewModelScale, m_ViewModelScale, 1.0f)) *
                             toView * glm::vec4(from, 1.0f));
        }
        const bool pellets = m_Def.Fire.Pellets > 1;
        for (size_t i = shotsBefore; i < m_Shots.size(); ++i) {
            const WeaponShot& s = m_Shots[i];
            m_Tracers.Fire(m_Def.Fire.Tracer, m_Def.Fire.Ballistics, from, s.Impact, s.Hit ? &s.Impact : nullptr, pellets,
                           0.5f * f.dt);
        }
    }
    TracerMs = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - tracerStart).count();
    // The spent cases: one a round as it fires, or the hulls left in the gun as the action's event works them out. A
    // cylinder (a live model) dumps every chamber at once: the hulls fired since it was filled, then the live rounds.
    if (m_Def.Eject.Enabled) {
        const WeaponEject& ej = m_Def.Eject;
        if (ej.On == "shot") {
            for (int i = 0; i < rounds; ++i) Eject(f);
        } else {
            m_Spent = std::min(m_Spent + rounds, std::max(1, (int)ej.Origins.size()));
            for (const WeaponEventRecord& e : m_Controller.Events())
                if (e.Event == ej.On && m_Spent > 0) {
                    const int chambers = (int)ej.Origins.size();
                    if (!ej.LiveModel.empty()) {
                        m_EjectSlot = 0;
                        for (int n = 0; n < chambers; ++n) Eject(f, n >= m_Spent);
                    } else {
                        if (chambers > 0 && m_Spent == chambers) m_EjectSlot = 0;
                        for (int n = chambers == 0 ? 1 : m_Spent; n > 0; --n) Eject(f);
                    }
                    m_Spent = 0;
                }
        }
    }
    if (m_HasMuzzleFx) {
        // Drawn at its own FOV, the gun is seen stretched about the view axis: what leaves it into the world (the smoke)
        // leaves the barrel as seen, as the old view model's did.
        glm::mat4 seen = drawn;
        if (f.FirstPersonView && m_ViewModelScale != 1.0f) {
            const glm::mat4 toView = glm::inverse(f.CameraWorld);
            seen = f.CameraWorld * glm::scale(glm::mat4(1.0f), glm::vec3(m_ViewModelScale, m_ViewModelScale, 1.0f)) * toView * drawn;
        }
        for (int i = 0; i < rounds; ++i) m_MuzzleFx.Fire(drawn, &seen);
        m_MuzzleFx.PlaceLight();
    }
}

void FirstPersonWeapon::Eject(const Frame& f, bool live) {
    const WeaponEject& ej = m_Def.Eject;
    if (!m_Weapon || ej.Model.empty()) return;
    glm::mat4 bone(1.0f), muzzleBone(1.0f);
    if (!m_Weapon->NodeTransform(ej.Bone, bone)) {
        if (!m_EjectWarned) Log::Warn("[Weapon] " + m_Def.DisplayName + ": eject.bone '" + ej.Bone + "' is not in the gun model.");
        m_EjectWarned = true;
        return;
    }
    m_Weapon->NodeTransform(m_Def.Muzzle.Bone, muzzleBone);
    // The gun as the player sees it: first person, this rig's, stretched about the view axis as it is drawn (the old
    // view model's port); third person, the body's, found from its muzzle.
    glm::mat4 R;
    if (f.FirstPersonView) {
        R = m_WeaponWorld * bone;
        if (m_ViewModelScale != 1.0f)
            R = f.CameraWorld * glm::scale(glm::mat4(1.0f), glm::vec3(m_ViewModelScale, m_ViewModelScale, 1.0f)) * glm::inverse(f.CameraWorld) * R;
    } else {
        R = ShotMuzzle() * glm::inverse(muzzleBone * FittedMuzzleOffset()) * bone;
    }
    const int slot = m_EjectSlot++;
    const glm::vec3 local = ej.Origins.empty() ? ej.Origin : ej.Origins[(size_t)slot % ej.Origins.size()];
    const glm::vec3 port(R * glm::vec4(local, 1.0f));
    const glm::vec3 out = glm::normalize(glm::mat3(R) * ej.Direction);
    const glm::vec3 muzzle(R * glm::inverse(bone) * muzzleBone * FittedMuzzleOffset()[3]);
    glm::vec3 bore = muzzle - port;
    bore = glm::dot(bore, bore) > 1e-8f ? glm::normalize(bore) : -glm::normalize(glm::vec3(f.CameraWorld[2]));
    // Out along the eject direction inside a small cone; the case leaves lying down the bore, base first, tumbling end
    // over end about the axis across the bore and the throw (the mesh's long axis is its local +Y).
    std::uniform_real_distribution<float> u(0.0f, 1.0f), s(-1.0f, 1.0f);
    const glm::vec3 dir = PelletDirection(out, ej.Spread, u(m_EjectRng), u(m_EjectRng));
    CasingSpawn c;
    c.Model = live && !ej.LiveModel.empty() ? ej.LiveModel : ej.Model;
    c.Material = ej.Material;
    c.Position = port;
    c.Velocity = dir * ej.Speed * (1.0f + ej.SpeedJitter * s(m_EjectRng));
    glm::vec3 across = glm::cross(bore, dir);
    if (glm::dot(across, across) < 1e-6f) across = glm::vec3(0.0f, 1.0f, 0.0f);
    const glm::vec3 a = glm::normalize(across);
    const glm::vec3 y = -bore, x = glm::normalize(glm::cross(y, a)), z = glm::cross(x, y);
    c.Rotation = glm::quat_cast(glm::mat3(x, y, z));
    c.AngularVelocity = a * ej.Spin * (0.75f + 0.5f * u(m_EjectRng)) + glm::vec3(s(m_EjectRng), s(m_EjectRng), s(m_EjectRng)) * ej.Spin * 0.2f;
    if (DebugEjections) {
        const glm::vec3 cf = -glm::normalize(glm::vec3(f.CameraWorld[2])), cr = glm::normalize(glm::vec3(f.CameraWorld[0]));
        const glm::vec3 rel = port - glm::vec3(f.CameraWorld[3]);
        std::printf("[EjectDbg] fp=%d port(r %.3f f %.3f u %.3f) out(r %.2f f %.2f u %.2f) bore(r %.2f f %.2f u %.2f)\n", (int)f.FirstPersonView,
                    glm::dot(rel, cr), glm::dot(rel, cf), rel.y, glm::dot(out, cr), glm::dot(out, cf), out.y, glm::dot(bore, cr), glm::dot(bore, cf), bore.y);
    }
    if (m_Ejections.size() < 64) m_Ejections.push_back(c);
}

void FirstPersonWeapon::GatherShotLines(std::vector<float>& out) const {
    auto seg = [&](const glm::vec3& a, const glm::vec3& b, const glm::vec4& c) {
        out.insert(out.end(), {a.x, a.y, a.z, c.r, c.g, c.b, c.a, b.x, b.y, b.z, c.r, c.g, c.b, c.a});
    };
    // The blocked cue: a red ring facing the muzzle where the shot would really land, and the line to it.
    if (ShowBlockedCue && m_Blocked) {
        const glm::vec3 n = glm::normalize(m_BlockedMuzzle - m_BlockedPoint);
        const glm::vec3 u = glm::normalize(std::fabs(n.y) < 0.9f ? glm::cross(n, glm::vec3(0, 1, 0)) : glm::cross(n, glm::vec3(1, 0, 0)));
        const glm::vec3 w = glm::cross(n, u), c = m_BlockedPoint + n * 0.01f;
        const glm::vec4 red(1.0f, 0.2f, 0.15f, 1.0f);
        const float r = 0.05f;
        for (int i = 0; i < 16; ++i) {
            const float a0 = 6.2831853f * (float)i / 16.0f, a1 = 6.2831853f * (float)(i + 1) / 16.0f;
            seg(c + (u * std::cos(a0) + w * std::sin(a0)) * r, c + (u * std::cos(a1) + w * std::sin(a1)) * r, red);
        }
        seg(c - u * r * 0.6f, c + u * r * 0.6f, red);
        seg(c - w * r * 0.6f, c + w * r * 0.6f, red);
        seg(m_BlockedMuzzle, m_BlockedPoint, glm::vec4(1.0f, 0.2f, 0.15f, 0.35f));
    }
    if (!ShowShotLines) return;
    for (const WeaponShot& s : m_Shots) {
        const float fade = 1.0f - s.Age / kShotLineSeconds;
        seg(s.Muzzle, s.Impact, glm::vec4(1.0f, 0.85f, 0.2f, fade));
        if (s.AimPoint != s.Impact) seg(s.Impact, s.AimPoint, glm::vec4(0.5f, 0.5f, 0.5f, 0.5f * fade));
        const float r = 0.06f;
        const glm::vec4 red(1.0f, 0.25f, 0.2f, fade);
        seg(s.Impact - glm::vec3(r, 0, 0), s.Impact + glm::vec3(r, 0, 0), red);
        seg(s.Impact - glm::vec3(0, r, 0), s.Impact + glm::vec3(0, r, 0), red);
        seg(s.Impact - glm::vec3(0, 0, r), s.Impact + glm::vec3(0, 0, r), red);
    }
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

void FirstPersonWeapon::SetFitted(int index) {
    if (index < -1 || index >= (int)m_Def.Attachments.size()) index = -1;
    if (index == m_Fitted) return;
    m_Fitted = index;
    m_MuzzleFx.FlashScale = m_Attach.FlashScale(m_Fitted);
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
