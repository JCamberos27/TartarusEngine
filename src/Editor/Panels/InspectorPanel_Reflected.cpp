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


// The Inspector's body — everything inside the panel window. The module
// (EditorModuleInspector.cpp, #229) owns Begin("Inspector") + End + visibility and calls this
// inside that window scope. The whole body — every component editor, the PBR material editor,
// add-component, per-field undo — stays here (EnTT + Components.h + material shared_ptr never
// cross the DLL boundary).
void InspectorPanel::ToggleInspectorLock() {
    // Called from the module's title-bar button before DrawInspectorBody() swaps in the locked
    // snapshot, so m_Selected / m_ExtraSelection still hold the live viewport selection here.
    if (m_Ed.m_InspectorLocked) {
        m_Ed.m_InspectorLocked = false;
    } else if (m_Ed.m_Selected != entt::null) {
        m_Ed.m_InspectorLocked = true;
        m_InspLockSelected = m_Ed.m_Selected;
        m_InspLockExtra = m_Ed.m_ExtraSelection;
    }
}

// #6 Defect #44/#54 — the ReflectFieldType switch, shared by the single-select (`sel` of size 1,
// no mixed-value branch is ever taken) and multi-select Inspector loops below. Previously
// implemented twice independently (single: ~2147-2213, multi: ~1248-1390 as this file stood
// before Phase 4), so a new field type or widget fix had to be applied in two places or the two
// selection modes silently drifted apart (Defect #26/#36's Mesh Renderer field-set inconsistency
// traced back to exactly this). Body is the former multi-select switch, generalized over `sel`
// rather than special-cased to it — the mixed-value reduction is a no-op for a one-element `sel`.
namespace {
// One reflected field's value, type-erased (vInspector OnChanged detection and variant chips).
using ReflectValue = std::variant<bool, int, float, glm::vec3, std::string>;

ReflectValue ReadReflectValue(const ReflectField& f, void* p) {
    switch (f.Type) {
        case ReflectFieldType::Bool:  return *static_cast<bool*>(p);
        case ReflectFieldType::Int:
        case ReflectFieldType::Enum:  return *static_cast<int*>(p);
        case ReflectFieldType::Float: return *static_cast<float*>(p);
        case ReflectFieldType::Vec3:
        case ReflectFieldType::Color: return *static_cast<glm::vec3*>(p);
        case ReflectFieldType::String:
        case ReflectFieldType::AssetRef: return *static_cast<std::string*>(p);
        case ReflectFieldType::Name: return ReflectText(f, p);
    }
    return false;
}

// A variant chip's value for an Int / Enum / Float field.
void WriteVariant(const ReflectField& f, void* p, float v) {
    if (f.Type == ReflectFieldType::Float) *static_cast<float*>(p) = v;
    else *static_cast<int*>(p) = (int)std::lround(v);
}

bool VariantMatches(const ReflectField& f, void* p, float v) {
    if (f.Type == ReflectFieldType::Float) return std::fabs(*static_cast<float*>(p) - v) <= 1.0e-5f * std::max(1.0f, std::fabs(v));
    return *static_cast<int*>(p) == (int)std::lround(v);
}
} // namespace

namespace {
// The command field for `f` of `rc`, both elements of ComponentRegistry::All() (empty when they aren't: then the
// edit takes the snapshot step).
std::vector<UndoCmd::FieldId> ReflectedUndoField(const RegisteredComponent& rc, const ReflectField& f) {
    const auto& all = ComponentRegistry::All();
    const std::ptrdiff_t c = &rc - all.data(), i = &f - rc.Meta.Fields.data();
    if (c < 0 || c >= (std::ptrdiff_t)all.size() || i < 0 || i >= (std::ptrdiff_t)rc.Meta.Fields.size()) return {};
    return {UndoCmd::FieldId::Reflected((int)c, (int)i)};
}
} // namespace

void InspectorPanel::DrawReflectedField(World& world, AssetLibrary& assets, const RegisteredComponent& rc,
                                      const ReflectField& f, const std::vector<entt::entity>& sel) {
    auto fieldPtr = [&](entt::entity e) -> void* { return f.Address(rc.Get(world.Registry, e)); };
    auto forEach = [&](const std::function<void(entt::entity)>& fn) { for (entt::entity e : sel) fn(e); };
    // vInspector attributes: shown when any selected object shows it, editable only when every
    // one allows it (ReadOnly / EnableIf / a disabling Condition).
    bool visible = false, enabled = true;
    for (entt::entity e : sel) {
        const ReflectFieldState st = EvaluateFieldState(rc.Meta, f, rc.GetConst(world.Registry, e));
        visible = visible || st.Visible;
        enabled = enabled && st.Enabled;
    }
    if (!visible) return;
    // Phase 7b: an edit of this field over the selection is one command step (made when it begins).
    auto beginEdit = [&](const std::string& label) { m_Ed.BeginValueEdit(world, label, sel, ReflectedUndoField(rc, f)); };
    // OnChanged: snapshot the value per object only when someone listens.
    std::vector<ReflectValue> before;
    if (f.OnChanged) { before.reserve(sel.size()); for (entt::entity e : sel) before.push_back(ReadReflectValue(f, fieldPtr(e))); }
    PrefabMultiRef pf{this, &world, &sel, rc.Meta.Name, ReflectFieldKey(f)};
    ImGui::PushID(f.Name);
    const ImVec2 rowMin = ImGui::GetCursorScreenPos();
    const float rowRight = rowMin.x + ImGui::GetContentRegionAvail().x;
    ImGui::BeginDisabled(!enabled);
    switch (f.Type) {
        case ReflectFieldType::Bool: {
            bool anyOn = false, mixed = false, first = true, firstVal = false;
            forEach([&](entt::entity e) {
                bool v = *reinterpret_cast<bool*>(fieldPtr(e));
                if (first) { firstVal = v; first = false; } else if (v != firstVal) mixed = true;
                anyOn |= v;
            });
            bool out = firstVal;
            if (MultiEditCheckbox(f.Name, anyOn, mixed, out, pf)) {
                beginEdit(std::string("Edit ") + rc.Meta.Name);
                forEach([&](entt::entity e) { *reinterpret_cast<bool*>(fieldPtr(e)) = out; });
                m_Ed.EndValueEdit(world);
            }
            break;
        }
        case ReflectFieldType::Int: {
            int shared = 0; bool mixed = false, first = true;
            forEach([&](entt::entity e) {
                int v = *reinterpret_cast<int*>(fieldPtr(e));
                if (first) { shared = v; first = false; } else if (v != shared) mixed = true;
            });
            // A native DragInt ("%d"), not a float-formatted row — the old multi-select-only
            // switch this replaced ran Int fields through the float row (fractional "%.3f"
            // display for a whole number); no registered component uses Int today, but the
            // single-select-only switch never had this gap and a future Int field shouldn't
            // reintroduce it via this shared path (Defect #44).
            const bool pfOv = pf.self && pf.field && pf.sel &&
                pf.self->AnyPrefabFieldOverridden(*pf.world, *pf.sel, pf.comp, pf.field);
            PropertyLabel(f.Name, f.Tooltip, pfOv);
            if (pfOv) {
                ImGui::OpenPopupOnItemClick("##pfmInt", ImGuiPopupFlags_MouseButtonRight);
                if (ImGui::BeginPopup("##pfmInt")) {
                    pf.self->PrefabFieldMenuMulti(*pf.world, *pf.sel, pf.comp, pf.field);
                    ImGui::EndPopup();
                }
            }
            ImGuiID fieldId = ImGui::GetID("##v");
            bool editing = ImGui::GetActiveID() == fieldId;
            const char* fmt = (mixed && !editing) ? "\xE2\x80\x94" : "%d";
            int edit = shared;
            // Glows and rolls like every number field; an integer never coasts.
            const NumberDragResult nd = NumberDrag("##v", true, &edit, f.DragSpeed, f.Min, f.Max, fmt, /*inertia=*/false,
                                                   mixed && !editing);
            if (nd.activated) beginEdit(std::string("Edit ") + rc.Meta.Name);
            if (nd.changed) forEach([&](entt::entity e) { *reinterpret_cast<int*>(fieldPtr(e)) = edit; });
            if (nd.committed) m_Ed.EndValueEdit(world);
            break;
        }
        case ReflectFieldType::Float: {
            float shared = 0.0f; bool mixed = false, first = true;
            forEach([&](entt::entity e) {
                float v = *reinterpret_cast<float*>(fieldPtr(e));
                if (first) { shared = v; first = false; } else if (std::fabs(v - shared) > 1.0e-4f) mixed = true;
            });
            float edit = shared;
            // f.Slider/Logarithmic/Format carried through so a slider-hinted field (Light
            // Intensity/Range) keeps its EditorUI::SliderFloat widget here, same as it did in the
            // single-select-only switch this replaced (Defect #44).
            MultiEditResult r = MultiEditFloatRow(f.Name, edit, mixed, f.DragSpeed, f.Min, f.Max, f.Tooltip, pf,
                f.Slider, f.Logarithmic, f.Format);
            if (r.activated) beginEdit(std::string("Edit ") + rc.Meta.Name);
            if (r.changed) forEach([&](entt::entity e) { *reinterpret_cast<float*>(fieldPtr(e)) = edit; });
            if (r.committed) m_Ed.EndValueEdit(world);
            break;
        }
        case ReflectFieldType::Vec3: {
            glm::vec3 shared(0.0f); bool mixedAxis[3] = {false, false, false}; bool first = true;
            forEach([&](entt::entity e) {
                glm::vec3 v = *reinterpret_cast<glm::vec3*>(fieldPtr(e));
                if (first) { shared = v; first = false; }
                else for (int a = 0; a < 3; ++a) if (std::fabs(v[a] - shared[a]) > 1.0e-4f) mixedAxis[a] = true;
            });
            glm::vec3 edit = shared;
            bool touched[3];
            MultiEditResult r = MultiEditVec3Row(f.Name, edit, mixedAxis, touched, f.DragSpeed, f.Min, f.Max, f.Tooltip, pf);
            if (r.activated) beginEdit(std::string("Edit ") + rc.Meta.Name);
            if (r.changed) forEach([&](entt::entity e) {
                glm::vec3& v = *reinterpret_cast<glm::vec3*>(fieldPtr(e));
                for (int a = 0; a < 3; ++a) if (touched[a]) v[a] = edit[a];
            });
            if (r.committed) m_Ed.EndValueEdit(world);
            break;
        }
        case ReflectFieldType::String:
        case ReflectFieldType::Name: {
            std::string shared; bool mixed = false, first = true;
            forEach([&](entt::entity e) {
                const std::string& v = ReflectText(f, fieldPtr(e));
                if (first) { shared = v; first = false; } else if (v != shared) mixed = true;
            });
            PrefabOverrideLabelMulti(world, sel, rc.Meta.Name, ReflectFieldKey(f), f.Name, f.Tooltip);
            // A file path is picked, never typed. One-shot edit like the AssetRef case below.
            if (f.AssetPath) {
                AssetPathPickerOptions opt; // any file, unless the field names its extensions
                opt.Extensions = f.AssetExtensions;
                opt.AllowNone = !mixed;
                if (mixed) opt.NoneLabel = "(multiple values)"; // the preview text; no clear entry while mixed
                opt.Owner = m_Ed.m_Window;
                std::string picked = mixed ? std::string() : shared;
                ImGui::SetNextItemWidth(-FLT_MIN);
                if (AssetPathPicker("##v", picked, opt)) {
                    beginEdit(std::string("Edit ") + rc.Meta.Name);
                    forEach([&](entt::entity e) { SetReflectText(f, fieldPtr(e), picked); });
                    m_Ed.EndValueEdit(world);
                }
                break;
            }
            // #128 — grows with the text (was a 256-byte buffer that cut long values, possibly
            // mid UTF-8 sequence).
            std::string text = mixed ? std::string() : shared;
            bool changed = InputTextString("##v", mixed ? "(multiple values)" : "", text);
            if (ImGui::IsItemActivated()) beginEdit(std::string("Edit ") + rc.Meta.Name);
            if (changed) forEach([&](entt::entity e) { SetReflectText(f, fieldPtr(e), text); });
            if (ImGui::IsItemDeactivatedAfterEdit()) m_Ed.EndValueEdit(world);
            break;
        }
        case ReflectFieldType::AssetRef: {
            std::string shared; bool mixed = false, first = true;
            forEach([&](entt::entity e) {
                const std::string& v = *reinterpret_cast<std::string*>(fieldPtr(e));
                if (first) { shared = v; first = false; } else if (v != shared) mixed = true;
            });
            PrefabOverrideLabelMulti(world, sel, rc.Meta.Name, ReflectFieldKey(f), f.Name, f.Tooltip);
            // Defect #50 — the only missing-reference state anywhere in the Inspector was
            // PrefabInstanceComponent::Missing; an AssetRef pointing at a deleted file rendered
            // identically to one pointing at a present file. Checked once here in the shared
            // renderer so every reflected asset field (Audio Source's Clip today, any future one)
            // gets it for free.
            // Cached (EditorFileStat): this row draws every frame; a deleted file shows within half a second.
            const bool missing = !mixed && !shared.empty() && !EditorFileStat::Exists(std::filesystem::path(shared));
            const std::string preview = mixed ? "\xE2\x80\x94"
                : (shared.empty() ? "(none)"
                   : (missing ? ICON_FA_TRIANGLE_EXCLAMATION "  " : std::string()) +
                     std::filesystem::path(shared).filename().string());
            // #6 item 3 — a "ping" button (jump the Asset Browser to this reference) alongside the
            // existing picker combo, so the combo doesn't have to claim the whole row's width.
            // Only meaningful for a single, resolved, present reference — not mixed/empty/missing.
            const bool canPing = !mixed && !shared.empty() && !missing;
            const float pingW = ImGui::GetFrameHeight();
            ImGui::SetNextItemWidth(-(pingW + ImGui::GetStyle().ItemInnerSpacing.x));
            if (missing) ImGui::PushStyleColor(ImGuiCol_Text, EditorUIPrimitives::DangerColor());
            const bool comboOpen = ImGui::BeginCombo("##v", preview.c_str());
            if (missing) ImGui::PopStyleColor();
            if (missing && ImGui::IsItemHovered())
                EditorUI::SetTooltip("Missing: %s\nThe referenced file no longer exists at this path.", shared.c_str());
            // The AssetKind -> payload-type mapping the Asset Browser's own drag sources use
            // (EditorLayer_AssetBrowser.cpp).
            const char* payloadType = f.AssetKind == ReflectAssetKind::Texture ? "ASSET_TEXTURE_PATH"
                                     : f.AssetKind == ReflectAssetKind::Material ? "ASSET_MATERIAL_PATH"
                                     : f.AssetKind == ReflectAssetKind::Model   ? "ASSET_MODEL_PATH"
                                     : f.AssetKind == ReflectAssetKind::Decal   ? "ASSET_DECAL_PATH"
                                     : nullptr;
            if (payloadType && ImGui::BeginDragDropTarget()) {
                if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload(payloadType)) {
                    std::string path((const char*)p->Data);
                    beginEdit(std::string("Edit ") + rc.Meta.Name);
                    forEach([&](entt::entity e) { *reinterpret_cast<std::string*>(fieldPtr(e)) = path; });
                    m_Ed.EndValueEdit(world);
                }
                ImGui::EndDragDropTarget();
            }
            if (comboOpen) {
                if (ImGui::Selectable("(none)", !mixed && shared.empty())) {
                    beginEdit(std::string("Edit ") + rc.Meta.Name);
                    forEach([&](entt::entity e) { reinterpret_cast<std::string*>(fieldPtr(e))->clear(); });
                    m_Ed.EndValueEdit(world);
                }
                // Built once when the combo opens (only one combo is open at a time), not every frame,
                // and only the visible rows are submitted: Forest lists thousands of textures.
                if (ImGui::IsWindowAppearing()) m_AssetRefChoiceCache = m_Ed.AssetRefChoices(assets, f.AssetKind);
                const std::vector<EditorLayer::AssetRefChoice>& choices = m_AssetRefChoiceCache;
                ImGuiListClipper clipper;
                clipper.Begin((int)choices.size());
                while (clipper.Step())
                    for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
                        const EditorLayer::AssetRefChoice& a = choices[(size_t)i];
                        if (ImGui::Selectable(a.Label.c_str(), !mixed && a.Path == shared)) {
                            beginEdit(std::string("Edit ") + rc.Meta.Name);
                            forEach([&](entt::entity e) { *reinterpret_cast<std::string*>(fieldPtr(e)) = a.Path; });
                            m_Ed.EndValueEdit(world);
                        }
                    }
                ImGui::EndCombo();
            }
            ImGui::SameLine(0.0f, ImGui::GetStyle().ItemInnerSpacing.x);
            ImGui::BeginDisabled(!canPing);
            if (ActionButton(ICON_FA_MAGNIFYING_GLASS_LOCATION,
                             canPing ? "Show in Asset Browser" : "Show in Asset Browser (nothing to show)",
                             false, ImVec2(pingW, 0.0f)) && canPing) {
                m_Ed.m_SelectedAssetKey = shared;
                m_Ed.m_SelectedAssetIsFolder = false;
                m_Ed.NavigateAssetFolder(assets.AssetFolder(shared));
            }
            ImGui::EndDisabled();
            break;
        }
        case ReflectFieldType::Color: {
            glm::vec3 shared(0.0f); bool mixed = false, first = true;
            forEach([&](entt::entity e) {
                glm::vec3 c = *reinterpret_cast<glm::vec3*>(fieldPtr(e));
                if (first) { shared = c; first = false; }
                else for (int a = 0; a < 3; ++a) if (std::fabs(c[a] - shared[a]) > 1.0e-4f) mixed = true;
            });
            PrefabOverrideLabelMulti(world, sel, rc.Meta.Name, ReflectFieldKey(f), f.Name, f.Tooltip);
            glm::vec3 edit = shared;
            bool changed = EditorUI::ColorEditLinear("##v", &edit.x, ImGuiColorEditFlags_DisplayHex);
            if (ImGui::IsItemActivated()) beginEdit(std::string("Edit ") + rc.Meta.Name);
            if (changed) forEach([&](entt::entity e) { *reinterpret_cast<glm::vec3*>(fieldPtr(e)) = edit; });
            if (ImGui::IsItemDeactivatedAfterEdit()) m_Ed.EndValueEdit(world);
            if (mixed) { ImGui::SameLine(); ImGui::TextDisabled("(mixed)"); }
            break;
        }
        case ReflectFieldType::Enum: {
            int shared = -1; bool mixed = false, first = true;
            forEach([&](entt::entity e) {
                int v = *reinterpret_cast<int*>(fieldPtr(e));
                if (first) { shared = v; first = false; } else if (v != shared) mixed = true;
            });
            PrefabOverrideLabelMulti(world, sel, rc.Meta.Name, ReflectFieldKey(f), f.Name, f.Tooltip);
            const char* preview = mixed ? "\xE2\x80\x94"
                : (shared >= 0 && shared < f.EnumCount ? ReflectEnumLabel(f, shared) : "");
            if (ImGui::BeginCombo("##v", preview)) {
                for (int k = 0; k < f.EnumCount; ++k)
                    if (ImGui::Selectable(ReflectEnumLabel(f, k), !mixed && k == shared)) {
                        beginEdit(std::string("Edit ") + rc.Meta.Name);
                        forEach([&](entt::entity e) { *reinterpret_cast<int*>(fieldPtr(e)) = k; });
                        m_Ed.EndValueEdit(world);
                    }
                ImGui::EndCombo();
            }
            break;
        }
    }
    ImGui::EndDisabled();
    if (EditorTestProbeActive()) EditorTestTag((std::string("field:") + rc.Meta.Name + "/" + f.Name).c_str());
    const float rowMaxY = ImGui::GetItemRectMax().y;

    // Variant chips: one-click values under the widget as a segmented strip, the current value lit
    // (none lit when the field holds something else).
    if (enabled && f.Variants && f.VariantCount > 0 &&
        (f.Type == ReflectFieldType::Float || f.Type == ReflectFieldType::Int || f.Type == ReflectFieldType::Enum)) {
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + EditorTheme::PropertyLabelWidth());
        EditorTheme::PushSmall();
        const int count = std::min(f.VariantCount, 16);
        char labels[16][48];
        const char* ptrs[16];
        int current = -1;
        for (int i = 0; i < count; ++i) {
            const float v = f.Variants[i];
            if (f.VariantLabels && f.VariantLabels[i]) std::snprintf(labels[i], sizeof(labels[i]), "%s", f.VariantLabels[i]);
            else if (f.Type == ReflectFieldType::Enum) std::snprintf(labels[i], sizeof(labels[i]), "%s", ReflectEnumLabel(f, (int)std::lround(v)));
            else if (f.Type == ReflectFieldType::Int) std::snprintf(labels[i], sizeof(labels[i]), "%d", (int)std::lround(v));
            else std::snprintf(labels[i], sizeof(labels[i]), f.Format ? f.Format : "%g", v);
            ptrs[i] = labels[i];
            bool all = true;
            for (entt::entity e : sel) all = all && VariantMatches(f, fieldPtr(e), v);
            if (all && current < 0) current = i;
        }
        if (EditorUIPrimitives::Segmented("##variants", &current, ptrs, count) && current >= 0) {
            const float v = f.Variants[current];
            beginEdit(std::string("Edit ") + rc.Meta.Name);
            forEach([&](entt::entity e) { WriteVariant(f, fieldPtr(e), v); });
            m_Ed.EndValueEdit(world);
        }
        EditorTheme::PopFont();
    }

    // Right-click anywhere on the row: Reset to Default (unless a label / widget opened its own
    // menu for that click - the prefab override menu, the colour picker's options).
    if (enabled && rc.DefaultInstance && ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) &&
        ImGui::IsMouseReleased(ImGuiMouseButton_Right) &&
        ImGui::IsMouseHoveringRect(rowMin, ImVec2(rowRight, rowMaxY)) &&
        !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId))
        ImGui::OpenPopup("##fieldCtx");
    if (ImGui::BeginPopup("##fieldCtx")) {
        bool allDefault = true;
        for (entt::entity e : sel) allDefault = allDefault && ReflectFieldIsDefault(rc, f, rc.GetConst(world.Registry, e));
        ImGui::TextDisabled("%s", f.Name);
        if (ImGui::MenuItem(ICON_FA_ROTATE_LEFT "  Reset to Default", nullptr, false, !allDefault)) {
            beginEdit(std::string("Reset ") + f.Name);
            forEach([&](entt::entity e) { ResetReflectFieldToDefault(rc, f, rc.Get(world.Registry, e)); });
            m_Ed.EndValueEdit(world);
        }
        ImGui::EndPopup();
    }
    ImGui::PopID();

    if (f.OnChanged) {
        for (std::size_t i = 0; i < sel.size() && i < before.size(); ++i) {
            const entt::entity e = sel[i];
            if (!world.Registry.valid(e) || !rc.Has(world.Registry, e)) continue;
            void* comp = rc.Get(world.Registry, e);
            if (ReadReflectValue(f, f.Address(comp)) != before[i]) f.OnChanged(world, e, comp);
        }
    }
}
