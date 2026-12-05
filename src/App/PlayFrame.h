#pragma once
#include <cstdint>

#include "Game/Npc/NpcSystem.h"
#include "Game/Weapons/FirstPersonWeapon.h"

class AssetLibrary;
struct Flashlight;
class Player;
class PlayerBody;
struct PlayState;
class World;

// What Play's per-frame simulation step reads, gathered once per frame (the Renderer/ShadowFrame pattern: pointers to
// the session's long-lived objects, no ownership).
struct PlayFrameInputs {
    // This frame
    float dt = 0.0f;      // real time
    float gameDt = 0.0f;  // the game clock's step (time-scaled, 0 while paused)
    bool simThisFrame = false;
    bool gameHasInput = false;
    bool devKeys = false;
    std::uint64_t frameIndex = 0;
    PlayState* play = nullptr; // Play's state bits (App/PlaySession.h)

    World* world = nullptr;
    AssetLibrary* assets = nullptr;

    // The player (the bodiless walker) and its flashlight
    Player* player = nullptr;
    Flashlight* flashlight = nullptr;
    PlayerBody* body = nullptr; // the player's animated body (inactive: the bodiless walker)
};

// Play's per-frame simulation: interact (doors, light switches), the physics step, the player's move and look, the
// flashlight, the scripted NPCs (and the player's shots that strike them). Then, every frame, the light flickers.
class PlayFrame {
public:
    // The step itself: main calls it only when gameplay advances this frame (playing and not paused, or a Step).
    void Simulate(const PlayFrameInputs& in);

    // The light flickers: every frame (they run only on frames the game advances).
    void Advance(const PlayFrameInputs& in);

    // Play is over (called every frame while not playing): the weapon's rig entities go, the NPCs are forgotten.
    void EndPlay(World& world) {
        m_Weapon.Despawn(world);
        if (m_Npcs.Active()) m_Npcs.Stop();
        m_NpcsTried = false;
    }

    // The player's gun (Game/Weapons): its first-person arms and weapon, ammo and actions.
    FirstPersonWeapon& Weapon() { return m_Weapon; }
    // The weapon the player starts with (a weapon file, project-relative).
    static constexpr const char* kStartingWeapon = "weapons/aks74u.weapon.json";

    // The scene's scripted NPCs (Game/Npc/NpcSystem.h), spawned on Play's first step.
    Npc::NpcSystem& Npcs() { return m_Npcs; }

private:
    void UpdateWeapon(const PlayFrameInputs& in);

    void UpdateNpcs(const PlayFrameInputs& in);

    FirstPersonWeapon m_Weapon;
    bool m_WeaponLoadTried = false;
    Npc::NpcSystem m_Npcs;
    bool m_NpcsTried = false;
};
