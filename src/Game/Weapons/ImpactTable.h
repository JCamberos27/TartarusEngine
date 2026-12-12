#pragma once
// What a round leaves in each physical surface and throws off it (an .impacts file: project/assets/Effects/Impacts/
// Bullets.impacts). Per surface (Core/PhysicalSurface.h):
//   - decals: the .decal assets of its holes (one is picked per hit; an atlas's cell from the hole's seed), their width
//     in metres (a random size in the range, scaled with the round's calibre), how deep the box projects, and a tint;
//     none: the round leaves no mark (foliage, water, flesh).
//   - the burst: a puff of the surface's dust, chips of it flying off and settling, and sparks (metal, stone), each
//     with its count, colour, sizes, speeds and lives; a splash is a dust puff with the surface's water colour.
// A surface without an entry uses its "fallback" (another surface), then Concrete. Load is forgiving (a wrong value
// keeps its default with a warning) and the file is re-read when it changes on disk, so it can be tuned in Play.
#include "Core/PhysicalSurface.h"

#include <glm/glm.hpp>

#include <array>
#include <cstdint>
#include <string>
#include <vector>

struct ImpactLook {
    // Holes.
    std::vector<std::string> Decals; // project-relative .decal paths; empty: no hole
    glm::vec2 DecalSize{0.045f, 0.06f}; // m, the decal's (whole atlas cell's) width for a round of RefHoleRadius
    float Depth = 0.04f;               // m the box projects either side of the surface
    glm::vec3 DecalTint{1.0f};
    int SortOrder = 50;
    // The dust.
    glm::vec3 DustColor{0.55f, 0.53f, 0.50f};
    float DustSize = 0.26f, DustAlpha = 0.85f;
    glm::vec2 DustLife{0.7f, 1.1f}, DustSpeed{0.5f, 0.9f};
    int DustCount = 1;
    float DustRise = 0.12f; // m/s^2 up (heavy dust settles: negative)
    // Chips.
    int Chips = 6;
    glm::vec3 ChipColor{0.36f, 0.35f, 0.33f};
    glm::vec2 ChipSize{0.006f, 0.014f}, ChipSpeed{1.8f, 4.5f}, ChipLife{0.6f, 1.2f};
    float ChipSpread = 40.0f; // degrees about the bounce
    // Sparks.
    int Sparks = 0;
    glm::vec2 SparkSpeed{3.5f, 8.0f};
    glm::vec3 SparkColor{1.0f, 0.55f, 0.22f};
    float SparkIntensity = 7.0f;
};

class ImpactTable {
public:
    static constexpr const char* kDefaultFile = "assets/Effects/Impacts/Bullets.impacts";
    // The calibre the decal sizes are for (a 5.45 mm round's hole radius): a bigger round's hole is wider by the root.
    static constexpr float RefHoleRadius = 0.0027f;

    ImpactTable(); // the built-in looks (the old table's), every surface filled
    // Reads `path` (absolute). False (the table unchanged) when it can't be read or isn't JSON; warnings in `errors`.
    bool Load(const std::string& path, std::string* errors = nullptr);
    bool FromJsonString(const std::string& text, std::string* errors = nullptr);
    // The project file, re-read when it changed on disk (checked at most once a second). Call before a lookup.
    void Poll();

    const ImpactLook& Look(PhysicalSurface s) const;
    // The surface a lookup lands on: itself when it has an entry, else its fallback chain, else Concrete.
    PhysicalSurface Resolve(PhysicalSurface s) const;
    bool Has(PhysicalSurface s) const { return m_Has[(size_t)s]; }
    int Version() const { return m_Version; } // bumped by every successful load

private:
    std::array<ImpactLook, (size_t)PhysicalSurface::Count> m_Looks{};
    std::array<bool, (size_t)PhysicalSurface::Count> m_Has{};
    std::array<PhysicalSurface, (size_t)PhysicalSurface::Count> m_Fallback{};
    std::string m_Path;
    std::int64_t m_Stamp = -1;
    double m_NextPoll = 0.0;
    int m_Version = 0;
};
