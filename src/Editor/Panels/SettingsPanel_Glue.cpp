// EditorLayer methods that now forward to SettingsPanel: the surface the toolbar module, the host glue and the tests call
// is unchanged while the code lives in the panel.
#include "EditorLayer.h"
#include "Panels/SettingsPanel.h"

bool EditorLayer::IsLightSuppressed(const World& world, entt::entity e) const {
    return m_Settings->IsLightSuppressed(world, e);
}
