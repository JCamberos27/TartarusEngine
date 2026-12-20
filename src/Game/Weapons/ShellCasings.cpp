#include "ShellCasings.h"

#include "Renderer/Resources/AssetLibrary.h"
#include "Camera.h"
#include "Components.h"
#include "Core/Paths.h"
#include "Log.h"
#include "PhysicsTypes.h"
#include "PhysicsWorld.h"
#include "Renderer/MaterialAsset.h"
#include "Renderer/Model.h"
#include "World.h"

#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <cmath>
#include <numeric>

namespace {
// The shortest rotation taking unit vector `from` onto unit vector `to`.
glm::quat Between(const glm::vec3& from, const glm::vec3& to) {
    const float d = glm::dot(from, to);
    if (d > 0.99999f) return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
    if (d < -0.99999f) {
        glm::vec3 axis = glm::cross(glm::vec3(1.0f, 0.0f, 0.0f), from);
        if (glm::dot(axis, axis) < 1e-6f) axis = glm::cross(glm::vec3(0.0f, 1.0f, 0.0f), from);
        return glm::angleAxis(glm::pi<float>(), glm::normalize(axis));
    }
    const glm::vec3 c = glm::cross(from, to);
    return glm::normalize(glm::quat(1.0f + d, c.x, c.y, c.z));
}

// Where a reserved case waits: far below anything, out of every view (a runtime case sits in the renderer's
// member-by-member cell, so it stretches no cell's bounds down here).
constexpr glm::vec3 kParked(0.0f, -10000.0f, 0.0f);

// `rot` turned the least it takes to lay `longAxis` (model space) flat: a case at rest on its side.
glm::quat LyingFlat(const glm::quat& rot, const glm::vec3& longAxis) {
    const glm::vec3 a = rot * longAxis;
    glm::vec3 h(a.x, 0.0f, a.z);
    if (glm::dot(h, h) < 1e-6f) h = rot * glm::vec3(1.0f, 0.0f, 0.0f), h.y = 0.0f; // stood on end
    if (glm::dot(h, h) < 1e-6f) h = glm::vec3(1.0f, 0.0f, 0.0f);
    return glm::normalize(Between(a, glm::normalize(h)) * rot);
}
} // namespace

bool ShellCasings::InView(const glm::vec3& camPos, const glm::vec3& front, const glm::vec3& right, const glm::vec3& up,
                          float fovDegrees, float aspect, const glm::vec3& point, float radius) {
    const glm::vec3 d = point - camPos;
    const float z = glm::dot(d, front);
    if (z < -radius) return false; // behind the camera
    const float tanV = std::tan(glm::radians(std::clamp(fovDegrees, 1.0f, 179.0f)) * 0.5f);
    const float tanH = tanV * std::max(aspect, 0.1f);
    // Each side plane, padded by the radius measured perpendicular to that plane.
    const float x = std::fabs(glm::dot(d, right)), y = std::fabs(glm::dot(d, up));
    const float zc = std::max(z, 0.0f);
    if (x - radius * std::sqrt(1.0f + tanH * tanH) > zc * tanH) return false;
    if (y - radius * std::sqrt(1.0f + tanV * tanV) > zc * tanV) return false;
    return true;
}

std::vector<int> ShellCasings::PickRemovals(const std::vector<LifeInput>& cases, const glm::vec3& player,
                                            const Settings& s) {
    std::vector<int> out;
    thread_local std::vector<char> gone; // (scratch kept between frames)
    gone.assign(cases.size(), 0);
    // Left behind and out of sight.
    const float far2 = s.DespawnDistance * s.DespawnDistance;
    for (int i = 0; i < (int)cases.size(); ++i) {
        const glm::vec3 d = cases[i].Position - player;
        if (!cases[i].Seen && glm::dot(d, d) > far2) gone[i] = 1;
    }
    int left = (int)cases.size() - (int)std::count(gone.begin(), gone.end(), 1);
    // Too many: the oldest the camera can't see, then (all in view, past the hard cap) the oldest.
    if (left > s.SoftCap || left > s.HardCap) {
        std::vector<int> byAge((int)cases.size());
        std::iota(byAge.begin(), byAge.end(), 0);
        std::sort(byAge.begin(), byAge.end(), [&](int a, int b) { return cases[a].Order < cases[b].Order; });
        for (int i : byAge) {
            if (left <= s.SoftCap) break;
            if (!gone[i] && !cases[i].Seen) gone[i] = 1, --left;
        }
        for (int i : byAge) {
            if (left <= s.HardCap) break;
            if (!gone[i]) gone[i] = 1, --left;
        }
    }
    for (int i = 0; i < (int)cases.size(); ++i)
        if (gone[i]) out.push_back(i);
    return out;
}

ShellCasings::Kind* ShellCasings::FindKind(AssetLibrary& assets, const CasingSpawn& spawn) {
    if (m_LastKind && spawn.Model == m_LastModel && spawn.Material == m_LastMaterial) return m_LastKind;
    const std::string key = std::string(spawn.Model) + "|" + std::string(spawn.Material);
    Kind& kind = m_Kinds[key];
    if (!kind.Mesh) {
        kind.Mesh = assets.LoadModel(ProjectPaths::Resolve(std::string(spawn.Model)));
        if (!kind.Mesh) {
            Log::Warn("Shell casings: could not load '" + std::string(spawn.Model) + "'.");
            m_Kinds.erase(key);
            return nullptr;
        }
        if (!spawn.Material.empty()) {
            kind.Material = assets.LoadMaterial(ProjectPaths::Resolve(std::string(spawn.Material)));
            if (kind.Material && kind.Material->Missing) kind.Material = nullptr;
            if (!kind.Material) Log::Warn("Shell casings: could not load the material '" + std::string(spawn.Material) + "'.");
        }
    }
    m_LastKind = &kind;
    m_LastModel = spawn.Model;
    m_LastMaterial = spawn.Material;
    return &kind;
}

std::shared_ptr<MaterialAsset> ShellCasings::Preload(AssetLibrary& assets, std::string_view model, std::string_view material) {
    if (model.empty()) return nullptr;
    CasingSpawn spawn;
    spawn.Model = model;
    spawn.Material = material;
    const Kind* kind = FindKind(assets, spawn);
    return kind ? kind->Material : nullptr;
}

int ShellCasings::Reserve(World& world, AssetLibrary& assets, std::string_view model, std::string_view material, int count) {
    if (model.empty()) return 0;
    CasingSpawn spawn;
    spawn.Model = model;
    spawn.Material = material;
    Kind* kind = FindKind(assets, spawn);
    if (!kind || kind->Mesh->MeshCount() == 0) return 0; // (a model that didn't import is an empty one)
    std::vector<entt::entity>& spare = m_Spare[kind];
    int made = 0;
    for (; (int)spare.size() < count; ++made) spare.push_back(Make(world, *kind, kParked, glm::quat(1.0f, 0.0f, 0.0f, 0.0f)));
    return made;
}

int ShellCasings::Parked() const {
    int n = 0;
    for (const auto& [kind, spare] : m_Spare) n += (int)spare.size();
    return n;
}

entt::entity ShellCasings::Make(World& world, Kind& kind, const glm::vec3& position, const glm::quat& rotation) {
    const entt::entity e = world.CreateModelEntity(kind.Mesh->CreateInstance(), position, glm::vec3(0.0f), glm::vec3(1.0f),
                                                   "[Runtime] Casing");
    world.Registry.emplace_or_replace<HiddenInSceneTag>(e);
    world.Registry.emplace_or_replace<SceneLockedTag>(e);
    auto& renderable = world.Registry.get<RenderableComponent>(e);
    // A few centimetres of brass: its shadow is a speck that would cost a shadow draw per cascade.
    renderable.CastShadows = RenderableComponent::ShadowCasting::Off;
    if (kind.Material)
        world.SetMaterials(renderable, MaterialSlots((std::size_t)std::max(1, world.ModelOf(renderable)->MeshCount()), kind.Material));
    world.SetWorldPose(e, position, rotation);
    return e;
}

void ShellCasings::Spawn(World& world, AssetLibrary& assets, const CasingSpawn& spawn) {
    if (spawn.Model.empty()) return;
    if (Kind* kind = FindKind(assets, spawn)) Place(world, *kind, spawn);
}

void ShellCasings::Spawn(World& world, const std::shared_ptr<Model>& mesh, const std::shared_ptr<MaterialAsset>& material,
                         const CasingSpawn& spawn) {
    if (!mesh) return;
    Kind& kind = m_Direct[mesh.get()];
    kind.Mesh = mesh;
    kind.Material = material;
    Place(world, kind, spawn);
}

void ShellCasings::Place(World& world, Kind& kind, const CasingSpawn& spawn) {
    Case c;
    // Its long axis is the mesh's longest extent; the sweep is a sphere as wide as the case.
    const glm::vec3 size = glm::max(kind.Mesh->BoundsMax() - kind.Mesh->BoundsMin(), glm::vec3(1e-4f));
    const int axis = size.x >= size.y && size.x >= size.z ? 0 : (size.y >= size.z ? 1 : 2);
    c.LongAxis = glm::vec3(0.0f);
    c.LongAxis[axis] = 1.0f;
    c.Length = size[axis];
    c.Radius = 0.5f * std::min({size[(axis + 1) % 3], size[(axis + 2) % 3]});
    c.Position = spawn.Position;
    c.Velocity = spawn.Velocity;
    c.Rotation = glm::normalize(spawn.Rotation);
    c.AngularVelocity = spawn.AngularVelocity;
    c.Order = m_Order++;
    c.From = &kind;
    if (m_Cases.capacity() < (std::size_t)m_Settings.SoftCap + 1) m_Cases.reserve((std::size_t)m_Settings.SoftCap + 1);

    // A pile past the soft cap: the oldest case of this kind the camera can't see is the one thrown again (a pile all in
    // view grows, as it always did, until the hard cap: then the oldest of the kind goes, seen or not).
    const bool pileFull = (int)m_Cases.size() >= m_Settings.SoftCap;
    const bool pileOver = (int)m_Cases.size() >= m_Settings.HardCap;
    std::size_t victim = m_Cases.size();
    if (pileFull) {
        for (std::size_t i = 0; i < m_Cases.size(); ++i) {
            const Case& o = m_Cases[i];
            if (o.From != &kind || !world.Registry.valid(o.Entity)) continue;
            if (!o.Seen || pileOver) {
                victim = i;
                break;
            }
        }
    }
    if (victim < m_Cases.size()) {
        c.Entity = m_Cases[victim].Entity;
        world.SetWorldPose(c.Entity, c.Position, c.Rotation);
        m_Cases[victim] = c;
        std::rotate(m_Cases.begin() + (std::ptrdiff_t)victim, m_Cases.begin() + (std::ptrdiff_t)victim + 1, m_Cases.end()); // newest last
        return;
    }
    // A reserved one moved up, else a new one.
    c.Entity = entt::null;
    if (auto spare = m_Spare.find(&kind); spare != m_Spare.end())
        while (!spare->second.empty() && c.Entity == entt::null) {
            const entt::entity e = spare->second.back();
            spare->second.pop_back();
            if (world.Registry.valid(e) && world.Registry.all_of<RenderableComponent>(e)) c.Entity = e;
        }
    if (c.Entity == entt::null) c.Entity = Make(world, kind, c.Position, c.Rotation);
    else world.SetWorldPose(c.Entity, c.Position, c.Rotation);
    m_Cases.push_back(c);
}

void ShellCasings::Step(Case& c, float dt) {
    c.Age += dt;
    c.Velocity.y -= m_Settings.Gravity * dt;
    glm::vec3 move = c.Velocity * dt;
    bool landed = false;
    // Up to two contacts a step: a bounce off a wall into the floor, say.
    for (int pass = 0; pass < 2; ++pass) {
        const float len = glm::length(move);
        if (len < 1e-7f) break;
        const glm::vec3 dir = move / len;
        const float o[3] = {c.Position.x, c.Position.y, c.Position.z}, d[3] = {dir.x, dir.y, dir.z};
        RaycastHit hit;
        QueryFilter filter;
        filter.HitTriggers = 0;
        if (!PhysicsWorld::SphereCast(o, c.Radius, d, len, filter, hit) || !hit.Hit) {
            c.Position += move;
            break;
        }
        glm::vec3 n(hit.Normal[0], hit.Normal[1], hit.Normal[2]);
        if (glm::dot(n, n) < 1e-6f || glm::dot(c.Velocity, n) >= 0.0f) { // started touching, moving away
            c.Position += move;
            break;
        }
        n = glm::normalize(n);
        const float travel = std::max(hit.Distance - 1e-4f, 0.0f);
        c.Position += dir * travel;
        const glm::vec3 vn = glm::dot(c.Velocity, n) * n, vt = c.Velocity - vn;
        c.Velocity = vt * (1.0f - m_Settings.Friction) - vn * m_Settings.Restitution;
        // A hard knock sets it tumbling a new way; a soft one just slows the spin.
        std::uniform_real_distribution<float> u(-1.0f, 1.0f);
        const float knock = glm::length(vn);
        c.AngularVelocity = c.AngularVelocity * 0.5f + glm::vec3(u(m_Rng), u(m_Rng), u(m_Rng)) * knock * 8.0f;
        if (n.y > 0.5f) landed = true;
        move = c.Velocity * dt * std::max(0.0f, 1.0f - travel / len);
    }
    const float w = glm::length(c.AngularVelocity);
    if (w > 1e-5f) c.Rotation = glm::normalize(glm::angleAxis(w * dt, c.AngularVelocity / w) * c.Rotation);

    // Slow on the ground: it rolls onto its side and stops.
    if (landed && glm::length(c.Velocity) < 0.6f) c.GroundTime += dt;
    else if (!landed && c.GroundTime > 0.0f && c.Velocity.y < -0.5f) c.GroundTime = 0.0f; // off an edge
    if (c.GroundTime > 0.0f) {
        const float k = 1.0f - std::exp(-dt * 18.0f);
        c.Rotation = glm::normalize(glm::slerp(c.Rotation, LyingFlat(c.Rotation, c.LongAxis), k));
        c.Velocity.x *= 1.0f - k * 0.5f;
        c.Velocity.z *= 1.0f - k * 0.5f;
        c.AngularVelocity *= 1.0f - k;
        if (c.GroundTime > 0.3f) {
            c.Rotation = LyingFlat(c.Rotation, c.LongAxis);
            c.Velocity = c.AngularVelocity = glm::vec3(0.0f);
            c.Sleeping = true;
        }
    }
}

void ShellCasings::Update(World& world, float dt, const Camera& camera, const glm::vec3& player) {
    // Entities a scene change took with it.
    m_Cases.erase(std::remove_if(m_Cases.begin(), m_Cases.end(),
                                 [&](const Case& c) { return !world.Registry.valid(c.Entity); }),
                  m_Cases.end());
    if (m_Cases.empty()) return;

    if (dt > 0.0f) {
        const float h = std::min(dt, 0.05f);
        for (Case& c : m_Cases) {
            if (c.Sleeping) continue;
            // Small steps while it's fast, so a quick case doesn't skip through a thin rail.
            const int sub = std::clamp((int)std::ceil(glm::length(c.Velocity) * h / std::max(c.Radius, 0.002f)), 1, 4);
            for (int i = 0; i < sub && !c.Sleeping; ++i) Step(c, h / (float)sub);
            world.SetWorldPose(c.Entity, c.Position, c.Rotation);
        }
    }

    // Who may go. Only cases a rule would remove need the (costly) line-of-sight check; the rest
    // keep Seen = in view. Checked oldest first, a few a frame - an unchecked one counts as seen.
    const glm::vec3 front = camera.Front(), right = camera.Right(), up = camera.Up();
    thread_local std::vector<LifeInput> life; // (scratch kept between frames)
    life.assign(m_Cases.size(), LifeInput{});
    const float far2 = m_Settings.DespawnDistance * m_Settings.DespawnDistance;
    const bool crowded = (int)m_Cases.size() > m_Settings.SoftCap;
    int rays = m_Settings.OcclusionRaysPerFrame;
    for (std::size_t i = 0; i < m_Cases.size(); ++i) { // m_Cases is in spawn order: oldest first
        Case& c = m_Cases[i];
        LifeInput& in = life[i];
        in.Position = c.Position;
        in.Order = c.Order;
        const float reach = 0.5f * c.Length + c.Radius;
        in.Seen = InView(camera.Position, front, right, up, camera.Fov, m_Settings.ViewAspect, c.Position, reach);
        if (c.Position.y < -1000.0f) in.Seen = false; // fell out of the world: nobody is watching it there
        // Last frame's line-of-sight ray, answered by the physics step's pass: behind something solid is out of view.
        if (c.OccTicket != ~std::uint64_t(0)) {
            RaycastHit seen;
            const PhysicsWorld::QueryStatus st = PhysicsWorld::QueuedRaycast(c.OccTicket, seen);
            if (st == PhysicsWorld::QueryStatus::Waiting) continue; // (its pass hasn't run: the game is paused) ask once at a time
            c.OccTicket = ~std::uint64_t(0);
            if (st == PhysicsWorld::QueryStatus::Done && seen.Hit && seen.Distance < c.OccDist - c.OccReach - 0.02f) in.Seen = false;
        }
        if (!in.Seen || rays <= 0) continue;
        const glm::vec3 d = c.Position - player;
        if (!crowded && glm::dot(d, d) <= far2) continue;
        // Behind something solid from the camera: as good as out of view.
        const glm::vec3 to = c.Position - camera.Position;
        const float dist = glm::length(to);
        if (dist < 1e-3f) continue;
        --rays;
        const glm::vec3 dir = to / dist;
        const float o[3] = {camera.Position.x, camera.Position.y, camera.Position.z}, dd[3] = {dir.x, dir.y, dir.z};
        QueryFilter filter;
        filter.HitTriggers = 0;
        const PhysicsWorld::QueryTicket ticket = PhysicsWorld::QueueRaycast(o, dd, dist, filter);
        if (ticket != PhysicsWorld::kNoQuery) { // answered next frame (the pass at the end of the physics step)
            c.OccTicket = ticket;
            c.OccDist = dist;
            c.OccReach = reach;
            continue;
        }
        RaycastHit hit; // (no physics, or a full queue: cast at once)
        if (PhysicsWorld::RaycastFiltered(o, dd, dist, filter, hit) && hit.Hit && hit.Distance < dist - reach - 0.02f)
            in.Seen = false;
    }

    for (std::size_t i = 0; i < m_Cases.size(); ++i) m_Cases[i].Seen = life[i].Seen; // what Spawn may move on
    const std::vector<int> removals = PickRemovals(life, player, m_Settings);
    if (removals.empty()) return;
    std::vector<char> gone(m_Cases.size(), 0);
    for (int i : removals) {
        gone[i] = 1;
        if (world.Registry.valid(m_Cases[i].Entity)) world.DestroyEntityAndChildren(m_Cases[i].Entity);
    }
    std::size_t w = 0;
    for (std::size_t i = 0; i < m_Cases.size(); ++i)
        if (!gone[i]) m_Cases[w++] = m_Cases[i];
    m_Cases.resize(w);
}

void ShellCasings::Clear(World& world) {
    for (const Case& c : m_Cases)
        if (world.Registry.valid(c.Entity)) world.DestroyEntityAndChildren(c.Entity);
    m_Cases.clear();
    for (const auto& [kind, spare] : m_Spare)
        for (entt::entity e : spare)
            if (world.Registry.valid(e)) world.DestroyEntityAndChildren(e);
    m_Spare.clear();
    m_Kinds.clear();
    m_Direct.clear();
    m_LastKind = nullptr;
}

int ShellCasings::SleepingCount() const {
    return (int)std::count_if(m_Cases.begin(), m_Cases.end(), [](const Case& c) { return c.Sleeping; });
}
