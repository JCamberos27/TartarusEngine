#pragma once
// What a round leaves where it strikes. PlayFrame hands it the guns' hits (FirstPersonWeapon::TakeHits):
//   - what it struck is made of (SurfaceQuery: the material's authored surface at the point, else a guess from the names),
//     and the impact table (ImpactTable, Bullets.impacts) says what that surface shows;
//   - a hole: a runtime decal entity (hidden from the Scene view, never saved) of one of the surface's decals, sized to
//     the round's calibre; on a dynamic body it is parented to the body and goes where it goes. The oldest go past
//     kMaxHoles (the entities are pooled: nothing is created or destroyed per shot once the pool is full);
//   - a burst: chips of the surface flying off and settling, puffs of its dust, and off hard surfaces a few sparks, as
//     FxSpriteRenderer sprites (the chips and dust lit like the muzzle smoke, the sparks additive streaks).
#include "FirstPersonWeapon.h"
#include "ImpactTable.h"
#include "Game/SurfaceQuery.h"

#include <entt/entt.hpp>
#include <glm/glm.hpp>

#include <cstdint>
#include <array>
#include <random>
#include <string>
#include <vector>

class FxSpriteRenderer;
class World;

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
    static constexpr const char* kHoleDecal = "assets/Decals/Runtime/DA_BulletHole.decal"; // the procedural hole

    // One round (or pellet) striking something.
    void Hit(World& world, const WeaponHit& hit);
    // Ahead of the first hit (Play's start): the table read, the procedural hole's maps made if they are missing, and
    // every .decal the table can put down returned (project-relative), for the decal system to load before a round
    // lands. Otherwise the first hit did all of it in the frame it struck.
    std::vector<std::string> Warm();
    // The kMaxHoles hole entities made now (Play's start), blank (no decal) until a hit takes one: in a big scene each
    // entity made in the frame a round lands costs a few ms (the editor's hierarchy, the transform cache and the
    // renderer's lists each take it in), a shotgun's pellets several at once.
    void Reserve(World& world);
    void Update(float dt);
    void Submit(FxSpriteRenderer& renderer) const;
    // Play is over (or the world reloaded): the holes go, the burst with them.
    void Clear(World& world);

    int Holes() const { return (int)m_Holes.size() - m_Blank; }
    int Live() const { return (int)m_Particles.size(); }
    // The surface the last round struck, as the table resolved it (a surface without an entry falls back).
    PhysicalSurface LastSurface() const { return m_LastSurface; }
    void Seed(unsigned seed) { m_Rng.seed(seed); }
    bool MakeHoles = true; // tests: the burst alone
    // Tests: the procedural hole's maps are taken as written (no file is touched), so the pool can be exercised anywhere.
    void MapsReady() { m_MapsTried = m_MapsOk = true; }
    // The looks per surface (the project's Bullets.impacts, re-read when it changes). Tests may set their own.
    ImpactTable& Table() { return m_Table; }
    // Tests: the table as set, never re-read from the project's file.
    bool PollTable = true;

private:
    struct Particle {
        enum class Kind { Chip, Dust, Spark } Type = Kind::Chip;
        glm::vec3 Pos{0.0f}, Vel{0.0f};
        glm::vec3 Color{1.0f};
        glm::vec3 PlanePoint{0.0f}, PlaneNormal{0.0f, 1.0f, 0.0f}; // a chip comes to rest on the surface it left
        float Age = 0.0f, Life = 0.5f, Size = 0.01f, EndSize = 0.01f, Rot = 0.0f, Spin = 0.0f, Seed = 0.0f;
        float Alpha = 1.0f, Rise = 0.12f;
        bool Resting = false;
    };
    void AddHole(World& world, const WeaponHit& hit, const ImpactLook& look);
    void Burst(const WeaponHit& hit, const ImpactLook& look);
    float Range(float lo, float hi);
    float Range(const glm::vec2& r) { return Range(r.x, r.y); }
    glm::vec3 Scatter(const glm::vec3& axis, float halfAngleDegrees);

    // The holes: entities made as the pool fills (up to kMaxHoles), then the oldest is moved to each new hit in place
    // (a ring: m_HoleHead is the oldest).
    std::vector<entt::entity> m_Holes;
    std::size_t m_HoleHead = 0;
    int m_Blank = 0; // the ring's reserved entities no hit has taken yet (from m_HoleHead on)
    void Forget(World& world); // another Play or a reloaded world: the old entities are gone
    SurfaceCache m_Surfaces;
    ImpactTable m_Table;
    std::vector<Particle> m_Particles;
    std::mt19937 m_Rng{0x1d9ac7};
    const World* m_World = nullptr;
    std::uint64_t m_SceneLoads = 0;
    PhysicalSurface m_LastSurface = PhysicalSurface::Concrete;
    bool m_MapsTried = false, m_MapsOk = false;
};
