// The unified viewport: the Scene panel shows either the scene or the game, in the same rect.
// Play switches it to the game and Stop back to the scene. Window > Game still pops the Game view
// out into its own window (a second monitor, side by side); then the old tab behaviour applies.

#include "EditorLayer.h"
#include "EditorLayerInternal.h"
#include "EditorTheme.h"
#include "EditorUIPrimitives.h"
#include "GameViewPanel.h"

#include <imgui.h>
#include <imgui_internal.h> // ClearActiveID
#include <IconsFontAwesome6.h>

using namespace EditorInternal;

bool EditorLayer::GameViewPoppedOut() const {
    return m_GameView && m_GameView->IsWindowOpen();
}

bool EditorLayer::SceneImageWanted() const {
    return m_SceneViewportVisible && (m_ViewportMode == ViewportMode::Scene || GameViewPoppedOut());
}

bool EditorLayer::GameImageWanted() const {
    return m_SceneViewportVisible && !GameViewPoppedOut() && m_ViewportMode == ViewportMode::Game;
}

void EditorLayer::RequestGameTabFocus() {
    if (GameViewPoppedOut()) { m_FocusGameTabRequested = true; return; }
    m_FocusSceneTabRequested = true; // the viewport itself in front (not the Script IDE)
    SetViewportMode(ViewportMode::Game);
}

void EditorLayer::RequestSceneTabFocus() {
    m_FocusSceneTabRequested = true;
    if (!GameViewPoppedOut()) SetViewportMode(ViewportMode::Scene);
}

void EditorLayer::SetViewportMode(ViewportMode mode) {
    m_ViewportMode = mode;
}

// The header's Scene | Game segmented switch (Ctrl+` toggles it).
void EditorLayer::DrawViewportModeSwitch(float btnH) {
    const bool game = m_ViewportMode == ViewportMode::Game;
    const bool poppedOut = GameViewPoppedOut();
    if (ActionButton(ICON_FA_CUBE "  Scene", "The scene, with the editor camera and tools (Ctrl+`)", !game || poppedOut, ImVec2(0.0f, btnH)))
        SetViewportMode(ViewportMode::Scene);
    ImGui::SameLine(0.0f, 0.0f);
    ImGui::BeginDisabled(poppedOut);
    if (ActionButton(ICON_FA_GAMEPAD "  Game", poppedOut ? "The Game view is in its own window (close it to bring it back)"
                                                         : "What the player sees, through the game camera (Ctrl+`)\n"
                                                           "Drag it out to dock the Game view anywhere in the layout",
                     game && !poppedOut, ImVec2(0.0f, btnH)))
        SetViewportMode(ViewportMode::Game);
    // Dragged off the button: tear the Game view out into its own tab, carried by the mouse.
    if (!poppedOut && m_GameView && ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left, EditorTheme::Px(8.0f))) {
        ImGui::ClearActiveID();
        SetViewportMode(ViewportMode::Scene);
        m_GameView->SetWindowOpen(true);
        m_GameTearOff = true;
    }
    ImGui::EndDisabled();
}
