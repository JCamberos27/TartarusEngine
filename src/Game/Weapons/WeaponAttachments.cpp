#include "WeaponAttachments.h"

#include "AssetLibrary.h"
#include "Components.h"
#include "Log.h"
#include "Model.h"
#include "Paths.h"
#include "World.h"

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <filesystem>

namespace {

glm::quat Turn(const glm::mat4& m) {
    return glm::normalize(glm::quat_cast(glm::mat3(glm::normalize(glm::vec3(m[0])), glm::normalize(glm::vec3(m[1])),
                                                   glm::normalize(glm::vec3(m[2])))));
}

void Show(World& world, entt::entity e, bool shown) {
    if (!world.Registry.valid(e)) return;
    if (shown) world.Registry.remove<DeactivatedTag>(e);
    else world.Registry.emplace_or_replace<DeactivatedTag>(e);
}

} // namespace

void WeaponAttachmentRig::Spawn(World& world, AssetLibrary& assets, const WeaponDefinition& def, const Model& gun,
                                float viewModelDepth) {
    if (m_Spawned) Despawn(world);
    m_Parts.clear();
    m_MuzzleOffset = def.Muzzle.Offset.Matrix();
    // The muzzle socket at the bind pose, in the gun model's space: the bore leaves along its -Z.
    glm::mat4 muzzleBone(1.0f);
    gun.NodeTransform(def.Muzzle.Bone, muzzleBone);
    const glm::mat4 socket = muzzleBone * m_MuzzleOffset;
    const glm::vec3 bore = -glm::normalize(glm::vec3(socket[2]));
    m_Parts.reserve(def.Attachments.size());
    for (const WeaponAttachment& a : def.Attachments) {
        Part p;
        p.Def = &a;
        p.Bone = gun.NodeIndex(a.Bone);
        glm::mat4 bone(1.0f);
        if (p.Bone >= 0) gun.NodeModelTransform(p.Bone, bone);
        else Log::Warn("[Weapon] " + def.Id + ": attachment " + a.Id + " rides '" + a.Bone + "', which the gun has no node for");
        const glm::mat4 mount = a.Mount.Matrix();
        p.MountInBone = glm::inverse(bone) * mount;
        if (a.Exit != glm::vec3(0.0f)) p.Advance = glm::dot(glm::vec3(mount * glm::vec4(a.Exit, 1.0f)) - glm::vec3(socket[3]), bore);
        for (const std::string& b : a.HideBones)
            if (const int n = gun.NodeIndex(b); n >= 0) p.Hidden.push_back(n);
        bool onDisk = true;
        for (const std::string& rel : a.Models) {
            std::error_code ec;
            if (!std::filesystem::is_regular_file(ProjectPaths::Resolve(rel), ec)) onDisk = false;
        }
        if (onDisk)
            for (const std::string& rel : a.Models) {
                std::shared_ptr<Model> m = assets.InstantiateModel(ProjectPaths::Resolve(rel));
                if (!m) continue;
                if (viewModelDepth > 0.0f) m->SetViewModelDepth(viewModelDepth);
                const entt::entity e = world.CreateModelEntity(m, glm::vec3(0.0f), glm::vec3(0.0f), glm::vec3(1.0f),
                                                               (a.Name + " (runtime)").c_str());
                auto& rc = world.Registry.get<RenderableComponent>(e);
                MaterialSlots slots = world.MaterialsOf(rc);
                assets.ApplyMaterialRemap(*m, slots);
                world.SetMaterials(rc, std::move(slots));
                if (viewModelDepth > 0.0f) rc.CastShadows = RenderableComponent::ShadowCasting::Off; // as the rig's gun
                world.Registry.emplace<HiddenInSceneTag>(e);
                world.Registry.emplace<SceneLockedTag>(e);
                world.Registry.emplace<PlayerBodyTag>(e); // the player's own: no shadow in their flashlight, as the gun
                world.Registry.emplace<DeactivatedTag>(e);
                p.Entities.push_back(e);
                p.Models.push_back(std::move(m));
            }
        else
            Log::Info("[Weapon] " + def.Id + ": attachment " + a.Id + " has no model on disk (it fits, unseen)");
        m_Parts.push_back(std::move(p));
    }
    m_SceneLoads = world.SceneLoads;
    m_Spawned = true;
}

void WeaponAttachmentRig::Despawn(World& world) {
    if (world.SceneLoads == m_SceneLoads)
        for (Part& p : m_Parts)
            for (entt::entity e : p.Entities)
                if (world.Registry.valid(e)) world.DestroyEntityAndChildren(e);
    m_Parts.clear();
    m_Spawned = false;
}

void WeaponAttachmentRig::Place(World& world, const glm::mat4& gunWorld, const Model& gun, int on, bool visible, bool shadowsOnly) {
    if (!m_Spawned || world.SceneLoads != m_SceneLoads) return;
    for (int i = 0; i < (int)m_Parts.size(); ++i) {
        Part& p = m_Parts[(size_t)i];
        const bool shown = visible && i == on;
        if (shown) {
            glm::mat4 bone(1.0f);
            if (p.Bone >= 0) gun.NodeModelTransform(p.Bone, bone);
            const glm::mat4 w = gunWorld * bone * p.MountInBone;
            for (entt::entity e : p.Entities)
                if (world.Registry.valid(e)) world.SetWorldPose(e, glm::vec3(w[3]), Turn(w));
            if (shadowsOnly != p.ShadowsOnly) {
                for (entt::entity e : p.Entities)
                    if (auto* rc = world.Registry.try_get<RenderableComponent>(e))
                        rc->CastShadows = shadowsOnly ? RenderableComponent::ShadowCasting::ShadowsOnly : RenderableComponent::ShadowCasting::On;
                p.ShadowsOnly = shadowsOnly;
            }
        }
        if (shown != p.Shown) {
            for (entt::entity e : p.Entities) Show(world, e, shown);
            p.Shown = shown;
        }
    }
}

void WeaponAttachmentRig::SetViewModelScale(float scale) {
    for (Part& p : m_Parts)
        for (auto& m : p.Models) m->SetViewModelScale(scale);
}

glm::mat4 WeaponAttachmentRig::MuzzleOffset(int on) const {
    const float a = MuzzleAdvance(on);
    return a == 0.0f ? m_MuzzleOffset : m_MuzzleOffset * glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, -a));
}

const std::vector<int>& WeaponAttachmentRig::HiddenNodes(int on) const {
    return on >= 0 && on < (int)m_Parts.size() ? m_Parts[(size_t)on].Hidden : m_None;
}

float WeaponAttachmentRig::FlashScale(int on) const {
    return on >= 0 && on < (int)m_Parts.size() ? m_Parts[(size_t)on].Def->FlashScale : 1.0f;
}
