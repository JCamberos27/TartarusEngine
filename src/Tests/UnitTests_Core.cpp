// Core, physics and player-config unit tests (moved from UnitTests.cpp): input map, atomic files, UTF-8, log stack traces, frame pacing, player.json, physic materials, the PhysX world sync.
// Pure C++ like the rest of --unit-tests (no window, GL or audio device).
#include "Jobs.h"
#include "SystemScheduler.h"
#include <thread>
#include <utility>
#include <stdexcept>
#include <future>
#include "TimeService.h"
#include "FramePacing.h"
#include "UnitTestSupport.h"

#include <set>
#include <map>
#include "Log.h" // #178 stack traces
#include "FrameLoads.h"
#include "Tests/PerfG0.h"
#include "InputMap.h"
#include "StringId.h"
#include "AssetDatabase.h"
#include "AssetGuid.h"
#include "Components.h"
#include "AtomicFile.h"
#include "Utf8.h"
#include "Camera.h"
#include "PhysicsWorld.h"  // #201 - the physics sync regression test
#include "PhysicsTypes.h"  // QueryFilter / RaycastHit
#include <cmath>   // #202 isfinite
#include <limits>
#include "ComponentReflection.h"
#include "ComponentRegistry.h"
#include "AssetLibrary.h" // #178 preset apply
#include "MaterialAsset.h"
#include "PhysicMaterialAsset.h"
#include "ProjectSettings.h"
#include "Player.h"
#include "Tonemapper.h"
#include "Core/Paths.h"
#include "ProjectWatcher.h"
#include "TextureCache.h"
#include "Model.h"       // texture-path resolver
#include "AssetImport.h" // folder import
#include "ImportQueueManager.h"
#include "SceneSerializer.h" // #121
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h> // GetModuleFileNameW: --unit-tests runs before EnginePaths::Init
#undef near            // windows.h #defines these two, and the tests use them as variable names
#undef far
#include "UndoDeltaChain.h"
#include "World.h"
#include "ImpostorLibrary.h"
#include "RotationMath.h"
#include "SkyAtmosphere.h"
#include "SkySettings.h"
#include "TimeOfDay.h"

#include <glm/gtc/matrix_transform.hpp>

#include <json.hpp>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include "Texture.h"
#include "PngWrite.h" // async decode test fixture
#include "Profiler.h"
#include "Tests/PerfBench.h"
#include <set>
#include <string>
#include <thread>
#include <atomic>
#include <vector>

using json = nlohmann::json;

// Moved from UnitTests.cpp (pure move).
namespace {
using UnitTestSupport::TempDir;
using UnitTestSupport::ReadAll;

// #145 - Input Manager actions: keys give full tilt, Alt keys count like primaries, and the JSON
// round trip keeps bindings while dropping malformed entries.
void TestInputMap() {
    InputMap::Action a;
    a.Name = "Vertical";
    a.Positive = 87; a.Negative = 83; a.AltPositive = 265;
    std::set<int> down;
    InputMap::Source src{[&](int code) { return down.count(code) > 0; }};
    CHECK(InputMap::Evaluate(a, src) == 0.0f);
    down = {87};
    CHECK(InputMap::Evaluate(a, src) == 1.0f && InputMap::EvaluateButton(a, src));
    down = {83};
    CHECK(InputMap::Evaluate(a, src) == -1.0f && !InputMap::EvaluateButton(a, src));
    down = {87, 83};
    CHECK(InputMap::Evaluate(a, src) == 0.0f);
    down = {265};
    CHECK(InputMap::Evaluate(a, src) == 1.0f);

    nlohmann::json j = InputMap::ToJson({a});
    j.push_back({{"name", 5}});                        // wrong type: dropped
    j.push_back({{"name", "Bad"}, {"positive", "x"}}); // wrong-typed binding: kept, unbound
    const auto back = InputMap::FromJson(j);
    CHECK(back.size() == 2);
    if (back.size() == 2) {
        CHECK(back[0].Name == "Vertical" && back[0].Positive == 87 && back[0].Negative == 83 &&
              back[0].AltPositive == 265);
        CHECK(back[1].Name == "Bad" && back[1].Positive == InputMap::kNone);
    }
    CHECK(InputMap::FromJson(nlohmann::json::object()).empty());
    CHECK(InputMap::BindingName(InputMap::kMouseBase + 1) == "Mouse 1" && InputMap::BindingName(87) == "W");

    // A saved action list must not be able to LOSE a default. project/settings.json only holds
    // the actions that existed when it was written, and an unknown name merely warns once - so a
    // default added since then would read as "the key does nothing". That is how the EmptyReload
    // debug binding shipped dead: Defaults() had it, the saved list did not.
    {
        nlohmann::json savedJson = nlohmann::json::array();
        savedJson.push_back({{"name", "Interact"}, {"positive", 71}}); // a deliberate rebind (default is 69, E)
        auto saved = InputMap::FromJson(savedJson);
        InputMap::MergeDefaults(saved);

        auto count = [&saved](const char* n) {
            int c = 0;
            for (const InputMap::Action& s : saved)
                if (s.Name == n) ++c;
            return c;
        };
        CHECK(saved.size() == InputMap::Defaults().size()); // each default present exactly once
        CHECK(count("Interact") == 1);
        CHECK(saved[0].Positive == 71);      // the file's own binding survives the merge
        CHECK(count("Flashlight") == 1); // the default the file predates comes back
        // Inspect is on I (it was T): the project's file has no entry for it, so the default is what plays.
        for (const InputMap::Action& s : saved)
            if (s.Name == "Inspect") CHECK(s.Positive == 73); // GLFW_KEY_I
    }

    // Disabled (no game input): everything reads zero, including unknown names (no crash).
    InputMap::SetEnabled(false);
    CHECK(InputMap::GetAxis("Horizontal") == 0.0f && !InputMap::GetButton("Jump"));
}

// #170 - a Physic Material asset round-trips through its file and overrides the collider's own
// surface values; a missing file leaves them alone.
void TestPhysicMaterial() {
    const std::string path = (TempDir() / "tartarus_ut.physicmaterial").string();
    PhysicMaterialAsset m;
    m.DynamicFriction = 0.05f; m.StaticFriction = 0.1f; m.Bounciness = 0.9f; m.FrictionCombine = 1; m.BounceCombine = 3;
    CHECK(m.SaveFile(path));
    PhysicMaterialAsset back;
    CHECK(PhysicMaterialAsset::LoadFile(path, back));
    CHECK(back.DynamicFriction == 0.05f && back.StaticFriction == 0.1f && back.Bounciness == 0.9f &&
          back.FrictionCombine == 1 && back.BounceCombine == 3);
    ColliderComponent c;
    c.Material = path;
    const ColliderComponent r = ResolvePhysicMaterial(c);
    CHECK(r.Friction == 0.05f && r.Bounciness == 0.9f && r.BounceCombine == 3);
    { std::ofstream(path) << R"({"dynamicFriction": "x", "bounciness": 7, "frictionCombine": 9})"; }
    CHECK(PhysicMaterialAsset::LoadFile(path, back));
    CHECK(back.DynamicFriction == 0.6f && back.Bounciness == 1.0f && back.FrictionCombine == 0);
    std::filesystem::remove(path);
    c.Material = path;
    CHECK(ResolvePhysicMaterial(c).Friction == c.Friction);
    CHECK(!PhysicMaterialAsset::LoadFile(path, back));
}

// --- #178: Warning/Error log entries carry a resolvable call stack -------------------------
void TestLogStackTrace() {
    Log::Clear();
    Log::Info("stack-test info");
    Log::Warn("stack-test warn");
    Log::Error("stack-test error");

    const std::vector<LogEntry>& entries = Log::Entries();
    const LogEntry* info = nullptr; const LogEntry* warn = nullptr; const LogEntry* err = nullptr;
    for (const LogEntry& e : entries) {
        if (e.Message == "stack-test info")  info = &e;
        if (e.Message == "stack-test warn")  warn = &e;
        if (e.Message == "stack-test error") err = &e;
    }
    CHECK(info && warn && err);
    if (!info || !warn || !err) return;

    // Info is deliberately not instrumented; Warning and Error are.
    CHECK(info->Stack.empty());
    CHECK(!warn->Stack.empty());
    CHECK(!err->Stack.empty());

    // Asserted in BOTH configurations now that Release ships a PDB. That is the point of this
    // change: before it, resolution returned nothing in Release and the Console stack traces did
    // nothing in the build the desktop shortcut actually runs. These assertions are what fails if
    // the Release debug-info setting is ever dropped again - a silent "" would otherwise look
    // exactly like a pass.
    const std::string text = Log::ResolveStack(err->Stack);
    CHECK(!text.empty());
    CHECK(text.find("TestLogStackTrace") != std::string::npos); // the function that logged
    // Nearest frame first, and Log own frames are filtered by source file, so neither the
    // machinery nor its file may appear.
    CHECK(text.find("Log.cpp") == std::string::npos);
    CHECK(text.find("Log::Error") == std::string::npos);

    CHECK(Log::ResolveStack({}).empty());
    Log::Clear();
}

void TestFramePacing() {
    const double p = 1.0 / 60.0;
    // Jittered CPU-side frame times around one refresh come out as whole refreshes.
    double unpaced = 0.0, worst = 0.0, total = 0.0, measuredTotal = 0.0;
    const double jitter[] = {0.011, 0.022, 0.0167, 0.014, 0.0194, 0.0155, 0.0179, 0.0167};
    for (int i = 0; i < 800; ++i) {
        const double m = jitter[i % 8] + (i % 8 == 7 ? 8 * p - 0.1336 : 0.0); // the eight sum to eight refreshes
        const double d = Time::PaceDelta(m, p, unpaced);
        if (i > 20) worst = std::max(worst, std::abs(d - p));
        total += d;
        measuredTotal += m;
    }
    CHECK(worst < 0.0005);                               // within half a millisecond of a refresh
    CHECK(std::abs(total - measuredTotal) < p);          // the game clock keeps up with the real one
    // A dropped frame is two refreshes.
    unpaced = 0.0;
    CHECK(std::abs(Time::PaceDelta(2.0 * p + 0.003, p, unpaced) - 2.0 * p) < 0.0005);
    // A refresh rate that is off (59.94 Hz read as 60): no drift.
    unpaced = 0.0, total = 0.0;
    for (int i = 0; i < 6000; ++i) total += Time::PaceDelta(1.0 / 59.94, p, unpaced);
    CHECK(std::abs(total - 6000.0 / 59.94) < 2.0 * p);
    // A stall far off the refresh: handed out as measured, nothing left over.
    unpaced = 0.0;
    const double stall = Time::PaceDelta(0.0, p, unpaced) + Time::PaceDelta(0.1 + 0.4 * p, p, unpaced);
    CHECK(std::abs(stall + unpaced - (0.1 + 0.4 * p)) < 1e-9);
    // The period the editor and the game step in: only synced to the display, on a shown window, at a sane rate.
    CHECK(std::abs(FramePacing::RefreshPeriod(1, 144, true) - 1.0 / 144.0) < 1e-12);
    CHECK(FramePacing::RefreshPeriod(0, 144, true) == 0.0);  // VSync off
    CHECK(FramePacing::RefreshPeriod(-1, 144, true) == 0.0); // adaptive: late frames tear, so as measured
    CHECK(FramePacing::RefreshPeriod(1, 144, false) == 0.0); // hidden
    CHECK(FramePacing::RefreshPeriod(1, 0, true) == 0.0);    // no reported rate
    // A loading screen's frames don't count toward the game's time: Restart starts the clocks over.
    Time::Restart();
    CHECK(Time::FrameCount() == 0);
    CHECK(Time::DeltaTime() == 0.0f && Time::UnscaledDeltaTime() == 0.0f && Time::RealDeltaTime() == 0.0f);
    CHECK(Time::TimeSinceStartup() == 0.0 && Time::UnscaledTimeSinceStartup() == 0.0);
}

// A hitch past the fixed step's catch-up cap is dropped, not carried: the hitch frame runs the cap's steps and the
// next ordinary frame no extra one.
void TestPhysicsHitchCatchUp() {
    World world;
    PhysicsWorld::Create(world);
    const float fixed = PhysicsWorld::GetDebugStats().FixedStep;
    PhysicsWorld::Step(1.0f, world);
    CHECK(PhysicsWorld::GetDebugStats().Substeps == 4);
    PhysicsWorld::Step(fixed * 0.5f, world);
    CHECK(PhysicsWorld::GetDebugStats().Substeps == 0);
    PhysicsWorld::Step(fixed * 0.6f, world);
    CHECK(PhysicsWorld::GetDebugStats().Substeps == 1);
    PhysicsWorld::Step(fixed * 2.0f, world);
    CHECK(PhysicsWorld::GetDebugStats().Substeps == 2);
    PhysicsWorld::Destroy();
}

// PhysicsWorld::BeginStep / EndStep (Phase 3c) end where Step does: a box dropped onto a floor and shoved, stepped
// with Step in one run and in halves in the other, with a scene query while the last substep simulates and the shove
// given then (which finishes the step first), lands in the same place.
void TestPhysicsStepHalves() {
    auto run = [](bool halves) {
        World world;
        const glm::vec3 zero(0.0f), one(1.0f);
        const entt::entity floorE = world.CreateEmptyEntity(glm::vec3(0.0f, -1.0f, 0.0f), zero, one, "Floor");
        ColliderComponent floor;
        floor.Kind = ColliderComponent::Shape::Box;
        floor.HalfExtents = glm::vec3(10.0f, 0.5f, 10.0f);
        world.Registry.emplace<ColliderComponent>(floorE, floor);
        const entt::entity boxE = world.CreateEmptyEntity(glm::vec3(0.3f, 3.0f, 0.0f), glm::vec3(10.0f, 20.0f, 0.0f), one, "Box");
        ColliderComponent box;
        box.Kind = ColliderComponent::Shape::Box;
        box.HalfExtents = glm::vec3(0.25f);
        world.Registry.emplace<ColliderComponent>(boxE, box);
        world.Registry.emplace<RigidbodyComponent>(boxE);
        world.SyncActiveInHierarchy();
        world.RebuildWorldTransformCache();
        PhysicsWorld::Create(world);
        glm::vec3 at(0.0f);
        if (!PhysicsWorld::IsActive()) return at;
        const float fixed = PhysicsWorld::GetDebugStats().FixedStep;
        int hits = 0;
        for (int frame = 0; frame < 90; ++frame) {
            const float dt = fixed * (frame % 3 == 0 ? 0.4f : 1.3f); // frames of 0, 1 and 2 substeps
            const float down[3] = {0.0f, -1.0f, 0.0f}, from[3] = {0.3f, 5.0f, 0.0f}, j[3] = {1.5f, 0.0f, 0.0f};
            const glm::vec3 p = world.Registry.get<TransformComponent>(boxE).Position;
            const float point[3] = {p.x, p.y + 0.2f, p.z};
            RaycastHit hit;
            if (halves) {
                PhysicsWorld::BeginStep(dt, world);
                hits += PhysicsWorld::Raycast(from, down, 10.0f, hit) && hit.Hit ? 1 : 0; // while it simulates
                if (frame == 50) PhysicsWorld::AddImpulseAtPoint((unsigned)entt::to_integral(boxE), j, point, 0.0f);
                PhysicsWorld::EndStep();
            } else {
                PhysicsWorld::Step(dt, world);
                hits += PhysicsWorld::Raycast(from, down, 10.0f, hit) && hit.Hit ? 1 : 0;
                if (frame == 50) PhysicsWorld::AddImpulseAtPoint((unsigned)entt::to_integral(boxE), j, point, 0.0f);
            }
        }
        CHECK(hits == 90);
        at = world.Registry.get<TransformComponent>(boxE).Position;
        PhysicsWorld::Destroy();
        return at;
    };
    const glm::vec3 whole = run(false), halves = run(true);
    std::printf("[PhysicsStepHalves] Step (%.5f %.5f %.5f), halves (%.5f %.5f %.5f)\n", whole.x, whole.y, whole.z, halves.x,
                halves.y, halves.z);
    CHECK(whole.y < 0.0f && whole.y > -0.6f); // fallen onto the floor
    CHECK(glm::length(whole - halves) < 1e-4f);
}

// Gravity and the layer collision matrix, snapshotted at Create, follow a settings change during Play.
void TestPhysicsApplySettings() {
    ProjectSettings::PhysicsSettings& p = ProjectSettings::MutablePhysics();
    const ProjectSettings::PhysicsSettings saved = p;
    CHECK(!PhysicsWorld::ApplySettings()); // nothing running
    World world;
    PhysicsWorld::Create(world);
    CHECK(PhysicsWorld::IsActive());
    if (PhysicsWorld::IsActive()) {
        CHECK(!PhysicsWorld::ApplySettings()); // same settings as Create: nothing to do
        p.Gravity.y = saved.Gravity.y * 0.5f - 1.0f;
        CHECK(PhysicsWorld::ApplySettings());
        CHECK(!PhysicsWorld::ApplySettings()); // applied once
        p.LayerCollisionMask[3] ^= 1u << 5;
        CHECK(PhysicsWorld::ApplySettings());
        CHECK(!PhysicsWorld::ApplySettings());
        PhysicsWorld::Destroy();
    }
    p = saved;
}

// A Physic Material saved during Play reaches the running colliders that use it, and only those.
void TestPhysicsRefreshPhysicMaterial() {
    const std::string path = (TempDir() / "tartarus_ut_live.physicmaterial").string();
    PhysicMaterialAsset m;
    m.DynamicFriction = 0.2f;
    CHECK(m.SaveFile(path));
    World world;
    const glm::vec3 zero(0.0f), one(1.0f);
    for (int i = 0; i < 3; ++i) {
        const entt::entity e = world.CreateEmptyEntity(glm::vec3(3.0f * i, 0.0f, 0.0f), zero, one, "Slab");
        ColliderComponent col;
        col.Kind = ColliderComponent::Shape::Box;
        if (i < 2) col.Material = path; // two use it, one doesn't
        world.Registry.emplace<ColliderComponent>(e, col);
    }
    world.SyncActiveInHierarchy();
    world.RebuildWorldTransformCache();
    CHECK(PhysicsWorld::RefreshPhysicMaterial(world, path) == 0); // nothing running
    PhysicsWorld::Create(world);
    CHECK(PhysicsWorld::IsActive());
    m.DynamicFriction = 0.9f;
    CHECK(m.SaveFile(path));
    CHECK(PhysicsWorld::RefreshPhysicMaterial(world, path) == 2);
    CHECK(PhysicsWorld::RefreshPhysicMaterial(world, path + ".other") == 0);
    PhysicsWorld::Destroy();
    std::error_code ec;
    std::filesystem::remove(path, ec);
}

void TestPhysicsWorldSync() {
    World world;
    const glm::vec3 zero(0.0f), one(1.0f);
    // A static floor slab under the origin, and a ray straight down onto it.
    const entt::entity floorE = world.CreateEmptyEntity(glm::vec3(0.0f, -1.0f, 0.0f), zero, one, "Floor");
    ColliderComponent col;
    col.Kind = ColliderComponent::Shape::Box;
    col.HalfExtents = glm::vec3(10.0f, 0.5f, 10.0f);
    world.Registry.emplace<ColliderComponent>(floorE, col);
    world.SyncActiveInHierarchy();
    world.RebuildWorldTransformCache();

    PhysicsWorld::Create(world);
    CHECK(PhysicsWorld::IsActive());
    if (!PhysicsWorld::IsActive()) return;

    const float origin[3] = {0.0f, 20.0f, 0.0f}, down[3] = {0.0f, -1.0f, 0.0f};
    QueryFilter all;
    RaycastHit hit;
    auto hitsFloor = [&] {
        return PhysicsWorld::RaycastFiltered(origin, down, 100.0f, all, hit) &&
               hit.Entity == entt::to_integral(floorE);
    };
    auto resync = [&] {
        world.SyncActiveInHierarchy();
        world.RebuildWorldTransformCache();
        PhysicsWorld::Step(0.0f, world); // frozen step: sync only, no simulation
    };

    CHECK(hitsFloor()); // built at Play-enter

    // Deactivated mid-play: the actor must leave the scene, not linger as an invisible blocker.
    world.Registry.emplace_or_replace<DeactivatedTag>(floorE);
    resync();
    CHECK(!hitsFloor());

    // Re-activated: built again.
    world.Registry.remove<DeactivatedTag>(floorE);
    resync();
    CHECK(hitsFloor());

    // An entity that gains a Collider while playing gets an actor: a second slab above the
    // first, which the ray must now stop on instead.
    const entt::entity lidE = world.CreateEmptyEntity(glm::vec3(0.0f, 5.0f, 0.0f), zero, one, "Lid");
    world.Registry.emplace<ColliderComponent>(lidE, col);
    resync();
    CHECK(PhysicsWorld::RaycastFiltered(origin, down, 100.0f, all, hit));
    CHECK(hit.Entity == entt::to_integral(lidE));

    // Destroyed mid-play: its actor goes with it, and the ray falls through to the floor again.
    world.DestroyEntityAndChildren(lidE);
    resync();
    CHECK(hitsFloor());

    // Losing the Collider component alone is enough to drop the actor.
    world.Registry.remove<ColliderComponent>(floorE);
    resync();
    CHECK(!PhysicsWorld::RaycastFiltered(origin, down, 100.0f, all, hit));

    PhysicsWorld::Destroy();
    PhysicsWorld::Shutdown(); // release the session-lifetime core too (#167)
}

// The physics sync is event-driven (Phase 5j): what the registry's signals report is all it looks at. A collider or
// rigidbody that changes is built again; an entity index recycled within a frame doesn't keep its old actor; a kinematic
// body follows its own transform and its parent's (the standalone game's Trust mode, where only logged writes count); a
// registry replaced under the physics world is synced in full.
void TestPhysicsEventSync() {
    World world;
    const glm::vec3 zero(0.0f), one(1.0f);
    ColliderComponent slab;
    slab.Kind = ColliderComponent::Shape::Box;
    slab.HalfExtents = glm::vec3(1.0f, 0.5f, 1.0f);
    const entt::entity first = world.CreateEmptyEntity(glm::vec3(0.0f, 0.0f, 0.0f), zero, one, "Slab");
    world.Registry.emplace<ColliderComponent>(first, slab);
    world.SyncActiveInHierarchy();
    world.RebuildWorldTransformCache();
    PhysicsWorld::Create(world);
    CHECK(PhysicsWorld::IsActive());
    if (!PhysicsWorld::IsActive()) return;
    const float down[3] = {0.0f, -1.0f, 0.0f};
    QueryFilter all;
    RaycastHit hit;
    const auto hitAt = [&](float x, float z) {
        const float from[3] = {x, 10.0f, z};
        return PhysicsWorld::RaycastFiltered(from, down, 50.0f, all, hit) && hit.Hit;
    };
    const auto frozen = [&] { PhysicsWorld::Step(0.0f, world); }; // sync only
    frozen();
    CHECK(hitAt(0.0f, 0.0f) && !hitAt(5.0f, 0.0f));

    // A collider that changes: the actor is built again at the new size.
    world.Registry.patch<ColliderComponent>(first, [](ColliderComponent& c) { c.HalfExtents = glm::vec3(8.0f, 0.5f, 1.0f); });
    frozen();
    CHECK(hitAt(5.0f, 0.0f));

    // A rigidbody that arrives makes the body a kinematic one (the collider's own actor is replaced).
    RigidbodyComponent kin;
    kin.IsKinematic = true;
    world.Registry.emplace<RigidbodyComponent>(first, kin);
    frozen();
    CHECK(PhysicsWorld::GetDebugStats().KinematicBodies == 1 && PhysicsWorld::GetDebugStats().StaticActors == 0);
    CHECK(hitAt(5.0f, 0.0f));
    world.Registry.remove<RigidbodyComponent>(first);
    frozen();
    CHECK(PhysicsWorld::GetDebugStats().KinematicBodies == 0 && PhysicsWorld::GetDebugStats().StaticActors == 1);

    // An entity destroyed and its index taken by a new one in the same frame: the old actor goes, the new one is built.
    world.DestroyEntityAndChildren(first);
    const entt::entity second = world.CreateEmptyEntity(glm::vec3(20.0f, 0.0f, 0.0f), zero, one, "Slab 2");
    world.Registry.emplace<ColliderComponent>(second, slab);
    CHECK(entt::to_entity(second) == entt::to_entity(first)); // (the registry recycles the index)
    frozen();
    CHECK(!hitAt(0.0f, 0.0f) && hitAt(20.0f, 0.0f));
    CHECK(PhysicsWorld::GetDebugStats().StaticActors == 1);

    // A kinematic body follows what the log reports: its own writes, and its parent's.
    const World::TransformWrites mode = World::TransformWriteMode();
    World::SetTransformWriteMode(World::TransformWrites::Trust);
    const entt::entity parent = world.CreateEmptyEntity(glm::vec3(0.0f, 0.0f, 30.0f), zero, one, "Parent");
    const entt::entity child = world.CreateEmptyEntity(glm::vec3(0.0f, 0.0f, 30.0f), zero, one, "Child");
    world.SetParent(child, parent);
    world.Registry.emplace<ColliderComponent>(child, slab);
    world.Registry.emplace<RigidbodyComponent>(child, kin);
    world.SyncActiveInHierarchy();
    world.RebuildWorldTransformCache();
    const float fixed = PhysicsWorld::GetDebugStats().FixedStep;
    PhysicsWorld::Step(fixed, world);
    CHECK(hitAt(0.0f, 30.0f));
    world.SetWorldPose(parent, glm::vec3(0.0f, 0.0f, 40.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f)); // the parent moves, the child's own transform doesn't
    world.RebuildWorldTransformCache();
    PhysicsWorld::Step(fixed, world);
    CHECK(!hitAt(0.0f, 30.0f) && hitAt(0.0f, 40.0f));
    world.SetWorldPose(child, glm::vec3(0.0f, 0.0f, 50.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
    world.RebuildWorldTransformCache();
    PhysicsWorld::Step(fixed, world);
    CHECK(!hitAt(0.0f, 40.0f) && hitAt(0.0f, 50.0f));
    World::SetTransformWriteMode(mode);

    // The registry replaced under a running physics world: the old entities' actors go, the new ones are built.
    world = World();
    const entt::entity fresh = world.CreateEmptyEntity(glm::vec3(60.0f, 0.0f, 0.0f), zero, one, "Fresh");
    world.Registry.emplace<ColliderComponent>(fresh, slab);
    frozen();
    CHECK(!hitAt(20.0f, 0.0f) && !hitAt(0.0f, 50.0f) && hitAt(60.0f, 0.0f));
    CHECK(PhysicsWorld::GetDebugStats().StaticActors == 1 && PhysicsWorld::GetDebugStats().KinematicBodies == 0);

    PhysicsWorld::Destroy();
    PhysicsWorld::Shutdown();
}

// Queued rays (Phase 5k) answer as the same query cast at once would, a pass later, and a ticket from an older pass is lost.
void TestPhysicsQueuedQueries() {
    World world;
    const glm::vec3 zero(0.0f), one(1.0f);
    ColliderComponent slab;
    slab.Kind = ColliderComponent::Shape::Box;
    slab.HalfExtents = glm::vec3(1.0f, 0.5f, 1.0f);
    for (int i = 0; i < 3; ++i) { // three slabs one above the other
        const entt::entity e = world.CreateEmptyEntity(glm::vec3(0.0f, 2.0f * (float)i, 0.0f), zero, one, "Slab");
        world.Registry.emplace<ColliderComponent>(e, slab);
    }
    world.SyncActiveInHierarchy();
    world.RebuildWorldTransformCache();
    PhysicsWorld::Create(world);
    CHECK(PhysicsWorld::IsActive());
    if (!PhysicsWorld::IsActive()) return;
    QueryFilter all;
    const float down[3] = {0.0f, -1.0f, 0.0f}, from[3] = {0.0f, 10.0f, 0.0f}, aside[3] = {5.0f, 10.0f, 0.0f};
    RaycastHit direct;
    CHECK(PhysicsWorld::RaycastFiltered(from, down, 50.0f, all, direct) && direct.Hit);
    const int walls = PhysicsWorld::RaycastAll(from, down, 50.0f, all, nullptr, 0);
    CHECK(walls == 3);

    const PhysicsWorld::QueryTicket hitT = PhysicsWorld::QueueRaycast(from, down, 50.0f, all);
    const PhysicsWorld::QueryTicket missT = PhysicsWorld::QueueRaycast(aside, down, 50.0f, all);
    const PhysicsWorld::QueryTicket countT = PhysicsWorld::QueueRaycastCount(from, down, 50.0f, all);
    CHECK(hitT != PhysicsWorld::kNoQuery && missT != PhysicsWorld::kNoQuery && countT != PhysicsWorld::kNoQuery);
    RaycastHit h;
    int n = -1;
    CHECK(PhysicsWorld::QueuedRaycast(hitT, h) == PhysicsWorld::QueryStatus::Waiting); // no pass yet
    PhysicsWorld::RunQueuedQueries();
    CHECK(PhysicsWorld::QueuedRaycast(hitT, h) == PhysicsWorld::QueryStatus::Done);
    CHECK(h.Hit && std::abs(h.Distance - direct.Distance) < 1e-5f && h.Entity == direct.Entity);
    CHECK(PhysicsWorld::QueuedRaycast(missT, h) == PhysicsWorld::QueryStatus::Done && !h.Hit);
    CHECK(PhysicsWorld::QueuedRaycastCount(countT, n) == PhysicsWorld::QueryStatus::Done && n == walls);
    CHECK(PhysicsWorld::QueuedRaycastCount(hitT, n) == PhysicsWorld::QueryStatus::Lost); // not a count ray
    CHECK(PhysicsWorld::QueuedRaycast(PhysicsWorld::kNoQuery, h) == PhysicsWorld::QueryStatus::Lost);

    // Past the queue's size the caller gets kNoQuery and casts the ray itself; a big batch runs in parallel and still agrees.
    std::vector<PhysicsWorld::QueryTicket> tickets;
    for (int i = 0; i < 200; ++i) {
        const float o[3] = {0.0f, 10.0f, 0.0f};
        const PhysicsWorld::QueryTicket t = PhysicsWorld::QueueRaycast(o, down, 50.0f, all);
        if (t == PhysicsWorld::kNoQuery) break;
        tickets.push_back(t);
    }
    CHECK(tickets.size() >= 32 && tickets.size() < 200);
    CHECK(PhysicsWorld::QueuedRaycast(hitT, h) == PhysicsWorld::QueryStatus::Done); // (this pass has not run yet: the old answers stand)
    PhysicsWorld::RunQueuedQueries();
    CHECK(PhysicsWorld::QueuedRaycast(hitT, h) == PhysicsWorld::QueryStatus::Lost); // overwritten by the pass after it
    bool allAgree = !tickets.empty();
    for (PhysicsWorld::QueryTicket t : tickets)
        allAgree = allAgree && PhysicsWorld::QueuedRaycast(t, h) == PhysicsWorld::QueryStatus::Done && h.Hit &&
                   std::abs(h.Distance - direct.Distance) < 1e-5f;
    CHECK(allAgree);
    PhysicsWorld::Destroy();
    PhysicsWorld::Shutdown();
}

// --- AtomicFile ----------------------------------------------------------------------------
void TestAtomicFile() {
    const auto path = TempDir() / "atomic.txt";
    CHECK(AtomicFile::WriteBytes(path, "first", true));
    CHECK(ReadAll(path) == "first");
    CHECK(AtomicFile::WriteBytes(path, "second, longer", true)); // replace in place
    CHECK(ReadAll(path) == "second, longer");
    // A directory that can't exist: must fail cleanly and leave nothing behind.
    const auto bad = TempDir() / "atomic.txt" / "child" / "x.txt"; // parent is a FILE
    CHECK(!AtomicFile::WriteBytes(bad, "nope", true));
    CHECK(ReadAll(path) == "second, longer");
    std::error_code ec;
    std::filesystem::remove(path, ec);

    // WriteJson with invalid UTF-8 in a string: used to throw out of dump(); now writes (U+FFFD) and returns true.
    const auto jsonPath = TempDir() / "atomic_invalid_utf8.json";
    nlohmann::json bad8;
    bad8["name"] = std::string("ab\xC3(cd"); // 0xC3 followed by '(' is not valid UTF-8
    CHECK(AtomicFile::WriteJson(jsonPath, bad8));
    CHECK(ReadAll(jsonPath).find("\"name\"") != std::string::npos);
    std::filesystem::remove(jsonPath, ec);
}

// --- Utf8TruncateBytes: a multi-byte character straddling the cut is dropped whole -----------
void TestUtf8Truncate() {
    std::string s = "abc\xC3\xA9"; // "abc" + e-acute (2 bytes); a 4-byte cut would split it
    Utf8TruncateBytes(s, 4);
    CHECK(s == "abc");
    s = "abc\xC3\xA9";
    Utf8TruncateBytes(s, 5); // fits exactly
    CHECK(s == "abc\xC3\xA9");
    s = "x\xE2\x82\xAC"; // 3-byte euro sign after 'x'
    Utf8TruncateBytes(s, 3);
    CHECK(s == "x");
    s = "short";
    Utf8TruncateBytes(s, 40);
    CHECK(s == "short");
}

// --- FrameLoads: off by default, Take() hands over a frame's loads once, Summarize groups them by kind ------------
// --perf-bench's "unscoped" time: a scope inside another is Nested (not counted twice), and the frame's time outside
// every top-level scope is what LastFrameUnscopedMs reports. Only lower bounds: the sleeps last at least as long.
void TestProfilerUnscoped() {
    using namespace std::chrono_literals;
    Profiler::BeginFrame();
    {
        PROFILE_SCOPE("Unscoped Test Outer");
        { PROFILE_SCOPE("Unscoped Test Inner"); std::this_thread::sleep_for(5ms); }
    }
    std::this_thread::sleep_for(20ms); // outside every scope
    Profiler::BeginFrame();
    int outer = 0, inner = 0;
    for (const Profiler::Entry& e : Profiler::GetLastFrame()) {
        if (e.Name == "Unscoped Test Outer") { ++outer; CHECK(!e.Nested); CHECK(e.Milliseconds >= 4.5f); }
        if (e.Name == "Unscoped Test Inner") { ++inner; CHECK(e.Nested); }
    }
    CHECK(outer == 1 && inner == 1);
    CHECK(Profiler::LastFrameWallMs() >= 24.5f);
    CHECK(Profiler::LastFrameUnscopedMs() >= 19.5f);
    Profiler::BeginFrame(); // leave an empty frame behind
}

// --perf-bench's G-0 keys: scope names become lowercase words joined by '_'.
void TestPerfG0Keys() {
    CHECK(PerfG0::KeyOf("Scene: Classify Visible") == "scene_classify_visible");
    CHECK(PerfG0::KeyOf("Sun: Fit + Gather") == "sun_fit_gather");
    CHECK(PerfG0::KeyOf("SSAO Depth From Pre-pass") == "ssao_depth_from_pre_pass");
    CHECK(PerfG0::KeyOf("  ") == "");
}

// --perf-bench's HALF report: top-level scopes land in their cpu.* bucket (prefix rules too, unmapped ones in "other"),
// and each AddHalf key keeps its own samples (a lagged GPU key can trail the CPU ones).
void TestPerfBenchHalves() {
    CHECK(std::string(PerfBench::CpuBucket("Physics Step")) == "physics");
    CHECK(std::string(PerfBench::CpuBucket("Player Update")) == "sim");
    CHECK(std::string(PerfBench::CpuBucket("Audio Update")) == "audio");
    CHECK(std::string(PerfBench::CpuBucket("UI Module Draw")) == "ui");
    CHECK(std::string(PerfBench::CpuBucket("IBL Bake (Sky)")) == "render");
    CHECK(std::string(PerfBench::CpuBucket("Swap Buffers")) == "wait");
    CHECK(std::string(PerfBench::CpuBucket("Asset Pump")) == "assets");
    CHECK(std::string(PerfBench::CpuBucket("Nobody Mapped This")) == "other");
    CHECK(std::string(PerfBench::CpuBucket("UI")) == "other"); // "UI *" needs the space
    PerfBench bench;
    CHECK(bench.LastHalf("gpu.frame") == -1.0);
    bench.AddHalf("gpu.frame", 4.0);
    bench.AddHalf("gpu.frame", 6.0);
    CHECK(bench.LastHalf("gpu.frame") == 6.0);
    CHECK(bench.LastHalf("cpu.sim") == -1.0);
}

void TestFrameLoads() {
    std::vector<FrameLoads::Event> got;
    FrameLoads::Enable(false);
    FrameLoads::Note("shader", "ignored", 1.0);
    FrameLoads::Take(got);
    CHECK(got.empty());
    FrameLoads::Enable(true);
    FrameLoads::Note("texture upload", "assets/a/rock.png", 2.0);
    FrameLoads::Note("shader", "SSAO", 5.5);
    FrameLoads::Note("texture upload", "assets\\b\\moss.png", 1.0);
    FrameLoads::Take(got);
    CHECK(got.size() == 3);
    CHECK(FrameLoads::Summarize(got) == "texture upload x2 3.00 ms (rock.png moss.png); shader x1 5.50 ms (SSAO)");
    FrameLoads::Take(got); // taken already: the next frame starts empty
    CHECK(got.empty());
    for (int i = 0; i < 5; ++i) FrameLoads::Note("model load (sync)", "m" + std::to_string(i), 1.0);
    FrameLoads::Take(got);
    CHECK(FrameLoads::Summarize(got) == "model load (sync) x5 5.00 ms (m0 m1 m2 ...)");
    FrameLoads::Enable(false);
}

} // namespace

// The world transform cache across small structure changes (what a prefab instance landing does: create + attach,
// re-parent, destroy a subtree, a destroy straight through the registry (also with a create the same frame), a
// transform removed and added back): every
// frame's cached matrices match a fresh compose, each moved or new one is reported changed, membership changes are
// flagged, and none of these frames takes the full walk. Under both ways of finding what moved: the scan, and the
// standalone game's trust in the write log (each of these frames still scans there: they change the structure).
void TransformCacheStructureChangesIn(World::TransformWrites mode) {
    const World::TransformWrites before = World::TransformWriteMode();
    World::SetTransformWriteMode(mode);
    World world;
    std::uint32_t rng = 12345;
    auto rand = [&](std::uint32_t n) { rng = rng * 1664525u + 1013904223u; return (rng >> 8) % n; };
    auto randVec = [&] { return glm::vec3((float)rand(100) * 0.1f - 5.0f, (float)rand(100) * 0.1f, (float)rand(100) * 0.1f - 5.0f); };
    std::vector<entt::entity> live;
    for (int i = 0; i < 200; ++i) {
        const entt::entity e = world.CreateEmptyEntity(randVec(), glm::vec3(0.0f, (float)rand(360), 0.0f), glm::vec3(1.0f), "E");
        if (!live.empty() && rand(3) != 0) world.AttachChildRaw(e, live[rand((std::uint32_t)live.size())]);
        live.push_back(e);
    }
    std::map<entt::entity, glm::mat4> last;
    auto near = [](const glm::mat4& a, const glm::mat4& b) {
        for (int c = 0; c < 4; ++c)
            for (int r = 0; r < 4; ++r)
                if (std::abs(a[c][r] - b[c][r]) > 1e-3f) return false;
        return true;
    };
    auto check = [&](bool membershipExpected) {
        world.RebuildWorldTransformCache();
        const auto& changedList = world.ChangedWorldTransforms();
        const std::set<entt::entity> changed(changedList.begin(), changedList.end());
        std::map<entt::entity, glm::mat4> now;
        bool allMatch = true, allReported = true;
        for (entt::entity e : world.Registry.view<TransformComponent>()) {
            const glm::mat4 cached = world.GetCachedWorldTransform(e);
            allMatch = allMatch && near(cached, world.ComposeWorldTransform(e));
            const auto it = last.find(e);
            if (it == last.end() || !near(it->second, cached)) allReported = allReported && changed.count(e) != 0;
            now[e] = cached;
        }
        CHECK(allMatch);
        CHECK(allReported);
        if (membershipExpected) CHECK(world.TransformCacheMembershipChanged());
        last = std::move(now);
    };
    check(true);
    const std::uint64_t fullAfterLoad = world.TransformCacheFullWalks(); // the first build
    auto pick = [&] { return live[rand((std::uint32_t)live.size())]; };
    auto prune = [&] {
        live.erase(std::remove_if(live.begin(), live.end(), [&](entt::entity e) { return !world.Registry.valid(e); }), live.end());
    };
    for (int frame = 0; frame < 70; ++frame) {
        bool membership = false;
        switch (frame % 7) {
        case 0: { // a piece lands: created and attached under a live entity
            const entt::entity e = world.CreateEmptyEntity(randVec(), glm::vec3(0.0f), glm::vec3(1.0f), "Piece");
            world.AttachChildRaw(e, pick());
            live.push_back(e);
            membership = true;
            break;
        }
        case 1: world.SetParent(pick(), rand(4) == 0 ? entt::entity{entt::null} : pick()); break; // cycles refused
        case 2: world.DestroyEntityAndChildren(pick()); prune(); membership = true; break;
        case 3: world.Registry.destroy(pick()); prune(); membership = true; break; // children keep a dead parent id
        case 4: { // a transform removed under its children, then added back next time round
            const entt::entity e = pick();
            if (world.Registry.all_of<TransformComponent>(e)) world.Registry.remove<TransformComponent>(e);
            break;
        }
        case 5:
            for (entt::entity e : live)
                if (!world.Registry.all_of<TransformComponent>(e)) world.Registry.emplace<TransformComponent>(e, randVec(), glm::vec3(0.0f), glm::vec3(1.0f));
            break;
        case 6: { // a parent destroyed straight through the registry and a piece created the same frame: the pool
                  // sizes and the hierarchy version balance, yet the parent's children are now roots
            entt::entity parent = entt::null;
            for (entt::entity e : live)
                if (const auto* h = world.Registry.try_get<HierarchyComponent>(e); h && !h->Children.empty()) { parent = e; break; }
            if (parent != entt::null) world.Registry.destroy(parent);
            const entt::entity piece = world.CreateEmptyEntity(randVec(), glm::vec3(0.0f), glm::vec3(1.0f), "Piece");
            world.Registry.emplace<HierarchyComponent>(piece); // as a loader does: no hierarchy version bump
            live.push_back(piece);
            prune();
            membership = true;
            break;
        }
        }
        const entt::entity mover = pick();
        world.Registry.get_or_emplace<TransformComponent>(mover).Position += glm::vec3(0.5f, 0.0f, 0.0f); // and one moves
        world.TransformChanged(mover);
        check(membership);
    }
    CHECK(world.TransformCacheFullWalks() == fullAfterLoad);
    World::SetTransformWriteMode(before);
}

void TestTransformCacheStructureChanges() {
    TransformCacheStructureChangesIn(World::TransformWrites::Scan);
    TransformCacheStructureChangesIn(World::TransformWrites::Trust);
}

// The transform write log (refactor Phase 3d). Trust recomposes what was logged and only that (a patch that changes
// nothing recomposes nothing; an unlogged write stays put until logged), and a frame that creates and destroys scans.
// Verify counts an unlogged write made after BeginTrackedTransformWrites, not one before it (the editor's) or one
// outside the window. A World moved into another keeps a working log.
void TestTransformWriteLog() {
    const World::TransformWrites before = World::TransformWriteMode();
    auto near = [](const glm::mat4& a, const glm::mat4& b) {
        for (int c = 0; c < 4; ++c)
            for (int r = 0; r < 4; ++r)
                if (std::abs(a[c][r] - b[c][r]) > 1e-4f) return false;
        return true;
    };
    const glm::vec3 zero(0.0f), one(1.0f);
    const glm::quat none(1.0f, 0.0f, 0.0f, 0.0f);
    World world;
    auto cached = [&](entt::entity e) { return near(world.GetCachedWorldTransform(e), world.ComposeWorldTransform(e)); };
    const entt::entity a = world.CreateEmptyEntity(glm::vec3(1.0f, 0.0f, 0.0f), zero, one, "A");
    const entt::entity b = world.CreateEmptyEntity(glm::vec3(0.0f, 2.0f, 0.0f), zero, one, "B");
    const entt::entity c = world.CreateEmptyEntity(glm::vec3(0.0f, 0.0f, 3.0f), zero, one, "C");
    world.AttachChildRaw(b, a);
    world.RebuildWorldTransformCache();
    const std::uint64_t walks = world.TransformCacheFullWalks();

    World::SetTransformWriteMode(World::TransformWrites::Trust);
    world.SetWorldPose(a, glm::vec3(5.0f, 0.0f, 0.0f), none); // logged; its child follows
    world.TransformChanged(c);                                 // logged, unchanged
    world.RebuildWorldTransformCache();
    CHECK(cached(a) && cached(b));
    CHECK(world.ChangedWorldTransforms().size() == 2);
    world.Registry.get<TransformComponent>(c).Position.x += 1.0f; // not logged: Trust doesn't see it
    world.RebuildWorldTransformCache();
    CHECK(world.ChangedWorldTransforms().empty());
    CHECK(!cached(c));
    world.TransformChanged(c);
    world.RebuildWorldTransformCache();
    CHECK(cached(c));
    world.Registry.destroy(c); // a destroy and a create in one frame (the counts balance): the scan takes it
    const entt::entity d = world.CreateEmptyEntity(glm::vec3(7.0f, 0.0f, 0.0f), zero, one, "D");
    world.Registry.get<TransformComponent>(a).Position.y = 1.0f; // unlogged, but the scan finds it
    world.RebuildWorldTransformCache();
    CHECK(cached(a) && cached(b) && cached(d));
    CHECK(world.TransformCacheFullWalks() == walks);

    World::SetTransformWriteMode(World::TransformWrites::Verify);
    world.Registry.get<TransformComponent>(d).Position.z = 2.0f; // before the window: the editor's, taken as logged
    world.BeginTrackedTransformWrites();
    world.SetWorldPose(a, glm::vec3(6.0f, 0.0f, 0.0f), none);
    world.RebuildWorldTransformCache();
    CHECK(world.TransformWritesMissed() == 0);
    CHECK(cached(a) && cached(b) && cached(d));
    Log::Info("TransformWriteLog: the next error is expected (an unlogged write, counted by Verify)");
    world.BeginTrackedTransformWrites();
    world.Registry.get<TransformComponent>(d).Position.z = 3.0f; // in the window, unlogged: a miss
    world.RebuildWorldTransformCache();
    CHECK(world.TransformWritesMissed() == 1);
    CHECK(cached(d)); // the scan still has it
    world.Registry.get<TransformComponent>(d).Position.z = 4.0f; // outside the window: not checked
    world.RebuildWorldTransformCache();
    CHECK(world.TransformWritesMissed() == 1);

    world = World(); // the registry and its log move together
    const entt::entity e = world.CreateEmptyEntity(glm::vec3(1.0f), zero, one, "E");
    world.RebuildWorldTransformCache();
    World::SetTransformWriteMode(World::TransformWrites::Trust);
    world.SetWorldPose(e, glm::vec3(9.0f, 0.0f, 0.0f), none);
    world.RebuildWorldTransformCache();
    CHECK(cached(e));
    World::SetTransformWriteMode(before);
}

// Active-in-hierarchy patched from the transform cache's structure delta (pieces created under deactivated and active
// parents, re-parented across them, destroyed with or without their children, a destroy and a create in one frame, a
// transform removed and added back, a checkbox flipped): the InactiveTag set is what a full SyncActiveInHierarchy
// gives, every frame; and the small structure changes do take the patch.
void TestActiveInHierarchyPatch() {
    World world;
    std::uint32_t rng = 777;
    auto rand = [&](std::uint32_t n) { rng = rng * 1664525u + 1013904223u; return (rng >> 8) % n; };
    std::vector<entt::entity> live;
    auto make = [&](const char* name) {
        return world.CreateEmptyEntity(glm::vec3(0.0f), glm::vec3(0.0f), glm::vec3(1.0f), name);
    };
    for (int i = 0; i < 200; ++i) {
        const entt::entity e = make("E");
        if (!live.empty() && rand(3) != 0) world.AttachChildRaw(e, live[rand((std::uint32_t)live.size())]);
        if (rand(8) == 0) world.Registry.emplace<DeactivatedTag>(e);
        live.push_back(e);
    }
    auto inactiveSet = [&] {
        std::vector<std::uint32_t> out;
        for (entt::entity e : world.Registry.view<InactiveTag>()) out.push_back(entt::to_integral(e));
        std::sort(out.begin(), out.end());
        return out;
    };
    auto pick = [&] { return live[rand((std::uint32_t)live.size())]; };
    auto prune = [&] {
        live.erase(std::remove_if(live.begin(), live.end(), [&](entt::entity e) { return !world.Registry.valid(e); }), live.end());
    };
    world.RebuildWorldTransformCache();
    int structureFrames = 0, patched = 0, mismatches = 0;
    for (int frame = 0; frame < 200; ++frame) {
        bool structure = true;
        while (live.size() < 20) live.push_back(make("Root")); // destroys can empty the pool
        switch (frame % 8) {
        case 0: case 1: { // a piece (sometimes with a child) lands under some entity
            const entt::entity e = make("Piece");
            world.AttachChildRaw(e, pick());
            live.push_back(e);
            if (rand(2) == 0) {
                const entt::entity c = make("Sub");
                world.AttachChildRaw(c, e);
                live.push_back(c);
            }
            break;
        }
        case 2: { // re-parented (SetParent keeps the world pose, so both ends need a transform; cycles refused)
            auto pickT = [&] {
                for (int tries = 0; tries < 64; ++tries)
                    if (const entt::entity e = pick(); world.Registry.all_of<TransformComponent>(e)) return e;
                return entt::entity{entt::null};
            };
            const entt::entity child = pickT(), parent = rand(4) == 0 ? entt::entity{entt::null} : pickT();
            if (child != entt::null) world.SetParent(child, parent);
            break;
        }
        case 3: world.DestroyEntityAndChildren(pick()); prune(); break;
        case 4: world.Registry.destroy(pick()); prune(); break; // children keep a dead parent id: roots now
        case 5: { // a destroy straight through the registry and a create in the same frame
            world.Registry.destroy(pick());
            prune();
            const entt::entity e = make("Piece");
            if (!live.empty()) world.AttachChildRaw(e, pick());
            live.push_back(e);
            break;
        }
        case 6: { // a transform removed in place (or added back): the full sync's job
            const entt::entity e = pick();
            if (world.Registry.all_of<TransformComponent>(e)) world.Registry.remove<TransformComponent>(e);
            else world.Registry.emplace<TransformComponent>(e);
            structure = false;
            break;
        }
        default: { // a checkbox flipped: the full sync's job
            const entt::entity e = pick();
            if (world.Registry.all_of<DeactivatedTag>(e)) world.Registry.remove<DeactivatedTag>(e);
            else world.Registry.emplace<DeactivatedTag>(e);
            structure = false;
            break;
        }
        }
        const std::uint64_t fullBefore = world.ActiveFullSyncs();
        world.RebuildWorldTransformCache();
        if (structure && world.TransformStructureChanges().Valid) {
            ++structureFrames;
            patched += world.ActiveFullSyncs() == fullBefore ? 1 : 0;
        }
        const auto got = inactiveSet();
        world.SyncActiveInHierarchy(); // from scratch: changes nothing when the patch was right
        if (got != inactiveSet()) {
            if (++mismatches == 1) std::printf("[ActiveInHierarchyPatch] frame %d: %zu inactive patched, %zu from scratch\n", frame,
                                               got.size(), inactiveSet().size());
        }
    }
    std::printf("[ActiveInHierarchyPatch] %d of %d structure-change frames patched\n", patched, structureFrames);
    CHECK(mismatches == 0);
    CHECK(structureFrames > 100);
    CHECK(patched * 3 > structureFrames * 2);
}

// Core/Jobs: every index runs exactly once, across the workers, from the main thread and from inside a job (nested);
// a thread the system doesn't know runs the loop itself, serially.
void TestJobs() {
    CHECK(Jobs::Running()); // --unit-tests starts the system (Host/CliTools.cpp)
    constexpr std::size_t kCount = 100000;
    std::vector<std::atomic<int>> hits(kCount);
    for (auto& h : hits) h.store(0);
    Jobs::ParallelForRange(kCount, 1000, [&](std::size_t b, std::size_t e) {
        for (std::size_t i = b; i < e; ++i) hits[i].fetch_add(1);
    });
    bool once = true;
    for (auto& h : hits) once = once && h.load() == 1;
    CHECK(once);

    std::atomic<long long> sum{0};
    Jobs::ParallelFor(64, [&](std::size_t outer) {
        Jobs::ParallelFor(64, [&](std::size_t inner) { sum.fetch_add((long long)(outer * 64 + inner)); });
    });
    CHECK(sum.load() == (long long)(64 * 64) * (64 * 64 - 1) / 2);

    std::atomic<int> foreign{0};
    std::thread t([&] { Jobs::ParallelFor(1000, [&](std::size_t) { foreign.fetch_add(1); }); });
    t.join();
    CHECK(foreign.load() == 1000);

    int calls = 0;
    Jobs::ParallelForRange(0, 1, [&](std::size_t, std::size_t) { ++calls; });
    CHECK(calls == 0);
    CHECK(Jobs::ThreadCount() >= 1);

    // The background lane: a value back, an exception back, a Task waited for when dropped, and work off this thread.
    const std::thread::id self = std::this_thread::get_id();
    Jobs::Task<int> answer = Jobs::Async([] { return 42; });
    CHECK(answer.get() == 42 && !answer.valid());
    std::future<int> thrown = Jobs::Background([]() -> int { throw std::runtime_error("background"); });
    bool caught = false;
    try {
        thrown.get();
    } catch (const std::runtime_error&) {
        caught = true;
    }
    CHECK(caught);
    std::atomic<bool> finished{false};
    std::thread::id ranOn;
    {
        Jobs::Task<void> slow = Jobs::Async([&] {
            ranOn = std::this_thread::get_id();
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            finished = true;
        });
    } // ~Task waits
    CHECK(finished.load() && ranOn != self);
}

// Phase 2e: names as hashes. A literal and the same text read at run time agree; InputMap's name index follows a
// rename made through Actions() (the Project Settings panel edits names in place).
// Scene/SystemScheduler: a system waits for every earlier system it conflicts with (writes what the other reads or
// writes; Exclusive conflicts with all), and only for those; writers of one type run in declaration order; a parallel
// wave's pools exist before it runs; Serial runs declaration order. Run many times on the workers to shake out races.
namespace SchedulerTest {
struct A { int V = 0; };
struct B { int V = 0; };
struct Shared {};
struct Trace {
    std::atomic<int> Clock{0};
    std::atomic<int> At[8];
    std::atomic<int> Runs[8];
};
template <int I> void Mark(void* p) {
    Trace& log = *static_cast<Trace*>(p);
    log.At[I] = log.Clock.fetch_add(1);
    log.Runs[I].fetch_add(1);
    if constexpr (I == 1 || I == 2) std::this_thread::sleep_for(std::chrono::microseconds(50)); // a chance to overlap
}
} // namespace SchedulerTest

void TestSystemScheduler() {
    using namespace SchedulerTest;
    Trace log;
    SystemScheduler s;
    s.Add("0 writes A", Mark<0>, &log).Writes<A>();
    s.Add("1 reads A", Mark<1>, &log).Reads<A>().AnyThread();
    s.Add("2 reads A", Mark<2>, &log).Reads<A>(); // beside 1: readers share a wave
    s.Add("3 writes B", Mark<3>, &log).Writes<B>().AnyThread(); // conflicts with nothing before it
    s.Add("4 writes A", Mark<4>, &log).Writes<A>(); // after both readers and the first writer
    s.Add("5 exclusive", Mark<5>, &log).ReadsState<Shared>().Exclusive();
    s.Add("6 reads B", Mark<6>, &log).Reads<B>().AnyThread(); // after the exclusive one, though B's writer is earlier
    s.Add("7 writes Shared", Mark<7>, &log).WritesState<Shared>().AnyThread();
    s.Build();
    CHECK(s.Count() == 8);
    CHECK(s.Wave(0) == 0 && s.Wave(3) == 0);
    CHECK(s.Wave(1) == 1 && s.Wave(2) == 1);
    CHECK(s.Wave(4) == 2);
    CHECK(s.Wave(5) == 3);
    CHECK(s.Wave(6) == 4 && s.Wave(7) == 4);
    CHECK(s.WaveCount() == 5);
    CHECK(s.DependsOn(1, 0) && s.DependsOn(4, 0) && s.DependsOn(4, 1) && s.DependsOn(4, 2));
    CHECK(!s.DependsOn(2, 1) && !s.DependsOn(3, 0) && !s.DependsOn(4, 3) && !s.DependsOn(7, 6));
    CHECK(s.DependsOn(5, 3) && s.DependsOn(6, 5) && s.DependsOn(7, 5));
    CHECK(!s.DependsOn(0, 4)); // only on what came before

    entt::registry reg;
    CHECK(std::as_const(reg).storage<A>() == nullptr);
    bool ordered = true, once = true;
    for (int run = 0; run < 100; ++run) {
        for (int i = 0; i < 8; ++i) log.Runs[i] = 0;
        s.Run(reg);
        for (int i = 0; i < 8; ++i) once = once && log.Runs[i] == 1;
        ordered = ordered && log.At[0] < log.At[1] && log.At[0] < log.At[2] && log.At[1] < log.At[4] &&
                  log.At[2] < log.At[4] && log.At[3] < log.At[5] && log.At[4] < log.At[5] && log.At[5] < log.At[6] &&
                  log.At[5] < log.At[7];
    }
    CHECK(once);
    CHECK(ordered);
    CHECK(std::as_const(reg).storage<A>() != nullptr); // made to exist before wave 1 ran in parallel

    s.Serial = true;
    s.Run(reg);
    bool declared = true;
    for (int i = 1; i < 8; ++i) declared = declared && log.At[i - 1] < log.At[i];
    CHECK(declared);
}

void TestStringId() {
    constexpr StringId jump = "Jump";
    static_assert(jump.Value == StringId::Hash("Jump", 4));
    CHECK(StringId(std::string("Jump")) == jump && StringId(std::string("jump")) != jump);
    CHECK(!StringId() && !StringId("") && StringId("x"));

    const std::vector<InputMap::Action> saved = InputMap::Actions();
    if (!saved.empty()) {
        const std::string first = saved[0].Name;
        CHECK(InputMap::Find(StringId(first)) != nullptr);
        InputMap::Actions()[0].Name = "Renamed For Test";
        CHECK(InputMap::Find("Renamed For Test") == &InputMap::Actions()[0]);
        CHECK(InputMap::Find(StringId(first)) == nullptr);
        InputMap::Actions() = saved;
        CHECK(InputMap::Find(StringId(first)) != nullptr && InputMap::Find("Renamed For Test") == nullptr);
    }
}

void RegisterCoreTests(UnitTestSupport::TestList& tests) {
    tests.push_back({"StringId", TestStringId});
    tests.push_back({"Jobs", TestJobs});
    tests.push_back({"SystemScheduler", TestSystemScheduler});
    tests.push_back({"ActiveInHierarchyPatch", TestActiveInHierarchyPatch});
    tests.push_back({"TransformCacheStructureChanges", TestTransformCacheStructureChanges});
    tests.push_back({"TransformWriteLog", TestTransformWriteLog});
    tests.push_back({"InputMap", TestInputMap});
    tests.push_back({"LogStackTrace", TestLogStackTrace});
    tests.push_back({"FramePacing", TestFramePacing});
    tests.push_back({"AtomicFile", TestAtomicFile});
    tests.push_back({"Utf8Truncate", TestUtf8Truncate});
    tests.push_back({"FrameLoads", TestFrameLoads});
    tests.push_back({"ProfilerUnscoped", TestProfilerUnscoped});
    tests.push_back({"PerfG0Keys", TestPerfG0Keys});
    tests.push_back({"PerfBenchHalves", TestPerfBenchHalves});
    tests.push_back({"PhysicMaterial", TestPhysicMaterial});
    tests.push_back({"PhysicsHitchCatchUp", TestPhysicsHitchCatchUp});
    tests.push_back({"PhysicsStepHalves", TestPhysicsStepHalves});
    tests.push_back({"PhysicsApplySettings", TestPhysicsApplySettings});
    tests.push_back({"PhysicsRefreshPhysicMaterial", TestPhysicsRefreshPhysicMaterial});
    tests.push_back({"PhysicsWorldSync", TestPhysicsWorldSync});
    tests.push_back({"PhysicsEventSync", TestPhysicsEventSync});
    tests.push_back({"PhysicsQueuedQueries", TestPhysicsQueuedQueries});
}
