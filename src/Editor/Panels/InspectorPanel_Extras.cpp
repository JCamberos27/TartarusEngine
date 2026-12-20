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
#include "LightProfiles.h"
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


void InspectorPanel::DrawRigidbodyExtra(World& world, entt::entity entity, ReflectExtraPhase phase) {
    if (phase != ReflectExtraPhase::Top) return;
    if (world.Registry.all_of<ColliderComponent>(entity)) return;
    ImGui::TextColored(EditorUIPrimitives::WarningColor(), ICON_FA_TRIANGLE_EXCLAMATION "  %s",
                       "No Collider - this Rigidbody won't simulate. Add a Collider.");
}

// Reflection Probe: captures only redo on their own when a probe moves; lights and props moving don't.
void InspectorPanel::DrawReflectionProbeExtra(World& /*world*/, entt::entity /*entity*/, ReflectExtraPhase phase) {
    if (phase != ReflectExtraPhase::Bottom) return;
    if (EditorUIPrimitives::SecondaryButton(ICON_FA_ROTATE "  Recapture Probes"))
        ReflectionProbeCapture::RequestRecapture();
    if (ImGui::IsItemHovered())
        EditorUI::SetTooltip("Render every Capture Scene probe's room again (a few frames each).\n"
                             "They capture at scene load and when a probe moves; after moving lights or props, press this.");
}

void InspectorPanel::DrawLightExtra(World& world, entt::entity entity, ReflectExtraPhase phase) {
    auto& registry = world.Registry;
    auto* light = registry.try_get<LightComponent>(entity);
    if (!light) return;

    // #110 — say so when this light's shadow isn't drawn because more important shadowed
    // lights took every slot (it used to silently lose its shadow).
    if (phase == ReflectExtraPhase::Bottom && light->Shadow.Enabled && std::binary_search(m_Ed.m_ShadowOverBudget.begin(), m_Ed.m_ShadowOverBudget.end(), entity)) {
        const bool spot = light->Kind == LightComponent::Type::Spot;
        ImGui::PushStyleColor(ImGuiCol_Text, EditorUIPrimitives::WarningColor());
        ImGui::TextWrapped(ICON_FA_TRIANGLE_EXCLAMATION "  Shadow not rendered: over budget");
        ImGui::PopStyleColor();
        if (ImGui::IsItemHovered())
            EditorUI::SetTooltip("At most %d shadowed %s lights are drawn at once. The ones nearest and\n"
                                 "brightest from the camera win; this one lost, so it lights without a shadow.\n"
                                 "Raise Max %s shadows in Lighting > Shadows, move closer, raise its\n"
                                 "intensity/range, or turn shadows off on other lights.",
                                 spot ? m_Ed.m_SpotShadowBudget : m_Ed.m_PointShadowBudget,
                                 spot ? "spot" : "point", spot ? "spot" : "point");
    }

    // #203 - Unity's Culling Mask: which layers this light reaches, as a layer checklist.
    if (phase == ReflectExtraPhase::Bottom) {
        const std::uint32_t mask = (std::uint32_t)light->CullingMask;
        int on = 0, lastOn = -1;
        for (int i = 0; i < LayerRegistry::kCount; ++i)
            if (mask & (1u << i)) { ++on; lastOn = i; }
        std::string preview = on == LayerRegistry::kCount ? std::string("Everything")
                            : on == 0 ? std::string("Nothing")
                            : on == 1 ? LayerRegistry::DisplayName(lastOn)
                                      : std::string("Mixed...");
        PropertyLabel("Culling Mask", "Which layers this light illuminates. Objects on other layers (the Layer\n"
                                      "dropdown at the top of the Inspector) don't receive it. Shadows are unaffected.");
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::BeginCombo("##LightCullingMask", preview.c_str())) {
            auto setMask = [&](std::uint32_t m) {
                m_Ed.PushUndo(world, "Edit Light Culling Mask");
                light->CullingMask = (int)m;
            };
            if (ImGui::Selectable("Everything", on == LayerRegistry::kCount, ImGuiSelectableFlags_DontClosePopups)) setMask(0xFFFFFFFFu);
            if (ImGui::Selectable("Nothing", on == 0, ImGuiSelectableFlags_DontClosePopups)) setMask(0u);
            ImGui::Separator();
            for (int i = 0; i < LayerRegistry::kCount; ++i) {
                if (!LayerRegistry::IsListed(i)) continue; // named layers only, like Unity; unnamed bits keep their value
                bool bit = (mask & (1u << i)) != 0;
                const std::string label = LayerRegistry::DisplayName(i) + "##cm" + std::to_string(i);
                if (EditorUIPrimitives::Checkbox(label.c_str(), &bit))
                    setMask(bit ? (mask | (1u << i)) : (mask & ~(1u << i)));
            }
            ImGui::EndCombo();
        }
    }

    if (phase == ReflectExtraPhase::Top) {
        // Colour: a raw swatch, or a Kelvin bar when ColorTempK > 0 (the
        // swatch is then driven, not authored). The K / RGB button flips between the two.
        // Ported verbatim from the old hand-coded Light section; sits above the reflected
        // Type field is not possible, so it leads the section body instead.
        PropertyLabel("Color", "The light's color. Toggle 'K' to drive it from a color temperature instead."); // #19
        if (light->ColorTempK > 0.0f) {
            float k = light->ColorTempK;
            KelvinBarResult kr = KelvinBar("##LightKelvinBar", k);
            if (kr.activated) m_Ed.PushUndo(world, "Edit Light");
            if (kr.changed) { light->ColorTempK = k; light->Color = KelvinToRGB(k); }
            ImGui::SameLine(0.0f, ImGui::GetStyle().ItemInnerSpacing.x);
            if (ActionButton("RGB##LightKelvinOff", "Set the color directly (RGB)")) { // #19
                m_Ed.PushUndo(world, "Edit Light"); light->ColorTempK = 0.0f;
            }
            if (ImGui::IsItemHovered()) EditorUI::SetTooltip("Switch back to a custom RGB swatch.");
        } else {
            // Defect #1 — this row's trailing space was a hardcoded -90.0f, sized for neither
            // of the two buttons that actually follow (the eyedropper, then "K"): on any panel
            // width the swatch claimed pixels the "K" button needed, clipping it off the right
            // edge with no wrap/scroll (widening the panel didn't help — the reserve was fixed,
            // not content-region-relative).
            //
            // Defect #1 follow-up — a first fix budgeted the reserve from CalcTextSize() sums fed
            // into SetNextItemWidth(-trailing) on the ColorEdit3 (mirroring how KelvinBar budgets
            // its own trailing "RGB" button). That neither clipped nor left a gap on paper, but
            // live-verified (zoomed screenshots + a temporary solid-red-rect probe drawn over the
            // K button's own item rect) it was clipped almost entirely — only a 2-3px sliver of a
            // ~16px button painted, hitbox/tooltip unaffected since hover-testing ignores the clip
            // rect. This component's body draws inside BeginComponentSection's card, a BeginChild
            // with ImGuiChildFlags_AutoResizeY — CalcItemWidth()'s ContentRegionAvail()-relative
            // math (correct on paper) and this child's actual live ClipRect disagreed by a wide
            // margin in that context. GetWindowContentRegionMax().x is the anchor
            // BeginComponentSection's own right-aligned "..."/remove buttons already use
            // successfully in this exact child (confirmed live, they render fine) — anchor the
            // K button to that instead of trusting the child to honour a negative
            // SetNextItemWidth budget.
            const ImGuiStyle& lcStyle = ImGui::GetStyle();
            const float kBtnW = ImGui::CalcTextSize("K").x + lcStyle.FramePadding.x * 2.0f;
            const float contentRight = ImGui::GetWindowContentRegionMax().x;
            const float kBtnX = contentRight - kBtnW;
            const float colorEditW = kBtnX - lcStyle.ItemSpacing.x - ImGui::GetCursorPosX();
            // At the default Inspector width the swatch and K leave the hex text a
            // ~28px sliver ("#I"). Below what "#RRGGBB" needs, show the swatch alone; its
            // picker popup still takes hex.
            const float hexNeedW = ImGui::CalcTextSize("#DDDDDD").x + lcStyle.FramePadding.x * 2.0f +
                                   lcStyle.ItemInnerSpacing.x + ImGui::GetFrameHeight();
            ImGui::SetNextItemWidth(colorEditW);
            EditorUI::ColorEditLinear("##LightColor", &light->Color.x,
                                      ImGuiColorEditFlags_DisplayHex | (colorEditW < hexNeedW ? ImGuiColorEditFlags_NoInputs : 0));
            if (ImGui::IsItemActivated()) m_Ed.PushUndo(world, "Edit Light");
            ImGui::SameLine(kBtnX);
            if (ActionButton("K##LightKelvinOn", "Drive the color from a temperature (Kelvin)")) { // #19
                m_Ed.PushUndo(world, "Edit Light");
                light->ColorTempK = 6500.0f;
                light->Color = KelvinToRGB(6500.0f);
            }
            if (ImGui::IsItemHovered()) EditorUI::SetTooltip("Drive the color from a temperature in Kelvin (1500-15000).");
        }
        return;
    }

    // Bottom: what the IES profile is (Light > Profile), from the file itself.
    if (!light->Profile.empty() && light->Kind != LightComponent::Type::Directional) {
        if (const LightProfiles::Info* p = LightProfiles::Get(light->Profile)) {
            char line[256];
            std::snprintf(line, sizeof line, "%.0f lm, peak %.0f cd, lit to %.0f deg%s", p->Lumens, p->PeakCandela,
                          p->CutoffDeg, p->Symmetric ? "" : ", asymmetric");
            ImGui::TextDisabled("%s", line);
            if (!p->Description.empty()) ImGui::TextDisabled("%s", p->Description.c_str());
            if (ImGui::IsItemHovered())
                EditorUI::SetTooltip("Measured photometry from the .ies file. Its brightest direction is the peak;\n"
                                     "with Use Profile Brightness the light shines at peak x Photometric Scale x Intensity.");
        } else {
            ImGui::TextColored(ImVec4(0.95f, 0.6f, 0.3f, 1.0f), ICON_FA_TRIANGLE_EXCLAMATION "  The profile didn't load (see the Console).");
        }
        if (EditorUIPrimitives::SecondaryButton(ICON_FA_ROTATE "  Reload profiles", ImVec2(-FLT_MIN, 0.0f))) LightProfiles::Reset();
        if (ImGui::IsItemHovered()) EditorUI::SetTooltip("Read every .ies file again (after editing or replacing one).");
    }

    // Bottom: viewport workflow buttons (#140 phase 4).
    ImGui::Spacing();
    if (EditorUIPrimitives::SecondaryButton(ICON_FA_EYE "  Look through", ImVec2(-FLT_MIN, 0.0f)))
        m_Ed.m_PendingLookThrough = entity;
    if (ImGui::IsItemHovered())
        EditorUI::SetTooltip("View from this light's POV. Fly the camera to move / re-aim the\nlight from there. Spot uses its cone angle for FOV; Esc restores the camera.");
    if (EditorUIPrimitives::SecondaryButton(ICON_FA_DOWN_LONG "  Drop to surface", ImVec2(-FLT_MIN, 0.0f))) {
        if (!m_Ed.DropLightToSurface(world, entity))
            Log::Info("Drop to surface: nothing directly below this light.");
    }
    if (ImGui::IsItemHovered())
        EditorUI::SetTooltip("Move the light straight down onto the nearest mesh surface below it.");
}

// Collider moved onto reflection (Phase 4 / #6 item 1): Shape/Is Trigger/Center/Bounciness/
// Friction come from the generic fields above. HalfExtents means something different per
// Shape (see ComponentRegistry.cpp's registration comment), so it stays hand-coded here,
// same escape hatch Light's Kelvin bar uses.
// #170 - Physic Material asset: pick / create a shared .physicmaterial and edit it in place
// (saved straight to the file). Its values replace this
// collider's own surface fields below when the PhysX shape is built.
void InspectorPanel::DrawColliderExtra(World& world, entt::entity entity, ReflectExtraPhase phase) {
    auto& registry = world.Registry;
    if (phase == ReflectExtraPhase::Bottom) { // the shape's size rows
        auto* collider = registry.try_get<ColliderComponent>(entity);
        if (!collider) return;
        using Shape = ColliderComponent::Shape;
        bool colRowActive = false, colRowCommitted = false;
        auto scalarRow = [&](const char* label, float& v, const char* tip) {
            PropertyLabel(label, tip);
            ImGui::DragFloat((std::string("##col_") + label).c_str(), &v, 0.05f, 0.0f, 1e5f, "%.3f");
            if (ImGui::IsItemActivated()) m_Ed.StageUndo(world);
            if (ImGui::IsItemDeactivatedAfterEdit()) m_Ed.CommitStagedUndo(world, "Resize Collider");
        };
        switch (collider->Kind) {
            case Shape::Box:
                DrawVec3Row("Half Extents", collider->HalfExtents, 0.05f, 0.0f, 0.0f, colRowActive, colRowCommitted,
                    "Half-size on each local axis. All zero = auto-fit an axis-aligned box to the mesh bounds.");
                if (colRowActive) m_Ed.StageUndo(world);
                if (colRowCommitted) m_Ed.CommitStagedUndo(world, "Resize Collider");
                break;
            case Shape::Sphere:
                scalarRow("Radius", collider->HalfExtents.x, "Sphere radius, local units. 0 = auto-fit to the mesh bounds.");
                break;
            case Shape::Capsule:
                scalarRow("Radius", collider->HalfExtents.x, "Capsule radius, local units. 0 = auto-fit to the mesh bounds.");
                scalarRow("Half Height", collider->HalfExtents.y,
                    "Half-length of the straight cylindrical section (axis = local Y); the hemisphere caps add Radius on each end.");
                break;
            default: // Convex Hull / Mesh
                HintText("Sized from the mesh and this object's scale.");
                break;
        }
        if ((collider->Kind == Shape::Box || collider->Kind == Shape::Sphere ||
             collider->Kind == Shape::Capsule) && collider->HalfExtents == glm::vec3(0.0f))
            ImGui::TextDisabled("Auto-fitted to the mesh bounds.");
        return;
    }
    auto* col = registry.try_get<ColliderComponent>(entity);
    if (!col) return;
    ImGui::TextUnformatted("Material");
    ImGui::SameLine(ImGui::GetContentRegionAvail().x * 0.35f);
    const float newW = ImGui::CalcTextSize(ICON_FA_PLUS " New").x + ImGui::GetStyle().FramePadding.x * 2.0f;
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - newW - ImGui::GetStyle().ItemSpacing.x);
    if (ImGui::BeginCombo("##physmat", col->Material.empty() ? "(none - values below)" : col->Material.c_str())) {
        if (ImGui::Selectable("(none - values below)", col->Material.empty())) {
            m_Ed.PushUndo(world, "Set Physic Material");
            col->Material.clear();
        }
        // Listed once as the popup opens: the lookup walks the whole project folder.
        static std::vector<std::string> s_PhysicMaterials;
        if (ImGui::IsWindowAppearing()) s_PhysicMaterials = FindPhysicMaterials();
        for (const std::string& path : s_PhysicMaterials)
            if (ImGui::Selectable(path.c_str(), path == col->Material)) {
                m_Ed.PushUndo(world, "Set Physic Material");
                col->Material = path;
            }
        ImGui::EndCombo();
    }
    if (ImGui::IsItemHovered())
        EditorUI::SetTooltip("A shared Physic Material asset (.physicmaterial). When set, its friction and\n"
                             "bounciness replace this collider's own values below, for every collider using it.");
    ImGui::SameLine();
    if (ActionButton(ICON_FA_PLUS " New", "Create a Physic Material from this collider's current values and use it")) {
        const auto* nc = registry.try_get<NameComponent>(entity);
        std::string base = nc && !nc->Name.empty() ? nc->Name : std::string("Physic Material");
        for (char& ch : base) if (std::strchr("<>:\"/\\|?*", ch)) ch = '_';
        std::error_code ec;
        std::filesystem::create_directories(std::filesystem::u8path(ProjectPaths::Resolve("physics")), ec);
        std::string rel = "physics/" + base + ".physicmaterial";
        for (int n = 2; std::filesystem::exists(std::filesystem::u8path(ProjectPaths::Resolve(rel)), ec); ++n)
            rel = "physics/" + base + " " + std::to_string(n) + ".physicmaterial";
        PhysicMaterialAsset pm;
        pm.DynamicFriction = col->Friction;
        pm.StaticFriction = col->StaticFriction;
        pm.Bounciness = col->Bounciness;
        pm.FrictionCombine = col->FrictionCombine;
        pm.BounceCombine = col->BounceCombine;
        if (pm.SaveFile(ProjectPaths::Resolve(rel))) {
            EditorFileStat::Refresh(std::filesystem::u8path(ProjectPaths::Resolve(rel))); // no stale "missing" for it
            m_Ed.PushUndo(world, "New Physic Material");
            col->Material = rel;
            Log::Info("Created Physic Material " + rel + ".");
        } else {
            Log::Error("Couldn't write " + rel + ".");
        }
    }
    if (col->Material.empty()) return;

    // Working copy, re-read when the file changes on disk (another collider's Inspector, a
    // text editor, a VCS update).
    static std::string s_PmPath;
    static std::filesystem::file_time_type s_PmStamp;
    static PhysicMaterialAsset s_Pm;
    const std::string abs = ProjectPaths::Resolve(col->Material);
    const EditorFileStat::Info stat = EditorFileStat::Get(std::filesystem::u8path(abs)); // cached, see EditorFileStat.h
    const auto stamp = stat.WriteTime;
    if (!stat.Exists) {
        ImGui::TextColored(EditorUIPrimitives::WarningColor(), ICON_FA_TRIANGLE_EXCLAMATION "  %s",
                           "The material file is missing - this collider's own values are used.");
        return;
    }
    if (s_PmPath != abs || s_PmStamp != stamp) {
        std::string err;
        PhysicMaterialAsset loaded;
        if (!PhysicMaterialAsset::LoadFile(abs, loaded, &err)) {
            ImGui::TextColored(EditorUIPrimitives::WarningColor(), ICON_FA_TRIANGLE_EXCLAMATION "  Can't read it: %s", err.c_str());
            return;
        }
        s_Pm = loaded;
        s_PmPath = abs;
        s_PmStamp = stamp;
    }
    bool save = false;
    ImGui::Indent();
    auto slider = [&](const char* label, float* v, float hi, const char* tip) {
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.6f);
        ImGui::SliderFloat(label, v, 0.0f, hi, "%.2f");
        if (ImGui::IsItemDeactivatedAfterEdit()) save = true;
        if (ImGui::IsItemHovered()) EditorUI::SetTooltip("%s", tip);
    };
    slider("Dynamic Friction", &s_Pm.DynamicFriction, 2.0f, "How much a sliding contact is slowed. 0 = ice.");
    slider("Static Friction", &s_Pm.StaticFriction, 2.0f, "How hard it is to start sliding.");
    slider("Bounciness", &s_Pm.Bounciness, 1.0f, "0 stops dead, 1 loses no energy on a bounce.");
    static const char* kCombine = "Average\0Minimum\0Multiply\0Maximum\0";
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.6f);
    if (ImGui::Combo("Friction Combine", &s_Pm.FrictionCombine, kCombine)) save = true;
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.6f);
    if (ImGui::Combo("Bounce Combine", &s_Pm.BounceCombine, kCombine)) save = true;
    ImGui::TextDisabled("Saved to %s - shared by every collider using it. Replaces the values below.",
                        col->Material.c_str());
    ImGui::Unindent();
    if (save) {
        if (s_Pm.SaveFile(abs)) s_PmStamp = EditorFileStat::Refresh(std::filesystem::u8path(abs)).WriteTime;
        else Log::Error("Couldn't save " + col->Material + ".");
    }
}

// #302: custom, editor-only controls a reflection-registered component wants inside its generic
// Inspector section. Reflection covers the data (fields, serialization, Add/Remove, multi-edit);
// anything that needs editor state the module-drawn Inspector can't see (the Kelvin bar / viewport actions
// for Light) lives in the handlers above. Keyed by
// ReflectComponent::Name; `phase` is Top (before the generic fields) or Bottom (after). A name
// that isn't a registered component is reported once (a rename would otherwise drop its extras).
template <class Fn>
static void CheckExtraNames(const std::unordered_map<std::string_view, Fn>& table, const char* what) {
    for (const auto& [name, fn] : table) {
        bool found = false;
        for (const auto& rc : ComponentRegistry::All())
            if (name == rc.Meta.Name) { found = true; break; }
        if (!found) Log::Error(std::string(what) + ": no registered component is named '" + std::string(name) + "'");
    }
}

void InspectorPanel::DrawReflectedComponentExtra(const char* componentName, World& world,
                                              entt::entity entity, ReflectExtraPhase phase) {
    using ExtraFn = void (InspectorPanel::*)(World&, entt::entity, ReflectExtraPhase);
    static const std::unordered_map<std::string_view, ExtraFn> kExtras = {
        {"Rigidbody", &InspectorPanel::DrawRigidbodyExtra},
        {"Reflection Probe", &InspectorPanel::DrawReflectionProbeExtra},
        {"Light", &InspectorPanel::DrawLightExtra},
        {"Collider", &InspectorPanel::DrawColliderExtra},
    };
    static const bool s_Checked = (CheckExtraNames(kExtras, "Inspector extras"), true);
    (void)s_Checked;
    const auto it = kExtras.find(componentName);
    if (it != kExtras.end()) (this->*it->second)(world, entity, phase);
}

// #128: how many of the selected Rigidbodies have no Collider (they won't simulate).
void InspectorPanel::DrawRigidbodyExtraMulti(World& world, const std::vector<entt::entity>& sel, ReflectExtraPhase phase) {
    if (phase != ReflectExtraPhase::Top) return;
    int missing = 0;
    for (entt::entity e : sel) if (!world.Registry.all_of<ColliderComponent>(e)) ++missing;
    if (missing > 0)
        ImGui::TextColored(EditorUIPrimitives::WarningColor(), ICON_FA_TRIANGLE_EXCLAMATION "  %d of %d have no Collider and won't simulate.",
                           missing, (int)sel.size());
}

// The shared colour / Kelvin control for a multi-light selection (the reflected Color field is
// EditorHidden). Ported from the old hand-coded multi-light block.
void InspectorPanel::DrawLightExtraMulti(World& world, const std::vector<entt::entity>& sel, ReflectExtraPhase phase) {
    if (phase != ReflectExtraPhase::Top) return;

    const int count = (int)sel.size();
    if (count == 0) return;
    auto L = [&](entt::entity e) -> LightComponent& { return world.Registry.get<LightComponent>(e); };
    auto forEach = [&](const std::function<void(entt::entity)>& fn) { for (entt::entity e : sel) fn(e); };

    int nKelvin = 0; float kShared = 0.0f; bool kMixed = false, kf = true;
    forEach([&](entt::entity e) {
        float kv = L(e).ColorTempK;
        if (kv > 0.0f) nKelvin++;
        if (kf) { kShared = kv; kf = false; } else if (std::fabs(kv - kShared) > 0.5f) kMixed = true;
    });
    const float innerSp = ImGui::GetStyle().ItemInnerSpacing.x;
    PropertyLabel("Color", "Sets the color on every selected light. 'K' drives it from a temperature."); // #19
    if (nKelvin == count) {
        float k = (!kMixed && kShared > 0.0f) ? kShared : 6500.0f;
        KelvinBarResult kr = KelvinBar("##mlKelvin", k, kMixed);
        if (kr.activated) m_Ed.StageUndo(world);
        if (kr.changed) forEach([&](entt::entity e) { L(e).ColorTempK = k; L(e).Color = KelvinToRGB(k); });
        if (kr.deactivated) m_Ed.CommitStagedUndo(world, "Set Light Color Temperature"); // #19
        ImGui::SameLine(0.0f, innerSp);
        if (ActionButton("RGB##mlKelvinOff", "Switch this selection to a direct RGB color")) { // #19
            m_Ed.PushUndo(world, "Set Light Color"); // #19
            forEach([&](entt::entity e) { L(e).ColorTempK = 0.0f; });
        }
    } else {
        glm::vec3 col(1.0f); bool colMixed = false, cf = true;
        forEach([&](entt::entity e) {
            glm::vec3 c = L(e).Color;
            if (cf) { col = c; cf = false; return; }
            for (int a = 0; a < 3; ++a) if (std::fabs(c[a] - col[a]) > 1.0e-4f) colMixed = true;
        });
        glm::vec3 colEdit = col;
        bool colChanged = EditorUI::ColorEditLinear("##mlcol", &colEdit.x, ImGuiColorEditFlags_NoInputs);
        if (ImGui::IsItemActivated()) m_Ed.StageUndo(world);
        if (colChanged) forEach([&](entt::entity e) { L(e).Color = colEdit; });
        if (ImGui::IsItemDeactivatedAfterEdit()) m_Ed.CommitStagedUndo(world, "Set Light Color");
        ImGui::SameLine(0.0f, innerSp);
        if (ActionButton("K##mlKelvinOn", "Drive this selection's color from a temperature (Kelvin)")) { // #19
            m_Ed.PushUndo(world, "Set Light Color Temperature"); // #19
            forEach([&](entt::entity e) { L(e).ColorTempK = 6500.0f; L(e).Color = KelvinToRGB(6500.0f); });
        }
        if (colMixed) { ImGui::SameLine(); ImGui::TextDisabled("(mixed)"); }
    }
}

// Multi-select counterpart: `sel` is every selected entity that has the component.
void InspectorPanel::DrawReflectedComponentExtraMulti(const char* componentName, World& world,
                                                   const std::vector<entt::entity>& sel,
                                                   ReflectExtraPhase phase) {
    using ExtraFn = void (InspectorPanel::*)(World&, const std::vector<entt::entity>&, ReflectExtraPhase);
    static const std::unordered_map<std::string_view, ExtraFn> kExtras = {
        {"Rigidbody", &InspectorPanel::DrawRigidbodyExtraMulti},
        {"Light", &InspectorPanel::DrawLightExtraMulti},
    };
    static const bool s_Checked = (CheckExtraNames(kExtras, "Inspector multi-select extras"), true);
    (void)s_Checked;
    const auto it = kExtras.find(componentName);
    if (it != kExtras.end()) (this->*it->second)(world, sel, phase);
}

void InspectorPanel::DrawAddComponentMenu(World& world, AssetLibrary& assets, entt::entity entity) {
    ImGui::Dummy(ImVec2(0.0f, EditorTheme::Px(4.0f)));
    if (SecondaryButton(ICON_FA_PLUS "  Add Component", ImVec2(-FLT_MIN, ImGui::GetFrameHeight() + EditorTheme::Px(4.0f)))) {
        m_AddComponentFilter[0] = '\0';
        m_AddComponentFilterFocus = true;
        ImGui::OpenPopup("##AddComponentPopup");
    }
    if (!ImGui::BeginPopup("##AddComponentPopup")) return;

    // Type-to-filter (#236). Focused on open; Esc clears it before it closes the popup.
    if (m_AddComponentFilterFocus) { ImGui::SetKeyboardFocusHere(); m_AddComponentFilterFocus = false; }
    SearchField("##AddComponentFilter", m_AddComponentFilter, sizeof(m_AddComponentFilter), "Search components",
                260.0f * m_Ed.m_UIScale);
    if (ImGui::IsItemDeactivated() && ImGui::IsKeyPressed(ImGuiKey_Escape)) m_AddComponentFilter[0] = '\0';
    ImGui::Separator();
    const std::string filter = m_AddComponentFilter;

    auto& registry = world.Registry;
    // Greyed out rather than hidden when already present, so the menu's contents (i.e. what the
    // engine actually supports) stay the same every time it's opened.
    auto entry = [&](const char* icon, const char* label, bool alreadyHas, const std::function<void()>& add) {
        if (!filter.empty() && !MatchesFilter(filter, label)) return;
        std::string text = std::string(icon) + "  " + label;
        if (ImGui::MenuItem(text.c_str(), nullptr, false, !alreadyHas)) {
            m_Ed.PushUndo(world, std::string("Add ") + label);
            add();
        }
    };
    // Category headings are noise once a filter narrows the list to a handful of rows.
    auto section = [&](const char* title) { if (filter.empty()) EditorUIPrimitives::SectionHeader(title); };
    // #302: reflection-registered components slot into these same headings via
    // ReflectComponent::Category — so e.g. Light lists under "Rendering", not "Scripts".
    // GenericInspector == false components (Mesh Renderer) keep their own hand-coded entry below.
    auto anyReflectedIn = [&](const char* cat) {
        for (const auto& rc : ComponentRegistry::All())
            if (rc.Meta.GenericInspector && std::strcmp(rc.Meta.Category, cat) == 0) return true;
        return false;
    };
    auto reflectedFor = [&](const char* cat) {
        for (const auto& rc : ComponentRegistry::All())
            if (rc.Meta.GenericInspector && std::strcmp(rc.Meta.Category, cat) == 0)
                entry(rc.Meta.Icon, rc.Meta.Name, rc.Has(registry, entity),
                      [&] { rc.Add(registry, entity); });
    };

    section("Rendering");
    // Restores the mesh the entity had before "Mesh Renderer" was removed (DetachedMeshComponent),
    // or a fresh cube if there's nothing to restore — the section's own drop target (drag a Model
    // from the Asset Browser onto it) then repoints it.
    entry(ICON_FA_DRAW_POLYGON, "Mesh Renderer", registry.all_of<RenderableComponent>(entity),
        [&] {
            RenderAssetTable& table = RenderAssetsOf(registry);
            RenderableComponent rc;
            if (auto* detached = registry.try_get<DetachedMeshComponent>(entity)) {
                rc.ModelId = detached->ModelId; // read before the remove: the table keeps it while the renderer names it
                registry.remove<DetachedMeshComponent>(entity);
            }
            if (!table.Get(rc.ModelId)) rc.ModelId = table.AddModel(assets.CreatePrimitive("cube"));
            registry.emplace<RenderableComponent>(entity, rc);
        });
    reflectedFor("Rendering"); // Light (#302 Wave 2b)

    section("Physics");
    reflectedFor("Physics"); // Rigidbody and Collider (#6 item 1) list here

    // #184: reflection-registered components. Adding one to ComponentRegistry puts it here with
    // no edit to this menu.
    if (anyReflectedIn("Scripts")) {
        section("Scripts");
        reflectedFor("Scripts");
    }

    // Every other category (Gameplay: First Person Controller, Openable ...), in the
    // order they were registered - a component in a new category is never missing from the menu.
    std::vector<const char*> others;
    for (const auto& rc : ComponentRegistry::All()) {
        const char* cat = rc.Meta.Category;
        if (!rc.Meta.GenericInspector) continue;
        bool known = false;
        for (const char* k : {"Rendering", "Physics", "Audio", "Scripts"}) known = known || std::strcmp(cat, k) == 0;
        for (const char* o : others) known = known || std::strcmp(cat, o) == 0;
        if (!known) others.push_back(cat);
    }
    for (const char* cat : others) {
        section(cat);
        reflectedFor(cat);
    }

    ImGui::EndPopup();
}
