#include "WeaponPickup.h"
#include "Components.h"
#include "Log.h"
#include "Model.h"
#include "Interaction.h"
#include "Openable.h"
#include "Paths.h"
#include "Weapons/WeaponDefinition.h"
#include "World.h"

#include <map>

namespace WeaponPickup {
namespace {
// A pistol is ~15 cm and thin: its box grows by this much each way, so a glance at it is enough.
constexpr float kGrab = 0.05f;
} // namespace

entt::entity Pick(World& world, const glm::vec3& eye, const glm::vec3& forward, float* outDist) {
    auto view = world.Registry.view<WeaponPickupComponent, RenderableComponent>(entt::exclude<InactiveTag>);
    const glm::vec3 dir = glm::normalize(forward);
    entt::entity best = entt::null;
    float bestDist = Openable::kReach;
    for (auto e : view) {
        const auto& r = view.get<RenderableComponent>(e);
        Model* rm = world.ModelOf(r);
        if (!rm || view.get<WeaponPickupComponent>(e).Weapon.empty()) continue;
        glm::vec3 lo, hi;
        rm->PosedBounds(lo, hi);
        const glm::mat4& xform = world.GetCachedWorldTransform(e);
        if (!Interaction::MayReach(xform, lo - glm::vec3(kGrab), hi + glm::vec3(kGrab), eye, bestDist)) continue;
        const float d = Openable::RayBox(xform, lo - glm::vec3(kGrab), hi + glm::vec3(kGrab), eye, dir);
        if (d >= 0.0f && d < bestDist) {
            best = e;
            bestDist = d;
        }
    }
    if (best == entt::null || !Interaction::Unblocked(world, eye, dir, best, bestDist)) return entt::null;
    if (outDist) *outDist = bestDist;
    return best;
}

void HideSpares(World& world) {
    static std::map<std::string, std::vector<std::string>> s_Bones; // per weapon file (read once)
    auto view = world.Registry.view<WeaponPickupComponent, RenderableComponent>();
    for (auto e : view) {
        auto& p = view.get<WeaponPickupComponent>(e);
        const auto& r = view.get<RenderableComponent>(e);
        Model* rm = world.ModelOf(r);
        if (!rm || p.SparesHiddenOn == rm || !p.Attachment.empty() || p.Weapon.empty()) continue;
        p.SparesHiddenOn = rm;
        auto it = s_Bones.find(p.Weapon.Text());
        if (it == s_Bones.end()) {
            WeaponDefinition def;
            std::string error;
            std::vector<std::string> bones;
            if (WeaponDefinition::LoadFile(ProjectPaths::Resolve(p.Weapon.Text()), def, error)) bones = def.FirstPerson.SpareMagazineBones;
            it = s_Bones.emplace(p.Weapon.Text(), std::move(bones)).first;
        }
        Model& m = *rm;
        if (it->second.empty() || !m.IsSkinned()) continue;
        std::vector<LocalTRS> pose;
        m.BindLocalPose(pose);
        bool any = false;
        for (const std::string& b : it->second)
            if (const int n = m.NodeIndex(b); n >= 0 && n < (int)pose.size()) {
                pose[(size_t)n].S = glm::vec3(0.0f);
                any = true;
            }
        if (any) m.SetLocalPose(pose);
    }
}

WeaponPickupComponent Take(World& world, entt::entity e) {
    if (!world.Registry.valid(e)) return {};
    const auto* p = world.Registry.try_get<WeaponPickupComponent>(e);
    if (!p || p->Weapon.empty()) return {};
    WeaponPickupComponent taken = *p;
    world.Registry.emplace_or_replace<DeactivatedTag>(e);
    world.SyncActiveInHierarchy();
    Interaction::Invalidate(world); // its collider is gone with it
    Log::Info("[WeaponPickup] picked up " + taken.Weapon.Text() + (taken.Attachment.empty() ? "" : " (" + taken.Attachment.Text() + ")"));
    return taken;
}

} // namespace WeaponPickup
