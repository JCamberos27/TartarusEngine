#pragma once

#include <glm/glm.hpp>
#include <string>
#include <entt/entt.hpp>

class World;

// Ammo boxes the player opens and takes with Interact (E) while playing (AmmoBoxComponent). The box's model carries its
// opening as a clip ("Open": the lid swings, the flaps fold out, the tray slides out with the rounds); the first Interact
// plays it, the next takes the box. Play -> Stop reloads the authored scene, so every box comes back shut.
namespace AmmoBox {

// The nearest box under the crosshair within Openable::kReach and not behind a wall (its distance in `outDist`), or null.
entt::entity Pick(World& world, const glm::vec3& eye, const glm::vec3& forward, float* outDist = nullptr);

// One Play frame: with `interact`, the box under the crosshair opens (shut) or is taken (open: it leaves the scene).
// Every opening box moves on. Returns the caliber of a box taken this frame, else empty.
std::string Update(World& world, const glm::vec3& eye, const glm::vec3& forward, bool interact, float dt);

// The box's opening, 0 shut .. 1 open, posed now (an opening of 0 is the bind pose). False when `e` is no ammo box
// or its model has no "Open" clip.
bool Pose(World& world, entt::entity e, float t);

} // namespace AmmoBox
