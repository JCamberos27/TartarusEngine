#include "ShotImpacts.h"

#include "AtomicFile.h"
#include "Components.h"
#include "Core/Paths.h"
#include "Log.h"
#include "PngWrite.h"
#include "Renderer/FxSpriteRenderer.h"
#include "Renderer/MaterialAsset.h"
#include "Renderer/Model.h"
#include "World.h"

#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <filesystem>

namespace fs = std::filesystem;

// --- surfaces ------------------------------------------------------------------------------------------------------

const char* ImpactSurfaceName(ImpactSurface s) {
    switch (s) {
    case ImpactSurface::Metal: return "metal";
    case ImpactSurface::Wood: return "wood";
    case ImpactSurface::Dirt: return "dirt";
    case ImpactSurface::Rock: return "rock";
    case ImpactSurface::Glass: return "glass";
    default: return "concrete";
    }
}

ImpactSurface ImpactSurfaceFromName(const std::string& name) {
    std::string n = name;
    std::transform(n.begin(), n.end(), n.begin(), [](unsigned char c) { return (char)std::tolower(c); });
    // The old table, first match wins (metal before rock: "iron" in a rock name is rarer than "stone" in a metal one).
    struct Row {
        ImpactSurface S;
        const char* Words[11];
    };
    static const Row kRows[] = {
        {ImpactSurface::Metal, {"metal", "steel", "iron", "grate", "pipe", "alumin", "rail", nullptr}},
        {ImpactSurface::Glass, {"glass", "window", nullptr}},
        {ImpactSurface::Wood, {"wood", "plank", "timber", "log", "bark", "tree", "trunk", "crate", "fence", nullptr}},
        {ImpactSurface::Dirt, {"mud", "dirt", "soil", "grass", "gravel", "sand", "terrain", "ground", "leaf", nullptr}},
        {ImpactSurface::Rock, {"rock", "stone", "brick", "asphalt", "tile", "cliff", "boulder", nullptr}},
        {ImpactSurface::Concrete, {"concrete", "cement", "plaster", "wall", nullptr}},
    };
    for (const Row& r : kRows)
        for (const char* const* w = r.Words; *w; ++w)
            if (n.find(*w) != std::string::npos) return r.S;
    return ImpactSurface::Concrete;
}

ImpactSurface ImpactSurfaceOf(const World& world, std::uint32_t entity) {
    const auto e = static_cast<entt::entity>(entity);
    if (entity == 0xFFFFFFFFu || !world.Registry.valid(e)) return ImpactSurface::Concrete;
    std::string name;
    if (const auto* t = world.Registry.try_get<TagComponent>(e)) name += t->Tag + " ";
    if (const auto* n = world.Registry.try_get<NameComponent>(e)) name += n->Name + " ";
    if (const auto* r = world.Registry.try_get<RenderableComponent>(e)) {
        for (const auto& m : world.MaterialsOf(*r))
            if (m) name += m->Name + " ";
        if (const Model* rm = world.ModelOf(*r)) name += fs::u8path(rm->Path()).stem().u8string();
    }
    return ImpactSurfaceFromName(name);
}

// --- the hole's maps -----------------------------------------------------------------------------------------------

namespace HoleMaps {
const char* const kAlbedo = "Library/DecalMaps/hole_procedural_v1_Albedo.png";
const char* const kNormal = "Library/DecalMaps/hole_procedural_v1_Normal.png";

namespace {
float Clamp01(float v) { return std::clamp(v, 0.0f, 1.0f); }
std::uint8_t U8(float v) { return (std::uint8_t)std::lround(Clamp01(v) * 255.0f); }
std::uint8_t LinearToSrgb8(float l) {
    l = Clamp01(l);
    return U8(l <= 0.0031308f ? l * 12.92f : 1.055f * std::pow(l, 1.0f / 2.4f) - 0.055f);
}
float Smooth(float e0, float e1, float t) {
    t = Clamp01((t - e0) / (e1 - e0));
    return t * t * (3.0f - 2.0f * t);
}
bool WritePng(const std::string& path, int size, const std::vector<std::uint8_t>& px) {
    std::string bytes;
    std::error_code ec;
    fs::create_directories(fs::u8path(path).parent_path(), ec);
    return PngWrite::Encode(bytes, size, size, 4, px.data(), size * 4) && AtomicFile::WriteBytes(fs::u8path(path), bytes, true);
}
} // namespace

void Bake(int cell, std::vector<std::uint8_t>& albedo, std::vector<std::uint8_t>& normal) {
    const int w = cell * 2;
    albedo.assign((size_t)w * w * 4, 0);
    normal.assign((size_t)w * w * 4, 0);
    for (int c = 0; c < 4; ++c) {
        const float seed = (0.1f + 0.25f * (float)c) * 40.0f;
        for (int y = 0; y < cell; ++y)
            for (int x = 0; x < cell; ++x) {
                const size_t i = (size_t)(y + (c / 2) * cell) * w + (x + (c % 2) * cell);
                // uv 1 = the cell's edge = 2.5 hole radii.
                const float u = ((float)x + 0.5f) / cell * 2.0f - 1.0f, v = ((float)y + 0.5f) / cell * 2.0f - 1.0f;
                const float r = std::sqrt(u * u + v * v) * 2.5f, ang = std::atan2(v, u);
                const float ragged = 1.0f + 0.10f * std::sin(ang * 5.0f + seed) + 0.06f * std::sin(ang * 11.0f + seed * 2.3f);
                const float bore = 1.0f - Smooth(0.82f, 1.0f, r / ragged);
                const float ring = 1.0f - Smooth(1.0f, 2.5f, r / (0.9f + 0.1f * ragged));
                const float a = std::max(bore, ring * ring * 0.55f);
                const std::uint8_t col = LinearToSrgb8(0.015f * (1.0f - bore * 0.9f));
                albedo[i * 4 + 0] = albedo[i * 4 + 1] = albedo[i * 4 + 2] = col;
                albedo[i * 4 + 3] = U8(a);
                // A lip round the bore, sloping down into it.
                const float len = std::max(std::sqrt(u * u + v * v), 1e-4f);
                const float k = 0.7f * std::exp(-(r - 1.0f) * (r - 1.0f) / 0.08f);
                const float nx = -u / len * k, ny = v / len * k; // image y down, tangent y up
                const float inv = 1.0f / std::sqrt(nx * nx + ny * ny + 1.0f);
                const std::uint8_t rx = U8(nx * inv * 0.5f + 0.5f), gy = U8(ny * inv * 0.5f + 0.5f);
                const float fx = rx / 127.5f - 1.0f, fy = gy / 127.5f - 1.0f;
                normal[i * 4 + 0] = rx;
                normal[i * 4 + 1] = gy;
                normal[i * 4 + 2] = U8(std::sqrt(std::max(1.0f - fx * fx - fy * fy, 0.0f)) * 0.5f + 0.5f);
                normal[i * 4 + 3] = 255;
            }
    }
}

bool Ensure(std::string* error) {
    const std::string a = ProjectPaths::Resolve(kAlbedo), n = ProjectPaths::Resolve(kNormal);
    std::error_code ec;
    if (fs::exists(fs::u8path(a), ec) && fs::exists(fs::u8path(n), ec)) return true;
    std::vector<std::uint8_t> albedo, normal;
    Bake(256, albedo, normal);
    if (WritePng(a, 512, albedo) && WritePng(n, 512, normal)) {
        Log::Info("[Impacts] wrote the bullet hole maps to Library/DecalMaps");
        return true;
    }
    if (error) *error = "could not write " + a;
    return false;
}
} // namespace HoleMaps

// --- impacts -------------------------------------------------------------------------------------------------------

float ShotImpacts::Range(float lo, float hi) { return std::uniform_real_distribution<float>(lo, hi)(m_Rng); }

glm::vec3 ShotImpacts::Scatter(const glm::vec3& axis, float halfAngleDegrees) {
    return PelletDirection(axis, halfAngleDegrees, Range(0.0f, 1.0f), Range(0.0f, 1.0f));
}

void ShotImpacts::Hit(World& world, const WeaponHit& hit) {
    if (m_World != &world || world.SceneLoads != m_SceneLoads) { // another Play, or the world reloaded: the old holes are gone
        m_Holes.clear();
        m_HoleHead = 0;
        m_Memo = {};
        m_MemoNext = 0;
        m_Particles.clear();
        m_World = &world;
        m_SceneLoads = world.SceneLoads;
    }
    if (!(glm::length(hit.Normal) > 0.5f)) return;
    if (m_Particles.capacity() < (std::size_t)kMaxParticles) m_Particles.reserve((std::size_t)kMaxParticles);
    m_LastSurface = SurfaceOf(world, hit.Entity);
    if (MakeHoles) AddHole(world, hit);
    Burst(hit, m_LastSurface);
}

ImpactSurface ShotImpacts::SurfaceOf(const World& world, std::uint32_t entity) {
    if (entity == 0xFFFFFFFFu) return ImpactSurface::Concrete;
    for (const SurfaceMemo& m : m_Memo)
        if (m.Entity == entity) return m.Surface;
    const ImpactSurface s = ImpactSurfaceOf(world, entity);
    m_Memo[m_MemoNext] = {entity, s};
    m_MemoNext = (m_MemoNext + 1) % m_Memo.size();
    return s;
}

void ShotImpacts::AddHole(World& world, const WeaponHit& hit) {
    if (!m_MapsTried) {
        m_MapsTried = true;
        std::string why;
        m_MapsOk = HoleMaps::Ensure(&why);
        if (!m_MapsOk) Log::Warn("[Impacts] no bullet holes: " + why);
    }
    if (!m_MapsOk || !(hit.HoleRadius > 0.0f)) return;
    if (m_Holes.capacity() < (std::size_t)kMaxHoles) m_Holes.reserve((std::size_t)kMaxHoles);
    // Full: the oldest hole is the one to move (unless a scene change took it, then it is made again).
    const bool full = (int)m_Holes.size() >= kMaxHoles;
    entt::entity e = full ? m_Holes[m_HoleHead] : entt::null;
    const bool reuse = full && world.Registry.valid(e) && world.Registry.all_of<DecalComponent>(e);
    // The box: +Z out of the surface (the decal projects along it), a random turn about it.
    const glm::vec3 n = glm::normalize(hit.Normal);
    const glm::vec3 a = std::abs(n.y) < 0.9f ? glm::vec3(0.0f, 1.0f, 0.0f) : glm::vec3(1.0f, 0.0f, 0.0f);
    const glm::vec3 t0 = glm::normalize(glm::cross(a, n)), b0 = glm::cross(n, t0);
    const float turn = Range(0.0f, 6.2831853f);
    const glm::vec3 t = t0 * std::cos(turn) + b0 * std::sin(turn), b = glm::cross(n, t);
    const glm::quat q = glm::quat_cast(glm::mat3(t, b, n));
    const float span = hit.HoleRadius * kHoleSpan;
    const glm::vec3 size(span, span, kHoleDepth);
    const int seed = (int)(m_Rng() & 0x7fffffff);
    if (reuse) {
        // Off the body it rode (if any), then onto the new spot: the same entity, the same decal component.
        const auto* h = world.Registry.try_get<HierarchyComponent>(e);
        if (h && h->Parent != entt::null) world.SetParent(e, entt::null);
        world.SetWorldPose(e, hit.Point, q);
        world.Registry.patch<DecalComponent>(e, [&](DecalComponent& d) {
            d.Size = size;
            d.Seed = seed;
        });
    } else {
        e = world.CreateEmptyEntity(hit.Point, glm::vec3(0.0f), glm::vec3(1.0f), "Bullet Hole (runtime)");
        world.SetWorldPose(e, hit.Point, q);
        DecalComponent d;
        d.AssetPath = kHoleDecal;
        d.Size = size;
        d.Seed = seed;
        d.Frame = -1; // one of the four from the seed
        d.SortOrder = 50;
        world.Registry.emplace<DecalComponent>(e, d);
        world.Registry.emplace<HiddenInSceneTag>(e);
        world.Registry.emplace<SceneLockedTag>(e);
    }
    // On a body that moves, it rides it.
    const auto struck = static_cast<entt::entity>(hit.Entity);
    if (hit.Entity != 0xFFFFFFFFu && world.Registry.valid(struck))
        if (const auto* rb = world.Registry.try_get<RigidbodyComponent>(struck); rb && !rb->IsKinematic) world.SetParent(e, struck);
    if (full) {
        m_Holes[m_HoleHead] = e;
        m_HoleHead = (m_HoleHead + 1) % m_Holes.size();
    } else {
        m_Holes.push_back(e);
    }
}

void ShotImpacts::Burst(const WeaponHit& hit, ImpactSurface s) {
    const glm::vec3 n = glm::normalize(hit.Normal);
    const glm::vec3 in = glm::length(hit.Dir) > 0.5f ? glm::normalize(hit.Dir) : -n;
    const glm::vec3 bounce = glm::normalize(glm::reflect(in, n) + n * 0.6f); // off the surface, leaning the round's way out
    // A shotgun's pellets each make a smaller burst (about the whole round's together).
    const float share = 1.0f / std::sqrt((float)std::max(1, hit.Pellets));
    glm::vec3 dust(0.55f, 0.53f, 0.50f), chip(0.36f, 0.35f, 0.33f);
    int chips = 6, sparks = 0;
    float dustSize = 0.26f, dustAlpha = 0.85f;
    switch (s) {
    case ImpactSurface::Metal: dust = glm::vec3(0.35f); chip = glm::vec3(0.22f); chips = 2; sparks = 10; dustSize = 0.10f; dustAlpha = 0.3f; break;
    case ImpactSurface::Wood: dust = glm::vec3(0.46f, 0.36f, 0.24f); chip = glm::vec3(0.42f, 0.30f, 0.18f); chips = 7; break;
    case ImpactSurface::Dirt: dust = glm::vec3(0.30f, 0.24f, 0.17f); chip = glm::vec3(0.18f, 0.14f, 0.10f); chips = 8; dustSize = 0.28f; dustAlpha = 0.7f; break;
    case ImpactSurface::Rock: dust = glm::vec3(0.50f, 0.48f, 0.45f); chip = glm::vec3(0.33f, 0.32f, 0.30f); sparks = 3; break;
    case ImpactSurface::Glass: dust = glm::vec3(0.80f, 0.85f, 0.90f); chip = glm::vec3(0.70f, 0.78f, 0.82f); chips = 5; dustAlpha = 0.25f; dustSize = 0.10f; break;
    default: sparks = 2; break;
    }
    chips = std::max(1, (int)std::lround(chips * share));
    sparks = (int)std::lround(sparks * share);
    auto room = [&] { return (int)m_Particles.size() < kMaxParticles; };
    const glm::vec3 at = hit.Point + n * 0.004f;
    // The dust: one soft lit puff, out of the surface and slowing, then drifting up.
    if (room()) {
        Particle p;
        p.Type = Particle::Kind::Dust;
        p.Pos = at;
        p.Vel = Scatter(n, 25.0f) * Range(0.5f, 0.9f);
        p.Color = dust;
        p.Life = Range(0.7f, 1.1f);
        p.Size = dustSize * 0.3f * std::max(share, 0.5f);
        p.EndSize = dustSize * std::max(share, 0.5f);
        p.Alpha = dustAlpha;
        p.Rot = Range(0.0f, 6.2831853f);
        p.Spin = Range(-1.0f, 1.0f);
        p.Seed = Range(0.0f, 1.0f);
        m_Particles.push_back(p);
    }
    for (int i = 0; i < chips && room(); ++i) {
        Particle p;
        p.Type = Particle::Kind::Chip;
        p.Pos = at;
        p.Vel = Scatter(bounce, 40.0f) * Range(1.8f, 4.5f);
        p.Color = chip * Range(0.8f, 1.15f);
        p.Life = Range(0.6f, 1.2f);
        p.Size = p.EndSize = Range(0.006f, 0.014f) * (s == ImpactSurface::Metal ? 0.6f : 1.0f);
        p.PlanePoint = hit.Point;
        p.PlaneNormal = n;
        p.Seed = Range(0.0f, 1.0f);
        p.Rot = Range(0.0f, 6.2831853f);
        p.Spin = Range(-20.0f, 20.0f);
        m_Particles.push_back(p);
    }
    for (int i = 0; i < sparks && room(); ++i) {
        Particle p;
        p.Type = Particle::Kind::Spark;
        p.Pos = at;
        p.Vel = Scatter(bounce, 50.0f) * Range(3.5f, 8.0f);
        p.Color = glm::vec3(1.0f, 0.55f, 0.22f) * Range(5.0f, 9.0f);
        p.Life = Range(0.08f, 0.22f);
        p.Size = p.EndSize = 0.005f;
        m_Particles.push_back(p);
    }
}

void ShotImpacts::Update(float dt) {
    dt = std::clamp(dt, 0.0f, 0.1f);
    const glm::vec3 g(0.0f, -9.81f, 0.0f);
    for (Particle& p : m_Particles) {
        p.Age += dt;
        switch (p.Type) {
        case Particle::Kind::Dust:
            p.Vel = p.Vel * std::exp(-3.0f * dt) + glm::vec3(0.0f, 0.12f, 0.0f) * dt;
            p.Pos += p.Vel * dt;
            p.Rot += p.Spin * dt;
            break;
        case Particle::Kind::Chip:
            if (p.Resting) break;
            p.Vel = (p.Vel + g * dt) * std::exp(-0.6f * dt);
            p.Pos += p.Vel * dt;
            p.Rot += p.Spin * dt;
            // Back to the surface it left (below a floor, against a wall it falls past): it stops there.
            if (glm::dot(p.Pos - p.PlanePoint, p.PlaneNormal) < 0.0f && p.PlaneNormal.y > 0.5f) {
                p.Pos -= p.PlaneNormal * glm::dot(p.Pos - p.PlanePoint, p.PlaneNormal);
                p.Resting = true;
            }
            break;
        case Particle::Kind::Spark:
            p.Vel += g * dt;
            p.Pos += p.Vel * dt;
            break;
        }
    }
    m_Particles.erase(std::remove_if(m_Particles.begin(), m_Particles.end(), [](const Particle& p) { return p.Age >= p.Life; }),
                      m_Particles.end());
}

void ShotImpacts::Submit(FxSpriteRenderer& renderer) const {
    for (const Particle& p : m_Particles) {
        const float t = std::clamp(p.Age / p.Life, 0.0f, 1.0f);
        FxSpriteRenderer::Sprite s;
        s.Pos = p.Pos;
        s.Rot = p.Rot;
        s.Seed = p.Seed;
        switch (p.Type) {
        case Particle::Kind::Dust: {
            s.Shade = FxSpriteRenderer::Mode::LitSmoke;
            s.Size = p.Size + (p.EndSize - p.Size) * (1.0f - (1.0f - t) * (1.0f - t)); // grows fast, then slow
            const float fade = std::min(t / 0.08f, 1.0f) * (1.0f - t) * (1.0f - t);
            s.Color = glm::vec4(p.Color, p.Alpha * fade);
            s.Smoke = glm::vec4(1.4f, 3.0f, 0.5f, 0.7f);
            s.Age = p.Age;
            s.Evolution = 0.5f;
            break;
        }
        case Particle::Kind::Chip:
            s.Shade = FxSpriteRenderer::Mode::Chip;
            s.Size = p.Size;
            s.Color = glm::vec4(p.Color, t > 0.75f ? (1.0f - t) / 0.25f : 1.0f);
            break;
        case Particle::Kind::Spark: {
            s.Shade = FxSpriteRenderer::Mode::Additive;
            s.Size = p.Size;
            const float speed = glm::length(p.Vel);
            // A streak along its flight: about 12 ms of travel long.
            if (speed > 1e-3f) s.Axis = p.Vel / speed * std::max(1.0f, speed * 0.012f / p.Size);
            s.Color = glm::vec4(p.Color, 1.0f - t * t);
            break;
        }
        }
        if (s.Color.a <= 0.0f) continue;
        renderer.Add(s);
    }
}

void ShotImpacts::Clear(World& world) {
    if (m_World == &world && world.SceneLoads == m_SceneLoads)
        for (entt::entity e : m_Holes)
            if (world.Registry.valid(e)) world.DestroyEntityAndChildren(e);
    m_Holes.clear();
    m_HoleHead = 0;
    m_Memo = {};
    m_MemoNext = 0;
    m_Particles.clear();
    m_World = nullptr;
}
