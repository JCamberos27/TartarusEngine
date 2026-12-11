// Hierarchy panel: the entity tree, selection, rename, grouping/parenting, and the
// Add-entity menu body. Split out of EditorLayer.cpp for build time (#179).

#include "EditorLayer.h"
#include "EditorTestProbe.h" // --editor-tests widget names
#include "EditorLayerInternal.h"
#include "EditorTheme.h"
#include "EditorModuleAPI.h" // kHierarchyFilter* bitmask constants, shared with EditorModuleHierarchy.cpp
#include "ComponentRegistry.h"
#include "AssetDatabase.h"
#include "FileDialog.h"
#include "AssetLibrary.h"
#include "World.h"
#include "Camera.h"
#include "Model.h"
#include "Texture.h"
#include "Material.h"
#include "MaterialAsset.h"
#include "SceneSerializer.h"
#include "AABB.h"
#include "Log.h"
#include "EditorSettings.h"
#include "EditorUIHelpers.h"
#include "AssetImporterInspector.h"
#include "Profiler.h"
#include "Core/Paths.h"
#include "GLStateCache.h"
#include "Framebuffer.h"
#include "gl.h"

#include <cstdio>

#include <imgui.h>
#include <imgui_internal.h> // ImMax/ImFloor, ImGuiWindow, and the item-flag helpers the panels use
#include <backends/imgui_impl_glfw.h>
#include <backends/imgui_impl_opengl3.h>
#include <IconsFontAwesome6.h>

#include <GLFW/glfw3.h>
#include <glm/gtc/type_ptr.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtx/quaternion.hpp>
#include <glm/gtx/euler_angles.hpp> // extractEulerAngleYXZ - must match ComposeTransform's order (#108)

#include <filesystem>
#include <memory>
#include <algorithm>
#include <unordered_map>
#include <set>
#include <sstream>
#include <fstream>
#include <cmath>
#include <cctype>
#include <cstring>
#include <functional>
#include <cfloat>
#include "RenderSettingsEpoch.h"

using namespace EditorInternal;


void EditorLayer::CopySelection(World& world) {
    auto selection = GetSelectedItems();
    if (selection.empty()) return;
    m_Clipboard = SceneSerializer::SaveEntitiesToString(world, selection);
    Log::Info("Copied " + std::to_string(selection.size()) +
        (selection.size() == 1 ? " object." : " objects."));
}

void EditorLayer::PasteClipboard(World& world, AssetLibrary& assets) {
    if (m_Clipboard.empty()) return;
    PushUndo(world, "Paste");
    std::vector<entt::entity> pasted;
    if (!SceneSerializer::AppendEntitiesFromString(world, assets, m_Clipboard, pasted) || pasted.empty()) {
        Log::Warn("Paste failed: clipboard content could not be rebuilt.");
        return;
    }
    // Offset so a paste is visibly distinct from the original instead of landing exactly on top
    // of it — matching what Duplicate already does.
    for (entt::entity e : pasted) {
        if (auto* transform = world.Registry.try_get<TransformComponent>(e)) {
            const auto* hier = world.Registry.try_get<HierarchyComponent>(e);
            bool isRoot = !hier || hier->Parent == entt::null;
            if (isRoot) transform->Position += glm::vec3(1.0f, 0.0f, 1.0f);
        }
    }
    ClearSelection();
    for (entt::entity e : pasted) AddToSelectionIfAbsent(e);
    if (m_Selected == entt::null && !pasted.empty()) SelectItem(pasted.front(), false);
}

void EditorLayer::ClearSelection() {
    m_Selected = entt::null;
    m_ExtraSelection.clear();
    m_SelectionAnchor = entt::null;
    m_RenamingEntity = entt::null;
    m_LightHandleArmedFor = entt::null;
}

bool EditorLayer::SelectEntityByOrder(World& world, int orderValue) {
    for (auto [entity, order] : world.Registry.view<const OrderComponent>().each()) {
        if (order.Value != orderValue) continue;
        SelectItem(entity, false);
        return true;
    }
    return false;
}

void EditorLayer::SelectItem(entt::entity entity, bool addToSelection) {
    // Any selection that isn't a viewport icon-click disarms the light grab handles;
    // HandleViewportPicking re-arms them right after it calls this for a light it picked.
    m_LightHandleArmedFor = entt::null;
    bool isPrimary = m_Selected == entity;

    if (!addToSelection) {
        m_ExtraSelection.clear();
        m_Selected = entity;
        m_SelectionAnchor = entity; // plain click (re)anchors range selection here
        if (m_FrameOnSelect && entity != entt::null) m_PendingFrameSelect = true;
        return;
    }

    // Any Ctrl+Click also moves the range anchor to the clicked row, matching Unity.
    m_SelectionAnchor = entity;

    if (isPrimary) {
        // Demote: promote the most recently added extra to primary, or clear if none left.
        if (!m_ExtraSelection.empty()) {
            m_Selected = m_ExtraSelection.back();
            m_ExtraSelection.pop_back();
        } else {
            m_Selected = entt::null;
        }
        return;
    }

    for (auto it = m_ExtraSelection.begin(); it != m_ExtraSelection.end(); ++it) {
        if (*it == entity) {
            m_ExtraSelection.erase(it); // already co-selected — toggle it back off
            return;
        }
    }

    if (!HasAnySelection()) {
        m_Selected = entity;
    } else {
        m_ExtraSelection.push_back(entity);
    }
}

void EditorLayer::AddToSelectionIfAbsent(entt::entity entity) {
    if (IsSelected(entity)) return; // leave already-selected items alone — don't toggle them off
    if (!HasAnySelection()) {
        m_Selected = entity;
    } else {
        m_ExtraSelection.push_back(entity);
    }
}

// Replaces the selection with `entities` (distinct): the first is the primary. One pass - adding them
// one by one through AddToSelectionIfAbsent searched the growing selection for each (O(n^2)).
void EditorLayer::SetSelectionToDistinct(const std::vector<entt::entity>& entities) {
    m_RenamingEntity = entt::null;
    m_Selected = entities.empty() ? entt::null : entities.front();
    m_ExtraSelection.assign(entities.empty() ? entities.end() : entities.begin() + 1, entities.end());
}

void EditorLayer::SelectAllVisibleInHierarchy() {
    if (m_HierarchyVisibleOrder.empty()) return;
    SetSelectionToDistinct(m_HierarchyVisibleOrder);
    m_SelectionAnchor = m_HierarchyVisibleOrder.front();
    // Deliberately no m_PendingFrameSelect here — snapping the camera to fit the entire scene
    // every time the user hits Ctrl+A would be more disruptive than helpful.
}

void EditorLayer::SelectAllEntities(World& world) {
    const auto named = world.Registry.view<const NameComponent>();
    SetSelectionToDistinct(std::vector<entt::entity>(named.begin(), named.end()));
    if (m_Selected != entt::null) m_SelectionAnchor = m_Selected;
}

// --- Selection history (#236 R2; by identity since vInspector) ------------------------------
namespace {
std::vector<entt::entity> SnapshotSelection(entt::entity primary, const std::vector<entt::entity>& extra) {
    std::vector<entt::entity> s;
    if (primary != entt::null) s.push_back(primary);
    s.insert(s.end(), extra.begin(), extra.end());
    return s;
}

// True when any of the orders still names an entity in `world`.
bool AnyOrderResolves(const std::vector<int>& orders, const World& world) {
    for (auto [e, o] : world.Registry.view<const OrderComponent>().each())
        if (std::find(orders.begin(), orders.end(), o.Value) != orders.end()) return true;
    return false;
}
} // namespace

// The open scene's key for selection history: its GUID once it has one, else its normalised path.
// Worked out once per frame and per scene path (the history asks several times a frame).
const std::string& EditorLayer::CurrentSceneKey() const {
    static std::string s_Key, s_Path;
    static int s_Frame = -1;
    const int frame = ImGui::GetCurrentContext() ? ImGui::GetFrameCount() : -1;
    if (frame != s_Frame || frame < 0 || s_Path != m_CurrentScenePath) {
        s_Frame = frame;
        s_Path = m_CurrentScenePath;
        if (m_CurrentScenePath.empty()) s_Key.clear();
        else {
            const AssetGuid g = AssetDatabase::GuidForPath(m_CurrentScenePath);
            s_Key = g.IsValid() ? g.ToString() : std::filesystem::path(m_CurrentScenePath).lexically_normal().generic_string();
        }
    }
    return s_Key;
}

void EditorLayer::RecordSelectionHistory(const World& world) {
    auto cur = SnapshotSelection(m_Selected, m_ExtraSelection);
    // Only a lone file selection (nothing in the scene, not a folder) is what the Inspector shows,
    // so that's the only asset state the history follows.
    static const std::string kNoAsset;
    const std::string& assetNow = (cur.empty() && !m_SelectedAssetIsFolder) ? m_SelectedAssetKey : kNoAsset;
    const bool entitiesChanged = cur != m_SelSnapshotLast;
    // A scene switch with nothing selected still counts: the new scene's empty selection is an
    // entry Back can return to (the old scene's entries are unreachable from here).
    const bool sceneChanged = m_CurrentScenePath != m_SelScenePathLast;
    const bool selectionChanged = entitiesChanged || assetNow != m_SelAssetLast;
    if (!selectionChanged && !sceneChanged) { m_EditPushedThisFrame = false; return; }
    m_SelSnapshotLast = cur;
    m_SelAssetLast = assetNow;
    m_SelScenePathLast = m_CurrentScenePath;

    SelectionHistoryEntry entry;
    entry.Orders = CaptureSelectedOrders(world, cur);
    if (entry.Orders.empty() && !assetNow.empty()) entry.Asset = assetNow;
    else entry.Scene = CurrentSceneKey();
    SelectionHistoryEntry prev = std::move(m_SelEntryLast);
    if (prev.Scene.empty() && prev.Orders.empty() && prev.Asset.empty()) prev.Scene = entry.Scene.empty() ? CurrentSceneKey() : entry.Scene; // never polled yet: the empty start state
    m_SelEntryLast = entry;

    // Our own back/forward (or Undo/Redo/JumpTo*) change — advance the "last seen" marker, don't
    // append to either history.
    if (m_SelHistoryNavigating) { m_SelHistoryNavigating = false; m_EditPushedThisFrame = false; return; }

    // Same objects under new handles: Stop, Undo and Redo rebuild every entity and restore the
    // selection by order. That isn't a pick - no undo step, no history entry.
    if (prev == entry) { m_EditPushedThisFrame = false; return; }

    // Phase 6 item 6 / Q6 — a genuine user selection change becomes its own m_UndoStack entry,
    // UNLESS an edit already pushed one this frame (Duplicate/Paste/Add Cube/... all change
    // selection as a side effect of their own PushUndo/CommitStagedUndo; that's not a second,
    // separate user action worth its own row). PushUndo's dedup only rejects a push whose scene
    // hash AND selection both match the current top — a selection-only change always differs in
    // SelectedOrders, so it's never silently dropped there.
    //
    // The entry must hold the PRE-change selection (`prev`), not the current one — same "snapshot
    // taken before the thing this entry undoes" contract every other UndoEntry follows. Passed as
    // an override since CaptureSelectedOrders(world) alone would only ever see the live (already
    // new) selection by the time this runs. Taken from the identity entry recorded last frame
    // (the raw handles may already be stale), and only for the scene that is open now. An
    // asset-only change records history but is not a scene edit, so it pushes no undo entry.
    if (entitiesChanged && !m_EditPushedThisFrame) {
        const std::vector<int> prevOrders = prev.Scene == entry.Scene ? prev.Orders : std::vector<int>();
        PushUndo(world, SelectionUndoLabel(world), /*selectionOnly=*/true, &prevOrders);
    }
    m_EditPushedThisFrame = false;

    if (m_SelHistory.empty()) {           // seed with the pre-change state so Back can reach it
        m_SelHistory.push_back(std::move(prev));
        m_SelHistoryPos = 0;
    } else if (m_SelHistoryPos + 1 < m_SelHistory.size()) {
        m_SelHistory.resize(m_SelHistoryPos + 1); // drop the forward branch
    }
    if (m_SelHistory.back() != entry) m_SelHistory.push_back(std::move(entry));

    constexpr size_t kCap = 64;
    if (m_SelHistory.size() > kCap)
        m_SelHistory.erase(m_SelHistory.begin(), m_SelHistory.begin() + (m_SelHistory.size() - kCap));
    m_SelHistoryPos = m_SelHistory.size() - 1;
}

void EditorLayer::ApplySelectionEntry(World& world, const SelectionHistoryEntry& entry) {
    if (!entry.Orders.empty()) {
        RestoreSelectionByOrder(world, entry.Orders); // sets m_SelHistoryNavigating
        return;
    }
    ClearSelection();
    if (!entry.Asset.empty()) {
        ClearAssetSelection();
        m_SelectedAssetKey = entry.Asset;
        m_SelectedAssetIsFolder = false;
    } else if (!m_SelectedAssetIsFolder) {
        ClearAssetSelection(); // an empty selection: nothing in the Inspector
    }
    m_SelHistoryNavigating = true; // next RecordSelectionHistory() poll swallows this change
}

int EditorLayer::StepSelectionHistory(int dir, const World* world) const {
    if (dir == 0 || m_SelHistory.empty()) return -1;
    const int n = (int)m_SelHistory.size();
    const int pos = (int)m_SelHistoryPos;
    const SelectionHistoryEntry* from = (pos >= 0 && pos < n) ? &m_SelHistory[(size_t)pos] : nullptr;
    const std::string& scene = CurrentSceneKey();
    for (int i = pos + (dir > 0 ? 1 : -1); i >= 0 && i < n; i += (dir > 0 ? 1 : -1)) {
        const SelectionHistoryEntry& e = m_SelHistory[(size_t)i];
        if (from && e == *from) continue;
        if (e.Orders.empty() && !e.Asset.empty()) return i;      // an asset: reachable from any scene
        if (e.Scene != scene) continue;                          // another scene's selection
        if (e.Orders.empty() || !world || AnyOrderResolves(e.Orders, *world)) return i;
    }
    return -1;
}

bool EditorLayer::CanSelectionHistoryBack() const { return StepSelectionHistory(-1, nullptr) >= 0; }

bool EditorLayer::CanSelectionHistoryForward() const { return StepSelectionHistory(+1, nullptr) >= 0; }

void EditorLayer::SelectionHistoryBack(World& world) {
    const int i = StepSelectionHistory(-1, &world);
    if (i < 0) return;
    m_SelHistoryPos = (size_t)i;
    ApplySelectionEntry(world, m_SelHistory[m_SelHistoryPos]);
}

void EditorLayer::SelectionHistoryForward(World& world) {
    const int i = StepSelectionHistory(+1, &world);
    if (i < 0) return;
    m_SelHistoryPos = (size_t)i;
    ApplySelectionEntry(world, m_SelHistory[m_SelHistoryPos]);
}

void EditorLayer::InvertSelection(World& world) {
    std::unordered_set<entt::entity> was(m_ExtraSelection.begin(), m_ExtraSelection.end());
    if (m_Selected != entt::null) was.insert(m_Selected);
    std::vector<entt::entity> nowSelected;
    for (entt::entity e : world.Registry.view<const NameComponent>())
        if (!was.count(e)) nowSelected.push_back(e);
    SetSelectionToDistinct(nowSelected);
    if (m_Selected != entt::null) m_SelectionAnchor = m_Selected;
}


void EditorLayer::DeleteSelection(World& world) {
    // Nothing selected: no empty undo entry, no "Deleted 0 objects" log.
    if (!HasAnySelection()) return;
    // Phase 7b: a command step holding the deleted subtrees (only they are saved); the snapshot step when they
    // can't be one (a prefab instance's member, a step already open).
    std::shared_ptr<UndoCmd::EntitiesCommand> removal;
    std::vector<int> selectionBefore;
    if (CommandsRecordable()) {
        if (m_OpenValueEdit) CommitValueEdit(world);
        PROFILE_SCOPE("Undo Command Capture");
        removal = UndoCmd::EntitiesCommand::Capture(world, GetSelectedItems(), /*presentAfter=*/false);
        selectionBefore = CaptureSelectedOrders(world);
    }
    if (!removal) PushUndo(world, "Delete");

    // entt::entity handles don't shift when another entity is destroyed (unlike the vector
    // indices this replaced), so unlike before there's no careful ordering needed here at all —
    // and no more separate "boxes soft-delete, models hard-erase" split, either.
    // Destroys children recursively too, so parenting one entity under another means deleting
    // the parent doesn't leave the child pointing at a dead entt::entity.
    int count = (m_Selected != entt::null ? 1 : 0) + (int)m_ExtraSelection.size();
    if (m_Selected != entt::null) world.DestroyEntityAndChildren(m_Selected);
    for (entt::entity e : m_ExtraSelection) {
        if (world.Registry.valid(e)) world.DestroyEntityAndChildren(e);
    }

    if (removal) RecordCommand(std::move(removal), "Delete", std::move(selectionBefore));
    ClearSelection();
    Log::Info("Deleted " + std::to_string(count) + (count == 1 ? " object." : " objects."));
}
void EditorLayer::DuplicateSelection(World& world, AssetLibrary& assets, bool inPlace) {
    if (!HasAnySelection()) return;
    PushUndo(world, "Duplicate");

    std::vector<entt::entity> source;
    if (m_Selected != entt::null) source.push_back(m_Selected);
    for (entt::entity e : m_ExtraSelection) source.push_back(e);

    // Routed through the same save-fragment/append-fragment path Copy/Paste already use (see
    // PasteClipboard above) instead of hand-copying components branch by branch. That old code
    // silently dropped whatever component wasn't in its particular branch's copy list (Collider,
    // Camera, Tag, Static/Inactive...), never copied HierarchyComponent at all (so a
    // duplicated parent lost its children and a duplicated child came out unparented with its
    // local-space Position reinterpreted as world-space), and offset every copy including
    // children by (1,0,1) instead of only roots. The serializer path already solves all of that
    // correctly for Paste, so Duplicate just reuses it.
    std::string fragment = SceneSerializer::SaveEntitiesToString(world, source);
    std::vector<entt::entity> created;
    std::unordered_map<int, entt::entity> sourceOrder;
    if (fragment.empty() || !SceneSerializer::AppendEntitiesFromString(world, assets, fragment, created, &sourceOrder) || created.empty()) {
        Log::Warn("Duplicate failed: selection could not be copied.");
        return;
    }

    // Build the scene's name set once (not once per duplicated entity) and only offset/rename
    // roots — a duplicated child keeps its original local position and name relative to its
    // (also-duplicated) parent, matching how Paste already treats fragment roots vs. children.
    std::set<std::string> existingNames;
    for (auto e : world.Registry.view<NameComponent>()) existingNames.insert(world.Registry.get<NameComponent>(e).Name);

    for (entt::entity e : created) {
        const auto* hier = world.Registry.try_get<HierarchyComponent>(e);
        bool isRoot = !hier || hier->Parent == entt::null;
        if (!isRoot) continue;
        if (auto* transform = world.Registry.try_get<TransformComponent>(e); transform && !inPlace) {
            transform->Position += glm::vec3(1.0f, 0.0f, 1.0f);
        }
        if (auto* name = world.Registry.try_get<NameComponent>(e)) {
            existingNames.erase(name->Name);
            name->Name = NextDuplicateName(existingNames, name->Name.empty() ? "Object" : name->Name);
        }
    }
    // #119 — the fragment made every copied root a scene root; put copies of a child back under
    // the same parent, as the original's next sibling.
    PlaceCopiesBesideSources(world, source, sourceOrder, /*besideSource=*/true);

    // Select the new duplicates instead of the originals, so you can immediately drag them
    // into place without having to re-pick them from the Hierarchy.
    ClearSelection();
    for (size_t i = 0; i < created.size(); ++i) {
        if (i == 0) m_Selected = created[i];
        else m_ExtraSelection.push_back(created[i]);
        FlashHierarchyRow(created[i], /*reveal=*/i == 0);
    }
    Log::Info("Duplicated " + std::to_string(created.size()) + (created.size() == 1 ? " object." : " objects."));
}

void EditorLayer::FlashHierarchyRow(entt::entity e, bool reveal) {
    if (e != entt::null && reveal) m_HierarchyScrollToEntity = e;
}

void EditorLayer::PlaceCopiesBesideSources(World& world, const std::vector<entt::entity>& sources,
                                           const std::unordered_map<int, entt::entity>& sourceOrder,
                                           bool besideSource) {
    const std::set<entt::entity> sourceSet(sources.begin(), sources.end());
    auto parentOf = [&](entt::entity e) {
        const auto* h = world.Registry.try_get<HierarchyComponent>(e);
        return h ? h->Parent : entt::null;
    };
    for (entt::entity src : sources) {
        if (!world.Registry.valid(src)) continue;
        // Only fragment roots: a selected entity with a selected ancestor was copied as part of
        // that ancestor's subtree and is already parented correctly.
        bool nested = false;
        for (entt::entity a = parentOf(src); a != entt::null; a = parentOf(a))
            if (sourceSet.count(a)) { nested = true; break; }
        if (nested) continue;

        const auto* order = world.Registry.try_get<OrderComponent>(src);
        if (!order) continue;
        auto it = sourceOrder.find(order->Value);
        if (it == sourceOrder.end() || !world.Registry.valid(it->second)) continue;
        const entt::entity copy = it->second;

        // The fragment stored the root in world space; SetParent keeps that world pose.
        const entt::entity parent = parentOf(src);
        if (parent != entt::null && parentOf(copy) != parent) world.SetParent(copy, parent);
        if (besideSource) ReorderHierarchySiblings(world, {copy}, src, /*after=*/true, /*recordUndo=*/false);
    }
}
