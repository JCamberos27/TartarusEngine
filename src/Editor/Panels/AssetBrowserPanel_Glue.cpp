// EditorLayer methods that now forward to AssetBrowserPanel: the surface the toolbar module, the host glue and the tests call
// is unchanged while the code lives in the panel.
#include "EditorLayer.h"
#include "Panels/AssetBrowserPanel.h"

bool EditorLayer::PingAssetPath(AssetLibrary& assets, const std::string& path) {
    return m_AssetBrowser->PingAssetPath(assets, path);
}

void EditorLayer::SetAssetTreeWidthPx(float px, bool commit) {
    m_AssetBrowser->SetAssetTreeWidthPx(px, commit);
}

void EditorLayer::AssetBrowserCreateFolder(World& world, AssetLibrary& assets, const std::string& path) {
    m_AssetBrowser->AssetBrowserCreateFolder(world, assets, path);
}

void EditorLayer::AssetBrowserRenameFolder(World& world, AssetLibrary& assets, const std::string& oldPath, const std::string& newPath) {
    m_AssetBrowser->AssetBrowserRenameFolder(world, assets, oldPath, newPath);
}

void EditorLayer::AssetBrowserMoveAssetToFolder(World& world, AssetLibrary& assets, const std::string& assetKey, const std::string& folder) {
    m_AssetBrowser->AssetBrowserMoveAssetToFolder(world, assets, assetKey, folder);
}

void EditorLayer::AssetBrowserImportViaDialog(World& world, AssetLibrary& assets, int kind, const std::string& intoFolder) {
    m_AssetBrowser->AssetBrowserImportViaDialog(world, assets, kind, intoFolder);
}

std::string EditorLayer::AssetBrowserTreeFrameSetup(AssetLibrary& assets) {
    return m_AssetBrowser->AssetBrowserTreeFrameSetup(assets);
}

void EditorLayer::AssetGridFrameBegin(World& world, AssetLibrary& assets) {
    m_AssetBrowser->AssetGridFrameBegin(world, assets);
}

void EditorLayer::DrawAssetCell(World& world, AssetLibrary& assets, int index, float cellW, float cellH, bool gridMode) {
    m_AssetBrowser->DrawAssetCell(world, assets, index, cellW, cellH, gridMode);
}

void EditorLayer::HandleAssetGridBackground(World& world, AssetLibrary& assets) {
    m_AssetBrowser->HandleAssetGridBackground(world, assets);
}

void EditorLayer::GetAssetSelectionSummary(AssetLibrary& assets, char* out, int n) const {
    m_AssetBrowser->GetAssetSelectionSummary(assets, out, n);
}

void EditorLayer::SetAssetIconSize(float px, bool commit) {
    m_AssetBrowser->SetAssetIconSize(px, commit);
}

void EditorLayer::ToggleAssetViewMode() {
    m_AssetBrowser->ToggleAssetViewMode();
}

int EditorLayer::GetAssetViewMode() const {
    return m_AssetBrowser->GetAssetViewMode();
}

unsigned int EditorLayer::ModelThumbnail(Model& model) {
    return m_AssetBrowser->ModelThumbnail(model);
}

unsigned int EditorLayer::MaterialThumbnail(const std::shared_ptr<MaterialAsset>& ma) {
    return m_AssetBrowser->MaterialThumbnail(ma);
}

void EditorLayer::InvalidateModelThumbnail(const std::string& path) {
    m_AssetBrowser->InvalidateModelThumbnail(path);
}

void EditorLayer::RefreshScenesListingIfNeeded() {
    m_AssetBrowser->RefreshScenesListingIfNeeded();
}

void EditorLayer::RefreshProjectAssetIndexIfNeeded(AssetLibrary& assets) {
    m_AssetBrowser->RefreshProjectAssetIndexIfNeeded(assets);
}

std::vector<EditorLayer::AssetRefChoice> EditorLayer::AssetRefChoices(AssetLibrary& assets, ReflectAssetKind kind) {
    return m_AssetBrowser->AssetRefChoices(assets, kind);
}

void EditorLayer::RefreshAssetBrowser() {
    m_AssetBrowser->RefreshAssetBrowser();
}

void EditorLayer::ClearAssetSelection() {
    m_AssetBrowser->ClearAssetSelection();
}

bool EditorLayer::ApplyAssetDrop(World& world, AssetLibrary& assets, entt::entity target, const std::string& payloadType, const std::string& path, int slot, const glm::vec3& dropPosition) {
    return m_AssetBrowser->ApplyAssetDrop(world, assets, target, payloadType, path, slot, dropPosition);
}

void EditorLayer::AssetBrowserBeginRenameFolder(const std::string& path) { m_AssetBrowser->BeginRenameAsset(path, true, path.substr(path.find_last_of('/') + 1)); }

void EditorLayer::AssetBrowserSetFolderExpanded(AssetLibrary& a, const std::string& p, bool e, bool r) { m_AssetBrowser->SetFolderExpandedRecursive(a, p, e, r); }

void EditorLayer::AssetGridFrameEnd(World& world, AssetLibrary& assets) { m_AssetBrowser->DrawDeleteConfirmPopup(world, assets); }
