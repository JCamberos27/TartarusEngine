#include "UnitTestSupport.h"
#include "ComponentRegistry.h"
#include "SceneReferences.h"
#include "Core/Paths.h"
#include "AssetDatabase.h"
#include <filesystem>
#include <json.hpp>
#include "World.h"
#include "AssetLibrary.h"
#include "SceneSerializer.h"
#include <fstream>
#include <algorithm>
#include <functional>
#include <limits>
#include "Player.h"
#include "PhysicsWorld.h"
#include <chrono>
#include <thread>
#include <set>
#include <cmath>
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

namespace {
void TestSceneReferences() {
    using namespace Gameplay;
    World world;
    const auto root=world.CreateEmptyEntity({}, {}, {1,1,1}, "Lamp");
    const auto muzzle=world.CreateEmptyEntity({}, {}, {1,1,1}, "Muzzle Attachment");
    const auto flash=world.CreateEmptyEntity({}, {}, {1,1,1}, "Muzzle Flash");
    const auto optic=world.CreateEmptyEntity({}, {}, {1,1,1}, "Optic");
    world.AttachChildRaw(muzzle,root);world.AttachChildRaw(flash,muzzle);world.AttachChildRaw(optic,root);
    CHECK(SceneReferencePath(world,muzzle,flash)==std::optional<std::string>("Muzzle Flash"));
    CHECK(ResolveSceneReference(world,muzzle,"Muzzle Flash")==flash);
    CHECK(ResolveSceneReference(world,muzzle,"")==entt::null);
    CHECK(SceneReferencePath(world,muzzle,muzzle)==std::optional<std::string>("."));
    CHECK(SceneReferencePath(world,muzzle,optic)==std::optional<std::string>("../Optic"));
    // Resolve the saved reference in another instance, with different entity IDs.
    const auto clone=world.CreateEmptyEntity({}, {}, {1,1,1}, "Muzzle Attachment");
    const auto cloneFlash=world.CreateEmptyEntity({}, {}, {1,1,1}, "Muzzle Flash");
    world.AttachChildRaw(cloneFlash,clone);
    CHECK(ResolveSceneReference(world,clone,*SceneReferencePath(world,muzzle,flash))==cloneFlash);
    const auto duplicate=world.CreateEmptyEntity({}, {}, {1,1,1}, "Muzzle Flash");
    world.AttachChildRaw(duplicate,muzzle);
    CHECK(!SceneReferencePath(world,muzzle,duplicate));
    CHECK(ResolveSceneReference(world,muzzle,"Missing")==entt::null);
}
} // namespace

// A non-finite float field never breaks a scene: saved as 0 (JSON has no NaN; null used to fail the whole load), and a
// null an older build wrote loads with the field's default.
void TestSceneNonFiniteFloat() {
    World world; AssetLibrary assets;
    const auto e = world.CreateEmptyEntity({0,0,0},{0,0,0},{1,1,1},"Player");
    world.Registry.emplace<FirstPersonControllerComponent>(e).MoveSpeed = std::numeric_limits<float>::quiet_NaN();
    const std::string text = SceneSerializer::SaveToString(world, assets);
    World back;
    CHECK(SceneSerializer::LoadFromString(back, assets, text));
    int found = 0;
    for (auto [ent, fpc] : back.Registry.view<FirstPersonControllerComponent>().each()) { CHECK(fpc.MoveSpeed == 0.0f); ++found; }
    CHECK(found == 1);
    auto j = nlohmann::json::parse(text);
    std::function<void(nlohmann::json&)> nullOut = [&](nlohmann::json& n) {
        if (n.is_object()) { for (auto it = n.begin(); it != n.end(); ++it) { if (it.key() == "Move Speed" || it.key() == "MoveSpeed") *it = nullptr; else nullOut(*it); } }
        else if (n.is_array()) for (auto& x : n) nullOut(x);
    };
    nullOut(j);
    World old;
    CHECK(SceneSerializer::LoadFromString(old, assets, j.dump()));
    for (auto [ent, fpc] : old.Registry.view<FirstPersonControllerComponent>().each()) CHECK(fpc.MoveSpeed == FirstPersonControllerComponent{}.MoveSpeed);
}

// A freshly added component's asset field holds a project-relative path (like a decal's substrate
// texture): it saves with its GUID, the same as after a load, so save(load(save)) == save.
// The texture is the test's own (written under the project root, removed at the end), so it runs
// without the Drive assets (CI).
void TestFreshAssetRefRoundTrip() {
    namespace fs = std::filesystem;
    const std::string scratchRel = UnitTestSupport::TempName("unit-test-scratch-assetref");
    const fs::path scratch = fs::u8path(ProjectPaths::Resolve(scratchRel));
    std::error_code ec;
    fs::create_directories(scratch, ec);
    struct Cleanup { fs::path dir; ~Cleanup() { std::error_code e; fs::remove_all(dir, e); } } cleanup{scratch};
    const std::string albedo = scratchRel + "/T_Substrate.png";
    std::ofstream(fs::u8path(ProjectPaths::Resolve(albedo)), std::ios::binary) << "png";
    const AssetGuid guid = AssetDatabase::EnsureGuid(ProjectPaths::Resolve(albedo));
    CHECK(guid.IsValid());
    World world; AssetLibrary assets;
    const auto e = world.CreateEmptyEntity({0,0,0},{0,0,0},{1,1,1},"Decal");
    world.Registry.emplace<DecalComponent>(e).SubAlbedo = albedo;
    const std::string first = SceneSerializer::SaveToString(world, assets);
    nlohmann::json saved;
    std::function<void(const nlohmann::json&)> find = [&](const nlohmann::json& n) {
        if (n.is_object()) { for (auto it = n.begin(); it != n.end(); ++it) { if (it.key() == "Substrate Albedo") saved = *it; else find(*it); } }
        else if (n.is_array()) for (const auto& x : n) find(x);
    };
    find(nlohmann::json::parse(first));
    CHECK(saved.is_object() && saved.value("pathGuid", std::string()) == guid.ToString());
    World back; AssetLibrary assets2;
    CHECK(SceneSerializer::LoadFromString(back, assets2, first));
    CHECK(SceneSerializer::SaveToString(back, assets2) == first);

    // A Mesh Renderer added to an empty has no mesh yet: the object is still saved (as an empty), and
    // the save is stable.
    World meshless; AssetLibrary assets3;
    const auto a = meshless.CreateEmptyEntity({1,2,3},{0,0,0},{1,1,1},"Alpha");
    meshless.CreateEmptyEntity({0,0,0},{0,0,0},{1,1,1},"Beta");
    meshless.Registry.emplace<RenderableComponent>(a);
    const std::string withMeshless = SceneSerializer::SaveToString(meshless, assets3);
    CHECK(withMeshless.find("\"Alpha\"") != std::string::npos);
    World again; AssetLibrary assets4;
    CHECK(SceneSerializer::LoadFromString(again, assets4, withMeshless));
    int alphas = 0;
    for (auto [ent, n, t] : again.Registry.view<NameComponent, TransformComponent>().each())
        if (n.Name == "Alpha") { ++alphas; CHECK(t.Position == glm::vec3(1, 2, 3)); }
    CHECK(alphas == 1);
    CHECK(SceneSerializer::SaveToString(again, assets4) == withMeshless);
}

void RegisterGameplayTests(UnitTestSupport::TestList& tests) {
    tests.emplace_back("Scene: fresh components (asset path GUID, meshless Mesh Renderer) round-trip",TestFreshAssetRefRoundTrip);
    tests.emplace_back("Scene: a non-finite float field saves and loads",TestSceneNonFiniteFloat);
    tests.emplace_back("Prefab-relative draggable script references",TestSceneReferences);
}
