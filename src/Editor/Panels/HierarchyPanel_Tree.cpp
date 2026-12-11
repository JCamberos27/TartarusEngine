// Hierarchy panel: the entity tree, selection, rename, grouping/parenting, and the
// Add-entity menu body. Split out of EditorLayer.cpp for build time (#179).

#include "EditorLayer.h"
#include "Panels/HierarchyPanel.h"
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
#include "Panels/HierarchyHelpers.h"

using namespace HierarchyHelpers;


// The Hierarchy lists entities by OrderComponent (a stable per-entity sequence assigned at
// creation and preserved through save/load), so a snapshot round-trip - undo/redo, Play->Stop -
// no longer reshuffles the list. An entity without an OrderComponent sorts last (kOrderMissing, the
// same key World::SortChildrenByOrder uses, so Children order == Hierarchy order); ties break on the handle. Frame to frame the (order, entity) pairs are almost
// always identical, so the sort and the ordinal index only run when they change.
const std::vector<entt::entity>& HierarchyPanel::HierarchyCreationOrder(const World& world) const {
    HierarchyOrderCache& c = m_HierOrder;
    c.Scratch.clear();
    for (const entt::entity e : world.Registry.view<const NameComponent>()) {
        const auto* o = world.Registry.try_get<OrderComponent>(e);
        c.Scratch.emplace_back(o ? o->Value : kOrderMissing, e);
    }
    if (c.Scratch == c.Keyed) return c.Sorted;
    c.Keyed.swap(c.Scratch);
    c.Scratch = c.Keyed;
    ++c.Generation;
    std::sort(c.Scratch.begin(), c.Scratch.end());
    c.Sorted.clear();
    c.Sorted.reserve(c.Scratch.size());
    for (const auto& k : c.Scratch) c.Sorted.push_back(k.second);
    std::fill(c.Ordinal.begin(), c.Ordinal.end(), 0);
    for (size_t i = 0; i < c.Sorted.size(); ++i) {
        const size_t idx = (size_t)entt::to_entity(c.Sorted[i]);
        if (idx >= c.Ordinal.size()) c.Ordinal.resize(idx + 1, 0);
        c.Ordinal[idx] = (int)i + 1;
    }
    return c.Sorted;
}

std::uint64_t HierarchyPanel::HierarchyOrderGeneration(const World& world) const {
    const int frame = ImGui::GetCurrentContext() ? ImGui::GetFrameCount() : -2;
    if (frame == -2 || frame != m_HierOrder.CheckedFrame) {
        m_HierOrder.CheckedFrame = frame;
        HierarchyCreationOrder(world);
    }
    return m_HierOrder.Generation;
}

// "Object 7" for an entity the user never named (#21 P10): its 1-based position in creation
// order. The pairs are re-checked once per frame (every call outside an ImGui frame, as in the
// unit tests), and the lookup is an index, not a per-frame hash map of every entity.
int HierarchyPanel::HierarchyCreationOrdinal(const World& world, entt::entity e) const {
    const int frame = ImGui::GetCurrentContext() ? ImGui::GetFrameCount() : -2;
    if (frame == -2 || frame != m_HierOrder.CheckedFrame) {
        m_HierOrder.CheckedFrame = frame;
        HierarchyCreationOrder(world);
    }
    const size_t idx = (size_t)entt::to_entity(e);
    if (idx >= m_HierOrder.Ordinal.size()) return 0;
    const int ord = m_HierOrder.Ordinal[idx];
    // The index is per entity slot: a recycled slot (another version of the handle) is not a match.
    return ord > 0 && m_HierOrder.Sorted[(size_t)ord - 1] == e ? ord : 0;
}



void HierarchyPanel::HandleHierarchyKeyboardNav(World& world) {
    if (!ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows)) return;
    ImGuiIO& io = ImGui::GetIO();
    if (io.WantTextInput) return; // renaming, or the search box has the keyboard

    const auto& vis = m_Ed.m_HierarchyVisibleOrder;
    if (vis.empty()) return;

    // A node's open/closed flag lives in this window's storage under the "##node" id computed
    // from the row's ancestor-to-self PushID chain (DrawHierarchyTreeBody pushes PushID(root) …
    // PushID(entity), one per ancestor, before drawing each row). Rebuild the whole chain here or
    // the id won't match for any row below the top level (which is why Left/Right did nothing on
    // nested rows).
    auto nodeId = [&](entt::entity e) { return HierarchyNodeStateId(world, e, m_HierChainScratch); };
    auto nodeOpen    = [&](entt::entity e) { return ImGui::GetStateStorage()->GetInt(nodeId(e), 0) != 0; };
    auto setNodeOpen = [&](entt::entity e, bool open) {
        ImGui::GetStateStorage()->SetInt(nodeId(e), open ? 1 : 0);
        ++m_HierOpenGen;
    };

    int idx = -1;
    for (int i = 0; i < (int)vis.size(); ++i) if (vis[i] == m_Ed.m_Selected) { idx = i; break; }

    const bool shift = io.KeyShift;
    auto pick = [&](int i) {
        i = i < 0 ? 0 : i >= (int)vis.size() ? (int)vis.size() - 1 : i;
        entt::entity e = vis[i];
        if (shift && m_Ed.m_SelectionAnchor != entt::null) SelectHierarchyRange(world, e, io.KeyCtrl);
        else m_Ed.SelectItem(e, false);
        m_Ed.m_HierarchyScrollToEntity = e;
    };

    if (ImGui::IsKeyPressed(ImGuiKey_DownArrow, true)) {
        pick(idx < 0 ? 0 : idx + 1);
    } else if (ImGui::IsKeyPressed(ImGuiKey_UpArrow, true)) {
        pick(idx < 0 ? (int)vis.size() - 1 : idx - 1);
    } else if (ImGui::IsKeyPressed(ImGuiKey_Home, true)) {
        pick(0);
    } else if (ImGui::IsKeyPressed(ImGuiKey_End, true)) {
        pick((int)vis.size() - 1);
    } else if (idx >= 0 && ImGui::IsKeyPressed(ImGuiKey_RightArrow, true)) {
        const auto* h = world.Registry.try_get<HierarchyComponent>(vis[idx]);
        const bool hasKids = h && !h->Children.empty();
        if (hasKids && !nodeOpen(vis[idx])) setNodeOpen(vis[idx], true);
        else if (hasKids) pick(idx + 1); // already open: step into the first child
    } else if (idx >= 0 && ImGui::IsKeyPressed(ImGuiKey_LeftArrow, true)) {
        const auto* h = world.Registry.try_get<HierarchyComponent>(vis[idx]);
        const bool hasKids = h && !h->Children.empty();
        if (hasKids && nodeOpen(vis[idx])) {
            setNodeOpen(vis[idx], false);
        } else if (h && h->Parent != entt::null) {
            m_Ed.SelectItem(h->Parent, false);
            m_Ed.m_HierarchyScrollToEntity = h->Parent;
        }
    }

    // Type-to-select: printable keystrokes (no Ctrl/Alt) build a prefix that resets after a short
    // idle, then jump to the next visible row whose name starts with it, wrapping past the end.
    if (!io.KeyCtrl && !io.KeyAlt && io.InputQueueCharacters.Size > 0) {
        const double now = ImGui::GetTime();
        const size_t before = m_HierarchyTypeAhead.size();
        for (ImWchar c : io.InputQueueCharacters) {
            if (c < 32 || c > 126) continue;
            if (now - m_HierarchyTypeAheadAt > 0.9) m_HierarchyTypeAhead.clear();
            m_HierarchyTypeAheadAt = now;
            m_HierarchyTypeAhead += (char)std::tolower((unsigned char)c);
        }
        if (m_HierarchyTypeAhead.size() != before && !m_HierarchyTypeAhead.empty()) {
            // Case-insensitive prefix test in place: a lowercase copy of every row's name per key
            // was ~7 ms a keystroke on Forest (P-36b).
            const std::string& prefix = m_HierarchyTypeAhead; // already lowercase
            auto startsWithPrefix = [&prefix](const std::string& name) {
                if (name.size() < prefix.size()) return false;
                for (size_t i = 0; i < prefix.size(); ++i)
                    if ((char)std::tolower((unsigned char)name[i]) != prefix[i]) return false;
                return true;
            };
            const int n = (int)vis.size();
            for (int step = 1; step <= n; ++step) {
                entt::entity e = vis[(std::max(idx, 0) + step) % n];
                const auto* nm = world.Registry.try_get<NameComponent>(e);
                if (nm && startsWithPrefix(nm->Name)) {
                    m_Ed.SelectItem(e, false);
                    m_Ed.m_HierarchyScrollToEntity = e;
                    break;
                }
            }
        }
    }
}

void HierarchyPanel::SelectHierarchyRange(World& world, entt::entity target, bool additive) {
    // No usable anchor (first click was Shift, or the anchor row was deleted / scrolled out of
    // the visible set): fall back to a plain pick so Shift+Click is never a dead input.
    const auto& order = m_Ed.m_HierarchyVisibleOrder;
    auto indexOf = [&](entt::entity e) -> int {
        for (int i = 0; i < (int)order.size(); ++i) if (order[i] == e) return i;
        return -1;
    };
    int ai = (m_Ed.m_SelectionAnchor != entt::null && world.Registry.valid(m_Ed.m_SelectionAnchor))
                 ? indexOf(m_Ed.m_SelectionAnchor) : -1;
    int ti = indexOf(target);
    if (ai < 0 || ti < 0) {
        m_Ed.SelectItem(target, additive);
        return;
    }
    int lo = ai < ti ? ai : ti;
    int hi = ai < ti ? ti : ai;

    std::vector<entt::entity> keep;
    if (additive) { // Ctrl+Shift: preserve whatever was already selected, then union the range in
        keep = m_Ed.m_ExtraSelection;
        if (m_Ed.m_Selected != entt::null) keep.push_back(m_Ed.m_Selected);
    }

    m_Ed.m_ExtraSelection.clear();
    m_Ed.m_Selected = target;              // the row just clicked is the active object
    m_Ed.m_RenamingEntity = entt::null;
    auto addUnique = [&](entt::entity e) {
        if (e == m_Ed.m_Selected) return;
        if (std::find(m_Ed.m_ExtraSelection.begin(), m_Ed.m_ExtraSelection.end(), e) == m_Ed.m_ExtraSelection.end())
            m_Ed.m_ExtraSelection.push_back(e);
    };
    for (int i = lo; i <= hi; ++i) addUnique(order[i]);
    for (entt::entity e : keep) if (world.Registry.valid(e)) addUnique(e);
    // m_SelectionAnchor intentionally left untouched — Unity keeps it fixed so the next
    // Shift+Click can grow or shrink the same range.
}

// The Add-menu body, shared verbatim by the File-menu-bar "Add" menu and the Shift+A quick-add
// popup (ImGui::MenuItem works inside BeginMenu and BeginPopup alike).
void HierarchyPanel::DrawAddEntityItems(World& world, AssetLibrary& assets, Camera& editorCamera) {
    auto spawnPrimitive = [&](const char* kind, const char* displayName) {
        std::vector<int> selectionBefore = m_Ed.CaptureSelectedOrders(world); // Phase 7b: a command step, below
        auto model = assets.CreatePrimitive(kind);
        glm::vec3 position = SafeSpawnInFrontOf(editorCamera);
        entt::entity e = world.CreateModelEntity(model, position, glm::vec3(0.0f), glm::vec3(1.0f), UniqueNameFor(world, displayName));
        // Unity parity: GameObject > 3D Object primitives come with a matching collider. Without
        // one a freshly created floor Plane let the Play-mode player fall straight through it.
        ColliderComponent col;
        const glm::vec3 half = model ? (model->BoundsMax() - model->BoundsMin()) * 0.5f : glm::vec3(0.5f);
        const std::string k = kind;
        if (k == "cube") {
            col.Kind = ColliderComponent::Shape::Box; // zero extents = fit the render bounds
        } else if (k == "sphere") {
            col.Kind = ColliderComponent::Shape::Sphere;
            col.HalfExtents = glm::vec3(std::max({half.x, half.y, half.z}), 0.0f, 0.0f);
        } else if (k == "capsule") {
            col.Kind = ColliderComponent::Shape::Capsule;
            const float r = std::max(half.x, half.z);
            col.HalfExtents = glm::vec3(r, std::max(half.y - r, 0.0f), 0.0f);
        } else if (k == "plane" || k == "donut") {
            col.Kind = ColliderComponent::Shape::Mesh;       // Unity: MeshCollider
        } else {
            col.Kind = ColliderComponent::Shape::ConvexHull; // cylinder / cone / pyramid
        }
        if (model) col.Center = (model->BoundsMax() + model->BoundsMin()) * 0.5f;
        if (col.Kind == ColliderComponent::Shape::Box || col.Kind == ColliderComponent::Shape::ConvexHull ||
            col.Kind == ColliderComponent::Shape::Mesh)
            col.Center = glm::vec3(0.0f); // auto-fit / mesh shapes place themselves
        world.Registry.emplace<ColliderComponent>(e, col);
        m_Ed.RecordCreated(world, {e}, std::string("Create ") + displayName, std::move(selectionBefore));
        m_Ed.SelectItem(e, false);
        Log::Info(std::string("Added ") + displayName + ".");
    };
    if (ImGui::MenuItem(ICON_FA_CUBE "  Cube")) spawnPrimitive("cube", "Cube");
    if (ImGui::MenuItem(ICON_FA_CIRCLE "  Sphere")) spawnPrimitive("sphere", "Sphere");
    if (ImGui::MenuItem(ICON_FA_DATABASE "  Cylinder")) spawnPrimitive("cylinder", "Cylinder");
    if (ImGui::MenuItem(ICON_FA_CAPSULES "  Capsule")) spawnPrimitive("capsule", "Capsule");
    if (ImGui::MenuItem(ICON_FA_FILTER "  Cone")) spawnPrimitive("cone", "Cone");
    if (ImGui::MenuItem(ICON_FA_MOUNTAIN "  Pyramid")) spawnPrimitive("pyramid", "Pyramid");
    if (ImGui::MenuItem(ICON_FA_LIFE_RING "  Donut")) spawnPrimitive("donut", "Donut");
    if (ImGui::MenuItem(ICON_FA_SQUARE "  Plane")) spawnPrimitive("plane", "Plane");

    EditorUIPrimitives::SectionHeader("Objects");
    if (ImGui::MenuItem(ICON_FA_DIAGRAM_PROJECT "  Empty")) {
        CreateEmptyAt(world, &editorCamera, "Empty", false);
    }
    if (ImGui::MenuItem(ICON_FA_LIGHTBULB "  Point Light")) {
        CreateEmptyAt(world, &editorCamera, "Point Light", true);
    }
    if (ImGui::MenuItem(ICON_FA_BULLSEYE "  Spot Light")) {
        entt::entity e = CreateEmptyAt(world, &editorCamera, "Spot Light", true);
        world.Registry.get<LightComponent>(e).Kind = LightComponent::Type::Spot;
    }
    if (ImGui::MenuItem(ICON_FA_SUN "  Directional Light")) {
        MakeDirectionalLight(world, CreateEmptyAt(world, &editorCamera, "Directional Light", true));
    }
    if (ImGui::MenuItem(ICON_FA_PERSON "  Player")) {
        // The player: a First Person Controller (capsule, walk, mouse look). Play spawns the walker here.
        entt::entity e = CreateEmptyAt(world, &editorCamera, "Player Spawn", false);
        world.Registry.emplace_or_replace<FirstPersonControllerComponent>(e);
        m_Ed.SelectItem(e, false);
        Log::Info("Added a Player Spawn with a First Person Controller. Play walks from here.");
    }
}

// Expand / collapse every root's whole subtree at once (audit #71) — the host half of the
// module's Expand-all / Collapse-all buttons.
void HierarchyPanel::HierarchyExpandAll(World& world, bool open) {
    for (auto e : world.Registry.view<const NameComponent>()) {
        const auto* h = world.Registry.try_get<HierarchyComponent>(e);
        if (!h || h->Parent == entt::null) SetHierarchyExpandedRecursive(world, e, open);
    }
}

// The Scene Hierarchy's entity tree — everything below the search row. The module
// (EditorModuleHierarchy.cpp, #229) owns Begin("Scene Hierarchy") + the search box + the two
// Expand/Collapse-all buttons and calls this inside that window scope; the tree, drag-reparent,
// context menus, selection, undo and Ctrl+A stay here (EnTT + Components.h never cross the DLL
// boundary).
void HierarchyPanel::DrawHierarchyTreeBody(World& world, AssetLibrary& assets) {
    // Filled by FlattenHierarchyRows below, then published to m_HierarchyVisibleOrder just before
    // this function returns. See the header for why the two buffers are separate.
    m_Ed.m_HierarchyVisibleBuild.clear();

    // #236 B — clear the spring-load dwell target whenever there's no row drag in flight, so a
    // stale entity can't auto-expand a folder on the next unrelated drag.
    if (const ImGuiPayload* d = ImGui::GetDragDropPayload(); !d || !d->IsDataType("HIERARCHY_ENTITY"))
        m_HierarchySpringRow = entt::null;

    // Rows start collapsed, so a selection made elsewhere (a Scene-view pick, the Inspector) can sit
    // under a closed parent: open its ancestors, once per new selection, and scroll to it.
    if (m_Ed.m_Selected != m_HierarchyRevealed) {
        m_HierarchyRevealed = m_Ed.m_Selected;
        std::vector<entt::entity> chain; // the selection's ancestors, nearest first
        for (entt::entity w = m_Ed.m_Selected; world.Registry.valid(w);) {
            const auto* h = world.Registry.try_get<HierarchyComponent>(w);
            w = h ? h->Parent : entt::null;
            if (w != entt::null) chain.push_back(w);
        }
        bool opened = false;
        for (size_t depth = 0; depth < chain.size(); ++depth) { // root first
            for (size_t i = chain.size(); i-- > chain.size() - 1 - depth;) ImGui::PushID((int)entt::to_integral(chain[i]));
            ImGuiStorage* st = ImGui::GetStateStorage();
            const ImGuiID id = ImGui::GetID("##node");
            if (st->GetInt(id, 0) == 0) { st->SetInt(id, 1); opened = true; ++m_HierOpenGen; }
            for (size_t i = 0; i <= depth; ++i) ImGui::PopID();
        }
        if (opened) m_Ed.m_HierarchyScrollToEntity = m_Ed.m_Selected;
    }

    // Phase 5 item 6 — a type-filter chip narrows the list exactly like a text filter does: rows
    // that match show flat, ignoring parent/child structure, same as a name/tag search.
    const bool filtering = !m_Ed.m_HierarchyFilter.empty() || EditorSettings::Get().HierarchyTypeFilterMask != 0;

    // Defect #51 — whether the scene has any entities at all, independent of the current filter,
    // so the empty-state message below can tell "nothing in the scene" apart from "nothing
    // matches the search".
    const auto nameView = world.Registry.view<const NameComponent>();
    const bool sceneHasEntities = nameView.begin() != nameView.end();

    // One flat list — every entity in creation order, no "Level Geometry" / "Objects" split.
    // A box, a model, a light and an empty are all just entities; the old grouping only ever
    // added a header to scroll past. LevelGeometryTag survives as an invisible serialization /
    // built-in-collider detail, nothing the Hierarchy shows.
    //
    // Tighter per-level indent than the editor-wide default — this panel is narrow, so a few
    // levels of nesting otherwise push names off the right edge fast (#153).
    ImGui::PushStyleVar(ImGuiStyleVar_IndentSpacing, 13.0f * m_Ed.m_UIScale);
    // Phase 5 item 6 — calibrated to a 24px row pitch at 1x UI scale: FrameHeight (font size 16 +
    // FramePadding.y*2 = 3*2 = 6, giving 22) plus a 2px gap between rows = 24. Only the vertical
    // FramePadding is touched — horizontal stays the theme default so button/text padding elsewhere
    // in the row is unaffected.
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,
                        ImVec2(ImGui::GetStyle().FramePadding.x, 3.0f * m_Ed.m_UIScale));
    // #234 layer 3: a fixed, tight row gap so every row is the same height regardless of content
    // (the SaaS-list look).
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,
                        ImVec2(ImGui::GetStyle().ItemSpacing.x, 2.0f * m_Ed.m_UIScale));

    // Defect #45 — flatten the expanded/filtered tree into one ordered list first, then let
    // ImGuiListClipper decide which rows are actually worth drawing this frame. Before this, every
    // entity's row was walked and measured every frame regardless of scroll position: invisible at
    // 61 objects, ~4,000 text measurements/frame at 1,000+.
    // Reused member buffer: clear() keeps its capacity.
    // Kept between frames: rebuilt only when an input changed - the creation order (entities added
    // / removed / reordered), the parent links (World::HierarchyVersion), a row opened or closed
    // (every write of a "##node" flag bumps m_HierOpenGen), the row being renamed, another world /
    // window, or the filter / sort settings. A filter or a Name / Type sort also reads names, tags
    // and components, which have no change counter: those views add a fingerprint of what they
    // read (one hashing pass, far cheaper than the filter match + sorts + flatten it skips).
    std::vector<HierarchyFlatRow>& flatRows = m_HierFlatRows;
    const std::vector<entt::entity>& creationOrder = HierarchyCreationOrder(world);
    const EditorSettings& viewSettings = EditorSettings::Get();
    HierarchyFlatKey flatKey;
    flatKey.Owner = &world;
    flatKey.Window = ImGui::GetCurrentWindow()->ID;
    flatKey.Order = m_HierOrder.Generation;
    flatKey.Hierarchy = world.HierarchyVersion();
    flatKey.Open = m_HierOpenGen;
    flatKey.Sort = viewSettings.HierarchySortMode;
    flatKey.TypeMask = viewSettings.HierarchyTypeFilterMask;
    flatKey.Desc = flatKey.Sort != 0 && viewSettings.HierarchySortDesc;
    if (filtering || flatKey.Sort != 0) flatKey.Content = HierarchyContentFingerprint(world, creationOrder);
    flatKey.Renaming = m_Ed.m_RenamingEntity;
    flatKey.Valid = true;
    if (!(flatKey == m_HierFlatKey) || m_HierFlatKey.Filter != m_Ed.m_HierarchyFilter) {
    flatRows.clear();
    // The top-level rows: picked out of the cached creation order first, then display-sorted, so
    // the Name/Type sort only orders the rows that are shown (it used to sort every entity in the
    // scene, children included, every frame). A stable sort of the subset = the same order.
    std::vector<entt::entity>& rootEntities = m_HierRootScratch;
    rootEntities.clear();
    for (entt::entity entity : creationOrder) {
        // A parented entity draws nested under its parent, not as a sibling — except while
        // filtering, where the parent may be filtered out, so matches are shown flat instead.
        if (!filtering) {
            const auto* hier = world.Registry.try_get<HierarchyComponent>(entity);
            if (hier && hier->Parent != entt::null) continue;
        }
        if (!MatchesHierarchyFilter(world, entity)) continue;
        rootEntities.push_back(entity);
    }
    ApplyHierarchyDisplaySort(world, rootEntities); // Phase 5 item 6 — display-only, doesn't touch OrderComponent
    for (entt::entity entity : rootEntities) FlattenHierarchyRows(world, entity, /*depth=*/0, flatRows);
    m_HierFlatKey = std::move(flatKey);
    m_HierFlatKey.Filter = m_Ed.m_HierarchyFilter;
    }

    // The full list, independent of clipping — Ctrl+A, Shift+Click and keyboard nav all key off
    // this, not off which rows happen to be on-screen this frame.
    m_Ed.m_HierarchyVisibleBuild.reserve(flatRows.size());
    for (const HierarchyFlatRow& row : flatRows) m_Ed.m_HierarchyVisibleBuild.push_back(row.Entity);

    const float rowPitch = ImGui::GetFrameHeight() + ImGui::GetStyle().ItemSpacing.y;
    ImGuiListClipper clipper;
    clipper.Begin((int)flatRows.size(), rowPitch);
    // A keyboard-nav / rename-reveal target may be scrolled off-screen; force its row into this
    // frame's processed range so the SetScrollHereY() call inside DrawHierarchyRowBody still
    // fires — Step() otherwise skips indices outside both the visible window and any included
    // range. Must be called after Begin() (which allocates the clipper's TempData that this
    // writes into — calling it first dereferenced null and crashed the editor on Hierarchy
    // keyboard nav) and before the first Step().
    if (m_Ed.m_HierarchyScrollToEntity != entt::null) {
        for (int i = 0; i < (int)flatRows.size(); ++i) {
            if (flatRows[i].Entity == m_Ed.m_HierarchyScrollToEntity) { clipper.IncludeItemByIndex(i); break; }
        }
    }
    while (clipper.Step()) {
        for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
            const HierarchyFlatRow& row = flatRows[i];
            if (!world.Registry.valid(row.Entity)) continue;

            // Push this row's full ancestor-to-self ID chain so every ID (rename buffer, drag
            // payload, popups, the "##node" open/closed flag) lands exactly where the old
            // recursive walk would have left it at the equivalent nesting depth. The chain lives
            // in a reused member buffer (it was a fresh vector per visible row per frame).
            std::vector<entt::entity>& chain = m_HierChainScratch;
            chain.clear();
            for (entt::entity w = row.Entity; w != entt::null; ) {
                chain.push_back(w);
                const auto* h = world.Registry.try_get<HierarchyComponent>(w);
                w = h ? h->Parent : entt::null;
            }
            for (auto it = chain.rbegin(); it != chain.rend(); ++it)
                ImGui::PushID((int)entt::to_integral(*it));
            const size_t pushed = chain.size(); // the row body may reuse m_HierChainScratch

            const ImVec2 rp = ImGui::GetCursorScreenPos();
            const ImVec2 wp = ImGui::GetWindowPos();
            const float rowH = ImGui::GetFrameHeight();
            const float indentW = ImGui::GetStyle().IndentSpacing;
            ImDrawList* rowDl = ImGui::GetWindowDrawList();

            // The row's background, full width: hover, then selection over it (a wash plus an accent
            // bar at the left edge). The row body keeps ImGui's own header highlight transparent.
            {
                const ImVec2 bgMin(wp.x, rp.y);
                const ImVec2 bgMax(rp.x + ImGui::GetContentRegionAvail().x, rp.y + rowH);
                const bool hov = ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(bgMin, bgMax);
                if (m_Ed.IsSelected(row.Entity)) {
                    rowDl->AddRectFilled(bgMin, bgMax, EditorTheme::U32(EditorTheme::WithAlpha(EditorTheme::Accent, 0.14f)));
                    rowDl->AddRectFilled(bgMin, ImVec2(bgMin.x + EditorTheme::Px(2.0f), bgMax.y), EditorTheme::U32(EditorTheme::Accent));
                } else if (hov) {
                    rowDl->AddRectFilled(bgMin, bgMax, EditorTheme::U32(EditorTheme::WithAlpha(EditorTheme::Hover, 0.9f)));
                }
            }

            if (row.Depth > 0) ImGui::Indent(row.Depth * indentW);
            DrawHierarchyRowBody(world, assets, row.Entity, /*isFirstRow=*/i == 0);
            if (row.Depth > 0) ImGui::Unindent(row.Depth * indentW);

            for (size_t p = 0; p < pushed; ++p) ImGui::PopID();
        }
    }
    ImGui::PopStyleVar(); // ItemSpacing
    ImGui::PopStyleVar(); // FramePadding
    ImGui::PopStyleVar(); // IndentSpacing

    // Defect #51 — a genuinely empty scene rendered nothing at all: no icon, no message, no
    // action. Give it something to say, distinct from "the search matched nothing" (also blank
    // before this fix, per the audit's §3.3F finding).
    if (m_Ed.m_HierarchyVisibleBuild.empty()) {
        ImGui::Spacing();
        if (!sceneHasEntities) {
            ImGui::TextDisabled("Scene is empty");
            ImGui::Spacing();
            ImGui::TextUnformatted("Nothing has been added to this scene yet.");
            ImGui::Spacing();
            ImGui::TextDisabled("Tip: press " ICON_FA_KEYBOARD " Shift+A in the viewport to add an object.");
        } else {
            ImGui::TextDisabled("No matches");
            ImGui::Spacing();
            ImGui::TextUnformatted("No entity in this scene matches the current search.");
        }
    }

    // The row drag's reorder / reparent marker, recorded by the hovered row: drawn here, after the rows.
    {
        const HierarchyDropMarker& mk = m_HierarchyDropMarker;
        if (mk.Frame == ImGui::GetFrameCount()) {
            const float toScreen = ImGui::GetWindowPos().y - ImGui::GetScrollY();
            const float y0 = mk.Y0 + toScreen, y1 = mk.Y1 + toScreen;
            ImDrawList* dl = ImGui::GetWindowDrawList();
            const ImU32 accent = EditorTheme::U32(EditorTheme::Accent);
            const ImU32 fill   = EditorTheme::U32(EditorTheme::WithAlpha(EditorTheme::Accent, 0.16f));
            dl->AddRectFilled(ImVec2(mk.X0, y0), ImVec2(mk.X1, y1), fill);
            if (mk.Parent) dl->AddRect(ImVec2(mk.X0, y0), ImVec2(mk.X1, y1), accent, 3.0f, 0, 2.0f);
            else           dl->AddLine(ImVec2(mk.X0, y0 + mk.Edge), ImVec2(mk.X1, y0 + mk.Edge), accent, 2.0f);
        }
    }

    // Auto-scroll while a row is being dragged near the panel's top/bottom edge — otherwise you
    // can only drop among the rows that happen to be on screen when the drag starts.
    if (const ImGuiPayload* drag = ImGui::GetDragDropPayload();
        drag && drag->IsDataType("HIERARCHY_ENTITY") && ImGui::GetScrollMaxY() > 0.0f) {
        const float my     = ImGui::GetIO().MousePos.y;
        const float top    = ImGui::GetWindowPos().y;
        const float bottom = top + ImGui::GetWindowSize().y;
        const float margin = 26.0f * m_Ed.m_UIScale;
        float over = 0.0f;
        if (my < top + margin)         over = my - (top + margin);      // negative -> scroll up
        else if (my > bottom - margin) over = my - (bottom - margin);   // positive -> scroll down
        if (over != 0.0f) {
            const float speed = 14.0f * m_Ed.m_UIScale; // px per frame at the edge, ramps with overshoot
            ImGui::SetScrollY(ImGui::GetScrollY() + (over > 0.0f ? 1.0f : -1.0f) *
                              std::min(std::abs(over) / margin, 2.0f) * speed);
        }
    }

    // Dropping onto empty space below the tree un-parents (Unity's "drag to the root") — and
    // right-clicking there opens the create/paste menu.
    // Dummy needs a real size (negative width isn't valid here), so this claims whatever space
    // is left below the tree as one big drop/right-click zone.
    ImVec2 remaining = ImGui::GetContentRegionAvail();
    ImGui::Dummy(ImVec2(remaining.x > 0.0f ? remaining.x : 1.0f, remaining.y > 0.0f ? remaining.y : 1.0f));
    if (ImGui::BeginDragDropTarget()) {
        if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("HIERARCHY_ENTITY")) {
            entt::entity dragged = *(const entt::entity*)payload->Data;
            if (world.Registry.valid(dragged)) {
                // Dragging a row that's part of the current multi-selection un-parents the whole
                // selection, not just the one row the mouse happened to grab (#220).
                std::vector<entt::entity> toUnparent = m_Ed.IsSelected(dragged) ? TopmostOnly(world, m_Ed.GetSelectedItems())
                                                                            : std::vector<entt::entity>{dragged};
                m_Ed.BeginValueEdit(world, "Reparent", toUnparent, {UndoCmd::FieldId::Parent()}); // Phase 7b
                for (entt::entity e : toUnparent) {
                    if (world.Registry.valid(e)) world.SetParent(e, entt::null);
                }
                m_Ed.EndValueEdit(world);
            }
        }
        // Model / prefab from the Asset Browser dropped below the tree -> instantiate at the root.
        const ImGuiPayload* mdl = ImGui::AcceptDragDropPayload("ASSET_MODEL_PATH");
        const ImGuiPayload* pfb = mdl ? nullptr : ImGui::AcceptDragDropPayload("ASSET_PREFAB_PATH");
        if (mdl || pfb) {
            InstantiateAssetDropInHierarchy(world, assets,
                mdl ? (const char*)mdl->Data : nullptr,
                pfb ? (const char*)pfb->Data : nullptr, entt::null);
        }
        ImGui::EndDragDropTarget();
    }
    if (ImGui::BeginPopupContextItem("##HierarchyEmptyContext")) {
        DrawHierarchyContextMenu(world, assets, entt::null);
        ImGui::EndPopup();
    }

    // Publish the row order this pass built, for next frame's click handlers (and the Ctrl+A
    // check just below, which runs after every row is in).
    m_Ed.m_HierarchyVisibleOrder = m_Ed.m_HierarchyVisibleBuild;

    // Ctrl+A — select every visible row, matching Unity's Hierarchy shortcut. Gated on the
    // panel (or one of its children) being focused, and skipped while a text field here has
    // the keyboard (so Ctrl+A still means "select all text" in the search box).
    if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) &&
        !ImGui::GetIO().WantTextInput &&
        ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_A)) {
        m_Ed.SelectAllVisibleInHierarchy();
    }
    // Arrow / Home / End / type-to-select nav over the same visible-row list.
    HandleHierarchyKeyboardNav(world);
    // ImGui::End() for the "Scene Hierarchy" window is the module's — it owns Begin() now.
}

bool HierarchyPanel::SceneSearchActive() const {
    return !m_Ed.m_HierarchyFilter.empty() || EditorSettings::Get().HierarchyTypeFilterMask != 0;
}

bool HierarchyPanel::MatchesHierarchyFilter(const World& world, entt::entity entity) const {
    // Phase 5 item 6 — the type-filter chips apply first and independently of the text filter
    // below; a row must satisfy both to show.
    const int typeMask = EditorSettings::Get().HierarchyTypeFilterMask;
    if (typeMask != 0 && (HierarchyKindMask(world.Registry, entity) & typeMask) == 0)
        return false;

    if (m_Ed.m_HierarchyFilter.empty()) return true;

    if (m_Ed.m_HierarchyFilter.rfind("t:", 0) == 0) {
        const std::string_view wanted = std::string_view(m_Ed.m_HierarchyFilter).substr(2);
        if (wanted.empty()) return true;
        const auto* tag = world.Registry.try_get<TagComponent>(entity);
        return MatchesFilter(wanted, tag ? std::string_view(tag->Tag) : std::string_view("Untagged"));
    }

    const auto* name = world.Registry.try_get<NameComponent>(entity);
    return MatchesFilter(m_Ed.m_HierarchyFilter, name ? std::string_view(name->Name) : std::string_view());
}

std::uint64_t HierarchyPanel::HierarchyContentFingerprint(const World& world,
                                                      const std::vector<entt::entity>& order) const {
    // Only what the current view reads: names for a text filter or the Name sort, tags for a "t:"
    // filter, the kind bits for the type chips or the Type sort. An unnamed row's Name key
    // ("Object N") comes from its creation ordinal, already covered by the creation-order key.
    const EditorSettings& es = EditorSettings::Get();
    const bool tagFilter = m_Ed.m_HierarchyFilter.rfind("t:", 0) == 0;
    const bool readNames = (!m_Ed.m_HierarchyFilter.empty() && !tagFilter) || es.HierarchySortMode == 1;
    const bool readTags = tagFilter;
    const bool readKinds = es.HierarchyTypeFilterMask != 0 || es.HierarchySortMode == 2;
    const std::hash<std::string_view> hashText;
    std::uint64_t h = 1469598103934665603ull;
    const auto mix = [&h](std::uint64_t v) { h = (h ^ v) * 1099511628211ull; h ^= h >> 29; };
    for (entt::entity e : order) {
        mix(entt::to_integral(e));
        if (readNames) {
            const auto* nm = world.Registry.try_get<NameComponent>(e);
            mix(nm ? hashText(nm->Name) : 0x9e3779b97f4a7c15ull);
        }
        if (readTags) {
            const auto* tag = world.Registry.try_get<TagComponent>(e);
            mix(tag ? hashText(tag->Tag) : 0x9e3779b97f4a7c15ull);
        }
        if (readKinds) mix((std::uint64_t)HierarchyKindMask(world.Registry, e));
    }
    return h;
}

void HierarchyPanel::FlattenHierarchyRows(World& world, entt::entity entity, int depth,
                                        std::vector<HierarchyFlatRow>& out) {
    if (!world.Registry.valid(entity)) return;
    out.push_back({entity, depth});

    // Mirrors the pre-Defect-#45 recursive walk's one deliberate quirk: don't descend into a
    // row's children while it's being renamed, keeping the inline edit field stable for the one
    // frame it's open.
    if (entity == m_Ed.m_RenamingEntity) return;

    const auto* hier = world.Registry.try_get<HierarchyComponent>(entity);
    bool hasChildren = hier && !hier->Children.empty() &&
        m_Ed.m_HierarchyFilter.empty() && EditorSettings::Get().HierarchyTypeFilterMask == 0;
    if (!hasChildren) return;

    // Same PushID(entity)/"##node" lookup DrawHierarchyRowBody uses when it actually draws this
    // row — both sides must agree on the open/closed flag's ID.
    ImGui::PushID((int)entt::to_integral(entity));
    bool open = ImGui::GetStateStorage()->GetInt(ImGui::GetID("##node"), 0) != 0;
    if (open) {
        // Sorted by OrderComponent (not raw HierarchyComponent::Children insertion order) so
        // sibling reordering shows.
        std::vector<entt::entity> children = HierarchySiblingsInOrder(world, entity);
        // Phase 5 item 6 — display-only re-sort; HierarchySiblingsInOrder's own OrderComponent
        // order is left untouched, since ReorderHierarchySiblings and drag-drop key off it.
        ApplyHierarchyDisplaySort(world, children);
        for (entt::entity child : children)
            if (world.Registry.valid(child)) FlattenHierarchyRows(world, child, depth + 1, out);
    }
    ImGui::PopID();
}
