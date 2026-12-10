#include "UnitTestSupport.h"
#include "../Game/AmmoBox.h"
#include "../Game/WeaponPickup.h"
#include "../Game/World.h"
#include "../Game/Components.h"
#include "../Game/SceneSerializer.h"
#include "../Game/Weapons/FirstPersonWeapon.h"
#include "../Renderer/Model.h"
#include "../Core/Paths.h"
#include "AssetLibrary.h"
#include <filesystem>
#include <json.hpp>

namespace {

const char* kBox545 = "assets/Props/Ammo_Volkov/Models/SM_AmmoBox_Volkov545_Full.glb";
const char* kShut[2] = {"assets/Props/Ammo_Volkov/Models/SM_AmmoBox_Volkov545_Closed.glb",
                        "assets/Props/Ammo_Volkov/Models/SM_AmmoBox_Volkov918_Closed.glb"};

// The scene's Ammo Box block loads and saves.
void AmmoBoxSceneBlock() {
    using Json = nlohmann::json;
    World world;
    AssetLibrary assets;
    const Json box = {{"id", 0}, {"name", "Box"}, {"Ammo Box", {{"Caliber", "9x18"}, {"Open Time", 1.5}}}};
    CHECK(SceneSerializer::LoadFromString(world, assets, Json{{"formatVersion", 4}, {"empties", Json::array({box})}}.dump()));
    auto v = world.Registry.view<AmmoBoxComponent>();
    CHECK(v.size() == 1);
    if (v.size() == 1) {
        const auto& b = v.get<AmmoBoxComponent>(v.front());
        CHECK(b.Caliber == "9x18" && b.OpenTime == 1.5f);
    }
    CHECK(SceneSerializer::SaveToString(world).find("\"Ammo Box\"") != std::string::npos);
}

// The Volkov box's model carries its opening: the tray slides out of the lid's end, out past the carton.
void AmmoBoxModelOpens() {
    const std::string path = ProjectPaths::Resolve(kBox545);
    if (!std::filesystem::exists(std::filesystem::u8path(path))) {
        UnitTestSupport::Skip(std::string("no ") + kBox545 + " (the Drive's payload is not fetched)");
        return;
    }
    const auto model = Model::ImportDeferred(path, ModelImportSettings{});
    CHECK(model != nullptr);
    if (!model) return;
    const int clip = model->FindAnimation("Open");
    CHECK(clip >= 0);
    if (clip < 0) return;
    CHECK(std::abs(model->AnimationLength(clip) - 1.0f) < 0.05f);

    World w;
    const entt::entity e = w.CreateModelEntity(model->CreateInstance(), glm::vec3(0.0f, 0.0f, -0.6f), glm::vec3(0.0f),
                                               glm::vec3(1.0f), "Box");
    w.Registry.emplace<AmmoBoxComponent>(e).Caliber = "5.45x39";
    w.RebuildWorldTransformCache();
    const glm::vec3 eye(0.0f), look(0.0f, 0.0f, -1.0f);
    Model& m = *w.Registry.get<RenderableComponent>(e).ModelRef;
    const int tray = m.NodeIndex("tray");
    CHECK(tray >= 0);
    if (tray < 0) return;
    glm::mat4 shut, open;
    CHECK(AmmoBox::Update(w, eye, look, false, 0.016f).empty()); // starts, shut
    m.NodeModelTransform(tray, shut);
    CHECK(AmmoBox::Pick(w, eye, look) == e);
    CHECK(AmmoBox::Update(w, eye, look, true, 0.016f).empty()); // opens: nothing taken yet
    for (int i = 0; i < 80; ++i) AmmoBox::Update(w, eye, look, false, 1.0f / 60.0f);
    CHECK(w.Registry.get<AmmoBoxComponent>(e).Progress >= 1.0f);
    m.NodeModelTransform(tray, open);
    // Open, the tray (with the rounds) has slid out of the lid's end (-X), half the carton's length.
    CHECK(open[3].x < shut[3].x - 0.04f && std::abs(open[3].y - shut[3].y) < 0.005f);
    CHECK(AmmoBox::Update(w, eye, look, true, 0.016f) == "5.45x39"); // taken
    CHECK(w.Registry.all_of<DeactivatedTag>(e));
    CHECK(AmmoBox::Pick(w, eye, look) == entt::null);
}

// The game's boxes are shut (no tray, no rounds: a carton's worth of triangles) and one Interact takes them.
void AmmoBoxShutIsTakenAtOnce() {
    for (const char* rel : kShut) {
        const std::string path = ProjectPaths::Resolve(rel);
        if (!std::filesystem::exists(std::filesystem::u8path(path))) {
            UnitTestSupport::Skip(std::string("no ") + rel + " (the Drive's payload is not fetched)");
            return;
        }
        const auto model = Model::ImportDeferred(path, ModelImportSettings{});
        CHECK(model != nullptr);
        if (!model) return;
        CHECK(model->AnimationCount() == 0);
        CHECK(model->TriangleCount() > 0 && model->TriangleCount() <= 200);
        World w;
        const entt::entity e = w.CreateModelEntity(model->CreateInstance(), glm::vec3(0.0f, 0.0f, -0.6f), glm::vec3(0.0f),
                                                   glm::vec3(1.0f), "Box");
        w.Registry.emplace<AmmoBoxComponent>(e).Caliber = "9x18";
        w.RebuildWorldTransformCache();
        const glm::vec3 eye(0.0f), look(0.0f, 0.0f, -1.0f);
        CHECK(AmmoBox::Update(w, eye, look, false, 0.016f).empty());
        CHECK(AmmoBox::Pick(w, eye, look) == e);
        CHECK(AmmoBox::Update(w, eye, look, true, 0.016f) == "9x18"); // one press
        CHECK(w.Registry.all_of<DeactivatedTag>(e) && AmmoBox::Pick(w, eye, look) == entt::null);
    }
}

// A gun lying in the world: the scene's Weapon Pickup block loads and saves; Interact's pick finds it under the
// crosshair, and taking it hands back its weapon file and takes it out of the scene.
void WeaponPickupPickAndTake() {
    using Json = nlohmann::json;
    {
        World world;
        AssetLibrary assets;
        const Json gun = {{"id", 0}, {"name", "Gun"}, {"Weapon Pickup", {{"Weapon", "weapons/makarov.weapon.json"}}}};
        CHECK(SceneSerializer::LoadFromString(world, assets, Json{{"formatVersion", 4}, {"empties", Json::array({gun})}}.dump()));
        auto v = world.Registry.view<WeaponPickupComponent>();
        CHECK(v.size() == 1 && v.get<WeaponPickupComponent>(v.front()).Weapon == "weapons/makarov.weapon.json");
        CHECK(SceneSerializer::SaveToString(world).find("\"Weapon Pickup\"") != std::string::npos);
    }
    const char* rel = "assets/Weapons/MakarovPM/Weapon/MakarovPM_A_W_Idle.fbx";
    const std::string path = ProjectPaths::Resolve(rel);
    if (!std::filesystem::exists(std::filesystem::u8path(path))) {
        UnitTestSupport::Skip(std::string("no ") + rel + " (the Drive's payload is not fetched)");
        return;
    }
    const auto model = Model::ImportDeferred(path, ModelImportSettings{});
    CHECK(model != nullptr);
    if (!model) return;
    World w;
    const entt::entity e = w.CreateModelEntity(model->CreateInstance(), glm::vec3(0.0f, 0.0f, -0.8f), glm::vec3(0.0f),
                                               glm::vec3(1.0f), "Makarov");
    w.Registry.emplace<WeaponPickupComponent>(e).Weapon = "weapons/makarov.weapon.json";
    w.RebuildWorldTransformCache();
    const glm::vec3 eye(0.0f), look(0.0f, 0.0f, -1.0f);
    float d = -1.0f;
    CHECK(WeaponPickup::Pick(w, eye, look, &d) == e && d > 0.5f && d < 0.8f);
    CHECK(WeaponPickup::Pick(w, eye, glm::vec3(1.0f, 0.0f, 0.0f)) == entt::null); // looking away
    CHECK(WeaponPickup::Pick(w, glm::vec3(0.0f, 0.0f, 3.0f), look) == entt::null); // out of reach
    const WeaponPickupComponent got = WeaponPickup::Take(w, e);
    CHECK(got.Weapon == "weapons/makarov.weapon.json" && got.Attachment.empty());
    CHECK(w.Registry.all_of<DeactivatedTag>(e) && WeaponPickup::Pick(w, eye, look) == entt::null);
    CHECK(WeaponPickup::Take(w, entt::null).Weapon.empty());
}

// A box fills the guns of its caliber only: the magazine full, the chamber as it was.
void AmmoBoxFillsItsCaliber() {
    for (const char* f : {"weapons/aks74u.weapon.json", "weapons/makarov.weapon.json"})
        if (!std::filesystem::exists(std::filesystem::u8path(ProjectPaths::Resolve(f)))) {
            UnitTestSupport::Skip(std::string(f) + " is not in this project (packaged build)");
            return;
        }
    FirstPersonWeapon ak, pm;
    std::string why;
    CHECK(ak.Load("weapons/aks74u.weapon.json", why) && pm.Load("weapons/makarov.weapon.json", why));
    CHECK(ak.Definition().Caliber == "5.45x39" && pm.Definition().Caliber == "9x18");
    ak.Controller().SetAmmo({2, true});
    pm.Controller().SetAmmo({0, false});
    CHECK(!pm.FillFromBox("5.45x39") && pm.Controller().Ammo().Total() == 0);
    CHECK(ak.FillFromBox("5.45x39"));
    CHECK(ak.Controller().Ammo().Magazine == ak.Definition().Fire.Magazine && ak.Controller().Ammo().Chambered);
    CHECK(pm.FillFromBox("9x18") && pm.Controller().Ammo().Magazine == pm.Definition().Fire.Magazine &&
          !pm.Controller().Ammo().Chambered);
    CHECK(!ak.FillFromBox(""));
}

} // namespace

void RegisterAmmoBoxTests(UnitTestSupport::TestList& tests) {
    tests.push_back({"AmmoBox: the scene block loads and saves", AmmoBoxSceneBlock});
    tests.push_back({"AmmoBox: Interact opens the Volkov box (its Open clip), then takes it", AmmoBoxModelOpens});
    tests.push_back({"AmmoBox: a Weapon Pickup loads and saves, is picked under the crosshair and taken", WeaponPickupPickAndTake});
    tests.push_back({"AmmoBox: the game's shut boxes are a carton's triangles and one Interact takes them", AmmoBoxShutIsTakenAtOnce});
    tests.push_back({"AmmoBox: a box fills the guns of its caliber only", AmmoBoxFillsItsCaliber});
}
