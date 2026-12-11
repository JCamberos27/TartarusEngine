// EditorLayer methods that now forward to InspectorPanel: the surface the toolbar module, the host glue and the tests call
// is unchanged while the code lives in the panel.
#include "EditorLayer.h"
#include "Panels/InspectorPanel.h"

void EditorLayer::DrawInspectorBody(World& world, AssetLibrary& assets) {
    m_Inspector->DrawInspectorBody(world, assets);
}

std::vector<std::string> EditorLayer::ShaderChoices(AssetLibrary& assets) {
    return m_Inspector->ShaderChoices(assets);
}
