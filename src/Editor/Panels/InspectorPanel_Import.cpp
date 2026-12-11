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

// Phase 6 item 15 — read-only monospace source preview + a compile-status badge/error list for
// a .shader file selected in the Asset Browser. Deliberately not a text editor (out of scope per
// the review's Q5 decision): "Open Externally" on the Asset Browser cell (double-click, or the
// context menu) is the edit path; this is scan-and-diagnose only.
void InspectorPanel::DrawShaderPreviewInspector(AssetLibrary& assets, const std::string& key) {
    if (m_ShaderPreviewKey != key) {
        m_ShaderPreviewKey = key;

        std::ifstream f(key, std::ios::binary);
        std::ostringstream ss;
        ss << f.rdbuf();
        m_ShaderPreviewSource = ss.str();

        // One-shot compile attempt (the key-0 / no-keywords variant) so a broken shader shows its
        // real GL error here instead of only surfacing as a Console line the next time a material
        // actually renders with it. Not re-run per frame — compiling has real GL cost.
        m_ShaderPreviewOk = false;
        m_ShaderPreviewError.clear();
        try {
            auto shader = assets.LoadShader(key);
            if (!shader) {
                m_ShaderPreviewError = "Failed to parse — see Console for details.";
            } else if (shader->ForgetFailedVariants(), !shader->Variant(0)) {
                m_ShaderPreviewError = shader->LastCompileError().empty()
                    ? "Compile failed (no diagnostic returned)." : shader->LastCompileError();
            } else {
                m_ShaderPreviewOk = true;
            }
        } catch (const std::exception& e) {
            m_ShaderPreviewError = e.what();
        }
    }

    if (m_ShaderPreviewOk) {
        ImGui::TextColored(EditorTheme::Success, ICON_FA_CIRCLE_CHECK "  Compiles OK");
    } else {
        ImGui::TextColored(EditorTheme::Danger, ICON_FA_CIRCLE_XMARK "  Compile Error");
        ImGui::PushTextWrapPos(ImGui::GetContentRegionAvail().x);
        ImGui::TextWrapped("%s", m_ShaderPreviewError.c_str());
        ImGui::PopTextWrapPos();
    }
    ImGui::Spacing();

    if (EditorUIPrimitives::SecondaryButton(ICON_FA_UP_RIGHT_FROM_SQUARE "  Open Externally")) OsShell::OpenFile(key);
    ImGui::Spacing();

    EditorUIPrimitives::SectionHeader("Source");
    ImGui::PushFont(m_Ed.GetMonoFont(), 0.0f);
    ImGui::InputTextMultiline("##shaderSrc", m_ShaderPreviewSource.data(), m_ShaderPreviewSource.size() + 1,
        ImVec2(-FLT_MIN, 320.0f * m_Ed.m_UIScale), ImGuiInputTextFlags_ReadOnly);
    ImGui::PopFont();
}

// Unity-AssetImporter-style Import Settings panel, shown in the Inspector when an asset (not a
// scene entity) is selected in the Asset Browser. Only textures and models have any settings to
// show — assets/Audio/prefabs/scenes just get a name/path readout, matching Unity (not every asset
// type has an importer with configurable options).
void InspectorPanel::DrawAssetImportInspector(World& world, AssetLibrary& assets, const std::string& key) {
    std::string ext = LowerExt(key);
    bool isTexture = (ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".tga" || ext == ".bmp");
    bool isModel = (ext == ".fbx" || ext == ".obj" || ext == ".gltf" || ext == ".glb");

    EditorUIPrimitives::SectionHeader(assets.DisplayName(key).c_str());
    ImGui::TextDisabled("%s", key.c_str());
    ImGui::Spacing();

    if (ext == ".shader") {
        DrawShaderPreviewInspector(assets, key);
        return;
    }

    if (!isTexture && !isModel) {
        ImGui::TextWrapped("This asset type has no import settings.");
        return;
    }

    // Fresh copy from AssetLibrary whenever the selection changes to a different asset - so an
    // edit made (but not Applied) on one asset never bleeds onto the next one selected.
    if (m_ImportInspectorKey != key) {
        m_ImportInspectorKey = key;
        m_ImportSettingsDirty = false;
        m_ChannelPreviewChannel = -1; // back to "Combined" for a newly-selected asset
        if (isTexture) {
            m_PendingTextureSettings = assets.GetTextureSettings(key);
        } else {
            m_PendingModelSettings = assets.GetModelSettings(key);
            // Fresh orbit framing for the model preview below - a pleasant default angle, and
            // a distance that fits this particular model's own bounding box (a tiny prop and a
            // whole building shouldn't start at the same zoom level).
            m_ModelPreviewYaw = 0.6f;
            m_ModelPreviewPitch = 0.35f;
            if (auto model = assets.LoadModel(key)) { // cache hit if already loaded to appear in the browser
                m_ModelPreviewDistance = ModelPreviewRenderer::ComputeFramingDistance(*model);
            }
        }
    }

    if (isTexture) {
        auto tex = assets.LoadTexture(key); // cache hit - already imported to appear in the browser
        if (tex && tex->IsValid()) {
            // Source size, then what's actually on the GPU (#156): format and memory with mips.
            ImGui::Text("%d x %d, %d channel(s)", tex->Width(), tex->Height(), tex->SourceChannels());
            ImGui::TextDisabled("GPU: %s, %.2f MB", tex->GpuFormatName(), tex->GpuBytes() / (1024.0 * 1024.0));

            float previewSize = 160.0f;
            float aspect = tex->Height() > 0 ? (float)tex->Width() / (float)tex->Height() : 1.0f;
            ImVec2 previewDims = aspect >= 1.0f ? ImVec2(previewSize, previewSize / aspect) : ImVec2(previewSize * aspect, previewSize);

            // Channel isolation toggles - "Combined" shows the texture as normal; R/G/B/A each
            // broadcast that one channel to grayscale, e.g. to check what a MaskMap's alpha
            // (often Smoothness) actually contains without exporting it to a separate file first.
            {
                static const char* const kChannelLabels[] = {"Combined", "R", "G", "B", "A"};
                static const char* const kChannelTips[] = {"Show the texture as authored", "Red channel as grayscale",
                    "Green channel as grayscale", "Blue channel as grayscale", "Alpha channel as grayscale"};
                int seg = m_ChannelPreviewChannel + 1; // -1 (Combined) .. 3 (A) -> 0..4
                if (Segmented("##channelPreview", &seg, kChannelLabels, 5, kChannelTips)) m_ChannelPreviewChannel = seg - 1;
            }

            // Render (or reuse) the offscreen preview - only when the inspected asset or the
            // selected channel actually changed since the last frame, not unconditionally.
            int renderW = std::max(64, (int)previewDims.x * 2); // 2x the display size for a crisp
            int renderH = std::max(64, (int)previewDims.y * 2); // result when the panel is resized larger
            if (m_ChannelPreviewRenderedKey != key || m_ChannelPreviewRenderedChannel != m_ChannelPreviewChannel) {
                m_ChannelPreview.Render(*tex, m_ChannelPreviewChannel, renderW, renderH);
                m_ChannelPreviewRenderedKey = key;
                m_ChannelPreviewRenderedChannel = m_ChannelPreviewChannel;
            }
            ImGui::Image((ImTextureID)(intptr_t)m_ChannelPreview.Handle(), previewDims);
        } else {
            ImGui::TextColored(EditorTheme::Danger, "Failed to load - see Console.");
        }

        ImGui::Spacing();
        EditorUIPrimitives::SectionHeader("Texture Import Settings");
        AssetImporterInspector::DrawTextureSettings(m_PendingTextureSettings, m_ImportSettingsDirty);
        AssetImporterInspector::DrawApplyRevertFooter(m_ImportSettingsDirty,
            [&]() {
                m_Ed.PushUndo(world, "Reimport Texture");
                assets.SetTextureSettings(key, m_PendingTextureSettings);
                if (assets.ReimportTexture(key)) Log::Info("Reimported texture '" + key + "'.");
                else Log::Error("Reimport failed for '" + key + "' - see Console.");
                m_ImportSettingsDirty = false;
            },
            [&]() {
                m_PendingTextureSettings = assets.GetTextureSettings(key);
                m_ImportSettingsDirty = false;
            });
    } else {
        auto model = assets.LoadModel(key);
        if (model) {
            ImGui::Text("%u triangles, %u vertices, %d mesh(es)", model->TriangleCount(), model->VertexCount(), model->MeshCount());

            float previewSize = 220.0f;
            ImVec2 previewDims(previewSize, previewSize);
            // With its material remap, like a placed copy (cached materials: cheap per frame).
            std::vector<std::shared_ptr<MaterialAsset>> previewSlots;
            assets.ApplyMaterialRemap(*model, previewSlots);
            std::uint64_t previewKey = 1469598103934665603ull;
            const auto mixKey = [&previewKey](const void* p, size_t n) {
                const unsigned char* b = static_cast<const unsigned char*>(p);
                for (size_t i = 0; i < n; ++i) { previewKey ^= b[i]; previewKey *= 1099511628211ull; }
            };
            const Model* modelPtr = model.get();
            mixKey(&modelPtr, sizeof(modelPtr));
            mixKey(&m_ModelPreviewYaw, sizeof(float));
            mixKey(&m_ModelPreviewPitch, sizeof(float));
            mixKey(&m_ModelPreviewDistance, sizeof(float));
            mixKey(&previewDims, sizeof(previewDims));
            for (const auto& slot : previewSlots) {
                const std::uint64_t h = slot ? MaterialPreviewRenderer::ContentKey(*slot) : 0u;
                mixKey(&h, sizeof(h));
            }
            constexpr float kModelPreviewRefresh = 0.5f;
            m_ModelPreviewAge += ImGui::GetIO().DeltaTime;
            if (!m_ModelPreviewHandle || previewKey != m_ModelPreviewKey ||
                m_ModelPreviewAge >= kModelPreviewRefresh) {
                m_ModelPreviewHandle = m_ModelPreview.Render(*model, m_ModelPreviewYaw, m_ModelPreviewPitch,
                    m_ModelPreviewDistance, (int)previewDims.x * 2, (int)previewDims.y * 2, previewSlots);
                m_ModelPreviewKey = previewKey;
                m_ModelPreviewAge = 0.0f;
            }
            const unsigned int handle = m_ModelPreviewHandle;
            ImGui::Image((ImTextureID)(intptr_t)handle, previewDims, ImVec2(0, 1), ImVec2(1, 0)); // bottom-up FBO

            // Left-drag to orbit, scroll to zoom - the same mouse language as the main viewport's
            // own camera controls. ImGui::Image is a plain draw, not a clickable widget, so it
            // never becomes "active" the way a button would - IsItemActive() here would just
            // always read false. Tracking press/release ourselves (matching how the main
            // viewport's own camera drag is done, via raw IsMouseDown checks rather than
            // IsItemActive) is what actually works, and it also means the drag keeps tracking
            // correctly even once the cursor moves outside this small preview box mid-drag.
            bool hovered = ImGui::IsItemHovered();
            if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) m_ModelPreviewDragging = true;
            if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) m_ModelPreviewDragging = false;

            if (hovered) {
                float wheel = ImGui::GetIO().MouseWheel;
                if (wheel != 0.0f) m_ModelPreviewDistance *= (1.0f - wheel * 0.1f);
            }
            if (m_ModelPreviewDragging) {
                ImVec2 delta = ImGui::GetIO().MouseDelta;
                m_ModelPreviewYaw += delta.x * 0.01f;
                m_ModelPreviewPitch = std::clamp(m_ModelPreviewPitch - delta.y * 0.01f, -1.5f, 1.5f);
            }
            // Keep the model in frame however hard you scroll: clamp the orbit distance to a
            // band around this model's own auto-framing distance, so it can't be zoomed to a
            // black preview with no way back.
            float fitDistance = ModelPreviewRenderer::ComputeFramingDistance(*model);
            m_ModelPreviewDistance = std::clamp(m_ModelPreviewDistance, fitDistance * 0.15f, fitDistance * 8.0f);

            ImGui::TextDisabled("Drag to orbit, scroll to zoom");
            ImGui::SameLine();
            if (ActionButton("Reset view", "Reset the preview camera")) {
                m_ModelPreviewYaw = 0.6f;
                m_ModelPreviewPitch = 0.35f;
                m_ModelPreviewDistance = fitDistance;
            }
        }

        ImGui::Spacing();
        EditorUIPrimitives::SectionHeader("Model Import Settings");
        AssetImporterInspector::DrawModelSettings(m_PendingModelSettings, m_ImportSettingsDirty);
        AssetImporterInspector::DrawApplyRevertFooter(m_ImportSettingsDirty,
            [&]() {
                m_Ed.PushUndo(world, "Reimport Model");
                assets.SetModelSettings(key, m_PendingModelSettings);
                if (m_Ed.ReimportModelAndCopies(world, assets, key)) Log::Info("Reimported model '" + key + "'.");
                else Log::Error("Reimport failed for '" + key + "' - see Console.");
                m_Ed.InvalidateModelThumbnail(); // re-render the Asset Browser preview
                m_ImportSettingsDirty = false;
            },
            [&]() {
                m_PendingModelSettings = assets.GetModelSettings(key);
                m_ImportSettingsDirty = false;
            });

        // Its materials: each one's name, which texture maps the import found for it, and the
        // editable .mat it's extracted to (if any), with the Extract Materials action.
        if (model && model->MeshCount() > 0) {
            ImGui::Spacing();
            EditorUIPrimitives::SectionHeader("Materials");
            const auto remap = assets.MaterialRemap(key);
            std::set<std::string> shown;
            if (ImGui::BeginTable("##modelmats", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
                ImGui::TableSetupColumn("Material", ImGuiTableColumnFlags_WidthStretch, 0.45f);
                ImGui::TableSetupColumn("Uses", ImGuiTableColumnFlags_WidthStretch, 0.55f);
                for (int i = 0; i < model->MeshCount(); ++i) {
                    const Material& m = model->MeshMaterial(i);
                    if (!shown.insert(m.Name).second) continue;
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    ImGui::TextUnformatted(m.Name.empty() ? "(unnamed)" : m.Name.c_str());
                    std::string maps;
                    auto add = [&](const std::shared_ptr<Texture>& t, const char* n) {
                        if (t && t->IsValid()) maps += (maps.empty() ? "" : ", ") + std::string(n);
                    };
                    add(m.AlbedoMap, "Albedo"); add(m.NormalMap, "Normal"); add(m.MetallicMap, "Metallic");
                    add(m.RoughnessMap, "Roughness"); add(m.MetallicRoughnessMap, "Metal-Rough");
                    add(m.AOMap, "AO"); add(m.EmissiveMap, "Emissive");
                    if (ImGui::IsItemHovered())
                        EditorUI::SetTooltip("Texture maps found on import: %s", maps.empty() ? "none" : maps.c_str());
                    ImGui::TableNextColumn();
                    // The cell is a drop target: drag a .mat from the Asset Browser onto it to use that
                    // material for every placed object from now on (for packs whose textures the
                    // import couldn't match). Right-click clears it.
                    auto it = remap.find(m.Name);
                    const std::string cellId = "##matslot" + std::to_string(i);
                    if (it != remap.end()) {
                        ImGui::Selectable((ICON_FA_DROPLET " " + std::filesystem::path(it->second).filename().string() + cellId).c_str(), false);
                        if (ImGui::IsItemHovered())
                            EditorUI::SetTooltip("%s\n\nPlaced objects start with this material.\nDrop another .mat here to change it; right-click to clear.", it->second.c_str());
                    } else {
                        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
                        ImGui::Selectable(((maps.empty() ? std::string("No textures") : maps) + cellId).c_str(), false);
                        ImGui::PopStyleColor();
                        if (ImGui::IsItemHovered())
                            EditorUI::SetTooltip("Uses the maps the import found.\nDrop a .mat here to use that material instead.");
                    }
                    if (ImGui::BeginDragDropTarget()) {
                        if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("ASSET_MATERIAL_PATH")) {
                            assets.SetMaterialRemap(key, m.Name, (const char*)p->Data);
                            Log::Info("'" + m.Name + "' in '" + std::filesystem::path(key).filename().string() + "' now uses '" +
                                      std::filesystem::path((const char*)p->Data).filename().string() + "' for newly placed objects.");
                        }
                        ImGui::EndDragDropTarget();
                    }
                    if (it != remap.end() && ImGui::BeginPopupContextItem(cellId.c_str())) {
                        if (ImGui::MenuItem("Clear")) assets.SetMaterialRemap(key, m.Name, "");
                        ImGui::EndPopup();
                    }
                }
                ImGui::EndTable();
            }
            if (ActionButton(ICON_FA_DROPLET "  Extract Materials",
                             "Write one editable .mat per material into the asset's Materials folder\n"
                             "(existing ones are kept) and use them on this model's placed objects.",
                             false, ImVec2(-1.0f, 0.0f)))
                m_Ed.ExtractMaterialsFor(world, assets, key);
        }

        // Sub-asset list (#236 G): the meshes this file imported to, with their geometry counts
        // and material tint — a read-only breakdown of what's inside the model.
        if (model && model->MeshCount() > 0) {
            ImGui::Spacing();
            char header[48];
            std::snprintf(header, sizeof(header), "Meshes (%d)###submeshes", model->MeshCount());
            if (EditorUIPrimitives::Foldout(header)) {
                if (ImGui::BeginTable("##submeshtbl", 3,
                        ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
                    ImGui::TableSetupColumn("Mesh", ImGuiTableColumnFlags_WidthStretch, 0.34f);
                    ImGui::TableSetupColumn("Tris", ImGuiTableColumnFlags_WidthStretch, 0.33f);
                    ImGui::TableSetupColumn("Mat",  ImGuiTableColumnFlags_WidthStretch, 0.33f);
                    for (int i = 0; i < model->MeshCount(); ++i) {
                        ImGui::TableNextRow();
                        ImGui::TableNextColumn(); ImGui::Text("Mesh %d", i);
                        ImGui::TableNextColumn(); ImGui::Text("%u", model->MeshTriangleCount(i));
                        ImGui::TableNextColumn();
                        glm::vec3 c = model->MeshMaterial(i).BaseColor;
                        ImGui::ColorButton("##mc", ImVec4(c.x, c.y, c.z, 1.0f),
                                           ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoDragDrop,
                                           ImVec2(ImGui::GetFrameHeight(), ImGui::GetFrameHeight()));
                    }
                    ImGui::EndTable();
                }
            }
        }
    }
}

// #8 item 8 — in-editor asset picker popups, replacing the OS file dialog for texture/material
// *assignment* (the OS dialog stays only for genuinely importing a new file from outside the
// project, offered here as "Import from disk..."). Both list what's already registered in the
// AssetLibrary (i.e. what the Asset Browser already shows) rather than re-scanning the project
// folder, so a picker and the Asset Browser can never disagree about what counts as an asset.
void InspectorPanel::RefreshPickerRows(PickerRowCache& cache, const std::vector<std::string>& source, const std::string& needle,
                                    const std::function<std::string(const std::string&)>& nameOf) {
    if (cache.SourceCount == source.size() && cache.Needle == needle) return;
    cache.SourceCount = source.size();
    cache.Needle = needle;
    cache.Rows.clear();
    std::string lname;
    for (const std::string& path : source) {
        std::string name = nameOf(path);
        lname = name;
        for (char& c : lname) c = (char)tolower((unsigned char)c);
        if (!needle.empty() && lname.find(needle) == std::string::npos) continue;
        cache.Rows.push_back({path, std::move(name)});
    }
}

bool InspectorPanel::TexturePickerPopup(const char* popupId, AssetLibrary& assets, std::string& outPath) {
    bool picked = false;
    ImGui::SetNextWindowSize(ImVec2(340.0f * m_Ed.m_UIScale, 380.0f * m_Ed.m_UIScale), ImGuiCond_Appearing);
    if (ImGui::BeginPopup(popupId)) {
        static char search[128] = "";
        ImGui::SetNextItemWidth(-FLT_MIN);
        ImGui::InputTextWithHint("##texPickerSearch", "Search textures...", search, sizeof(search));
        std::string needle = search;
        for (char& c : needle) c = (char)tolower((unsigned char)c);

        ImGui::Separator();
        if (ImGui::IsWindowAppearing()) m_TexturePickerRows.SourceCount = (size_t)-1; // fresh list per open
        RefreshPickerRows(m_TexturePickerRows, assets.TexturePaths(), needle,
                          [](const std::string& p) { return std::filesystem::path(p).filename().string(); });
        ImGui::BeginChild("##texPickerList", ImVec2(0.0f, -ImGui::GetFrameHeightWithSpacing()));
        // Every row is an icon-height row, so only the visible ones are submitted (and only they look
        // their texture up).
        const float iconH = ImGui::GetFrameHeight();
        ImGuiListClipper clipper;
        clipper.Begin((int)m_TexturePickerRows.Rows.size(), iconH + ImGui::GetStyle().ItemSpacing.y);
        while (clipper.Step())
            for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
                const PickerRow& row = m_TexturePickerRows.Rows[(size_t)i];
                ImGui::PushID(row.Path.c_str());
                Texture* tex = assets.LoadTexture(row.Path).get(); // cache hit, already imported
                const bool hasIcon = tex && tex->IsValid();
                if (hasIcon) {
                    ImGui::Image((ImTextureID)(intptr_t)tex->GLHandle(), ImVec2(iconH, iconH));
                    ImGui::SameLine();
                } else {
                    ImGui::Dummy(ImVec2(0.0f, iconH)); // keep the row height the clipper assumes
                    ImGui::SameLine(0.0f, 0.0f);
                }
                if (ImGui::Selectable(row.Name.c_str())) {
                    outPath = row.Path;
                    picked = true;
                    ImGui::CloseCurrentPopup();
                }
                if (ImGui::IsItemHovered()) EditorUI::SetTooltip("%s", row.Path.c_str());
                ImGui::PopID();
            }
        ImGui::EndChild();

        ImGui::Separator();
        if (EditorUIPrimitives::SecondaryButton("Import from disk...", ImVec2(-FLT_MIN, 0.0f))) {
            std::string diskPath = FileDialog::OpenFile(
                "Images\0*.png;*.jpg;*.jpeg;*.tga;*.bmp\0All Files\0*.*\0", m_Ed.m_Window);
            if (!diskPath.empty()) {
                outPath = diskPath;
                picked = true;
                ImGui::CloseCurrentPopup();
            }
        }
        ImGui::EndPopup();
    }
    return picked;
}

bool InspectorPanel::MaterialPickerPopup(const char* popupId, AssetLibrary& assets, std::string& outPath) {
    bool picked = false;
    ImGui::SetNextWindowSize(ImVec2(340.0f * m_Ed.m_UIScale, 380.0f * m_Ed.m_UIScale), ImGuiCond_Appearing);
    if (ImGui::BeginPopup(popupId)) {
        static char search[128] = "";
        ImGui::SetNextItemWidth(-FLT_MIN);
        ImGui::InputTextWithHint("##matPickerSearch", "Search materials...", search, sizeof(search));
        std::string needle = search;
        for (char& c : needle) c = (char)tolower((unsigned char)c);

        ImGui::Separator();
        if (ImGui::IsWindowAppearing()) m_MaterialPickerRows.SourceCount = (size_t)-1; // fresh list per open
        RefreshPickerRows(m_MaterialPickerRows, assets.MaterialPaths(), needle,
                          [&assets](const std::string& p) { return assets.DisplayName(p); });
        ImGui::BeginChild("##matPickerList", ImVec2(0.0f, -ImGui::GetFrameHeightWithSpacing()));
        // Fixed-height rows: only the visible ones are submitted, so only they ask for a thumbnail
        // (every row queued one before, every frame).
        const float rowH = ImGui::GetTextLineHeight() * 1.7f;
        ImGuiListClipper clipper;
        clipper.Begin((int)m_MaterialPickerRows.Rows.size(), rowH + ImGui::GetStyle().ItemSpacing.y);
        while (clipper.Step())
        for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
            const std::string& path = m_MaterialPickerRows.Rows[(size_t)i].Path;
            const std::string& name = m_MaterialPickerRows.Rows[(size_t)i].Name;
            ImGui::PushID(path.c_str());
            // #107 - each row leads with the material's thumbnail (the type glyph until it renders).
            const ImVec2 rowPos = ImGui::GetCursorScreenPos();
            if (ImGui::Selectable("##pick", false, ImGuiSelectableFlags_None, ImVec2(0.0f, rowH))) {
                outPath = path;
                picked = true;
                ImGui::CloseCurrentPopup();
            }
            if (ImGui::IsItemHovered()) EditorUI::SetTooltip("%s", path.c_str());
            ImDrawList* dl = ImGui::GetWindowDrawList();
            const unsigned int thumb = m_Ed.MaterialThumbnail(assets.LoadMaterial(path));
            if (thumb) {
                dl->AddImage((ImTextureID)(intptr_t)thumb, rowPos, ImVec2(rowPos.x + rowH, rowPos.y + rowH),
                             ImVec2(0.0f, 1.0f), ImVec2(1.0f, 0.0f)); // bottom-up render target
            } else {
                const ImVec2 g = ImGui::CalcTextSize(ICON_FA_DROPLET);
                dl->AddText(ImVec2(rowPos.x + (rowH - g.x) * 0.5f, rowPos.y + (rowH - g.y) * 0.5f),
                            ImGui::GetColorU32(ImGuiCol_TextDisabled), ICON_FA_DROPLET);
            }
            dl->AddText(ImVec2(rowPos.x + rowH + ImGui::GetStyle().ItemSpacing.x,
                               rowPos.y + (rowH - ImGui::GetTextLineHeight()) * 0.5f),
                        ImGui::GetColorU32(ImGuiCol_Text), name.c_str());
            ImGui::PopID();
        }
        ImGui::EndChild();

        ImGui::Separator();
        if (EditorUIPrimitives::SecondaryButton("Import from disk...", ImVec2(-FLT_MIN, 0.0f))) {
            std::string diskPath = FileDialog::OpenFile("Material\0*.mat\0All Files\0*.*\0", m_Ed.m_Window);
            if (!diskPath.empty()) {
                outPath = diskPath;
                picked = true;
                ImGui::CloseCurrentPopup();
            }
        }
        ImGui::EndPopup();
    }
    return picked;
}
