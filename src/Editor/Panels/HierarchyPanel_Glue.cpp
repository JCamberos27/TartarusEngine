// EditorLayer methods that now forward to HierarchyPanel: the surface the toolbar module, the host glue and the tests call
// is unchanged while the code lives in the panel.
#include "EditorLayer.h"
#include "Panels/HierarchyPanel.h"

void EditorLayer::DrawAddEntityItems(World& world, AssetLibrary& assets, Camera& editorCamera) {
    m_Hierarchy->DrawAddEntityItems(world, assets, editorCamera);
}

bool EditorLayer::SceneSearchActive() const {
    return m_Hierarchy->SceneSearchActive();
}

void EditorLayer::HierarchyExpandAll(World& world, bool open) {
    m_Hierarchy->HierarchyExpandAll(world, open);
}

void EditorLayer::DrawHierarchyTreeBody(World& world, AssetLibrary& assets) {
    m_Hierarchy->DrawHierarchyTreeBody(world, assets);
}

const std::vector<entt::entity>& EditorLayer::HierarchyCreationOrder(const World& world) const {
    return m_Hierarchy->HierarchyCreationOrder(world);
}

int EditorLayer::HierarchyCreationOrdinal(const World& world, entt::entity e) const {
    return m_Hierarchy->HierarchyCreationOrdinal(world, e);
}

void EditorLayer::ReorderHierarchySiblings(World& world, const std::vector<entt::entity>& moving, entt::entity anchor, bool after, bool recordUndo) {
    m_Hierarchy->ReorderHierarchySiblings(world, moving, anchor, after, recordUndo);
}

std::vector<entt::entity> EditorLayer::HierarchySiblingsInOrder(const World& world, entt::entity parent) const {
    return m_Hierarchy->HierarchySiblingsInOrder(world, parent);
}

bool EditorLayer::MatchesSceneSearch(const World& world, entt::entity entity) const { return m_Hierarchy->MatchesHierarchyFilter(world, entity); }
