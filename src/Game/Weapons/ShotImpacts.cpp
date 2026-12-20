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

std::vector<std::string> ShotImpacts::Warm() {
    if (PollTable) m_Table.Poll();
    std::vector<std::string> decals;
    for (int s = 0; s < (int)PhysicalSurface::Count; ++s)
        for (const std::string& d : m_Table.Look((PhysicalSurface)s).Decals)
            if (std::find(decals.begin(), decals.end(), d) == decals.end()) decals.push_back(d);
    if (MakeHoles && !m_MapsTried && std::find(decals.begin(), decals.end(), kHoleDecal) != decals.end()) {
        m_MapsTried = true;
        std::string why;
        m_MapsOk = HoleMaps::Ensure(&why);
        if (!m_MapsOk) Log::Warn("[Impacts] no procedural bullet holes: " + why);
    }
    return decals;
}

void ShotImpacts::Forget(World& world) {
    m_Holes.clear();
    m_HoleHead = 0;
    m_Blank = 0;
    m_Surfaces.Clear();
    m_Particles.clear();
    m_World = &world;
    m_SceneLoads = world.SceneLoads;
}

void ShotImpacts::Reserve(World& world) {
    if (m_World != &world || world.SceneLoads != m_SceneLoads) Forget(world);
    if (!MakeHoles || !m_Holes.empty()) return;
    m_Holes.reserve((std::size_t)kMaxHoles);
    for (int i = 0; i < kMaxHoles; ++i) {
        const entt::entity e = world.CreateEmptyEntity(glm::vec3(0.0f), glm::vec3(0.0f), glm::vec3(1.0f), "Bullet Hole (runtime)");
        world.Registry.emplace<DecalComponent>(e); // no .decal named: drawn by nothing until a hit fills it in
        world.Registry.emplace<HiddenInSceneTag>(e);
        world.Registry.emplace<SceneLockedTag>(e);
        m_Holes.push_back(e);
    }
    m_HoleHead = 0;
    m_Blank = kMaxHoles;
}

void ShotImpacts::Hit(World& world, const WeaponHit& hit) {
    if (m_World != &world || world.SceneLoads != m_SceneLoads) Forget(world); // another Play, or the world reloaded
    if (!(glm::length(hit.Normal) > 0.5f)) return;
    if (m_Particles.capacity() < (std::size_t)kMaxParticles) m_Particles.reserve((std::size_t)kMaxParticles);
    if (PollTable) m_Table.Poll();
    m_LastSurface = m_Table.Resolve(m_Surfaces.At(world, hit.Entity, hit.Point, hit.Dir));
    const ImpactLook& look = m_Table.Look(m_LastSurface);
    if (MakeHoles) AddHole(world, hit, look);
    Burst(hit, look);
}

void ShotImpacts::AddHole(World& world, const WeaponHit& hit, const ImpactLook& look) {
    if (look.Decals.empty() || !(hit.HoleRadius > 0.0f)) return;
    const std::string& decal = look.Decals[look.Decals.size() == 1 ? 0 : (std::size_t)(m_Rng() % look.Decals.size())];
    if (decal == kHoleDecal) { // the procedural hole's maps are made on this machine, once
        if (!m_MapsTried) {
            m_MapsTried = true;
            std::string why;
            m_MapsOk = HoleMaps::Ensure(&why);
            if (!m_MapsOk) Log::Warn("[Impacts] no procedural bullet holes: " + why);
        }
        if (!m_MapsOk) return;
    }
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
    // The surface's size for the reference round, a little wider for a bigger one: by the fourth root of the calibre
    // (a 9 mm or a .38 ~13% wider than the 5.45, a 00 buck pellet ~12%). The crater in a hard surface is the energy's
    // more than the bore's, and a pistol round brings less of it, so the mark grows far slower than the hole.
    const float calibre = std::clamp(std::sqrt(std::sqrt(hit.HoleRadius / ImpactTable::RefHoleRadius)), 0.7f, 1.6f);
    const float span = Range(look.DecalSize) * calibre;
    const glm::vec3 size(span, span, look.Depth);
    const int seed = (int)(m_Rng() & 0x7fffffff);
    // On a body that moves, it rides it and marks only it; on the world, it never marks a character walking through.
    const auto struck = static_cast<entt::entity>(hit.Entity);
    const RigidbodyComponent* rb = hit.Entity != 0xFFFFFFFFu && world.Registry.valid(struck)
                                       ? world.Registry.try_get<RigidbodyComponent>(struck) : nullptr;
    const bool moving = rb && !rb->IsKinematic;
    const auto fill = [&](DecalComponent& d) {
        d.AssetPath = decal;
        d.Size = size;
        d.Seed = seed;
        d.Frame = -1; // a cell of the atlas from the seed
        d.Tint = look.DecalTint;
        d.SortOrder = look.SortOrder;
        d.AffectStatic = !moving;
        d.AffectDynamic = moving;
    };
    if (reuse) {
        // Off the body it rode (if any), then onto the new spot: the same entity, the same decal component.
        const auto* h = world.Registry.try_get<HierarchyComponent>(e);
        if (h && h->Parent != entt::null) world.SetParent(e, entt::null);
        world.SetWorldPose(e, hit.Point, q);
        world.Registry.patch<DecalComponent>(e, fill);
    } else {
        e = world.CreateEmptyEntity(hit.Point, glm::vec3(0.0f), glm::vec3(1.0f), "Bullet Hole (runtime)");
        world.SetWorldPose(e, hit.Point, q);
        DecalComponent d;
        fill(d);
        world.Registry.emplace<DecalComponent>(e, d);
        world.Registry.emplace<HiddenInSceneTag>(e);
        world.Registry.emplace<SceneLockedTag>(e);
    }
    if (moving) world.SetParent(e, struck);
    if (full) {
        m_Holes[m_HoleHead] = e;
        m_HoleHead = (m_HoleHead + 1) % m_Holes.size();
        if (m_Blank > 0) --m_Blank;
    } else {
        m_Holes.push_back(e);
    }
}

void ShotImpacts::Burst(const WeaponHit& hit, const ImpactLook& look) {
    const glm::vec3 n = glm::normalize(hit.Normal);
    const glm::vec3 in = glm::length(hit.Dir) > 0.5f ? glm::normalize(hit.Dir) : -n;
    const glm::vec3 bounce = glm::normalize(glm::reflect(in, n) + n * 0.6f); // off the surface, leaning the round's way out
    // A shotgun's pellets each make a smaller burst (about the whole round's together).
    const float share = 1.0f / std::sqrt((float)std::max(1, hit.Pellets));
    const int chips = look.Chips > 0 ? std::max(1, (int)std::lround(look.Chips * share)) : 0;
    const int sparks = (int)std::lround(look.Sparks * share);
    const int puffs = look.DustCount > 0 ? std::max(1, (int)std::lround(look.DustCount * std::max(share, 0.5f))) : 0;
    auto room = [&] { return (int)m_Particles.size() < kMaxParticles; };
    const glm::vec3 at = hit.Point + n * 0.004f;
    // The dust: soft lit puffs, out of the surface and slowing, then drifting (up, or settling for heavy dust).
    for (int i = 0; i < puffs && look.DustAlpha > 0.0f && room(); ++i) {
        Particle p;
        p.Type = Particle::Kind::Dust;
        p.Pos = at;
        p.Vel = Scatter(i == 0 ? n : bounce, 25.0f + 10.0f * (float)i) * Range(look.DustSpeed);
        p.Color = look.DustColor * Range(0.92f, 1.06f);
        p.Life = Range(look.DustLife);
        p.Size = look.DustSize * 0.3f * std::max(share, 0.5f);
        p.EndSize = look.DustSize * std::max(share, 0.5f) * Range(0.85f, 1.15f);
        p.Alpha = look.DustAlpha;
        p.Rise = look.DustRise;
        p.Rot = Range(0.0f, 6.2831853f);
        p.Spin = Range(-1.0f, 1.0f);
        p.Seed = Range(0.0f, 1.0f);
        m_Particles.push_back(p);
    }
    for (int i = 0; i < chips && room(); ++i) {
        Particle p;
        p.Type = Particle::Kind::Chip;
        p.Pos = at;
        p.Vel = Scatter(bounce, look.ChipSpread) * Range(look.ChipSpeed);
        p.Color = look.ChipColor * Range(0.8f, 1.15f);
        p.Life = Range(look.ChipLife);
        p.Size = p.EndSize = Range(look.ChipSize);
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
        p.Vel = Scatter(bounce, 50.0f) * Range(look.SparkSpeed);
        p.Color = look.SparkColor * look.SparkIntensity * Range(0.7f, 1.3f);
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
            p.Vel = p.Vel * std::exp(-3.0f * dt) + glm::vec3(0.0f, p.Rise, 0.0f) * dt;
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
    m_Blank = 0;
    m_Surfaces.Clear();
    m_Particles.clear();
    m_World = nullptr;
}
