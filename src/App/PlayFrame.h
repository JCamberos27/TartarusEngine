#pragma once
#include <cstdint>

class AssetLibrary;
class BloodFx;
class BulletHoleList;
class Camera;
class CombatFx;
class CombatHud;
class CombatWiring;
class DevSpawner;
class EditorLayer;
class FirstPersonBody;
class FirstPersonPresentation;
struct Flashlight;
class FxSprites;
class GravityGun;
class HotReloadGameModule;
class Player;
class ShellCasings;
class ThirdPersonView;
struct StillModelCache;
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
    Camera* gameCam = nullptr; // the camera the game view renders through (the default ears)
    PlayState* play = nullptr; // Play's state bits (App/PlaySession.h)

    World* world = nullptr;
    AssetLibrary* assets = nullptr;
    EditorLayer* editor = nullptr;
    HotReloadGameModule* gameModule = nullptr;
    StillModelCache* stillModels = nullptr; // the animation tick's gather (shared with the pre-skin pass)

    // The player
    Player* player = nullptr;
    FirstPersonPresentation* firstPersonPresentation = nullptr;
    FirstPersonBody* firstPersonBody = nullptr;
    GravityGun* gravityGun = nullptr;
    Flashlight* flashlight = nullptr;
    ThirdPersonView* thirdPersonView = nullptr; // V: the over-the-shoulder view (null: first person only)

    // The dev spawns and combat's effects
    DevSpawner* devSpawner = nullptr;
    CombatFx* combatFx = nullptr;
    const CombatWiring* combat = nullptr; // WorldImpact: a round into the world
    BloodFx* bloodFx = nullptr;
    FxSprites* fxSprites = nullptr;
    BulletHoleList* bulletHoles = nullptr;
    ShellCasings* shellCasings = nullptr;
};

// Play's per-frame simulation: the gravity gun and dev spawns, the physics step, the player and first-person update,
// the animators, first-person IK, the player's shots and their impacts, shell casings, combat FX and foley, and blood. Then, every frame, the game
// module's tick, particles and the models' animation advance.
class PlayFrame {
public:
    // The step itself: main calls it only when gameplay advances this frame (playing and not paused, or a Step).
    void Simulate(const PlayFrameInputs& in);

    // The game module's tick, particles and animations: every frame, playing or not (each picks its own clock).
    void Advance(const PlayFrameInputs& in);

private:
    // With a weapon (Animation Set) on the controller, the gravity gun is the unarmed slot:
    // live only while the weapon is holstered (2 / scroll / Holster), off while it's in hand.
    static bool GravityGunLive(const PlayFrameInputs& in);
};
