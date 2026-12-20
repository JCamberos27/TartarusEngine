#pragma once

#include "GpuScene.h"
#include "VoxelClipmap.h"

#include <glm/glm.hpp>
#include <cstdint>
#include <memory>
#include <vector>

class Shader;
class World;
class LightBuffer;
class GIVolumes;
class IblProbe;

// Live GI, phase 1 (docs/LIVE_GI.md): the scene as voxels around the camera, which phase 2 lights and phase 3's probes
// trace against. A clipmap (VoxelClipmap.h) of albedo, normal and coverage in three r32ui 3D images (VoxelCommon.glsl
// has the layout), kept in step with the scene incrementally:
//
//   - The camera moving exposes slabs at the levels' far sides: those are cleared at once and voxelized again.
//   - A renderable that moves, appears, leaves or changes (the GPU scene's change log, read through a log of its own so
//     the cached shadows still see every change) has the box it left and the box it now covers cleared and voxelized
//     again, on every level. A door swinging open re-voxelizes the doorway and nothing else.
//   - Anything bigger (the first frame, a scene load, a teleport) is queued and spread over the next frames within a
//     triangle budget, coarse levels and all.
//
// What is voxelized: every live opaque renderable's static meshes, LOD groups at their last (cheapest) level - the
// voxels are coarser than any level's detail - with the material's base colour times its albedo map (bindless, sampled
// at about one voxel per texel; a cutout's alpha becomes partial coverage) times the vertex colour. Left out for now:
// skinned meshes (characters: the voxelizer reads bind-pose vertices), transparent materials, the player's own body,
// grass and impostors.
//
// Off unless the scene turns Live GI on (SceneRenderSettings::LiveGIEnabled): nothing is allocated, nothing runs.
class VoxelScene {
public:
    VoxelScene();
    ~VoxelScene();
    VoxelScene(const VoxelScene&) = delete;
    VoxelScene& operator=(const VoxelScene&) = delete;

    // Once per frame, after the GPU scene and the world's transforms are up to date and before any pass reads the
    // voxels: follows `eye` and folds in this frame's scene changes, then (phase 2) lights the voxels with `lights`,
    // this frame's LightBuffer, already uploaded (null: no lighting pass). GL.
    // Phase 3: with `gi` live (GIVolumes::SetLive), its probes are traced through the lit voxels into its atlas; `ibl`
    // gives the sky a ray that leaves the voxels sees.
    void Update(World& world, const glm::vec3& eye, const LightBuffer* lights = nullptr, GIVolumes* gi = nullptr,
                const IblProbe* ibl = nullptr);

    // The voxels as seen from a camera, over whatever framebuffer is bound (the debug view): `mode` 0 albedo, 1 normal,
    // 2 level, 3 coverage. No-op while there are no voxels. GL; leaves depth test and writes as it found them.
    void DrawDebug(const glm::mat4& viewProj, const glm::vec3& eye, int mode);

    // The voxel images on image units 0..2 and the layout uniforms on `program` (VoxelCommon.glsl), for a pass that
    // reads them (phase 2's lighting, phase 3's probe tracing). False: no voxels.
    bool BindForRead(Shader& program) const;

    bool Active() const { return m_Albedo != 0; }
    const VoxelGI::Clipmap& Clipmap() const { return m_Clipmap; }

    struct Stats {
        int Regions = 0;           // regions voxelized this frame
        int Jobs = 0;              // mesh x region jobs dispatched this frame
        std::uint64_t Triangles = 0; // triangles those jobs read
        std::int64_t PendingVoxels = 0; // still queued after this frame
        std::size_t Slots = 0;     // renderables the voxelizer tracks
        int ProbesTraced = 0;      // phase 3: GI Volume probes traced this frame
        std::size_t ProbesTotal = 0;
        int Changes = 0;           // scene changes that re-marked voxels this frame
        int IgnoredChanges = 0;    // scene changes to slots outside the voxels (skipped)
        std::size_t WaitingSlots = 0; // voxelized before a mesh or colour map was on the GPU: again once it is
    };
    const Stats& LastStats() const { return m_Stats; }

    // Triangles read per frame before the rest of the queue waits for the next one (a GTX 1080 Ti reads a few million
    // in well under a millisecond: most fall outside the region and stop at their bounds).
    static constexpr std::uint64_t kTriangleBudget = 600000;
    // Most jobs in one frame.
    static constexpr int kMaxJobs = 16384;
    // Phase 2: emitted light's weight in the voxels' radiance, and how many voxels a shadow ray walks at most.
    // 0 like the bake (GIBaker's Emissive): a fitting's glow stands in for the lamp its Light already is, so counting
    // it again doubled the warm light in every lit room. Emissive voxels are still written (a screen, a fire later).
    static constexpr float kEmissiveScale = 0.0f;
    static constexpr int kMaxLevelLights = 256; // VoxelLightCull.comp.glsl
    static constexpr int kMaxShadowSteps = 96;
    // Phase 3: probes traced a frame near the camera (volumes within kNearProbeMetres of it) and elsewhere, the steps a
    // probe ray walks at most, and the old value's weight in each update (DDGI's hysteresis).
    static constexpr int kNearProbesPerFrame = 2048; // ~0.1 ms: a room settles in well under a second
    static constexpr int kFarProbesPerFrame = 512;
    static constexpr float kNearProbeMetres = 8.0f;
    static constexpr int kMaxProbeSteps = 128;
    static constexpr float kProbeHysteresis = 0.85f; // with 64 rays a trace, ~400 rays of memory
    // A probe still in a covered voxel (a face probe in its wall slab, which sees only that wall, or one in furniture)
    // is stepped out of it, a voxel at a time, by at most this much (GIProbeTrace.comp.glsl). Small rooms are mostly
    // face probes: without it the closet traced pitch black and the small bedrooms 0.7-0.8x the bake (round 13).
    static constexpr float kProbeRelocateMetres = 0.4f;
    // The eye's own GI volume is traced whole every frame, up to this many probes (UpdateProbes).
    static constexpr int kEyeProbesPerFrame = 4096;
    // Their history weight per (every-frame) trace: 64 rays' noise averaged over ~10 frames, the loop through the
    // voxels' bounce settling ~3x faster than at kProbeHysteresis every ~5 frames.
    static constexpr float kEyeProbeHysteresis = 0.9f;
    // Each voxel's light also takes the probes' bounce at it (x its albedo): light bounces again every frame.
    // The probes' light fed back into the voxels (bounces past the first) at 0.85. Unscaled (with lights leaking
    // through walls into the voxels, since fixed) unlit rooms filled 1.2-1.3x the bake with a flat warm glow; at 0.7 lit
    // rooms fell to 0.65-0.8x (round 10). 0.75 since the voxels reflect their specular share too (VoxelLight
    // kSpecularShare), which brightens every bounce: at 0.85 the light rooms would overshoot (living room was 1.14x).
    static constexpr float kBounceScale = 0.75f;

    void Release();

private:
    struct SlotInfo {
        bool Tracked = false; // in the grid: voxelized when a region overlaps it
        glm::vec3 Min{0.0f}, Max{0.0f};
    };
    void EnsureResources(const VoxelGI::ClipmapConfig& cfg);
    void RebuildSlots(World& world);
    void RefreshSlot(World& world, std::uint32_t slot);
    bool Eligible(World& world, std::uint32_t slot, glm::vec3& mn, glm::vec3& mx);
    bool SlotReady(World& world, std::uint32_t slot);
    void ClearRegion(const VoxelGI::Region& r);
    void SetLayoutUniforms(Shader& program) const;
    void BindImages(bool write) const;
    // Jobs for `r` (appended); the triangles they read.
    std::uint64_t BuildJobs(World& world, const VoxelGI::Region& r);
    void Dispatch();
    void LightVoxels(const World& world, const LightBuffer& lights, GIVolumes* gi);
    void UpdateProbes(const World& world, const glm::vec3& eye, GIVolumes& gi, const IblProbe* ibl);
    struct LiveProbe {
        float Position[4]; // w: 1 = first trace
        std::int32_t Texel[4];
        float Inward[4];   // xyz: a face probe's way into its box (world, unit), zero inside; w: max move, metres
    };
    static_assert(sizeof(LiveProbe) == 48, "GIProbeTrace.comp.glsl LiveProbe is 48 bytes, std430");
    struct ProbeRef {
        glm::vec3 Position;
        glm::vec3 Inward{0.0f};
        glm::ivec3 Texel;
        int Depth = 0;
        int Volume = 0;
    };
    std::vector<ProbeRef> m_Probes;      // every GI Volume probe, by volume
    std::vector<std::uint8_t> m_ProbeTraced;
    int m_EyeVolume = -1;                              // the GI volume the eye was in last frame
    static constexpr float kRefreshMetres = 4.0f;      // volumes this close refresh their history when it changes
    std::vector<LiveProbe> m_ProbeBatch;
    std::size_t m_NearCursor = 0, m_FarCursor = 0;
    std::uint32_t m_ProbeGeneration = ~0u;
    std::size_t m_ProbeVolumeCount = 0;
    unsigned m_ProbeBuffer = 0;
    std::size_t m_ProbeCapacity = 0;
    std::unique_ptr<Shader> m_ProbeShader, m_LightCullShader;
    unsigned m_LevelLightBuffer = 0;
    unsigned m_LightTargetBuffer = 0; // VoxelLightCull: each light's shadow-ray target and whether it is traced
    std::uint32_t m_Rng = 0x9E3779B9u;

    VoxelGI::Clipmap m_Clipmap;
    VoxelGI::SlotGrid m_Grid;
    std::vector<SlotInfo> m_Slots;
    std::vector<std::uint32_t> m_Query;
    std::vector<std::uint32_t> m_WaitingUpload; // slots with a mesh or colour map not on the GPU yet: re-marked once all are
    const World* m_World = nullptr;
    int m_LogConsumer = -1;
    GpuScene::ChangeLog m_Log;

    struct Job {
        std::uint32_t Draw[4];  // slot, first index, triangle count, base vertex
        std::int32_t RegionMin[4]; // w: level
        std::int32_t RegionMax[4]; // w: flags
        float Color[4];         // a: triplanar scale
        float UV[4];            // tiling, offset
        std::uint32_t Map[4];   // bindless handles (lo, hi): albedo map, metallic map
        float Surface[4];       // x: metallic factor
        float Emissive[4];      // rgb: emissive colour x strength
        std::uint32_t Map2[4];  // bindless handle (lo, hi): emissive map
    };
    static_assert(sizeof(Job) == 144, "Voxelize.comp.glsl VoxJob is 144 bytes, std430");
    struct JobKey {
        unsigned Vbo = 0, Ebo = 0;
    };
    std::vector<Job> m_Jobs;
    std::vector<JobKey> m_JobKeys;

    unsigned m_Albedo = 0, m_Normal = 0, m_Coverage = 0, m_Emissive = 0, m_Radiance = 0, m_RadianceNeg = 0;
    std::uint32_t m_LightFrame = 0;
    float m_DebugExposure = 1.0f;
    unsigned m_JobBuffer = 0;
    std::size_t m_JobCapacity = 0;
    unsigned m_EmptyVao = 0;
    VoxelGI::ClipmapConfig m_Cfg;
    std::unique_ptr<Shader> m_ClearShader, m_VoxelizeShader, m_LightShader, m_DebugShader;
    Stats m_Stats;
};
