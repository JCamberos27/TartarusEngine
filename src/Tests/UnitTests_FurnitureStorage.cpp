#include "UnitTestSupport.h"
#include "../Game/FurnitureStorage.h"
#include "../Game/World.h"
#include "../Game/Components.h"
#include "../Game/SceneSerializer.h"
#include "AssetLibrary.h"
#include <json.hpp>
#include <string>

namespace {

// The authored contents string parses into stacks: counts, a bare id counting 1, repeats adding up, and the
// malformed stacks (no id, a count that isn't a number, a count under 1) dropped.
void FurnitureStorageParse() {
    const auto items = FurnitureStorage::ParseContents("bandage=2; medkit=1");
    CHECK(items.size() == 2 && items[0].Item == "bandage" && items[0].Count == 2 && items[1].Item == "medkit" &&
          items[1].Count == 1);
    CHECK(FurnitureStorage::TotalCount(items) == 3);

    const auto mixed = FurnitureStorage::ParseContents(" key ; bandage ; bandage=2 ; =4 ; x=abc ; y=0 ; ; ");
    CHECK(mixed.size() == 2 && mixed[0].Item == "key" && mixed[0].Count == 1 && mixed[1].Item == "bandage" &&
          mixed[1].Count == 3);
    CHECK(FurnitureStorage::Describe(mixed) == "key x1, bandage x3");
    CHECK(FurnitureStorage::ParseContents("").empty() && FurnitureStorage::Describe({}) == "empty");
}

// The scene's Storage Container block loads and saves.
void FurnitureStorageSceneBlock() {
    using Json = nlohmann::json;
    World world;
    AssetLibrary assets;
    const Json box = {{"id", 0},
                      {"name", "Drawer"},
                      {"Storage Container",
                       {{"Contents", "bandage=2; medkit=1"}, {"Capacity", 6}, {"Take Sound", "assets/Audio/take.wav"}}}};
    CHECK(SceneSerializer::LoadFromString(world, assets, Json{{"formatVersion", 4}, {"empties", Json::array({box})}}.dump()));
    auto v = world.Registry.view<StorageContainerComponent>();
    CHECK(v.size() == 1);
    if (v.size() == 1) {
        const auto& c = v.get<StorageContainerComponent>(v.front());
        CHECK(c.Contents == "bandage=2; medkit=1" && c.Capacity == 6 && c.TakeSound == "assets/Audio/take.wav");
    }
    const std::string saved = SceneSerializer::SaveToString(world);
    CHECK(saved.find("\"Storage Container\"") != std::string::npos);
}

// Takes move one item at a time (the first stack first) from a container to the player; puts move them back
// until the container's Capacity says full.
void FurnitureStorageTransfers() {
    World w;
    const entt::entity pc = w.CreateEmptyEntity(glm::vec3(0.0f), glm::vec3(0.0f), glm::vec3(1.0f), "Controller");
    w.Registry.emplace<FirstPersonControllerComponent>(pc);
    const entt::entity drawer = w.CreateEmptyEntity(glm::vec3(0.0f, 0.0f, -1.0f), glm::vec3(0.0f), glm::vec3(1.0f), "Drawer");
    auto& c = w.Registry.emplace<StorageContainerComponent>(drawer);
    c.Contents = "bandage=2; medkit=1";
    c.Capacity = 3;

    std::string item;
    CHECK(FurnitureStorage::TakeOne(w, drawer, &item) && item == "bandage");
    CHECK(FurnitureStorage::ContentsText(w, drawer) == "bandage x1, medkit x1");
    CHECK(FurnitureStorage::CarryingText(w) == "bandage x1");
    CHECK(FurnitureStorage::TakeOne(w, drawer, &item) && item == "bandage");
    CHECK(FurnitureStorage::TakeOne(w, drawer, &item) && item == "medkit");
    CHECK(FurnitureStorage::ContentsText(w, drawer) == "empty");
    CHECK(!FurnitureStorage::TakeOne(w, drawer)); // nothing left to take
    CHECK(FurnitureStorage::CarryingText(w) == "bandage x2, medkit x1");

    // A one-item box: the first put fills it, the second is refused and the player keeps the item.
    const entt::entity tin = w.CreateEmptyEntity(glm::vec3(1.0f, 0.0f, -1.0f), glm::vec3(0.0f), glm::vec3(1.0f), "Tin");
    w.Registry.emplace<StorageContainerComponent>(tin).Capacity = 1;
    CHECK(FurnitureStorage::PutOne(w, tin, &item) && item == "bandage");
    CHECK(FurnitureStorage::ContentsText(w, tin) == "bandage x1");
    CHECK(!FurnitureStorage::PutOne(w, tin));
    CHECK(FurnitureStorage::CarryingText(w) == "bandage x1, medkit x1");

    CHECK(FurnitureStorage::PutOne(w, drawer, &item) && item == "bandage");
    CHECK(FurnitureStorage::ContentsText(w, drawer) == "bandage x1");
    CHECK(FurnitureStorage::CarryingText(w) == "medkit x1");
}

// With no First Person Controller in the scene there is nobody to carry anything: transfers refuse.
void FurnitureStorageNoController() {
    World w;
    const entt::entity drawer = w.CreateEmptyEntity(glm::vec3(0.0f), glm::vec3(0.0f), glm::vec3(1.0f), "Drawer");
    w.Registry.emplace<StorageContainerComponent>(drawer).Contents = "bandage=1";
    CHECK(!FurnitureStorage::TakeOne(w, drawer));
    CHECK(!FurnitureStorage::PutOne(w, drawer));
    CHECK(FurnitureStorage::ContentsText(w, drawer) == "bandage x1"); // untouched
    CHECK(FurnitureStorage::CarryingText(w) == "empty");
}

} // namespace

void RegisterFurnitureStorageTests(UnitTestSupport::TestList& tests) {
    tests.push_back({"FurnitureStorage: the contents string parses into stacks", FurnitureStorageParse});
    tests.push_back({"FurnitureStorage: scene block loads and saves", FurnitureStorageSceneBlock});
    tests.push_back({"FurnitureStorage: takes and puts move one item, Capacity stops a put", FurnitureStorageTransfers});
    tests.push_back({"FurnitureStorage: no controller, no transfers", FurnitureStorageNoController});
}
