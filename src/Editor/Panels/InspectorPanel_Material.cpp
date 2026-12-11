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


// Standalone material-asset editor: shown when a .mat file is selected directly in the Asset
// Browser (no scene entity involved). Previously a bare .mat fell through to
// DrawAssetImportInspector's generic "no import settings" message — a material could only be
// edited once assigned to an object's slot, and even then only while "Embedded" (unsaved). This
// lets a shared material be authored on its own, the same way Unity lets you click a .mat asset
// and edit it directly. Every change saves straight to the .mat file; asset edits aren't part of
// scene Undo/Redo, the same as a rename or a texture re-import elsewhere in the Asset Browser.
void InspectorPanel::DrawMaterialAssetEditor(World& world, AssetLibrary& assets, const std::string& matPath) {
    auto ma = assets.LoadMaterial(matPath);
    if (!ma) {
        ImGui::TextWrapped("Failed to load this material file.");
        return;
    }

    EditorUIPrimitives::SectionHeader(assets.DisplayName(matPath).c_str());
    ImGui::TextDisabled("%s", matPath.c_str());
    ImGui::Spacing();

    // A file that is gone or isn't valid JSON loads as a Missing placeholder (Standard defaults, no
    // shader). Showing its fields would look like a "Default Lit" material, and any edit would save
    // those defaults over the file, so say what is wrong instead.
    if (ma->Missing) {
        ImGui::PushStyleColor(ImGuiCol_Text, EditorUIPrimitives::WarningColor());
        ImGui::TextWrapped(ICON_FA_TRIANGLE_EXCLAMATION "  This material file is missing or isn't valid JSON, so it can't be "
                           "edited here. Fix or replace the file; it reloads when it changes on disk.");
        ImGui::PopStyleColor();
        return;
    }

    DrawMaterialAssetFields(world, assets, ma, matPath);
    DrawMaterialPreview(ma); // #107
}

// #107 - the material preview section. The render is cached in m_MaterialPreviewTex and redone
// only when the material's content, the shape, the orbit or the size changes, so an idle
// Inspector costs nothing.
void InspectorPanel::DrawMaterialPreview(const std::shared_ptr<MaterialAsset>& ma, int slotCount) {
    if (!ma) return;
    ImGui::Spacing();
    ImGui::SetNextItemOpen(m_MaterialPreviewOpen, ImGuiCond_Always);
    m_MaterialPreviewOpen = EditorUIPrimitives::Foldout("Preview##materialPreview");
    if (!m_MaterialPreviewOpen) { m_MaterialPreviewDragging = false; return; }

    using Shape = MaterialPreviewRenderer::Shape;
    ImGui::PushID("materialPreview");
    if (slotCount > 1) { // which of the object's material slots to show
        char label[24];
        snprintf(label, sizeof(label), "Slot %d", m_MaterialPreviewSlot);
        ImGui::SetNextItemWidth(ImGui::CalcTextSize("Slot 000").x + ImGui::GetFrameHeight() * 2.0f);
        if (ImGui::BeginCombo("##previewSlot", label)) {
            for (int i = 0; i < slotCount; ++i) {
                snprintf(label, sizeof(label), "Slot %d", i);
                if (ImGui::Selectable(label, i == m_MaterialPreviewSlot)) m_MaterialPreviewSlot = i;
            }
            ImGui::EndCombo();
        }
        ImGui::SameLine();
    }
    {
        static const char* kShapeLabels[(int)Shape::Count] = {};
        if (!kShapeLabels[0]) {
            for (int i = 0; i < (int)Shape::Count; ++i) {
                kShapeLabels[i] = MaterialPreviewRenderer::ShapeName((Shape)i);
            }
        }
        int shape = (int)m_MaterialPreviewShape;
        EditorUIPrimitives::Segmented("##materialPreviewShapes", &shape, kShapeLabels, (int)Shape::Count);
        m_MaterialPreviewShape = (Shape)shape;
    }

    const float avail = ImGui::GetContentRegionAvail().x;
    const float side = std::floor(std::clamp(avail, 64.0f, 320.0f * m_Ed.m_UIScale));
    const int px = std::max(64, (int)(side * 2.0f)); // 2x for a crisp image
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, (avail - side) * 0.5f));

    std::uint64_t key = MaterialPreviewRenderer::ContentKey(*ma);
    auto mix = [&key](const void* p, std::size_t n) {
        const unsigned char* b = static_cast<const unsigned char*>(p);
        for (std::size_t i = 0; i < n; ++i) { key ^= b[i]; key *= 1099511628211ull; }
    };
    const int shape = (int)m_MaterialPreviewShape;
    const void* who = ma.get();
    mix(&shape, sizeof(shape));
    mix(&m_MaterialPreviewYaw, sizeof(float));
    mix(&m_MaterialPreviewPitch, sizeof(float));
    mix(&px, sizeof(px));
    mix(&who, sizeof(who));
    if (key != m_MaterialPreviewRenderedKey || !m_MaterialPreviewTex) {
        m_MaterialPreviewTex = m_MaterialPreview.Render(ma, m_MaterialPreviewShape,
            m_MaterialPreviewYaw, m_MaterialPreviewPitch, px, px);
        m_MaterialPreviewRenderedKey = key;
    }
    if (m_MaterialPreviewTex) {
        ImGui::Image((ImTextureID)(intptr_t)m_MaterialPreviewTex, ImVec2(side, side), ImVec2(0, 1), ImVec2(1, 0));
        // Same press/drag tracking as the model preview: an Image never goes "active".
        const bool hovered = ImGui::IsItemHovered();
        if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) m_MaterialPreviewDragging = true;
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) m_MaterialPreviewDragging = false;
        if (m_MaterialPreviewDragging) {
            const ImVec2 d = ImGui::GetIO().MouseDelta;
            m_MaterialPreviewYaw += d.x * 0.01f; // same feel as the model preview
            m_MaterialPreviewPitch = std::clamp(m_MaterialPreviewPitch - d.y * 0.01f, -1.45f, 1.45f);
        }
        if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
            m_MaterialPreviewYaw = 0.5f;
            m_MaterialPreviewPitch = 0.3f;
        }
        if (hovered && !m_MaterialPreviewDragging) EditorUI::SetTooltip("Drag to orbit, double-click to reset the view");
    } else {
        ImGui::TextDisabled("Preview unavailable - see Console.");
    }
    ImGui::Spacing(); // breathing room under the image at the bottom of the scroll range
    ImGui::PopID();
}

// The advanced lobes a material has switched on that `sa` doesn't show (Standard.shader hides
// them all), e.g. "Anisotropy, Subsurface". They still render - the variant follows the values - so the
// Inspector says so rather than leaving an unexplained gloss nobody can find the slider for.
static std::string HiddenActiveLobes(const Material& m, const ShaderAsset& sa) {
    auto hidden = [&](const char* name) {
        for (const ShaderProperty& p : sa.Properties())
            if (p.Name == name) return p.Hidden;
        return true;
    };
    std::string out;
    auto add = [&](bool on, const char* prop, const char* label) {
        if (on && hidden(prop)) out += (out.empty() ? "" : ", ") + std::string(label);
    };
    add(m.Anisotropy != 0.0f, "_Anisotropy", "Anisotropy");
    add(m.SubsurfaceEnabled, "_SubsurfaceColor", "Subsurface");
    return out;
}

static void DrawHiddenLobesNote(const Material& m, const ShaderAsset& sa) {
    const std::string lobes = HiddenActiveLobes(m, sa);
    if (lobes.empty()) return;
    ImGui::Spacing();
    ImGui::PushStyleColor(ImGuiCol_Text, EditorUIPrimitives::WarningColor());
    ImGui::TextWrapped(ICON_FA_CIRCLE_INFO "  Also uses %s, which this shader doesn't show.", lobes.c_str());
    ImGui::PopStyleColor();
}

static std::string MaterialShaderLabel(const std::string& reference) {
    const std::string name = std::filesystem::path(reference).stem().string();
    if (reference.empty() || name == "Standard") return "Default Lit";
    return name;
}

// Selection only: the caller stages its own scene/asset undo before applying the result.
std::vector<std::string> InspectorPanel::ShaderChoices(AssetLibrary& assets) {
    std::vector<std::string> out = {"engine://Standard.shader"};
    auto add = [&](std::string ref) {
        if (std::find(out.begin(), out.end(), ref) == out.end()) out.push_back(std::move(ref));
    };
    const std::string engineDir = ShaderLibrary::Dir();
    auto walk = [&](const std::string& dir, bool engine) {
        std::error_code ec;
        for (std::filesystem::recursive_directory_iterator it(std::filesystem::u8path(dir), std::filesystem::directory_options::skip_permission_denied, ec), end;
             !ec && it != end; it.increment(ec)) {
            if (!it->is_regular_file(ec) || it->path().extension() != ".shader") continue;
            add(engine ? "engine://" + std::filesystem::relative(it->path(), dir).generic_string() : ProjectPaths::Relativize(it->path().string()));
        }
    };
    walk(engineDir, true); // the engine's own folder: a few files
    m_Ed.RefreshProjectAssetIndexIfNeeded(assets);
    if (m_Ed.m_ProjectAssetIndex.files.empty()) { // no scan has landed yet
        walk(ProjectPaths::Resolve("shaders"), false);
        walk(ProjectPaths::Resolve("assets"), false);
        return out;
    }
    for (const auto& f : m_Ed.m_ProjectAssetIndex.files) {
        if (f.Kind != AssetGridCell::Kind::Shader) continue;
        std::string ref = ProjectPaths::Relativize(f.Path);
        if (ref.rfind("shaders/", 0) == 0 || ref.rfind("assets/", 0) == 0) add(std::move(ref)); // the folders the walk covered
    }
    return out;
}

bool InspectorWidgets::MaterialShaderDropdown(const MaterialAsset& material, std::string& selected,
                                              const std::function<std::vector<std::string>()>& listShaders, bool mixed) {
    PropertyLabel("Shader");
    ImGui::SetNextItemWidth(-FLT_MIN);
    bool changed = false;
    if (ImGui::BeginCombo("##materialShader", mixed ? "(mixed)" : MaterialShaderLabel(material.ShaderPath).c_str())) {
        // The shader list, worked out when the list opens (EditorLayer::ShaderChoices).
        static std::vector<std::string> s_Found;
        if (ImGui::IsWindowAppearing() || s_Found.empty()) s_Found = listShaders();
        const bool listed = material.ShaderPath.empty() || std::find(s_Found.begin(), s_Found.end(), material.ShaderPath) != s_Found.end();
        for (size_t i = 0, n = s_Found.size() + (listed ? 0 : 1); i < n; ++i) {
            const std::string& ref = i < s_Found.size() ? s_Found[i] : material.ShaderPath;
            ImGui::PushID(ref.c_str());
            const bool active = material.ShaderPath == ref || (material.ShaderPath.empty() && ref == "engine://Standard.shader");
            if (ImGui::Selectable(MaterialShaderLabel(ref).c_str(), active)) { selected = ref; changed = true; }
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    return changed;
}

void InspectorPanel::DrawMaterialAssetFields(World& world, AssetLibrary& assets, const std::shared_ptr<MaterialAsset>& ma,
                                          const std::string& matPath) {
    Material& mat = ma->Mat;

    // Mirrors the embedded -> file-backed "Save" button in DrawMaterialEditor: the parallel path
    // strings (what Save() actually writes) have to be re-synced from the live texture pointers
    // before every write, since editing here mutates Mat's shared_ptr slots directly.
    auto save = [&]() {
        // #107 — the file still holds the pre-edit contents here (edits only hit disk on
        // commit), so it's the undo state. Recorded only when the save actually changed it.
        std::string before = m_Ed.ReadTextFile(matPath);
        ma->SyncTexturePathsFromMat();
        if (!ma->Save()) Log::Error("Couldn't save material '" + matPath + "' - the edit stays in memory only.");
        if (m_Ed.ReadTextFile(matPath) != before)
            m_Ed.PushAssetUndo(world, matPath, std::move(before), "Edit " + std::filesystem::path(matPath).stem().string());
    };

    std::string shaderSelection;
    if (MaterialShaderDropdown(*ma, shaderSelection, [&] { return ShaderChoices(assets); }) && ma->SetShader(shaderSelection, assets)) save();
    // (.mat asset edits save to disk; they aren't scene undo steps.)
    DrawMaterialProperties(assets, {&mat}, {ma.get()}, ma->Shader.get(), MaterialEdits{m_Ed, world, save});
}

// The property rows for one or more materials: the shader's own Properties() when it has a linked
// ShaderAsset, else the fixed PBR set. Several materials show "(mixed)" where they differ and an
// edit applies to all of them.
void InspectorPanel::DrawMaterialProperties(AssetLibrary& assets, const std::vector<Material*>& mats,
                                         const std::vector<MaterialAsset*>& matAssets, const ShaderAsset* shader,
                                         const MaterialEdits& edits) {
    if (mats.empty()) return;
    const bool assetFile = (bool)edits.Save;
    if (shader) { DrawShaderPropertyRows(assets, mats, *shader, edits); return; }

    auto vec3Shared = [&](glm::vec3 Material::* field, glm::vec3& shared) {
        shared = mats[0]->*field;
        bool mixed = false;
        for (Material* mm : mats)
            for (int a = 0; a < 3; ++a)
                if (std::fabs((mm->*field)[a] - shared[a]) > 1.0e-4f) mixed = true;
        return mixed;
    };
    auto floatShared = [&](float Material::* field, float& shared) {
        shared = mats[0]->*field;
        bool mixed = false;
        for (Material* mm : mats) if (std::fabs(mm->*field - shared) > 1.0e-4f) mixed = true;
        return mixed;
    };

    auto colorRow = [&](const char* label, glm::vec3 Material::* field, const char* tip) {
        glm::vec3 shared; bool mixed = vec3Shared(field, shared);
        PropertyLabel(label, tip);
        if (mixed) {
            float w = ImGui::GetContentRegionAvail().x -
                      ImGui::CalcTextSize(" (mixed)").x - ImGui::GetStyle().ItemSpacing.x;
            ImGui::SetNextItemWidth(w > 40.0f * m_Ed.m_UIScale ? w : 40.0f * m_Ed.m_UIScale);
        }
        glm::vec3 edit = shared;
        ImGui::PushID(label);
        bool changed = EditorUI::ColorEditLinear("##c", &edit.x, ImGuiColorEditFlags_DisplayHex);
        if (ImGui::IsItemActivated()) edits.Begin();
        if (changed) for (Material* mm : mats) mm->*field = edit;
        if (ImGui::IsItemDeactivatedAfterEdit()) edits.Commit();
        if (mixed) { ImGui::SameLine(); ImGui::TextDisabled("(mixed)"); }
        ImGui::PopID();
    };
    // invert: shown as lo + hi - value (Smoothness over the stored Roughness).
    auto scalarRow = [&](const char* label, float Material::* field, float lo, float hi, const char* tip,
                         bool invert = false) {
        float shared; bool mixed = floatShared(field, shared);
        float edit = invert ? lo + hi - shared : shared;
        PropertyLabel(label, tip);
        ImGui::PushID(label);
        // EditorUI::SliderFloat's out-params combine the track's and the number box's own
        // activated/deactivated signal — a plain IsItemActivated()/IsItemDeactivatedAfterEdit()
        // called after it only ever sees the trailing box, silently missing every track drag.
        bool activated = false, committed = false;
        bool changed = EditorUI::SliderFloat("##ms", &edit, lo, hi, mixed ? "\xE2\x80\x94" : "%.3f",
                                             0, &activated, &committed);
        if (activated) edits.Begin();
        if (changed && std::isfinite(edit)) for (Material* mm : mats) mm->*field = invert ? lo + hi - edit : edit;
        if (committed) edits.Commit();
        ImGui::PopID();
    };

    colorRow("Base Color", &Material::BaseColor,
             assetFile ? "Surface tint, multiplied with the Albedo map."
                       : "Surface tint, multiplied with the Albedo map. Applied to every selected material.");
    scalarRow("Metallic", &Material::Metallic, 0.0f, 1.0f,
              "0 = non-metal, 1 = pure metal. With a Metallic map, scales it (1 = the map as-is).");
    scalarRow("Smoothness", &Material::Roughness, 0.0f, 0.96f,
              "0 = rough and matte, 1 = mirror-smooth (Unity's Smoothness; stored as Roughness = 1 - Smoothness).\n"
              "With a Roughness map, the map is scaled by 1 - Smoothness.", /*invert=*/true);
    colorRow("Emissive Color", &Material::EmissiveColor,
             "Color this surface glows, independent of scene lighting.");
    scalarRow("Emissive Strength", &Material::EmissiveStrength, 0.0f, 10.0f,
              "Brightness multiplier for the Emissive Color / map.");

    EditorUIPrimitives::SectionHeader("Texture Maps");

    auto mapRow = [&](const char* label, std::shared_ptr<Texture> Material::* texSlot, const char* help) {
        ImGui::PushID(label);
        PropertyLabel(label);

        Texture* first = (mats[0]->*texSlot).get();
        bool mixed = false, anySet = false;
        for (Material* mm : mats) {
            Texture* t = (mm->*texSlot).get();
            if (t) anySet = true;
            if (t != first) mixed = true;
        }
        // #6 Defect #50 — Texture::UploadFromFile tracks a failed load itself (m_ID stays 0), so
        // IsValid() is the "did this actually load" signal: a failed load still returns a real,
        // non-null Texture. Only meaningful when every material agrees on the same texture (!mixed).
        const bool missing = !mixed && first && !first->IsValid();
        std::string preview = mixed ? std::string("\xE2\x80\x94  (mixed)")
            : first ? (missing ? ICON_FA_TRIANGLE_EXCLAMATION "  " : std::string())
                      + std::filesystem::path(first->Path()).filename().string()
                    : std::string("(none)");
        float clearReserve = anySet ? (ImGui::GetFrameHeight() + ImGui::GetStyle().ItemSpacing.x) : 0.0f;
        if (missing) ImGui::PushStyleColor(ImGuiCol_Text, EditorUIPrimitives::DangerColor());
        if (ImGui::Button(preview.c_str(), ImVec2(anySet ? -clearReserve : -FLT_MIN, 0.0f))) {
            ImGui::OpenPopup("##texPicker");
        }
        auto assign = [&](const std::string& path) {
            edits.Instant(std::string("Set ") + label + " Map", [&] {
                auto tex = LoadTextureForSlot(assets, path, texSlot); // a normal / data map stays linear
                for (Material* mm : mats) { mm->*texSlot = tex; DefaultEmissiveTint(*mm, texSlot); }
            });
        };
        {
            std::string path;
            if (TexturePickerPopup("##texPicker", assets, path)) assign(path);
        }
        if (missing) ImGui::PopStyleColor();
        if (ImGui::IsItemHovered()) {
            if (missing) {
                EditorUI::SetTooltip("Missing: %s\nThe referenced texture file no longer exists at this path (or failed to load).\nClick to pick a replacement, or drag one from the Asset Browser.",
                    first->Path().c_str());
            } else if (!mixed && first) {
                ImGui::BeginTooltip();
                ImGui::Image((ImTextureID)(intptr_t)first->GLHandle(), ImVec2(96.0f * m_Ed.m_UIScale, 96.0f * m_Ed.m_UIScale)); // #37
                ImGui::TextUnformatted(first->Path().c_str());
                ImGui::EndTooltip();
            } else {
                EditorUI::SetTooltip(assetFile ? "Click to import an image, or drag one from the Asset Browser."
                                               : "Click to import an image, or drag one from the Asset Browser.\n"
                                                 "Assigned to every selected material.");
            }
        }
        if (ImGui::BeginDragDropTarget()) {
            if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("ASSET_TEXTURE_PATH"))
                assign(std::string((const char*)payload->Data));
            ImGui::EndDragDropTarget();
        }
        if (anySet) {
            ImGui::SameLine();
            if (ActionButton(ICON_FA_XMARK, assetFile ? "Clear" : "Clear on all", false, ImVec2(ImGui::GetFrameHeight(), 0.0f)))
                edits.Instant(std::string("Clear ") + label + " Map", [&] { for (Material* mm : mats) mm->*texSlot = nullptr; });
        }
        if (help) EditorUI::HelpMarker(help);
        ImGui::PopID();
    };

    mapRow("Albedo",    &Material::AlbedoMap,    "The base color texture (diffuse / base color map).");
    mapRow("Normal",    &Material::NormalMap,    "Fine surface detail (bumps, grooves) without extra geometry.");
    mapRow("Metallic",  &Material::MetallicMap,  "Grayscale: white = metal. Multiplied by the Metallic value above.");
    mapRow("Roughness", &Material::RoughnessMap, "Grayscale: white = rough, black = smooth. Scaled by 1 - Smoothness.");
    mapRow("AO",        &Material::AOMap,        "Ambient occlusion - darkens crevices and contact points.");
    mapRow("Emissive",  &Material::EmissiveMap,  "Texture for glowing areas, tinted by Emissive Color.");
    mapRow("Height",    &Material::HeightMap,    "Grayscale height (white = high) for parallax occlusion mapping."); // #102
    mapRow("Detail Albedo", &Material::DetailAlbedoMap, "x2 detail: 50% grey leaves the colour unchanged.");
    mapRow("Detail Normal", &Material::DetailNormalMap, "Fine surface detail blended on top of the Normal map.");
    for (SurfaceEdit se : {DrawSurfaceOptionRows(mats), DrawRenderModeRows(matAssets)}) { // #107
        if (se.activated) edits.Begin();
        se.Apply(); // after the snapshot, so one-click edits are undoable
        if (se.committed) edits.Commit();
    }
}

// Data-driven rows for materials with a linked ShaderAsset: its Properties() minus the Hidden
// ones, one control per ShaderPropType. Visually equivalent to the fixed PBR rows for Standard.shader.
void InspectorPanel::DrawShaderPropertyRows(AssetLibrary& assets, const std::vector<Material*>& mats,
                                         const ShaderAsset& sa, const MaterialEdits& edits) {
    const auto& props = sa.Properties();
    bool inTexSection = false;
    for (const ShaderProperty& prop : props) {
        if (prop.Hidden) continue;
        ImGui::PushID(prop.Name.c_str());
        const char* label = prop.DisplayName.c_str();
        const char* tip = prop.Tooltip.empty() ? nullptr : prop.Tooltip.c_str(); // [Tooltip(...)]
        if (!prop.Header.empty()) { EditorUIPrimitives::SectionHeader(prop.Header.c_str()); inTexSection = true; } // [Header(...)]

        if (prop.Type == ShaderPropType::Texture2D && !inTexSection) {
            EditorUIPrimitives::SectionHeader("Texture Maps");
            inTexSection = true;
        }

        switch (prop.Type) {
        case ShaderPropType::Color: {
            glm::vec3 shared = MaterialAsset::GetAuthoredColor(*mats[0], prop.Name);
            bool mixed = false;
            for (Material* mm : mats) {
                glm::vec3 v = MaterialAsset::GetAuthoredColor(*mm, prop.Name);
                for (int a = 0; a < 3; ++a)
                    if (std::fabs(v[a] - shared[a]) > 1.0e-4f) mixed = true;
            }
            glm::vec3 edit = shared;
            PropertyLabel(label, tip);
            bool changed, activated, committed;
            if (prop.HDR) {
                changed = HdrColorEdit(&edit.x, activated, committed);
            } else {
                changed = EditorUI::ColorEditLinear("##c", &edit.x, ImGuiColorEditFlags_DisplayHex);
                activated = ImGui::IsItemActivated();
                committed = ImGui::IsItemDeactivatedAfterEdit();
            }
            if (activated) edits.Begin();
            if (changed) for (Material* mm : mats) MaterialAsset::SetColor(*mm, prop.Name, edit);
            if (committed) edits.Commit();
            if (mixed) { ImGui::SameLine(); ImGui::TextDisabled("(mixed)"); }
            break;
        }
        case ShaderPropType::Int: {
            const int shared = MaterialAsset::GetInt(*mats[0], prop.Name);
            PropertyLabel(label, tip);
            if (prop.Toggle) {
                bool on = shared != 0;
                if (EditorUIPrimitives::Checkbox("##t", &on))
                    edits.Instant(std::string("Edit ") + label, [&] { for (Material* mm : mats) MaterialAsset::SetInt(*mm, prop.Name, on ? 1 : 0); });
            } else {
                int edit = shared;
                ImGui::SetNextItemWidth(-FLT_MIN);
                const bool changed = ImGui::DragInt("##i", &edit);
                if (ImGui::IsItemActivated()) edits.Begin();
                if (changed) for (Material* mm : mats) MaterialAsset::SetInt(*mm, prop.Name, edit);
                if (ImGui::IsItemDeactivatedAfterEdit()) edits.Commit();
            }
            break;
        }
        case ShaderPropType::Vec2: case ShaderPropType::Vec3: case ShaderPropType::Vec4: {
            glm::vec4 edit = MaterialAsset::GetVec(*mats[0], prop.Name);
            const int n = prop.Type == ShaderPropType::Vec2 ? 2 : prop.Type == ShaderPropType::Vec3 ? 3 : 4;
            PropertyLabel(label, tip);
            ImGui::SetNextItemWidth(-FLT_MIN);
            const bool changed = ImGui::DragScalarN("##v", ImGuiDataType_Float, &edit.x, n, 0.01f);
            if (ImGui::IsItemActivated()) edits.Begin();
            if (changed) for (Material* mm : mats) MaterialAsset::SetVec(*mm, prop.Name, edit);
            if (ImGui::IsItemDeactivatedAfterEdit()) edits.Commit();
            break;
        }
        case ShaderPropType::Float: {
            float shared = MaterialAsset::GetFloat(*mats[0], prop.Name);
            bool mixed = false;
            for (Material* mm : mats)
                if (std::fabs(MaterialAsset::GetFloat(*mm, prop.Name) - shared) > 1.0e-4f) mixed = true;
            float edit = shared;
            PropertyLabel(label, tip);
            if (prop.Toggle) { // [Toggle]: 0 / 1
                bool on = shared != 0.0f;
                if (EditorUIPrimitives::Checkbox(mixed ? "##t-mixed" : "##t", &on))
                    edits.Instant(std::string("Edit ") + label, [&] { for (Material* mm : mats) MaterialAsset::SetFloat(*mm, prop.Name, on ? 1.0f : 0.0f); });
                break;
            }
            // EditorUI::SliderFloat's out-params are needed here, not a bare IsItemActivated() /
            // IsItemDeactivatedAfterEdit(), or dragging the track (vs. typing in its trailing number
            // box) would silently skip the edit.
            bool activated = false, committed = false;
            // #106 — the shader's Range(min,max) limits (the default used to be the slider minimum);
            // a plain Float gets an unbounded drag field.
            bool changed = false;
            if (prop.HasRange) {
                const bool inv = prop.Invert; // [Invert]: e.g. _Roughness shown as Smoothness
                if (inv) edit = prop.RangeMin + prop.RangeMax - edit;
                changed = EditorUI::SliderFloat("##f", &edit, prop.RangeMin, prop.RangeMax,
                                                mixed ? "\xE2\x80\x94" : "%.3f",
                                                0, &activated, &committed);
                if (inv) edit = prop.RangeMin + prop.RangeMax - edit;
            } else {
                ImGui::SetNextItemWidth(-FLT_MIN);
                changed = ImGui::DragFloat("##f", &edit, 0.01f, 0.0f, 0.0f, mixed ? "\xE2\x80\x94" : "%.3f");
                activated = ImGui::IsItemActivated();
                committed = ImGui::IsItemDeactivatedAfterEdit();
            }
            if (activated) edits.Begin();
            if (changed && std::isfinite(edit))
                for (Material* mm : mats) MaterialAsset::SetFloat(*mm, prop.Name, edit);
            if (committed) edits.Commit();
            break;
        }
        case ShaderPropType::Bool: {
            bool edit = MaterialAsset::GetBool(*mats[0], prop.Name);
            PropertyLabel(label, tip);
            if (EditorUIPrimitives::Checkbox("##b", &edit))
                edits.Instant(std::string("Edit ") + label, [&] { for (Material* mm : mats) MaterialAsset::SetBool(*mm, prop.Name, edit); });
            break;
        }
        case ShaderPropType::Texture2D: {
            // Texture picker row — same drag-drop / file-dialog pattern as the PBR map rows.
            Texture* first = MaterialAsset::GetTexture(*mats[0], prop.Name).get();
            bool mixed = false, anySet = false;
            for (Material* mm : mats) {
                Texture* t = MaterialAsset::GetTexture(*mm, prop.Name).get();
                if (t) anySet = true;
                if (t != first) mixed = true;
            }
            // #6 Defect #50 — same Texture::IsValid() check as the PBR map rows.
            const bool missing = !mixed && first && !first->IsValid();
            std::string preview = mixed ? std::string("\xE2\x80\x94  (mixed)")
                : first ? (missing ? ICON_FA_TRIANGLE_EXCLAMATION "  " : std::string())
                          + std::filesystem::path(first->Path()).filename().string()
                        : std::string("(none)");
            PropertyLabel(label, tip);
            float clearReserve = anySet ? (ImGui::GetFrameHeight() + ImGui::GetStyle().ItemSpacing.x) : 0.0f;
            if (missing) ImGui::PushStyleColor(ImGuiCol_Text, EditorUIPrimitives::DangerColor());
            if (ImGui::Button(preview.c_str(), ImVec2(anySet ? -clearReserve : -FLT_MIN, 0.0f))) {
                ImGui::OpenPopup("##texPicker");
            }
            auto assign = [&](const std::string& path) {
                edits.Instant(std::string("Set ") + label, [&] {
                    auto tex = LoadTextureForShaderProp(assets, path, prop);
                    for (Material* mm : mats) { MaterialAsset::SetTexture(*mm, prop.Name, tex); MaterialAsset::DefaultFactorsForNewMap(*mm, prop.Name); } // #102
                });
            };
            {
                std::string path;
                if (TexturePickerPopup("##texPicker", assets, path)) assign(path);
            }
            if (missing) ImGui::PopStyleColor();
            if (missing && ImGui::IsItemHovered())
                EditorUI::SetTooltip("Missing: %s\nThe referenced texture file no longer exists at this path (or failed to load).\nClick to pick a replacement, or drag one from the Asset Browser.",
                    first->Path().c_str());
            if (ImGui::BeginDragDropTarget()) {
                if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("ASSET_TEXTURE_PATH"))
                    assign(std::string((const char*)p->Data));
                ImGui::EndDragDropTarget();
            }
            if (anySet) {
                ImGui::SameLine();
                if (ActionButton(ICON_FA_XMARK, edits.Save ? "Clear" : "Clear on all", false,
                                 ImVec2(ImGui::GetFrameHeight(), 0.0f)))
                    edits.Instant(std::string("Clear ") + label, [&] { for (Material* mm : mats) MaterialAsset::SetTexture(*mm, prop.Name, nullptr); });
            }
            break;
        }
        default:
            break;
        }
        ImGui::PopID();
    }

    DrawHiddenLobesNote(*mats[0], sa);
    // #354: two variant opt-ins that aren't shader Properties() — subsurface and reflection
    // probes have no natural "off" scalar, so a bool drives their keyword.
    EditorUIPrimitives::SectionHeader("Variant Options");
    const bool showsSubsurface = std::any_of(props.begin(), props.end(), [](const ShaderProperty& p) {
        return p.Name == "_SubsurfaceColor" && !p.Hidden; }); // a shader that shows it (Standard hides it)
    auto boolRow = [&](const char* label, bool Material::* field, const char* tip) {
        bool shared = mats[0]->*field, mixed = false;
        for (Material* mm : mats) if ((mm->*field) != shared) mixed = true;
        PropertyLabel(label);
        bool edit = shared;
        if (EditorUIPrimitives::Checkbox(mixed ? "##b-mixed" : "##b", &edit))
            edits.Instant(std::string("Edit ") + label, [&] { for (Material* mm : mats) mm->*field = edit; });
        if (mixed) { ImGui::SameLine(); ImGui::TextDisabled("(mixed)"); }
        if (tip && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tip);
    };
    if (showsSubsurface)
        boolRow("Subsurface", &Material::SubsurfaceEnabled,
                "Enable the _SUBSURFACE shader variant (wrapped diffuse + back-lit thin-surface transmission).");
    boolRow("Reflection Probes", &Material::ReflectionProbes,
            "Enable the _REFLECTION_PROBES variant — parallax box reflections from the 2 nearest placed probes.");

    // #104 — the shader's own custom keywords, switched per material.
    for (const std::string& k : sa.Keywords()) {
        if (ShaderAsset::IsBuiltinKeyword(k)) continue;
        int onCount = 0;
        for (Material* mm : mats)
            if (std::find(mm->ShaderKeywords.begin(), mm->ShaderKeywords.end(), k) != mm->ShaderKeywords.end()) ++onCount;
        const bool mixed = onCount != 0 && onCount != (int)mats.size();
        bool on = onCount == (int)mats.size();
        PropertyLabel(k.c_str(), "A custom shader keyword: when on, this material draws with a variant compiled\nwith #define <keyword>.");
        ImGui::PushID(k.c_str());
        if (EditorUIPrimitives::Checkbox(mixed ? "##kw-mixed" : "##kw", &on)) {
            edits.Instant("Toggle " + k, [&] {
                for (Material* mm : mats) {
                    auto& kws = mm->ShaderKeywords;
                    kws.erase(std::remove(kws.begin(), kws.end(), k), kws.end());
                    if (on) kws.push_back(k);
                }
            });
        }
        if (mixed) { ImGui::SameLine(); ImGui::TextDisabled("(mixed)"); }
        ImGui::PopID();
    }
}
