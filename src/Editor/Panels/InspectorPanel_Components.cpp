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


// The body of one reflected component for one entity: the Top extras, every visible field (grouped into TreeNodes, VisibleIf
// honoured), then the Bottom extras. No header - the caller owns that (the Inspector's
// BeginComponentSection, or a pinned component window's title bar).
void InspectorPanel::DrawReflectedComponentFields(World& world, AssetLibrary& assets, const RegisteredComponent& rc, entt::entity entity) {
    void* fbase = rc.Get(world.Registry, entity);
    if (!fbase) return;
    DrawReflectedComponentExtra(rc.Meta.Name, world, entity, ReflectExtraPhase::Top);
    // #6 Defect #44 — a one-element selection so the field switch below (shared with
    // multi-select) takes its no-mixed-value path; see DrawReflectedField. Visibility (VisibleIf,
    // conditions) and greying out (ReadOnly, EnableIf) are resolved there too.
    const std::vector<entt::entity> selOne{entity};
    // Draws the fields whose Tab equals `tab` (nullptr = untabbed), in order, grouping each run
    // of consecutive fields with the same Group into one TreeNode.
    auto drawFields = [&](const char* tab) {
        const char* openGroup = nullptr; // current TreeNode group, nullptr = none
        bool groupNodeOpen = true;       // false = current group's node is collapsed
        for (const ReflectField& f : rc.Meta.Fields) {
            const bool inTab = tab ? (f.Tab && std::strcmp(f.Tab, tab) == 0) : f.Tab == nullptr;
            if (!inTab) continue;
            // Group transitions: close the previous node, open the next.
            if (f.Group != openGroup) {
                if (openGroup && groupNodeOpen) ImGui::TreePop();
                openGroup = f.Group;
                if (openGroup) {
                    ImGui::Spacing();
                    // Separate groups can share a display label (e.g. several Arms groups).
                    // Use their first field's stable key for independent IDs and open state.
                    const std::string groupId=std::string("##group:")+(f.Key?f.Key:f.Name);
                    groupNodeOpen = ImGui::TreeNodeEx(groupId.c_str(), ImGuiTreeNodeFlags_SpanAvailWidth, "%s", openGroup);
                }
            }
            if (openGroup && !groupNodeOpen) continue; // collapsed group — skip its fields
            if (f.EditorHidden) continue;              // drawn by DrawReflectedComponentExtra
            DrawReflectedField(world, assets, rc, f, selOne);
        }
        if (openGroup && groupNodeOpen) ImGui::TreePop();
    };
    drawFields(nullptr);

    // vInspector tabs: one tab per distinct Tab name, in first-use order.
    const char* tabs[16];
    int tabCount = 0;
    for (const ReflectField& f : rc.Meta.Fields) {
        if (!f.Tab || f.EditorHidden || tabCount == 16) continue;
        bool seen = false;
        for (int i = 0; i < tabCount && !seen; ++i) seen = std::strcmp(tabs[i], f.Tab) == 0;
        if (!seen) tabs[tabCount++] = f.Tab;
    }
    if (tabCount > 0) {
        ImGui::Spacing();
        if (ImGui::BeginTabBar("##fieldTabs", ImGuiTabBarFlags_FittingPolicyScroll)) {
            for (int i = 0; i < tabCount; ++i) {
                if (ImGui::BeginTabItem(tabs[i])) {
                    drawFields(tabs[i]);
                    ImGui::EndTabItem();
                }
            }
            ImGui::EndTabBar();
        }
    }

    // vInspector computed lines (ShowInInspector for C++).
    for (const ReflectStatic& st : rc.Meta.Statics) {
        if (!st.Value) continue;
        char buf[256];
        buf[0] = '\0';
        st.Value(world, entity, fbase, buf, sizeof(buf));
        PropertyLabel(st.Label, st.Tooltip);
        ImGui::TextDisabled("%s", buf);
    }
    // vInspector buttons: one undo step each.
    if (!rc.Meta.Buttons.empty()) {
        ImGui::Spacing();
        for (std::size_t i = 0; i < rc.Meta.Buttons.size(); ++i) {
            const ReflectButton& b = rc.Meta.Buttons[i];
            if (!b.Invoke) continue;
            char label[128];
            std::snprintf(label, sizeof(label), "%s%s%s", b.Icon ? b.Icon : "", b.Icon ? "  " : "", b.Label);
            ImGui::PushID((int)i);
            if (b.Color) {
                const ImVec4 c = ImGui::ColorConvertU32ToFloat4(b.Color);
                ImGui::PushStyleColor(ImGuiCol_Text, c);
            }
            const bool clicked = EditorUIPrimitives::SecondaryButton(label, ImVec2(-FLT_MIN, 0.0f));
            if (b.Color) ImGui::PopStyleColor();
            if (b.Tooltip && ImGui::IsItemHovered()) EditorUI::SetTooltip("%s", b.Tooltip);
            if (clicked && rc.Has(world.Registry, entity)) {
                m_Ed.PushUndo(world, b.Label);
                b.Invoke(world, entity, rc.Get(world.Registry, entity), b.Arg);
            }
            ImGui::PopID();
        }
    }
    DrawReflectedComponentExtra(rc.Meta.Name, world, entity, ReflectExtraPhase::Bottom);
}

void InspectorPanel::PasteComponentFromClip(World& world, entt::entity entity) {
    if (m_Ed.m_ComponentClipApply && world.Registry.valid(entity)) m_Ed.m_ComponentClipApply(m_Ed, world, entity);
}

// --- #178 Preset assets ---------------------------------------------------------------------
// A preset is a small JSON file holding one component reflected fields, in the same encoding
// scenes use (SceneSerializer::ComponentToPresetJson), so an asset reference inside a preset
// follows its GUID exactly like a scene reference does. Presets live in project/presets and are
// ordinary assets: the Asset Browser lists them, Rename renames them, Delete from Disk removes
// them.
std::vector<std::pair<std::string, std::string>> InspectorPanel::PresetsForComponent(const std::string& component) const {
    std::vector<std::pair<std::string, std::string>> out;
    if (component.empty()) return out;
    std::error_code ec;
    const std::filesystem::path dir = ProjectPaths::Resolve("presets");
    if (!std::filesystem::exists(dir, ec) || ec) return out;
    for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
        if (ec) break;
        if (!entry.is_regular_file(ec) || ec) continue;
        if (entry.path().extension() != ".preset") continue;
        std::ifstream f(entry.path());
        if (!f.is_open()) continue;
        const std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        if (SceneSerializer::PresetComponentName(text) != component) continue; // a preset for another component
        out.emplace_back(entry.path().stem().string(), entry.path().string());
    }
    std::sort(out.begin(), out.end());
    return out;
}

std::string InspectorPanel::SaveComponentPreset(const World& world, entt::entity entity, const char* component) {
    const std::string name = component ? component : "";
    const std::string text = SceneSerializer::ComponentToPresetJson(world, entity, component);
    if (text.empty()) {
        Log::Error("Preset: " + name + " cannot be saved as a preset (not a reflected component).");
        return {};
    }
    std::error_code ec;
    const std::filesystem::path dir = ProjectPaths::Resolve("presets");
    std::filesystem::create_directories(dir, ec);
    if (ec) { Log::Error("Preset: could not create " + dir.string() + "."); return {}; }

    // Never overwrite an existing preset: saving the same component twice makes a second one,
    // the way Unity Save Preset does. Rename it in the Asset Browser to something meaningful.
    std::filesystem::path path;
    for (int n = 0; n < 1000; ++n) {
        const std::string file = name + (n == 0 ? "" : " " + std::to_string(n + 1)) + ".preset";
        path = dir / file;
        if (!std::filesystem::exists(path, ec)) break;
        path.clear();
    }
    if (path.empty()) { Log::Error("Preset: too many presets named after this component."); return {}; }

    if (!AtomicFile::WriteBytes(path, text, /*binary=*/false)) {
        Log::Error("Preset: could not write " + path.string() + ".");
        return {};
    }
    AssetDatabase::EnsureGuid(path.string()); // gets a .meta like any other asset
    // Asset context, so double-clicking the Console line reveals the file in the Asset Browser.
    Log::Info("Preset: saved " + path.filename().string() + ". Rename it in the Asset Browser.",
              LogContext::Asset(path.string()));
    return path.string();
}

// --- Component sections -----------------------------------------------------------------------
namespace {
const RegisteredComponent* RegisteredByName(const char* name) {
    if (!name) return nullptr;
    for (const auto& rc : ComponentRegistry::All())
        if (std::strcmp(rc.Meta.Name, name) == 0) return &rc;
    return nullptr;
}

// The Bool field named exactly "Enabled" many components carry (IK Rig, Audio Listener, ...):
// what dims a header when off.
const ReflectField* FindEnabledField(const ReflectComponent& meta) {
    for (const ReflectField& f : meta.Fields)
        if (f.Type == ReflectFieldType::Bool && f.Name && std::strcmp(f.Name, "Enabled") == 0) return &f;
    return nullptr;
}
} // namespace

bool InspectorPanel::IsKeptAfterPlay(int order, const char* component) const {
    for (const auto& k : m_Ed.m_PlayKeep)
        if (k.Order == order && k.Component == component) return true;
    return false;
}

void InspectorPanel::ToggleKeepAfterPlay(int order, const char* component) {
    for (auto it = m_Ed.m_PlayKeep.begin(); it != m_Ed.m_PlayKeep.end(); ++it)
        if (it->Order == order && it->Component == component) { m_Ed.m_PlayKeep.erase(it); return; }
    m_Ed.m_PlayKeep.push_back(KeepAfterPlay::Request{order, component});
}

bool InspectorPanel::BeginComponentSection(const char* icon,
    const char* label, bool removable, bool& removedOut, const char* tooltip,
    bool* resetOut, bool* copyOut, bool* pasteOut, bool* prefabRevertOut, bool* prefabApplyOut,
    bool* savePresetOut, std::string* applyPresetOut, entt::entity entity) {
    removedOut = false;
    if (resetOut) *resetOut = false;
    if (copyOut)  *copyOut = false;
    if (pasteOut) *pasteOut = false;
    if (savePresetOut) *savePresetOut = false;
    if (applyPresetOut) applyPresetOut->clear();
    if (prefabRevertOut) *prefabRevertOut = false;
    if (prefabApplyOut)  *prefabApplyOut = false;

    const EditorSettings& es = EditorSettings::Get();

    // Object context: only on the single-select path, and only for registry components (plus
    // Transform), for Keep Changes After Play and the Enabled dimming.
    World* world = m_InspectorWorld;
    const bool objectCtx = entity != entt::null && world && world->Registry.valid(entity);
    const RegisteredComponent* rc = objectCtx ? RegisteredByName(label) : nullptr;
    const bool isTransform = objectCtx && std::strcmp(label, KeepAfterPlay::kTransform) == 0;
    const bool keepableKind = (rc && rc->Meta.GenericSerialize) || isTransform;
    const auto* orderComp = objectCtx ? world->Registry.try_get<OrderComponent>(entity) : nullptr;
    const int order = orderComp ? orderComp->Value : -1;
    const bool keepable = m_Ed.m_InPlayMode && order >= 0 && keepableKind;
    const bool kept = keepable && IsKeptAfterPlay(order, label);
    bool disabledComp = false; // an "Enabled" field that is off dims the header
    if (rc && rc->Has(world->Registry, entity))
        if (const ReflectField* ef = FindEnabledField(rc->Meta))
            disabledComp = !*reinterpret_cast<const bool*>(ef->Address(rc->Get(world->Registry, entity)));

    std::string header = std::string(icon) + "  " + label;
    // The component's title bar: a raised strip with a chevron, the component's icon (the accent while
    // open) and its name, drawn by hand so it can sit flush with the card below it. Its open state
    // lives in the same ImGui storage slot CollapsingHeader used (keyed by the label), so every
    // component starts collapsed and keeps its state for the session. AllowOverlap lets the ... and
    // x buttons drawn on the same row receive their clicks.
    const ImGuiID headerId = ImGui::GetID(header.c_str());
    ImGuiStorage* storage = ImGui::GetStateStorage();
    bool open = storage->GetInt(headerId, 0) != 0 || m_Ed.m_ExpandAllComponents;

    const ImVec2 hp = ImGui::GetCursorScreenPos();
    const float hw = ImGui::GetContentRegionAvail().x;
    const float hh = ImGui::GetFrameHeight() + EditorTheme::Px(4.0f);

    ImGui::SetNextItemAllowOverlap();
    const bool headerClicked = ImGui::InvisibleButton(header.c_str(), ImVec2(hw, hh));
    const bool headerActive = ImGui::IsItemActive();
    if (headerClicked) {
        open = !open;
        storage->SetInt(headerId, open ? 1 : 0);
    }

    // Right-click anywhere on the header row -> the actions menu (#236). Registered here while
    // the header is the last item; the popup body is drawn a few lines down.
    ImGui::OpenPopupOnItemClick(header.c_str(), ImGuiPopupFlags_MouseButtonRight);
    const bool barHovered = ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) &&
        ImGui::IsMouseHoveringRect(hp, ImVec2(hp.x + hw, hp.y + hh));
    {
        namespace T = EditorTheme;
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const bool hov = ImGui::IsItemHovered();
        const float r = T::Px(3.0f);
        const ImVec2 hmax(hp.x + hw, hp.y + hh);
        const ImDrawFlags corners = open ? ImDrawFlags_RoundCornersTop : ImDrawFlags_RoundCornersAll;
        const ImVec4 bg = headerActive ? T::Pressed : (hov ? T::Hover : T::Raised);
        dl->AddRectFilled(hp, hmax, T::U32(bg), r, corners);
        const float cy = std::floor(hp.y + hh * 0.5f);
        EditorUIPrimitives::DrawChevron(dl, ImVec2(std::floor(hp.x + T::Px(10.0f)) + 0.5f, cy + 0.5f), T::Px(8.0f),
                                        open ? 1.5707963f : 0.0f, T::U32(hov ? T::Secondary : T::Dim));
        const ImVec2 is = ImGui::CalcTextSize(icon);
        const float ix = hp.x + T::Px(22.0f);
        const ImVec4 iconCol = disabledComp ? T::Dim : (open ? T::Accent : T::Secondary);
        dl->AddText(ImVec2(ix, std::floor(cy - is.y * 0.5f)), T::U32(iconCol), icon);
        // The name, cut with an ellipsis before the status pills and the ... / x buttons.
        const ImVec2 ls = ImGui::CalcTextSize(label);
        const float lx = ix + std::max(is.x, ImGui::GetFontSize()) + T::Px(8.0f);
        const float btnReserve = ImGui::GetFrameHeight() * ((removable ? 1.0f : 0.0f) + 1.0f) + T::Px(8.0f);
        float lmax = hp.x + hw - btnReserve;
        // Status, right to left: KEEP (kept after Play), OFF (its Enabled field is off).
        auto pill = [&](const char* text, ImVec4 col) {
            const ImVec2 ps = EditorUIPrimitives::StatusPillSize(text);
            lmax -= ps.x + T::Px(6.0f);
            EditorUIPrimitives::DrawStatusPill(dl, ImVec2(std::floor(lmax + T::Px(3.0f)), std::floor(cy - ps.y * 0.5f)), text, col);
        };
        if (kept) pill("KEEP", T::Accent);
        if (disabledComp) pill("OFF", T::Secondary);
        EditorUIPrimitives::TextEllipsis(dl, ImVec2(lx, std::floor(cy - ls.y * 0.5f)), lmax,
                                         T::U32(disabledComp ? T::Secondary : T::Text), label);
    }
    const bool headerHovered = ImGui::IsItemHovered();
    // Defect #25/#35 — a plain near-cursor tooltip can land on the section's own body (BeginChild
    // starts right below this header), so it is anchored above the header instead (bottom-left
    // pinned to the header's top-left) where there is room.
    if (tooltip && headerHovered && es.ShowTooltips) {
        const ImVec2 headerMin = ImGui::GetItemRectMin();
        if (headerMin.y > 60.0f * m_Ed.m_UIScale) {
            ImGui::SetNextWindowPos(headerMin, ImGuiCond_Always, ImVec2(0.0f, 1.0f));
            ImGui::BeginTooltip();
            ImGui::TextUnformatted(tooltip);
            ImGui::EndTooltip();
        } else {
            EditorUI::SetTooltip("%s", tooltip);
        }
    }

    // #6 item 5 — a visible "..." button opens the same popup as right-clicking the header.
    const bool hasMenu = resetOut || copyOut || pasteOut || removable || prefabRevertOut || prefabApplyOut || keepable;
    const float headerBtnY = hp.y + (hh - ImGui::GetFrameHeight()) * 0.5f; // centred on the taller bar
    if (hasMenu) {
        const float bw = ImGui::GetFrameHeight();
        const float removeReserve = removable ? bw : 0.0f;
        ImGui::SameLine(ImGui::GetWindowContentRegionMax().x - removeReserve - bw - EditorTheme::Px(2.0f));
        ImGui::SetCursorScreenPos(ImVec2(ImGui::GetCursorScreenPos().x, headerBtnY));
        ImGui::PushID(label);
        ImGui::PushID("##moreActions");
        const bool moreClicked = ActionButton(ICON_FA_ELLIPSIS_VERTICAL, "More actions", false, ImVec2(bw, 0.0f));
        ImGui::PopID();
        ImGui::PopID();
        // OpenPopup must be called at the same ID-stack depth as OpenPopupOnItemClick/BeginPopup
        // below (both resolve header.c_str() with no extra PushID active).
        if (moreClicked) ImGui::OpenPopup(header.c_str());
    }

    if (removable && barHovered) {
        // Right-aligned remove control on the header's line while the title bar is hovered (the
        // right-click menu also offers Remove). A quiet glyph that turns red under the cursor (#156).
        const float bw = ImGui::GetFrameHeight();
        ImGui::SameLine(ImGui::GetWindowContentRegionMax().x - bw - EditorTheme::Px(2.0f));
        ImGui::SetCursorScreenPos(ImVec2(ImGui::GetCursorScreenPos().x, headerBtnY));
        ImGui::PushID(label);
        if (DangerIconButton(ICON_FA_XMARK, "Remove this component", ImVec2(bw, 0.0f))) removedOut = true;
        ImGui::PopID();
    }

    // Actions menu opened by the right-click registered just after the header above (#236).
    // Reset only appears when the caller opted in with resetOut (it owns what "default" means
    // for its type).
    if (ImGui::BeginPopup(header.c_str())) {
        if (resetOut && ImGui::MenuItem(ICON_FA_ROTATE_LEFT "  Reset")) *resetOut = true;
        if (copyOut && ImGui::MenuItem(ICON_FA_COPY "  Copy Component")) *copyOut = true;
        if (pasteOut) {
            const bool canPaste = m_Ed.m_ComponentClipKind == label;
            if (ImGui::MenuItem(ICON_FA_PASTE "  Paste Component Values", nullptr, false, canPaste))
                *pasteOut = true;
        }
        if (keepable && ImGui::MenuItem(ICON_FA_THUMBTACK "  Keep Changes After Play", nullptr, kept))
            ToggleKeepAfterPlay(order, label);
        // #178 - Preset assets: save this component's current values, or stamp a saved set back
        // on. Only offered for generically-serialised components (the caller decides by passing
        // these), since a preset is the scene's own field encoding.
        if (savePresetOut || applyPresetOut) {
            ImGui::Separator();
            if (savePresetOut && ImGui::MenuItem(ICON_FA_FLOPPY_DISK "  Save Preset")) *savePresetOut = true;
            if (applyPresetOut) {
                // Read when the menu opens (every .preset file is opened and parsed), not every frame it stays open.
                static std::string s_PresetsFor;
                static std::vector<std::pair<std::string, std::string>> s_Presets;
                if (ImGui::IsWindowAppearing() || s_PresetsFor != label) {
                    s_PresetsFor = label;
                    s_Presets = PresetsForComponent(s_PresetsFor);
                }
                const auto& presets = s_Presets;
                if (ImGui::BeginMenu(ICON_FA_SLIDERS "  Apply Preset", !presets.empty())) {
                    for (const auto& [name, path] : presets)
                        if (ImGui::MenuItem(name.c_str())) *applyPresetOut = path;
                    ImGui::EndMenu();
                }
                if (presets.empty() && ImGui::IsItemHovered())
                    EditorUI::SetTooltip("No saved presets for this component yet - use Save Preset first.");
            }
        }
        if ((resetOut || copyOut || pasteOut || savePresetOut || keepable) && removable) ImGui::Separator();
        if (removable && ImGui::MenuItem(ICON_FA_XMARK "  Remove Component")) removedOut = true;
        if (prefabRevertOut || prefabApplyOut) {
            ImGui::Separator();
            ImGui::TextDisabled("Added on top of the prefab");
            if (prefabRevertOut && ImGui::MenuItem(ICON_FA_ARROW_ROTATE_LEFT "  Revert to Prefab"))
                *prefabRevertOut = true;
            if (prefabApplyOut && ImGui::MenuItem(ICON_FA_BOX_ARCHIVE "  Apply to Prefab"))
                *prefabApplyOut = true;
        }
        ImGui::EndPopup();
    }

    const bool showBody = open && !removedOut;
    m_ComponentSectionIsCard = false;
    if (showBody) {
        // The body hangs under its title bar as one card: the Card surface, a hairline edge, the
        // title bar's width, no gap between them.
        ImGui::SetCursorScreenPos(ImVec2(hp.x, hp.y + hh));
        // A component switched off (its Enabled field) dims its body as well as its header.
        m_CurSectionAlpha = disabledComp;
        if (m_CurSectionAlpha) ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * 0.55f);
        ImGui::PushStyleColor(ImGuiCol_ChildBg, EditorTheme::Card);
        ImGui::PushStyleColor(ImGuiCol_Border,  EditorTheme::Hairline);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10.0f * m_Ed.m_UIScale, 8.0f * m_Ed.m_UIScale));
        ImGui::BeginChild(label, ImVec2(0.0f, 0.0f),
                          ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysUseWindowPadding);
        m_ComponentSectionIsCard = true;
    } else {
        ImGui::Dummy(ImVec2(0.0f, EditorTheme::Px(1.0f)));
    }
    return showBody; // callers must call EndComponentSection() whenever this returns true
}

void InspectorPanel::EndComponentSection() {
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(2);
    if (m_CurSectionAlpha) ImGui::PopStyleVar();
    m_CurSectionAlpha = false;
    m_ComponentSectionIsCard = false;
    ImGui::Dummy(ImVec2(0.0f, EditorTheme::Px(4.0f)));
}

namespace {
// Apply to Prefab. Returns the .prefab written (empty when nothing was): the caller queues the
// refresh that rebuilds every instance of it from the new file (EditorLayer::RefreshPrefabInstances),
// so the instances that weren't overriding the field pick the value up and the ones that were keep
// theirs. Left alone, they kept the old value, which the next save stored as an override.
std::string ApplyPrefabFieldToInstances(World& world, entt::entity entity, const char* component, const char* field) {
    std::string source;
    for (entt::entity cur = entity; cur != entt::null && world.Registry.valid(cur);) {
        if (const auto* pi = world.Registry.try_get<PrefabInstanceComponent>(cur)) { source = pi->SourcePath; break; }
        const auto* h = world.Registry.try_get<HierarchyComponent>(cur);
        cur = h ? h->Parent : entt::null;
    }
    return SceneSerializer::ApplyPrefabField(world, entity, component, field) ? source : std::string();
}
} // namespace

// #302 Part B — the body of the right-click override menu (caller has already Begun the popup).
// Shared by the reflected-field labels, the Transform rows and the Name field.
void InspectorPanel::PrefabFieldMenu(World& world, entt::entity entity, const char* component,
                                  const char* field) {
    ImGui::TextDisabled("Overridden from prefab");
    ImGui::Separator();
    if (ImGui::MenuItem(ICON_FA_ARROW_ROTATE_LEFT "  Revert to Prefab")) {
        m_Ed.PushUndo(world, "Revert to Prefab");
        if (m_Ed.m_AssetsPtr)
            SceneSerializer::RevertPrefabField(world, entity, component, field);
    }
    if (ImGui::MenuItem(ICON_FA_BOX_ARCHIVE "  Apply to Prefab")) {
        m_Ed.PushUndo(world, "Apply to Prefab"); // one step with the .prefab write, which the file journal joins
        if (const std::string src = ApplyPrefabFieldToInstances(world, entity, component, field); !src.empty()) m_Ed.QueuePrefabRefresh(src, /*joinUndo*/true);
    }
    if (ImGui::IsItemHovered())
        EditorUI::SetTooltip("Write this value into the .prefab file. Other instances that\n"
                             "don't override it follow it. Undo puts the file back.");
}

// #315 — multi-select counterparts of the helpers above.
bool InspectorPanel::AnyPrefabFieldOverridden(World& world, const std::vector<entt::entity>& sel,
                                           const char* component, const char* field) {
    for (entt::entity e : sel)
        if (SceneSerializer::IsPrefabFieldOverridden(world, e, component, field))
            return true;
    return false;
}

void InspectorPanel::PrefabFieldMenuMulti(World& world, const std::vector<entt::entity>& sel,
                                       const char* component, const char* field) {
    int n = 0;
    for (entt::entity e : sel)
        if (SceneSerializer::IsPrefabFieldOverridden(world, e, component, field)) ++n;
    ImGui::TextDisabled("Overridden from prefab on %d of %d selected", n, (int)sel.size());
    ImGui::Separator();
    if (ImGui::MenuItem(ICON_FA_ARROW_ROTATE_LEFT "  Revert to Prefab")) {
        m_Ed.PushUndo(world, "Revert to Prefab");
        if (m_Ed.m_AssetsPtr)
            for (entt::entity e : sel)
                if (SceneSerializer::IsPrefabFieldOverridden(world, e, component, field))
                    SceneSerializer::RevertPrefabField(world, e, component, field);
    }
    if (ImGui::MenuItem(ICON_FA_BOX_ARCHIVE "  Apply to Prefab")) {
        m_Ed.PushUndo(world, "Apply to Prefab");
        for (entt::entity e : sel)
            if (SceneSerializer::IsPrefabFieldOverridden(world, e, component, field))
                if (const std::string src = ApplyPrefabFieldToInstances(world, e, component, field); !src.empty()) m_Ed.QueuePrefabRefresh(src, /*joinUndo*/true);
    }
    if (ImGui::IsItemHovered())
        EditorUI::SetTooltip("Write each selected instance's value into its .prefab file.\n"
                             "Other instances that don't override it follow it. Undo puts the file back.");
}

void InspectorPanel::PrefabOverrideLabelMulti(World& world, const std::vector<entt::entity>& sel,
                                           const char* component, const char* field,
                                           const char* label, const char* tooltip) {
    const bool overridden = AnyPrefabFieldOverridden(world, sel, component, field);
    PropertyLabel(label, tooltip, overridden);
    if (overridden) {
        // These labels are drawn INSIDE the field loop's PushID(f.Name) scope, where
        // IsItemClicked(right) is unreliable (same gotcha B2b hit) — OpenPopupOnItemClick is the
        // robust form. The id must be unique per (component,field); "M" suffix keeps it distinct
        // from the single-select popup id.
        const std::string popupId = std::string(component) + "\x1f" + field + "\x1fM";
        ImGui::OpenPopupOnItemClick(popupId.c_str(), ImGuiPopupFlags_MouseButtonRight);
        if (ImGui::BeginPopup(popupId.c_str())) {
            PrefabFieldMenuMulti(world, sel, component, field);
            ImGui::EndPopup();
        }
    }
}
