#pragma once

#include <entt/entt.hpp>
#include <glm/glm.hpp>

#include "App/PlayState.h"

class AssetLibrary;
class Camera;
class EditorLayer;
struct Flashlight;
class GameViewPanel;
class Player;
class PlayerBody;
class Window;
class World;

// PlayState: Play's state bits (App/PlayState.h), read by the runtime's PlayFrame too.

// Entering and leaving Play. Unity's play-mode contract: entering Play snapshots the scene and leaving it restores
// that snapshot, so gameplay (shot crates, moved objects) never silently becomes an edit. EditorLayer owns the
// snapshot; PlayState holds the state bits; this sets up and tears down the systems Play runs.
class PlaySession {
public:
    PlaySession(PlayState& state, Window& window, World& world, AssetLibrary& assets,
                EditorLayer& editor, GameViewPanel& gameView, Camera& editorCamera, Player& player, Flashlight& flashlight,
                PlayerBody& body)
        : m_State(state), m_Window(window), m_World(world), m_Assets(assets), m_Editor(editor),
          m_GameView(gameView), m_EditorCamera(editorCamera), m_Player(player), m_Flashlight(flashlight), m_Body(body) {}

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
    PlayerBody& m_Body;
};

// #165 - the scene's First Person Controller (first active one in creation order), if any.
entt::entity FindFirstPersonController(World& world);
// #165 - yaw/pitch (Camera's convention) of an entity's forward (-Z) axis. Roll is dropped: Camera has none.
void YawPitchFromWorld(const glm::mat4& m, float& yawDeg, float& pitchDeg);
