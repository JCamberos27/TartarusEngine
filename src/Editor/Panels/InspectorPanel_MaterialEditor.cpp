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
#include "Panels/InspectorMaterialEdits.h"

using namespace InspectorWidgets;


// Material slot UI (PR6) — single-select shows a row per submesh; multi-select shows slot 0
// with tri-state "Use Custom Material" handling. The PBR property editor below the slot rows
// is shared by both paths and operates on a vector<Material*> so mixed-value dashes work.
void InspectorPanel::DrawMaterialEditor(World& world, AssetLibrary& assets,
                                     const std::vector<entt::entity>& sel) {
    std::vector<RenderableComponent*> rcs;
    for (entt::entity e : sel) {
        if (!world.Registry.valid(e)) continue;
        auto* rc = world.Registry.try_get<RenderableComponent>(e);
        if (!rc || !rc->ModelRef) { ImGui::TextDisabled("A selected object has no mesh."); return; }
        if (rc->ModelRef->MeshCount() == 0) { ImGui::TextDisabled("A selected mesh failed to load."); return; }
        rcs.push_back(rc);
    }
    if (rcs.empty()) return;

    // mats is filled by whichever branch runs (single-select slot 0 or multi-select) and drawn
    // with DrawMaterialProperties.
    std::vector<Material*> mats;
    std::vector<MaterialAsset*> matAssets; // parallel to mats: the owning assets (#107 Rendering rows)

    // #107 - an editable (embedded) override for submesh `i`, starting as an exact copy of the
    // imported material: every scalar, flag and map, so turning the override on doesn't change
    // how the object looks (only the texture maps used to be copied, so a grey primitive turned
    // white and imported roughness/metallic/emissive were lost).
    auto MakeEmbeddedFromImported = [](RenderableComponent* rc, int i) {
        auto ma = std::make_shared<MaterialAsset>();
        if (i < rc->ModelRef->MeshCount()) ma->Mat = rc->ModelRef->MeshMaterial(i);
        return ma;
    };

    const MaterialEdits sceneEdits{m_Ed, world, nullptr};

    // -------------------------------------------------------------------------
    // Single-select: per-slot rows for every submesh
    // -------------------------------------------------------------------------
    if (rcs.size() == 1) {
        RenderableComponent* rc = rcs[0];
        const int meshCount = rc->ModelRef->MeshCount();

        // Helper: assign a .mat path to slot i, resizing the vector as needed.
        auto AssignSlot = [&](int i, const std::string& matPath) {
            m_Ed.PushUndo(world, "Set Material Slot");
            auto ma = assets.LoadMaterial(matPath);
            if (i >= (int)rc->Materials.size()) rc->Materials.resize(i + 1);
            rc->Materials[i] = ma;
            NoteRenderSettingsChanged();
        };

        for (int i = 0; i < meshCount; ++i) {
            ImGui::PushID(i);

            std::shared_ptr<MaterialAsset> slot =
                (i < (int)rc->Materials.size()) ? rc->Materials[i] : nullptr;

            bool isFileBacked = slot && !slot->Path.empty();
            bool isEmbedded   = slot && slot->Path.empty();
            // #6 Defect #50 — MaterialAsset::Load() now returns a Missing placeholder (Path/Name
            // still set) instead of nullptr for a deleted/corrupt .mat, so a real override isn't
            // silently indistinguishable from "no override was ever set" (see MaterialAsset.h).
            bool missing = slot && slot->Missing;

            // Label
            char slotLabel[16]; snprintf(slotLabel, sizeof(slotLabel), "Slot %d", i);
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(slotLabel);
            ImGui::SameLine();

            // Button label
            std::string btnLabel = isFileBacked
                ? (missing ? ICON_FA_TRIANGLE_EXCLAMATION "  " : std::string())
                    + (slot->Name.empty() ? std::filesystem::path(slot->Path).stem().string() : slot->Name)
                : isEmbedded ? "Embedded" : "(imported)";

            const float iconW  = ImGui::GetFrameHeight() + ImGui::GetStyle().ItemSpacing.x;
            const float saveW  = isEmbedded
                ? (ImGui::CalcTextSize("Save").x + ImGui::GetStyle().FramePadding.x * 2.0f + ImGui::GetStyle().ItemSpacing.x)
                : 0.0f;
            const float clearW = (isFileBacked || isEmbedded) ? iconW : 0.0f;
            const float editW  = slot ? 0.0f : iconW; // #107 - "make editable" on an imported slot
            const float btnW   = -(saveW + clearW + editW + FLT_MIN);

            if (missing) ImGui::PushStyleColor(ImGuiCol_Text, EditorUIPrimitives::DangerColor());
            if (ImGui::Button(btnLabel.c_str(), ImVec2(btnW, 0))) {
                ImGui::OpenPopup("##matPicker");
            }
            {
                std::string path;
                if (MaterialPickerPopup("##matPicker", assets, path)) AssignSlot(i, path);
            }
            if (missing) ImGui::PopStyleColor();
            if (ImGui::IsItemHovered()) {
                if (missing)
                    EditorUI::SetTooltip("Missing: %s\nThe referenced material file no longer exists at this path.\nClick to pick a replacement, or drag one from the Asset Browser.", slot->Path.c_str());
                else
                    EditorUI::SetTooltip("Click to pick a .mat file, or drag one from the Asset Browser.");
            }

            // Drag-drop target on the button
            if (ImGui::BeginDragDropTarget()) {
                if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("ASSET_MATERIAL_PATH")) {
                    AssignSlot(i, std::string((const char*)p->Data));
                }
                ImGui::EndDragDropTarget();
            }

            // #107 - single-select had no way to get an editable material: "Use Custom Material"
            // only existed for multi-select. Creates an embedded copy of the imported material.
            if (!slot) {
                ImGui::SameLine();
                if (ActionButton(ICON_FA_PEN, "Customize - make an editable copy of the imported material", false,
                                 ImVec2(ImGui::GetFrameHeight(), 0.0f))) {
                    m_Ed.PushUndo(world, "Edit Material");
                    if (i >= (int)rc->Materials.size()) rc->Materials.resize(i + 1);
                    rc->Materials[i] = MakeEmbeddedFromImported(rc, i);
                    NoteRenderSettingsChanged();
                }
            }

            // "Save" button — converts embedded → file-backed
            if (isEmbedded) {
                ImGui::SameLine();
                if (EditorUIPrimitives::PrimaryButton("Save")) {
                    std::string path = FileDialog::SaveFile(
                        "Material\0*.mat\0", "mat", m_Ed.m_Window);
                    if (!path.empty()) {
                        // Write a copy first: the slot only becomes file-backed once the file exists
                        // (a failed write used to leave it pointing at a missing .mat).
                        MaterialAsset saved = *slot;
                        saved.Path = path;
                        saved.Name = std::filesystem::path(path).stem().string();
                        saved.SyncTexturePathsFromMat();
                        if (saved.Save()) {
                            m_Ed.PushUndo(world, "Save Material as Asset");
                            *slot = std::move(saved);
                            assets.LoadMaterial(path); // register with the library
                        } else {
                            Log::Error("Couldn't write '" + path + "' - the material stays embedded.");
                        }
                    }
                }
                if (ImGui::IsItemHovered())
                    EditorUI::SetTooltip("Save this embedded material to a .mat file\nso it can be shared across multiple objects.");
            }

            // Clear button — reverts to the imported mesh material
            if (isFileBacked || isEmbedded) {
                ImGui::SameLine();
                if (ActionButton(ICON_FA_XMARK, "Remove override — restore imported material", false,
                                 ImVec2(ImGui::GetFrameHeight(), 0.0f))) {
                    m_Ed.PushUndo(world, "Clear Material Slot");
                    if (i < (int)rc->Materials.size()) rc->Materials[i] = nullptr;
                    NoteRenderSettingsChanged();
                }
            }

            ImGui::PopID();
        }

        // PBR property editor for every embedded slot (#107 - was slot 0 only, so a multi-mesh
        // model's other submeshes could be overridden but never edited).
        for (int i = 0; i < (int)rc->Materials.size() && i < meshCount; ++i) {
            auto& slot = rc->Materials[i];
            if (!slot || !slot->Path.empty()) continue;
            ImGui::Spacing();
            if (meshCount > 1) {
                char header[32]; snprintf(header, sizeof(header), "Slot %d", i);
                EditorUIPrimitives::SectionHeader(header);
            }
            ImGui::PushID(1000 + i);
            mats.clear();
            mats.push_back(&slot->Mat);
            matAssets.assign(1, slot.get());
            std::string shaderSelection;
            if (MaterialShaderDropdown(*slot, shaderSelection, [&] { return ShaderChoices(assets); })) {
                m_Ed.PushUndo(world, "Change Material Shader");
                slot->SetShader(shaderSelection, assets);
            }
            DrawMaterialProperties(assets, mats, matAssets, slot->Shader.get(), sceneEdits);
            ImGui::PopID();
        }

        // #107 - preview of one slot's material; the imported one when the slot has no override.
        if (meshCount > 0) {
            m_MaterialPreviewSlot = std::clamp(m_MaterialPreviewSlot, 0, meshCount - 1);
            const int s = m_MaterialPreviewSlot;
            std::shared_ptr<MaterialAsset> pm = s < (int)rc->Materials.size() ? rc->Materials[s] : nullptr;
            if (!pm || pm->Missing) {
                if (!m_ImportedPreviewMat) m_ImportedPreviewMat = std::make_shared<MaterialAsset>();
                m_ImportedPreviewMat->Mat = rc->ModelRef->MeshMaterial(s);
                pm = m_ImportedPreviewMat;
            }
            DrawMaterialPreview(pm, meshCount);
        }
        return;
    }

    // -------------------------------------------------------------------------
    // Multi-select: slot-0 row + tri-state "Use Custom Material" + PBR fields
    // -------------------------------------------------------------------------
    const int total = (int)rcs.size();
    int nCustom = 0;
    for (RenderableComponent* rc : rcs) if (!rc->Materials.empty() && rc->Materials[0]) nCustom++;

    // Slot 0 row — shows "(mixed)" when the selection has different assets.
    {
        // Collect the distinct slot-0 paths across the selection.
        std::string firstPath;
        bool mixedSlots = false;
        for (int i = 0; i < total; ++i) {
            const std::string& p = (!rcs[i]->Materials.empty() && rcs[i]->Materials[0])
                ? rcs[i]->Materials[0]->Path : std::string();
            if (i == 0) firstPath = p;
            else if (p != firstPath) mixedSlots = true;
        }
        // #6 Defect #50 — only meaningful when every selected object agrees on the same
        // file-backed slot (mixedSlots false, firstPath non-empty); see the single-select branch
        // above for why Missing exists on MaterialAsset at all.
        const bool missing = !mixedSlots && !firstPath.empty()
            && !rcs[0]->Materials.empty() && rcs[0]->Materials[0] && rcs[0]->Materials[0]->Missing;
        std::string btnLabel = mixedSlots ? "\xE2\x80\x94  (mixed)"
            : firstPath.empty() ? (nCustom > 0 ? "Embedded" : "(imported)")
            : (missing ? ICON_FA_TRIANGLE_EXCLAMATION "  " : std::string())
                + std::filesystem::path(firstPath).stem().string();

        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Slot 0");
        ImGui::SameLine();
        const float clearW = nCustom > 0 ? (ImGui::GetFrameHeight() + ImGui::GetStyle().ItemSpacing.x) : 0.0f;
        bool slotAssigned = false;
        if (missing) ImGui::PushStyleColor(ImGuiCol_Text, EditorUIPrimitives::DangerColor());
        if (ImGui::Button(btnLabel.c_str(), ImVec2(-clearW - FLT_MIN, 0))) {
            ImGui::OpenPopup("##matPicker");
        }
        {
            std::string path;
            if (MaterialPickerPopup("##matPicker", assets, path)) {
                m_Ed.PushUndo(world, "Set Material Slot");
                auto ma = assets.LoadMaterial(path);
                for (RenderableComponent* rc : rcs) {
                    if (rc->Materials.empty()) rc->Materials.push_back(ma);
                    else rc->Materials[0] = ma;
                    NoteRenderSettingsChanged();
                }
                slotAssigned = true; // the PBR editor below isn't drawn this frame
            }
        }
        if (missing) ImGui::PopStyleColor();
        if (missing && ImGui::IsItemHovered())
            EditorUI::SetTooltip("Missing: %s\nThe referenced material file no longer exists at this path.\nClick to pick a replacement, or drag one from the Asset Browser.", firstPath.c_str());
        if (ImGui::BeginDragDropTarget()) {
            if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("ASSET_MATERIAL_PATH")) {
                std::string path((const char*)p->Data);
                m_Ed.PushUndo(world, "Set Material Slot");
                auto ma = assets.LoadMaterial(path);
                for (RenderableComponent* rc : rcs) {
                    if (rc->Materials.empty()) rc->Materials.push_back(ma);
                    else rc->Materials[0] = ma;
                    NoteRenderSettingsChanged();
                }
                slotAssigned = true;
            }
            ImGui::EndDragDropTarget();
        }
        if (slotAssigned) return; // every ImGui scope opened above is closed by now
        if (nCustom > 0) {
            ImGui::SameLine();
            if (ActionButton(ICON_FA_XMARK, "Remove material override from all selected", false,
                             ImVec2(ImGui::GetFrameHeight(), 0.0f))) {
                m_Ed.PushUndo(world, "Clear Material Slot");
                for (RenderableComponent* rc : rcs)
                    if (!rc->Materials.empty()) rc->Materials[0] = nullptr;
                NoteRenderSettingsChanged();
                nCustom = 0;
            }
        }
    }

    // "Use Custom Material" checkbox — creates embedded slot-0 for entities that lack one.
    bool customMixed = nCustom != 0 && nCustom != total;
    {
        bool value = nCustom > 0;
        if (customMixed) ImGui::PushItemFlag(ImGuiItemFlags_MixedValue, true);
        bool clicked = EditorUIPrimitives::Checkbox("Use Custom Material", &value);
        if (customMixed) ImGui::PopItemFlag();
        if (clicked) {
            bool enable = customMixed ? true : value;
            m_Ed.PushUndo(world, "Edit Material");
            for (RenderableComponent* rc : rcs) {
                bool hasCustom = !rc->Materials.empty() && rc->Materials[0];
                if (enable && !hasCustom) {
                    auto ma = MakeEmbeddedFromImported(rc, 0);
                    if (rc->Materials.empty()) rc->Materials.push_back(ma);
                    else rc->Materials[0] = ma;
                    NoteRenderSettingsChanged();
                } else if (!enable) {
                    if (!rc->Materials.empty()) rc->Materials[0] = nullptr;
                    NoteRenderSettingsChanged();
                }
            }
            nCustom = enable ? total : 0;
        }
    }
    if (ImGui::IsItemHovered())
        EditorUI::SetTooltip("Override every selected object with one editable PBR material.\n"
                             "Unchecking restores each object's imported / default material.");

    // Only show PBR fields when all selected objects have an embedded slot-0 material.
    bool allEmbedded = (nCustom == total);
    for (RenderableComponent* rc : rcs)
        if (!rc->Materials.empty() && rc->Materials[0] && !rc->Materials[0]->Path.empty())
            allEmbedded = false;

    if (!allEmbedded) {
        ImGui::TextDisabled(nCustom == 0
            ? "Using imported / default materials.\nEnable a custom material to edit shared PBR properties."
            : "Only some selected objects use a custom material.\nEnable it on all of them to edit shared properties here.");
        return;
    }

    for (RenderableComponent* rc : rcs) {
        mats.push_back(&rc->Materials[0]->Mat);
        matAssets.push_back(rc->Materials[0].get());
    }
    bool mixedShaders = false;
    for (const auto* material : matAssets)
        if (material->ShaderPath != matAssets.front()->ShaderPath) mixedShaders = true;
    std::string shaderSelection;
    if (MaterialShaderDropdown(*matAssets.front(), shaderSelection, [&] { return ShaderChoices(assets); }, mixedShaders)) {
        m_Ed.PushUndo(world, "Change Material Shader");
        for (auto* material : matAssets) material->SetShader(shaderSelection, assets);
        mixedShaders = false;
    }
    DrawMaterialProperties(assets, mats, matAssets, mixedShaders ? nullptr : matAssets.front()->Shader.get(), sceneEdits);
}
