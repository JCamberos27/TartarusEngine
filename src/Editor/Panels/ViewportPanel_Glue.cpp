// EditorLayer methods that now forward to ViewportPanel: the surface the toolbar module, the host glue and the tests call
// is unchanged while the code lives in the panel.
#include "EditorLayer.h"
#include "Panels/ViewportPanel.h"

void EditorLayer::FrameSceneBounds(World& world, Camera& editorCamera) {
    m_Viewport->FrameSceneBounds(world, editorCamera);
}

void EditorLayer::UpdateHoverPick(World& world, Camera& editorCamera) {
    m_Viewport->UpdateHoverPick(world, editorCamera);
}

bool EditorLayer::GetSelectionCenter(World& world, glm::vec3& outCenter) const {
    return m_Viewport->GetSelectionCenter(world, outCenter);
}

void EditorLayer::FocusOnSelection(World& world, Camera& editorCamera) {
    m_Viewport->FocusOnSelection(world, editorCamera);
}

bool EditorLayer::CanSnapSelectionToGround(World& world) const {
    return m_Viewport->CanSnapSelectionToGround(world);
}

void EditorLayer::SnapSelectionToGround(World& world) {
    m_Viewport->SnapSelectionToGround(world);
}

bool EditorLayer::FindVertexUnderCursor(World& world, Camera& editorCamera, glm::vec3& outLocalPos) const {
    return m_Viewport->FindVertexUnderCursor(world, editorCamera, outLocalPos);
}

void EditorLayer::UpdateVertexDrag(World& world, Camera& editorCamera) {
    m_Viewport->UpdateVertexDrag(world, editorCamera);
}

void EditorLayer::DrawGizmo(World& world, Camera& editorCamera) {
    m_Viewport->DrawGizmo(world, editorCamera);
}

void EditorLayer::DrawEntityIcons(World& world, Camera& editorCamera) {
    m_Viewport->DrawEntityIcons(world, editorCamera);
}

void EditorLayer::DrawLightGizmos(World& world, Camera& editorCamera) {
    m_Viewport->DrawLightGizmos(world, editorCamera);
}

void EditorLayer::DrawReflectionProbeGizmos(World& world, Camera& editorCamera) {
    m_Viewport->DrawReflectionProbeGizmos(world, editorCamera);
}

void EditorLayer::UpdateLightHandles(World& world, Camera& editorCamera) {
    m_Viewport->UpdateLightHandles(world, editorCamera);
}

void EditorLayer::HandleViewportPicking(World& world, Camera& editorCamera) {
    m_Viewport->HandleViewportPicking(world, editorCamera);
}

void EditorLayer::HandleHandToolPan(Camera& editorCamera) {
    m_Viewport->HandleHandToolPan(editorCamera);
}

void EditorLayer::UpdateLockViewToSelection(World& world, Camera& editorCamera) {
    m_Viewport->UpdateLockViewToSelection(world, editorCamera);
}

void EditorLayer::DrawViewGizmo(World& world, Camera& editorCamera) {
    m_Viewport->DrawViewGizmo(world, editorCamera);
}

void EditorLayer::DrawViewportDropTarget(World& world, AssetLibrary& assets, Camera& editorCamera) {
    m_Viewport->DrawViewportDropTarget(world, assets, editorCamera);
}

float EditorLayer::KitModuleOf(World& world, entt::entity e) const {
    return m_Viewport->KitModuleOf(world, e);
}

void EditorLayer::LookThroughLight(World& world, Camera& editorCamera, entt::entity light) {
    m_Viewport->LookThroughLight(world, editorCamera, light);
}

void EditorLayer::UpdateLookThrough(World& world, Camera& editorCamera) {
    m_Viewport->UpdateLookThrough(world, editorCamera);
}

bool EditorLayer::DropLightToSurface(World& world, entt::entity light) {
    return m_Viewport->DropLightToSurface(world, light);
}

void EditorLayer::SnapToView(World& world, Camera& editorCamera, float yaw, float pitch, bool orthographic) {
    m_Viewport->SnapToView(world, editorCamera, yaw, pitch, orthographic);
}

void EditorLayer::ToggleOrthographic(World& world, Camera& editorCamera) {
    m_Viewport->ToggleOrthographic(world, editorCamera);
}

void EditorLayer::UpdateViewTransition(Camera& editorCamera, float dt) {
    m_Viewport->UpdateViewTransition(editorCamera, dt);
}
