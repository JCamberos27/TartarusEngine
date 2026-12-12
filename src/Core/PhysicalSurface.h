#pragma once
// What a surface is made of, physically: what a round leaves in it and throws off it (ShotImpacts and the impact table,
// project/assets/Effects/Impacts/impacts.json), and what anything else that cares about the material (footsteps, bullet
// penetration) reads. A material carries one (Material::Surface, "surface" in a .mat or a scene's embedded material);
// Default: not authored, so the impact code guesses from the names (ImpactSurfaceFromName) as it always did.
// Header-only: the core DLL exports nothing for it.
#include <cctype>
#include <cstdint>
#include <string>
#include <string_view>

enum class PhysicalSurface : std::uint8_t {
    Default = 0, // not authored
    Concrete,
    Bricks,
    Asphalt,
    Tiles,
    Plaster,  // drywall, plaster over lath
    Rock,     // stone, boulders, cliffs
    Wood,     // solid timber: furniture, planks, beams
    Plywood,  // thin board: plywood, particleboard, panelling
    Bark,     // a tree's trunk and branches
    Foliage,  // leaves, ferns, bushes: no hole, a few leaves knocked off
    Grass,    // grassy ground
    Dirt,     // forest floor, soil, gravel
    Mud,
    Sand,
    Metal,      // thick steel and iron: beams, posts, stoves
    SheetMetal, // thin: roofing, cabinets, car bodies, cans
    Glass,
    Water,
    Fabric,   // cloth, upholstery, mattresses, carpet
    Plastic,
    Flesh,
    Count
};

namespace PhysicalSurfaces {
inline constexpr const char* kNames[] = {"default", "concrete", "bricks", "asphalt", "tiles", "plaster", "rock", "wood",
                                         "plywood", "bark", "foliage", "grass", "dirt", "mud", "sand", "metal", "sheetmetal",
                                         "glass", "water", "fabric", "plastic", "flesh"};
static_assert(sizeof(kNames) / sizeof(kNames[0]) == (size_t)PhysicalSurface::Count, "one name per surface");

inline const char* Name(PhysicalSurface s) {
    const size_t i = (size_t)s;
    return i < (size_t)PhysicalSurface::Count ? kNames[i] : kNames[0];
}

// By name, case and spaces / underscores / dashes ignored ("Sheet Metal" = "sheetmetal"). False (`out` untouched) for
// a name that isn't one.
inline bool Parse(std::string_view name, PhysicalSurface& out) {
    std::string n;
    n.reserve(name.size());
    for (char c : name)
        if (c != ' ' && c != '_' && c != '-') n.push_back((char)std::tolower((unsigned char)c));
    for (size_t i = 0; i < (size_t)PhysicalSurface::Count; ++i)
        if (n == kNames[i]) {
            out = (PhysicalSurface)i;
            return true;
        }
    return false;
}
} // namespace PhysicalSurfaces
