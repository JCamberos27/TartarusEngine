#pragma once

#include <entt/entt.hpp>
#include <glm/glm.hpp>

class AssetLibrary;
class Player;
class PlayerBody;
class World;
struct Flashlight;

// #165 - the scene's First Person Controller (first active one in creation order), if any.
entt::entity FindFirstPersonController(World& world);
// #165 - yaw/pitch (Camera's convention) of an entity's forward (-Z) axis. Roll is dropped: Camera has none.
void YawPitchFromWorld(const glm::mat4& m, float& yawDeg, float& pitchDeg);

// Play's player: a fresh Player and Flashlight, set up from the scene's First Person Controller (its movement, camera
// rig and capsule), standing at its transform, with the animated body started. Returns the controller, or entt::null
// when the scene has none (the player is left fresh: the caller places its camera). The editor's Play and the player
// build both start this way.
entt::entity SpawnPlayer(World& world, AssetLibrary& assets, Player& player, Flashlight& flashlight, PlayerBody& body);
