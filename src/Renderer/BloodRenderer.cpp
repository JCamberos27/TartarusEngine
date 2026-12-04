#include "BloodRenderer.h"

#include "DecalAsset.h"
#include "DecalSystem.h"
#include "KnifeFxLibrary.h"
#include "gl.h"

#include <algorithm>
#include <vector>

BloodRenderer& BloodRenderer::Get() {
    static BloodRenderer* r = new BloodRenderer();
    return *r;
}

void BloodRenderer::BeginFrame() {
    // The holes are the DecalSystem's runtime decals: a game frame starts their list over
    // (PlaySession::Stop's BeginFrame clears them out of the editor too).
    if (DecalSystem* ds = DecalSystem::Current()) ds->BeginRuntimeFrame();
}

// Each hole is a clustered decal (DecalSystem's runtime list). The maps are made once into Library/DecalMaps: a Knife
// entry from its layer of the library's arrays (read back), the procedural hole from WeaponFx's formula
// (GeneratedDecalMaps.h, DecalBake). The response (fades, channels, roughness) comes from DA_BulletHole.decal.

namespace {
// Bump when what makes the maps changes (the files under Library/DecalMaps are then made again).
constexpr const char* kMapsVersion = "v3";
constexpr int kHoleSort = 101; // over the authored decals

const char* ModeName(DecalBake::KnifeMode m) {
    return m == DecalBake::KnifeMode::Hole ? "hole" : m == DecalBake::KnifeMode::BloodAlbedo ? "albedo" : "mask";
}
} // namespace

const DecalTextureArrays::Source* BloodRenderer::KnifeMaps(int knife, DecalBake::KnifeMode mode) {
    const KnifeFxLibrary& lib = KnifeFxLibrary::Get();
    const KnifeFxLibrary::Entry* k = lib.At(knife);
    if (!k || k->Lib == KnifeFxImport::Library::Sprite) return nullptr;
    const unsigned color = lib.ColorArray(k->Lib), normal = lib.NormalArray(k->Lib);
    if (!color) return nullptr;
    const int size = KnifeFxImport::LibraryLayerSize(k->Lib);
    if (size <= 0 || !glGetTextureSubImage) return nullptr;
    const int tier = std::min(size, 2048);
    const int cacheKey = knife * 4 + (int)mode;
    if (const auto it = m_KnifeSrc.find(cacheKey); it != m_KnifeSrc.end() && it->second) return it->second;
    std::string& key = m_KnifeKeys[cacheKey];
    if (key.empty()) key = "knife_" + k->Name + "_" + ModeName(mode) + "_" + kMapsVersion;
    return m_KnifeSrc[cacheKey] = GeneratedDecalMaps::Get().Find(key, tier, [&, k, color, normal, size, mode]() -> GeneratedDecalMaps::Job {
        // Read the entry's layers back on this (the GL) thread; the worker re-packs them.
        auto rgba = std::make_shared<std::vector<uint8_t>>((size_t)size * size * 4);
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glGetTextureSubImage(color, 0, 0, 0, k->ColorLayer, size, size, 1, GL_RGBA, GL_UNSIGNED_BYTE, (GLsizei)rgba->size(), rgba->data());
        std::shared_ptr<std::vector<uint8_t>> rg;
        if (normal && k->NormalLayer >= 0) {
            rg = std::make_shared<std::vector<uint8_t>>((size_t)size * size * 2);
            glGetTextureSubImage(normal, 0, 0, 0, k->NormalLayer, size, size, 1, GL_RG, GL_UNSIGNED_BYTE, (GLsizei)rg->size(), rg->data());
        }
        glPixelStorei(GL_PACK_ALIGNMENT, 4);
        const int cols = k->Cols, rows = k->Rows;
        return [rgba, rg, size, cols, rows, mode]() {
            return DecalBake::KnifeLayer(rgba->data(), rg ? rg->data() : nullptr, size, cols, rows, mode);
        };
    });
}

glm::mat4 BloodRenderer::DecalBox(const glm::mat4& model, bool mirror) {
    // The blood box: x the image's right, +y out of the surface, the image's top at -z (Unity's decal uv).
    glm::mat4 m(1.0f);
    m[0] = mirror ? -model[0] : model[0];
    m[1] = -model[2];
    m[2] = model[1];
    m[3] = model[3];
    return m;
}

void BloodRenderer::FetchAssets() {
    DecalSystem* ds = DecalSystem::Current();
    if (!ds || (ds == m_AssetSystem && ds->AssetGeneration() == m_AssetGen && m_HoleAsset)) return;
    m_AssetSystem = ds;
    m_AssetGen = ds->AssetGeneration();
    m_HoleAsset = ds->GetAsset(kHoleDecal);
}
bool BloodRenderer::HoleLook(int knife, RuntimeDecal& r) {
    DecalSystem* ds = DecalSystem::Current();
    if (!ds) return false;
    FetchAssets();
    const std::shared_ptr<DecalAsset>& a = m_HoleAsset;
    const KnifeFxLibrary::Entry* k = KnifeFxLibrary::Get().At(knife);
    const DecalTextureArrays::Source* src = nullptr;
    if (k) {
        src = KnifeMaps(knife, DecalBake::KnifeMode::Hole);
        r.Cols = k->Cols;
        r.Rows = k->Rows;
        r.Roughness = 1.0f - k->Smoothness;
    } else {
        if (!m_ProceduralHoleSrc)
            m_ProceduralHoleSrc = GeneratedDecalMaps::Get().Find(std::string("hole_procedural_") + kMapsVersion, 512, []() -> GeneratedDecalMaps::Job {
                return [] { return DecalBake::ProceduralHole(256); };
            });
        src = m_ProceduralHoleSrc;
        r.Cols = r.Rows = 2;
        r.Roughness = a && !a->Missing ? a->Roughness : 0.9f;
    }
    if (!src) return false;
    r.Maps = src;
    r.Tint = glm::vec3(1.0f);
    const bool asset = a && !a->Missing;
    r.AlbedoOp = asset ? a->AlbedoOp : 1.0f;
    r.NormalOp = asset ? a->NormalOp : 1.0f;
    r.RoughnessOp = asset ? a->RoughnessOp : 1.0f;
    r.AngleFadeStart = asset ? a->AngleFadeStart : 0.3f;
    r.AngleFadeEnd = asset ? a->AngleFadeEnd : 0.1f;
    r.EdgeFade = asset ? a->EdgeFade : 0.05f;
    r.AffectStatic = r.AffectDynamic = true; // the hole goes with whatever it is in (BulletHoleList keeps it in that entity's space)
    r.SortOrder = kHoleSort;
    return true;
}
