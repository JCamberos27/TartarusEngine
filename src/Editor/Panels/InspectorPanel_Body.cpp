// Inspector panel: the per-entity component sections, the shared property-row widgets they
// are built from, the asset import inspector, and the material editors. Split out of
// EditorLayer.cpp for build time (#179).

#include "PhysicMaterialAsset.h" // #170
#include "EditorUIPrimitives.h"
#include "EditorLayer.h"
#include "Panels/InspectorPanel.h"
#include "EditorTestProbe.h" // --editor-tests widget names
#include "EditorLayerInternal.h"
#include "EditorTheme.h"
#include "AssetPathPicker.h"
#include "FileDialog.h"
#include "AssetLibrary.h"
#include "World.h"
#include "Camera.h"
#include "Model.h"
#include "Texture.h"
#include "Material.h"
#include "MaterialAsset.h"
#include "ShaderAsset.h"
#include "OsShell.h"
#include "SceneSerializer.h"
#include "AABB.h"
#include "Log.h"
#include "EditorSettings.h"
#include "EditorFileStat.h"   // cached exists / mtime for per-frame rows
#include "EditorUIHelpers.h"
#include "AssetImporterInspector.h"
#include "ComponentRegistry.h"
#include "ReflectAttributes.h" // vInspector attributes: EvaluateFieldState
#include <json.hpp>
#include "Shortcuts.h" // vInspector hover keys
#include <cstring>
#include "ProjectSettings.h" // project-defined tag vocabulary for the Tag dropdown (#236 A4)
#include "LayerRegistry.h"
#include "Profiler.h"
#include "Core/Paths.h"
#include "ShaderLibrary.h"
#include "AtomicFile.h"   // #178 preset write
#include "AssetDatabase.h" // #178 preset .meta
#include "GLStateCache.h"
#include "Framebuffer.h"
#include "gl.h"

#include <imgui.h>
#include <imgui_internal.h> // ImMax/ImFloor, ImGuiWindow, and the item-flag helpers the panels use
#include <IconsFontAwesome6.h>

#include <glm/gtc/type_ptr.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtx/quaternion.hpp>
#include <glm/gtx/euler_angles.hpp> // extractEulerAngleYXZ - must match ComposeTransform's order (#108)

#include <filesystem>
#include <memory>
#include <algorithm>
#include <unordered_map>
#include <string_view>
#include <set>
#include <sstream>
#include <fstream>
#include <cmath>
#include <cctype>
#include "ReflectionProbeCapture.h"
#include "RenderSettingsEpoch.h"
#include <functional>
#include <variant>
#include <cfloat>

using namespace EditorInternal;
#include "Panels/InspectorWidgets.h"

using namespace InspectorWidgets;


// The multi-selection Inspector: what the selected objects share, edited across all of them at once.
void InspectorPanel::DrawGroupSelectionBody(World& world, AssetLibrary& assets) {
    std::vector<entt::entity> sel;
    sel.push_back(m_Ed.m_Selected);
    for (entt::entity e : m_Ed.m_ExtraSelection) sel.push_back(e);
    const int count = (int)sel.size();
    auto forEach = [&](const std::function<void(entt::entity)>& fn) { for (entt::entity e : sel) fn(e); };

    EditorUIPrimitives::SectionHeader((std::to_string(count) + " objects selected").c_str());
    // Explanation moved onto the heading's own tooltip (#156) — no persistent "(?)" glyph.
    if (ImGui::IsItemHovered()) EditorUI::SetTooltip(
        "Editing a field here writes it to EVERY selected object.\n"
        "A field showing \xE2\x80\x94 (an em dash) means the selected objects currently\n"
        "hold different values; set it to give them all the same value.\n\n"
        "Build the selection with Shift+Click (a range) or Ctrl+A (all) in the\n"
        "Hierarchy; Ctrl+Click adds or removes a single object.");

    if (ImGui::TreeNodeEx("Selected objects", ImGuiTreeNodeFlags_SpanAvailWidth)) {
        for (entt::entity e : sel) {
            // #128 — not every entity carries a NameComponent (a scene saved by hand, an
            // entity another system created); list those instead of asserting in get<>.
            const auto* nm = world.Registry.try_get<NameComponent>(e);
            ImGui::BulletText("%s", (!nm || nm->Name.empty()) ? "(unnamed)" : nm->Name.c_str());
        }
        ImGui::TreePop();
    }

    // ---- Common components: those present on the WHOLE selection ----
    bool allMesh = true, allCollider = true;
    // #184: same "present on every selected object" test, generalized over every
    // reflection-registered component instead of one bool per hand-coded component.
    const auto& registeredComponents = ComponentRegistry::All();
    std::vector<bool> allReflected(registeredComponents.size(), true);
    forEach([&](entt::entity e) {
        allMesh     &= world.Registry.all_of<RenderableComponent>(e);
        allCollider &= world.Registry.all_of<ColliderComponent>(e);
        for (std::size_t i = 0; i < registeredComponents.size(); ++i)
            if (!registeredComponents[i].Has(world.Registry, e)) allReflected[i] = false;
    });
    {
        std::string common = "Transform";
        if (allMesh)     common += ", Mesh Renderer";
        if (allCollider) common += ", Box Collider";
        for (std::size_t i = 0; i < registeredComponents.size(); ++i)
            if (allReflected[i] && registeredComponents[i].Meta.GenericInspector) // Mesh Renderer listed above
                common += std::string(", ") + registeredComponents[i].Meta.Name;
        ImGui::TextDisabled("Common: %s", common.c_str());
    }

    // #155 — the multi-select sections go through the same flat collapsible
    // BeginComponentSection as the single-select Inspector, so the two read identically.
    // Nothing here is per-entity removable, so `mrm` is an ignored sink.
    bool mrm = false;

    // ===== Transform (absolute, mixed-value) =====
    // Edits the raw TransformComponent, exactly what the single-object Inspector shows for
    // each entity — i.e. local space for a parented object, world space otherwise.
    ImGui::Spacing();
    if (BeginComponentSection(ICON_FA_UP_DOWN_LEFT_RIGHT, "Transform", false, mrm)) {

    auto reduceVec3 = [&](const std::function<glm::vec3(const TransformComponent&)>& get,
                          glm::vec3& shared, bool mixed[3]) {
        mixed[0] = mixed[1] = mixed[2] = false;
        bool first = true;
        forEach([&](entt::entity e) {
            glm::vec3 v = get(world.Registry.get<TransformComponent>(e));
            if (first) { shared = v; first = false; return; }
            for (int a = 0; a < 3; ++a)
                if (std::fabs(v[a] - shared[a]) > 1.0e-4f) mixed[a] = true;
        });
    };

    auto transformRow = [&](const char* label, float speed, float minV, float maxV,
                            const std::function<glm::vec3(const TransformComponent&)>& get,
                            const std::function<void(TransformComponent&, const glm::vec3&)>& set,
                            const char* tip, const char* undoLabel, const char* pfField) {
        glm::vec3 shared(0.0f); bool mixed[3];
        reduceVec3(get, shared, mixed);
        glm::vec3 edit = shared; bool touched[3];
        // #315 — prefab-override marker: tints the label + right-click Revert/Apply when any
        // selected entity's Transform.<pfField> diverges from its prefab. Always inert for a
        // prefab-instance ROOT (its transform is per-instance by design) and for non-instance
        // entities, so a plain multi-select shows nothing.
        MultiEditResult res = MultiEditVec3Row(label, edit, mixed, touched, speed, minV, maxV, tip,
            {this, &world, &sel, "Transform", pfField});
        // Phase 7b: one command step over every selected object's Transform (the row writes after this).
        if (res.activated) m_Ed.BeginValueEdit(world, undoLabel, sel, {UndoCmd::FieldId::Transform()});
        if (res.changed) {
            forEach([&](entt::entity e) {
                auto& transform = world.Registry.get<TransformComponent>(e);
                glm::vec3 target = get(transform);
                for (int a = 0; a < 3; ++a) if (touched[a]) target[a] = edit[a];
                set(transform, target);
            });
        }
        if (res.committed) m_Ed.EndValueEdit(world);
    };

    // #218 — label the Position row "Local Position" only when every selected object is
    // parented (each one's own TransformComponent.Position is then parent-relative); a
    // mixed selection of parented/unparented objects falls back to the neutral "Position"
    // since neither "World" nor "Local" would be true for the whole group.
    {
        bool allParented = true;
        forEach([&](entt::entity e) {
            const auto* h = world.Registry.try_get<HierarchyComponent>(e);
            allParented &= (h && h->Parent != entt::null);
        });
        const char* posLabel = allParented ? "Local Position" : "Position";
        const char* posTip = allParented
            ? "Sets X / Y / Z (relative to each object's parent) on every selected object."
            : "Sets X / Y / Z on every selected object.";
        transformRow(posLabel, 0.05f, 0.0f, 0.0f,
            [](const TransformComponent& t) { return t.Position; },
            [](TransformComponent& t, const glm::vec3& value) { t.Position = value; },
            posTip, "Set Position", "position");
    }
    transformRow("Rotation", 0.5f, 0.0f, 0.0f,
        [](const TransformComponent& t) { return t.EulerDegrees(); },
        [](TransformComponent& t, const glm::vec3& value) { t.SetRotationEuler(value); },
        "Sets Euler rotation (degrees) on every selected object.", "Set Rotation", "rotation");
    transformRow("Scale", 0.01f, 0.0f, 0.0f,
        [](const TransformComponent& t) { return t.Scale; },
        [](TransformComponent& t, const glm::vec3& value) { t.Scale = value; },
        "Sets scale on every selected object.", "Set Scale", "scale");

    EndComponentSection();
    }

    // ===== Object: Active / Static / Tag, tri-state =====
    ImGui::Spacing();
    if (BeginComponentSection(ICON_FA_TAG, "Object", false, mrm)) {

    int nActive = 0, nStatic = 0;
    forEach([&](entt::entity e) {
        if (!world.Registry.all_of<DeactivatedTag>(e)) nActive++;
        if (world.Registry.all_of<StaticTag>(e)) nStatic++;
    });
    bool setVal = false;
    if (ActiveToggleRow("Active", nActive > 0, nActive != 0 && nActive != count, setVal,
                        "Active - inactive objects are not drawn and don't collide")) {
        m_Ed.PushUndo(world, "Toggle Active");
        forEach([&](entt::entity e) {
            if (setVal) world.Registry.remove<DeactivatedTag>(e);
            else        world.Registry.emplace_or_replace<DeactivatedTag>(e);
        });
    }
    if (MultiEditCheckbox("Static", nStatic > 0, nStatic != 0 && nStatic != count, setVal)) {
        m_Ed.PushUndo(world, "Set Static");
        forEach([&](entt::entity e) {
            if (setVal) world.Registry.emplace_or_replace<StaticTag>(e);
            else        world.Registry.remove<StaticTag>(e);
        });
    }
    if (ImGui::IsItemHovered()) EditorUI::SetTooltip(kStaticTooltip);
    {
        int nMovingStatic = 0;
        forEach([&](entt::entity e) { if (IsStaticButSimulated(world.Registry, e)) nMovingStatic++; });
        if (nMovingStatic > 0) DrawStaticRigidbodyWarning(nMovingStatic);
    }

    {
        std::string sharedTag; bool tagMixed = false, first = true;
        forEach([&](entt::entity e) {
            const auto* tc = world.Registry.try_get<TagComponent>(e);
            std::string t = tc ? tc->Tag : std::string("Untagged");
            if (first) { sharedTag = t; first = false; }
            else if (t != sharedTag) tagMixed = true;
        });
        PropertyLabel("Tag", "Sets the Tag on every selected object.");
        if (ImGui::BeginCombo("##mtag", tagMixed ? "\xE2\x80\x94" : sharedTag.c_str())) {
            // Every tag in use plus the project's, gathered only while the list is open (a walk of every entity).
            std::set<std::string> tagChoices{"Untagged"};
            for (auto e : world.Registry.view<const TagComponent>())
                tagChoices.insert(world.Registry.get<TagComponent>(e).Tag);
            for (const std::string& t : ProjectSettings::Tags()) tagChoices.insert(t); // #236 A4
            for (const std::string& t : tagChoices) {
                if (ImGui::Selectable(t.c_str(), !tagMixed && t == sharedTag)) {
                    m_Ed.PushUndo(world, "Set Tag");
                    forEach([&](entt::entity e) {
                        if (t == "Untagged") world.Registry.remove<TagComponent>(e);
                        else {
                            TagComponent tc; tc.Tag = t;
                            world.Registry.emplace_or_replace<TagComponent>(e, tc);
                        }
                    });
                }
            }
            ImGui::EndCombo();
        }
    }

    // Layer (#236 A1) — shared slot across the selection, em-dash when mixed.
    {
        int sharedLayer = -1; bool layerMixed = false, firstL = true;
        forEach([&](entt::entity e) {
            const auto* lc = world.Registry.try_get<LayerComponent>(e);
            int l = lc ? lc->Layer : 0;
            if (firstL) { sharedLayer = l; firstL = false; }
            else if (l != sharedLayer) layerMixed = true;
        });
        PropertyLabel("Layer", "Sets the Layer on every selected object.");
        const std::string preview = layerMixed ? std::string("\xE2\x80\x94") : LayerRegistry::DisplayName(sharedLayer);
        if (ImGui::BeginCombo("##mlayer", preview.c_str())) {
            for (int i = 0; i < LayerRegistry::kCount; ++i) {
                if (!LayerRegistry::IsListed(i) && i != sharedLayer) continue; // #150: named layers only
                if (ImGui::Selectable(LayerRegistry::DisplayName(i).c_str(), !layerMixed && i == sharedLayer)) {
                    m_Ed.PushUndo(world, "Set Layer");
                    forEach([&](entt::entity e) {
                        if (i == 0) world.Registry.remove<LayerComponent>(e);
                        else world.Registry.emplace_or_replace<LayerComponent>(e, LayerComponent{i});
                    });
                }
            }
            ImGui::EndCombo();
        }
    }

    EndComponentSection();
    }

    // ===== Reflection-registered components (#184) — the multi-select counterpart of the
    // single-select generic loop: one section per component present on the WHOLE selection,
    // one row per reflected field, using the same MultiEdit* mixed-value widgets as every
    // hand-coded section above. No per-component code here, same as the single-select pass.
    for (std::size_t ci = 0; ci < registeredComponents.size(); ++ci) {
        if (!allReflected[ci]) continue;
        const RegisteredComponent& rc = registeredComponents[ci];
        if (!rc.Meta.GenericInspector) continue; // Mesh Renderer: hand-coded, no multi-select section

        ImGui::Spacing();
        if (BeginComponentSection(rc.Meta.Icon, rc.Meta.Name, false, mrm, rc.Meta.Tooltip)) {
            auto fieldPtr = [&](entt::entity e, const ReflectField& f) -> void* {
                return f.Address(rc.Get(world.Registry, e));
            };
            // #302 Wave 2a: VisibleIf against the sibling's shared value; a mixed sibling
            // shows the field. Groups render flat here (single-select gets the TreeNode).
            auto fieldVisibleMulti = [&](const ReflectField& f) -> bool {
                if (!f.VisibleIfField) return true;
                const ReflectField* sib = nullptr;
                for (const ReflectField& s : rc.Meta.Fields)
                    if (std::strcmp(s.Name, f.VisibleIfField) == 0) { sib = &s; break; }
                if (!sib) return true;
                int shared = 0; bool mixed = false, first = true;
                forEach([&](entt::entity e) {
                    int v = *reinterpret_cast<int*>(fieldPtr(e, *sib));
                    if (first) { shared = v; first = false; } else if (v != shared) mixed = true;
                });
                if (mixed) return true;
                return f.VisibleIfNot ? (shared != f.VisibleIfValue) : (shared == f.VisibleIfValue);
            };
            DrawReflectedComponentExtraMulti(rc.Meta.Name, world, sel, ReflectExtraPhase::Top);
            for (const ReflectField& f : rc.Meta.Fields) {
                if (f.EditorHidden || !fieldVisibleMulti(f)) continue;
                DrawReflectedField(world, assets, rc, f, sel); // #6 Defect #44 — shared with single-select
            }
            DrawReflectedComponentExtraMulti(rc.Meta.Name, world, sel, ReflectExtraPhase::Bottom);
            EndComponentSection();
        }
    }

    // ===== Material / PBR (only when every selected object has a mesh) =====
    if (allMesh) {
        ImGui::Spacing();
        bool matOpen = BeginComponentSection(ICON_FA_PALETTE, "Material", false, mrm,
            "Shared PBR material and texture maps for every selected mesh.\n"
            "A field showing \xE2\x80\x94 differs across the selection.");
        if (matOpen) {
            DrawMaterialEditor(world, assets, sel);
            EndComponentSection();
        }
    }

    ImGui::Spacing();
    // Compact, right-aligned, icon-only (#156) — names + shortcuts live in the tooltips.
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(6.0f * m_Ed.m_UIScale, 2.0f * m_Ed.m_UIScale)); // #37
    {
        const float bw = ImGui::GetFrameHeight() + 8.0f;
        ImGui::SameLine(ImGui::GetContentRegionMax().x - bw * 2.0f - ImGui::GetStyle().ItemSpacing.x);
        if (ActionButton(ICON_FA_CLONE, "Duplicate every selected object (Ctrl+D)", false, ImVec2(bw, 0.0f)))
            m_Ed.DuplicateSelection(world, assets);
        ImGui::SameLine();
        if (DangerIconButton(ICON_FA_TRASH, "Delete every selected object (Del)", ImVec2(bw, 0.0f)))
            m_Ed.DeleteSelection(world);
    }
    ImGui::PopStyleVar();
}

void InspectorPanel::DrawInspectorBody(World& world, AssetLibrary& assets) {
    // Flat button language for the whole panel (#155/#156): no raised body at rest, a faint wash
    // on hover. Every ImGui::Button below inherits it; ActionButton / DangerIconButton push their
    // own on top. Popped before each early return (and the natural end) via InspectorEnd() — the
    // module owns ImGui::End() now, so this no longer closes the window.
    // Fields keep the theme's hairline edge (FrameBorderSize), which is what separates an input
    // from the card it sits on.
    ImGui::PushStyleColor(ImGuiCol_Button,        ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, EditorUIPrimitives::FlatHover());
    ImGui::PushStyleColor(ImGuiCol_ButtonActive,  EditorUIPrimitives::FlatPressed());
    auto InspectorEnd = []() { ImGui::PopStyleColor(3); };
    m_InspectorWorld = &world;

    // Prune handles for objects deleted since the selection was made, so the multi/single
    // Inspector split below (and everything downstream) sees an accurate count.
    m_Ed.m_ExtraSelection.erase(std::remove_if(m_Ed.m_ExtraSelection.begin(), m_Ed.m_ExtraSelection.end(),
        [&](entt::entity e) { return !world.Registry.valid(e) || e == m_Ed.m_Selected; }),
        m_Ed.m_ExtraSelection.end());
    if (m_Ed.m_Selected != entt::null && !world.Registry.valid(m_Ed.m_Selected)) {
        m_Ed.m_Selected = m_Ed.m_ExtraSelection.empty() ? entt::null : m_Ed.m_ExtraSelection.back();
        if (!m_Ed.m_ExtraSelection.empty()) m_Ed.m_ExtraSelection.pop_back();
    }

    // #236 C — Inspector lock. Swap the locked snapshot in for the body's duration (a scope
    // guard restores the live selection past every early return); the padlock button below
    // toggles it. Everything downstream — undo, multi-edit, Add Component — then targets the
    // locked objects, which is the point: edit this while the viewport selection is elsewhere.
    const entt::entity     liveSelected = m_Ed.m_Selected;
    std::vector<entt::entity> liveExtra  = m_Ed.m_ExtraSelection;
    bool inspLockSwapped = false;
    auto restoreLiveSelection = [&] {
        if (inspLockSwapped) { m_Ed.m_Selected = liveSelected; m_Ed.m_ExtraSelection = std::move(liveExtra); }
    };
    struct RestoreScope { std::function<void()> f; ~RestoreScope() { if (f) f(); } } _restore{restoreLiveSelection};

    // A live Asset Browser selection wins over the lock: locking is documented (and understood
    // by the padlock's own tooltip) as surviving the VIEWPORT/Hierarchy selection moving
    // elsewhere, not as swallowing a deliberate click on a specific asset with no feedback.
    // Without this guard the swap below unconditionally overwrote m_Selected every frame the
    // lock was on, so an active lock permanently starved DrawAssetImportInspector/
    // DrawMaterialAssetEditor below — reproduced live (Defect #24 / #34): lock to an object,
    // click any asset in the Browser, Inspector never leaves the locked object.
    const bool assetSelected = !m_Ed.m_SelectedAssetKey.empty() && !m_Ed.m_SelectedAssetIsFolder;

    if (m_Ed.m_InspectorLocked) {
        if (m_InspLockSelected != entt::null && !world.Registry.valid(m_InspLockSelected))
            m_InspLockSelected = entt::null;
        m_InspLockExtra.erase(std::remove_if(m_InspLockExtra.begin(), m_InspLockExtra.end(),
            [&](entt::entity e) { return !world.Registry.valid(e) || e == m_InspLockSelected; }),
            m_InspLockExtra.end());
        if (m_InspLockSelected == entt::null && !m_InspLockExtra.empty()) {
            m_InspLockSelected = m_InspLockExtra.back();
            m_InspLockExtra.pop_back();
        }
        if (m_InspLockSelected == entt::null && m_InspLockExtra.empty()) {
            m_Ed.m_InspectorLocked = false; // everything it pointed at is gone
        } else if (!assetSelected) {
            m_Ed.m_Selected = m_InspLockSelected;
            m_Ed.m_ExtraSelection = m_InspLockExtra;
            inspLockSwapped = true;
        }
    }

    // The padlock lives in the panel's title bar now (drawn by the Inspector module, toggled
    // through EditorLayer::ToggleInspectorLock). Only a slim "locked to…" note remains here,
    // and only while locked — the panel starts flush with the name row otherwise (#236 R2).
    // Gated on inspLockSwapped, not m_InspectorLocked directly, so this doesn't claim "Locked to
    // X" above an asset's Import Settings while an asset selection is temporarily overriding it.
    if (inspLockSwapped) {
        const auto* nm = world.Registry.try_get<NameComponent>(m_InspLockSelected);
        const int n = 1 + (int)m_InspLockExtra.size();
        ImGui::TextDisabled(ICON_FA_LOCK "  Locked to %s%s",
            nm && !nm->Name.empty() ? nm->Name.c_str() : "object",
            n > 1 ? (" +" + std::to_string(n - 1)).c_str() : "");
    }

    if (m_Ed.HasGroupSelection()) {
        DrawGroupSelectionBody(world, assets);
        InspectorEnd();
        return;
    }

    bool selectionValid = m_Ed.m_Selected != entt::null && world.Registry.valid(m_Ed.m_Selected);
    if (!selectionValid) {
        // No scene entity selected — fall back to whatever's selected in the Asset Browser, if
        // anything, and show its Import Settings instead of just an empty placeholder.
        if (!m_Ed.m_SelectedAssetKey.empty() && !m_Ed.m_SelectedAssetIsFolder) {
            ImGui::PushID(m_Ed.m_SelectedAssetKey.c_str());
            if (LowerExt(m_Ed.m_SelectedAssetKey) == ".mat")
                DrawMaterialAssetEditor(world, assets, m_Ed.m_SelectedAssetKey);
            else
                DrawAssetImportInspector(world, assets, m_Ed.m_SelectedAssetKey);
            ImGui::PopID();
            InspectorEnd();
            return;
        }
        // Nothing selected anywhere — instead of a near-black void with one line of grey text,
        // give the empty state itself something to say. A scene-statistics dump (object/mesh/
        // light/camera counts) used to live here (audit #72); Phase 4's review flagged it as the
        // wrong content for THIS empty state (#6 item 9 / Appendix A #24) — a scene overview
        // belongs in the real Statistics panel (Window > Statistics; rebuilt properly in Phase 6
        // item 5), not duplicated, unaligned, into whatever panel happens to have no selection.
        const std::string hint = "Select an object in the Hierarchy or an asset in Assets.\n"
                                 "Shift+A in the viewport adds an object." +
                                 (m_LastSelectedName.empty() ? std::string() : "\n\nLast selected: " + m_LastSelectedName);
        EmptyState(ICON_FA_SLIDERS, "Nothing selected", hint.c_str());
        InspectorEnd();
        return;
    }

    entt::entity entity = m_Ed.m_Selected;
    auto& registry = world.Registry;
    bool isLevelGeometry = registry.all_of<LevelGeometryTag>(entity);
    auto& transform = registry.get<TransformComponent>(entity);
    // #128 — a nameless entity gets the default name the moment it's inspected (the name field
    // edits it in place), matching what SceneSerializer writes for one ("GameObject").
    if (!registry.all_of<NameComponent>(entity)) registry.emplace<NameComponent>(entity, NameComponent{"GameObject"});
    auto& name = registry.get<NameComponent>(entity);
    bool activated = false;
    m_LastSelectedName = name.Name; // remembered for the empty-state panel

    // Scopes every CollapsingHeader ID below to this entity — otherwise ImGui remembers a
    // header's open/closed state by its label text alone, so collapsing e.g. "Light" on one
    // object would also show it collapsed on the next, unrelated object that happens to have
    // the same component. Keyed by a value that SURVIVES an undo/redo snapshot reload (which
    // recreates the entity with a fresh handle) so expanded sections don't snap shut on every
    // undo (#20 P9): OrderComponent's stable creation order when there is one (preferred - two
    // entities can share a name, e.g. both named "Cube", but never an OrderComponent value;
    // #217), else the name, else the raw entity as a last resort.
    if (const auto* ord = registry.try_get<OrderComponent>(entity)) {
        ImGui::PushID(0x0DE00000 + ord->Value);
    } else if (!name.Name.empty()) {
        ImGui::PushID(name.Name.c_str());
    } else {
        ImGui::PushID((int)entt::to_integral(entity));
    }

    // --- Header: active checkbox + icon + name, then tag/static, matching Unity's Inspector
    // top block but with the same per-kind icon the Hierarchy already uses, so the two panels
    // read as one consistent visual language instead of the Inspector being icon-less.
    // The whole block (header row, prefab banner, Tag / Static / Layer) sits in one Card so it reads
    // as a unit, apart from the component sections below.
    ImGui::PushStyleColor(ImGuiCol_ChildBg, EditorTheme::Card);
    ImGui::PushStyleColor(ImGuiCol_Border,  EditorTheme::Hairline);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(EditorTheme::Px(8.0f), EditorTheme::Px(6.0f)));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, EditorTheme::Px(4.0f));
    ImGui::BeginChild("##entityHeaderCard", ImVec2(0.0f, 0.0f),
                      ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysUseWindowPadding,
                      ImGuiWindowFlags_NoScrollbar);
    bool active = !registry.all_of<DeactivatedTag>(entity);
    {
        // #152 — same eye control as the Hierarchy. The header line hover-reveals it for an
        // active object; an inactive one always shows the dim eye-slash.
        const ImVec2 rowMin = ImGui::GetCursorScreenPos();
        const ImVec2 rowMax(rowMin.x + ImGui::GetContentRegionAvail().x, rowMin.y + ImGui::GetFrameHeight());
        const bool rowHovered = ImGui::IsMouseHoveringRect(rowMin, rowMax);
        if (ActiveToggle("##hdractive", active, rowHovered,
                         "Active - inactive objects are not drawn and don't collide",
                         /*alignTop=*/false)) {
            m_Ed.PushUndo(world, "Toggle Active");
            if (active) registry.emplace<DeactivatedTag>(entity);   // was active, now hide
            else        registry.remove<DeactivatedTag>(entity);
        }
    }
    ImGui::SameLine();

    const char* kindIcon = ICON_FA_DRAW_POLYGON;
    const char* kindTip = "Model - an imported or primitive mesh";
    if (registry.all_of<LightComponent>(entity)) { kindIcon = ICON_FA_LIGHTBULB; kindTip = "Light - casts light into the scene"; }
    else if (!registry.all_of<RenderableComponent>(entity)) { kindIcon = ICON_FA_DIAGRAM_PROJECT; kindTip = "Empty - a transform with no mesh, useful as a grouping pivot"; }
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(registry.all_of<LightComponent>(entity) ? EditorTheme::KindLight
                       : registry.all_of<RenderableComponent>(entity) ? EditorTheme::KindMesh : EditorTheme::Secondary,
                       "%s", kindIcon);
    if (ImGui::IsItemHovered()) EditorUI::SetTooltip("%s", kindTip);
    ImGui::SameLine();

    // Name field, then the padlock and a "..." object-actions menu right-aligned on the same row
    // (#236 R2 — moved off its own wasted line above; #6 item 4 folds Duplicate/Save-as-Prefab/
    // Delete in here too, off their own orphaned row at the bottom of the panel). Locked = cyan
    // glyph.
    const float lockW = ImGui::GetFrameHeight();
    const float headerBtnReserve = lockW * 2.0f + ImGui::GetStyle().ItemSpacing.x * 2.0f;
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - headerBtnReserve);
    // #302 Part B — a prefab child whose name differs from the .prefab: tint the field + offer
    // the right-click Revert/Apply menu.
    const bool nameOverridden = SceneSerializer::IsPrefabFieldOverridden(world, entity, "Name", "name");
    DrawNameField("##Name", name.Name, isLevelGeometry ? "Box" : "Object", activated);
    if (nameOverridden) DrawOverrideGutterBar();
    if (ImGui::IsItemHovered() && !ImGui::IsItemActive()) EditorUI::SetTooltip("Display name shown in the Hierarchy and here");
    if (activated) m_Ed.PushUndo(world, "Rename");
    if (nameOverridden) {
        ImGui::OpenPopupOnItemClick("##pf_name", ImGuiPopupFlags_MouseButtonRight);
        if (ImGui::BeginPopup("##pf_name")) { PrefabFieldMenu(world, entity, "Name", "name"); ImGui::EndPopup(); }
    }
    ImGui::SameLine();
    {
        ImGui::PushStyleColor(ImGuiCol_Text, m_Ed.m_InspectorLocked ? EditorTheme::Accent : EditorTheme::Secondary);
        if (ActionButton(m_Ed.m_InspectorLocked ? ICON_FA_LOCK : ICON_FA_LOCK_OPEN,
                         m_Ed.m_InspectorLocked ? "Inspector locked \xE2\x80\x94 click to unlock"
                                           : "Lock the Inspector to the current selection",
                         m_Ed.m_InspectorLocked, ImVec2(lockW, lockW))) {
            ToggleInspectorLock();
            // ToggleInspectorLock read the live selection; mirror the body swap for this frame.
            if (m_Ed.m_InspectorLocked) { m_Ed.m_Selected = m_InspLockSelected; m_Ed.m_ExtraSelection = m_InspLockExtra; inspLockSwapped = true; }
        }
        ImGui::PopStyleColor();
    }
    ImGui::SameLine();
    {
        // #6 item 4 — Duplicate / Save as Prefab / Delete, previously three unlabelled icon
        // buttons stranded on their own row below Add Component, disconnected from the header
        // block Unity groups this kind of action into. One menu here instead.
        ImGui::PushID("##objectActions");
        const bool objActionsClicked = ActionButton(ICON_FA_ELLIPSIS_VERTICAL, "Object actions",
                                                     false, ImVec2(lockW, lockW));
        ImGui::PopID();
        if (objActionsClicked) ImGui::OpenPopup("##ObjectActionsMenu");
        if (ImGui::BeginPopup("##ObjectActionsMenu")) {
            if (ImGui::MenuItem(ICON_FA_CLONE "  Duplicate", "Ctrl+D"))
                m_Ed.DuplicateSelection(world, assets);
            if (ImGui::MenuItem(ICON_FA_BOX_ARCHIVE "  Save as Prefab...")) {
                std::string path = FileDialog::SaveFile("Prefab Files\0*.prefab\0All Files\0*.*\0", "prefab", m_Ed.m_Window);
                if (!path.empty() && SceneSerializer::SavePrefab(world, entity, path)) assets.RegisterPrefab(path);
            }
            // Keep Changes After Play for the Transform and every preset-capable component.
            if (m_Ed.m_InPlayMode) {
                if (const auto* oc = registry.try_get<OrderComponent>(entity)) {
                    if (ImGui::MenuItem(ICON_FA_THUMBTACK "  Keep All Changes After Play")) {
                        if (!IsKeptAfterPlay(oc->Value, KeepAfterPlay::kTransform))
                            ToggleKeepAfterPlay(oc->Value, KeepAfterPlay::kTransform);
                        for (const auto& c : ComponentRegistry::All())
                            if (c.Meta.GenericSerialize && c.Has(registry, entity) && !IsKeptAfterPlay(oc->Value, c.Meta.Name))
                                ToggleKeepAfterPlay(oc->Value, c.Meta.Name);
                    }
                }
            }
            ImGui::Separator();
            if (ImGui::MenuItem(ICON_FA_TRASH "  Delete", "Del"))
                m_Ed.DeleteSelection(world);
            ImGui::EndPopup();
        }
    }

    // #236 A2 — prefab-instance banner. Walk up to the instance root (if any) and say what's
    // authoritative: the root keeps its own transform/name/tag, everything else tracks the .prefab.
    {
        entt::entity prefabRoot = entt::null;
        for (entt::entity cur = entity; cur != entt::null; ) {
            if (registry.all_of<PrefabInstanceComponent>(cur)) { prefabRoot = cur; break; }
            const auto* h = registry.try_get<HierarchyComponent>(cur);
            cur = h ? h->Parent : entt::null;
        }
        if (prefabRoot != entt::null) {
            const auto& pi = registry.get<PrefabInstanceComponent>(prefabRoot);
            const bool isRoot = (prefabRoot == entity);
            ImGui::Spacing();
            ImGui::PushStyleColor(ImGuiCol_Text, pi.Missing ? EditorTheme::KindPrefabBroken : EditorTheme::KindPrefab);
            ImGui::TextWrapped("%s  %s", ICON_FA_BOX_ARCHIVE,
                pi.Missing ? "Prefab source missing"
                           : (isRoot ? "Prefab instance" : "Part of a prefab instance"));
            ImGui::PopStyleColor();
            ImGui::TextDisabled("%s", pi.SourcePath.c_str());
            if (!pi.Missing && m_Ed.m_AssetsPtr && !m_Ed.m_InPlayMode) { // #176
                const std::string src = pi.SourcePath;
                // Deferred to DrawPrefabModeBar, after every panel has drawn: entering here replaced
                // the world mid-Inspector, and the early return left the ID / colour stacks unbalanced.
                if (ActionButton(ICON_FA_PEN_TO_SQUARE " Open Prefab", "Edit the prefab itself in Prefab Mode; every instance picks up the changes"))
                    m_Ed.m_InspectorRequestedPrefab = src;
            }
            ImGui::TextDisabled(isRoot
                ? "Transform / name / tag are kept per-instance; other fields track the prefab unless overridden."
                : "Changed fields are kept as per-instance overrides \xE2\x80\x94 an accent label,\n"
                  "right-click \xE2\x96\xB8 Revert to Prefab. Unchanged fields track the prefab.");
            ImGui::Spacing();
            ImGui::Separator();
        }
    }

    {
        auto* tag = registry.try_get<TagComponent>(entity);
        std::string tagText = tag ? tag->Tag : std::string("Untagged");

        PropertyLabel("Tag", "Label for filtering/searching - e.g. search \"t:Enemy\" in the\nHierarchy to find every object tagged \"Enemy\".");

        auto setTag = [&](const std::string& t) {
            m_Ed.PushUndo(world, "Edit Tag");
            if (t.empty()) registry.remove<TagComponent>(entity);
            else registry.emplace_or_replace<TagComponent>(entity, t);
        };

        if (m_TagAdding) {
            // Inline "add a new tag" field, shown after picking "New tag..." in the combo.
            if (ImGui::IsWindowAppearing() || m_TagAddingJustOpened) {
                ImGui::SetKeyboardFocusHere();
                m_TagAddingJustOpened = false;
            }
            bool commit = ImGui::InputText("##NewTag", m_TagAddBuf, sizeof(m_TagAddBuf),
                ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
            if (commit) {
                std::string t = SanitizeEntityName(m_TagAddBuf); // reuse the name scrubber - trims + strips control chars
                if (!t.empty()) setTag(t);
                m_TagAdding = false;
                m_TagAddBuf[0] = '\0';
            } else if (ImGui::IsItemDeactivated()) { // clicked away / Esc
                m_TagAdding = false;
                m_TagAddBuf[0] = '\0';
            }
        } else {
            if (ImGui::BeginCombo("##Tag", tagText.c_str())) {
                // The distinct tags already in use, sorted, gathered only while the list is open.
                std::set<std::string> known;
                for (auto e : registry.view<const TagComponent>()) {
                    const auto& tc = registry.get<TagComponent>(e);
                    if (!tc.Tag.empty()) known.insert(tc.Tag);
                }
                for (const std::string& t : ProjectSettings::Tags()) known.insert(t); // #236 A4
                if (ImGui::Selectable("Untagged", !tag)) setTag("");
                if (!known.empty()) ImGui::Separator();
                for (const auto& t : known) {
                    if (ImGui::Selectable(t.c_str(), tag && tag->Tag == t)) setTag(t);
                }
                ImGui::Separator();
                if (ImGui::Selectable(ICON_FA_PLUS "  New tag...")) {
                    m_TagAdding = true;
                    m_TagAddingJustOpened = true;
                    m_TagAddBuf[0] = '\0';
                }
                ImGui::EndCombo();
            }
        }
        // Static gets its own row: sharing the Tag row squeezed the tag name to a few letters in a
        // narrow Inspector.
        bool isStatic = registry.all_of<StaticTag>(entity);
        PropertyLabel("Static", kStaticTooltip);
        if (EditorUIPrimitives::Checkbox("##Static", &isStatic)) {
            m_Ed.PushUndo(world, "Toggle Static");
            if (isStatic) registry.emplace<StaticTag>(entity);
            else registry.remove<StaticTag>(entity);
        }
        if (ImGui::IsItemHovered()) EditorUI::SetTooltip(kStaticTooltip);
        if (IsStaticButSimulated(registry, entity)) DrawStaticRigidbodyWarning(1);
    }

    // --- Layer (#236 A1) — a small named slot; slot 0 ("Default") stores no component.
    // Drives editor viewport visibility / pick-lock now (Gizmos dropdown ▸ Layers); camera
    // culling and physics filtering ride on the same slot later.
    {
        const auto* lc = registry.try_get<LayerComponent>(entity);
        const int cur = lc ? lc->Layer : 0;
        PropertyLabel("Layer", "Groups objects for editor visibility, pick-locking and (later)\ncamera culling. Rename slots in the Gizmos dropdown \xE2\x96\xB8 Layers.");
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::BeginCombo("##Layer", LayerRegistry::DisplayName(cur).c_str())) {
            for (int i = 0; i < LayerRegistry::kCount; ++i) {
                if (!LayerRegistry::IsListed(i) && i != cur) continue; // #150: named layers only
                if (ImGui::Selectable(LayerRegistry::DisplayName(i).c_str(), i == cur)) {
                    if (i != cur) {
                        m_Ed.PushUndo(world, "Set Layer");
                        if (i == 0) registry.remove<LayerComponent>(entity);
                        else registry.emplace_or_replace<LayerComponent>(entity, LayerComponent{i});
                    }
                }
            }
            ImGui::EndCombo();
        }
    }
    ImGui::EndChild(); // ##entityHeaderCard
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(2);

    ImGui::Spacing();

    // --- Transform (every entity has one; not removable, same as Unity) --------------------
    bool removed = false, tfReset = false, tfCopy = false, tfPaste = false;
    if (BeginComponentSection(ICON_FA_UP_DOWN_LEFT_RIGHT, "Transform", false, removed,
            "Position, rotation, and scale in the world. Every object has one.",
            &tfReset, &tfCopy, &tfPaste, nullptr, nullptr, nullptr, nullptr, entity)) {

        // Stage on first touch, commit on release — one History entry per edit, and a
        // rejected (non-finite) or no-op edit records nothing (its snapshot dedupes away).
        bool rowActive = false, rowCommitted = false;
        // Phase 7b: each row is a command step on the Transform. A row writes as it activates (an axis letter
        // zeroes that axis in one click), so its "before" is the Transform as this frame began.
        const TransformComponent transformBefore = transform;
        auto beginTransformEdit = [&](const char* label) {
            if (!m_Ed.ValueEditOpen())
                m_Ed.BeginValueEdit(world, label, {entity}, {UndoCmd::FieldId::Transform()}, {UndoCmd::Value(transformBefore)});
        };
        // #218 — TransformComponent.Position is parent-relative once this entity has a parent
        // (World::SetParent re-expresses it into the new parent's local space), so the row's
        // label/tooltip need to say "Local" rather than claim world-space for those objects.
        const auto* posHier = registry.try_get<HierarchyComponent>(entity);
        bool hasParent = posHier && posHier->Parent != entt::null;
        DrawVec3Row("Location", transform.Position, 0.1f, 0.0f, 0.0f, rowActive, rowCommitted,
            hasParent
                ? "Position in units, relative to this object's parent. Drag a number to\nchange it, or click a colored letter to zero that axis."
                : "World-space position in units. Drag a number to change it, or\nclick a colored letter to zero that axis.",
            {this, &world, entity, "Transform", "position"});
        if (rowActive) beginTransformEdit("Move");
        if (rowCommitted) m_Ed.EndValueEdit(world);
        glm::vec3 rotationEuler = transform.EulerDegrees();
        const glm::vec3 rotationBefore = rotationEuler;
        DrawVec3Row("Rotation", rotationEuler, 1.0f, 0.0f, 0.0f, rowActive, rowCommitted,
            "Rotation in degrees around each axis.", {this, &world, entity, "Transform", "rotation"});
        if (rotationEuler != rotationBefore) transform.SetRotationEuler(rotationEuler);
        if (rowActive) beginTransformEdit("Rotate");
        if (rowCommitted) m_Ed.EndValueEdit(world);
        // #128 — unclamped (was [0.01, 100]): negative mirrors, and large values match what the
        // Rect / Scale tools can already produce.
        DrawVec3Row("Scale", transform.Scale, isLevelGeometry ? 0.1f : 0.05f, 0.0f, 0.0f, rowActive, rowCommitted,
            "Size multiplier per axis - 1 is the original imported/created size.\nNegative mirrors the object.",
            {this, &world, entity, "Transform", "scale"});
        if (rowActive) beginTransformEdit("Scale");
        if (rowCommitted) m_Ed.EndValueEdit(world);

        // Reset / Copy / Paste are in the title bar's ... menu, like every other component.

        // Re-parenting lives in the Hierarchy panel (drag one row onto another), and Snap to
        // Ground lives in the toolbar now — neither duplicated here.
        EndComponentSection();
    }
    if (tfReset) {
        m_Ed.PushUndo(world, "Reset Transform");
        transform.Position = glm::vec3(0.0f);
        transform.SetRotationEuler(glm::vec3(0.0f));
        transform.Scale = glm::vec3(1.0f);
    }
    if (tfCopy)  m_Ed.CopyComponentToClip("Transform", transform);
    if (tfPaste) PasteComponentFromClip(world, entity);

    // --- Mesh Renderer ---------------------------------------------------------------------
    auto* renderable = registry.try_get<RenderableComponent>(entity);
    Model* const shownModel = renderable ? world.ModelOf(*renderable) : nullptr; // (a change below lands next frame)
    if (renderable && !shownModel) {
        ImGui::TextDisabled(ICON_FA_TRIANGLE_EXCLAMATION "  Mesh Renderer has no mesh."); // guarded like every other model read
    } else if (renderable) {
        // Not removable on level geometry: a box IS its cube mesh, and removing it would leave
        // an invisible collider that the Hierarchy still lists under "Level Geometry".
        if (BeginComponentSection(ICON_FA_DRAW_POLYGON, "Mesh Renderer", !isLevelGeometry, removed,
                "The mesh this object draws, and its material color/texture options.",
                nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, entity)) {
            const std::string& modelPath = shownModel->Path();
            std::string meshName;
            // Defect #5 — a procedural primitive's Path() is "primitive://<kind>#<counter>": the
            // counter only keeps AssetLibrary's model cache keys unique per instance (CloneModel
            // mints a fresh one on every scene reload/undo/Play-Stop for an object that was never
            // touched) and was never a stable identity, but the raw path — filename() of it is
            // literally "sphere#90" — was shown directly as this button's label regardless. Show
            // the stable, meaningful primitive kind instead; a real asset-backed model keeps
            // showing its filename as before.
            const std::string kPrimitivePrefix = "primitive://";
            if (isLevelGeometry) {
                // World::NextPrimitivePath() mints "primitive://levelgeometry/<id>" for a box —
                // <id> is a stable per-box counter (unlike the placed-primitive case below, it
                // doesn't churn on reload), but filename()-ing it is exactly the bare "3" the
                // defect reported: not a kind name at all. Every level-geometry entity is a box by
                // construction (World::CreateBox), so name it that directly instead of parsing the
                // path's own internal scheme.
                meshName = "Box";
            } else if (modelPath.rfind(kPrimitivePrefix, 0) == 0) {
                std::string kind = modelPath.substr(kPrimitivePrefix.size());
                kind = kind.substr(0, kind.find('#'));
                if (!kind.empty()) kind[0] = (char)std::toupper((unsigned char)kind[0]);
                meshName = kind.empty() ? "Primitive" : kind;
            } else {
                meshName = std::filesystem::path(modelPath).filename().string();
            }
            // #6 item 3 — same "ping" affordance AssetRef fields got in a7f038e (jump the Asset
            // Browser to this reference), hoisted above the button row so the tooltip below can
            // share it. A primitive/box has no real Asset Browser location to jump to, same as an
            // empty/mixed AssetRef combo disables its own ping button.
            const bool isPrimitive = isLevelGeometry || modelPath.rfind(kPrimitivePrefix, 0) == 0;
            // #6 Defect #50 — Model::ImportFromFile leaves m_Meshes empty (and logs an error) when
            // the file is gone or fails to parse, but AssetLibrary::LoadModel still hands back a
            // real, non-null Model either way — there's no "load failed" flag to check, just zero
            // meshes on what should be a real asset. A primitive is legitimately meshless before
            // CreatePrimitive builds its geometry only in the sense that it never IS meshless once
            // constructed, so this can't misfire on one.
            const bool missingMesh = !isPrimitive && shownModel->MeshCount() == 0;
            if (missingMesh) meshName = ICON_FA_TRIANGLE_EXCLAMATION "  " + meshName;

            if (isLevelGeometry) {
                PropertyLabel("Color", "Solid tint for this box's surface. Click the swatch\nfor the full color picker, or type a hex value.");
                EditorUI::ColorEditLinear("##Color", &shownModel->MeshMaterial(0).BaseColor.x, ImGuiColorEditFlags_DisplayHex);
                if (ImGui::IsItemActivated()) m_Ed.PushUndo(world, "Edit Color");
            }

            // One row does everything: shows what's assigned, tells you its stats and full
            // path on hover, and lets you change it (click for a primitive, or drag a Model
            // from the Asset Browser onto it) — instead of a separate always-on info line above
            // plus a combo plus a drop button below, all doing pieces of the same job. Every
            // row in this section now shares the exact same label column, so nothing here
            // breaks the grid the rest of the Inspector already uses.
            PropertyLabel("Mesh");
            const float meshPingW = ImGui::GetFrameHeight();
            const float meshButtonW = ImGui::GetContentRegionAvail().x - (meshPingW + ImGui::GetStyle().ItemInnerSpacing.x);
            if (missingMesh) ImGui::PushStyleColor(ImGuiCol_Text, EditorUIPrimitives::DangerColor());
            // Drawn like the field it is (left-aligned on a frame), not a centred bare label.
            ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, ImVec2(0.0f, 0.5f));
            ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_FrameBg));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImGui::GetStyleColorVec4(ImGuiCol_FrameBgHovered));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImGui::GetStyleColorVec4(ImGuiCol_FrameBgActive));
            if (ImGui::Button(meshName.c_str(), ImVec2(meshButtonW, 0.0f))) {
                ImGui::OpenPopup("##ChangeMesh");
            }
            ImGui::PopStyleColor(3);
            ImGui::PopStyleVar();
            if (missingMesh) ImGui::PopStyleColor();
            if (ImGui::IsItemHovered() && !ImGui::IsPopupOpen("##ChangeMesh")) {
                if (missingMesh) {
                    EditorUI::SetTooltip("Missing: %s\nThe referenced model file no longer exists at this path (or failed to import).\nClick to pick a primitive, or drag a Model here from the Asset Browser.",
                        modelPath.c_str());
                } else {
                    // Procedural-primitive path is an internal cache key ("primitive://sphere#90"),
                    // not something meaningful to show the user — the friendly kind (already the
                    // button's own label) is all there is to say about it.
                    EditorUI::SetTooltip("%s\n%u tris, %u verts\n\nClick to pick a primitive, or drag a Model here from the Asset Browser.",
                        isPrimitive ? meshName.c_str() : modelPath.c_str(),
                        shownModel->TriangleCount(), shownModel->VertexCount());
                }
            }
            if (ImGui::BeginDragDropTarget()) {
                if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("ASSET_MODEL_PATH")) {
                    std::string path((const char*)payload->Data);
                    m_Ed.PushUndo(world, "Change Mesh");
                    world.SetModel(*renderable, assets.InstantiateModel(path));
                    NoteRenderSettingsChanged();
                }
                ImGui::EndDragDropTarget();
            }
            ImGui::SameLine(0.0f, ImGui::GetStyle().ItemInnerSpacing.x);
            ImGui::BeginDisabled(isPrimitive);
            if (ActionButton(ICON_FA_MAGNIFYING_GLASS_LOCATION,
                             isPrimitive ? "Show in Asset Browser (nothing to show)" : "Show in Asset Browser",
                             false, ImVec2(meshPingW, 0.0f)) && !isPrimitive) {
                m_Ed.m_SelectedAssetKey = modelPath;
                m_Ed.m_SelectedAssetIsFolder = false;
                m_Ed.NavigateAssetFolder(assets.AssetFolder(modelPath));
            }
            ImGui::EndDisabled();
            if (ImGui::BeginPopup("##ChangeMesh")) {
                auto pick = [&](const char* kind) {
                    m_Ed.PushUndo(world, "Change Mesh");
                    world.SetModel(*renderable, assets.CreatePrimitive(kind));
                    NoteRenderSettingsChanged();
                };
                if (ImGui::Selectable(ICON_FA_CUBE "  Cube")) pick("cube");
                if (ImGui::Selectable(ICON_FA_CIRCLE "  Sphere")) pick("sphere");
                if (ImGui::Selectable(ICON_FA_SHAPES "  Cylinder")) pick("cylinder");
                if (ImGui::Selectable(ICON_FA_SHAPES "  Cone")) pick("cone");
                if (ImGui::Selectable(ICON_FA_SHAPES "  Plane")) pick("plane");
                // #128 — the rest of the primitives Model::CreatePrimitive builds
                if (ImGui::Selectable(ICON_FA_SHAPES "  Pyramid")) pick("pyramid");
                if (ImGui::Selectable(ICON_FA_SHAPES "  Donut")) pick("donut");
                if (ImGui::Selectable(ICON_FA_SHAPES "  Capsule")) pick("capsule");
                ImGui::EndPopup();
            }

            // #163 - Unity's Mesh Renderer > Lighting.
            EditorUIPrimitives::SectionHeader("Lighting");
            PropertyLabel("Cast Shadows", "On: casts shadows from the side facing the light.\n"
                                          "Off: casts no shadows.\n"
                                          "Two Sided: casts from both sides - for planes, leaves and other\n"
                                          "open meshes that otherwise let light leak through.\n"
                                          "Shadows Only: invisible to cameras, but still casts shadows.");
            {
                static const char* kCastModes[] = {"Off", "On", "Two Sided", "Shadows Only"};
                int cast = std::clamp((int)renderable->CastShadows, 0, 3);
                ImGui::SetNextItemWidth(-FLT_MIN);
                if (ImGui::Combo("##CastShadows", &cast, kCastModes, IM_ARRAYSIZE(kCastModes))) {
                    m_Ed.PushUndo(world, "Edit Cast Shadows");
                    renderable->CastShadows = (RenderableComponent::ShadowCasting)cast;
                    NoteRenderSettingsChanged();
                }
            }
            PropertyLabel("Receive Shadows", "Whether shadows from other objects (and itself) darken this surface.");
            {
                bool receive = renderable->ReceiveShadows;
                if (EditorUIPrimitives::Checkbox("##ReceiveShadows", &receive)) {
                    m_Ed.PushUndo(world, "Edit Receive Shadows");
                    renderable->ReceiveShadows = receive;
                }
            }

            // A skinned model's rig: what was imported, and its skeleton drawn over the views (a debug view, not saved).
            if (shownModel->IsSkinned()) {
                Model& model = *shownModel;
                EditorUIPrimitives::SectionHeader("Skeleton");
                PropertyLabel("Rig", "The imported skeleton: bones that skin vertices, the whole node tree, and the file's clips.");
                ImGui::TextDisabled("%d bones, %d nodes, %d clips", model.BoneCount(), model.NodeCount(), model.AnimationCount());
                PropertyLabel("Show Skeleton", "Draws this object's skeleton over the views, each bone to its parent, as posed now.");
                bool show = model.ShowSkeleton();
                if (EditorUIPrimitives::Checkbox("##ShowSkeleton", &show)) model.SetShowSkeleton(show);
            }

            EndComponentSection();
        }
        if (removed) {
            m_Ed.PushUndo(world, "Remove Renderer");
            // Keep the mesh on the entity (detached) so Add Component > Mesh Renderer can put
            // it back — otherwise re-adding gives a fresh cube and the original model is lost.
            registry.emplace_or_replace<DetachedMeshComponent>(entity, DetachedMeshComponent{renderable->ModelId});
            registry.remove<RenderableComponent>(entity);
        }
    }

    // --- Material -----------------------------------------------------------------------------
    // Its own top-level section now (not nested under Mesh Renderer), so single- and multi-select
    // present it the same way. Only meaningful when the object has a mesh to shade. Collapsed by
    // default — usually set once and left alone. Not removable (it's the model's material, not a
    // detachable component).
    if (registry.all_of<RenderableComponent>(entity)) {
        bool matRemoved = false;
        if (BeginComponentSection(ICON_FA_PALETTE, "Material", false, matRemoved,
                "Surface appearance: color, metallic/roughness, emissive glow, and texture maps.",
                nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, entity)) {
            DrawMaterialEditor(world, assets, {m_Ed.m_Selected});
            EndComponentSection();
        }
    }

    // Collider moved onto reflection (Phase 4 / #6 item 1): Shape, Is Trigger, Center,
    // Bounciness/Friction and the section chrome (card border, Reset/Copy/Paste, multi-select)
    // all come from the generic ComponentRegistry path below now. HalfExtents stays editor-only
    // and renders via DrawReflectedComponentExtra("Collider", Bottom) inside that generic section.

    // Light moved onto reflection (#302 Wave 2b): Type/Intensity/Range/Spot Angle/Angular Size
    // and the whole Shadows group come from the generic ComponentRegistry path below (Enum,
    // sliders, per-Type VisibleIf, the "Shadows" TreeNode). The colour + Kelvin control and
    // the Look-through / Drop-to-surface buttons are editor-only and render via
    // DrawReflectedComponentExtra("Light", ...) inside that generic section.

    // #184: sections for reflection-registered components (ComponentRegistry). One widget per
    // field, chosen by ReflectFieldType — no per-component code here; registering a component
    // gives it a section for free. Undo follows the same lightweight pattern the hand-coded
    // sections above use (push on the frame an edit starts).
    for (const auto& rc : ComponentRegistry::All()) {
        if (!rc.Meta.GenericInspector) continue; // Mesh Renderer: drawn by its hand-coded section above
        if (!rc.Has(registry, entity)) continue;
        bool reflRemoved = false, reflReset = false, reflCopy = false, reflPaste = false;
        bool reflSavePreset = false;            // #178
        std::string reflApplyPreset;            // #178 - chosen .preset path
        // #315 B4b — this instance added a component its .prefab lacks: tint the header + add
        // Revert/Apply to its right-click menu. Passed as rc.Meta.Name (display Name, not the
        // JSON Key) — IsPrefabComponentAdded/ApplyPrefabComponent look the component up in
        // ComponentRegistry by Name and translate to its JSON Key internally (ReflectComponent::
        // Key) themselves; see their comments.
        const bool compAdded = SceneSerializer::IsPrefabComponentAdded(world, entity, rc.Meta.Name);
        bool reflPfRevert = false, reflPfApply = false;
        const bool reflOpen = BeginComponentSection(rc.Meta.Icon, rc.Meta.Name, true, reflRemoved,
            rc.Meta.Tooltip, &reflReset, &reflCopy, &reflPaste,
            compAdded ? &reflPfRevert : nullptr, compAdded ? &reflPfApply : nullptr,
            // #178 - every generically-inspected component is also generically serialised, so
            // all of them can round-trip through a preset.
            &reflSavePreset, &reflApplyPreset, entity);
        if (compAdded) DrawOverrideGutterBar();
        // "Revert to Prefab" on an added component == remove it; route through the same
        // end-of-loop removal path (below) so nothing touches a component mid-teardown.
        if (reflPfRevert) reflRemoved = true;
        // The other instances gain the component when the scene's instances are rebuilt from the
        // file (RefreshPrefabInstances, at the next project sync).
        if (reflPfApply && SceneSerializer::ApplyPrefabComponent(world, entity, rc.Meta.Name))
            for (entt::entity cur = entity; cur != entt::null && registry.valid(cur);) {
                if (const auto* pi = registry.try_get<PrefabInstanceComponent>(cur)) { m_Ed.QueuePrefabRefresh(pi->SourcePath, /*joinUndo*/true); break; }
                const auto* h = registry.try_get<HierarchyComponent>(cur);
                cur = h ? h->Parent : entt::null;
            }
        if (reflReset) {
            m_Ed.PushUndo(world, std::string("Reset ") + rc.Meta.Name);
            rc.Add(registry, entity); // emplace_or_replace -> back to default-constructed
        }
        if (reflSavePreset) SaveComponentPreset(world, entity, rc.Meta.Name); // #178 - reads only, no undo
        if (!reflApplyPreset.empty()) { // #178
            std::ifstream pf(reflApplyPreset);
            const std::string text = pf.is_open()
                ? std::string((std::istreambuf_iterator<char>(pf)), std::istreambuf_iterator<char>())
                : std::string();
            m_Ed.PushUndo(world, std::string("Apply Preset to ") + rc.Meta.Name);
            if (!SceneSerializer::ApplyComponentPresetJson(world, entity, text))
                Log::Error("Preset: could not apply " + reflApplyPreset + ".");
        }
        if (reflCopy) {
            // Type-erased snapshot: read each reflected field into a variant, then a closure
            // writes them back (creating the component first if the paste target lacks it).
            void* src = rc.Get(registry, entity);
            std::vector<std::variant<bool, int, float, glm::vec3, std::string>> vals;
            for (const ReflectField& f : rc.Meta.Fields) {
                void* p = f.Address(src);
                switch (f.Type) {
                    case ReflectFieldType::Bool:   vals.emplace_back(*reinterpret_cast<bool*>(p)); break;
                    case ReflectFieldType::Int:
                    case ReflectFieldType::Enum:   vals.emplace_back(*reinterpret_cast<int*>(p)); break;
                    case ReflectFieldType::Float:  vals.emplace_back(*reinterpret_cast<float*>(p)); break;
                    case ReflectFieldType::Vec3:
                    case ReflectFieldType::Color:  vals.emplace_back(*reinterpret_cast<glm::vec3*>(p)); break;
                    case ReflectFieldType::String:
                    case ReflectFieldType::AssetRef: vals.emplace_back(*reinterpret_cast<std::string*>(p)); break;
                    case ReflectFieldType::Name:   vals.emplace_back(ReflectText(f, p)); break;
                }
            }
            m_Ed.m_ComponentClipKind = rc.Meta.Name;
            const RegisteredComponent* rcp = &rc; // ComponentRegistry::All() entries are stable for the run
            std::string compName = rc.Meta.Name;
            m_Ed.m_ComponentClipApply = [rcp, vals, compName](EditorLayer& self, World& w, entt::entity e) {
                self.PushUndo(w, "Paste " + compName);
                if (!rcp->Has(w.Registry, e)) rcp->Add(w.Registry, e);
                void* dst = rcp->Get(w.Registry, e);
                size_t i = 0;
                for (const ReflectField& f : rcp->Meta.Fields) {
                    void* p = f.Address(dst);
                    const auto& v = vals[i++];
                    switch (f.Type) {
                        case ReflectFieldType::Bool:   *reinterpret_cast<bool*>(p) = std::get<bool>(v); break;
                        case ReflectFieldType::Int:
                        case ReflectFieldType::Enum:   *reinterpret_cast<int*>(p) = std::get<int>(v); break;
                        case ReflectFieldType::Float:  *reinterpret_cast<float*>(p) = std::get<float>(v); break;
                        case ReflectFieldType::Vec3:
                        case ReflectFieldType::Color:  *reinterpret_cast<glm::vec3*>(p) = std::get<glm::vec3>(v); break;
                        case ReflectFieldType::String:
                        case ReflectFieldType::AssetRef: *reinterpret_cast<std::string*>(p) = std::get<std::string>(v); break;
                        case ReflectFieldType::Name:   SetReflectText(f, p, std::get<std::string>(v)); break;
                    }
                }
            };
        }
        if (reflPaste) PasteComponentFromClip(world, entity);
        if (reflOpen) {
            DrawReflectedComponentFields(world, assets, rc, entity);
            EndComponentSection();
        }
        if (reflRemoved) {
            m_Ed.PushUndo(world, std::string("Remove ") + rc.Meta.Name);
            rc.Remove(registry, entity);
        }
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    // Compact footer actions — smaller than the default so this row doesn't feel heavy. Duplicate/
    // Save-as-Prefab/Delete used to live here too (a second, orphaned icon row below this button);
    // #6 item 4 moved them into the header's "..." object-actions menu instead.
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(6.0f * m_Ed.m_UIScale, 2.0f * m_Ed.m_UIScale)); // #37

    DrawAddComponentMenu(world, assets, entity);

    ImGui::PopStyleVar();

    ImGui::PopID();
    InspectorEnd();
}
