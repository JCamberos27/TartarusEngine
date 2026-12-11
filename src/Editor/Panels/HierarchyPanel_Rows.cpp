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


// Inline rename (F2 / context menu): the edit field that replaces the row, committing on Enter and cancelling on blur / Escape.
void HierarchyPanel::DrawEntityRenameField(World& world, NameComponent& name) {
    ImGui::SetNextItemWidth(-1.0f);
    if (m_EntityRenameJustStarted) {
        ImGui::SetKeyboardFocusHere();
        snprintf(m_EntityRenameBuffer, sizeof(m_EntityRenameBuffer), "%s", name.Name.c_str());
        m_EntityRenameJustStarted = false;
    } else if (m_EntityRenameRefocus) {
        ImGui::SetKeyboardFocusHere();
        m_EntityRenameRefocus = false;
    }
    bool submitted = ImGui::InputText("##Rename", m_EntityRenameBuffer, sizeof(m_EntityRenameBuffer),
            ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
    // Captured now, while the InputText is still the last item — used below to anchor the
    // rejected-flash tooltip near the field itself rather than wherever the mouse happens to
    // be (the user just pressed Enter; the cursor is often nowhere near this row).
    const ImVec2 renameFieldMin = ImGui::GetItemRectMin();
    const ImVec2 renameFieldMax = ImGui::GetItemRectMax();
    bool rejected = false;
    if (submitted) {
        std::string sanitized = SanitizeEntityName(m_EntityRenameBuffer);
        if (sanitized.empty()) {
            // Blank (or whitespace-only) name — reject rather than silently leaving the
            // entity with an empty label (#38 B12). Keep the field open with the raw text
            // still in it and flash an inline error instead of committing or closing.
            rejected = true;
            m_EntityRenameRejectedFlash = 1.6f;
            m_EntityRenameRefocus = true; // Enter took focus off the field; give it back

        } else {
            m_Ed.PushUndo(world, "Rename");
            name.Name = sanitized;
            m_Ed.m_RenamingEntity = entt::null;
            m_EntityRenameRejectedFlash = 0.0f;
        }
    }
    // Deactivated without the Enter branch above committing (blur / Escape) - cancel. Not
    // when this Enter press was the one that just got rejected, or the field would close
    // the same frame the error fires, undoing the "keep it open to fix" behaviour above.
    if (!rejected && ImGui::IsItemDeactivated() && m_Ed.m_RenamingEntity != entt::null) {
        m_Ed.m_RenamingEntity = entt::null;
        m_EntityRenameRejectedFlash = 0.0f;
    }
    if (m_EntityRenameRejectedFlash > 0.0f) {
        m_EntityRenameRejectedFlash -= ImGui::GetIO().DeltaTime;
        // Anchored to the rename field (just below it), not the mouse cursor: this fires
        // right after an Enter-key submit, when the mouse is frequently nowhere near the
        // row, unlike a normal hover tooltip. EditorUI::SetTooltip() isn't usable here either
        // way — it's gated on ImGui::IsItemHovered(), which this isn't.
        ImGui::SetNextWindowPos(ImVec2(renameFieldMin.x, renameFieldMax.y + 4.0f));
        ImGui::BeginTooltip();
        ImGui::TextColored(EditorTheme::Danger, "Name can't be blank.");
        ImGui::EndTooltip();
    }
}

// The right-hand column of a row: Scene-view visibility eye, pick-lock padlock and the Active checkbox.
void HierarchyPanel::DrawRowToggles(World& world, entt::entity entity, bool selected, bool inactive, bool selfDeactivated,
                                    bool rowHovered, ImVec2 rowMin, ImVec2 rowMax) {
    // Phase 1 item 6 (hit-target-min 24x24): these must match the same floor ActiveToggle/
    // SceneVisToggle apply to their own invisible hit box (ImGui::GetFrameHeight(), already
    // >=24px at every scale/theme this editor ships), or this outer layout math reserves a
    // narrower slot than the widget actually occupies and the three toggles overlap.
    const float minHit = ImGui::GetFrameHeight();
    const float eyeW = ImMax(ImMax(ImGui::CalcTextSize(ICON_FA_EYE).x, ImGui::CalcTextSize(ICON_FA_EYE_SLASH).x) + 2.0f, minHit);
    const float gap  = 4.0f * m_Ed.m_UIScale;
    const float lockW = ImMax(ImMax(ImGui::CalcTextSize(ICON_FA_LOCK).x, ImGui::CalcTextSize(ICON_FA_LOCK_OPEN).x) + 2.0f, minHit);
    const float hideW = eyeW;

    // #236 B — SceneVis-lite: an eye (viewport visibility) + a padlock (viewport pickability),
    // always drawn just left of the Active checkbox. These never touch the object itself —
    // Game view, physics and saves are unaffected.
    const bool sceneHidden = world.Registry.all_of<HiddenInSceneTag>(entity);
    const bool sceneLocked = world.Registry.all_of<SceneLockedTag>(entity);
    // Like Unity's Scene visibility/pickability: a click applies to the object and everything
    // under it; Alt+click to change only this one.
    auto setOnSubtree = [&](auto* tagPtr, bool on) {
        using Tag = std::remove_pointer_t<decltype(tagPtr)>;
        std::vector<entt::entity> stack{entity};
        while (!stack.empty()) {
            const entt::entity e = stack.back();
            stack.pop_back();
            if (!world.Registry.valid(e)) continue;
            if (on) world.Registry.emplace_or_replace<Tag>(e);
            else    world.Registry.remove<Tag>(e);
            if (ImGui::GetIO().KeyAlt) break;
            if (const auto* h = world.Registry.try_get<HierarchyComponent>(e))
                stack.insert(stack.end(), h->Children.begin(), h->Children.end());
        }
    };

    // Unity-style: the toggles only show while the row is hovered or selected, or when one is
    // away from its default (hidden / locked / inactive). Their columns stay reserved.
    const bool rowActive = selected ||
        (ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) && ImGui::IsMouseHoveringRect(rowMin, rowMax));
    ImGui::SameLine();
    ImGui::SetCursorScreenPos(ImVec2(rowMax.x - eyeW - gap - lockW - hideW - 2.0f * gap, rowMin.y));
    if (SceneVisToggle("##svhide", ICON_FA_EYE_SLASH, ICON_FA_EYE, sceneHidden, rowHovered,
                       sceneHidden ? "Hidden in the Scene view - click to show (Alt+click: this object only)"
                                   : "Hide in the Scene view with its children (still in the game, still collides,\n"
                                     "still saved). Alt+click: this object only.",
                       rowActive || sceneHidden)) {
        // Played from the click, not from the tag (tags also change on load and undo).
        m_Ed.PushUndo(world, "Toggle Scene Visibility");
        setOnSubtree((HiddenInSceneTag*)nullptr, !sceneHidden);
    }
    ImGui::SameLine(0.0f, gap);
    if (SceneVisToggle("##svlock", ICON_FA_LOCK, ICON_FA_LOCK_OPEN, sceneLocked, rowHovered,
                       sceneLocked ? "Locked out of Scene-view clicks - click to unlock (Alt+click: this object only)"
                                   : "Lock with its children: can't be clicked in the Scene view (Hierarchy select\n"
                                     "still works). Alt+click: this object only.",
                       rowActive || sceneLocked)) {
        m_Ed.PushUndo(world, "Toggle Scene Lock");
        setOnSubtree((SceneLockedTag*)nullptr, !sceneLocked);
    }

    ImGui::SetCursorScreenPos(ImVec2(rowMax.x - eyeW - 4.0f * m_Ed.m_UIScale, rowMin.y));
    if (ActiveToggle("##rowactive", !selfDeactivated, rowHovered,
                     selfDeactivated ? "Inactive - click to enable"
                     : inactive      ? "Hidden because a parent is inactive - click to disable this one too"
                                     : "Active - click to disable",
                     /*alignTop=*/true, rowActive || selfDeactivated)) {
        m_Ed.PushUndo(world, "Toggle Active");
        if (selfDeactivated) world.Registry.remove<DeactivatedTag>(entity);
        else world.Registry.emplace<DeactivatedTag>(entity);
    }
}

void HierarchyPanel::DrawHierarchyRowBody(World& world, AssetLibrary& assets, entt::entity entity,
                                        bool isFirstRow) {
    if (!world.Registry.valid(entity)) return;

    auto& name = world.Registry.get<NameComponent>(entity);
    bool selected = m_Ed.IsSelected(entity);
    bool inactive = world.Registry.all_of<InactiveTag>(entity);             // in hierarchy (greyed)
    bool selfDeactivated = world.Registry.all_of<DeactivatedTag>(entity);   // its own checkbox (#201)
    // #236 A2 — a prefab-instance root paints its name in prefab blue (amber-red when missing).
    const auto* prefabInst = world.Registry.try_get<PrefabInstanceComponent>(entity);
    // #236 B — SceneVis-lite: a row hidden in the Scene view reads like an inactive one (dimmed).
    bool sceneHiddenRow = world.Registry.all_of<HiddenInSceneTag>(entity);
    const auto* hier = world.Registry.try_get<HierarchyComponent>(entity);
    bool hasChildren = hier && !hier->Children.empty() &&
        m_Ed.m_HierarchyFilter.empty() && EditorSettings::Get().HierarchyTypeFilterMask == 0;

    // Defect #45 — the caller (DrawHierarchyTreeBody) already pushed this row's full
    // ancestor-to-self ID chain (ending with this entity's own PushID) before calling here, so
    // every ID below lands exactly where the old recursive DrawHierarchyNode would have left it.

    // The active-state eye toggle used to lead every row, so it indented with tree depth. It now
    // sits in a fixed right-hand column (drawn after the row below), Unity-style — one straight
    // file of eyes regardless of nesting.

    // Inline rename (F2 / context menu) replaces the row with an edit field in place.
    if (m_Ed.m_RenamingEntity == entity) {
        DrawEntityRenameField(world, name);
        return; // children stay collapsed for the one frame a rename is open — deliberate, keeps the field stable
    }

    // Kind badge: ONE primary glyph (mesh > light > camera > empty priority) drawn in a fixed-
    // width leading slot so a name's left edge is identical on every row no matter how many kinds
    // it has (#153). A mesh that also carries a light still reads as both — the second kind shows
    // as a small badge inside that same slot (#27 P16) — without shifting the name; a rare third
    // kind is dropped (the Inspector lists every component anyway).
    const bool hasMesh   = world.Registry.all_of<RenderableComponent>(entity);
    const bool hasLight  = world.Registry.all_of<LightComponent>(entity);
    // Solid, literal glyphs beat the old abstract ones: a filled cube for a mesh (not a wireframe
    // polygon), a stacked layer-group for an empty that parents other rows (it's acting as a
    // folder), a plain bounding-box locator for a childless empty (not the org-chart node).
    const char* primaryGlyph =
        hasMesh     ? ICON_FA_CUBE          :
        hasLight    ? ICON_FA_LIGHTBULB     :
        hasChildren ? ICON_FA_LAYER_GROUP   : ICON_FA_VECTOR_SQUARE;
    const char* secondaryGlyph =
        (hasMesh && hasLight) ? ICON_FA_LIGHTBULB : nullptr;
    // Muted per-kind tint so kinds separate at a glance without the panel turning to confetti —
    // amber light (the #234 accent role); mesh/empty stay near the text colour
    // since they're the bulk of every scene. Overridden to the disabled grey on inactive rows.
    const ImU32 kindCol = EditorTheme::U32(
        hasLight  ? EditorTheme::KindLight :
        hasMesh   ? EditorTheme::KindMesh : EditorTheme::Secondary);

    // Never-named entities get a positional fallback instead of a wall of identical
    // "(unnamed)" rows (#21 P10).
    std::string shownName = name.Name;
    if (shownName.empty())
        shownName = "Object " + std::to_string(HierarchyCreationOrdinal(world, entity));

    // Only feeds the drag preview below — the row paints its own glyph + name after the node.
    std::string label = std::string(primaryGlyph) + "  " + shownName;

    // Every row is a Leaf (NoTreePushOnOpen) so ImGui never draws its chunky filled-triangle
    // arrow or auto-toggles — the disclosure control is a hand-drawn Font Awesome chevron below,
    // and open/closed state is our own int in the window's state storage (the same slot
    // SetHierarchyExpandedRecursive writes, so Expand/Collapse-all and the Alt cascade still work).
    ImGuiTreeNodeFlags nodeFlags = ImGuiTreeNodeFlags_SpanAvailWidth |
        ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen |
        ImGuiTreeNodeFlags_AllowOverlap | // so the right-column eye below can take its own clicks
        (selected ? ImGuiTreeNodeFlags_Selected : 0);

    const ImGuiID nodeStateId = ImGui::GetID("##node");
    bool open = hasChildren && ImGui::GetStateStorage()->GetInt(nodeStateId, 0) != 0;

    // Empty label: the tree node owns the indent / full-row hitbox and every interaction handler
    // below; the chevron + glyph slot + name are painted afterward at a constant X.
    // NoNav (Defect #43): HandleHierarchyKeyboardNav() already owns arrow/Home/End/type-ahead for
    // this list — without this flag, ImGui's own keyboard nav would also try to move focus between
    // rows on the same keypress once NavEnableKeyboard is on.
    ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
    ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_HeaderActive, ImVec4(0, 0, 0, 0));
    ImGui::TreeNodeEx("##node", nodeFlags, "%s", "");
    ImGui::PopStyleColor(3);
    ImGui::PopItemFlag();
    if (EditorTestProbeActive())
        if (const auto* tn = world.Registry.try_get<NameComponent>(entity)) EditorTestTag(("row:" + tn->Name).c_str());
    const ImVec2 rowMin = ImGui::GetItemRectMin();
    const ImVec2 rowMax = ImGui::GetItemRectMax();

    // Keyboard nav asked to reveal this row last frame — bring it into view, once.
    if (entity == m_Ed.m_HierarchyScrollToEntity) {
        // Centre it. A row already on screen stays put.
        const float top = ImGui::GetWindowPos().y, h = ImGui::GetWindowHeight();
        if (rowMin.y < top || rowMax.y > top + h) {
            const float centre = (rowMin.y + rowMax.y) * 0.5f - top + ImGui::GetScrollY();
            ImGui::SetScrollY(std::clamp(centre - h * 0.5f, 0.0f, ImGui::GetScrollMaxY()));
        }
        m_Ed.m_HierarchyScrollToEntity = entt::null;
    }

    // The chevron's hit box: the leading ~1.1em of the row. A click there toggles this row's
    // subtree (Alt = cascade to every descendant); a click anywhere else selects.
    const float arrowSlotW = ImGui::GetFontSize() * 1.1f;
    const bool rowHovered = ImGui::IsItemHovered();
    const bool clickOnArrow = hasChildren && rowHovered &&
        ImGui::GetIO().MousePos.x < rowMin.x + arrowSlotW;
    // The row's right cluster — SceneVis eye + lock + the Active checkbox — is drawn below via
    // SetCursorScreenPos over the full-width node, so its InvisibleButtons and the node both see
    // the same click. Carve the cluster's whole X span out of the row's click / double-click
    // handling so a click anywhere on an icon is that icon's alone and never also selects (#236 B).
    const float rowIconsBandW = ImGui::GetFontSize() * 3.4f + 20.0f * m_Ed.m_UIScale;
    const bool overRowIcons = rowHovered && ImGui::GetIO().MousePos.x > rowMax.x - rowIconsBandW;

    if (ImGui::IsItemClicked() && clickOnArrow) {
        open = !open;
        ImGui::GetStateStorage()->SetInt(nodeStateId, open ? 1 : 0);
        ++m_HierOpenGen;
        if (ImGui::GetIO().KeyAlt) {
            for (entt::entity child : hier->Children) SetHierarchyExpandedRecursive(world, child, open);
        }
    } else if (ImGui::IsItemClicked() && !overRowIcons) {
        const ImGuiIO& io = ImGui::GetIO();
        if (io.KeyShift) {
            // Shift (or Ctrl+Shift) — contiguous range from the anchor to this row.
            SelectHierarchyRange(world, entity, io.KeyCtrl);
        } else {
            m_Ed.SelectItem(entity, io.KeyCtrl); // plain click replaces; Ctrl+Click toggles. Both re-anchor.
        }
        m_HierarchyRowHintDone = true; // learned the row interaction — stop showing the hint
    }
    if (ImGui::IsItemHovered() && !clickOnArrow && !overRowIcons && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        BeginRenameEntity(entity);
    }
    if (!m_HierarchyRowHintDone && ImGui::IsItemHovered() && !ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
        EditorUI::SetTooltip("Click to select (Ctrl+Click to add/remove, Shift+Click for a range, Ctrl+A for all).\nDouble-click or F2 to rename. Drag onto a row to parent it, or between rows to reorder.\nRight-click for more options.");
    }

    if (ImGui::BeginPopupContextItem("##RowContext")) {
        if (!m_Ed.IsSelected(entity)) m_Ed.SelectItem(entity, false);
        DrawHierarchyContextMenu(world, assets, entity);
        ImGui::EndPopup();
    }

    // Drag a row onto another row to re-parent it (Unity's core Hierarchy gesture).
    if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceNoDisableHover)) {
        ImGui::SetDragDropPayload("HIERARCHY_ENTITY", &entity, sizeof(entt::entity));
        // Dragging a row that's part of a multi-selection carries (and will re-parent) the whole
        // selection — the preview says so instead of naming just the one row under the mouse.
        const size_t dragCount = m_Ed.IsSelected(entity) ? m_Ed.GetSelectedItems().size() : 1;
        if (dragCount > 1) ImGui::Text(ICON_FA_LAYER_GROUP "  %d objects", (int)dragCount);
        else ImGui::TextUnformatted(label.c_str());
        ImGui::EndDragDropSource();
    }
    // Row drop zone for reordering / reparenting. Deliberately NOT ImGui's BeginDragDropTarget
    // (that only reacts over the text line, leaving the padding around each name dead). One
    // row-pitch tall, centred on the name, so zones tile with no gaps or overlap:
    //   - middle 60% of the pitch = parent onto this row;
    //   - the 40% below it = a single "insert between this row and the next" strip, owned only
    //     by the upper row (so a boundary has ONE reactive spot, not the old two abutting ones);
    //   - the first visible row additionally gets an "insert above" strip so the very top is
    //     reachable.
    // The hovered strip fills with a solid block so the whole reactive area is visible.
    if (const ImGuiPayload* drag = ImGui::GetDragDropPayload();
        drag && drag->IsDataType("HIERARCHY_ENTITY")) {
        const float midY  = rowMin.y + ImGui::GetFrameHeight() * 0.5f; // the drawn row's midline
        const float pitch = ImGui::GetFrameHeight() + ImGui::GetStyle().ItemSpacing.y;
        const float half  = pitch * 0.5f;
        const float pInset = pitch * 0.30f;          // parent zone = +/- this around the name
        const float zoneTop = isFirstRow ? midY - half : midY - pInset;
        if (ImGui::IsMouseHoveringRect(ImVec2(rowMin.x, zoneTop), ImVec2(rowMax.x, midY + half), /*clip=*/false)) {
            const float my = ImGui::GetIO().MousePos.y;
            const int zone = my > midY + pInset ? 1                    // below the name -> insert after
                           : (isFirstRow && my < midY - pInset) ? -1  // above the first name -> insert before
                           : 0;                                        // on the name -> parent onto

            // #236 B — spring-loaded folders: hover the parent zone of a collapsed row with
            // children for ~0.5s while dragging and it opens itself, so you can drop deep in a
            // tree without a separate expand click.
            if (zone == 0 && hasChildren && !open) {
                const double now = ImGui::GetTime();
                if (m_HierarchySpringRow != entity) { m_HierarchySpringRow = entity; m_HierarchySpringSince = now; }
                else if (now - m_HierarchySpringSince > 0.5) {
                    ImGui::GetStateStorage()->SetInt(nodeStateId, 1);
                    ++m_HierOpenGen;
                    open = true;
                    m_HierarchySpringRow = entt::null;
                }
            } else if (m_HierarchySpringRow == entity) {
                m_HierarchySpringRow = entt::null;
            }

            float y0, y1, edge;
            if (zone == 0)      { y0 = midY - pInset; y1 = midY + pInset; edge = -1.0f; }
            else if (zone > 0)  { y0 = midY + pInset; y1 = midY + half;   edge = y0 + 1.0f; }
            else                { y0 = midY - half;   y1 = midY - pInset; edge = y1 - 1.0f; }
            // Recorded, not drawn: the tree draws the marker after the rows (DrawHierarchyDropMarker)
            // so it can glide between slots.
            const float toContent = ImGui::GetScrollY() - ImGui::GetWindowPos().y;
            HierarchyDropMarker& mk = m_HierarchyDropMarker;
            mk.Frame = ImGui::GetFrameCount();
            mk.X0 = rowMin.x; mk.X1 = rowMax.x;
            mk.Y0 = y0 + toContent; mk.Y1 = y1 + toContent;
            mk.Parent = edge < 0.0f;
            mk.Edge = edge < 0.0f ? 0.0f : edge - y0; // relative to Y0
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);

            if (ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
                entt::entity dragged = *(const entt::entity*)drag->Data;
                if (world.Registry.valid(dragged) && dragged != entity) {
                    // A multi-selected dragged row carries the whole selection (#220).
                    std::vector<entt::entity> moving = m_Ed.IsSelected(dragged) ? TopmostOnly(world, m_Ed.GetSelectedItems())
                                                                           : std::vector<entt::entity>{dragged};
                    if (zone == 0) {
                        m_Ed.BeginValueEdit(world, "Reparent", moving, {UndoCmd::FieldId::Parent()}); // Phase 7b
                        // SetParent refuses cycles and Collider-bearing children on its own; report the
                        // refusal rather than silently doing nothing, so the gesture never looks broken.
                        bool anyFailed = false;
                        for (entt::entity e : moving) {
                            if (!world.Registry.valid(e) || e == entity) continue;
                            if (!world.SetParent(e, entity)) anyFailed = true;
                        }
                        m_Ed.EndValueEdit(world);
                        if (anyFailed) {
                            Log::Warn("Can't parent that: level geometry has a collider that needs world-space "
                                      "coordinates, or the target is already a child of the dragged object.");
                        }
                    } else {
                        ReorderHierarchySiblings(world, moving, entity, zone > 0);
                    }
                }
            }
        }
    }
    if (ImGui::BeginDragDropTarget()) {
        // Drop a model / prefab from the Asset Browser onto a row to instantiate it as a child
        // of that row (#236) — the Hierarchy counterpart of dragging into the viewport.
        const ImGuiPayload* mdl = ImGui::AcceptDragDropPayload("ASSET_MODEL_PATH");
        const ImGuiPayload* pfb = mdl ? nullptr : ImGui::AcceptDragDropPayload("ASSET_PREFAB_PATH");
        if (mdl || pfb) {
            InstantiateAssetDropInHierarchy(world, assets,
                mdl ? (const char*)mdl->Data : nullptr,
                pfb ? (const char*)pfb->Data : nullptr, entity);
        }
        // A material (slot 0), a texture (slot 0's albedo), a sound, a script or a decal (swapping a
        // Decal's asset) onto the row's object -
        // the viewport's drop, minus the slot under the cursor (EditorLayer_AssetDrop.cpp).
        for (const char* type : {"ASSET_MATERIAL_PATH", "ASSET_TEXTURE_PATH", "ASSET_SOUND_PATH", "ASSET_FILE_PATH",
                                 "ASSET_DECAL_PATH"}) {
            if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(type))
                m_Ed.ApplyAssetDrop(world, assets, entity, type, (const char*)payload->Data, 0, glm::vec3(0.0f));
        }
        ImGui::EndDragDropTarget();
    }

    // Paint the kind glyph(s) + name at a fixed X off the row's left edge — see the primaryGlyph
    // comment above. Drawn straight into the window draw list so it never becomes "the last item"
    // and disturb the interaction handlers, selection rect or drag/drop that key off the node.
    {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const float fontSize = ImGui::GetFontSize();
        const float slotW    = fontSize * 1.45f;
        // Pull the kind glyph + name in toward the eye (#152 follow-up). Parent rows keep enough
        // lead for the disclosure chevron; leaf rows (no chevron) only need a hair of separation.
        const float labelX   = rowMin.x + (hasChildren ? fontSize * 1.15f : fontSize * 0.35f);
        ImU32 col = EditorTheme::U32((inactive || sceneHiddenRow) ? EditorTheme::Dim : EditorTheme::Text);
        if (prefabInst && !inactive && !sceneHiddenRow)
            col = EditorTheme::U32(prefabInst->Missing ? EditorTheme::KindPrefabBroken : EditorTheme::KindPrefab);
        // (The selection wash and its accent bar are the row background, painted by the tree body.)
        // Everything is centred on the row's midline: the row is one frame tall from its top.
        const float cy = std::floor(rowMin.y + ImGui::GetFrameHeight() * 0.5f);
        const float textY = cy - std::floor(fontSize * 0.5f);
        // The name never runs under the eye / lock / active column on the right; it is cut with an
        // ellipsis there.
        const float clipRight = rowMax.x - rowIconsBandW - EditorTheme::Px(4.0f);
        dl->PushClipRect(ImVec2(rowMin.x, rowMin.y), ImVec2(clipRight, rowMin.y + ImGui::GetFrameHeight()), true);

        // Disclosure chevron — a light Font Awesome ">" / "v" (0.66em) centred in the leading
        // slot, in the dim text colour, brightening on arrow-hover. Replaces ImGui's chunky
        // filled triangle.
        if (hasChildren) {
            const float chSize = fontSize * 0.66f;
            const char* chev = open ? ICON_FA_CHEVRON_DOWN : ICON_FA_CHEVRON_RIGHT;
            const ImVec2 cm = ImGui::GetFont()->CalcTextSizeA(chSize, FLT_MAX, 0.0f, chev);
            const ImU32 chCol = EditorTheme::U32(clickOnArrow ? EditorTheme::Text : EditorTheme::Dim);
            dl->AddText(ImGui::GetFont(), chSize,
                        ImVec2(std::floor(rowMin.x + (fontSize * 1.1f - cm.x) * 0.5f), std::floor(cy - cm.y * 0.5f)),
                        chCol, chev);
        }
        const float nameX = labelX + slotW;
        {
            {
                dl->AddText(ImVec2(labelX, textY), inactive ? col : kindCol, primaryGlyph);
                if (secondaryGlyph) {
                    const float sub = fontSize * 0.68f;
                    const ImU32 secBase = inactive ? col
                                        : EditorTheme::U32(EditorTheme::KindLight);
                    dl->AddText(ImGui::GetFont(), sub,
                                ImVec2(labelX + slotW - sub, textY + fontSize - sub),
                                (secBase & 0x00FFFFFFu) | 0xB4000000u, secondaryGlyph);
                }
            }
            // A badge after the name: the prefab badge (Phase 5 item 8 - a glyph, not just the name's
            // tint, says "prefab instance"). The name gives up room for it before it is cut.
            const float bs = fontSize * 0.72f, bGap = fontSize * 0.35f;
            const bool prefabBadge = prefabInst && !inactive && !sceneHiddenRow;
            const float badgesW = prefabBadge ? bs + bGap : 0.0f;
            const float nameMaxX = std::max(nameX + fontSize, clipRight - badgesW);
            EditorUIPrimitives::TextEllipsis(dl, ImVec2(nameX, textY), nameMaxX, col, shownName.c_str());
            const float bx = std::min(nameX + ImGui::CalcTextSize(shownName.c_str()).x, nameMaxX) + bGap;
            const float by = std::floor(cy - bs * 0.5f);
            if (prefabBadge) {
                const ImVec2 bp(bx, by);
                dl->AddText(ImGui::GetFont(), bs, bp, col, prefabInst->Missing ? ICON_FA_LINK_SLASH : ICON_FA_BOX_ARCHIVE);
                if (ImGui::IsMouseHoveringRect(bp, ImVec2(bp.x + bs, bp.y + bs)))
                    EditorUI::SetTooltip(prefabInst->Missing ? "Prefab instance - link to its source is broken"
                                                              : "Prefab instance");
            }
        }
        dl->PopClipRect();
    }

    // Active-state eye, pinned to a fixed right-hand column so every row's eye lines up no matter
    // how deep it sits. Drawn after the row so a click on it never also selects the row.
    DrawRowToggles(world, entity, selected, inactive, selfDeactivated, rowHovered, rowMin, rowMax);

    // Defect #45 — children no longer recurse from here: FlattenHierarchyRows already expanded
    // this row's children (if any, and if open) into their own entries in the flat list that
    // DrawHierarchyTreeBody's clipped loop is iterating.
}

void HierarchyPanel::SetHierarchyExpandedRecursive(World& world, entt::entity entity, bool open) {
    if (!world.Registry.valid(entity)) return;
    ImGui::PushID((int)entt::to_integral(entity));
    ImGuiID nodeId = ImGui::GetID("##node");
    ImGui::GetStateStorage()->SetInt(nodeId, open ? 1 : 0);
    ++m_HierOpenGen;
    if (const auto* hier = world.Registry.try_get<HierarchyComponent>(entity)) {
        for (entt::entity child : hier->Children) {
            SetHierarchyExpandedRecursive(world, child, open);
        }
    }
    ImGui::PopID();
}

void HierarchyPanel::DrawHierarchyContextMenu(World& world, AssetLibrary& assets, entt::entity entity) {
    bool hasEntity = entity != entt::null && world.Registry.valid(entity);

    // Phase 5 item 7 (#7) — the flat 19-item menu grouped into labelled sections, so scanning it
    // doesn't mean reading every line; "Frame Selected" (previously missing here even though the
    // Scene viewport already has it) and a clearer name for the object-moving "Move To View" item
    // (see below) land in this pass too.
    EditorUIPrimitives::SectionHeader(ICON_FA_CUBES "  Create");
    if (ImGui::BeginMenu(ICON_FA_PLUS "  Create")) {
        // Same body as the toolbar Create menu and the Shift+A quick-add, so every "add an
        // object" entry point offers the same list. New objects spawn in front of the editor
        // camera (not as a child of the right-clicked row).
        if (m_Ed.m_EditorCameraPtr) DrawAddEntityItems(world, assets, *m_Ed.m_EditorCameraPtr);
        ImGui::EndMenu();
    }
    if (ImGui::MenuItem(ICON_FA_DIAGRAM_PROJECT "  Create Empty Child", "Ctrl+Shift+N", false, hasEntity)) {
        CreateEmptyChild(world, entity);
    }

    EditorUIPrimitives::SectionHeader(ICON_FA_OBJECT_UNGROUP "  Select");
    const bool anyEntities = world.Registry.view<const NameComponent>().begin() != world.Registry.view<const NameComponent>().end();
    if (ImGui::MenuItem(ICON_FA_OBJECT_UNGROUP "  Select All", "Ctrl+A", false, anyEntities)) m_Ed.SelectAllEntities(world);
    if (ImGui::MenuItem(ICON_FA_BAN "  Deselect All", "Ctrl+Shift+A", false, m_Ed.HasAnySelection())) m_Ed.ClearSelection();
    if (ImGui::MenuItem(ICON_FA_RIGHT_LEFT "  Invert Selection", "Ctrl+I", false, anyEntities)) m_Ed.InvertSelection(world);
    // #178 - Unity's Select Children: adds every descendant of the selected objects.
    bool selectionHasChildren = false;
    for (entt::entity e : m_Ed.GetSelectedItems())
        if (const auto* h = world.Registry.try_get<HierarchyComponent>(e); h && !h->Children.empty()) selectionHasChildren = true;
    if (ImGui::MenuItem(ICON_FA_SITEMAP "  Select Children", nullptr, false, selectionHasChildren)) {
        std::vector<entt::entity> stack = m_Ed.GetSelectedItems();
        while (!stack.empty()) {
            const entt::entity e = stack.back();
            stack.pop_back();
            if (!world.Registry.valid(e)) continue;
            m_Ed.AddToSelectionIfAbsent(e);
            if (const auto* h = world.Registry.try_get<HierarchyComponent>(e))
                stack.insert(stack.end(), h->Children.begin(), h->Children.end());
        }
    }
    // #178 - Unity's Select Prefab Root: replaces each selected object with the outermost prefab
    // instance it belongs to (objects not inside any instance are dropped).
    std::vector<entt::entity> prefabRoots;
    for (entt::entity e : m_Ed.GetSelectedItems()) {
        entt::entity root = entt::null;
        for (entt::entity walk = e; walk != entt::null && world.Registry.valid(walk);) {
            if (world.Registry.all_of<PrefabInstanceComponent>(walk)) root = walk;
            const auto* h = world.Registry.try_get<HierarchyComponent>(walk);
            walk = h ? h->Parent : entt::null;
        }
        if (root != entt::null && std::find(prefabRoots.begin(), prefabRoots.end(), root) == prefabRoots.end())
            prefabRoots.push_back(root);
    }
    if (ImGui::MenuItem(ICON_FA_CUBES "  Select Prefab Root", nullptr, false, !prefabRoots.empty())) {
        m_Ed.ClearSelection();
        for (entt::entity root : prefabRoots) m_Ed.AddToSelectionIfAbsent(root);
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        EditorUI::SetTooltip("Select the prefab instance each selected object is part of.");
    if (ImGui::MenuItem(ICON_FA_MAGNIFYING_GLASS_PLUS "  Frame Selected", "F", false, m_Ed.HasAnySelection()) && m_Ed.m_EditorCameraPtr) {
        m_Ed.FocusOnSelection(world, *m_Ed.m_EditorCameraPtr);
    }

    EditorUIPrimitives::SectionHeader(ICON_FA_SITEMAP "  Arrange");
    if (ImGui::MenuItem(ICON_FA_OBJECT_GROUP "  Group into Empty Parent", nullptr, false, m_Ed.HasAnySelection())) {
        CreateEmptyParentForSelection(world);
    }
    if (ImGui::IsItemHovered() && m_Ed.HasAnySelection()) {
        EditorUI::SetTooltip("Create a new Empty at the selection's center and parent every\nselected object under it. Positions are preserved.");
    }

    // Always-reachable un-parent (#220): dropping onto the empty space below the tree does the
    // same thing, but that drop zone can shrink to nothing once the tree fills the panel.
    bool selectionHasParent = false;
    for (entt::entity e : m_Ed.GetSelectedItems()) {
        if (!world.Registry.valid(e)) continue;
        const auto* h = world.Registry.try_get<HierarchyComponent>(e);
        if (h && h->Parent != entt::null) { selectionHasParent = true; break; }
    }
    if (ImGui::MenuItem(ICON_FA_LINK_SLASH "  Unparent", nullptr, false, selectionHasParent)) {
        UnparentSelection(world);
    }
    if (ImGui::IsItemHovered() && selectionHasParent) {
        EditorUI::SetTooltip("Move the selection to the scene root.");
    }

    if (ImGui::MenuItem(ICON_FA_ANGLES_UP "  Set as First Sibling", nullptr, false, hasEntity))
        SetHierarchySiblingExtreme(world, entity, /*first=*/true);
    if (ImGui::MenuItem(ICON_FA_ANGLES_DOWN "  Set as Last Sibling", nullptr, false, hasEntity))
        SetHierarchySiblingExtreme(world, entity, /*first=*/false);

    EditorUIPrimitives::SectionHeader(ICON_FA_ARROWS_UP_DOWN_LEFT_RIGHT "  Transform");
    if (ImGui::MenuItem(ICON_FA_EYE "  Toggle Active State", "Alt+Shift+A", false, m_Ed.HasAnySelection()))
        ToggleSelectionActive(world);
    // Renamed from "Move To View" (Phase 5 item 7) — that name read like a camera action (framing
    // the view on the selection, what "Frame Selected" above actually does) when it's the
    // opposite: it MOVES the selected object's transform to sit in front of the camera. "Move to
    // Camera" says what it actually does to the object.
    if (ImGui::MenuItem(ICON_FA_LOCATION_CROSSHAIRS "  Move to Camera", nullptr, false, m_Ed.HasAnySelection()))
        MoveSelectionToView(world);
    if (ImGui::IsItemHovered() && m_Ed.HasAnySelection())
        EditorUI::SetTooltip("Move the selection to just in front of the editor camera.");
    const bool isLight = hasEntity && world.Registry.all_of<LightComponent>(entity);
    if (isLight) {
        if (ImGui::MenuItem(ICON_FA_DOWN_LONG "  Drop Light to Surface")) {
            if (!m_Ed.DropLightToSurface(world, entity))
                Log::Info("Drop to surface: nothing directly below this light.");
        }
    }

    EditorUIPrimitives::SectionHeader(ICON_FA_COPY "  Edit");
    if (ImGui::MenuItem(ICON_FA_COPY "  Copy", "Ctrl+C", false, hasEntity)) m_Ed.CopySelection(world);
    if (ImGui::MenuItem(ICON_FA_SCISSORS "  Cut", "Ctrl+X", false, hasEntity)) {
        m_Ed.CopySelection(world);
        m_Ed.DeleteSelection(world);
    }
    if (ImGui::MenuItem(ICON_FA_PASTE "  Paste", "Ctrl+V", false, !m_Ed.m_Clipboard.empty())) {
        m_Ed.PasteClipboard(world, assets);
    }
    if (ImGui::MenuItem(ICON_FA_CLONE "  Duplicate", "Ctrl+D", false, hasEntity)) {
        m_Ed.DuplicateSelection(world, assets);
    }
    if (ImGui::MenuItem(ICON_FA_PEN "  Rename", "F2", false, hasEntity)) BeginRenameEntity(entity);

    EditorUIPrimitives::SectionHeader(ICON_FA_BOX_ARCHIVE "  Prefab");
    if (ImGui::MenuItem(ICON_FA_BOX_ARCHIVE "  Save as Prefab...", nullptr, false, hasEntity)) {
        std::string path = FileDialog::SaveFile("Prefab Files\0*.prefab\0All Files\0*.*\0", "prefab", m_Ed.m_Window);
        if (!path.empty() && SceneSerializer::SavePrefab(world, entity, path)) {
            assets.RegisterPrefab(path);
        }
    }
    // #236 A2 — prefab-instance actions, only on an instance root.
    if (hasEntity && world.Registry.all_of<PrefabInstanceComponent>(entity)) {
        // A copy: the click below removes the component this frame, before the tooltip reads it.
        const std::string source = world.Registry.get<PrefabInstanceComponent>(entity).SourcePath;
        if (ImGui::MenuItem(ICON_FA_LINK_SLASH "  Unpack Prefab Instance")) {
            m_Ed.PushUndo(world, "Unpack Prefab");
            world.Registry.remove<PrefabInstanceComponent>(entity);
        }
        if (ImGui::IsItemHovered())
            EditorUI::SetTooltip("Break the link to %s.\nThe objects stay; they just stop tracking the prefab.",
                                 source.c_str());
    }

    ImGui::Separator();
    // Danger-tinted, matching DangerIconButton's palette (EditorUIPrimitives::DangerColor) —
    // Delete is the one destructive, unrecoverable-without-undo action in this menu.
    ImGui::PushStyleColor(ImGuiCol_Text, EditorUIPrimitives::DangerColor());
    if (ImGui::MenuItem(ICON_FA_TRASH "  Delete", "Del", false, hasEntity)) m_Ed.DeleteSelection(world);
    ImGui::PopStyleColor();
}

void HierarchyPanel::BeginRenameEntity(entt::entity entity) {
    if (entity == entt::null) return;
    m_Ed.m_RenamingEntity = entity;
    m_EntityRenameJustStarted = true;
}

void HierarchyPanel::CreateEmptyParentForSelection(World& world) {
    std::vector<entt::entity> sel = m_Ed.GetSelectedItems();
    sel.erase(std::remove_if(sel.begin(), sel.end(),
        [&](entt::entity e) { return !world.Registry.valid(e); }), sel.end());
    sel = TopmostOnly(world, std::move(sel));
    if (sel.empty()) return;

    glm::vec3 center(0.0f);
    if (!m_Ed.GetSelectionCenter(world, center)) center = glm::vec3(0.0f);

    m_Ed.PushUndo(world, "Create Empty Parent");
    entt::entity parent = world.CreateEmptyEntity(center, glm::vec3(0.0f), glm::vec3(1.0f), UniqueNameFor(world, "Group"));

    // If every selected entity already shares one parent, slot the new group in under it so the
    // grouping doesn't yank the objects to the scene root.
    entt::entity commonParent = entt::null;
    bool sameParent = true;
    for (size_t i = 0; i < sel.size(); ++i) {
        const auto* h = world.Registry.try_get<HierarchyComponent>(sel[i]);
        entt::entity p = h ? h->Parent : entt::null;
        if (i == 0) commonParent = p;
        else if (p != commonParent) { sameParent = false; break; }
    }
    if (sameParent && commonParent != entt::null) world.SetParent(parent, commonParent);

    int parented = 0;
    for (entt::entity e : sel) {
        if (world.SetParent(e, parent)) ++parented; // preserves world transform (#114: colliders too)
    }
    m_Ed.SelectItem(parent, false);
    Log::Info("Grouped " + std::to_string(parented) + " object(s) under a new Empty" +
              (parented < (int)sel.size() ? " (some couldn't be re-parented)." : "."));
}

void HierarchyPanel::UnparentSelection(World& world) {
    std::vector<entt::entity> sel = m_Ed.GetSelectedItems();
    m_Ed.BeginValueEdit(world, "Reparent", sel, {UndoCmd::FieldId::Parent()}); // Phase 7b: a command step
    for (entt::entity e : sel) {
        if (world.Registry.valid(e)) world.SetParent(e, entt::null);
    }
    m_Ed.EndValueEdit(world);
}

std::vector<entt::entity> HierarchyPanel::HierarchySiblingsInOrder(const World& world, entt::entity parent) const {
    std::vector<entt::entity> out;
    if (parent == entt::null) {
        // The cached creation order is already (OrderComponent, handle) sorted: no sort needed.
        for (entt::entity e : HierarchyCreationOrder(world)) {
            const auto* h = world.Registry.try_get<HierarchyComponent>(e);
            if (!h || h->Parent == entt::null) out.push_back(e);
        }
        return out;
    }
    const auto* h = world.Registry.try_get<HierarchyComponent>(parent);
    if (!h) return out;
    // Each child's order read once (the comparator used to look it up twice per comparison), and
    // no sort at all for the usual already-in-order children list.
    thread_local std::vector<std::pair<int, entt::entity>> keyed;
    keyed.clear();
    for (entt::entity e : h->Children) {
        const auto* o = world.Registry.try_get<OrderComponent>(e);
        keyed.emplace_back(o ? o->Value : kOrderMissing, e);
    }
    if (!std::is_sorted(keyed.begin(), keyed.end())) std::sort(keyed.begin(), keyed.end());
    out.reserve(keyed.size());
    for (const auto& k : keyed) out.push_back(k.second);
    return out;
}

// Phase 5 item 6 — the sort control's display-only re-sort. Mode 0 (Creation order) is a no-op
// since the caller's list already comes out of HierarchyCreationOrder/HierarchySiblingsInOrder in
// that order; modes 1/2 stable_sort by name or kind on top of it, so ties (e.g. two meshes) keep
// their creation-order relative position. This never touches OrderComponent or Children — pure
// display, so drag-drop / ReorderHierarchySiblings behave exactly as before regardless of sort.
void HierarchyPanel::ApplyHierarchyDisplaySort(const World& world, std::vector<entt::entity>& rows) const {
    const int mode = EditorSettings::Get().HierarchySortMode;
    if (mode == 0 || rows.size() < 2) return;
    const bool desc = EditorSettings::Get().HierarchySortDesc;
    // Sort keys are computed once per row, not per comparison: the Name key for an unnamed row
    // ("Object 7") used to cost a full creation-order sort of the scene on every compare. A named
    // row's key points at its NameComponent (no copy); only unnamed rows build a string, into a
    // buffer reserved up front so the pointers stay valid. Both buffers are reused between calls.
    struct Keyed { entt::entity E; const std::string* Name; int Kind; };
    thread_local std::vector<Keyed> keyed;
    thread_local std::vector<std::string> unnamed;
    keyed.clear();
    keyed.reserve(rows.size());
    unnamed.clear();
    if (mode == 1) unnamed.reserve(rows.size());
    for (entt::entity e : rows) {
        Keyed k{e, nullptr, 0};
        if (mode == 1) {
            const auto* nm = world.Registry.try_get<NameComponent>(e);
            if (nm && !nm->Name.empty()) {
                k.Name = &nm->Name;
            } else {
                unnamed.push_back("Object " + std::to_string(HierarchyCreationOrdinal(world, e)));
                k.Name = &unnamed.back();
            }
        } else {
            k.Kind = HierarchyKindMask(world.Registry, e);
        }
        keyed.push_back(k);
    }
    auto less = [&](const Keyed& a, const Keyed& b) { return mode == 1 ? *a.Name < *b.Name : a.Kind < b.Kind; };
    std::stable_sort(keyed.begin(), keyed.end(), [&](const Keyed& a, const Keyed& b) {
        return desc ? less(b, a) : less(a, b);
    });
    for (size_t i = 0; i < rows.size(); ++i) rows[i] = keyed[i].E;
}

void HierarchyPanel::ReorderHierarchySiblings(World& world, const std::vector<entt::entity>& movingIn,
                                           entt::entity anchor, bool after, bool recordUndo) {
    if (!world.Registry.valid(anchor)) return;
    const auto* anchorHier = world.Registry.try_get<HierarchyComponent>(anchor);
    const entt::entity newParent = anchorHier ? anchorHier->Parent : entt::null;

    // Keep the dragged rows in their current visual order; drop the anchor itself and anything
    // that is an ancestor of the anchor (SetParent would reject the resulting cycle anyway).
    std::vector<entt::entity> moving;
    for (entt::entity e : movingIn) {
        if (!world.Registry.valid(e) || e == anchor) continue;
        bool ancestorOfAnchor = false;
        for (entt::entity w = newParent; w != entt::null; ) {
            if (w == e) { ancestorOfAnchor = true; break; }
            const auto* h = world.Registry.try_get<HierarchyComponent>(w);
            w = h ? h->Parent : entt::null;
        }
        if (!ancestorOfAnchor) moving.push_back(e);
    }
    if (moving.empty()) return;

    if (recordUndo) m_Ed.StageUndo(world);

    // Reparent any row not already under newParent (SetParent preserves world pose and keeps the
    // Children vectors consistent; a same-parent call is a no-op we skip explicitly).
    bool anyFailed = false;
    for (entt::entity e : moving) {
        const auto* h = world.Registry.try_get<HierarchyComponent>(e);
        const entt::entity cur = h ? h->Parent : entt::null;
        if (cur != newParent && !world.SetParent(e, newParent)) anyFailed = true;
    }

    // Splice the moving rows back around the anchor, then renumber the whole group 0..N-1.
    std::vector<entt::entity> group = HierarchySiblingsInOrder(world, newParent);
    group.erase(std::remove_if(group.begin(), group.end(), [&](entt::entity e) {
        return std::find(moving.begin(), moving.end(), e) != moving.end();
    }), group.end());

    std::vector<entt::entity> rebuilt;
    rebuilt.reserve(group.size() + moving.size());
    for (entt::entity e : group) {
        if (e == anchor && !after) for (entt::entity m : moving) rebuilt.push_back(m);
        rebuilt.push_back(e);
        if (e == anchor && after) for (entt::entity m : moving) rebuilt.push_back(m);
    }
    // #118 — OrderComponent is also the entity's stable identity (joint ConnectedOrder, undo /
    // Play-Stop selection restore), so it must stay unique scene-wide. The old 0..N-1 renumber
    // collided with every other sibling group. Instead, hand this group's OWN existing values back
    // out in the new visual order (a permutation, so still unique and still sorted), give any
    // entity that somehow lacks one a fresh value.
    std::vector<int> values;
    values.reserve(rebuilt.size());
    for (entt::entity e : rebuilt)
        if (const auto* o = world.Registry.try_get<OrderComponent>(e)) values.push_back(o->Value);
    while (values.size() < rebuilt.size()) values.push_back(world.AllocateOrder());
    std::sort(values.begin(), values.end());
    for (int i = 0; i < (int)rebuilt.size(); ++i)
        world.Registry.emplace_or_replace<OrderComponent>(rebuilt[i], values[i]);
    world.SortChildrenByOrder(newParent); // LOD levels and the hierarchy caches follow the new order now

    if (recordUndo) m_Ed.CommitStagedUndo(world, "Reorder");
    if (anyFailed) {
        Log::Warn("Some rows couldn't be moved there (an object can't become a child of its own descendant).");
    }
}

entt::entity HierarchyPanel::InstantiateAssetDropInHierarchy(World& world, AssetLibrary& assets,
                                                          const char* modelPath, const char* prefabPath,
                                                          entt::entity parent) {
    entt::entity e = entt::null;
    if (modelPath && *modelPath) {
        m_Ed.PushUndo(world, "Place Model");
        auto model = assets.InstantiateModel(modelPath);
        std::string name = std::filesystem::path(modelPath).stem().string();
        // #119 — a drop on the root lands in front of the Scene camera (like Create > ...), not at
        // the world origin; a drop onto a row still lands at that parent's origin (below).
        const bool toRoot = parent == entt::null || !world.Registry.valid(parent);
        const glm::vec3 pos = (toRoot && m_Ed.m_EditorCameraPtr) ? SafeSpawnInFrontOf(*m_Ed.m_EditorCameraPtr) : glm::vec3(0.0f);
        e = world.CreateModelEntity(model, pos, glm::vec3(0.0f), glm::vec3(1.0f),
                                    UniqueNameFor(world, name));
        if (auto* rc = world.Registry.try_get<RenderableComponent>(e); rc && world.ModelOf(*rc)) {
            MaterialSlots slots = world.MaterialsOf(*rc);
            assets.ApplyMaterialRemap(*world.ModelOf(*rc), slots); // its extracted .mat files
            world.SetMaterials(*rc, std::move(slots));
        }
            NoteRenderSettingsChanged();
    } else if (prefabPath && *prefabPath) {
        m_Ed.PushUndo(world, "Place Prefab Instance");
        e = SceneSerializer::InstantiatePrefab(world, assets, prefabPath);
        if (e != entt::null) UniquifyName(world, e);
    }
    if (e != entt::null) {
        // SetParent re-expresses the transform into the parent's frame; a model was created at
        // the origin so it lands at the parent's origin, a prefab keeps its authored offset.
        if (parent != entt::null && world.Registry.valid(parent)) world.SetParent(e, parent);
        m_Ed.SelectItem(e, false);
    }
    return e;
}

entt::entity HierarchyPanel::CreateEmptyChild(World& world, entt::entity parent) {
    std::vector<int> selectionBefore = m_Ed.CaptureSelectedOrders(world); // Phase 7b: a command step
    entt::entity e = world.CreateEmptyEntity(glm::vec3(0.0f), glm::vec3(0.0f), glm::vec3(1.0f),
                                             UniqueNameFor(world, "Empty"));
    if (parent != entt::null && world.Registry.valid(parent)) world.SetParent(e, parent);
    m_Ed.RecordCreated(world, {e}, "Create Empty Child", std::move(selectionBefore));
    m_Ed.SelectItem(e, false);
    return e;
}

void HierarchyPanel::SetHierarchySiblingExtreme(World& world, entt::entity entity, bool first) {
    if (!world.Registry.valid(entity)) return;
    const auto* h = world.Registry.try_get<HierarchyComponent>(entity);
    const entt::entity parent = h ? h->Parent : entt::null;
    std::vector<entt::entity> sibs = HierarchySiblingsInOrder(world, parent);
    if (sibs.size() < 2) return;
    const entt::entity anchor = first ? sibs.front() : sibs.back();
    if (anchor == entity) return; // already there
    ReorderHierarchySiblings(world, {entity}, anchor, /*after=*/!first);
}

void HierarchyPanel::MoveSelectionToView(World& world) {
    std::vector<entt::entity> sel = m_Ed.GetSelectedItems();
    if (sel.empty() || !m_Ed.m_EditorCameraPtr) return;
    const glm::vec3 target = SafeSpawnInFrontOf(*m_Ed.m_EditorCameraPtr);
    m_Ed.StageUndo(world);
    for (entt::entity e : sel) {
        if (!world.Registry.valid(e)) continue;
        auto* t = world.Registry.try_get<TransformComponent>(e);
        if (!t) continue;
        const auto* hier = world.Registry.try_get<HierarchyComponent>(e);
        if (hier && hier->Parent != entt::null && world.Registry.valid(hier->Parent)) {
            const glm::mat4 inv = glm::inverse(world.ComposeWorldTransform(hier->Parent));
            t->Position = glm::vec3(inv * glm::vec4(target, 1.0f));
        } else {
            t->Position = target;
        }
    }
    m_Ed.CommitStagedUndo(world, "Move To View");
}

void HierarchyPanel::ToggleSelectionActive(World& world) {
    std::vector<entt::entity> sel = m_Ed.GetSelectedItems();
    if (sel.empty()) return;
    bool anyActive = false;
    for (entt::entity e : sel)
        if (world.Registry.valid(e) && !world.Registry.all_of<DeactivatedTag>(e)) { anyActive = true; break; }
    m_Ed.StageUndo(world);
    for (entt::entity e : sel) {
        if (!world.Registry.valid(e)) continue;
        if (anyActive) world.Registry.emplace_or_replace<DeactivatedTag>(e); // mixed/all-active -> disable all
        else world.Registry.remove<DeactivatedTag>(e);
    }
    m_Ed.CommitStagedUndo(world, "Toggle Active");
}

entt::entity HierarchyPanel::CreateEmptyAt(World& world, Camera* editorCamera, const char* name, bool asLight) {
    std::vector<int> selectionBefore = m_Ed.CaptureSelectedOrders(world); // Phase 7b: a command step
    // Spawned in front of the camera when there is one (menu invoked from the viewport/toolbar),
    // else at the origin — the Hierarchy's own context menu has no camera to reference.
    glm::vec3 position = editorCamera ? SafeSpawnInFrontOf(*editorCamera) : glm::vec3(0.0f);
    entt::entity e = world.CreateEmptyEntity(position, glm::vec3(0.0f), glm::vec3(1.0f), UniqueNameFor(world, name));
    if (asLight) world.Registry.emplace<LightComponent>(e);
    m_Ed.RecordCreated(world, {e}, std::string("Create ") + name, std::move(selectionBefore));
    m_Ed.SelectItem(e, false);
    Log::Info(std::string("Added ") + name + ".");
    return e;
}
