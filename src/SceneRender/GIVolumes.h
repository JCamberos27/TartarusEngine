#pragma once

#include "GIData.h"
#include "StringId.h"
#include <glm/glm.hpp>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

class Shader;
class World;

// The scene's GI Volumes (GIVolumeComponent) on the GPU, for the model shader's baked bounce light (GIVolumes.glsl).
//
// Every baked volume x layer is a "brick" in one RGBA16F 3D atlas on texture unit 28: nx x ny x 3nz texels, the R, G
// and B convolved-L1 coefficients (GIData.h) one slab after another along z. A std140 UBO on binding 4 holds, per
// volume, its box (world -> box rows, half extents, fade), grid, intensity and, per layer, the brick origin and the
// layer's weight this frame: 1 while its circuit's lights are on, 0 off, the Outside always 1. The atlas is rebuilt
// only when the set of baked volumes changes (a load, a re-bake, a moved or resized volume); a switch flip only
// rewrites the UBO's weights.
//
// Volumes with no bake (or a bake for a different grid) are left out; no volumes at all = uGIEnabled 0 and the shader
// skips the lookup, bit-identical to before.
class GIVolumes {
public:
    static constexpr int kMaxVolumes = 64; // the Forest house alone has 46 (a mask of 64 bits, a 10 KB UBO)
    static constexpr int kMaxLayers = 4;
    static constexpr int kUnit = 28;      // TextureUnits::GIAtlas
    static constexpr int kUboBinding = 4; // uniform block GIBlock

    GIVolumes();
    ~GIVolumes();
    GIVolumes(const GIVolumes&) = delete;
    GIVolumes& operator=(const GIVolumes&) = delete;

    // Once per frame, before any scene draw: Gather, then the atlas (when the bakes changed) and the UBO.
    void Update(const World& world);
    // The CPU half of Update (no GL): the baked volumes and this frame's layer weights.
    void Gather(const World& world);
    // uGIEnabled and the bounds (SetProgramUniforms, once per program per frame), the atlas on unit 28 and the UBO
    // on binding 4 (BindResources, again after any pass that reused them). Every program that shades
    // (SceneRenderer::ApplyFrameState / BindFrameResources).
    void SetProgramUniforms(Shader& program) const;
    void BindResources() const;
    // Which volumes a draw whose world bounds are [mn, mx] can touch (bit i = volume i): set per draw as uGIMask, so a
    // pixel tests only those (testing all 46 house volumes on every forest pixel cost 2 ms). AllMask(): every volume.
    std::uint64_t MaskFor(const glm::vec3& mn, const glm::vec3& mx) const;
    std::uint64_t AllMask() const { return m_Volumes.empty() ? 0u : (m_Volumes.size() >= 64 ? ~0ull : (1ull << m_Volumes.size()) - 1ull); }
    // uGIMaskLo / uGIMaskHi (the mask's low and high 32 bits) and uGIFlatL1 on a program. flatL1: the draw's directional GI
    // term is damped (GIVolumes.glsl GI_FLAT_L1_SCALE): openable leaves, which sit in a doorway between two rooms.
    static void SetMask(Shader& program, std::uint64_t mask, bool flatL1 = false);
    int Count() const { return (int)m_Volumes.size(); }
    void Release();

    // --- The baker (--bake-gi) ---
    // Bakes held in memory instead of the volumes' Bake Files (bounce two samples bounce one's result); null = off.
    void SetOverride(std::shared_ptr<const GI::BakeFile> bakes) { m_Override = std::move(bakes); }
    // Off: uGIEnabled 0 whatever is baked (bounce one). On by default.
    void SetEnabled(bool on) { m_Enabled = on; }
    // Only the layers of circuit `circuit` ("" = the Outside) shine, at weight 1, whatever the switches say;
    // nullptr = normal (circuit state).
    void SetSolo(const std::string* circuit) { m_SoloOn = circuit != nullptr; m_Solo = circuit ? *circuit : std::string(); }

    // --- Live GI (phase 3, VoxelScene::UpdateProbes) ---
    // On: every GI Volume gets a brick whether baked or not, cleared to black; the live probes write them (one mixed
    // layer, always lit, carrying the sky's light itself). Off: the bakes, as before. Set before Update.
    void SetLive(bool live) { m_Live = live; }
    bool Live() const { return m_Live; }
    // The baker owns the volumes (bake overrides, or bounce one's GI off): live GI stays out of the way.
    bool Baking() const { return m_Override != nullptr || !m_Enabled; }
    unsigned int Atlas() const { return m_Atlas; }
    glm::ivec3 BrickOrigin(std::size_t volume) const { return volume < m_BrickOrigin.size() ? m_BrickOrigin[volume] : glm::ivec3(0); }
    // Bumped whenever the atlas is rebuilt (the live probes' list and history go with it).
    std::uint32_t AtlasGeneration() const { return m_AtlasGeneration; }

    // --- Pure helpers (unit tested) ---
    // Each circuit's weight from its lights: 1 if any of its Lights is active (not Deactivated or Inactive), 0 if it has
    // lights and none is; a circuit with no Light at all follows its switch (LightSwitch), else counts as on.
    // Keyed by the circuit name's StringId, as a flat list (a scene has a handful of circuits). The filling form reuses
    // `out` and `lit`, so Update allocates nothing for it once warm: it used to build a string map and a string set
    // every frame, and even an unordered_map kept between frames frees its nodes on clear().
    using CircuitWeightMap = std::vector<std::pair<StringId, float>>;
    static void CircuitWeights(const World& world, CircuitWeightMap& out, std::vector<StringId>& lit);
    static CircuitWeightMap CircuitWeights(const World& world);
    // `circuit`'s weight in `weights`, or `fallback` when it isn't there.
    static float CircuitWeight(const CircuitWeightMap& weights, StringId circuit, float fallback);
    // Shelf-packs bricks of the given texel sizes into one 3D atlas: rows along x up to `maxWidth`, rows stacked along
    // z. Returns each brick's origin; `atlas` = the atlas size.
    static std::vector<glm::ivec3> Pack(const std::vector<glm::ivec3>& sizes, int maxWidth, glm::ivec3& atlas);

    // One gathered volume (unit tests read these through Volumes()).
    struct Volume {
        std::string Name;
        GI::Box Bounds;
        glm::ivec3 Dims{0};
        float Fade = 0.05f, Intensity = 1.0f, Spacing = 0.5f;
        glm::vec3 FadeLo{0.05f}, FadeHi{0.05f}; // the fade of each face (-x/-y/-z, +x/+y/+z): the component's Fade Min / Max, else Fade
        std::shared_ptr<const GI::BakeFile> File;
        const GI::VolumeBake* Bake = nullptr;
        std::vector<int> Layers;      // indices into Bake->Layers, at most kMaxLayers
        std::vector<float> Weights;   // this frame, per entry of Layers
        bool ReplacesSky = false;     // has an Outside layer
        glm::vec3 WorldMin{0.0f}, WorldMax{0.0f}; // the box's world AABB, grown by the normal bias
    };
    const std::vector<Volume>& Volumes() const { return m_Volumes; }
    // The irradiance the shader would add at p for normal n (all volumes, weighted and faded), and the total fade.
    glm::vec3 SampleCPU(const glm::vec3& p, const glm::vec3& n, float* fade = nullptr) const;

private:
    void Rebuild();
    void WriteUbo();
    void Remix();   // each volume's brick = its layers x this frame's weights, re-uploaded when its weights change

    std::vector<Volume> m_Volumes;
    std::vector<Volume> m_GatherScratch; // Gather builds here, then swaps with m_Volumes
    std::vector<glm::ivec3> m_BrickOrigin; // per volume
    std::vector<std::vector<float>> m_Mixed; // the weights each volume's brick was last mixed with
    // What the atlas was built from (each volume's name, bake, grid and layer count): compared field by field each
    // frame, into reused storage (the old key was a string of to_string pieces rebuilt every frame).
    struct AtlasKeyEntry {
        std::string Name;
        const void* Bake = nullptr;
        glm::ivec3 Dims{0};
        std::size_t Layers = 0;
        bool operator==(const AtlasKeyEntry& o) const {
            return Bake == o.Bake && Dims == o.Dims && Layers == o.Layers && Name == o.Name;
        }
    };
    std::vector<AtlasKeyEntry> m_AtlasKey, m_AtlasKeyScratch;
    std::unordered_map<std::string, std::string> m_BakePaths; // GI Volume BakeFile -> ProjectPaths::Resolve (asked per volume per frame)
    unsigned int m_Atlas = 0;
    unsigned int m_Ubo = 0;
    glm::ivec3 m_AtlasSize{0};
    std::vector<float> m_LastUbo;
    glm::vec3 m_AllMin{0.0f}, m_AllMax{0.0f};  // every volume's AABB together (the shader's quick reject)
    std::shared_ptr<const GI::BakeFile> m_Override;
    bool m_Enabled = true;
    bool m_Live = false;
    std::uint32_t m_AtlasGeneration = 0;
    bool m_SoloOn = false;
    std::string m_Solo;
    CircuitWeightMap m_Weights;            // Gather's scratch: this frame's circuit weights
    std::vector<StringId> m_Lit;           // Gather's scratch: circuits that have a Light
};
