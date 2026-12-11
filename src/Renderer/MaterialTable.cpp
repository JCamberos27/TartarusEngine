#include "MaterialTable.h"

#include "Bindless.h"
#include "Core/Env.h"
#include "DefaultTextures.h"
#include "Log.h"
#include "Material.h"
#include "MaterialAsset.h"
#include "ShaderLibrary.h"
#include "Substrate.h"
#include "Texture.h"
#include "gl.h"

#include <algorithm>
#include <cstdlib>
#include <unordered_map>
#include <vector>

namespace MaterialTable {
namespace {
// MaterialTable.glsl's MaterialRecord (std140: eight 16-byte rows, an array stride of 128).
struct Record {
    float A[4]; // base colour, metallic
    float B[4]; // emission (x strength), roughness
    float C[4]; // UV tiling, UV offset
    float D[4]; // detail tiling, normal strength, parallax scale
    float E[4]; // triplanar scale, triplanar breakup, alpha cutoff, translucency (foliage only)
    float F[4]; // wind strength, frequency, flutter, height
    float G[4]; // grunge strength, grunge scale, -, -
    std::uint32_t Flags[4]; // x: the flag bits; y: the substrate's row + 1
};
static_assert(sizeof(Record) == 128, "MaterialTable.glsl's MaterialRecord is 128 bytes");

// The maps (bindless): MaterialTable.glsl's MATERIAL_TEX_(i) order, one 64-bit handle each, 12 slots (96 bytes) a
// record at binding 6.
constexpr int kMaps = 11;
struct TexRecord {
    std::uint64_t Handle[12];
};
static_assert(sizeof(TexRecord) == 96, "MaterialTable.glsl's uMaterialTex is 6 uvec4 a record");

// MaterialTable.glsl's flag bits.
enum : std::uint32_t {
    kTriplanar = 1u << 0, kAlphaClip = 1u << 1, kNormalFlipY = 1u << 2, kVertexColor = 1u << 3,
    kNoSpecular = 1u << 4, kNoGlossy = 1u << 5, kReceiveDecals = 1u << 6, kFoliage = 1u << 7,
};

// Map i of `m` and the 1x1 default its unit holds without it (BindMaterial's fallbacks).
const std::shared_ptr<Texture>& MapOf(const Material& m, int i) {
    switch (i) {
    case 0: return m.AlbedoMap;
    case 1: return m.NormalMap;
    case 2: return m.MetallicRoughnessMap;
    case 3: return m.MetallicMap;
    case 4: return m.RoughnessMap;
    case 5: return m.AOMap;
    case 6: return m.EmissiveMap;
    case 7: return m.HeightMap;
    case 8: return m.DetailAlbedoMap;
    case 9: return m.DetailNormalMap;
    default: return m.GrungeMap;
    }
}
unsigned DefaultMap(int i) {
    if (i == 1 || i == 9) return DefaultTextures::FlatNormal();
    if (i == 6) return DefaultTextures::Black();
    return DefaultTextures::White();
}
// The GL name map i draws with now (0: none yet, or a failed decode). A streamed map turns valid when its upload
// lands, and a reimport swaps the name: either is a new record, never a record holding a retired handle.
unsigned MapName(const Material& m, int i) {
    const std::shared_ptr<Texture>& t = MapOf(m, i);
    return t && t->IsValid() ? t->GLHandle() : 0u;
}

struct Entry {
    int Index = 0;
    std::uint32_t LastUsed = 0; // g_Frame
};

bool g_Enabled = false;
bool g_Bindless = false;
unsigned g_Buffer = 0;
unsigned g_TexBuffer = 0; // the handles (binding 6), when bindless
int g_Capacity = 0;
int g_Next = 1; // the next never-used index (0 is the default record)
std::vector<int> g_Free;
std::unordered_map<std::uint64_t, Entry> g_Entries; // content key -> record
std::uint32_t g_Frame = 1;
int g_Uploads = 0;
bool g_Bound = false;
bool g_WarnedFull = false;

Record Pack(const Material& m, bool alphaClip) {
    Record r{};
    const glm::vec3 emissive = m.EmissiveColor * m.EmissiveStrength;
    r.A[0] = m.BaseColor.x; r.A[1] = m.BaseColor.y; r.A[2] = m.BaseColor.z; r.A[3] = m.Metallic;
    r.B[0] = emissive.x; r.B[1] = emissive.y; r.B[2] = emissive.z; r.B[3] = m.Roughness;
    r.C[0] = m.UVTiling.x; r.C[1] = m.UVTiling.y; r.C[2] = m.UVOffset.x; r.C[3] = m.UVOffset.y;
    r.D[0] = m.DetailTiling.x; r.D[1] = m.DetailTiling.y; r.D[2] = m.NormalStrength; r.D[3] = m.ParallaxScale;
    r.E[0] = m.TriplanarScale; r.E[1] = m.TriplanarBreakup; r.E[2] = m.AlphaCutoff;
    r.E[3] = m.Foliage ? m.Translucency : 0.0f;
    r.F[0] = m.WindStrength; r.F[1] = m.WindFrequency; r.F[2] = m.WindFlutter; r.F[3] = m.WindHeight;
    r.G[0] = m.GrungeStrength; r.G[1] = m.GrungeScale;
    r.Flags[1] = (std::uint32_t)SubstrateResolver::MaterialSubstrate(m.Substrate);
    r.Flags[0] |= (m.Triplanar ? kTriplanar : 0u) | (alphaClip ? kAlphaClip : 0u) | (m.NormalFlipY ? kNormalFlipY : 0u) |
                 (m.UseVertexColor ? kVertexColor : 0u) | (m.SpecularHighlights ? 0u : kNoSpecular) |
                 (m.GlossyReflections ? 0u : kNoGlossy) | (m.ReceiveDecals ? kReceiveDecals : 0u) |
                 (m.Foliage ? kFoliage : 0u);
    return r;
}

TexRecord PackMaps(const Material& m) {
    TexRecord t{};
    for (int i = 0; i < kMaps; ++i) {
        const unsigned name = MapName(m, i);
        t.Handle[i] = Bindless::HandleFor(name ? name : DefaultMap(i));
    }
    return t;
}

// What a record is addressed by: the material's values, the maps' GL names as they stand, the substrate's row and the
// cutout the draw wants.
std::uint64_t ContentKey(const Material& m, bool alphaClip) {
    std::uint64_t h = m.Hash() ^ (alphaClip ? 0x9e3779b97f4a7c15ull : 0ull);
    const auto mix = [&h](std::uint64_t v) { h = (h ^ v) * 1099511628211ull; h ^= h >> 29; };
    mix((std::uint64_t)SubstrateResolver::MaterialSubstrate(m.Substrate));
    if (g_Bindless)
        for (int i = 0; i < kMaps; ++i) mix(MapName(m, i));
    return h;
}

void Bind() {
    glBindBufferBase(GL_UNIFORM_BUFFER, 5, g_Buffer);
    if (g_TexBuffer) glBindBufferBase(GL_UNIFORM_BUFFER, 6, g_TexBuffer);
    g_Bound = true;
}

// A free index: never used, freed, or (the table full) one whose record no draw used this frame. -1: every record is
// this frame's.
int TakeIndex() {
    if (g_Next < g_Capacity) return g_Next++;
    if (g_Free.empty())
        for (auto it = g_Entries.begin(); it != g_Entries.end();) {
            if (it->second.LastUsed != g_Frame) {
                g_Free.push_back(it->second.Index);
                it = g_Entries.erase(it);
            } else {
                ++it;
            }
        }
    if (g_Free.empty()) return -1;
    const int index = g_Free.back();
    g_Free.pop_back();
    return index;
}

void Upload(int index, const Material& m, bool alphaClip) {
    const Record r = Pack(m, alphaClip);
    glNamedBufferSubData(g_Buffer, (GLintptr)index * (GLintptr)sizeof(Record), sizeof(Record), &r);
    if (g_TexBuffer) {
        const TexRecord t = PackMaps(m);
        glNamedBufferSubData(g_TexBuffer, (GLintptr)index * (GLintptr)sizeof(TexRecord), sizeof(TexRecord), &t);
    }
    ++g_Uploads;
}
} // namespace

void Init() {
    if (Env::Flag(Env::Var::NoMaterialTable)) {
        Log::Info("Material table: off (TARTARUS_NO_MATERIAL_TABLE)");
        return;
    }
    GLint blockBytes = 0;
    glGetIntegerv(GL_MAX_UNIFORM_BLOCK_SIZE, &blockBytes);
    const int fits = std::min((int)(blockBytes / (GLint)sizeof(Record)), 2048);
    if (fits < 64) {
        Log::Info("Material table: off (uniform blocks of " + std::to_string(blockBytes) + " bytes)");
        return;
    }
    const int capacity = std::clamp(Env::Int(Env::Var::MaterialTableLimit, fits), 2, fits); // a lower test limit only
    glCreateBuffers(1, &g_Buffer);
    if (!g_Buffer) return;
    glNamedBufferStorage(g_Buffer, (GLsizeiptr)capacity * (GLsizeiptr)sizeof(Record), nullptr, GL_DYNAMIC_STORAGE_BIT);
    // The maps too, through bindless handles (Bindless::Init ran with the graphics, before this).
    g_Bindless = Bindless::Supported();
    if (g_Bindless) {
        glCreateBuffers(1, &g_TexBuffer);
        glNamedBufferStorage(g_TexBuffer, (GLsizeiptr)capacity * (GLsizeiptr)sizeof(TexRecord), nullptr,
                             GL_DYNAMIC_STORAGE_BIT);
    }
    g_Capacity = capacity;
    Upload(0, Material{}, false);
    Bind();
    g_Enabled = true;
    ShaderLibrary::SetGlobalDefines(ShaderLibrary::GlobalDefines() + "#define _MATERIAL_TABLE_AVAILABLE 1\n"
                                    "#define MATERIAL_TABLE_CAPACITY " + std::to_string(capacity) + "\n" +
                                    (g_Bindless ? "#define _MATERIAL_BINDLESS_AVAILABLE 1\n" : ""));
    Log::Info("Material table: on, " + std::to_string(capacity) + " records" +
              (g_Bindless ? ", maps bindless" : ", maps bound per draw"));
}

bool Enabled() { return g_Enabled; }
bool MapsBindless() { return g_Bindless; }

namespace {
std::uint32_t MapMask(const Material& mat) {
    std::uint32_t mask = 0;
    for (int i = 0; i < kMaps; ++i)
        if (MapName(mat, i)) mask |= 1u << i;
    return mask;
}
} // namespace

bool DrawsMerge(const MaterialAsset* ma, const Material& mat, std::uint64_t& switches) {
    if (!g_Bindless) return false;
    std::uint64_t cached = 0;
    if (mat.CachedDrawsMerge(g_Frame, cached)) { // a material's asset (ma) is the same all frame
        switches = cached >> 1;
        return (cached & 1u) != 0;
    }
    // The cutout is left out: the caller keys on the draw's (the queue can add it).
    switches = (std::uint64_t)(Pack(mat, false).Flags[0] & ~kAlphaClip) | ((std::uint64_t)MapMask(mat) << 8) |
               ((std::uint64_t)(mat.DoubleSided ? 1u : 0u) << 19) |
               ((std::uint64_t)(std::uint16_t)SubstrateResolver::MaterialSubstrate(mat.Substrate) << 20);
    bool merges = mat.Anisotropy == 0.0f && !mat.SubsurfaceEnabled && mat.ShaderKeywords.empty();
    if (merges && ma && ma->Shader) {
        if (!ma->ShaderPath.empty() && ma->ShaderPath != "engine://Standard.shader") merges = false;
        const auto cover = mat.ExtraProps.find("_CoverStrength");
        if (cover != mat.ExtraProps.end() && cover->second.F > 0.0f) merges = false;
    }
    mat.StoreDrawsMerge(g_Frame, (switches << 1) | (merges ? 1u : 0u));
    return merges;
}

int IndexFor(const Material& mat, bool alphaClip) {
    if (!g_Enabled) return -1;
    if (!g_Bound) Bind();
    int cached = 0;
    if (mat.CachedTableIndex(g_Frame, alphaClip, cached)) return cached; // its entry is this frame's: not reclaimed
    const std::uint64_t key = ContentKey(mat, alphaClip);
    auto it = g_Entries.find(key);
    if (it != g_Entries.end()) {
        it->second.LastUsed = g_Frame;
        mat.StoreTableIndex(g_Frame, alphaClip, it->second.Index);
        return it->second.Index;
    }
    const int index = TakeIndex();
    if (index < 0) { // more materials in one frame than the table holds: the rest draw as the default material
        if (!g_WarnedFull) Log::Warn("Material table: over " + std::to_string(g_Capacity) + " materials in one frame");
        g_WarnedFull = true;
        return 0;
    }
    Upload(index, mat, alphaClip);
    g_Entries.emplace(key, Entry{index, g_Frame});
    mat.StoreTableIndex(g_Frame, alphaClip, index);
    return index;
}

void EndFrame() {
    if (!g_Enabled) return;
    if (++g_Frame == 0) g_Frame = 1; // 0: a material's "no record cached"
    g_Bound = false; // rebound on the next frame's first use: nothing else owns binding 5, but nothing is assumed
}

void Shutdown() {
    if (g_Buffer) glDeleteBuffers(1, &g_Buffer);
    if (g_TexBuffer) glDeleteBuffers(1, &g_TexBuffer);
    g_Buffer = g_TexBuffer = 0;
    g_Bindless = false;
    g_Capacity = 0;
    g_Entries.clear();
    g_Free.clear();
    g_Next = 1;
    g_Enabled = false;
    g_WarnedFull = false;
}

Stats GetStats() { return Stats{(int)g_Entries.size() + 1, g_Capacity, g_Uploads}; }

} // namespace MaterialTable
