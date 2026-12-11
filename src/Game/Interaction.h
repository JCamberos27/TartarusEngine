#pragma once
// What Interact reaches (Openable, LightSwitch, AmmoBox, WeaponPickup), the parts they share. Each kind still finds its
// own nearest candidate under the crosshair; what they ask of the world is shared:
//   - MayReach: the cheap test that keeps a far box out of the ray-box maths (one inverse of its transform each);
//   - Unblocked: whether a wall stands in front. Every kind asks along the same ray, so the world is asked once a frame:
//     the first solid within reach, kept per registry for the frame, the eye and the direction it was cast for.
#include <entt/entt.hpp>
#include <glm/glm.hpp>

class World;

namespace Interaction {

// False when the box lo..hi placed by `xform` can't be met by a ray from `eye` within `reach` (it is further off than
// its own bounding sphere): such a box is a miss for RayBox too. True is only "perhaps".
bool MayReach(const glm::mat4& xform, const glm::vec3& lo, const glm::vec3& hi, const glm::vec3& eye, float reach);

// True when nothing solid stands between `eye` and `target`, `dist` along unit `dir` (dist <= Openable::kReach): the
// first solid the ray meets is `target`, part of it, or no nearer than it. The ray is cast once per frame (and eye and
// direction) however many kinds and calls ask.
bool Unblocked(World& world, const glm::vec3& eye, const glm::vec3& dir, entt::entity target, float dist);

// Forgets the kept ray: the world's solids changed within the frame (a box taken, a collider switched).
void Invalidate(World& world);

// Rays cast so far (tests and the profiler: one per frame, not one per Pick).
unsigned long long RaysCast();

} // namespace Interaction
