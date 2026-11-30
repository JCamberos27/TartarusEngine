#pragma once

class AssetLibrary;
class FirstPersonPresentation;
class NpcDirector;
class PlayerVitals;
class World;

// The Play-mode Dev panel (an ImGui window, F8): god mode, infinite ammo, the time scale, the Blood Lab, and - while the
// scene has training dummies - kill all / respawn them. (The AI debug overlay is F6's.) State only: the host feeds the
// flags into the frame (ammo refill).
//
// Hotkeys (Play): F8 the panel; god mode (no default key).
class DevPanel {
public:
    bool Open = false;
    bool InfiniteAmmo = false;

    // A new Play: everything back to normal.
    void Reset(PlayerVitals& vitals);

    struct Context {
        World* WorldPtr = nullptr;
        AssetLibrary* Assets = nullptr;
        NpcDirector* Npcs = nullptr;
        PlayerVitals* Vitals = nullptr;
        FirstPersonPresentation* Weapon = nullptr;
        bool* BloodLab = nullptr; // the Blood Lab window's open flag
    };
    void Draw(const Context& ctx); // call inside an ImGui frame while Open
};
