#include "Interaction.h"

#include "Components.h"
#include "TimeService.h"
#include "Openable.h"
#include "PhysicsTypes.h" // RaycastHit
#include "PhysicsWorld.h"
#include "World.h"

#include <cmath>

namespace Interaction {
namespace {

// The first solid along one ray, from the eye to Openable::kReach, for one frame.
struct FirstHit {
    bool Valid = false;
    std::uint64_t Frame = 0, SceneLoads = 0;
    bool Physics = false;
    glm::vec3 Eye{0.0f}, Dir{0.0f};
    bool Hit = false;
    float Distance = 0.0f;
    entt::entity Entity = entt::null;
};

unsigned long long g_Rays = 0;

bool IsSelfOrAncestor(World& world, entt::entity of, entt::entity candidate) {
    for (entt::entity e = of; e != entt::null && world.Registry.valid(e);) {
        if (e == candidate) return true;
        const auto* h = world.Registry.try_get<HierarchyComponent>(e);
        e = h ? h->Parent : entt::null;
    }
    return false;
}

} // namespace

bool MayReach(const glm::mat4& xform, const glm::vec3& lo, const glm::vec3& hi, const glm::vec3& eye, float reach) {
    const glm::vec3 centre = glm::vec3(xform * glm::vec4((lo + hi) * 0.5f, 1.0f));
    // The Frobenius norm of the 3x3 is at least its largest stretch, whatever the shear the parents put in.
    float stretch2 = 0.0f;
    for (int c = 0; c < 3; ++c) stretch2 += glm::dot(glm::vec3(xform[c]), glm::vec3(xform[c]));
    const float radius = 0.5f * glm::length(hi - lo) * std::sqrt(stretch2);
    const glm::vec3 d = centre - eye;
    const float far = reach + radius + 1e-3f;
    return glm::dot(d, d) <= far * far;
}

bool Unblocked(World& world, const glm::vec3& eye, const glm::vec3& dir, entt::entity target, float dist) {
    auto& c = world.Registry.ctx().contains<FirstHit>() ? world.Registry.ctx().get<FirstHit>()
                                                        : world.Registry.ctx().emplace<FirstHit>();
    const std::uint64_t frame = Time::FrameCount();
    const bool physics = PhysicsWorld::IsActive();
    if (!(c.Valid && c.Frame == frame && c.SceneLoads == world.SceneLoads && c.Physics == physics && c.Eye == eye && c.Dir == dir)) {
        c.Valid = true;
        c.Frame = frame;
        c.SceneLoads = world.SceneLoads;
        c.Physics = physics;
        c.Eye = eye;
        c.Dir = dir;
        c.Hit = false;
        c.Entity = entt::null;
        if (physics) {
            const float o3[3] = {eye.x, eye.y, eye.z}, d3[3] = {dir.x, dir.y, dir.z};
            RaycastHit hit;
            ++g_Rays;
            if (PhysicsWorld::Raycast(o3, d3, Openable::kReach, hit)) {
                c.Hit = true;
                c.Distance = hit.Distance;
                c.Entity = static_cast<entt::entity>(hit.Entity);
            }
        }
    }
    // A ray as long as `dist` would have met the same first solid, or none: blocked is a solid more than 15 cm short of
    // the target that isn't the target or part of it.
    return !(c.Hit && c.Distance <= dist && c.Distance + 0.15f < dist && !IsSelfOrAncestor(world, target, c.Entity));
}

void Invalidate(World& world) {
    if (auto* c = world.Registry.ctx().find<FirstHit>()) c->Valid = false;
}

unsigned long long RaysCast() { return g_Rays; }

} // namespace Interaction
