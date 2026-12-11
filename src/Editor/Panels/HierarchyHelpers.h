#pragma once
// Free helpers of the Hierarchy panel's .cpp files. Header-only so each file gets the same definitions.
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



namespace HierarchyHelpers {

// Where a newly added object goes: a few units in front of the editor camera. If the camera
// has somehow gone non-finite, fall back to the origin so the object is still findable rather
// than spawned at inf/NaN and lost.
inline glm::vec3 SafeSpawnInFrontOf(const Camera& cam, float distance = 5.0f) {
    glm::vec3 p = cam.Position + cam.Front() * distance;
    if (std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z)) return p;
    return glm::vec3(0.0f);
}

// Turn a freshly created light entity into a sun: same raking angle / intensity / disc size the
// SceneSerializer synthesises for a scene with no directional light, so an added one casts a
// readable shadow immediately rather than sitting near-overhead and washed out (#125).
inline void MakeDirectionalLight(World& world, entt::entity e) {
    if (e == entt::null || !world.Registry.valid(e)) return;
    auto& lc = world.Registry.get<LightComponent>(e);
    lc.Kind = LightComponent::Type::Directional;
    lc.Intensity = 6.0f;
    lc.AngularSizeDegrees = 2.0f;
    lc.Shadow.Enabled = true;      // a freshly added sun casts shadows by default
    lc.Shadow.Softness = 0.25f;    // crisper penumbra out of the box (~0.25 on the Softness slider)
    world.Registry.get<TransformComponent>(e).SetRotationEuler(glm::vec3(-36.25f, 53.13f, 0.0f));
}

// Phase 5 item 6 — the type-filter chips' bitmask, and the tiebreak key the Type sort mode uses.
// Independent of the per-row kind BADGE (DrawHierarchyRowBody's own hasMesh/hasLight),
// which picks one primary glyph by priority — this instead sets every bit an entity qualifies
// for, so a mesh-with-a-light still matches either chip.
inline int HierarchyKindMask(const entt::registry& reg, entt::entity e) {
    int mask = 0;
    if (reg.all_of<RenderableComponent>(e)) mask |= kHierarchyFilterMesh;
    if (reg.all_of<LightComponent>(e))      mask |= kHierarchyFilterLight;
    if (mask == 0) mask |= kHierarchyFilterOther;
    return mask;
}

// The open/closed flag of `e`'s row lives in the Hierarchy window's storage under "##node",
// hashed inside the row's ancestor-to-self PushID chain (DrawHierarchyTreeBody pushes it before
// each row). Rebuilds that chain into `scratch` (reused, no allocation once warm). Must be called
// with the Hierarchy window current and no extra IDs pushed - the same contract as
// SetHierarchyExpandedRecursive.
inline ImGuiID HierarchyNodeStateId(const World& world, entt::entity e, std::vector<entt::entity>& scratch) {
    scratch.clear();
    for (entt::entity w = e; w != entt::null && world.Registry.valid(w);) {
        scratch.push_back(w);
        const auto* h = world.Registry.try_get<HierarchyComponent>(w);
        w = h ? h->Parent : entt::null;
    }
    for (auto it = scratch.rbegin(); it != scratch.rend(); ++it) ImGui::PushID((int)entt::to_integral(*it));
    const ImGuiID id = ImGui::GetID("##node");
    for (size_t i = 0; i < scratch.size(); ++i) ImGui::PopID();
    return id;
}

// Drops every entity whose ancestor is also in the list: moving a selected parent already carries
// its selected children, and reparenting them too used to pull them out of it (flattening).
inline std::vector<entt::entity> TopmostOnly(const World& world, std::vector<entt::entity> list) {
    auto inList = [&](entt::entity e) { return std::find(list.begin(), list.end(), e) != list.end(); };
    std::vector<entt::entity> out;
    for (entt::entity e : list) {
        bool under = false;
        for (const auto* h = world.Registry.try_get<HierarchyComponent>(e); h && h->Parent != entt::null && !under;
             h = world.Registry.valid(h->Parent) ? world.Registry.try_get<HierarchyComponent>(h->Parent) : nullptr)
            under = inList(h->Parent);
        if (!under) out.push_back(e);
    }
    return out;
}

} // namespace HierarchyHelpers
