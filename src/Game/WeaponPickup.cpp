#include "WeaponPickup.h"
#include "Components.h"
#include "Log.h"
#include "Model.h"
#include "Openable.h"
#include "World.h"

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
        if (!r.ModelRef || view.get<WeaponPickupComponent>(e).Weapon.empty()) continue;
        glm::vec3 lo, hi;
        r.ModelRef->PosedBounds(lo, hi);
        const float d = Openable::RayBox(world.GetCachedWorldTransform(e), lo - glm::vec3(kGrab), hi + glm::vec3(kGrab), eye, dir);
        if (d >= 0.0f && d < bestDist) {
            best = e;
            bestDist = d;
        }
    }
    if (best == entt::null || !Openable::Unblocked(world, eye, dir, best, bestDist)) return entt::null;
    if (outDist) *outDist = bestDist;
    return best;
}

WeaponPickupComponent Take(World& world, entt::entity e) {
    if (!world.Registry.valid(e)) return {};
    const auto* p = world.Registry.try_get<WeaponPickupComponent>(e);
    if (!p || p->Weapon.empty()) return {};
    WeaponPickupComponent taken = *p;
    world.Registry.emplace_or_replace<DeactivatedTag>(e);
    world.SyncActiveInHierarchy();
    Log::Info("[WeaponPickup] picked up " + taken.Weapon + (taken.Attachment.empty() ? "" : " (" + taken.Attachment + ")"));
    return taken;
}

} // namespace WeaponPickup
