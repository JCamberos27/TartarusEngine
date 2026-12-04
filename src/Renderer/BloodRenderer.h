#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <glm/glm.hpp>

#include "DecalTextureArrays.h"
#include "GeneratedDecalMaps.h"

struct DecalAsset;
struct RuntimeDecal;

// The bullet holes' look (the game side, Game/BulletHoles, emits them): each hole is a clustered decal, a
// RuntimeDecal with the DA_BulletHole response and maps made once into Library/DecalMaps by GeneratedDecalMaps,
// handed to the DecalSystem, which draws it in the model shader with every other decal (docs/DECALS.md,
// "Runtime decals"). BeginFrame starts the DecalSystem's runtime frame.
class BloodRenderer {
public:
    static BloodRenderer& Get(); // deliberately leaked (GL objects outlive static destruction otherwise)

    void BeginFrame();

    // The unit box of a decal (+Y out of the surface, image top at -Z) as a decal box (+Z out, image top at +Y).
    static glm::mat4 DecalBox(const glm::mat4& model, bool mirror);
    // A bullet hole's maps and response: a Knife hole (`knife` >= 0) or the procedural one. False while the maps are made.
    bool HoleLook(int knife, RuntimeDecal& r);
    // The maps of a Knife entry in a mode (null while they're made, or unknown).
    const DecalTextureArrays::Source* KnifeMaps(int knife, DecalBake::KnifeMode mode);
    // Where the response comes from (project-relative .decal).
    static constexpr const char* kHoleDecal = "assets/Decals/Runtime/DA_BulletHole.decal";

private:
    BloodRenderer() = default;

    // The maps once they're made (GeneratedDecalMaps keeps them for good): looked up by (entry, mode) instead of
    // building a key string and a job per hole per frame.
    std::unordered_map<int, const DecalTextureArrays::Source*> m_KnifeSrc;
    std::unordered_map<int, std::string> m_KnifeKeys;
    const DecalTextureArrays::Source* m_ProceduralHoleSrc = nullptr;
    // DA_BulletHole, re-fetched when the DecalSystem re-reads a .decal (AssetGeneration).
    std::shared_ptr<DecalAsset> m_HoleAsset;
    std::uint32_t m_AssetGen = 0;
    const void* m_AssetSystem = nullptr;
    void FetchAssets();
};
