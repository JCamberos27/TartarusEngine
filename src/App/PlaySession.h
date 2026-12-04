#pragma once

#include <entt/entt.hpp>
#include <glm/glm.hpp>

class AssetLibrary;
class BloodFx;
class BulletHoleList;
class Camera;
class CombatFx;
class CombatHud;
class EditorLayer;
class FirstPersonBody;
class FirstPersonPresentation;
struct Flashlight;
class FxSprites;
class GameViewPanel;
class GravityGun;
class Player;
class ShellCasings;
class WeaponFxRenderer;
class Window;
class World;

// The play-mode state bits the session's frame loop reads. Play is not a whole-screen mode swap: three independent bits
// describe it -
//   EditorUIVisible - the editor panels + dockspace are shown (true whenever NOT maximized)
//   Playing         - the scene is simulating; the Game panel renders from the player camera
//   Maximized       - the Game view fills the window and the editor panels are hidden
// Pressing Play just flips Playing; the game runs inside the docked Game panel with the editor still fully usable.
// The Fullscreen button next to Stop toggles Maximized.
struct PlayState {
    bool EditorUIVisible = true;
    bool Playing = false;
    bool Paused = false; // #236: simulation frozen, rendering continues; Step advances one frame
    bool Maximized = false;
    // In-panel play is click-to-focus: the game only reads mouse/keyboard once the user has clicked inside the Game
    // view. Esc (or Stop) hands control back to the editor. Ignored while maximized - that path uses the cursor-lock
    // state directly, like the old Play mode.
    bool GameInputEngaged = false;
    // #165 - what Play renders through: the first-person player (UsesPlayer), or the scene's Camera entity
    // (CameraEntity), mirrored each frame into the session's playSceneCam.
    bool UsesPlayer = true;
    bool GravityGun = true;
    float BaseFov = 58.7f;         // the player's vertical FOV / mouse sensitivity; the
    float BaseSensitivity = 0.1f;  // weapon's ADS zoom scales both from these each frame
    entt::entity CameraEntity = entt::null;
    // The scene's First Person Controller while Playing: it rides the player's feet and yaw, so selecting it (and
    // Shift+F in the Scene view) tracks the player. Play reverts it on Stop.
    entt::entity ControllerEntity = entt::null;
    int ErrPauseSeen = 0; // #236 A5 - error count baseline for "Error Pause", re-armed each Play
};

// Entering and leaving Play. Unity's play-mode contract: entering Play snapshots the scene and leaving it restores
// that snapshot, so gameplay (shot crates, moved objects) never silently becomes an edit. EditorLayer owns the
// snapshot; PlayState holds the state bits; this sets up and tears down the systems Play runs.
class PlaySession {
public:
    PlaySession(PlayState& state, Window& window, World& world, AssetLibrary& assets,
                EditorLayer& editor, GameViewPanel& gameView, Camera& editorCamera, Player& player, Flashlight& flashlight,
                GravityGun& gravityGun, FirstPersonPresentation& presentation, FirstPersonBody& body,
                CombatFx& combatFx, WeaponFxRenderer& weaponFx, BloodFx& bloodFx,
                FxSprites& fxSprites, BulletHoleList& bulletHoles, ShellCasings& shellCasings)
        : m_State(state), m_Window(window), m_World(world), m_Assets(assets), m_Editor(editor),
          m_GameView(gameView), m_EditorCamera(editorCamera), m_Player(player), m_Flashlight(flashlight),
          m_GravityGun(gravityGun), m_Presentation(presentation), m_Body(body), m_CombatFx(combatFx),
          m_WeaponFx(weaponFx), m_BloodFx(bloodFx), m_FxSprites(fxSprites),
          m_BulletHoles(bulletHoles), m_ShellCasings(shellCasings) {}

    void Start(); // no-op while playing
    void Stop();  // no-op while stopped

private:
    PlayState& m_State;
    Window& m_Window;
    World& m_World;
    AssetLibrary& m_Assets;
    EditorLayer& m_Editor;
    GameViewPanel& m_GameView;
    Camera& m_EditorCamera;
    Player& m_Player;
    Flashlight& m_Flashlight;
    GravityGun& m_GravityGun;
    FirstPersonPresentation& m_Presentation;
    FirstPersonBody& m_Body;
    CombatFx& m_CombatFx;
    WeaponFxRenderer& m_WeaponFx;
    BloodFx& m_BloodFx;
    FxSprites& m_FxSprites;
    BulletHoleList& m_BulletHoles;
    ShellCasings& m_ShellCasings;
};

// #165 - the scene's First Person Controller (first active one in creation order), if any.
entt::entity FindFirstPersonController(World& world);
// The first active in-scene Camera entity (creation order), or entt::null.
entt::entity FindActiveSceneCamera(const World& world);
// #171 - the enabled Audio Listener the same way (the lowest Order, then creation order), or entt::null.
entt::entity FindActiveAudioListener(const World& world);
// #165 - yaw/pitch (Camera's convention) of an entity's forward (-Z) axis. Roll is dropped: Camera has none.
void YawPitchFromWorld(const glm::mat4& m, float& yawDeg, float& pitchDeg);
