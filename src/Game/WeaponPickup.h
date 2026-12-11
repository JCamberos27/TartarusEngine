#pragma once

#include <glm/glm.hpp>
#include <string>
#include <entt/entt.hpp>

#include "ComponentsGameplay.h"

class World;

// Guns lying in the world (WeaponPickupComponent): Interact (E) while playing picks one up. The player starts unarmed
// (PlayFrame); a gun picked up goes to its slot and is drawn. Play -> Stop reloads the authored scene, so every gun is
// back where it lay.
namespace WeaponPickup {

// The nearest gun under the crosshair within Openable::kReach and not behind a wall (its distance in `outDist`), or null.
entt::entity Pick(World& world, const glm::vec3& eye, const glm::vec3& forward, float* outDist = nullptr);

// Every frame (editing and playing): a gun's rig carries the first-person pouch's spare magazine (its def's spareMagazine
// bones), which floats beside the gun lying there. Hidden (scaled away in the pose), once per model instance.
void HideSpares(World& world);

// Takes `e` (it leaves the scene) and returns what it was: the weapon file and, for an attachment, its id. Weapon empty
// when `e` is no pickup.
WeaponPickupComponent Take(World& world, entt::entity e);

} // namespace WeaponPickup
