#pragma once

#include <entt/entt.hpp>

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
    // #165 - whether Play runs the first-person player (the scene has a First Person Controller). Without one, Play
    // renders through the editor camera's pose at the moment Play started.
    bool UsesPlayer = true;
    // The scene's First Person Controller while Playing: it rides the player's feet and yaw, so selecting it (and
    // Shift+F in the Scene view) tracks the player. Play reverts it on Stop.
    entt::entity ControllerEntity = entt::null;
    int ErrPauseSeen = 0; // #236 A5 - error count baseline for "Error Pause", re-armed each Play
};
