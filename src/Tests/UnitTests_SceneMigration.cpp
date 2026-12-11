// Versioned scene and prefab files (Game/SceneMigration.h): a version-0 file upgrades, a newer one is refused, and every
// scene and prefab in the repository goes through the migrator and round-trips.
#include "UnitTestSupport.h"
#include "../Game/SceneMigration.h"
#include "../Game/SceneSerializer.h"
#include "../Core/Paths.h"
#include "../Core/AtomicFile.h"
#include "RotationMath.h"
#include "World.h"
#include "AssetLibrary.h"
#include <filesystem>
#include <fstream>
#include <json.hpp>
#include <set>

namespace {

using Json = nlohmann::json;
namespace fs = std::filesystem;
using namespace UnitTestSupport;

// A file as it was written before the version key existed and before rotations were quaternions.
Json VersionZeroScene() {
    Json empty = {{"id", 0}, {"parentId", -1}, {"name", "Old"}, {"position", {1, 2, 3}},
                  {"rotation", {25, 40, -60}}, {"scale", {1, 1, 1}}};
    Json box = {{"name", "OldBox"}, {"center", {4, 5, 6}}, {"size", {2, 2, 2}}, {"rotation", {0, 90, 0}}};
    Json stub = {{"source", "x.prefab"}, {"position", {0, 0, 0}}, {"rotation", {0, 30, 0}}, {"scale", {1, 1, 1}},
                 {"overrides", Json::array({{{"e", 0}, {"c", "Transform"}, {"f", "rotation"}, {"v", {10, 20, 30}}},
                                            {{"e", 0}, {"c", "Transform"}, {"f", "position"}, {"v", {1, 1, 1}}}})}};
    return Json{{"empties", Json::array({empty})}, {"boxes", Json::array({box})}, {"prefabInstances", Json::array({stub})}};
}

bool SameQuat(const Json& j, const glm::quat& q) {
    return j.is_array() && j.size() == 4 && SameRotation(glm::quat(j[3].get<float>(), j[0].get<float>(), j[1].get<float>(), j[2].get<float>()), q);
}

void MigrateVersionZero() {
    Json doc = VersionZeroScene();
    CHECK(SceneMigration::VersionOf(doc) == 0);
    std::vector<std::string> log;
    CHECK(SceneMigration::Migrate(doc, &log) == SceneMigration::Result::Upgraded);
    CHECK(log.size() == (size_t)SceneMigration::kCurrentVersion); // one line per step
    CHECK(SceneMigration::VersionOf(doc) == SceneMigration::kCurrentVersion);

    const Json& e = doc["empties"][0];
    CHECK(SameQuat(e["rotation"], QuaternionFromEulerYXZ(glm::vec3(25, 40, -60))));
    const Json& b = doc["boxes"][0];
    CHECK(!b.contains("center") && !b.contains("size") && b["position"] == Json::array({4, 5, 6}) && b["scale"] == Json::array({2, 2, 2}));
    CHECK(SameQuat(b["rotation"], QuaternionFromEulerYXZ(glm::vec3(0, 90, 0))));
    const Json& s = doc["prefabInstances"][0];
    CHECK(SameQuat(s["rotation"], QuaternionFromEulerYXZ(glm::vec3(0, 30, 0))));
    CHECK(SameQuat(s["overrides"][0]["v"], QuaternionFromEulerYXZ(glm::vec3(10, 20, 30))));
    CHECK(s["overrides"][1]["v"] == Json::array({1, 1, 1})); // a position override is not a rotation

    // A second run does nothing.
    const Json once = doc;
    CHECK(SceneMigration::Migrate(doc) == SceneMigration::Result::Current);
    CHECK(doc == once);

    // Every older version reaches the same current shape, and a malformed field is left for the loader to report.
    Json v3 = VersionZeroScene();
    v3["formatVersion"] = 3;
    v3["boxes"][0] = {{"name", "x"}, {"position", {0, 0, 0}}, {"rotation", "sideways"}};
    CHECK(SceneMigration::Migrate(v3) == SceneMigration::Result::Upgraded);
    CHECK(v3["boxes"][0]["rotation"] == "sideways");
    CHECK(SameQuat(v3["empties"][0]["rotation"], QuaternionFromEulerYXZ(glm::vec3(25, 40, -60))));
}

void LoadVersionZero() {
    EnsureEngineComponents();
    Json doc = VersionZeroScene();
    doc.erase("boxes");           // boxes and prefab stubs need models; the empty carries the rotation
    doc.erase("prefabInstances");
    World world;
    AssetLibrary assets;
    CHECK(SceneSerializer::LoadFromString(world, assets, doc.dump()));
    const auto view = world.Registry.view<TransformComponent>();
    CHECK(view.size() == 1);
    if (!view.empty())
        CHECK(SameRotation(world.Registry.get<TransformComponent>(*view.begin()).Rotation, QuaternionFromEulerYXZ(glm::vec3(25, 40, -60))));
    const Json saved = Json::parse(SceneSerializer::SaveToString(world));
    CHECK(saved.value("formatVersion", 0) == SceneMigration::kCurrentVersion);
    CHECK(SceneSerializer::TakeLoadWarning().empty());
}

void RefuseFutureVersion() {
    EnsureEngineComponents();
    const int newer = SceneMigration::kCurrentVersion + 1;
    const Json future = {{"formatVersion", newer},
                         {"empties", Json::array({{{"id", 0}, {"name", "FromTheFuture"}, {"position", {0, 0, 0}}}})}};
    Json copy = future;
    CHECK(SceneMigration::Migrate(copy) == SceneMigration::Result::TooNew);
    CHECK(copy == future); // untouched
    CHECK(!SceneMigration::PrepareForRead(copy, "test"));
    CHECK(!SceneSerializer::TakeLoadWarning().empty());

    // A scene string, a fragment paste, a scene file and a prefab file are all refused, and a load leaves the world alone.
    World world;
    AssetLibrary assets;
    CHECK(SceneSerializer::LoadFromString(world, assets, R"({"formatVersion":4,"empties":[{"id":0,"name":"Keep"}]})"));
    CHECK(!SceneSerializer::LoadFromString(world, assets, future.dump()));
    CHECK(world.Registry.view<NameComponent>().size() == 1);
    CHECK(!SceneSerializer::TakeLoadWarning().empty());
    std::vector<entt::entity> created;
    CHECK(!SceneSerializer::AppendEntitiesFromString(world, assets, future.dump(), created));
    CHECK(created.empty());

    const fs::path file = TempDir() / TempName("future-scene", ".json");
    CHECK(AtomicFile::WriteBytes(file, future.dump(2), false));
    CHECK(!SceneSerializer::Load(world, assets, file.string(), /*persistMigration=*/true));
    CHECK(Json::parse(ReadAll(file)) == future); // not rewritten
    CHECK(!SceneSerializer::TakeLoadWarning().empty());
    const fs::path prefab = TempDir() / TempName("future", ".prefab");
    CHECK(AtomicFile::WriteBytes(prefab, future.dump(2), false));
    CHECK(SceneSerializer::InstantiatePrefab(world, assets, prefab.string()) == entt::null);
    CHECK(world.Registry.view<NameComponent>().size() == 1);
    std::error_code ec;
    fs::remove(file, ec);
    fs::remove(prefab, ec);
    SceneSerializer::TakeLoadWarning();
}

// The project-wide upgrade: old scenes and prefabs are rewritten in the current version, current and newer ones are
// not, a dry run writes nothing.
void UpgradeProjectFolder() {
    const fs::path root = TempDir() / TempName("upgrade-project");
    std::error_code ec;
    fs::create_directories(root / "Scenes", ec);
    fs::create_directories(root / "assets" / "P", ec);
    fs::create_directories(root / "Library", ec);
    const Json old = VersionZeroScene();
    Json current = {{"formatVersion", SceneMigration::kCurrentVersion}, {"empties", Json::array()}};
    Json future = {{"formatVersion", SceneMigration::kCurrentVersion + 1}};
    auto put = [&](const fs::path& p, const Json& j) { CHECK(AtomicFile::WriteBytes(p, j.dump(2), false)); };
    put(root / "Scenes" / "Old.json", old);
    put(root / "Scenes" / "Current.json", current);
    put(root / "Scenes" / "Old.recovery.json", old);       // an editor safety copy: not a scene to upgrade
    put(root / "assets" / "P" / "Old.prefab", old);
    put(root / "assets" / "P" / "Future.prefab", future);
    put(root / "assets" / "other.json", old);              // some other JSON: not a scene
    put(root / "Library" / "Cached.prefab", old);          // the cache folder is skipped
    CHECK(AtomicFile::WriteBytes(root / "Scenes" / "Broken.json", std::string("{nope"), false));

    SceneMigration::UpgradeReport dry = SceneMigration::UpgradeProject(root.string(), /*dryRun=*/true);
    CHECK(dry.Scanned == 5 && dry.Upgraded == 2 && dry.AlreadyCurrent == 1 && dry.TooNew == 1 && dry.Failed == 1);
    CHECK(Json::parse(ReadAll(root / "Scenes" / "Old.json")) == old);

    const SceneMigration::UpgradeReport r = SceneMigration::UpgradeProject(root.string());
    CHECK(r.Scanned == 5 && r.Upgraded == 2 && r.AlreadyCurrent == 1 && r.TooNew == 1 && r.Failed == 1);
    for (const fs::path& p : {root / "Scenes" / "Old.json", root / "assets" / "P" / "Old.prefab"}) {
        const Json j = Json::parse(ReadAll(p));
        CHECK(SceneMigration::VersionOf(j) == SceneMigration::kCurrentVersion);
        CHECK(SameQuat(j["empties"][0]["rotation"], QuaternionFromEulerYXZ(glm::vec3(25, 40, -60))));
    }
    CHECK(Json::parse(ReadAll(root / "Scenes" / "Current.json")) == current);
    CHECK(Json::parse(ReadAll(root / "assets" / "P" / "Future.prefab")) == future);
    CHECK(Json::parse(ReadAll(root / "Scenes" / "Old.recovery.json")) == old);
    CHECK(Json::parse(ReadAll(root / "assets" / "other.json")) == old);
    CHECK(Json::parse(ReadAll(root / "Library" / "Cached.prefab")) == old);
    // A second pass finds nothing to do.
    CHECK(SceneMigration::UpgradeProject(root.string()).Upgraded == 0);
    fs::remove_all(root, ec);
}

// The repository's own files: tests/smoke-scenes and the project's Scenes folder and prefabs. JSON level for all of
// them (migrated to the current version, a second migration changes nothing, text round-trips); a World round trip
// (load, save, load, save: the same entities and components) for those that load without a model or a GL context.
void EveryRepositoryFileMigratesAndRoundTrips() {
    EnsureEngineComponents();
    const fs::path project = fs::u8path(ProjectPaths::Root());
    const fs::path tests = project.parent_path() / "tests" / "smoke-scenes";
    std::vector<fs::path> files;
    std::error_code ec;
    for (const fs::path& dir : {project / "Scenes", project / "scenes", tests}) {
        if (!fs::is_directory(dir, ec)) continue;
        for (const auto& e : fs::directory_iterator(dir, ec)) {
            const std::string name = e.path().filename().string();
            if (e.path().extension() == ".json" && name.find(".recovery.") == std::string::npos && name.find(".backup.") == std::string::npos)
                files.push_back(e.path());
        }
    }
    const size_t sceneCount = files.size();
    if (fs::is_directory(project, ec))
        for (fs::recursive_directory_iterator it(project, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec))
            if (it->is_regular_file(ec) && it->path().extension() == ".prefab") files.push_back(it->path());
    if (sceneCount == 0) { Skip("no scenes found next to the project folder"); return; }

    int migrated = 0, fullRoundTrips = 0;
    for (const fs::path& file : files) {
        std::ifstream in(file, std::ios::binary);
        Json doc = Json::parse(in, nullptr, /*allow_exceptions=*/false);
        if (!doc.is_object()) { CHECK(false); std::cout << "  not a scene object: " << file.string() << "\n"; continue; }
        const int from = SceneMigration::VersionOf(doc);
        const Json before = doc;
        CHECK(SceneMigration::Migrate(doc) == (from == SceneMigration::kCurrentVersion ? SceneMigration::Result::Current : SceneMigration::Result::Upgraded));
        if (from != SceneMigration::kCurrentVersion) ++migrated;
        else CHECK(doc == before); // a current file is not touched
        CHECK(SceneMigration::VersionOf(doc) == SceneMigration::kCurrentVersion);
        const Json once = doc;
        CHECK(SceneMigration::Migrate(doc) == SceneMigration::Result::Current && doc == once);
        if (fs::file_size(file, ec) < (1u << 20)) CHECK(Json::parse(doc.dump(2)) == doc); // (the 30 MB Forest is not dumped twice)

        // Whole-World round trip when nothing in the file needs a model (those need the importer and a GL context).
        auto nonEmpty = [&](const char* key) { auto it = doc.find(key); return it != doc.end() && it->is_array() && !it->empty(); };
        if (nonEmpty("models") || nonEmpty("boxes") || nonEmpty("prefabInstances") || nonEmpty("terrains")) continue;
        World a;
        AssetLibrary assetsA;
        CHECK(SceneSerializer::LoadFromString(a, assetsA, doc.dump()));
        const std::string s1 = SceneSerializer::SaveToString(a);
        World b;
        AssetLibrary assetsB;
        CHECK(SceneSerializer::LoadFromString(b, assetsB, s1));
        CHECK(SceneSerializer::SaveToString(b) == s1);
        const Json saved = Json::parse(s1);
        for (const char* kind : {"boxes", "empties"}) {
            const size_t want = nonEmpty(kind) ? doc[kind].size() : 0;
            CHECK((saved.contains(kind) ? saved[kind].size() : 0) == want);
        }
        ++fullRoundTrips;
    }
    std::cout << "  [migration] " << files.size() << " files (" << sceneCount << " scenes), " << migrated
              << " upgraded in memory, " << fullRoundTrips << " also round-tripped through a World\n";
}

} // namespace

void RegisterSceneMigrationTests(UnitTestSupport::TestList& tests) {
    tests.push_back({"SceneMigration: a version-0 file upgrades step by step, once", MigrateVersionZero});
    tests.push_back({"SceneMigration: a version-0 scene loads with its rotations converted", LoadVersionZero});
    tests.push_back({"SceneMigration: a file newer than the build is refused, not loaded", RefuseFutureVersion});
    tests.push_back({"SceneMigration: the project upgrade re-saves old scenes and prefabs only", UpgradeProjectFolder});
    tests.push_back({"SceneMigration: every scene and prefab in the repository migrates and round-trips", EveryRepositoryFileMigratesAndRoundTrips});
}
