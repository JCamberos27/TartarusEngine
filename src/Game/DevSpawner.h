#pragma once
#include <entt/entt.hpp>
#include <glm/glm.hpp>
#include <string>
#include <vector>

class World;
class AssetLibrary;
class FirstPersonPresentation;

// F11 / F12 in Play (FKeyRow.h): F11 an item at the crosshair, facing the player; Shift picks the next variant without
// spawning. F12 takes away everything it made. The items are real things on the floor: a Volkov ammo box the player picks up with Interact (E), which refills the guns of its caliber,
// or a Christmas present to knock about.
class DevSpawner {
public:
    struct Context {
        World* WorldPtr = nullptr;
        AssetLibrary* Assets = nullptr;
        FirstPersonPresentation* Gun = nullptr; // the player's weapons: what a pickup gives
        glm::vec3 Eye{0.0f}, Front{0.0f, 0.0f, -1.0f};
        float Dt = 0.0f;
        bool Keys = false;     // the F-row may act (Play, the game has input, not typing)
        bool Interact = false; // Interact pressed this frame
    };
    void Update(const Context& c);
    void Stop(World& world); // the props and guns go now (F12 uses it)
    // Play ended: the play world took everything with it, so just let go of the handles (never destroy by id in the
    // edit world: the ids are reused).
    void Forget();

    int Spawned() const; // what F12 would clear (tests)

private:
    void SpawnItem(const Context& c);
    void Clear(const Context& c);
    void Pickups(const Context& c);
    void Place(const Context& c, glm::vec3& at, float& yawDeg) const;
    int m_Item = 0;
    std::vector<entt::entity> m_Props;
    struct Pickup {
        entt::entity Entity = entt::null;
        std::string Caliber; // what it refills (empty: every gun)
        std::string Name;
    };
    std::vector<Pickup> m_Pickups; // ammo boxes, picked up with Interact
};
