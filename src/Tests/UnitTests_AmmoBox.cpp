#include "UnitTestSupport.h"
#include "../Game/AmmoBox.h"
#include "../Game/WeaponPickup.h"
#include "../Game/Interaction.h"
#include "../Game/LightSwitch.h"
#include "../Game/Openable.h"
#include "../Game/SetupWatch.h"
#include "PhysicsWorld.h"
#include "World.h"
#include "Components.h"
#include "../Game/SceneSerializer.h"
#include "../Game/Weapons/FirstPersonWeapon.h"
#include "../Renderer/Model.h"
#include "../Core/Paths.h"
#include "AssetLibrary.h"
#include <glm/gtc/matrix_transform.hpp>
#include <cmath>
#include <filesystem>
#include <random>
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
    Model& m = *w.ModelOf(w.Registry.get<RenderableComponent>(e));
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


// Interact's reach test never throws away a box the ray-box would have hit.
void InteractionMayReachIsConservative() {
    std::mt19937 rng(7);
    std::uniform_real_distribution<float> u(-1.0f, 1.0f);
    int far = 0;
    for (int i = 0; i < 4000; ++i) {
        const glm::vec3 lo(-0.05f - 0.3f * std::fabs(u(rng)), -0.05f - 0.3f * std::fabs(u(rng)), -0.05f - 0.3f * std::fabs(u(rng)));
        const glm::vec3 hi(0.05f + 0.3f * std::fabs(u(rng)), 0.05f + 0.3f * std::fabs(u(rng)), 0.05f + 0.3f * std::fabs(u(rng)));
        glm::mat4 x = glm::translate(glm::mat4(1.0f), glm::vec3(u(rng), u(rng), u(rng)) * 4.0f);
        x = glm::rotate(x, u(rng) * 3.0f, glm::normalize(glm::vec3(u(rng), u(rng) + 2.0f, u(rng))));
        x = glm::scale(x, glm::vec3(0.4f + std::fabs(u(rng)) * 2.0f, 0.4f + std::fabs(u(rng)) * 2.0f, 0.4f + std::fabs(u(rng)) * 2.0f));
        const glm::vec3 eye = glm::vec3(u(rng), u(rng), u(rng)) * 1.5f;
        const glm::vec3 dir = glm::normalize(glm::vec3(u(rng), u(rng), u(rng)) + glm::vec3(0.01f));
        const float reach = Openable::kReach;
        const float d = Openable::RayBox(x, lo, hi, eye, dir);
        if (!Interaction::MayReach(x, lo, hi, eye, reach)) {
            ++far;
            CHECK(d < 0.0f || d >= reach); // rejected: the ray-box finds nothing inside reach either
        }
    }
    CHECK(far > 500); // and it does reject
}

// Every kind that Interact reaches asks the world "is a wall in front?" along the one crosshair ray: it is cast once a
// frame (per eye and direction), not once per kind and per press; a wall in front still blocks what is behind it.
// A small flat model the tests can place (the same one Openable's and LightSwitch's tests use).
std::shared_ptr<Model> InteractTestModel() {
    const std::string path = ProjectPaths::Resolve("assets/Test/UVTransform/uv_transform_quad.gltf");
    if (!std::filesystem::exists(std::filesystem::u8path(path))) {
        UnitTestSupport::Skip("no test model (assets/Test/UVTransform)");
        return nullptr;
    }
    return Model::ImportDeferred(path, ModelImportSettings{});
}

void InteractionCastsOneRay() {
    const auto model = InteractTestModel();
    if (!model) return;
    World w;
    // Each model placed so the ray along -Z from the origin enters its bounds `front` metres out.
    const glm::vec3 lo = model->BoundsMin(), hi = model->BoundsMax();
    auto place = [&](float front, const char* name) {
        return w.CreateModelEntity(model, glm::vec3(-(lo.x + hi.x) * 0.5f, -(lo.y + hi.y) * 0.5f, -front - hi.z), glm::vec3(0.0f),
                                   glm::vec3(1.0f), name);
    };
    const entt::entity door = place(0.4f, "door"), sw = place(1.0f, "switch"), box = place(1.2f, "box"), gun = place(1.4f, "gun");
    w.Registry.emplace<OpenableComponent>(door);
    w.Registry.emplace<LightSwitchComponent>(sw).Circuit = "Test";
    w.Registry.emplace<AmmoBoxComponent>(box).Caliber = "9x18";
    w.Registry.emplace<WeaponPickupComponent>(gun).Weapon = "weapons/makarov.weapon.json";
    w.RebuildWorldTransformCache();
    PhysicsWorld::Create(w);
    CHECK(PhysicsWorld::IsActive());
    if (!PhysicsWorld::IsActive()) return;
    const glm::vec3 eye(0.0f), look(0.0f, 0.0f, -1.0f);
    // The first Update of each starts what was added.
    Openable::Update(w, eye, look, false, 0.0f);
    LightSwitch::Update(w, eye, look, false);
    AmmoBox::Update(w, eye, look, false, 0.0f);
    Interaction::Invalidate(w);

    const unsigned long long before = Interaction::RaysCast();
    CHECK(Openable::Pick(w, eye, look) == door);
    CHECK(LightSwitch::Pick(w, eye, look) == sw);
    CHECK(AmmoBox::Pick(w, eye, look) == box);
    CHECK(WeaponPickup::Pick(w, eye, look) == gun);
    CHECK(Interaction::RaysCast() == before + 1); // four kinds, one ray
    CHECK(AmmoBox::Pick(w, glm::vec3(0.0f, 0.001f, 0.0f), look) == box);
    CHECK(Interaction::RaysCast() == before + 2); // another eye, another ray
    CHECK(AmmoBox::Pick(w, glm::vec3(0.0f, 0.001f, 0.0f), look) == box);
    CHECK(Interaction::RaysCast() == before + 2);

    // A wall between the eye and the far things: the near door is still reached, what is behind the wall is not.
    const entt::entity wall = w.CreateEmptyEntity(glm::vec3(0.0f, 0.0f, -0.6f), glm::vec3(0.0f), glm::vec3(1.0f), "Wall");
    ColliderComponent col;
    col.Kind = ColliderComponent::Shape::Box;
    col.HalfExtents = glm::vec3(2.0f, 2.0f, 0.02f);
    w.Registry.emplace<ColliderComponent>(wall, col);
    w.SyncActiveInHierarchy();
    w.RebuildWorldTransformCache();
    PhysicsWorld::Destroy();
    PhysicsWorld::Create(w);
    Interaction::Invalidate(w);
    CHECK(Openable::Pick(w, eye, look) == door);
    CHECK(LightSwitch::Pick(w, eye, look) == entt::null);
    CHECK(AmmoBox::Pick(w, eye, look) == entt::null);
    CHECK(WeaponPickup::Pick(w, eye, look) == entt::null);
    // Interact on the near door: its Pick is the frame's (no second ray), and it opens.
    const unsigned long long rays = Interaction::RaysCast();
    Openable::Update(w, eye, look, true, 0.0f);
    CHECK(Interaction::RaysCast() == rays && w.Registry.get<OpenableComponent>(door).Target == 1.0f);
    PhysicsWorld::Destroy();
}

// One-time setup is raised by what is added, not found by looking every frame.
void SetupWatchRaisesOnAdd() {
    using Watch = SetupWatch<struct TestSetupTag, OpenableComponent>;
    World w;
    Watch& watch = Watch::Of(w.Registry);
    CHECK(watch.Pending); // a new registry has things to look at
    watch.Pending = false;
    (void)w.CreateEmptyEntity(glm::vec3(0.0f), glm::vec3(0.0f), glm::vec3(1.0f), "Other"); // a name and a transform: nothing watched
    CHECK(!watch.Pending); // not a watched component
    const entt::entity e = w.CreateEmptyEntity(glm::vec3(0.0f), glm::vec3(0.0f), glm::vec3(1.0f), "Door");
    w.Registry.emplace<OpenableComponent>(e);
    CHECK(watch.Pending); // added
    watch.Pending = false;
    w.Registry.patch<OpenableComponent>(e, [](OpenableComponent& o) { o.Started = false; });
    CHECK(watch.Pending); // changed through the registry
    watch.Pending = false;
    w.Registry.emplace<InactiveTag>(e);
    CHECK(!watch.Pending); // going inactive needs no setup ...
    w.Registry.remove<InactiveTag>(e);
    CHECK(watch.Pending);  // ... coming back does
    CHECK(&Watch::Of(w.Registry) == &watch);
}

// Play-start setup (Openable's Start) runs for what is added, once, and not by looking every frame.
void OpenableStartsWhatIsAdded() {
    const auto model = InteractTestModel();
    if (!model) return;
    World w;
    const entt::entity a = w.CreateModelEntity(model, glm::vec3(0.0f, 0.0f, -2.0f), glm::vec3(0.0f), glm::vec3(1.0f), "A");
    w.Registry.emplace<OpenableComponent>(a);
    w.RebuildWorldTransformCache();
    const glm::vec3 eye(0.0f), look(0.0f, 0.0f, -1.0f);
    CHECK(!w.Registry.get<OpenableComponent>(a).Started);
    Openable::Update(w, eye, look, false, 0.016f);
    CHECK(w.Registry.get<OpenableComponent>(a).Started);
    // Added later (a prefab spawned in Play): started on the next Update.
    const entt::entity b = w.CreateModelEntity(model, glm::vec3(1.0f, 0.0f, -2.0f), glm::vec3(0.0f), glm::vec3(1.0f), "B");
    w.Registry.emplace<OpenableComponent>(b);
    w.RebuildWorldTransformCache();
    Openable::Update(w, eye, look, false, 0.016f);
    CHECK(w.Registry.get<OpenableComponent>(b).Started);
    // Inactive when added, active later: started when it comes back.
    const entt::entity c = w.CreateModelEntity(model, glm::vec3(2.0f, 0.0f, -2.0f), glm::vec3(0.0f), glm::vec3(1.0f), "C");
    w.Registry.emplace<OpenableComponent>(c);
    w.Registry.emplace<DeactivatedTag>(c);
    w.SyncActiveInHierarchy();
    w.RebuildWorldTransformCache();
    Openable::Update(w, eye, look, false, 0.016f);
    CHECK(!w.Registry.get<OpenableComponent>(c).Started);
    w.Registry.remove<DeactivatedTag>(c);
    w.SyncActiveInHierarchy();
    Openable::Update(w, eye, look, false, 0.016f);
    CHECK(w.Registry.get<OpenableComponent>(c).Started);
}

} // namespace

void RegisterAmmoBoxTests(UnitTestSupport::TestList& tests) {
    tests.push_back({"AmmoBox: the scene block loads and saves", AmmoBoxSceneBlock});
    tests.push_back({"AmmoBox: Interact opens the Volkov box (its Open clip), then takes it", AmmoBoxModelOpens});
    tests.push_back({"AmmoBox: a Weapon Pickup loads and saves, is picked under the crosshair and taken", WeaponPickupPickAndTake});
    tests.push_back({"AmmoBox: the game's shut boxes are a carton's triangles and one Interact takes them", AmmoBoxShutIsTakenAtOnce});
    tests.push_back({"AmmoBox: a box fills the guns of its caliber only", AmmoBoxFillsItsCaliber});
    tests.push_back({"Interact: the reach test never drops a box the ray would hit", InteractionMayReachIsConservative});
    tests.push_back({"Interact: the four kinds share one wall ray a frame; a wall still blocks what is behind it", InteractionCastsOneRay});
    tests.push_back({"Interact: one-time setup is raised by what is added (SetupWatch), not found by polling", SetupWatchRaisesOnAdd});
    tests.push_back({"Interact: openables start when added, or when their entity comes back from inactive", OpenableStartsWhatIsAdded});
}
