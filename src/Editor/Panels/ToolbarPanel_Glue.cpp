// EditorLayer methods that now forward to ToolbarPanel: the surface the toolbar module, the host glue and the tests call
// is unchanged while the code lives in the panel.
#include "EditorLayer.h"
#include "Panels/ToolbarPanel.h"

void EditorLayer::DrawViewportActionBar(World& world, AssetLibrary& assets, bool playing, bool maximized, bool paused) {
    m_Toolbar->DrawViewportActionBar(world, assets, playing, maximized, paused);
}

float EditorLayer::ToolbarHeightPx() const {
    return m_Toolbar->ToolbarHeightPx();
}

void EditorLayer::DrawFileMenuBody(World& world, AssetLibrary& assets) {
    m_Toolbar->DrawFileMenuBody(world, assets);
}

void EditorLayer::DrawEditMenuBody(World& world, AssetLibrary& assets) {
    m_Toolbar->DrawEditMenuBody(world, assets);
}

void EditorLayer::DrawViewMenuBody(World& world, Camera& editorCamera) {
    m_Toolbar->DrawViewMenuBody(world, editorCamera);
}

void EditorLayer::DrawWindowMenuBody() {
    m_Toolbar->DrawWindowMenuBody();
}

void EditorLayer::FillStatusBarState(EditorModuleStatusBarState& out) const {
    m_Toolbar->FillStatusBarState(out);
}

void EditorLayer::StatusBarAction(World& world, Camera& editorCamera, int action) {
    m_Toolbar->StatusBarAction(world, editorCamera, action);
}

void EditorLayer::DrawHistoryListBody(World& world, AssetLibrary& assets) {
    m_Toolbar->DrawHistoryListBody(world, assets);
}
