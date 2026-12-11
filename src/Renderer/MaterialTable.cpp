#include "MaterialTable.h"

#include "Core/Env.h"
#include "Log.h"
#include "Material.h"
#include "ShaderLibrary.h"
#include "gl.h"

#include <algorithm>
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
    std::uint32_t Flags[4];
};
static_assert(sizeof(Record) == 128, "MaterialTable.glsl's MaterialRecord is 128 bytes");

// MaterialTable.glsl's flag bits.
enum : std::uint32_t {
    kTriplanar = 1u << 0, kAlphaClip = 1u << 1, kNormalFlipY = 1u << 2, kVertexColor = 1u << 3,
    kNoSpecular = 1u << 4, kNoGlossy = 1u << 5, kReceiveDecals = 1u << 6, kFoliage = 1u << 7,
};

struct Entry {
    int Index = 0;
    std::uint32_t LastUsed = 0; // g_Frame
};

bool g_Enabled = false;
unsigned g_Buffer = 0;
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
    r.Flags[0] = (m.Triplanar ? kTriplanar : 0u) | (alphaClip ? kAlphaClip : 0u) | (m.NormalFlipY ? kNormalFlipY : 0u) |
                 (m.UseVertexColor ? kVertexColor : 0u) | (m.SpecularHighlights ? 0u : kNoSpecular) |
                 (m.GlossyReflections ? 0u : kNoGlossy) | (m.ReceiveDecals ? kReceiveDecals : 0u) |
                 (m.Foliage ? kFoliage : 0u);
    return r;
}

void Bind() {
    glBindBufferBase(GL_UNIFORM_BUFFER, 5, g_Buffer);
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

void Upload(int index, const Record& r) {
    glNamedBufferSubData(g_Buffer, (GLintptr)index * (GLintptr)sizeof(Record), sizeof(Record), &r);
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
    g_Capacity = capacity;
    Upload(0, Pack(Material{}, false));
    Bind();
    g_Enabled = true;
    ShaderLibrary::SetGlobalDefines(ShaderLibrary::GlobalDefines() + "#define _MATERIAL_TABLE_AVAILABLE 1\n"
                                    "#define MATERIAL_TABLE_CAPACITY " + std::to_string(capacity) + "\n");
    Log::Info("Material table: on, " + std::to_string(capacity) + " records");
}

bool Enabled() { return g_Enabled; }

int IndexFor(const Material& mat, bool alphaClip) {
    if (!g_Enabled) return -1;
    if (!g_Bound) Bind();
    const std::uint64_t key = mat.Hash() ^ (alphaClip ? 0x9e3779b97f4a7c15ull : 0ull);
    auto it = g_Entries.find(key);
    if (it != g_Entries.end()) {
        it->second.LastUsed = g_Frame;
        return it->second.Index;
    }
    const int index = TakeIndex();
    if (index < 0) { // more materials in one frame than the table holds: the rest draw as the default material
        if (!g_WarnedFull) Log::Warn("Material table: over " + std::to_string(g_Capacity) + " materials in one frame");
        g_WarnedFull = true;
        return 0;
    }
    Upload(index, Pack(mat, alphaClip));
    g_Entries.emplace(key, Entry{index, g_Frame});
    return index;
}

void EndFrame() {
    if (!g_Enabled) return;
    ++g_Frame;
    g_Bound = false; // rebound on the next frame's first use: nothing else owns binding 5, but nothing is assumed
}

void Shutdown() {
    if (g_Buffer) glDeleteBuffers(1, &g_Buffer);
    g_Buffer = 0;
    g_Capacity = 0;
    g_Entries.clear();
    g_Free.clear();
    g_Next = 1;
    g_Enabled = false;
    g_WarnedFull = false;
}

Stats GetStats() { return Stats{(int)g_Entries.size() + 1, g_Capacity, g_Uploads}; }

} // namespace MaterialTable
