// #176 - Prefab Mode: edit a .prefab in isolation (Unity's "Open Prefab").
//
// Entering snapshots the open scene and its undo history (the same way Play does), clears the
// world and instantiates the prefab on its own. Edits get their own undo history; Save writes the
// root and its children back to the .prefab. Leaving saves any unsaved prefab edits (Unity's
// Auto Save), restores the scene snapshot and history - and because a scene stores prefab
// instances as links, every instance of the edited prefab comes back with the changes.
#include "EditorLayer.h"
#include "Panels/ToolbarPanel.h"
#include "EditorTheme.h"
#include "EditorLayerInternal.h"
#include "EditorUIHelpers.h"
#include "EditorUIPrimitives.h"
#include "EditorPanels.h"
#include "AssetLibrary.h"
#include "Camera.h"
#include "Components.h"
#include "Log.h"
#include "Core/Paths.h"
#include "SceneSerializer.h"
#include "World.h"

#include <imgui.h>
#include <imgui_internal.h>
#include <IconsFontAwesome6.h>

#include <climits>
#include <filesystem>

using namespace EditorInternal;

namespace {

// The prefab's root: the parentless entity with the lowest Order (normally the only one).
entt::entity FindPrefabRoot(const World& world, int* rootCount) {
    entt::entity best = entt::null;
    int bestOrder = INT_MAX, count = 0;
    for (entt::entity e : world.Registry.view<const TransformComponent>()) {
        const auto* h = world.Registry.try_get<HierarchyComponent>(e);
        if (h && h->Parent != entt::null) continue;
        ++count;
        const auto* o = world.Registry.try_get<OrderComponent>(e);
        const int order = o ? o->Value : 0;
        if (order < bestOrder) { bestOrder = order; best = e; }
    }
    if (rootCount) *rootCount = count;
    return best;
}

} // namespace

void EditorLayer::EnterPrefabMode(World& world, AssetLibrary& assets, const std::string& path) {
    if (m_InPlayMode) {
        Log::Warn("Stop Play mode before opening a prefab.");
        return;
    }
    if (InPrefabMode()) {
        if (m_PrefabModePath == path) return;
        ExitPrefabMode(world, assets);
        if (InPrefabMode()) return; // a failed save keeps the authored world open
    }
    std::error_code ec;
    if (!std::filesystem::is_regular_file(std::filesystem::u8path(path), ec)) {
        Log::Error("Prefab '" + path + "' doesn't exist.");
        return;
    }
    FinishGlobalUndo(world,true);
    JournalUnrecordedChange(world); // #15 - Back to Scene drops the baseline; keep that change a step
    m_PrefabModeSceneSnapshot = SceneSerializer::SaveToString(world);
    m_PrePrefabHistory = { m_UndoStack, m_RedoStack, m_UndoBaseJson.Text(), m_RedoBaseJson.Text(),
                           m_ContentDepth, m_SavedUndoDepth, true };
    m_PrefabModeSceneDirty = m_Dirty;

    world = World();
    ClearSelection();
    m_HierarchyVisibleOrder.clear();
    m_HierarchyVisibleBuild.clear();
    ClearUndoHistory();
    entt::entity root = SceneSerializer::InstantiatePrefab(world, assets, path);
    if (root == entt::null) {
        // Put the scene back exactly as it was.
        const bool restored = SceneSerializer::LoadFromString(world, assets, m_PrefabModeSceneSnapshot);
        RestorePrePrefabHistory();
        if (!restored) KeepUnrestoredSnapshot(m_PrefabModeSceneSnapshot, "Open Prefab");
        EnsureUndoScene(world);
        m_PrefabModeSceneSnapshot.clear();
        Log::Error("Couldn't open prefab '" + path + "'.");
        return;
    }
    // Edited directly, not as an instance of itself.
    world.Registry.remove<PrefabInstanceComponent>(root);
    // Preview environment belongs to the isolated world, not to the prefab hierarchy.
    // SavePrefab writes only the root and descendants, and Exit restores the scene's sky.
    ApplySkyPreset(world.Render.Sky, SkyPreset::ClearDay);
    world.Render.Sky.CloudsEnabled = false;
    world.Render.Sky.CloudShadows = false;
    world.Render.Sky.AerialPerspectiveScale = 0.0f;
    world.Render.SkyAmbientIntensity = 1.0f;
    m_PrefabModePath = path;
    m_Dirty = false;
    m_SavedUndoDepth = m_ContentDepth;
    SelectItem(root, false);
    m_EditPushedThisFrame = true; // selecting the root is part of opening, not a "Select" undo step
    EnsureUndoScene(world);
    if (m_EditorCameraPtr) {
        // The pose to come back to: where a running view transition is heading, else where the camera is.
        const Camera& cam = *m_EditorCameraPtr;
        if (m_ViewTransition.Active)
            m_PrefabModeCamera = {m_ViewTransition.ToPos, m_ViewTransition.ToYaw, m_ViewTransition.ToPitch,
                                  m_ViewTransition.ToFov, m_ViewTransition.ToOrthoHalfHeight, cam.Orthographic};
        else
            m_PrefabModeCamera = {cam.Position, cam.Yaw, cam.Pitch, cam.Fov, cam.OrthoHalfHeight, cam.Orthographic};
        m_HasPrefabModeCamera = true;
        FrameSceneBounds(world, *m_EditorCameraPtr);
    }
    Log::Info("Opened prefab " + ProjectPaths::Relativize(path) + " - Back to Scene saves it.");
}

bool EditorLayer::SavePrefabMode(World& world) {
    if (!InPrefabMode()) return false;
    int roots = 0;
    const entt::entity root = FindPrefabRoot(world, &roots);
    if (root == entt::null) {
        Log::Error("Prefab Mode: nothing to save - the prefab needs a root object.");
        return false;
    }
    if (roots > 1) {
        // Asset drops create scene roots. In this isolated world they belong to the prefab,
        // and must not disappear when SavePrefab serializes only the root's descendants.
        std::vector<entt::entity> addedRoots;
        for (auto e : world.Registry.view<TransformComponent>()) {
            const auto* h = world.Registry.try_get<HierarchyComponent>(e);
            if (e != root && (!h || h->Parent == entt::null)) addedRoots.push_back(e);
        }
        if (!addedRoots.empty()) PushUndo(world,"Parent prefab additions");
        for (auto e : addedRoots) if (!world.SetParent(e, root)) {
            Log::Error("Prefab Mode: couldn't parent an added object. Your edits remain open; move it under the prefab root and save again.");
            return false;
        }
    }
    if (!SceneSerializer::SavePrefab(world, root, m_PrefabModePath)) return false;
    SceneSerializer::ClearPrefabPristineCache(); // instances diff their overrides against the new file
    m_Dirty = false;
    m_SavedUndoDepth = m_ContentDepth;
    return true;
}

void EditorLayer::RestorePrePrefabHistory() {
    m_CurrentUndoScene.clear();
    if (!m_PrePrefabHistory.Valid) return;
    m_UndoStack = std::move(m_PrePrefabHistory.Undo);
    m_RedoStack = std::move(m_PrePrefabHistory.Redo);
    m_UndoBaseJson.Text() = std::move(m_PrePrefabHistory.UndoBase);
    m_RedoBaseJson.Text() = std::move(m_PrePrefabHistory.RedoBase);
    m_ContentDepth = m_PrePrefabHistory.ContentDepth;
    m_SavedUndoDepth = m_PrePrefabHistory.SavedDepth;
    m_PrePrefabHistory = {};
    m_HasStagedUndo = false;
    m_StagedUndoJson.clear();
    RefreshDirtyFromHistory();
    m_Dirty = m_PrefabModeSceneDirty;
}

void EditorLayer::ExitPrefabMode(World& world, AssetLibrary& assets, bool save) {
    if (!InPrefabMode()) return;
    const bool saved = !save || SavePrefabMode(world);
    if (!saved) {
        Log::Error("Prefab Mode: couldn't save the prefab. Your edits remain open.");
        return;
    }
    FinishGlobalUndo(world,true); // close the isolated world's transaction before restoring the scene
    SceneSerializer::ClearPrefabPristineCache();
    ClearSelection();
    m_HierarchyVisibleOrder.clear();
    m_HierarchyVisibleBuild.clear();
    const bool restored = SceneSerializer::LoadFromString(world, assets, m_PrefabModeSceneSnapshot);
    RestorePrePrefabHistory();
    if (!restored) KeepUnrestoredSnapshot(m_PrefabModeSceneSnapshot, "Back to Scene"); // after: it marks the scene unsaved
    m_PrefabModeSceneSnapshot.clear();
    m_EditPushedThisFrame = true; // the cleared selection is part of leaving, not a "Deselect" undo step
    EnsureUndoScene(world);
    if (m_HasPrefabModeCamera && m_EditorCameraPtr) {
        // The view transition that framed the prefab runs in real time: left alone it would carry on
        // in the scene. Stop it and put the camera back where the scene had it.
        Camera& cam = *m_EditorCameraPtr;
        m_ViewTransition.Active = false;
        cam.Position = m_PrefabModeCamera.Pos;
        cam.Yaw = m_PrefabModeCamera.Yaw;
        cam.Pitch = m_PrefabModeCamera.Pitch;
        cam.Fov = m_PrefabModeCamera.Fov;
        cam.OrthoHalfHeight = m_PrefabModeCamera.OrthoHalfHeight;
        cam.Orthographic = m_PrefabModeCamera.Ortho;
    }
    m_HasPrefabModeCamera = false;
    const std::string was = m_PrefabModePath;
    m_PrefabModePath.clear();
    Log::Info("Back to the scene from prefab " + ProjectPaths::Relativize(was) + ".");
}

void EditorLayer::DrawPrefabModeBar(World& world, AssetLibrary& assets) {
    if(!m_InspectorRequestedPrefab.empty()) {
        const std::string path=std::move(m_InspectorRequestedPrefab);m_InspectorRequestedPrefab.clear();
        EnterPrefabMode(world,assets,path);
    }
    if (!InPrefabMode()) return;
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    // A blue frame around the whole editor, like Play mode's orange one.
    const ImU32 col = EditorTheme::U32(EditorTheme::KindPrefab);
    const float t = 3.0f;
    ImGui::GetForegroundDrawList()->AddRect(ImVec2(vp->Pos.x + t * 0.5f, vp->Pos.y + t * 0.5f),
                                            ImVec2(vp->Pos.x + vp->Size.x - t * 0.5f, vp->Pos.y + vp->Size.y - t * 0.5f),
                                            col, 0.0f, 0, t);

    ImGuiWindow* sceneWindow = ImGui::FindWindowByName(EditorPanels::Scene);
    const bool haveViewport = m_ViewportSize.x > 50.0f && m_ViewportSize.y > 1.0f &&
                              sceneWindow && sceneWindow->Active && !sceneWindow->Hidden && !sceneWindow->SkipItems;
    const ImVec2 anchor = haveViewport ? ImVec2(m_ViewportPos.x + m_ViewportSize.x * 0.5f, m_ViewportPos.y + 8.0f * m_UIScale)
                                       : ImVec2(vp->Pos.x + vp->Size.x * 0.5f, vp->Pos.y + ToolbarHeightPx() + m_Toolbar->MainToolbarHeightPx() + 8.0f * m_UIScale);
    ImGui::SetNextWindowPos(anchor, ImGuiCond_Always, ImVec2(0.5f, 0.0f));
    ImGui::SetNextWindowViewport(vp->ID);
    ImGui::SetNextWindowBgAlpha(0.92f);
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                                   ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing |
                                   ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoDocking;
    if (ImGui::Begin("##PrefabModeBar", nullptr, flags)) {
        // Dock rebuilds or tab changes can otherwise leave this undocked window
        // behind the panel. Keep it above the editor surface, below unrelated dialogs.
        ImGuiWindow* self = ImGui::GetCurrentWindow();
        ImGuiWindow* surface = haveViewport ? sceneWindow : ImGui::FindWindowByName("##DockHost");
        if (surface && ImGui::FindWindowDisplayIndex(self) < ImGui::FindWindowDisplayIndex(surface->RootWindow))
            ImGui::BringWindowToDisplayFront(self);
        const std::string name = std::filesystem::u8path(m_PrefabModePath).stem().u8string();
        if (ActionButton(ICON_FA_ARROW_LEFT " Scene", "Back to the scene (saves the prefab)")) {
            ExitPrefabMode(world, assets);
            ImGui::End();
            return;
        }
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(EditorTheme::KindPrefab, ICON_FA_BOX_ARCHIVE "  %s%s", name.c_str(), m_Dirty ? "*" : "");
        if (ImGui::IsItemHovered()) EditorUI::SetTooltip("%s", ProjectPaths::Relativize(m_PrefabModePath).c_str());
        ImGui::SameLine();
        if (ActionButton(ICON_FA_FLOPPY_DISK " Save", "Save the prefab (Ctrl+S)")) SavePrefabMode(world);
    }
    ImGui::End();
}
