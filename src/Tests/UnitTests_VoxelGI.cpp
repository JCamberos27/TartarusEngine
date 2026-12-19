// Live GI, phase 1: the voxel scene's CPU half (VoxelClipmap.h) and the GPU scene's change log readers.
#include "UnitTestSupport.h"
#include "VoxelClipmap.h"
#include "GpuScene.h"
#include "SceneRenderer.h"
#include "World.h"
#include "Components.h"
#include "../Renderer/Model.h"
#include "../Core/Paths.h"
#include "../Game/SceneSerializer.h"
#include "AssetLibrary.h"
#include <json.hpp>

#include <filesystem>

#include <algorithm>
#include <random>
#include <set>
#include <tuple>
#include <vector>

using namespace VoxelGI;

namespace {

using Voxel = std::tuple<int, int, int, int>; // level, x, y, z

void AddVoxels(const Region& r, std::set<Voxel>& out) {
    for (int x = r.Min.x; x < r.Max.x; ++x)
        for (int y = r.Min.y; y < r.Max.y; ++y)
            for (int z = r.Min.z; z < r.Max.z; ++z) out.insert({r.Level, x, y, z});
}

bool Contains(const Region& outer, const Region& inner) {
    return outer.Level == inner.Level && glm::all(glm::lessThanEqual(outer.Min, inner.Min)) &&
           glm::all(glm::greaterThanEqual(outer.Max, inner.Max));
}

// Wrap folds any voxel into [0, n), and one level's cube maps onto every texel exactly once wherever it stands.
void VoxelWrapIsABijection() {
    CHECK(Wrap(0, 64) == 0);
    CHECK(Wrap(63, 64) == 63);
    CHECK(Wrap(64, 64) == 0);
    CHECK(Wrap(-1, 64) == 63);
    CHECK(Wrap(-64, 64) == 0);
    CHECK(Wrap(-65, 64) == 63);
    const int n = 16;
    for (int origin : {-37, -16, 0, 5, 123}) {
        std::vector<int> hits(n, 0);
        for (int v = origin; v < origin + n; ++v) hits[(size_t)Wrap(v, n)]++;
        CHECK(std::all_of(hits.begin(), hits.end(), [](int h) { return h == 1; }));
    }
}

// Subtract leaves exactly the voxels of the box outside the hole, in disjoint pieces.
void VoxelRegionSubtract() {
    std::mt19937 rng(77);
    std::uniform_int_distribution<int> c(-6, 6), s(1, 6);
    for (int i = 0; i < 300; ++i) {
        Region box, hole;
        box.Min = glm::ivec3(c(rng), c(rng), c(rng));
        box.Max = box.Min + glm::ivec3(s(rng), s(rng), s(rng));
        hole.Min = glm::ivec3(c(rng), c(rng), c(rng));
        hole.Max = hole.Min + glm::ivec3(s(rng), s(rng), s(rng));
        std::vector<Region> pieces;
        Subtract(box, hole, pieces);
        CHECK(pieces.size() <= 6);
        std::set<Voxel> got, want;
        std::int64_t total = 0;
        for (const Region& p : pieces) {
            CHECK(!p.Empty());
            CHECK(Contains(box, p));
            AddVoxels(p, got);
            total += p.Voxels();
        }
        CHECK(total == (std::int64_t)got.size()); // disjoint
        std::set<Voxel> inBox, inHole;
        AddVoxels(box, inBox);
        AddVoxels(hole, inHole);
        for (const Voxel& v : inBox)
            if (!inHole.count(v)) want.insert(v);
        CHECK(got == want);
    }
}

// SplitRegion covers the region exactly, in pieces no bigger than asked.
void VoxelRegionSplit() {
    Region r;
    r.Level = 2;
    r.Min = glm::ivec3(-10, 3, 7);
    r.Max = glm::ivec3(54, 67, 19);
    std::vector<Region> pieces;
    SplitRegion(r, 1000, pieces);
    std::int64_t total = 0;
    std::set<Voxel> got;
    for (const Region& p : pieces) {
        CHECK(p.Voxels() <= 1000);
        CHECK(Contains(r, p));
        CHECK(p.Level == 2);
        total += p.Voxels();
        AddVoxels(p, got);
    }
    CHECK(total == r.Voxels());
    CHECK((std::int64_t)got.size() == r.Voxels());
}

// The first Recenter queues every level whole; a small move queues only the slabs it exposed (exactly the new cube
// minus the old one), and a move of a cube or more queues the level whole. The cubes stay centred on the eye.
void VoxelClipmapRecenter() {
    Clipmap cm;
    ClipmapConfig cfg;
    cfg.Resolution = 16;
    cfg.Levels = 3;
    cfg.BaseVoxel = 0.5f;
    cm.Configure(cfg);
    std::vector<Region> exposed;
    CHECK(cm.Recenter(glm::vec3(3.2f, 1.0f, -7.9f), &exposed) == 3);
    CHECK(exposed.size() == 3);
    for (int l = 0; l < 3; ++l) {
        CHECK(exposed[(size_t)l].Voxels() == 16 * 16 * 16);
        const glm::vec3 mid = (cm.LevelMin(l) + cm.LevelMax(l)) * 0.5f;
        const float slack = cm.VoxelSize(l) * (float)kSnap; // snapped to kSnap voxels
        CHECK(glm::all(glm::lessThanEqual(glm::abs(mid - glm::vec3(3.2f, 1.0f, -7.9f)), glm::vec3(slack))));
    }
    CHECK(cm.PendingVoxels() == 3 * 16 * 16 * 16);
    std::vector<Region> taken;
    cm.TakeRegions(1 << 30, taken);
    CHECK(cm.Pending() == 0);

    // Standing still: nothing.
    exposed.clear();
    CHECK(cm.Recenter(glm::vec3(3.3f, 1.0f, -7.8f), &exposed) == 0);
    CHECK(exposed.empty());

    // Random walks: what each move queues is exactly the new cube minus the old one, per level.
    std::mt19937 rng(9);
    std::uniform_real_distribution<float> step(-6.0f, 6.0f);
    glm::vec3 eye(3.3f, 1.0f, -7.8f);
    for (int i = 0; i < 200; ++i) {
        Region before[3];
        for (int l = 0; l < 3; ++l) before[l] = cm.LevelBox(l);
        eye += glm::vec3(step(rng), step(rng) * 0.3f, step(rng));
        if (i % 37 == 0) eye += glm::vec3(500.0f, 0.0f, 0.0f); // a teleport
        exposed.clear();
        cm.Recenter(eye, &exposed);
        for (int l = 0; l < 3; ++l) {
            std::set<Voxel> want, got, now, was;
            AddVoxels(cm.LevelBox(l), now);
            AddVoxels(before[l], was);
            for (const Voxel& v : now)
                if (!was.count(v)) want.insert(v);
            for (const Region& r : exposed)
                if (r.Level == l) AddVoxels(r, got);
            CHECK(got == want);
        }
        taken.clear();
        cm.TakeRegions(1 << 30, taken);
    }
}

// TakeRegions keeps to its budget (but always makes progress), clips stale regions to where the level is now and
// eventually hands out everything queued.
void VoxelClipmapTakeRegions() {
    Clipmap cm;
    ClipmapConfig cfg;
    cfg.Resolution = 64;
    cfg.Levels = 2;
    cfg.BaseVoxel = 1.0f;
    cm.Configure(cfg);
    cm.Recenter(glm::vec3(0.0f));
    const std::int64_t queued = cm.PendingVoxels();
    CHECK(queued == 2 * 64 * 64 * 64);
    std::int64_t handed = 0;
    int frames = 0;
    std::vector<Region> taken;
    while (cm.Pending() > 0 && frames < 1000) {
        taken.clear();
        cm.TakeRegions(kMaxRegionVoxels * 2, taken);
        CHECK(!taken.empty());
        std::int64_t frame = 0;
        for (const Region& r : taken) {
            CHECK(r.Voxels() <= kMaxRegionVoxels);
            CHECK(Contains(cm.LevelBox(r.Level), r));
            frame += r.Voxels();
        }
        CHECK(frame <= kMaxRegionVoxels * 2);
        handed += frame;
        ++frames;
    }
    CHECK(handed == queued);
    CHECK(frames == (int)(queued / (kMaxRegionVoxels * 2)));

    // A box marked, then the level moving away from it: what's left of it is clipped to the level, never outside.
    cm.MarkWorldBox(glm::vec3(-31.5f, -2.0f, -2.0f), glm::vec3(-28.0f, 2.0f, 2.0f));
    cm.Recenter(glm::vec3(16.0f, 0.0f, 0.0f));
    taken.clear();
    cm.TakeRegions(1 << 30, taken);
    for (const Region& r : taken) CHECK(Contains(cm.LevelBox(r.Level), r));
}

// MarkWorldBox queues, on every level the box reaches, the voxels it overlaps and one more each way.
void VoxelClipmapMarkWorldBox() {
    Clipmap cm;
    ClipmapConfig cfg;
    cfg.Resolution = 32;
    cfg.Levels = 3;
    cfg.BaseVoxel = 0.25f;
    cm.Configure(cfg);
    CHECK(cm.MarkWorldBox(glm::vec3(0.0f), glm::vec3(1.0f)) == 0); // not placed yet: the first Recenter fills it all
    cm.Recenter(glm::vec3(0.0f));
    std::vector<Region> taken;
    cm.TakeRegions(1 << 30, taken);
    std::vector<Region> marked;
    CHECK(cm.MarkWorldBox(glm::vec3(0.1f, 0.3f, -0.6f), glm::vec3(0.9f, 0.4f, -0.1f), &marked) == 3);
    CHECK(marked.size() == 3);
    const Region& l0 = marked[0];
    CHECK(l0.Level == 0);
    CHECK(l0.Min == glm::ivec3(-1, 0, -4)); // floor(0.1/0.25) - 1, floor(0.3/0.25) - 1, floor(-0.6/0.25) - 1
    CHECK(l0.Max == glm::ivec3(5, 3, 1));   // floor(0.9/0.25) + 2, floor(0.4/0.25) + 2, floor(-0.1/0.25) + 2
    // A box far outside every level marks nothing.
    CHECK(cm.MarkWorldBox(glm::vec3(1000.0f), glm::vec3(1001.0f)) == 0);
}

// The separating-axis triangle/box test against a dense point-sampling of the triangle: every box a sample point lies
// in must overlap; a box far from the triangle's plane must not.
void VoxelTriBoxOverlap() {
    std::mt19937 rng(5);
    std::uniform_real_distribution<float> p(-2.0f, 2.0f);
    int sampledHits = 0;
    for (int t = 0; t < 200; ++t) {
        const glm::vec3 a(p(rng), p(rng), p(rng)), b(p(rng), p(rng), p(rng)), c(p(rng), p(rng), p(rng));
        for (int s = 0; s < 40; ++s) {
            float u = std::uniform_real_distribution<float>(0.0f, 1.0f)(rng);
            float v = std::uniform_real_distribution<float>(0.0f, 1.0f)(rng);
            if (u + v > 1.0f) { u = 1.0f - u; v = 1.0f - v; }
            const glm::vec3 q = a + (b - a) * u + (c - a) * v;
            const glm::vec3 cell = glm::floor(q / 0.5f) * 0.5f + glm::vec3(0.25f);
            CHECK(TriBoxOverlap(cell, glm::vec3(0.25f), a, b, c));
            ++sampledHits;
        }
    }
    CHECK(sampledHits == 8000);
    // A flat triangle in y = 0 doesn't touch a box above it, and touches one it passes through.
    const glm::vec3 a(-1, 0, -1), b(1, 0, -1), c(0, 0, 1);
    CHECK(!TriBoxOverlap(glm::vec3(0, 0.6f, 0), glm::vec3(0.5f), a, b, c));
    CHECK(TriBoxOverlap(glm::vec3(0, 0.4f, 0), glm::vec3(0.5f), a, b, c));
    CHECK(!TriBoxOverlap(glm::vec3(5, 0, 0), glm::vec3(0.5f), a, b, c));
}

// The slot grid's queries return exactly the slots whose boxes overlap, across random sets, moves and removals.
void VoxelSlotGrid() {
    SlotGrid g;
    std::mt19937 rng(31);
    std::uniform_real_distribution<float> pos(-60.0f, 60.0f), size(0.1f, 12.0f);
    const std::uint32_t n = 400;
    std::vector<glm::vec3> mn(n), mx(n);
    std::vector<bool> present(n, false);
    auto place = [&](std::uint32_t i) {
        const glm::vec3 lo(pos(rng), pos(rng) * 0.1f, pos(rng));
        const float big = i % 97 == 0 ? 300.0f : 1.0f; // now and then a terrain-sized one
        mn[i] = lo;
        mx[i] = lo + glm::vec3(size(rng) * big, size(rng), size(rng) * big);
        present[i] = true;
        g.Set(i, mn[i], mx[i]);
    };
    for (std::uint32_t i = 0; i < n; ++i) place(i);
    CHECK(g.Size() == n);
    std::vector<std::uint32_t> got;
    for (int q = 0; q < 300; ++q) {
        const std::uint32_t k = (std::uint32_t)(rng() % n);
        if (q % 3 == 0) {
            g.Remove(k);
            present[k] = false;
        } else {
            place(k);
        }
        const glm::vec3 qlo(pos(rng), -5.0f, pos(rng));
        const glm::vec3 qhi = qlo + glm::vec3(size(rng) * (q % 10 == 0 ? 20.0f : 2.0f), 10.0f, size(rng) * 2.0f);
        g.Query(qlo, qhi, got);
        std::vector<std::uint32_t> want;
        for (std::uint32_t i = 0; i < n; ++i) {
            if (!present[i]) continue;
            if (mn[i].x > qhi.x || mx[i].x < qlo.x || mn[i].y > qhi.y || mx[i].y < qlo.y || mn[i].z > qhi.z ||
                mx[i].z < qlo.z)
                continue;
            want.push_back(i);
        }
        CHECK(got == want);
    }
    std::size_t live = 0;
    for (bool b : present) live += b ? 1 : 0;
    CHECK(g.Size() == live);
}

void VoxelQualityConfigs() {
    for (int q = 0; q < 3; ++q) {
        const ClipmapConfig c = ConfigForQuality(q);
        CHECK(c.Resolution % kSnap == 0);
        CHECK(c.Levels >= 1 && c.Levels <= kMaxLevels);
        const float reach = c.BaseVoxel * (float)(1 << (c.Levels - 1)) * (float)c.Resolution;
        CHECK(reach >= 100.0f); // the outermost cube reaches the forest's tree line at least
        const double mb = (double)c.Resolution * c.Resolution * c.Resolution * c.Levels * 12.0 / (1024.0 * 1024.0);
        CHECK(mb <= 64.0); // three r32ui volumes
    }
    CHECK(ConfigForQuality(-5) == ConfigForQuality(0));
    CHECK(ConfigForQuality(9) == ConfigForQuality(2));
}


// Two readers of the GPU scene's change log each see every change, whichever takes first: the voxel scene's reader
// must not hide a move from the cached shadows' (consumer 0), or the other way round.
void GpuSceneChangeLogConsumers() {
    const std::string path = ProjectPaths::Resolve("assets/Test/UVTransform/uv_transform_quad.gltf");
    if (!std::filesystem::exists(path)) {
        UnitTestSupport::Skip("no test model (assets/Test/UVTransform)");
        return;
    }
    if (!GpuScene::Enabled()) {
        UnitTestSupport::Skip("TARTARUS_NO_GPU_SCENE");
        return;
    }
    const auto model = Model::ImportDeferred(path, ModelImportSettings{});
    CHECK(model != nullptr);
    if (!model) return;
    World w;
    std::vector<entt::entity> all;
    for (int i = 0; i < 16; ++i)
        all.push_back(w.CreateModelEntity(model, glm::vec3((float)(i % 4) * 3.0f, 0.0f, (float)(i / 4) * 3.0f), glm::vec3(0), glm::vec3(1), "L"));
    w.RebuildWorldTransformCache();
    ForgetGatherCandidates();
    GpuScene scene;
    const int voxels = scene.AddChangeLogConsumer();
    CHECK(voxels == 1);
    GpuScene::ChangeLog shadows, vox;
    scene.TakeChangeLog(w, shadows);
    scene.TakeChangeLog(w, vox, voxels);
    CHECK(shadows.All && vox.All); // each one's first take
    scene.Sync(w, false);
    scene.TakeChangeLog(w, shadows);
    scene.TakeChangeLog(w, vox, voxels);
    CHECK(shadows.All && vox.All); // a full sync
    std::mt19937 rng(11);
    for (int frame = 0; frame < 60; ++frame) {
        const entt::entity e = all[(size_t)(rng() % all.size())];
        w.Registry.get<TransformComponent>(e).Position += glm::vec3(0.5f, 0.0f, 0.0f);
        w.RebuildWorldTransformCache();
        scene.Sync(w, false);
        // The order they take in alternates; a reader that skips a frame gets both frames' changes.
        const bool voxFirst = frame % 2 == 0, voxSkips = frame % 5 == 3;
        if (voxFirst && !voxSkips) scene.TakeChangeLog(w, vox, voxels);
        scene.TakeChangeLog(w, shadows);
        if (!voxFirst && !voxSkips) scene.TakeChangeLog(w, vox, voxels);
        CHECK(!shadows.All && shadows.Changes.size() == 1);
        if (!voxSkips) {
            const std::size_t want = frame % 5 == 4 ? 2u : 1u; // the frame after a skip holds two moves
            CHECK(!vox.All && vox.Changes.size() == want);
        }
    }
    GpuScene::ChangeLog none;
    scene.TakeChangeLog(w, none, 7); // never handed out: All every time
    CHECK(none.All);
    ForgetGatherCandidates();
}

// Live GI's scene settings save and load; a scene that never turned it on writes no Live GI keys at all (older scenes
// and their saves don't change), and one without them loads with it off at Medium.
void LiveGISettingsRoundTrip() {
    AssetLibrary assets;
    {
        World world;
        const std::string saved = SceneSerializer::SaveToString(world);
        const nlohmann::json j = nlohmann::json::parse(saved);
        CHECK(!j.contains("liveGIEnabled") && !j.contains("liveGIQuality"));
        World reloaded;
        CHECK(SceneSerializer::LoadFromString(reloaded, assets, saved));
        CHECK(!reloaded.Render.LiveGIEnabled && reloaded.Render.LiveGIQuality == 1);
    }
    {
        World world;
        world.Render.LiveGIEnabled = true;
        world.Render.LiveGIQuality = 2;
        const std::string saved = SceneSerializer::SaveToString(world);
        World reloaded;
        CHECK(SceneSerializer::LoadFromString(reloaded, assets, saved));
        CHECK(reloaded.Render.LiveGIEnabled && reloaded.Render.LiveGIQuality == 2);
        nlohmann::json j = nlohmann::json::parse(saved);
        j["liveGIQuality"] = 17; // out of range: clamped
        World clamped;
        CHECK(SceneSerializer::LoadFromString(clamped, assets, j.dump()));
        CHECK(clamped.Render.LiveGIQuality == 2);
    }
}

// Screen-space GI's settings (phase 4) likewise: absent until a scene changes them, then saved and clamped on load.
void SsgiSettingsRoundTrip() {
    AssetLibrary assets;
    {
        World world;
        const nlohmann::json j = nlohmann::json::parse(SceneSerializer::SaveToString(world));
        CHECK(!j.contains("ssgiEnabled") && !j.contains("ssgiRadius") && !j.contains("ssgiIntensity"));
    }
    World world;
    world.Render.SsgiEnabled = true;
    world.Render.SsgiRadius = 2.5f;
    world.Render.SsgiIntensity = 0.75f;
    const std::string saved = SceneSerializer::SaveToString(world);
    World reloaded;
    CHECK(SceneSerializer::LoadFromString(reloaded, assets, saved));
    CHECK(reloaded.Render.SsgiEnabled && reloaded.Render.SsgiRadius == 2.5f && reloaded.Render.SsgiIntensity == 0.75f);
    nlohmann::json j = nlohmann::json::parse(saved);
    j["ssgiRadius"] = 100.0f;
    j["ssgiIntensity"] = -3.0f;
    World clamped;
    CHECK(SceneSerializer::LoadFromString(clamped, assets, j.dump()));
    CHECK(clamped.Render.SsgiRadius == 10.0f && clamped.Render.SsgiIntensity == 0.0f);
}

} // namespace

void RegisterVoxelGITests(UnitTestSupport::TestList& tests) {
    tests.push_back({"Live GI voxels: toroidal wrap maps a level onto every texel once", VoxelWrapIsABijection});
    tests.push_back({"Live GI voxels: region subtract leaves exactly the box minus the hole", VoxelRegionSubtract});
    tests.push_back({"Live GI voxels: region split covers the region in bounded pieces", VoxelRegionSplit});
    tests.push_back({"Live GI voxels: recentering queues exactly the exposed slabs", VoxelClipmapRecenter});
    tests.push_back({"Live GI voxels: queued work is handed out within budget and clipped to the level", VoxelClipmapTakeRegions});
    tests.push_back({"Live GI voxels: a world box marks its voxels on every level it reaches", VoxelClipmapMarkWorldBox});
    tests.push_back({"Live GI voxels: triangle/box overlap agrees with point sampling", VoxelTriBoxOverlap});
    tests.push_back({"Live GI voxels: slot grid queries return exactly the overlapping slots", VoxelSlotGrid});
    tests.push_back({"Live GI voxels: quality presets fit the reach and memory targets", VoxelQualityConfigs});
    tests.push_back({"GPU scene: two change log readers each see every change", GpuSceneChangeLogConsumers});
    tests.push_back({"Live GI: scene settings round-trip; unused, they write nothing", LiveGISettingsRoundTrip});
    tests.push_back({"SSGI: scene settings round-trip; unused, they write nothing", SsgiSettingsRoundTrip});
}
