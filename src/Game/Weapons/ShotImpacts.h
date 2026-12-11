#pragma once
// What a round leaves where it strikes. PlayFrame hands it the guns' hits (FirstPersonWeapon::TakeHits):
//   - a hole: a runtime decal entity (hidden from the Scene view, never saved) of the old procedural hole (a ragged dark
//     bore with a soot ring and a lip in the normal map; four variants in a 2x2 atlas), the round's HoleRadius across 5
//     radii; on a dynamic body it is parented to the body and goes where it goes. The oldest go past kMaxHoles.
//   - a burst: chips of the surface flying off and falling, a puff of its dust, and off hard surfaces (metal most) a few
//     sparks, as FxSpriteRenderer sprites (the chips and dust lit like the muzzle smoke, the sparks additive streaks).
// The surface comes from the struck entity's tag, name, model and materials' names (the old surface table).
#include "FirstPersonWeapon.h"

#include <entt/entt.hpp>
#include <glm/glm.hpp>

#include <cstdint>
#include <array>
#include <random>
#include <string>
#include <vector>

class FxSpriteRenderer;
class World;

enum class ImpactSurface { Concrete, Metal, Wood, Dirt, Rock, Glass };
const char* ImpactSurfaceName(ImpactSurface s);
// A lowercase keyword match on `name` (the old table: metal, steel, iron, ...; Concrete when nothing matches).
ImpactSurface ImpactSurfaceFromName(const std::string& name);
ImpactSurface ImpactSurfaceOf(const World& world, std::uint32_t entity);

namespace HoleMaps {
// The procedural hole as the old engine made it: four cells of `cell` pixels in a 2x2 atlas. Albedo RGBA (sRGB soot,
// alpha the cover), Normal RGBA (tangent-space, the lip round the bore).
void Bake(int cell, std::vector<std::uint8_t>& albedo, std::vector<std::uint8_t>& normal);
// The project-relative paths DA_BulletHole.decal names (Library/DecalMaps: git-ignored, made per machine).
extern const char* const kAlbedo;
extern const char* const kNormal;
// Writes them (512 square) when missing. True when they are there.
bool Ensure(std::string* error = nullptr);
} // namespace HoleMaps

class ShotImpacts {
public:
    static constexpr int kMaxHoles = 128;
    static constexpr int kMaxParticles = 512;
    static constexpr const char* kHoleDecal = "assets/Decals/Runtime/DA_BulletHole.decal";
    static constexpr float kHoleSpan = 5.0f;   // the decal's width in hole radii (the bore is the inner fifth)
    static constexpr float kHoleDepth = 0.03f; // m: how far the box projects either side of the surface

    // One round (or pellet) striking something.
    void Hit(World& world, const WeaponHit& hit);
    void Update(float dt);
    void Submit(FxSpriteRenderer& renderer) const;
    // Play is over (or the world reloaded): the holes go, the burst with them.
    void Clear(World& world);

    int Holes() const { return (int)m_Holes.size(); }
    int Live() const { return (int)m_Particles.size(); }
    ImpactSurface LastSurface() const { return m_LastSurface; }
    void Seed(unsigned seed) { m_Rng.seed(seed); }
    bool MakeHoles = true; // tests: the burst alone
    // Tests: the hole's maps are taken as written (no file is touched), so the pool of hole entities can be exercised anywhere.
    void MapsReady() { m_MapsTried = m_MapsOk = true; }

private:
    struct Particle {
        enum class Kind { Chip, Dust, Spark } Type = Kind::Chip;
        glm::vec3 Pos{0.0f}, Vel{0.0f};
        glm::vec3 Color{1.0f};
        glm::vec3 PlanePoint{0.0f}, PlaneNormal{0.0f, 1.0f, 0.0f}; // a chip comes to rest on the surface it left
        float Age = 0.0f, Life = 0.5f, Size = 0.01f, EndSize = 0.01f, Rot = 0.0f, Spin = 0.0f, Seed = 0.0f;
        float Alpha = 1.0f;
        bool Resting = false;
    };
    void AddHole(World& world, const WeaponHit& hit);
    ImpactSurface SurfaceOf(const World& world, std::uint32_t entity);
    void Burst(const WeaponHit& hit, ImpactSurface surface);
    float Range(float lo, float hi);
    glm::vec3 Scatter(const glm::vec3& axis, float halfAngleDegrees);

    // The holes: entities made as the pool fills (up to kMaxHoles), then the oldest is moved to each new hit in place
    // (a ring: m_HoleHead is the oldest). Nothing is created or destroyed per shot once it is full.
    std::vector<entt::entity> m_Holes;
    std::size_t m_HoleHead = 0;
    // The surface of the last few things struck (the name scan builds strings: once per thing, not per round).
    struct SurfaceMemo {
        std::uint32_t Entity = 0xFFFFFFFFu;
        ImpactSurface Surface = ImpactSurface::Concrete;
    };
    std::array<SurfaceMemo, 16> m_Memo{};
    std::size_t m_MemoNext = 0;
    std::vector<Particle> m_Particles;
    std::mt19937 m_Rng{0x1d9ac7};
    const World* m_World = nullptr;
    std::uint64_t m_SceneLoads = 0;
    ImpactSurface m_LastSurface = ImpactSurface::Concrete;
    bool m_MapsTried = false, m_MapsOk = false;
};
