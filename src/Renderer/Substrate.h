#pragma once
#include <glm/glm.hpp>
#include <cstddef>
#include <cstdint>
#include <string>

// A substrate (docs/DECALS.md, "Substrate"): the PBR material under the paint, shown where a peel
// mask says the paint is missing - by a peeling-paint decal, and by a material's Grunge map. Its
// maps go into the decal texture arrays (one slot: albedo, normal, and roughness + AO packed into
// the surface map), so they count against the decal texture budget. Sampled in world space on the
// receiver's dominant axis, so overlapping decals and the Grunge reveal show one continuous wall.
//
// JSON (a .substrate preset file, and a .decal's / material's "substrate" block; SubstrateJson.h):
//   { "albedo": "...", "normal": "", "roughness": "", "ao": "", "tiling": 1.5, "tint": [1, 1, 1],
//     "strength": 1, "roughnessRange": [0, 1], "mirror": false, "crop": [0, 0, 1, 1], "detail": 0 }
// A block can instead name a preset - "substrate": {"preset": "assets/.../SB_Wall_Concrete.substrate"}
// (or just the path as a string) - with any keys beside it overriding the preset's values.
struct SubstrateDesc {
    std::string Preset;                        // the .substrate this came from ("" = inline)
    std::string Albedo, Normal, Roughness, AO; // project-relative (or absolute); no Albedo = no substrate
    float Tiling = 1.5f;                       // metres per repeat
    glm::vec3 Tint{1.0f};
    float Strength = 1.0f;                     // 0..1: how much of the substrate replaces the paint's look
    glm::vec2 RoughRange{0.0f, 1.0f};          // the roughness map (white without one) remapped to [min, max]
    bool Mirror = false;                       // mirrored repeat (a sheet that doesn't tile on its own)
    glm::vec4 Crop{0.0f, 0.0f, 1.0f, 1.0f};    // the image rect that repeats: x0, y0, x1, y1, v down
    // 0..2: pits and pores derived from the albedo's fine luminance detail at load, added to the
    // normal map and multiplied into the AO (for sets whose normal / AO are flat). 0 = off.
    float Detail = 0.0f;

    bool Enabled() const { return !Albedo.empty() && Strength > 0.0f; }

    // Identity for the substrate table without building a string (the per-frame lookups): a 64-bit hash of the
    // maps and every value the GPU record carries (Preset left out), and a field-by-field comparison.
    std::uint64_t Hash() const {
        std::uint64_t h = 1469598103934665603ull;
        auto bytes = [&h](const void* p, std::size_t n) {
            const unsigned char* c = static_cast<const unsigned char*>(p);
            for (std::size_t i = 0; i < n; ++i) h = (h ^ c[i]) * 1099511628211ull;
        };
        for (const std::string* s : {&Albedo, &Normal, &Roughness, &AO}) {
            bytes(s->data(), s->size());
            h = (h ^ 0x7Cu) * 1099511628211ull; // '|'
        }
        const float v[13] = {Tiling, Tint.r, Tint.g, Tint.b, Strength, RoughRange.x, RoughRange.y, Crop.x, Crop.y, Crop.z, Crop.w,
                             Detail, Mirror ? 1.0f : 0.0f};
        bytes(v, sizeof v);
        return h ^ (h >> 29);
    }
    bool SameAs(const SubstrateDesc& o) const {
        return Tiling == o.Tiling && Tint == o.Tint && Strength == o.Strength && RoughRange == o.RoughRange && Mirror == o.Mirror &&
               Crop == o.Crop && Detail == o.Detail && Albedo == o.Albedo && Normal == o.Normal && Roughness == o.Roughness &&
               AO == o.AO;
    }
    bool operator==(const SubstrateDesc& o) const { return SameAs(o); }
    bool operator!=(const SubstrateDesc& o) const { return !SameAs(o); }
};

namespace SubstratePresets {
// The .substrate preset at this project-relative (or absolute) path, read once and cached; an empty
// desc (no albedo) when it's missing or broken. Preset is set to `path`. SubstrateJson.h.
SubstrateDesc Get(const std::string& path);
void ClearCache();
} // namespace SubstratePresets

// The decal texture-array layer a material's substrate draws from (uMaterialSubstrate), resolved by the scene's
// DecalSystem, which registers itself here: model drawing sits below the decal system and can't call it directly.
namespace SubstrateResolver {
using Fn = int (*)(const SubstrateDesc& desc);
void Set(Fn fn);
// 0 (no substrate) when nothing is registered or the material has none.
int MaterialSubstrate(const SubstrateDesc& desc);
} // namespace SubstrateResolver
