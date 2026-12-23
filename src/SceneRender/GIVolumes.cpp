#include "GIVolumes.h"

#include "Shader.h"
#include "DefaultTextures.h"
#include "gl.h"
#include "Log.h"
#include "Core/Paths.h"
#include "World.h"
#include "Components.h"

#include <glm/gtc/packing.hpp>
#include <algorithm>
#include <cstring>
#include <unordered_set>

#ifndef GL_MAX_3D_TEXTURE_SIZE // core since GL 1.2; the generated loader header leaves it out
#define GL_MAX_3D_TEXTURE_SIZE 0x8073
#endif

namespace {

struct GpuVolume {
    glm::vec4 BoxX, BoxY, BoxZ; // world -> box rows: xyz unit axis, w = -dot(axis, centre)
    glm::vec4 HalfFade;         // xyz half extents, w fade metres (the volume's base Fade)
    glm::vec4 FadeLo, FadeHi;   // xyz the fade of the -x/-y/-z faces, of the +x/+y/+z faces (box-local axes)
    glm::vec4 Dims;             // xyz probe counts, w 1 = lit (the layers are mixed into one brick on the CPU), 0 = dark
    glm::vec4 Params;           // x intensity, y replaces the sky's ambient, z normal bias (m)
    glm::vec4 Brick;            // xyz brick origin (texels)
};
struct GpuBlock {
    glm::ivec4 Count;   // x volumes
    glm::vec4 AtlasInv; // xyz 1 / atlas size
    GpuVolume V[GIVolumes::kMaxVolumes];
};
static_assert(sizeof(GpuVolume) == 144, "std140 layout");
static_assert(sizeof(GpuBlock) == 32 + sizeof(GpuVolume) * GIVolumes::kMaxVolumes, "std140 layout");

} // namespace

GIVolumes::GIVolumes() = default;
GIVolumes::~GIVolumes() { Release(); }

void GIVolumes::Release() {
    if (m_Atlas) glDeleteTextures(1, &m_Atlas);
    if (m_Ubo) glDeleteBuffers(1, &m_Ubo);
    m_Atlas = m_Ubo = 0;
    m_AtlasKey.clear();
    m_BakePaths.clear();
    m_LastUbo.clear();
}

namespace {
// The entry for `c` in `w`, added at `init` when missing.
float& WeightOf(GIVolumes::CircuitWeightMap& w, StringId c, float init, bool* fresh = nullptr) {
    for (auto& [id, v] : w)
        if (id == c) {
            if (fresh) *fresh = false;
            return v;
        }
    if (fresh) *fresh = true;
    return w.emplace_back(c, init).second;
}
} // namespace

void GIVolumes::CircuitWeights(const World& world, CircuitWeightMap& w, std::vector<StringId>& hasLight) {
    w.clear();
    hasLight.clear();
    auto lights = world.Registry.view<const LightCircuitComponent, const LightComponent>();
    for (auto e : lights) {
        const StringId c = lights.get<const LightCircuitComponent>(e).Circuit.Id();
        if (std::find(hasLight.begin(), hasLight.end(), c) == hasLight.end()) hasLight.push_back(c);
        const bool on = !world.Registry.any_of<DeactivatedTag, InactiveTag>(e);
        float& v = WeightOf(w, c, 0.0f);
        v = std::max(v, on ? 1.0f : 0.0f);
    }
    // Circuits with no Light: their switch's state, once started (LightSwitch::IsOn); before Play, on.
    auto switches = world.Registry.view<const LightSwitchComponent>();
    for (auto e : switches) {
        const auto& s = switches.get<const LightSwitchComponent>(e);
        const StringId c = s.Circuit.Id();
        if (std::find(hasLight.begin(), hasLight.end(), c) != hasLight.end()) continue;
        bool fresh = false;
        float& v = WeightOf(w, c, 0.0f, &fresh);
        if (fresh) v = s.Started ? (s.On ? 1.0f : 0.0f) : 1.0f;
        else if (s.Started) v = s.On ? 1.0f : 0.0f;
    }
}

GIVolumes::CircuitWeightMap GIVolumes::CircuitWeights(const World& world) {
    CircuitWeightMap w;
    std::vector<StringId> lit;
    CircuitWeights(world, w, lit);
    return w;
}

float GIVolumes::CircuitWeight(const CircuitWeightMap& weights, StringId circuit, float fallback) {
    for (const auto& [id, v] : weights)
        if (id == circuit) return v;
    return fallback;
}

std::vector<glm::ivec3> GIVolumes::Pack(const std::vector<glm::ivec3>& sizes, int maxWidth, glm::ivec3& atlas) {
    std::vector<glm::ivec3> origin(sizes.size(), glm::ivec3(0));
    atlas = glm::ivec3(0);
    int x = 0, z = 0, rowDepth = 0;
    for (std::size_t i = 0; i < sizes.size(); ++i) {
        const glm::ivec3 s = sizes[i];
        if (x > 0 && x + s.x > maxWidth) { // next row
            z += rowDepth;
            x = 0;
            rowDepth = 0;
        }
        origin[i] = glm::ivec3(x, 0, z);
        x += s.x;
        rowDepth = std::max(rowDepth, s.z);
        atlas.x = std::max(atlas.x, x);
        atlas.y = std::max(atlas.y, s.y);
    }
    atlas.z = z + rowDepth;
    return origin;
}

void GIVolumes::Update(const World& world) {
    Gather(world);

    // The atlas: rebuilt when the baked data or the grids change (keyed by file identity, name and dims).
    std::vector<AtlasKeyEntry>& key = m_AtlasKeyScratch;
    key.resize(m_Volumes.size());
    for (std::size_t i = 0; i < m_Volumes.size(); ++i) {
        const Volume& v = m_Volumes[i];
        key[i].Name.assign(v.Name);
        key[i].Bake = v.Bake;
        key[i].Dims = v.Dims;
        key[i].Layers = v.Layers.size() + (m_Live ? 1000 : 0); // live and baked bricks never share an atlas
    }
    if (key != m_AtlasKey) {
        m_AtlasKey.swap(key);
        Rebuild();
    }
    Remix();
    WriteUbo();
}

void GIVolumes::Gather(const World& world) {
    auto ResolvedBake = [this](const std::string& rel) -> const std::string& {
        auto it = m_BakePaths.find(rel);
        if (it == m_BakePaths.end()) it = m_BakePaths.emplace(rel, ProjectPaths::Resolve(rel)).first;
        return it->second;
    };
    // Built into the volumes of the frame before last (swapped with m_Volumes below), so each one's name, layer and
    // weight lists reuse their storage: rebuilt from empty, they cost ~400 allocations a frame on the Forest.
    std::vector<Volume>& vols = m_GatherScratch;
    std::size_t count = 0;
    auto view = world.Registry.view<const TransformComponent, const GIVolumeComponent>();
    for (auto [e, tc, gv] : view.each()) {
        if (world.Registry.any_of<InactiveTag, DeactivatedTag>(e)) continue;
        if ((int)count >= kMaxVolumes) {
            static bool warned = false;
            if (!warned) Log::Warn("[GI] more than " + std::to_string(kMaxVolumes) + " GI Volumes: the rest get no GI");
            warned = true;
            break;
        }
        if (count == vols.size()) vols.emplace_back();
        Volume& v = vols[count]; // every field is set below: the slot may hold another volume from two frames ago
        if (const auto* n = world.Registry.try_get<NameComponent>(e)) v.Name.assign(n->Name);
        else v.Name.clear();
        v.Bounds = GI::Box::FromTransform(world.GetCachedWorldTransform(e), gv.Size);
        v.Spacing = gv.Spacing;
        v.Dims = GI::GridDims(v.Bounds.Half, gv.Spacing);
        v.Fade = std::max(gv.Fade, 0.0f);
        for (int a = 0; a < 3; ++a) { // a face without its own fade takes the volume's
            v.FadeLo[a] = gv.FadeMin[a] > 0.0f ? gv.FadeMin[a] : v.Fade;
            v.FadeHi[a] = gv.FadeMax[a] > 0.0f ? gv.FadeMax[a] : v.Fade;
        }
        v.Intensity = std::max(gv.Intensity, 0.0f);
        v.File = m_Override ? m_Override
                            : (gv.BakeFile.empty() ? nullptr : GI::Cached(ResolvedBake(gv.BakeFile)));
        v.Layers.clear();
        v.Weights.clear();
        v.ReplacesSky = false;
        if (m_Live) {
            // Live GI writes the brick itself: no bake needed, and its probes see the sky through the windows.
            v.File = nullptr;
            v.Bake = nullptr;
            v.ReplacesSky = true;
        } else {
            v.Bake = v.File ? v.File->Find(v.Name) : nullptr;
            if (!v.Bake || v.Bake->Dims != v.Dims) continue; // not baked, or baked for another grid: re-bake
            for (int l = 0; l < (int)v.Bake->Layers.size() && (int)v.Layers.size() < kMaxLayers; ++l) {
                v.Layers.push_back(l);
                if (v.Bake->Layers[l].Circuit.empty()) v.ReplacesSky = true;
            }
        }
        v.WorldMin = glm::vec3(1e30f);
        v.WorldMax = glm::vec3(-1e30f);
        for (int c = 0; c < 8; ++c) {
            const glm::vec3 q((c & 1) ? v.Bounds.Half.x : -v.Bounds.Half.x, (c & 2) ? v.Bounds.Half.y : -v.Bounds.Half.y,
                              (c & 4) ? v.Bounds.Half.z : -v.Bounds.Half.z);
            v.WorldMin = glm::min(v.WorldMin, v.Bounds.ToWorld(q));
            v.WorldMax = glm::max(v.WorldMax, v.Bounds.ToWorld(q));
        }
        v.WorldMin -= glm::vec3(0.25f * v.Spacing);
        v.WorldMax += glm::vec3(0.25f * v.Spacing);
        ++count;
    }

    // Layer weights.
    CircuitWeights(world, m_Weights, m_Lit);
    for (std::size_t i = 0; i < count; ++i) {
        Volume& v = vols[i];
        for (int l : v.Layers) {
            const std::string& c = v.Bake->Layers[l].Circuit;
            float w;
            if (m_SoloOn) w = c == m_Solo ? 1.0f : 0.0f;
            else if (c.empty()) w = 1.0f;
            else w = CircuitWeight(m_Weights, StringId(c), 1.0f);
            v.Weights.push_back(w);
        }
    }
    m_Volumes.swap(vols);
    m_Volumes.erase(m_Volumes.begin() + (std::ptrdiff_t)count, m_Volumes.end());
    m_AllMin = glm::vec3(1e30f);
    m_AllMax = glm::vec3(-1e30f);
    for (const auto& v : m_Volumes) {
        m_AllMin = glm::min(m_AllMin, v.WorldMin);
        m_AllMax = glm::max(m_AllMax, v.WorldMax);
    }
}

void GIVolumes::SetMask(Shader& program, std::uint64_t mask, bool flatL1) {
    program.SetInt("uGIFlatL1", flatL1 ? 1 : 0);
    program.SetInt("uGIMaskLo", (int)(std::uint32_t)mask);
    program.SetInt("uGIMaskHi", (int)(std::uint32_t)(mask >> 32));
}

std::uint64_t GIVolumes::MaskFor(const glm::vec3& mn, const glm::vec3& mx) const {
    std::uint64_t m = 0;
    for (std::size_t i = 0; i < m_Volumes.size() && i < 64; ++i) {
        const Volume& v = m_Volumes[i];
        if (mn.x <= v.WorldMax.x && mx.x >= v.WorldMin.x && mn.y <= v.WorldMax.y && mx.y >= v.WorldMin.y &&
            mn.z <= v.WorldMax.z && mx.z >= v.WorldMin.z)
            m |= 1ull << i;
    }
    return m;
}

void GIVolumes::Rebuild() {
    if (m_Atlas) {
        glDeleteTextures(1, &m_Atlas);
        m_Atlas = 0;
    }
    m_BrickOrigin.clear();
    m_AtlasSize = glm::ivec3(0);
    if (m_Volumes.empty()) return;

    // One brick per volume: its layers mixed by their circuits' weights (Remix), so a pixel reads three texels a
    // volume however many circuits light it - reading every layer cost the living room's 10 volumes x 4 layers.
    std::vector<glm::ivec3> sizes;
    for (const auto& v : m_Volumes) sizes.push_back({v.Dims.x, v.Dims.y, 3 * v.Dims.z});
    static const GLint max3d = [] { // the GPU's limit (2048 is only the guaranteed minimum on GL 4.3+)
        GLint v = 0;
        glGetIntegerv(GL_MAX_3D_TEXTURE_SIZE, &v);
        return v >= 2048 ? v : 2048;
    }();
    m_BrickOrigin = Pack(sizes, std::min(512, (int)max3d), m_AtlasSize);
    if (m_AtlasSize.z > max3d || m_AtlasSize.y > max3d) {
        Log::Warn("[GI] atlas " + std::to_string(m_AtlasSize.x) + "x" + std::to_string(m_AtlasSize.y) + "x" +
                  std::to_string(m_AtlasSize.z) + " is past the GL limit " + std::to_string(max3d) + ": GI off");
        m_Volumes.clear();
        m_BrickOrigin.clear();
        return;
    }
    m_Mixed.assign(m_Volumes.size(), {});
    glCreateTextures(GL_TEXTURE_3D, 1, &m_Atlas);
    glTextureStorage3D(m_Atlas, 1, GL_RGBA16F, m_AtlasSize.x, m_AtlasSize.y, m_AtlasSize.z);
    {
        const float zero[4] = {0.0f, 0.0f, 0.0f, 0.0f};
        glClearTexImage(m_Atlas, 0, GL_RGBA, GL_FLOAT, zero); // live bricks start black; baked ones are all written
    }
    ++m_AtlasGeneration;
    glTextureParameteri(m_Atlas, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTextureParameteri(m_Atlas, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTextureParameteri(m_Atlas, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTextureParameteri(m_Atlas, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTextureParameteri(m_Atlas, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
    Log::Info("[GI] atlas " + std::to_string(m_AtlasSize.x) + "x" + std::to_string(m_AtlasSize.y) + "x" +
              std::to_string(m_AtlasSize.z) + ", " + std::to_string(m_Volumes.size()) + " volumes");
}

void GIVolumes::Remix() {
    if (m_Live || !m_Atlas || m_Mixed.size() != m_Volumes.size()) return; // live bricks are the probes' to write
    std::vector<std::uint16_t> buf;
    for (std::size_t i = 0; i < m_Volumes.size(); ++i) {
        const Volume& v = m_Volumes[i];
        if (m_Mixed[i] == v.Weights) continue; // a switch flip remixes only the volumes its circuit reaches
        m_Mixed[i] = v.Weights;
        const std::size_t n = (std::size_t)v.Dims.x * v.Dims.y * v.Dims.z;
        buf.assign(n * 3 * 4, 0);
        for (int z = 0; z < v.Dims.z; ++z)
            for (int y = 0; y < v.Dims.y; ++y)
                for (int x = 0; x < v.Dims.x; ++x) {
                    const int p = GI::ProbeIndex({x, y, z}, v.Dims);
                    GI::ProbeSH sum;
                    for (std::size_t l = 0; l < v.Layers.size(); ++l)
                        if (v.Weights[l] > 0.0f)
                            for (int c = 0; c < 3; ++c) sum.c[c] += v.Bake->Layers[v.Layers[l]].Probes[p].c[c] * v.Weights[l];
                    for (int c = 0; c < 3; ++c) {
                        // brick layout: x, y, then z with the R, G, B slabs one after another
                        const std::size_t t = (((std::size_t)(z + c * v.Dims.z) * v.Dims.y + y) * v.Dims.x + x) * 4;
                        for (int k = 0; k < 4; ++k) buf[t + k] = glm::packHalf1x16(sum.c[c][k]);
                    }
                }
        const glm::ivec3 o = m_BrickOrigin[i];
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glTextureSubImage3D(m_Atlas, 0, o.x, o.y, o.z, v.Dims.x, v.Dims.y, 3 * v.Dims.z, GL_RGBA, GL_HALF_FLOAT, buf.data());
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    }
}

void GIVolumes::WriteUbo() {
    GpuBlock b{};
    b.Count = glm::ivec4((m_Enabled && m_Atlas) ? (int)m_Volumes.size() : 0, 0, 0, 0);
    b.AtlasInv = glm::vec4(1.0f / glm::vec3(glm::max(m_AtlasSize, glm::ivec3(1))), 0.0f);
    for (std::size_t i = 0; i < m_Volumes.size(); ++i) {
        const Volume& v = m_Volumes[i];
        GpuVolume& g = b.V[i];
        glm::vec4* rows[3] = {&g.BoxX, &g.BoxY, &g.BoxZ};
        for (int a = 0; a < 3; ++a) *rows[a] = glm::vec4(v.Bounds.Axis[a], -glm::dot(v.Bounds.Axis[a], v.Bounds.Center));
        g.HalfFade = glm::vec4(v.Bounds.Half, v.Fade);
        g.FadeLo = glm::vec4(v.FadeLo, 0.0f);
        g.FadeHi = glm::vec4(v.FadeHi, 0.0f);
        bool lit = false; // every layer dark (a room with its lights off and no Outside): the volume adds nothing
        for (float w : v.Weights) lit = lit || w > 0.0f;
        lit = lit || m_Live;
        g.Dims = glm::vec4(glm::vec3(v.Dims), lit ? 1.0f : 0.0f); // the layers are mixed into one brick
        g.Params = glm::vec4(v.Intensity, v.ReplacesSky ? 1.0f : 0.0f, 0.25f * v.Spacing, 0.0f);
        const glm::ivec3 o = i < m_BrickOrigin.size() ? m_BrickOrigin[i] : glm::ivec3(0);
        g.Brick = glm::vec4(glm::vec3(o), 0.0f);
    }
    if (!m_Ubo) {
        glCreateBuffers(1, &m_Ubo);
        glNamedBufferData(m_Ubo, sizeof(GpuBlock), nullptr, GL_DYNAMIC_DRAW);
    }
    // Only what is used, and only when it changed (a moved or new volume; a switch flip is Remix's).
    const std::size_t bytes = 32 + sizeof(GpuVolume) * std::max<std::size_t>(m_Volumes.size(), 1);
    const float* f = reinterpret_cast<const float*>(&b);
    if (m_LastUbo.size() == bytes / 4 && std::memcmp(m_LastUbo.data(), f, bytes) == 0) return;
    m_LastUbo.assign(f, f + bytes / 4);
    glNamedBufferSubData(m_Ubo, 0, (GLsizeiptr)bytes, &b);
}

void GIVolumes::SetProgramUniforms(Shader& program) const {
    const bool on = m_Enabled && m_Atlas && !m_Volumes.empty();
    program.SetInt("uGIEnabled", on ? 1 : 0);
    // Draws that don't set their own mask (grass, fur, impostors) test every volume, behind the quick reject.
    SetMask(program, AllMask());
    program.SetVec3("uGIBoundsMin", m_AllMin);
    program.SetVec3("uGIBoundsMax", m_AllMax);
}

void GIVolumes::BindResources() const {
    glBindTextureUnit(kUnit, m_Atlas ? m_Atlas : DefaultTextures::Volume());
    if (m_Ubo) glBindBufferBase(GL_UNIFORM_BUFFER, kUboBinding, m_Ubo);
}

glm::vec3 GIVolumes::SampleCPU(const glm::vec3& p, const glm::vec3& n, float* fadeOut) const {
    glm::vec3 sum(0.0f);
    float wSum = 0.0f;
    if (m_Enabled)
        for (const auto& v : m_Volumes) {
            const glm::vec3 pb = p + n * (0.25f * v.Spacing);
            // The fade lies outside the box, from its face out (GIVolumes.glsl's SampleGIOffset): a box grown by the
            // fade, faded over the same widths.
            GI::Box grown = v.Bounds;
            const glm::vec3 lq = v.Bounds.ToLocal(pb);
            for (int a = 0; a < 3; ++a) grown.Half[a] += lq[a] < 0.0f ? v.FadeLo[a] : v.FadeHi[a];
            const float f = grown.FadeFaces(pb, v.FadeLo, v.FadeHi);
            if (f <= 0.0f) continue;
            const glm::vec3 q = v.Bounds.ToLocal(pb);
            glm::vec3 e(0.0f); // the SH is in world axes: evaluated with the world normal
            for (std::size_t l = 0; l < v.Layers.size(); ++l)
                if (v.Weights[l] > 0.0f) e += v.Bake->Sample(v.Layers[l], q, n) * v.Weights[l];
            sum += e * v.Intensity * f;
            wSum += f;
        }
    if (fadeOut) *fadeOut = std::min(wSum, 1.0f);
    return wSum > 1.0f ? sum / wSum : sum;
}
