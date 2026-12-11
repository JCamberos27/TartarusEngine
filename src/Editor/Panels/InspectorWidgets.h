#pragma once
// The Inspector's row widgets (drag fields, multi-edit rows, Kelvin bar, prefab-override gutters): free functions the
// panel's several .cpp files share. Header-only so each file gets the same definitions.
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



namespace InspectorWidgets {

// Approximate blackbody colour (linear RGB, normalised so the brightest channel is 1) for a
// colour temperature in Kelvin. Cheap piecewise fit — good enough for authoring a warm lamp vs
// a cool overcast sky; not a physically exact locus. Clamped to 1000-40000 K.
inline glm::vec3 KelvinToRGB(float kelvin) {
    float t = std::clamp(kelvin, 1000.0f, 40000.0f) / 100.0f;
    float r, g, b;
    if (t <= 66.0f) {
        r = 1.0f;
        g = std::clamp(0.39008157f * std::log(std::max(t, 1e-3f)) - 0.63184144f, 0.0f, 1.0f);
    } else {
        r = std::clamp(1.29293618f * std::pow(t - 60.0f, -0.1332047592f), 0.0f, 1.0f);
        g = std::clamp(1.12989086f * std::pow(t - 60.0f, -0.0755148492f), 0.0f, 1.0f);
    }
    if (t >= 66.0f)      b = 1.0f;
    else if (t <= 19.0f) b = 0.0f;
    else                 b = std::clamp(0.54320679f * std::log(t - 10.0f) - 1.19625408f, 0.0f, 1.0f);
    return glm::vec3(r, g, b);
}

// The colour-temperature drag bar: the strip IS the 1500-15000 K blackbody spectrum, drag
// anywhere on it to set `k`. One InvisibleButton so it sits on the row PropertyLabel() opened
// (a plain slider under a Dummy drops to the window's left edge). Reserves room for a trailing
// button — caller draws that with SameLine. `mixed` shows an em-dash instead of a marker for a
// multi-selection whose temperatures differ. Shared by the single- and multi-light Inspectors.
struct KelvinBarResult { bool changed = false; bool activated = false; bool deactivated = false; };
inline KelvinBarResult KelvinBar(const char* id, float& k, bool mixed = false) {
    KelvinBarResult r;
    constexpr float kKMin = 1500.0f, kKMax = 15000.0f;
    k = std::clamp(k, kKMin, kKMax);
    const float innerSp = ImGui::GetStyle().ItemInnerSpacing.x;
    const float btnW = ImGui::CalcTextSize("RGB").x + ImGui::GetStyle().FramePadding.x * 2.0f;
    const float barW = std::max(40.0f * EditorTheme::Scale(), ImGui::GetContentRegionAvail().x - btnW - innerSp);
    const float barH = ImGui::GetFrameHeight();
    const ImVec2 p = ImGui::GetCursorScreenPos();

    ImGui::InvisibleButton(id, ImVec2(barW, barH));
    r.activated = ImGui::IsItemActivated();
    if (ImGui::IsItemActive()) {
        float t = std::clamp((ImGui::GetIO().MousePos.x - p.x) / barW, 0.0f, 1.0f);
        k = kKMin + (kKMax - kKMin) * t;
        r.changed = true;
    }
    r.deactivated = ImGui::IsItemDeactivatedAfterEdit();
    if (ImGui::IsItemHovered()) EditorUI::SetTooltip("Drag to set color temperature (1500-15000 K)."); // #19

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const int kSeg = 48;
    for (int i = 0; i < kSeg; ++i) {
        float t0 = (float)i / kSeg, t1 = (float)(i + 1) / kSeg;
        glm::vec3 c0 = KelvinToRGB(kKMin + (kKMax - kKMin) * t0);
        glm::vec3 c1 = KelvinToRGB(kKMin + (kKMax - kKMin) * t1);
        ImU32 lc = ImGui::ColorConvertFloat4ToU32(ImVec4(c0.r, c0.g, c0.b, 1.0f));
        ImU32 rc = ImGui::ColorConvertFloat4ToU32(ImVec4(c1.r, c1.g, c1.b, 1.0f));
        dl->AddRectFilledMultiColor(ImVec2(p.x + barW * t0, p.y),
                                    ImVec2(p.x + barW * t1, p.y + barH), lc, rc, rc, lc);
    }
    dl->AddRect(p, ImVec2(p.x + barW, p.y + barH), IM_COL32(0, 0, 0, 130));

    char label[24];
    if (mixed) snprintf(label, sizeof(label), "\xE2\x80\x94 mixed \xE2\x80\x94");
    else {
        float hx = p.x + barW * ((k - kKMin) / (kKMax - kKMin));
        dl->AddRectFilled(ImVec2(hx - 2.0f, p.y - 1.0f), ImVec2(hx + 2.0f, p.y + barH + 1.0f), IM_COL32(20, 20, 20, 255));
        dl->AddRectFilled(ImVec2(hx - 1.0f, p.y), ImVec2(hx + 1.0f, p.y + barH), IM_COL32(255, 255, 255, 255));
        snprintf(label, sizeof(label), "%.0f K", k);
    }
    ImVec2 ts = ImGui::CalcTextSize(label);
    ImVec2 tp(p.x + (barW - ts.x) * 0.5f, p.y + (barH - ts.y) * 0.5f);
    dl->AddText(ImVec2(tp.x + 1.0f, tp.y + 1.0f), IM_COL32(0, 0, 0, 190), label);
    dl->AddText(tp, IM_COL32(255, 255, 255, 255), label);
    return r;
}

// #128 — InputText bound to a std::string that resizes as you type (ImGui's CallbackResize
// protocol), instead of a fixed char buffer.
inline bool InputTextString(const char* label, const char* hint, std::string& str) {
    auto cb = [](ImGuiInputTextCallbackData* data) -> int {
        if (data->EventFlag == ImGuiInputTextFlags_CallbackResize) {
            auto* s = static_cast<std::string*>(data->UserData);
            s->resize((size_t)data->BufTextLen);
            data->Buf = s->data();
        }
        return 0;
    };
    return ImGui::InputTextWithHint(label, hint, str.data(), str.capacity() + 1,
                                    ImGuiInputTextFlags_CallbackResize, cb, &str);
}

// Editable name field bound to a std::string, without depending on imgui_stdlib.h — copies
// into a fixed local buffer, writes back only on edit. Returns true the moment editing starts
// (for undo-snapshot timing), via activatedOut, same convention as DrawVec3Row below.
inline bool DrawNameField(const char* label, std::string& name, const char* placeholder, bool& activatedOut) {
    activatedOut = false;
    char buf[128];
    snprintf(buf, sizeof(buf), "%s", name.c_str());
    bool changed = ImGui::InputTextWithHint(label, placeholder, buf, sizeof(buf));
    if (ImGui::IsItemActivated()) activatedOut = true;
    // Strip control chars / cap length as the user types; leave end-trimming for when the field
    // is committed, so typing "Room " -> "Room 2" isn't fought mid-word.
    if (changed) name = SanitizeEntityName(buf, /*trimEnds=*/false);
    if (ImGui::IsItemDeactivatedAfterEdit()) name = SanitizeEntityName(name);
    return changed;
}


// The Unity/Blender/Unreal property-grid convention: a fixed-width label column so a field's
// name always sits at the same X position regardless of what that row's own value widget is —
// which is what actually made a component-heavy Inspector read as disorganized before this,
// since ImGui's default "label drawn after the widget" placed every row's text wherever that
// row's widget happened to end. Follow with a widget using "##..." as its own (invisible) label
// so it doesn't draw a second, differently-positioned label of its own.
// Draws `label`, then repositions the cursor `columnWidth` past wherever this line actually
// started — shared by PropertyLabel (single-widget rows) and DrawVec3Row (which needs a
// narrower column of its own, followed by three widgets instead of one). SameLine(x)'s x is
// measured from the window's left edge, NOT from the current indent, but component section
// bodies ARE indented (see BeginComponentSection) — capturing the real line-start position
// first (GetCursorPosX() already includes indent) is what keeps a column aligned at any
// indent depth instead of drifting left as sections nest.
// #6 item 7 — a coloured gutter bar in the row's left margin, for a widget whose own text isn't a
// plain ImGui item this function drew (a name field's InputText, a component header drawn
// internally by CollapsingHeader) — call right after that widget. Paired with AlignToColumn's
// `highlighted` for a plain label; this alone is the fallback for anything else.
inline void DrawOverrideGutterBar() {
    const ImVec2 mn = ImGui::GetItemRectMin(), mx = ImGui::GetItemRectMax();
    const float k = EditorTheme::Px(1.0f);
    ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(mn.x - 6.0f * k, mn.y), ImVec2(mn.x - 4.0f * k, mx.y),
        EditorTheme::U32(EditorTheme::KindPrefab), k);
}

inline void AlignToColumn(const char* label, float columnWidth, const char* tooltip = nullptr, bool highlighted = false) {
    const float lineStartX = ImGui::GetCursorPosX();
    // Labels read in the secondary colour so the values beside them stand out; a prefab override
    // (#6 item 7) reads in the prefab blue with a gutter bar in the row's left margin.
    const bool cut = EditorTheme::PropertyLabelText(label, columnWidth,
                                                    highlighted ? EditorTheme::KindPrefab : EditorTheme::Secondary);
    if (highlighted) {
        const ImVec2 mn = ImGui::GetItemRectMin(), mx = ImGui::GetItemRectMax();
        const float k = EditorTheme::Px(1.0f);
        ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(mn.x - 6.0f * k, mn.y + 3.0f * k), ImVec2(mn.x - 4.0f * k, mx.y - 3.0f * k),
                                                  EditorTheme::U32(EditorTheme::KindPrefab), k);
    }
    if (ImGui::IsItemHovered()) {
        if (tooltip && cut) EditorUI::SetTooltip("%s\n\n%s", label, tooltip);
        else if (tooltip) EditorUI::SetTooltip("%s", tooltip);
        else if (cut) EditorUI::SetTooltip("%s", label);
    }
    ImGui::SameLine(lineStartX + columnWidth);
}

// `tooltip`, when given, shows on hovering the label text itself — this is how nearly every
// field in the Inspector explains what it does and how to use it, without needing a value
// permanently on screen for it. `highlighted` marks a prefab-overridden field (#6 item 7).
// #104 / #127 — an [HDR] colour: the picker edits the hue at up to 1.0 and a separate Intensity
// field in EV (stops) scales it, like Unity's HDR colour picker, so emissive values above 1 are
// editable at all. `linear` is read and written in full (possibly > 1). activated / committed
// report the start and end of an edit across either widget, for undo staging.
inline bool HdrColorEdit(float linear[3], bool& activated, bool& committed) {
    const float maxc = std::max(linear[0], std::max(linear[1], linear[2]));
    float ev = maxc > 1.0f ? std::log2(maxc) : 0.0f;
    const float scale = std::exp2(ev);
    float base[3] = {linear[0] / scale, linear[1] / scale, linear[2] / scale};
    const float evW = ImGui::GetFontSize() * 4.5f;
    ImGui::SetNextItemWidth(-(evW + ImGui::GetStyle().ItemSpacing.x));
    bool changed = EditorUI::ColorEditLinear("##hdr", base, ImGuiColorEditFlags_DisplayHex);
    activated = ImGui::IsItemActivated();
    committed = ImGui::IsItemDeactivatedAfterEdit();
    ImGui::SameLine();
    ImGui::SetNextItemWidth(evW);
    changed |= ImGui::DragFloat("##ev", &ev, 0.05f, 0.0f, 16.0f, "%+.1f EV");
    activated |= ImGui::IsItemActivated();
    committed |= ImGui::IsItemDeactivatedAfterEdit();
    if (ImGui::IsItemHovered())
        EditorUI::SetTooltip("HDR intensity in stops: the colour is multiplied by 2^EV (0 = as picked).");
    if (changed) {
        ev = std::clamp(ev, 0.0f, 16.0f);
        const float s = std::exp2(ev);
        for (int c = 0; c < 3; ++c) linear[c] = base[c] * s;
    }
    return changed;
}

void PropertyLabel(const char* label, const char* tooltip = nullptr, bool highlighted = false);

// #102 / #113 — the non-texture surface options for shader-less materials (the Standard.shader
// path shows the same fields from its Properties{}). Edits every material in `mats`; reports the
// start / end of an edit for the caller's undo or save, like HdrColorEdit.
// One-click widgets (checkboxes, combos) change the value on the same frame the edit starts, so
// they don't mutate directly: they queue the change in `apply`, which the caller runs AFTER
// staging its undo snapshot. Mutating first meant the snapshot already held the new value and
// the edit recorded no undo step at all (#107).
struct SurfaceEdit {
    bool activated = false, committed = false;
    std::function<void()> apply;
    void Defer(std::function<void()> fn) {
        activated = committed = true;
        apply = apply ? [prev = std::move(apply), fn = std::move(fn)]() { prev(); fn(); } : std::move(fn);
    }
    void Apply() { if (apply) { apply(); apply = nullptr; } }
};
inline SurfaceEdit DrawSurfaceOptionRows(const std::vector<Material*>& mats) {
    SurfaceEdit ev;
    if (mats.empty()) return ev;
    Material& first = *mats[0];
    auto note = [&]() {
        ev.activated |= ImGui::IsItemActivated();
        ev.committed |= ImGui::IsItemDeactivatedAfterEdit();
    };
    auto vec2Row = [&](const char* label, glm::vec2 Material::* field, float speed, const char* tip) {
        PropertyLabel(label, tip);
        ImGui::PushID(label);
        glm::vec2 v = first.*field;
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::DragFloat2("##v2", &v.x, speed)) for (Material* m : mats) m->*field = v;
        note();
        ImGui::PopID();
    };
    auto floatRow = [&](const char* label, float Material::* field, float lo, float hi, const char* tip) {
        PropertyLabel(label, tip);
        ImGui::PushID(label);
        float v = first.*field;
        bool activated = false, committed = false;
        if (EditorUI::SliderFloat("##f", &v, lo, hi, "%.3f", 0, &activated, &committed) && std::isfinite(v))
            for (Material* m : mats) m->*field = v;
        ev.activated |= activated;
        ev.committed |= committed;
        ImGui::PopID();
    };
    auto boolRow = [&](const char* label, bool Material::* field, const char* tip) {
        PropertyLabel(label, tip);
        ImGui::PushID(label);
        bool v = first.*field;
        if (EditorUIPrimitives::Checkbox("##b", &v))
            ev.Defer([mats, field, v]() { for (Material* m : mats) m->*field = v; });
        ImGui::PopID();
    };
    EditorUIPrimitives::SectionHeader("Surface Options");
    vec2Row("Tiling", &Material::UVTiling, 0.01f, "Repeats every map this many times across the mesh UVs.");
    vec2Row("Offset", &Material::UVOffset, 0.005f, "Shifts every map across the mesh UVs.");
    floatRow("Normal Strength", &Material::NormalStrength, 0.0f, 2.0f, "Scales the normal map's bumpiness. 0 = flat.");
    boolRow("Normal Map Is DirectX", &Material::NormalFlipY,
            "For normal maps authored for DirectX (green channel points down), e.g. from Unreal or Substance DX presets.");
    boolRow("Double Sided", &Material::DoubleSided, "Draw and light both sides (foliage, cloth, thin planes).");
    boolRow("Vertex Colors", &Material::UseVertexColor, "Multiply the colour (and alpha) by the mesh's vertex colours.");
    floatRow("Parallax Scale", &Material::ParallaxScale, 0.0f, 0.1f, "Depth of the Height map's parallax effect.");
    vec2Row("Detail Tiling", &Material::DetailTiling, 0.05f, "UV tiling of the Detail Albedo / Detail Normal maps.");
    return ev;
}

// #107 — Unity's Rendering Mode for shader-less materials: Opaque / Cutout / Transparent, plus
// Alpha Cutoff, Opacity and Queue Offset. These live on MaterialAsset (RenderQueue / Opacity /
// QueueIndex) and could only be set by hand-editing .mat JSON. Edits every asset in `assets`.
inline SurfaceEdit DrawRenderModeRows(const std::vector<MaterialAsset*>& assets) {
    SurfaceEdit ev;
    if (assets.empty()) return ev;
    MaterialAsset& first = *assets[0];
    bool mixed = false;
    for (const MaterialAsset* a : assets) mixed |= a->RenderQueue != first.RenderQueue;

    EditorUIPrimitives::SectionHeader("Rendering");
    PropertyLabel("Rendering Mode",
        "Opaque: solid.\nCutout: fully solid or fully invisible by the albedo alpha (foliage, fences).\n"
        "Transparent: blended by Opacity x albedo alpha (glass, water); doesn't cast shadows.");
    static const char* kModes[] = {"Opaque", "Cutout", "Transparent"};
    int mode = (int)first.RenderQueue; // Queue: Opaque 0, AlphaTest 1, Transparent 2
    if (mixed) ImGui::PushItemFlag(ImGuiItemFlags_MixedValue, true);
    if (ImGui::Combo("##RenderMode", &mode, kModes, IM_ARRAYSIZE(kModes))) {
        ev.Defer([assets, mode]() {
            for (MaterialAsset* a : assets) {
                a->RenderQueue = (MaterialAsset::Queue)mode;
                NoteRenderSettingsChanged();
                a->Mat.AlphaClip = a->RenderQueue == MaterialAsset::Queue::AlphaTest; // #101 pairing
            }
        });
    }
    if (mixed) { ImGui::PopItemFlag(); return ev; }

    auto sliderRow = [&](const char* label, float lo, float hi, const char* tip, auto get) {
        PropertyLabel(label, tip);
        ImGui::PushID(label);
        float v = get(first);
        bool activated = false, committed = false;
        if (EditorUI::SliderFloat("##f", &v, lo, hi, "%.2f", 0, &activated, &committed) && std::isfinite(v))
            for (MaterialAsset* a : assets) get(*a) = v;
        ev.activated |= activated;
        ev.committed |= committed;
        ImGui::PopID();
    };
    if (first.RenderQueue == MaterialAsset::Queue::AlphaTest) {
        sliderRow("Alpha Cutoff", 0.0f, 1.0f, "Pixels with albedo alpha below this are discarded.",
                  [](MaterialAsset& a) -> float& { return a.Mat.AlphaCutoff; });
    } else if (first.RenderQueue == MaterialAsset::Queue::Transparent) {
        sliderRow("Opacity", 0.0f, 1.0f, "Overall surface alpha, multiplied by the albedo alpha.",
                  [](MaterialAsset& a) -> float& { return a.Opacity; });
        PropertyLabel("Queue Offset", "Draw order among transparent materials: lower draws first (further back).\n"
                                      "Only needed when overlapping transparent objects sort wrongly.");
        int qi = first.QueueIndex - 2000; // 2000 = MaterialAsset::QueueIndex default
        if (ImGui::DragInt("##QueueOffset", &qi, 0.2f, -1000, 1000)) {
            for (MaterialAsset* a : assets) a->QueueIndex = 2000 + qi;
        }
        ev.activated |= ImGui::IsItemActivated();
        ev.committed |= ImGui::IsItemDeactivatedAfterEdit();
    }
    return ev;
}

inline void PropertyLabel(const char* label, const char* tooltip, bool highlighted) {
    // Sized to fit "Emissive Strength", the longest label actually used — every row sharing
    // this one constant is what makes their value widgets land in the same column regardless
    // of how long that particular row's own label is. Computed once (the UI font is fixed).
    AlignToColumn(label, EditorTheme::PropertyLabelWidth(), tooltip, highlighted);
    ImGui::SetNextItemWidth(-FLT_MIN); // fill exactly to the window's right edge
}

// #302 Part B — optional prefab-override wiring for a Vec3 row's label. When `self` and `field`
// are set and (comp, field) on `e` differs from the prefab, the label tints + gets the
// right-click Revert/Apply menu. Defaulted-empty so non-Transform callers pass nothing.
struct PrefabRowRef {
    InspectorPanel* self = nullptr;
    World* world = nullptr;
    entt::entity e = entt::null;
    const char* comp = nullptr;
    const char* field = nullptr;
};

// #315 — same idea for a multi-select row: `sel` is the whole selection; the label tints when
// ANY of them has (comp, field) overridden, and the right-click menu Reverts/Applies across the
// selection. Defaulted-empty so non-prefab-aware callers pass nothing.
struct PrefabMultiRef {
    InspectorPanel* self = nullptr;
    World* world = nullptr;
    const std::vector<entt::entity>* sel = nullptr;
    const char* comp = nullptr;
    const char* field = nullptr;
};

// Solid-filled X/Y/Z button — Unity-style (#6 item 8's colored-underline-only treatment, a
// deliberate deuteranopia guard, was reverted back to a filled block by explicit request). Shared
// by DrawVec3Row (Transform) and MultiEditVec3Row (every other reflected Vec3 field).
inline bool AxisButton(const char* name, ImVec4 tint, ImVec2 size) {
    // A slim tab in the axis colour (EditorTheme::AxisX/Y/Z), glued to its field like Unreal's.
    // At rest it is the palette hue itself (not darkened, which washed it out); hover lifts it
    // toward white, press sinks it.
    tint.w = 1.0f;
    ImGui::PushStyleColor(ImGuiCol_Button,        tint);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, EditorTheme::Mix(tint, EditorTheme::AccentBright, 0.18f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive,  ImVec4(tint.x * 0.8f, tint.y * 0.8f, tint.z * 0.8f, 1.0f));
    // Black or white label, whichever reads better on this hue.
    const float lum = 0.2126f * tint.x + 0.7152f * tint.y + 0.0722f * tint.z;
    ImGui::PushStyleColor(ImGuiCol_Text, lum > 0.5f ? EditorTheme::OnAccent : EditorTheme::Rgb(0xF6, 0xF6, 0xF8));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0.0f, ImGui::GetStyle().FramePadding.y));
    const bool clicked = ImGui::Button(name, size);
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(4);
    return clicked;
}

// Each X/Y/Z field's width, beside the row's label. A narrow Inspector (a 1024px-wide editor) left
// the three numbers no width at all - only the X/Y/Z tabs drew, and a negative width means "fill
// minus N" to ImGui. Below about three digits the triplet wraps onto its own full-width line under
// the label. Shared by DrawVec3Row and MultiEditVec3Row, so every vector row wraps alike.
inline float Vec3RowDragWidth(float buttonW, float innerSpacing) {
    float dragW = (ImGui::GetContentRegionAvail().x - 3.0f * buttonW - 3.0f * innerSpacing) / 3.0f;
    const float minDragW = ImGui::CalcTextSize("-0.00").x + EditorTheme::Px(8.0f);
    if (dragW < minDragW) {
        ImGui::NewLine();
        dragW = std::max(1.0f, (ImGui::GetContentRegionAvail().x - 3.0f * buttonW - 3.0f * innerSpacing) / 3.0f);
    }
    return dragW;
}

// The label column of an X/Y/Z row. The shared PropertyLabelWidth() when the triplet fits beside
// it; otherwise the column gives up width (down to about "Location"'s length) so the row stays on
// one line, and only wraps (Vec3RowDragWidth) once even that can't fit. Depends only on the
// panel's width, so every vector row in a component gets the same column and stays aligned.
inline float Vec3RowLabelWidth() {
    const float buttonW = std::floor(ImGui::GetFrameHeight() * 0.8f);
    const float innerSpacing = ImGui::GetStyle().ItemInnerSpacing.x * 0.5f;
    const float minDragW = ImGui::CalcTextSize("-0.00").x + EditorTheme::Px(8.0f);
    const float tripletW = 3.0f * (buttonW + innerSpacing + minDragW);
    const float avail = ImGui::GetContentRegionAvail().x;
    const float col = EditorTheme::PropertyLabelWidth();
    if (avail - col >= tripletW) return col;
    return std::max(avail - tripletW, ImGui::GetFontSize() * 4.5f);
}

// The display format for one axis of a vector row: three decimals when they fit the field, fewer
// when the panel is narrow (the exact value is always in the tooltip and shown while editing).
// `room` is the field's width inside its padding.
inline const char* FitAxisFormat(float v, float room) {
    if (std::fabs(v) >= 1.0e6f) return "%.4g";  // never a ~30-digit decimal (#44 P27)
    // Zero is a literal, never "-0.000" from float dust (#24 P13), but it drops decimals at the
    // same widths as any other value: a fixed "0.000" sat beside "0.10" and "7.20" in one row.
    static const char* kFormats[] = {"%.3f", "%.2f", "%.1f", "%.0f"};
    static const char* kZeros[] = {"0.000", "0.00", "0.0", "0"};
    const bool zero = std::fabs(v) < 5.0e-4f;
    for (size_t i = 0; i < std::size(kFormats); ++i) {
        char buf[32];
        std::snprintf(buf, sizeof(buf), kFormats[i], v);
        if (ImGui::CalcTextSize(zero ? kZeros[i] : buf).x <= room) return zero ? kZeros[i] : kFormats[i];
    }
    return zero ? "0" : "%.0f";
}

// --- Number fields -------------------------------------------------------------------------------
// Every drag field in the Inspector goes through NumberDrag: a plain DragFloat / DragInt that reports
// its edit's start and end.
struct NumberDragResult {
    bool changed = false;   // the value moved this frame (a drag or a typed value)
    bool activated = false; // an edit began
    bool committed = false; // an edit finished
};

inline NumberDragResult NumberDrag(const char* label, bool isInt, void* v, float speed, float minV, float maxV,
                            const char* fmt, bool /*inertia*/, bool /*mixed*/) {
    NumberDragResult r;
    r.changed = isInt ? ImGui::DragInt(label, static_cast<int*>(v), speed, (int)minV, (int)maxV, fmt)
                      : ImGui::DragFloat(label, static_cast<float*>(v), speed, minV, maxV, fmt);
    r.activated = ImGui::IsItemActivated();
    r.committed = ImGui::IsItemDeactivatedAfterEdit();
    return r;
}

// Unity/Hazel-style vector row: a colored X/Y/Z button (click to zero that axis) glued to
// each drag field, instead of ImGui's plain unlabeled DragFloat3. `activatedOut` is set when
// any axis field starts being dragged this frame, for undo-snapshot timing at the call site.
inline bool DrawVec3Row(const char* label, glm::vec3& v, float speed, float minV, float maxV, bool& activatedOut,
    bool& committedOut, const char* tooltip = nullptr, PrefabRowRef pf = {}) {
    activatedOut = false;
    committedOut = false;
    bool changed = false;

    ImGui::PushID(label);
    // A dedicated, shorter column than PropertyLabel's (which is sized for spelled-out names
    // like "Emissive Strength") — "Position"/"Rotation"/"Scale" are short, and the XYZ triplet
    // that follows needs the width back more than it needs to share that wider column. Putting
    // the label on the SAME line as its row (instead of on its own line above it, as before) is
    // what actually removes the wasted vertical gap between each Position/Rotation/Scale block.
    const float vec3LabelColumnWidth = Vec3RowLabelWidth(); // the shared label column, narrowed before wrapping
    const bool pfOverridden = pf.self && pf.field &&
        SceneSerializer::IsPrefabFieldOverridden(*pf.world, pf.e, pf.comp, pf.field);
    AlignToColumn(label, vec3LabelColumnWidth, tooltip, pfOverridden);
    if (pfOverridden) {
        char pid[80]; std::snprintf(pid, sizeof(pid), "##pf_%s", label);
        ImGui::OpenPopupOnItemClick(pid, ImGuiPopupFlags_MouseButtonRight);
        if (ImGui::BeginPopup(pid)) {
            pf.self->PrefabFieldMenu(*pf.world, pf.e, pf.comp, pf.field);
            ImGui::EndPopup();
        }
    }

    float lineHeight = ImGui::GetFrameHeight();
    float buttonW = std::floor(lineHeight * 0.8f);
    float innerSpacing = ImGui::GetStyle().ItemInnerSpacing.x * 0.5f;
    const float dragW = Vec3RowDragWidth(buttonW, innerSpacing);

    struct Axis { const char* name; float* value; ImVec4 tint; };
    Axis axes[3] = {
        {"X", &v.x, EditorTheme::AxisX},
        {"Y", &v.y, EditorTheme::AxisY},
        {"Z", &v.z, EditorTheme::AxisZ},
    };

    for (int i = 0; i < 3; ++i) {
        ImGui::PushID(i);

        if (AxisButton(axes[i].name, axes[i].tint, ImVec2(buttonW, lineHeight))) {
            *axes[i].value = 0.0f;
            changed = true;
            activatedOut = true;   // an instant, one-shot edit — stage + commit it as one step
            committedOut = true;
        }
        if (ImGui::IsItemHovered()) EditorUI::SetTooltip("Click to zero the %s axis", axes[i].name);

        ImGui::SameLine(0.0f, innerSpacing);
        ImGui::SetNextItemWidth(dragW);
        const float before = *axes[i].value;
        // Display-only (FitAxisFormat): the exact value is in the hover tooltip and while typing.
        const char* fmt = FitAxisFormat(before, dragW - EditorTheme::Px(4.0f) * 2.0f);
        // Tight horizontal padding: three numbers share the row beside their axis tabs.
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(EditorTheme::Px(4.0f), ImGui::GetStyle().FramePadding.y));
        const NumberDragResult nd = NumberDrag("##v", false, axes[i].value, speed, minV, maxV, fmt, /*inertia=*/true, false);
        bool itemChanged = nd.changed;
        ImGui::PopStyleVar();
        if (ImGui::IsItemHovered() && !ImGui::IsItemActive())
            EditorUI::SetTooltip("%.9g\nClick and drag to change; double-click to type a value", *axes[i].value);
        if (nd.activated) activatedOut = true;
        if (nd.committed) committedOut = true;
        if (itemChanged) {
            float& val = *axes[i].value;
            if (!std::isfinite(val)) {
                // nan / inf / -inf would poison the transform matrix and, on save, write
                // tokens that are not valid JSON — scene.json then fails to reload (#34 D4).
                Log::Warn(std::string("Inspector: ignored non-finite value typed into ") + label + "." + axes[i].name);
                val = before;
                itemChanged = false;
            } else if (val == 0.0f) {
                val = 0.0f; // collapse -0.0 so the field never shows "-0.000" (#24 P13)
            }
        }
        changed |= itemChanged;

        ImGui::PopID();
        if (i < 2) ImGui::SameLine(0.0f, innerSpacing);
    }

    ImGui::PopID();
    return changed;
}

// ---------------------------------------------------------------------------------------------
// Multi-object ("mixed value") editing helpers. Unity's rule: show the shared value, or an em
// dash when the selected objects disagree on that field; any edit writes an ABSOLUTE value to
// every selected object. Each returns, via out-params, whether an edit began this frame
// (activated — for StageUndo), finished (committed — for CommitStagedUndo), and which
// component(s) the caller should now write to the whole selection.

struct MultiEditResult {
    bool activated = false;   // an interaction started this frame
    bool committed = false;   // an interaction finished this frame (mouse released / Enter)
    bool changed = false;     // the value moved this frame (may fire many times mid-drag)
};

// One X/Y/Z row. `mixedAxis[k]` true => that axis differs across the selection and shows "—"
// until the user grabs it. On any change, `value` holds the new absolute vector and
// `axisTouched[k]` marks which axes the caller should push to every selected object (so an
// untouched mixed axis is left alone rather than flattened to whatever axis 0 happened to be).
inline MultiEditResult MultiEditVec3Row(const char* label, glm::vec3& value, const bool mixedAxis[3],
                                 bool axisTouched[3], float speed, float minV, float maxV,
                                 const char* tooltip = nullptr, PrefabMultiRef pf = {}) {
    MultiEditResult r;
    axisTouched[0] = axisTouched[1] = axisTouched[2] = false;

    ImGui::PushID(label);
    const float col = Vec3RowLabelWidth();
    const bool pfOv = pf.self && pf.field && pf.sel &&
        pf.self->AnyPrefabFieldOverridden(*pf.world, *pf.sel, pf.comp, pf.field);
    AlignToColumn(label, col, tooltip, pfOv);
    if (pfOv) {
        char pid[96]; std::snprintf(pid, sizeof(pid), "##pfm_%s", label);
        ImGui::OpenPopupOnItemClick(pid, ImGuiPopupFlags_MouseButtonRight);
        if (ImGui::BeginPopup(pid)) {
            pf.self->PrefabFieldMenuMulti(*pf.world, *pf.sel, pf.comp, pf.field);
            ImGui::EndPopup();
        }
    }

    float lineHeight = ImGui::GetFrameHeight();
    float buttonW = std::floor(lineHeight * 0.8f);
    float innerSpacing = ImGui::GetStyle().ItemInnerSpacing.x * 0.5f;
    const float dragW = Vec3RowDragWidth(buttonW, innerSpacing);

    struct Axis { const char* name; float* v; ImVec4 tint; };
    Axis axes[3] = {
        {"X", &value.x, EditorTheme::AxisX},
        {"Y", &value.y, EditorTheme::AxisY},
        {"Z", &value.z, EditorTheme::AxisZ},
    };

    for (int i = 0; i < 3; ++i) {
        ImGui::PushID(i);
        if (AxisButton(axes[i].name, axes[i].tint, ImVec2(buttonW, lineHeight))) {
            *axes[i].v = 0.0f;
            axisTouched[i] = true;
            r.changed = r.activated = r.committed = true;
        }
        ImGui::SameLine(0.0f, innerSpacing);

        ImGui::SetNextItemWidth(dragW);
        ImGuiID fieldId = ImGui::GetID("##v");
        bool editing = ImGui::GetActiveID() == fieldId;
        const char* fmt = (mixedAxis[i] && !editing) ? "\xE2\x80\x94" // em dash while untouched
                        : FitAxisFormat(*axes[i].v, dragW - EditorTheme::Px(4.0f) * 2.0f);
        float before = *axes[i].v;
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(EditorTheme::Px(4.0f), ImGui::GetStyle().FramePadding.y));
        const NumberDragResult nd = NumberDrag("##v", false, axes[i].v, speed, minV, maxV, fmt, /*inertia=*/true,
                                               mixedAxis[i] && !editing);
        bool fieldChanged = nd.changed;
        ImGui::PopStyleVar();
        if (nd.activated) r.activated = true;
        if (nd.committed) r.committed = true;
        if (fieldChanged) {
            if (!std::isfinite(*axes[i].v)) { *axes[i].v = before; }
            else { axisTouched[i] = true; r.changed = true; }
        }
        ImGui::PopID();
        if (i < 2) ImGui::SameLine(0.0f, innerSpacing);
    }
    ImGui::PopID();
    return r;
}

// A single scalar row with the same mixed-value behaviour.
// `slider`/`logarithmic`/`format` mirror the single-select Inspector's Float widget hints (#302
// Wave 2a) — without them, a reflected slider field (Light Intensity/Range, log-scaled) would
// fall back to a plain DragFloat here, which is exactly the fidelity gap that would have appeared
// when this multi-select body became the shared single+multi renderer (Defect #44 unification).
inline MultiEditResult MultiEditFloatRow(const char* label, float& value, bool mixed, float speed,
                                  float minV, float maxV, const char* tooltip = nullptr,
                                  PrefabMultiRef pf = {}, bool slider = false, bool logarithmic = false,
                                  const char* format = nullptr) {
    MultiEditResult r;
    ImGui::PushID(label);
    const bool pfOv = pf.self && pf.field && pf.sel &&
        pf.self->AnyPrefabFieldOverridden(*pf.world, *pf.sel, pf.comp, pf.field);
    PropertyLabel(label, tooltip, pfOv);
    if (pfOv) {
        char pid[96]; std::snprintf(pid, sizeof(pid), "##pfm_%s", label);
        ImGui::OpenPopupOnItemClick(pid, ImGuiPopupFlags_MouseButtonRight);
        if (ImGui::BeginPopup(pid)) {
            pf.self->PrefabFieldMenuMulti(*pf.world, *pf.sel, pf.comp, pf.field);
            ImGui::EndPopup();
        }
    }
    ImGuiID fieldId = ImGui::GetID(slider ? "##v" : "##mf"); // SliderFloat's item id is "##v" (see EditorUI::SliderFloat call below)
    bool editing = ImGui::GetActiveID() == fieldId;
    const char* activeFmt = format ? format : "%.3f";
    const char* fmt = (mixed && !editing) ? "\xE2\x80\x94" : activeFmt;
    float before = value;
    bool fieldChanged;
    if (slider && minV < maxV) {
        bool slActivated = false, slDeactivated = false;
        fieldChanged = EditorUI::SliderFloat("##v", &value, minV, maxV, fmt,
            logarithmic ? ImGuiSliderFlags_Logarithmic : 0, &slActivated, &slDeactivated);
        if (slActivated) r.activated = true;
        if (slDeactivated) r.committed = true;
    } else {
        const NumberDragResult nd = NumberDrag("##mf", false, &value, speed, minV, maxV, fmt, /*inertia=*/true, mixed && !editing);
        fieldChanged = nd.changed;
        if (nd.activated) r.activated = true;
        if (nd.committed) r.committed = true;
    }
    if (fieldChanged) {
        if (!std::isfinite(value)) value = before;
        else r.changed = true;
    }
    ImGui::PopID();
    return r;
}

// Checkbox that renders a filled-square "mixed" state when the selection disagrees. Returns
// true when the user clicks it; `out` then holds the value to apply to every object (a click
// on a mixed box resolves the whole selection to checked, like Unity).
// With a PrefabMultiRef the label moves into the shared property column (tinted + right-click
// Revert/Apply when any selected entity overrides it), matching the Int/Float multi rows;
// without one the label stays on the checkbox as before.
// #183 — StaticTag is declarative only: nothing batches, bakes or locks on it yet. Say so
// wherever the checkbox is drawn rather than let a Unity user assume it does something.
inline const char* kStaticTooltip =
    "Marks this object as never moving at runtime.\n"
    "Informational only for now: nothing batches, bakes or locks Static objects yet.\n"
    "It's saved with the scene so those optimizations can use it once they exist.";

// A Static object that a dynamic Rigidbody pushes around contradicts itself.
inline bool IsStaticButSimulated(const entt::registry& reg, entt::entity e) {
    if (!reg.all_of<StaticTag>(e)) return false;
    const auto* rb = reg.try_get<RigidbodyComponent>(e);
    return rb && !rb->IsKinematic;
}

inline void DrawStaticRigidbodyWarning(int count) {
    ImGui::TextColored(EditorTheme::Warning, ICON_FA_TRIANGLE_EXCLAMATION "  %s",
        count == 1 ? "Static, but has a non-kinematic Rigidbody - physics will still move it."
                   : "Some Static objects have a non-kinematic Rigidbody - physics will still move them.");
}

inline bool MultiEditCheckbox(const char* label, bool anyOn, bool mixed, bool& out, PrefabMultiRef pf = {}) {
    bool value = anyOn;
    const bool pfRow = pf.self && pf.field && pf.sel;
    if (pfRow) {
        ImGui::PushID(label);
        const bool pfOv = pf.self->AnyPrefabFieldOverridden(*pf.world, *pf.sel, pf.comp, pf.field);
        PropertyLabel(label, nullptr, pfOv);
        if (pfOv) {
            char pid[96]; std::snprintf(pid, sizeof(pid), "##pfm_%s", label);
            ImGui::OpenPopupOnItemClick(pid, ImGuiPopupFlags_MouseButtonRight);
            if (ImGui::BeginPopup(pid)) {
                pf.self->PrefabFieldMenuMulti(*pf.world, *pf.sel, pf.comp, pf.field);
                ImGui::EndPopup();
            }
        }
    }
    if (mixed) ImGui::PushItemFlag(ImGuiItemFlags_MixedValue, true);
    bool clicked = EditorUIPrimitives::Checkbox(pfRow ? "##mecb" : label, &value);
    if (mixed) ImGui::PopItemFlag();
    if (pfRow) ImGui::PopID();
    if (clicked) out = mixed ? true : value;
    return clicked;
}

// The same eye language for a labelled property row (multi-select Inspector). No hover-reveal —
// a property row is always "there" — but it keeps MultiEditCheckbox's tri-state semantics: a
// click on a mixed selection resolves everything to active. `out` receives the value to apply.
inline bool ActiveToggleRow(const char* label, bool anyActive, bool mixed, bool& out, const char* tip) {
    PropertyLabel(label, tip);
    const float sz = ImGui::GetFrameHeight();
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImGui::PushID(label);
    bool clicked = ImGui::InvisibleButton("##activerow", ImVec2(sz, sz));
    bool hover = ImGui::IsItemHovered();
    ImGui::PopID();
    if (hover) EditorUI::SetTooltip("%s", tip);

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 c(p0.x + sz * 0.5f, p0.y + sz * 0.5f);
    const char* g = anyActive ? ICON_FA_EYE : ICON_FA_EYE_SLASH;
    const ImVec2 ts = ImGui::CalcTextSize(g);
    float a = mixed ? 0.45f : (hover ? 0.9f : 0.7f);
    dl->AddText(ImVec2(c.x - ts.x * 0.5f, c.y - ts.y * 0.5f),
                ImGui::GetColorU32(ImGuiCol_Text, a), g);
    if (mixed) // a short dash under the glyph = "the selection disagrees", matching the "—" fields
        dl->AddLine(ImVec2(c.x - ts.x * 0.30f, c.y + ts.y * 0.5f + 1.0f),
                    ImVec2(c.x + ts.x * 0.30f, c.y + ts.y * 0.5f + 1.0f),
                    ImGui::GetColorU32(ImGuiCol_Text, 0.7f), 1.5f);
    if (clicked) out = mixed ? true : !anyActive;
    return clicked;
}

// #95 — a texture dropped into a DATA slot (normal / metallic / roughness / AO / packed MR /
// clear coat / thickness) was loaded with the default sRGB import settings, so its values were
// gamma-decoded on sample. When the texture has no import settings of its own yet, tag it as
// linear (and as a normal map for the normal slot) and re-import it — Unity's "Fix Now" for
// normal maps, applied automatically. Explicit settings the user chose are left alone.
// Emissive maps are tinted by Emissive Color (#102), so a black colour would hide the map:
// default it to white when the first emissive map goes in.
inline std::shared_ptr<Texture> LoadTextureForSlot(AssetLibrary& assets, const std::string& path,
                                            std::shared_ptr<Texture> Material::* slot) {
    auto tex = assets.LoadTexture(path);
    if (!tex) return tex;
    const bool isColor = slot == &Material::AlbedoMap || slot == &Material::EmissiveMap ||
                         slot == &Material::DetailAlbedoMap;
    const bool isNormal = slot == &Material::NormalMap || slot == &Material::DetailNormalMap;
    if (!isColor && !assets.TextureSettingsMap().count(path)) {
        TextureImportSettings s = assets.GetTextureSettings(path);
        if (s.IsSRGB) {
            s.IsSRGB = false;
            if (isNormal) s.TextureType = TextureImportSettings::Type::NormalMap;
            assets.SetTextureSettings(path, s);
            assets.ReimportTexture(path);
            Log::Info("Texture: '" + path + "' is used as a data map - imported as linear (not sRGB).");
        }
    }
    return tex;
}

// A freshly assigned map should show as-is: see MaterialAsset::DefaultFactorsForNewMap (#102).
inline void DefaultEmissiveTint(Material& m, std::shared_ptr<Texture> Material::* slot) {
    const char* name = slot == &Material::EmissiveMap ? "_EmissiveMap"
                     : slot == &Material::MetallicMap ? "_MetallicMap"
                     : slot == &Material::RoughnessMap ? "_RoughnessMap"
                     : slot == &Material::MetallicRoughnessMap ? "_MetallicRoughnessMap" : "";
    MaterialAsset::DefaultFactorsForNewMap(m, name);
}

// A custom shader's Texture2D property: a [Normal] map (or one defaulting to "normal") is
// imported linear like the built-in Normal slot; anything else loads as authored.
inline std::shared_ptr<Texture> LoadTextureForShaderProp(AssetLibrary& assets, const std::string& path, const ShaderProperty& prop) {
    if (prop.NormalMap || prop.DefaultTex == "normal") return LoadTextureForSlot(assets, path, &Material::NormalMap);
    return assets.LoadTexture(path);
}

// The shader combo of a material editor (Material, Material Editor). Defined in InspectorPanel_Material.cpp.
bool MaterialShaderDropdown(const MaterialAsset& material, std::string& selected,
                            const std::function<std::vector<std::string>()>& listShaders, bool mixed = false);

inline std::string LowerExt(const std::string& path) {
    std::string ext = std::filesystem::path(path).extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return (char)std::tolower(c); });
    return ext;
}

} // namespace InspectorWidgets
