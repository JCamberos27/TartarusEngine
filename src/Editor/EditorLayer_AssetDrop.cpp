// Dropping an Asset Browser item onto an object (the Scene viewport or a Hierarchy row), like
// Unity: a material onto the part under the cursor, a texture as that part's albedo, an Animator
// Controller / weapon definition onto the matching component, a .decal onto a placed decal. Models
// and prefabs are placed by the drop targets themselves (DrawViewportDropTarget /
// InstantiateAssetDropInHierarchy).
#include "EditorLayer.h"
#include "EditorLayerInternal.h"
#include "AssetLibrary.h"
#include "MaterialAsset.h"
#include "Model.h"
#include "World.h"
#include "Components.h"
#include <json.hpp>
#include "Core/Paths.h"
#include "Log.h"

#include <filesystem>
#include "RenderSettingsEpoch.h"

using namespace EditorInternal;

namespace {

std::string LowerExt(const std::string& path) {
    std::string ext = std::filesystem::path(path).extension().string();
    for (char& c : ext) c = (char)std::tolower((unsigned char)c);
    return ext;
}

std::string FileName(const std::string& path) { return std::filesystem::path(path).filename().string(); }

std::string EntityName(const World& world, entt::entity e) {
    if (const auto* n = world.Registry.try_get<NameComponent>(e); n && !n->Name.empty()) return n->Name;
    return "the object";
}

// The renderer a material / texture drop acts on, and the slot: the one under the cursor, else 0.
RenderableComponent* DropRenderable(World& world, entt::entity e, int& slot) {
    if (e == entt::null || !world.Registry.valid(e)) return nullptr;
    auto* rc = world.Registry.try_get<RenderableComponent>(e);
    if (!rc || !rc->ModelRef || rc->ModelRef->MeshCount() == 0) return nullptr;
    if (slot < 0 || slot >= rc->ModelRef->MeshCount()) slot = 0;
    return rc;
}

std::string SlotLabel(const RenderableComponent& rc, int slot) {
    if (rc.ModelRef->MeshCount() <= 1) return {};
    const std::string& part = rc.ModelRef->MeshMaterial(slot).Name;
    return " (slot " + std::to_string(slot) + (part.empty() ? "" : ": " + part) + ")";
}

} // namespace

std::string EditorLayer::AssetDropHint(World& world, entt::entity target, const std::string& payloadType,
                                       const std::string& path, int slot) const {
    const std::string ext = LowerExt(path);
    const std::string file = FileName(path);
    const bool onObject = target != entt::null && world.Registry.valid(target);
    const std::string name = onObject ? EntityName(world, target) : std::string();

    if (payloadType == "ASSET_TEXTURE_PATH" && (ext == ".hdr" || ext == ".exr")) return {}; // not an albedo
    if (payloadType == "ASSET_MATERIAL_PATH" || payloadType == "ASSET_TEXTURE_PATH") {
        const RenderableComponent* rc = DropRenderable(world, target, slot);
        if (!rc) return {};
        return (payloadType == "ASSET_MATERIAL_PATH" ? "Apply " + file + " to " : "Set " + file + " as the albedo of ") +
               name + SlotLabel(*rc, slot);
    }
    if (payloadType == "ASSET_FILE_PATH" && onObject) {
        if (ext == ".controller") return "Animate " + name + " with " + file;
        if (ext == ".fpsanim")
            return world.Registry.all_of<FirstPersonControllerComponent>(target) ? "Use " + file + " as " + name + "'s weapon"
                                                                                : std::string();
    }
    if (payloadType == "ASSET_DECAL_PATH")
        return onObject && world.Registry.all_of<DecalComponent>(target) ? "Swap " + name + " to " + file
                                                                         : std::string();
    return {};
}

bool EditorLayer::ApplyAssetDrop(World& world, AssetLibrary& assets, entt::entity target, const std::string& payloadType,
                                 const std::string& path, int slot, const glm::vec3& /*dropPosition*/) {
    const std::string ext = LowerExt(path);
    const std::string rel = ProjectPaths::Relativize(path);
    const bool onObject = target != entt::null && world.Registry.valid(target);

    if (payloadType == "ASSET_TEXTURE_PATH" && (ext == ".hdr" || ext == ".exr")) return false; // not an albedo

    if (payloadType == "ASSET_MATERIAL_PATH") {
        RenderableComponent* rc = DropRenderable(world, target, slot);
        if (!rc) return false;
        auto mat = assets.LoadMaterial(path);
        if (!mat || mat->Missing) { Log::Error("Couldn't load material '" + rel + "'."); return false; }
        PushUndo(world, "Assign Material");
        if ((int)rc->Materials.size() <= slot) rc->Materials.resize(slot + 1);
        rc->Materials[slot] = mat;
        NoteRenderSettingsChanged();
        return true;
    }

    if (payloadType == "ASSET_TEXTURE_PATH") {
        RenderableComponent* rc = DropRenderable(world, target, slot);
        if (!rc) return false;
        auto tex = assets.LoadTexture(path);
        if (!tex) return false;
        PushUndo(world, "Set Albedo Map");
        if ((int)rc->Materials.size() <= slot) rc->Materials.resize(slot + 1);
        auto& m = rc->Materials[slot];
        NoteRenderSettingsChanged();
        if (!m) {
            // No material in this slot yet: start from the imported one's other maps.
            m = std::make_shared<MaterialAsset>();
            const Material& imported = rc->ModelRef->MeshMaterial(slot);
            m->Mat.NormalMap    = imported.NormalMap;
            m->Mat.MetallicMap  = imported.MetallicMap;
            m->Mat.RoughnessMap = imported.RoughnessMap;
            m->Mat.AOMap        = imported.AOMap;
            m->Mat.EmissiveMap  = imported.EmissiveMap;
        } else if (!m->Path.empty()) {
            // A .mat file is shared by everything using it: give this object its own copy rather
            // than repaint every other one (the file itself is left alone).
            m = std::make_shared<MaterialAsset>(*m);
            m->Path.clear();
        }
        m->Mat.AlbedoMap = tex;
        return true;
    }

    if (payloadType == "ASSET_FILE_PATH" && onObject) {
        if (ext == ".controller") {
            PushUndo(world, "Set Animator Controller");
            world.Registry.get_or_emplace<AnimatorControllerComponent>(target).Controller = rel;
            return true;
        }
        if (ext == ".fpsanim") {
            auto* fpc = world.Registry.try_get<FirstPersonControllerComponent>(target);
            if (!fpc) {
                Log::Warn("'" + FileName(path) + "' goes on an object with a First Person Controller.");
                return false;
            }
            PushUndo(world, "Set Weapon Definition");
            fpc->AnimationSet = rel;
            return true;
        }
    }

    // Onto a placed decal: swap its look, keeping its placement and overrides.
    if (payloadType == "ASSET_DECAL_PATH" && onObject) {
        auto* decal = world.Registry.try_get<DecalComponent>(target);
        if (!decal) return false;
        PushUndo(world, "Swap Decal");
        decal->AssetPath = path;
        return true;
    }
    return false;
}
