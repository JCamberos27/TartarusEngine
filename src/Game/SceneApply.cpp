#include "SceneSerializerInternal.h"
#include "RenderSettingsEpoch.h"

namespace SceneDetail {


// Guards ApplySceneJson against runaway recursion when a prefab instance stub expands another
// scene fragment (#236 A2). A flattened .prefab never contains a "prefabInstances" key, so in
// normal use this only ever reaches depth 2; the cap just stops a hand-broken / cyclic file
// from looping forever. Main-thread only, same as g_LastLoadWarning.
int g_ApplyDepth = 0;
constexpr int kMaxApplyDepth = 8;
struct ApplyDepthGuard {
    ApplyDepthGuard()  { ++g_ApplyDepth; }
    ~ApplyDepthGuard() { --g_ApplyDepth; }
};


// #83 — every field read below uses json::value()/get<T>(), which THROW json::type_error on a
// wrong-typed value ("tag": 5, "name": null, a bool written as "true", ...). The wrapper turns
// any such exception into an ordinary load failure with a logged reason instead of letting it
// escape to main()'s outermost catch and close the editor. Callers restore the previous world
// on failure (see SceneSerializer::Load / Undo).
bool ApplySceneJsonImpl(World& world, AssetLibrary& assets, const json& root,
    bool clearFirst, std::vector<entt::entity>* outCreated,
    std::unordered_map<int, entt::entity>* outSourceOrder);
bool ApplySceneJson(World& world, AssetLibrary& assets, const json& root,
    bool clearFirst, std::vector<entt::entity>* outCreated,
    std::unordered_map<int, entt::entity>* outSourceOrder) {
    try {
        return ApplySceneJsonImpl(world, assets, root, clearFirst, outCreated, outSourceOrder);
    } catch (const std::exception& e) {
        Log::Error(std::string("Scene: the scene data is malformed and could not be loaded: ") + e.what());
        return false;
    }
}

// `clearFirst` false ADDS to the existing scene instead of replacing it — the difference
// between loading a scene and pasting/instantiating a fragment into one. `outCreated`, when
// given, collects every entity this call created so the caller can select or offset them.
bool ApplySceneJsonImpl(World& world, AssetLibrary& assets, const json& root,
    bool clearFirst, std::vector<entt::entity>* outCreated,
    std::unordered_map<int, entt::entity>* outSourceOrder) {
    ApplyDepthGuard depthGuard; // #236 A2 — bounds prefab-stub expansion recursion
    if (g_ApplyDepth > kMaxApplyDepth) {
        Log::Error("Scene: prefab instance nesting too deep (" + std::to_string(kMaxApplyDepth) +
                   "); stopping expansion. Is a .prefab referencing itself?");
        return false;
    }
    auto created = [&](entt::entity e) { if (outCreated) outCreated->push_back(e); };

    // #195: 0 (the default when the key is absent) means a legacy pre-#195 file or an entity-subset
    // fragment (BuildSceneJson never writes the field for those) — both fall straight through to
    // the existing presence-check reads below exactly as before this field existed. A recognized
    // version in between would take its own migration branch here as new incompatible versions are
    // added; there's only ever been version 1 so far, so there's nothing to branch on yet. A
    // version newer than this build knows about is still loaded best-effort (every read below
    // already tolerates an unrecognized/missing key), but is very likely missing data this build
    // can't interpret, so it's called out loudly rather than silently: Console now, and stashed for
    // the caller (e.g. the editor) to also raise as a dialog via SceneSerializer::TakeLoadWarning().
    if (g_ApplyDepth == 1) g_LastLoadWarning.clear(); // not a nested prefab expansion / paste: it would drop the file's warning
    int formatVersion = root.value("formatVersion", 0);
    if (formatVersion > kSceneFormatVersion) {
        std::string msg = "Scene: this file's format version (" + std::to_string(formatVersion) +
            ") is newer than this build supports (" + std::to_string(kSceneFormatVersion) +
            "). It was saved by a newer version of the engine — some data may be missing or "
            "misinterpreted after loading.";
        Log::Error(msg);
        g_LastLoadWarning = msg;
    }

    if (clearFirst) { world.Registry.clear(); g_prefabPristineCache.clear(); ++world.SceneLoads; } // #302 Part B
    // #196: scenes saved before IBL existed carry no ambient intensity — 1.0 (the physically
    // consistent value) is the right default for them, same as a brand-new scene.
    if (clearFirst) {
        world.Render.SkyAmbientIntensity    = root.value("skyAmbientIntensity",    1.0f);
        world.Render.Sky                    = SkySettingsFromJson(root.value("sky", json::object()));
        // #110 - local-light shadow budgets; absent in older scenes -> the old fixed caps.
        world.Render.MaxSpotShadows  = std::clamp(root.value("maxSpotShadows", 4), 0, SpotShadowMap::kMaxSpots);
        world.Render.MaxPointShadows = std::clamp(root.value("maxPointShadows", 2), 0, PointShadowMap::kMaxPoints);

        // v3+ scenes own these directly; a pre-v3 file has none of these keys and keeps the defaults.
        if (root.contains("exposureEV")) {
            world.Render.ExposureEV       = root.value("exposureEV", 0.0f);
            world.Render.TonemapOperator  = root.value("tonemapOperator", 1);
            world.Render.MsaaSamples      = root.value("msaaSamples", 4);
            world.Render.SsaoEnabled      = root.value("ssaoEnabled", false);
            world.Render.SsaoRadius       = std::clamp(root.value("ssaoRadius", 0.5f), 0.05f, 5.0f);
            world.Render.SsaoBias         = std::clamp(root.value("ssaoBias", 0.025f), 0.0f, 0.5f);
            world.Render.SsaoIntensity    = std::clamp(root.value("ssaoIntensity", 1.0f), 0.1f, 4.0f);
            world.Render.BloomEnabled     = root.value("bloomEnabled", false);
            world.Render.BloomThreshold   = root.value("bloomThreshold", 1.0f);
            world.Render.BloomKnee        = root.value("bloomKnee", 0.5f);
            world.Render.BloomIntensity   = root.value("bloomIntensity", 0.25f);
            world.Render.GradeTemperature   = std::clamp(root.value("gradeTemperature", 0.0f), -100.0f, 100.0f);
            world.Render.GradeTint          = std::clamp(root.value("gradeTint", 0.0f), -100.0f, 100.0f);
            world.Render.GradeContrast      = std::clamp(root.value("gradeContrast", 0.0f), -100.0f, 100.0f);
            world.Render.GradeSaturation    = std::clamp(root.value("gradeSaturation", 0.0f), -100.0f, 100.0f);
            world.Render.GradeColorFilter   = glm::vec3(1.0f);
            if (root.contains("gradeColorFilter") && root["gradeColorFilter"].is_array() && root["gradeColorFilter"].size() == 3)
                for (int i = 0; i < 3; ++i)
                    if (root["gradeColorFilter"][i].is_number())
                        world.Render.GradeColorFilter[i] = std::max(0.0f, root["gradeColorFilter"][i].get<float>());
    // Volumetric fog: absent in older scenes, which load with it off.
    world.Render.VolumetricEnabled       = root.value("volumetricEnabled", false);
    world.Render.VolumetricDensity       = std::clamp(root.value("volDensity", 0.02f), 0.0f, 10.0f);
    world.Render.VolumetricAnisotropy    = std::clamp(root.value("volAnisotropy", 0.6f), -0.95f, 0.95f);
    world.Render.VolumetricHeightFalloff = std::clamp(root.value("volHeightFalloff", 0.0f), 0.0f, 10.0f);
    world.Render.VolumetricBaseHeight    = root.value("volBaseHeight", 0.0f);
    world.Render.VolumetricAlbedo        = glm::vec3(0.9f);
    if (root.contains("volAlbedo") && root["volAlbedo"].is_array() && root["volAlbedo"].size() == 3)
        for (int i = 0; i < 3; ++i)
            if (root["volAlbedo"][i].is_number())
                world.Render.VolumetricAlbedo[i] = std::clamp(root["volAlbedo"][i].get<float>(), 0.0f, 1.0f);
    world.Render.VolumetricDistance      = std::clamp(root.value("volDistance", 64.0f), 4.0f, 1000.0f);
    world.Render.VolumetricQuality       = std::clamp(root.value("volQuality", 1), 0, 2);
            world.Render.ShadowsEnabled   = root.value("shadowsEnabled", true);
            world.Render.ShadowResolution = root.value("shadowResolution", 4096);
            world.Render.ShadowCascades   = root.value("shadowCascades", 4);
            world.Render.ShadowDistance   = root.value("shadowDistance", 500.0f);
            world.Render.ShadowCascadeSplit = std::clamp(root.value("shadowCascadeSplit", 0.75f), 0.0f, 0.98f);
        }
    }

    // Reconstructs HierarchyComponent parent links from the "id"/"parentId" fields written by
    // BuildSceneJson — both entries are created first (order-independent), then parents are
    // applied in a second pass so a parentId can point forward or backward in the file.
    std::unordered_map<int, entt::entity> idToEntity;
    // Two entities sharing a saved id makes parent links ambiguous (the later one wins, and children of the
    // earlier one attach to the wrong entity), so say so once per id instead of silently mislinking.
    std::unordered_set<int> warnedDuplicateIds;
    auto mapId = [&](int id, entt::entity e) {
        if (id < 0) return;
        const auto [it, inserted] = idToEntity.emplace(id, e);
        if (inserted) return;
        if (warnedDuplicateIds.insert(id).second)
            Log::Warn("Scene: more than one entity has the id " + std::to_string(id) + "; children of it may attach to the wrong one. Renumber the duplicates.");
        it->second = e;
    };
    std::vector<std::pair<entt::entity, int>> pendingParents;

    // OrderComponent (see Components.h): a full load restores it verbatim so save->load->save is
    // order-stable; a paste/prefab append (!clearFirst) keeps the fresh trailing value CreateXxx
    // already assigned, so it lands after the current scene. Legacy files with no "order" field
    // get sequential file-order values here, matching the old boxes->models->empties behaviour.
    int fallbackOrder = 0;
    int maxLoadedOrder = -1;
    // #119 — append mode: the fragment's own order values -> the new copies, handed back to the caller.
    std::unordered_map<int, entt::entity> sourceOrder;
    auto applyOrder = [&](entt::entity e, const json& j) {
        if (!clearFirst) {
            if (auto it = j.find("order"); it != j.end() && it->is_number_integer())
                sourceOrder[it->get<int>()] = e;
            return;
        }
        int order = j.value("order", fallbackOrder);
        fallbackOrder = std::max(fallbackOrder, order) + 1;
        maxLoadedOrder = std::max(maxLoadedOrder, order);
        world.Registry.emplace_or_replace<OrderComponent>(e, order);
    };

    bool migratedEulerRotations = false;
    auto applyRotation = [&](TransformComponent& transform, const json& object) {
        if (auto it = object.find("rotation"); it != object.end())
            SetTransformRotationFromJson(transform, *it, &migratedEulerRotations);
        else
            transform.SetRotationQuaternion(glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
    };

    if (root.contains("boxes")) {
        for (const auto& b : root["boxes"]) {
            // "alive" is a pre-ECS field: a shot-dead box used to be soft-deleted (kept in the
            // file, flagged inert) rather than removed, so an old save can still contain one —
            // skip creating it at all, which is externally indistinguishable from the old
            // soft-deleted state (nothing before ever displayed or collided with a dead box).
            if (!b.value("alive", true)) continue;

            // #122 - "position" / "scale" like every other entity; "center" / "size" in older files.
            const char* posKey = b.contains("position") ? "position" : "center";
            const char* scaleKey = b.contains("scale") ? "scale" : "size";
            glm::vec3 center = JsonToVec3(b.value(posKey, json::array({0, 0, 0})));
            glm::vec3 size = JsonToVec3(b.value(scaleKey, json::array({1, 1, 1})), glm::vec3(1.0f));
            glm::vec3 color = JsonToVec3(b.value("color", json::array({1, 1, 1})), glm::vec3(1.0f));
            std::string name = b.value("name", std::string());
            entt::entity e = world.CreateBox(center, size, color, glm::vec3(0.0f), name);
            applyRotation(world.Registry.get<TransformComponent>(e), b);
            ReadMaterialSlots(assets, b, world.Registry.get<RenderableComponent>(e)); // #120
            ReadRendererFlags(b, world.Registry.get<RenderableComponent>(e)); // #163
            ReadCommonComponents(b, world, e);
            applyOrder(e, b);
            created(e);

            int id = b.value("id", -1);
            mapId(id, e);
            int parentId = b.value("parentId", -1);
            if (parentId >= 0) pendingParents.emplace_back(e, parentId);
        }
    }

    if (root.contains("models")) {
        for (const auto& m : root["models"]) {
            std::string modelPath = ResolveAssetRef(m, "path", "pathGuid");
            if (modelPath.empty()) continue;

            auto model = assets.InstantiateModel(modelPath);

            std::string name = m.value("name", std::string("Model"));
            glm::vec3 position = JsonToVec3(m.value("position", json::array({0, 0, 0})));
            glm::vec3 scale = JsonToVec3(m.value("scale", json::array({1, 1, 1})), glm::vec3(1.0f));

            entt::entity e = world.CreateModelEntity(model, position, glm::vec3(0.0f), scale, name);
            applyRotation(world.Registry.get<TransformComponent>(e), m);
            auto& rc = world.Registry.get<RenderableComponent>(e);

            ReadMaterialSlots(assets, m, rc);
            // A slot the scene leaves empty uses the model's material remap (its .mat per imported
            // material, Unity's importer remap), as a newly placed copy does - so remap edits reach
            // objects placed before them. Slots the scene sets are kept.
            if (rc.ModelRef) assets.ApplyMaterialRemap(*rc.ModelRef, rc.Materials);
            NoteRenderSettingsChanged(); // existing entities too (undo, reload)
            ReadRendererFlags(m, rc); // #163
            ReadCommonComponents(m, world, e);
            applyOrder(e, m);
            created(e);

            int id = m.value("id", -1);
            mapId(id, e);
            int parentId = m.value("parentId", -1);
            if (parentId >= 0) pendingParents.emplace_back(e, parentId);
        }
    }

    if (root.contains("empties")) {
        for (const auto& en : root["empties"]) {
            glm::vec3 position = JsonToVec3(en.value("position", json::array({0, 0, 0})));
            glm::vec3 scale = JsonToVec3(en.value("scale", json::array({1, 1, 1})), glm::vec3(1.0f));
            entt::entity e = world.CreateEmptyEntity(position, glm::vec3(0.0f), scale,
                en.value("name", std::string("Empty")));
            applyRotation(world.Registry.get<TransformComponent>(e), en);
            ReadCommonComponents(en, world, e);
            applyOrder(e, en);
            created(e);

            int id = en.value("id", -1);
            mapId(id, e);
            int parentId = en.value("parentId", -1);
            if (parentId >= 0) pendingParents.emplace_back(e, parentId);
        }
    }

    // #236 A2 — expand prefab-instance stubs: rebuild the subtree from the .prefab, then apply
    // the stub's transform-only overrides on the root. A missing source becomes a visible
    // broken placeholder rather than a silent hole.
    if (root.contains("prefabInstances") && root["prefabInstances"].is_array()) {
        for (const auto& s : root["prefabInstances"]) {
            const std::string src = ResolveAssetRef(s, "source", "sourceGuid");
            glm::vec3 position = JsonToVec3(s.value("position", json::array({0, 0, 0})));
            glm::vec3 scale = JsonToVec3(s.value("scale", json::array({1, 1, 1})), glm::vec3(1.0f));
            const std::string name = s.value("name", std::string("Prefab Instance"));

            std::vector<entt::entity> instCreated;
            entt::entity rootE = entt::null;
            if (!src.empty())
                rootE = SceneSerializer::InstantiatePrefab(world, assets, src, &instCreated);

            const bool missing = (rootE == entt::null);
            if (missing) {
                rootE = world.CreateEmptyEntity(position, glm::vec3(0.0f), scale, name);
                applyRotation(world.Registry.get<TransformComponent>(rootE), s);
                world.Registry.emplace_or_replace<PrefabInstanceComponent>(
                    rootE, PrefabInstanceComponent{src, /*Missing=*/true});
                if (!src.empty())
                    Log::Warn("Prefab instance: source '" + src + "' could not be loaded; "
                              "inserted a placeholder so the reference isn't lost.");
                instCreated.push_back(rootE);
            } else {
                auto& t = world.Registry.get<TransformComponent>(rootE);
                t.Position = position;
                applyRotation(t, s);
                t.Scale = scale;
                world.TransformChanged(rootE);
                world.Registry.emplace_or_replace<NameComponent>(rootE, NameComponent{name});
            }

            // Root-level overrides carried by the stub.
            if (!s.value("active", true)) world.Registry.emplace_or_replace<DeactivatedTag>(rootE);
            else                          world.Registry.remove<DeactivatedTag>(rootE);
            if (s.value("static", false)) world.Registry.emplace_or_replace<StaticTag>(rootE);
            if (const int layer = s.value("layer", 0); layer > 0 && layer < LayerRegistry::kCount)
                world.Registry.emplace_or_replace<LayerComponent>(rootE, LayerComponent{layer});
            if (s.contains("tag"))
                world.Registry.emplace_or_replace<TagComponent>(rootE, s["tag"].get<std::string>());
            if (s.value("sceneHidden", false)) world.Registry.emplace_or_replace<HiddenInSceneTag>(rootE); // #122
            if (s.value("sceneLocked", false)) world.Registry.emplace_or_replace<SceneLockedTag>(rootE);

            // #302 Part B — overrides: replay onto the freshly rebuilt subtree, by prefab-local
            // index into instCreated (== the .prefab file's entity order). Two passes so a field
            // override can't land before its addComponent (matters for hand-edited files; the
            // diff already emits them in order).
            if (!missing && s.contains("overrides") && s["overrides"].is_array()) {
                auto entityFor = [&](const json& ov) -> entt::entity {
                    const int idx = ov.value("e", -1);
                    return (idx >= 0 && idx < (int)instCreated.size() && world.Registry.valid(instCreated[idx]))
                               ? instCreated[idx] : entt::null;
                };
                for (const auto& ov : s["overrides"]) {                     // pass 1: structural
                    const std::string op = ov.value("op", std::string());
                    if (op.empty()) continue;
                    entt::entity e = entityFor(ov);
                    if (e == entt::null) continue;
                    const std::string cn = ov.value("c", std::string());
                    for (const auto& rc : ComponentRegistry::All()) {
                        if (!ReflectComponentMatches(rc.Meta, cn.c_str())) continue;
                        if (op == "addComponent")         { if (!rc.Has(world.Registry, e)) rc.Add(world.Registry, e); }
                        else if (op == "removeComponent") { if (rc.Has(world.Registry, e)) rc.Remove(world.Registry, e); }
                        break;
                    }
                }
                for (const auto& ov : s["overrides"]) {                     // pass 2: field values
                    if (ov.contains("op") || !ov.contains("v")) continue;
                    entt::entity e = entityFor(ov);
                    if (e == entt::null) continue;
                    ApplyPrefabOverride(world, e,
                                        ov.value("c", std::string()), ov.value("f", std::string()), ov["v"]);
                }
            }

            applyOrder(rootE, s);
            for (entt::entity e : instCreated) created(e);

            const int id = s.value("id", -1);
            mapId(id, rootE);
            const int parentId = s.value("parentId", -1);
            if (parentId >= 0) pendingParents.emplace_back(rootE, parentId);
        }
    }

    if (clearFirst && maxLoadedOrder >= 0) world.EnsureNextOrderAtLeast(maxLoadedOrder + 1);

    for (const auto& [child, parentId] : pendingParents) {
        auto it = idToEntity.find(parentId);
        if (it != idToEntity.end()) world.AttachChildRaw(child, it->second);
    }

    // #202 - AttachChildRaw only refuses self-parenting, so a file whose parentIds form a loop
    // would load a genuine cycle: those entities are unreachable from any root, never draw, and
    // the loop gets written straight back out on the next save. Break it here, once the whole
    // graph exists, rather than refusing individual links in file order (which would depend on
    // which entity happened to be read first).
    world.RepairHierarchyCycles();

    // Terrains get their mesh now (the load gave them a flat stand-in), so Play's colliders, built before the
    // next frame's Sync, collide with the real surface.
    TerrainSystem::Sync(world);

    if (!clearFirst && outSourceOrder) *outSourceOrder = std::move(sourceOrder);

    // Even an empty v3 scene must advance to v4 on disk; otherwise it would be treated as a
    // migration candidate on every open forever. A scene with rotations sets the same message
    // through migratedEulerRotations; the format check covers the empty-scene case.
    if (migratedEulerRotations || (clearFirst && formatVersion < 4))
        g_MigrationLog.push_back("transform rotation storage migrated from YXZ Euler degrees to quaternions");

    return true;
}

} // namespace SceneDetail
