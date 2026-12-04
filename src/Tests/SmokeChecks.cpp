#include "Tests/SmokeChecks.h"

#include "AssetDatabase.h"
#include "AssetGuid.h"
#include "AssetLibrary.h"
#include "AtomicFile.h"
#include "Components.h"
#include "DecalTypes.h"
#include "EditorLayer.h"
#include "Log.h"
#include "Model.h"
#include "ParticleSystem.h"
#include "PhysicsWorld.h"
#include "AnimatorController.h"
#include "App/ScratchProfile.h"
#include "Camera.h"
#include "GameModuleAPI.h"
#include "MaterialAsset.h"
#include "MaterialPreviewRenderer.h"
#include "Core/Paths.h"
#include "SceneSerializer.h"
#include "Shader.h"
#include "ShaderLibrary.h"
#include "World.h"
#include "gl.h"

// stb_image_write.h's own sprintf() use, and entt's deprecated storage::in_use() (the entity counts, as main.cpp reads them).
#pragma warning(disable: 4996)
#include "PngWrite.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

namespace SmokeChecks {

// #132 - a smoke_project_sync* scene checks the project watcher end to end: files
// added, moved (the .meta left behind) and deleted outside the editor, applied by
// SyncProjectChanges. Each step pumps the watcher (inside this one frame) until
// it lands or 3 s pass.
void ProjectSync(EditorLayer& editor, World& world, AssetLibrary& assets) {
    namespace fs = std::filesystem;
    std::error_code se;
    const fs::path dir = ProjectPaths::Resolve("__smoke_sync");
    fs::remove_all(dir, se);
    fs::create_directories(dir, se);
    auto pump = [&](auto done) {
        for (int i = 0; i < 60 && !done(); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            editor.SyncProjectChanges(world, assets);
        }
        return (bool)done();
    };
    const std::string a = (dir / "a.png").string();
    const std::string m = (dir / "m.mat").string();
    const std::string c = (dir / "c.png").string();      // renamed in place
    const std::string b = (dir / "sub" / "c.png").string(); // then moved to a subfolder
    unsigned char px[4 * 4 * 4];
    for (int i = 0; i < 64; ++i) px[i] = (unsigned char)(i * 4);
    PngWrite::ToFile(std::filesystem::path(a).u8string(), 4, 4, 4, px, 16);
    const bool added = pump([&] { return !assets.FindListed(a).empty(); });
    const AssetGuid guidA = AssetDatabase::GuidForPath(a);
    const bool metaA = fs::exists(a + ".meta", se);
    // A material using it.
    AtomicFile::WriteBytes(m, "{\"matVersion\":1,\"albedoMap\":\"" + fs::path(a).generic_string() + "\"}");
    std::this_thread::sleep_for(std::chrono::milliseconds(3100)); // past the self-write window
    std::ofstream(m, std::ios::app) << "\n";                        // an outside edit: re-import it
    const bool matAdded = pump([&] { return !assets.FindListed(m).empty(); });
    // Rename it in place, alone: its .meta stays behind and must be carried over.
    fs::rename(a, c, se);
    const bool renamed = pump([&] { return !assets.FindListed(c).empty() && assets.FindListed(a).empty(); });
    const bool renamedGuid = guidA.IsValid() && AssetDatabase::GuidForPath(c) == guidA &&
                             fs::exists(c + ".meta", se) && !fs::exists(a + ".meta", se);
    // Then move it, with its .meta (what Explorer / git do), into a subfolder.
    fs::create_directories(dir / "sub", se);
    fs::rename(c + ".meta", b + ".meta", se);
    fs::rename(c, b, se);
    const bool moved = pump([&] { return !assets.FindListed(b).empty() && assets.FindListed(c).empty(); });
    const bool sameGuid = renamedGuid && AssetDatabase::GuidForPath(b) == guidA;
    const bool metaMoved = fs::exists(b + ".meta", se) && !fs::exists(c + ".meta", se);
    std::shared_ptr<MaterialAsset> mat = assets.LoadMaterial(assets.FindListed(m));
    const bool matFollowed = mat && mat->Mat.AlbedoMap &&
        AssetDatabase::PathKey(mat->AlbedoMapPath) == AssetDatabase::PathKey(b);
    // Delete it; its .meta goes with it.
    fs::remove(b, se);
    const bool removed = pump([&] { return assets.FindListed(b).empty(); });
    const bool metaCleaned = !fs::exists(b + ".meta", se);
    std::cout << "[SmokeTest]   project sync added=" << added << " meta=" << metaA << " matAdded=" << matAdded
              << " renamed=" << renamed << " moved=" << moved << " sameGuid=" << sameGuid << " metaMoved=" << metaMoved
              << " matFollowed=" << matFollowed
              << " removed=" << removed << " metaCleaned=" << metaCleaned << "\n";
    if (!(added && metaA && matAdded && renamed && moved && sameGuid && metaMoved && matFollowed && removed && metaCleaned))
        Log::Error("[SmokeTest] project sync check failed.");
    fs::remove_all(dir, se);
    pump([] { return false; }); // let the clean-up events drain before the next scene
}

// #107 - a smoke_materials* scene renders every loaded material, plus a chrome, a
// see-through and a glass one, through the material preview. Each must draw
// something distinct from the backdrop, lit from above (so the Inspector's flipped
// UVs are right), and ContentKey must follow edits. PNGs land in %TEMP% for a look.
void MaterialPreviews(World& world) {
    namespace fs = std::filesystem;
    std::error_code pe;
    const fs::path outDir = fs::temp_directory_path(pe) / ScratchFolderName("TartarusSmokeMaterialPreview", ScratchInstanceName());
    fs::create_directories(outDir, pe);
    // The scene's own materials: whatever else is still loaded (the startup scene's - the Sandbox
    // player's black clothing, near the backdrop's colour) isn't what this scene tests.
    std::vector<std::shared_ptr<MaterialAsset>> mats;
    for (auto [e, rc] : world.Registry.view<RenderableComponent>().each())
        for (const auto& m : rc.Materials)
            if (m && std::find(mats.begin(), mats.end(), m) == mats.end()) mats.push_back(m);
    auto extra = [&](const char* name, auto setup) {
        auto m = std::make_shared<MaterialAsset>();
        m->Name = name;
        setup(*m);
        mats.push_back(m);
    };
    extra("chrome", [](MaterialAsset& m) { m.Mat.BaseColor = glm::vec3(0.95f); m.Mat.Metallic = 1.0f; m.Mat.Roughness = 0.08f; });
    extra("red_plastic", [](MaterialAsset& m) { m.Mat.BaseColor = glm::vec3(0.8f, 0.05f, 0.05f); m.Mat.Roughness = 0.45f; });
    extra("see_through", [](MaterialAsset& m) { m.Mat.BaseColor = glm::vec3(0.1f, 0.3f, 0.9f);
                                                m.RenderQueue = MaterialAsset::Queue::Transparent; m.Opacity = 0.35f; });
    MaterialPreviewRenderer preview;
    const int kPx = 128;
    unsigned int readFbo = 0;
    glGenFramebuffers(1, &readFbo);
    int bad = 0, drawn = 0;
    std::string names;
    for (const auto& m : mats) {
        if (!m || m->Missing) continue;
        const unsigned int tex = preview.Render(m, MaterialPreviewRenderer::Shape::Sphere, 0.5f, 0.3f, kPx, kPx);
        std::vector<unsigned char> px((size_t)kPx * kPx * 4);
        GLint prevRead = 0;
        glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &prevRead);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, readFbo);
        glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
        if (tex) glReadPixels(0, 0, kPx, kPx, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
        glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, (unsigned int)prevRead);
        auto at = [&](int x, int y) { const unsigned char* p = &px[((size_t)y * kPx + x) * 4]; return glm::vec3(p[0], p[1], p[2]); };
        // Average over a band: GL rows run bottom-up, so y > kPx/2 is the top of the image.
        auto band = [&](int y0, int y1) {
            glm::vec3 sum(0.0f); int n = 0;
            for (int y = y0; y < y1; ++y) for (int x = kPx * 3 / 8; x < kPx * 5 / 8; ++x) { sum += at(x, y); ++n; }
            return sum / (float)std::max(n, 1);
        };
        const glm::vec3 corner = at(2, 2), centre = band(kPx * 7 / 16, kPx * 9 / 16);
        const glm::vec3 top = band(kPx * 5 / 8, kPx * 3 / 4), bottom = band(kPx / 4, kPx * 3 / 8);
        const float lum = [](glm::vec3 c) { return c.r * 0.3f + c.g * 0.59f + c.b * 0.11f; }(top);
        const float lumB = bottom.r * 0.3f + bottom.g * 0.59f + bottom.b * 0.11f;
        const bool distinct = glm::length(centre - corner) > 12.0f;
        const bool opaque = m->RenderQueue == MaterialAsset::Queue::Opaque;
        const bool litFromAbove = !opaque || lum >= lumB - 2.0f; // not meaningful through glass
        ++drawn;
        const std::string name = m->Name.empty() ? fs::path(m->Path).stem().string() : m->Name;
        names += " " + name;
        if (!tex || !distinct || !litFromAbove) {
            ++bad;
            Log::Error("[SmokeTest] material preview '" + name + "' tex=" + std::to_string(tex) +
                       " distinct=" + std::to_string(distinct) + " litFromAbove=" + std::to_string(litFromAbove));
        }
        // Flip to top-down rows for the PNG.
        std::vector<unsigned char> flipped(px.size());
        for (int y = 0; y < kPx; ++y)
            std::memcpy(&flipped[(size_t)y * kPx * 4], &px[(size_t)(kPx - 1 - y) * kPx * 4], (size_t)kPx * 4);
        PngWrite::ToFile((outDir / (name + ".png")).u8string(), kPx, kPx, 4, flipped.data(), kPx * 4);
    }
    glDeleteFramebuffers(1, &readFbo);
    // ContentKey: stable, and follows a value edit and a queue change.
    bool keyOk = !mats.empty();
    if (keyOk) {
        MaterialAsset& m = *mats.back();
        const std::uint64_t k0 = MaterialPreviewRenderer::ContentKey(m);
        keyOk = k0 == MaterialPreviewRenderer::ContentKey(m);
        m.Mat.BaseColor.r += 0.1f;
        const std::uint64_t k1 = MaterialPreviewRenderer::ContentKey(m);
        m.RenderQueue = MaterialAsset::Queue::Opaque;
        const std::uint64_t k2 = MaterialPreviewRenderer::ContentKey(m);
        keyOk = keyOk && k1 != k0 && k2 != k1;
    }
    std::cout << "[SmokeTest]   material previews drawn=" << drawn << " bad=" << bad << " keyOk=" << keyOk
              << " (" << outDir.string() << ":" << names << ")" << std::endl;
    if (bad || !keyOk || drawn < 4) Log::Error("[SmokeTest] material preview check failed.");
}

// #176 - a smoke_prefab* scene round-trips Prefab Mode: save a box as a temp
// prefab, place two instances, open the prefab, add a child, go back to the
// scene, and check both instances picked the child up and the scene's own
// objects came back.
void PrefabMode(EditorLayer& editor, World& world, AssetLibrary& assets) {
    std::error_code pe;
    const std::filesystem::path dir = std::filesystem::temp_directory_path(pe) / ScratchFolderName("TartarusSmokePrefab", ScratchInstanceName());
    std::filesystem::create_directories(dir, pe);
    const std::string prefabPath = (dir / "crate.prefab").string();
    const size_t sceneEntities = world.Registry.storage<entt::entity>().in_use();
    entt::entity src = world.CreateBox(glm::vec3(0.0f, 0.5f, 0.0f), glm::vec3(1.0f), glm::vec3(0.8f, 0.5f, 0.2f),
                                       glm::vec3(0.0f), "Crate");
    SceneSerializer::SavePrefab(world, src, prefabPath);
    world.DestroyEntityAndChildren(src);
    auto countChildren = [&](entt::entity e) {
        int n = 0;
        for (auto [c, h] : world.Registry.view<HierarchyComponent>().each()) if (h.Parent == e) ++n;
        return n;
    };
    for (float x : {-2.0f, 2.0f}) {
        entt::entity inst = SceneSerializer::InstantiatePrefab(world, assets, prefabPath);
        world.Registry.get<TransformComponent>(inst).Position.x = x;
    }
    editor.EnterPrefabMode(world, assets, prefabPath);
    const bool entered = editor.InPrefabMode();
    int rootsInPrefab = 0;
    entt::entity proot = entt::null;
    for (auto [e, t] : world.Registry.view<TransformComponent>().each()) {
        const auto* h = world.Registry.try_get<HierarchyComponent>(e);
        if (!h || h->Parent == entt::null) { ++rootsInPrefab; proot = e; }
    }
    if (proot != entt::null) {
        entt::entity child = world.CreateEmptyEntity(glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.0f), glm::vec3(1.0f), "Lid");
        world.SetParent(child, proot);
        // Imported meshes are initially top-level, including on an edit path
        // that hasn't marked the prefab dirty. Closing must save them too.
        world.CreateEmptyEntity(glm::vec3(2.0f, 1.0f, 0.0f), glm::vec3(0.0f), glm::vec3(1.0f), "Dropped Mesh");
    }
    editor.ExitPrefabMode(world, assets);
    const bool saved = !editor.InPrefabMode();
    int instances = 0, withChild = 0;
    for (auto [e, pi] : world.Registry.view<PrefabInstanceComponent>().each()) {
        ++instances;
        if (countChildren(e) == 2) ++withChild;
    }
    const size_t after = world.Registry.storage<entt::entity>().in_use();
    std::cout << "[SmokeTest]   prefab mode entered=" << entered << " rootsInPrefab=" << rootsInPrefab
              << " saved=" << saved << " exited=" << !editor.InPrefabMode() << " instances=" << instances
              << " withChild=" << withChild << " sceneEntities=" << sceneEntities << "->" << after << "\n";
    if (!entered || !saved || editor.InPrefabMode() || instances != 2 || withChild != 2)
        Log::Error("[SmokeTest] Prefab Mode round trip failed.");
    std::filesystem::remove_all(dir, pe);
}

// The regression checks run once on every scene right after it loads.
void SceneLoaded(World& world, AssetLibrary& assets, const std::string& path) {
    // #116 regression: the exact triangle raycast behind editor picking / surface
    // snapping. smoke_min's cube is centred at y=1 with size 2 (top face y=2), rotated
    // 20 deg about Y, so a ray straight down from y=10 must hit it 8 units out.
    if (path.find("smoke_min") != std::string::npos) {
        float bestT = 1e30f;
        for (auto re : world.Registry.view<RenderableComponent>()) {
            const auto& rc = world.Registry.get<RenderableComponent>(re);
            float t;
            if (rc.ModelRef && rc.ModelRef->RaycastTriangles(world.ComposeWorldTransform(re),
                    glm::vec3(0.0f, 10.0f, 0.0f), glm::vec3(0.0f, -1.0f, 0.0f), t))
                bestT = std::min(bestT, t);
        }
        if (std::abs(bestT - 8.0f) > 0.01f)
            Log::Error("[SmokeTest] triangle raycast expected t=8, got " + std::to_string(bestT));
        else
            std::cout << "[SmokeTest]   triangle raycast OK (t=" << bestT << ")" << std::endl;
    }
    // #81 regression: the undo/redo path round-trips the scene + asset library
    // through SaveToString/LoadFromString. It must neither throw (GUID PathRef
    // entries used to crash it) nor drop/re-import library assets.
    {
        auto countEntities = [&]() {
            std::size_t n = 0;
            world.Registry.view<TransformComponent>().each([&](auto...) { ++n; });
            return n;
        };
        const std::size_t entsBefore = countEntities();
        const std::size_t modelsBefore = assets.Models().size();
        const std::size_t texBefore = assets.Textures().size();
        const std::size_t matsBefore = assets.Materials().size();
        bool rtOk = false;
        try {
            const std::string snap = SceneSerializer::SaveToString(world, assets);
            rtOk = SceneSerializer::LoadFromString(world, assets, snap);
        } catch (const std::exception& e) {
            Log::Error(std::string("[SmokeTest] undo snapshot round-trip threw: ") + e.what());
        }
        if (!rtOk || countEntities() != entsBefore || assets.Models().size() != modelsBefore ||
            assets.Textures().size() != texBefore || assets.Materials().size() != matsBefore)
            Log::Error("[SmokeTest] undo snapshot round-trip changed the scene or asset library.");
        else
            std::cout << "[SmokeTest]   undo round-trip OK (" << entsBefore << " entities, "
                      << modelsBefore << " models, " << texBefore << " textures, "
                      << matsBefore << " materials)" << std::endl;
    }
    // #96 regression: placed instances of one imported file share its data (one
    // import, one set of GPU buffers), also after the undo round-trip above.
    {
        std::map<std::string, const Material*> firstMat;
        for (auto re : world.Registry.view<RenderableComponent>()) {
            const auto& rc = world.Registry.get<RenderableComponent>(re);
            if (!rc.ModelRef || rc.ModelRef->MeshCount() == 0 ||
                rc.ModelRef->Path().rfind("primitive://", 0) == 0) continue;
            const Material* m0 = &rc.ModelRef->MeshMaterial(0);
            auto [it, isNew] = firstMat.emplace(rc.ModelRef->Path(), m0);
            if (!isNew && it->second != m0)
                Log::Error("[SmokeTest] two instances of '" + rc.ModelRef->Path() +
                           "' do not share their imported data.");
            const glm::vec3 bmin = rc.ModelRef->BoundsMin(), bmax = rc.ModelRef->BoundsMax();
            if (isNew) {
                const Material& m = rc.ModelRef->MeshMaterial(0);
                std::cout << "[SmokeTest]   model " << std::filesystem::path(rc.ModelRef->Path()).filename().string()
                          << " bounds (" << bmin.x << "," << bmin.y << "," << bmin.z << ")-("
                          << bmax.x << "," << bmax.y << "," << bmax.z << ") albedoMap="
                          << (m.AlbedoMap ? "yes" : "no")
                          // #113 - KHR_texture_transform lands here, so a regression shows up
                          // as uv=1,1+0,0 on a model that should carry a transform.
                          << " uv=" << m.UVTiling.x << "," << m.UVTiling.y
                          << "+" << m.UVOffset.x << "," << m.UVOffset.y << std::endl;
            }
        }
    }
}

// The smoke_play probe, at the end of each Play cycle's run.
void PlayProbe(World& world, const Camera& playCamera, bool playUsesPlayer) {
    // #114 regression: every simulated body must still be somewhere sane
    // (finite, near the scene) — a parented body used to be teleported by
    // writing its world pose into its local transform.
    for (entt::entity rbE : world.Registry.view<RigidbodyComponent, TransformComponent>()) {
        const glm::vec3 p = world.WorldSpaceTransform(rbE).Position;
        const bool sane = std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z) &&
                          glm::length(p) < 1000.0f;
        std::cout << "[SmokeTest]   body " << entt::to_integral(rbE) << " at world (" << p.x
                  << ", " << p.y << ", " << p.z << ")" << std::endl;
        if (!sane) Log::Error("[SmokeTest] simulated body ended up at a non-finite / far-away position.");
    }
    { // #165 - which camera Play ran through, and where it ended up
        const Camera& pc = playCamera;
        std::cout << "[SmokeTest]   play camera=" << (playUsesPlayer ? "player" : "scene")
                  << " pos=(" << pc.Position.x << ", " << pc.Position.y << ", " << pc.Position.z
                  << ") yaw=" << pc.Yaw << " fov=" << pc.Fov << "\n";
    }
    { // #170 - filtered queries straight down through the scene origin
        const float o[3] = {0.0f, 50.0f, 0.0f}, down[3] = {0.0f, -1.0f, 0.0f};
        const float he[3] = {0.25f, 0.25f, 0.25f}, p1[3] = {-0.5f, 50.0f, 0.0f}, p2[3] = {0.5f, 50.0f, 0.0f};
        QueryFilter all, none; none.LayerMask = 0u;
        RaycastHit hits[16], box, cap, masked;
        const int n = PhysicsWorld::RaycastAll(o, down, 100.0f, all, hits, 16);
        const bool boxHit = PhysicsWorld::BoxCast(o, he, nullptr, down, 100.0f, all, box);
        const bool capHit = PhysicsWorld::CapsuleCast(p1, p2, 0.2f, down, 100.0f, all, cap);
        const bool maskedHit = PhysicsWorld::RaycastFiltered(o, down, 100.0f, none, masked);
        const float oc[3] = {0.0f, 0.0f, 0.0f}, big[3] = {50.0f, 50.0f, 50.0f};
        const int overlaps = PhysicsWorld::OverlapBox(oc, big, nullptr, all, nullptr, 0);
        std::cout << "[SmokeTest]   queries rayAll=" << n
                  << (n > 0 ? " firstDist=" + std::to_string(hits[0].Distance) : std::string())
                  << " box=" << boxHit << (boxHit ? "@" + std::to_string(box.Distance) : std::string())
                  << " capsule=" << capHit << (capHit ? "@" + std::to_string(cap.Distance) : std::string())
                  << " maskNone=" << maskedHit << " overlapBox=" << overlaps << "\n";
        // #201 - deactivating the collider under the ray while playing must
        // take its actor out of the PhysX scene (it used to stay, invisible).
        if (n > 0 && hits[0].Entity != 0xFFFFFFFFu) {
            const entt::entity hitE = static_cast<entt::entity>(hits[0].Entity);
            if (world.Registry.valid(hitE)) {
                world.Registry.emplace_or_replace<DeactivatedTag>(hitE);
                world.RebuildWorldTransformCache(); // derives InactiveTag
                PhysicsWorld::Step(0.0f, world, {});
                RaycastHit after;
                const bool again = PhysicsWorld::RaycastFiltered(o, down, 100.0f, all, after) &&
                                   after.Entity == hits[0].Entity;
                std::cout << "[SmokeTest]   deactivate-sync hitAgain=" << again << "\n";
                if (again) Log::Error("[SmokeTest] a deactivated collider was still hit by a raycast.");
                // Put it back: the scene outlives this check (later Play
                // cycles re-run it), so the probe must not leave a mark.
                world.Registry.remove<DeactivatedTag>(hitE);
                world.RebuildWorldTransformCache();
                PhysicsWorld::Step(0.0f, world, {});
            }
        }
    }
    for (auto [ae, ac] : world.Registry.view<const AnimatorControllerComponent>().each()) { // #175 Part B
        const auto* arc = world.Registry.try_get<RenderableComponent>(ae);
        const Model* am = arc ? arc->ModelRef.get() : nullptr;
        std::cout << "[SmokeTest]   animator " << entt::to_integral(ae) << " state=" << ac.StateName
                  << " clip=" << (am && am->CurrentAnimation() >= 0 ? am->AnimationName(am->CurrentAnimation()) : std::string("(none)"))
                  << " params=" << ac.Params.size();
        if (ac.RootMotion.Mode != 0) { // where root motion has taken the object
            const glm::vec3 p = world.WorldSpaceTransform(ae).Position;
            std::cout << " rootMotion=" << ac.RootMotion.Mode << " bone=" << ac.RootMotion.ResolvedBone
                      << " speed=" << ac.RootMotion.Speed << " pos=(" << p.x << ", " << p.y << ", " << p.z << ")";
        }
        std::cout << "\n";
    }
    for (auto [pe, ps] : world.Registry.view<const ParticleSystemComponent>().each()) { // #177
        glm::vec3 lo(1e9f), hi(-1e9f);
        for (const auto& pt : ps.Live) { lo = glm::min(lo, pt.Pos); hi = glm::max(hi, pt.Pos); }
        std::cout << "[SmokeTest]   particles " << entt::to_integral(pe) << " live=" << ps.Live.size();
        if (!ps.Live.empty()) std::cout << " y=[" << lo.y << ", " << hi.y << "]";
        std::cout << "\n";
    }
}

namespace {
// Every sampler type of GL 4.6 core (spec table 7.3; the loader in extern/glloader defines none of them): all take a
// texture unit. Images take image units, not these.
bool IsSamplerType(GLenum t) {
    static constexpr GLenum kSamplers[] = {
        0x8B5D, 0x8B5E, 0x8B5F, 0x8B60, 0x8B61, 0x8B62, 0x8B63, 0x8B64, // 1D 2D 3D CUBE 1D_SHADOW 2D_SHADOW 2D_RECT(_SHADOW)
        0x8DC0, 0x8DC1, 0x8DC2, 0x8DC3, 0x8DC4, 0x8DC5,                 // 1D/2D_ARRAY BUFFER 1D/2D_ARRAY_SHADOW CUBE_SHADOW
        0x8DC9, 0x8DCA, 0x8DCB, 0x8DCC, 0x8DCD, 0x8DCE, 0x8DCF, 0x8DD0, // INT_SAMPLER_*
        0x8DD1, 0x8DD2, 0x8DD3, 0x8DD4, 0x8DD5, 0x8DD6, 0x8DD7, 0x8DD8, // UNSIGNED_INT_SAMPLER_*
        0x9108, 0x9109, 0x910A, 0x910B, 0x910C, 0x910D,                 // (INT_/UNSIGNED_INT_)SAMPLER_2D_MULTISAMPLE(_ARRAY)
        0x900C, 0x900D, 0x900E, 0x900F,                                 // SAMPLER_CUBE_MAP_ARRAY(_SHADOW), INT_, UNSIGNED_INT_
    };
    return std::find(std::begin(kSamplers), std::end(kSamplers), t) != std::end(kSamplers);
}

// One linked program's samplers: two of different types on one texture unit make every draw through it fail
// GL_INVALID_OPERATION ("program texture usage"). Returns the clashes found; adds the samplers it read to `samplers`.
int SamplerClashes(GLuint prog, const std::string& label, int& samplers) {
    GLint linked = 0, count = 0, maxLen = 0;
    glGetProgramiv(prog, GL_LINK_STATUS, &linked);
    if (!linked) return 0;
    glGetProgramiv(prog, GL_ACTIVE_UNIFORMS, &count);
    glGetProgramiv(prog, GL_ACTIVE_UNIFORM_MAX_LENGTH, &maxLen);
    std::vector<char> name((size_t)std::max(maxLen, 1));
    std::map<GLint, std::pair<GLenum, std::string>> byUnit;
    int clashes = 0;
    for (GLint i = 0; i < count; ++i) {
        GLint size = 0;
        GLenum type = 0;
        GLsizei len = 0;
        glGetActiveUniform(prog, (GLuint)i, (GLsizei)name.size(), &len, &size, &type, name.data());
        if (!IsSamplerType(type)) continue;
        const std::string n(name.data(), (size_t)len);
        const GLint loc = glGetUniformLocation(prog, n.c_str());
        if (loc < 0) continue;
        GLint unit = 0;
        glGetUniformiv(prog, loc, &unit);
        ++samplers;
        auto [it, fresh] = byUnit.emplace(unit, std::make_pair(type, n));
        if (!fresh && it->second.first != type) {
            ++clashes;
            Log::Error("[SmokeTest] sampler units: program " + std::to_string(prog) + " (" + label + "): '" + n +
                       "' and '" + it->second.second + "' are different sampler types on texture unit " +
                       std::to_string(unit));
        }
    }
    return clashes;
}
} // namespace

void SamplerUnits() {
    // The impostor programs only build when a scene has impostor sets (ImpostorRenderer::WarmUp), and their atlases are
    // asset payloads CI doesn't have: build the lit one here so its units are checked everywhere.
    Shader impostorLit(ShaderLibrary::ReadFileRequired("Impostor.vert.glsl"),
                       ShaderLibrary::ReadFileRequired("ImpostorLit.frag.glsl"), "SmokeImpostorLit");
    int programs = 0, samplers = 0, clashes = 0;
    if (impostorLit.Program()) {
        ++programs;
        clashes += SamplerClashes(impostorLit.Program(), "ImpostorLit", samplers);
    } else {
        Log::Error("[SmokeTest] sampler units: ImpostorLit didn't build");
    }
    // Every other live program: GL names are small and dense, so a scan of the low range finds them all. Names past
    // 8191 are not checked (a smoke run creates a few hundred programs and shaders between them).
    for (GLuint p = 1; p < 8192; ++p) {
        if (p == impostorLit.Program() || !glIsProgram(p)) continue;
        ++programs;
        clashes += SamplerClashes(p, "live", samplers);
    }
    std::cout << "[SmokeTest]   sampler units: " << programs << " program(s), " << samplers << " sampler(s), " << clashes
              << " clash(es)" << std::endl;
}

} // namespace SmokeChecks
