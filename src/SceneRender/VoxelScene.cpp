#include "VoxelScene.h"

#include "Bindless.h"
#include "Components.h"
#include "GLStateCache.h"
#include "Log.h"
#include "Material.h"
#include "MaterialTable.h"
#include "MaterialAsset.h"
#include "Model.h"
#include "ModelMesh.h"
#include "Profiler.h"
#include "Renderer.h"
#include "SceneRenderer.h"
#include "Shader.h"
#include "ShaderLibrary.h"
#include "Texture.h"
#include "World.h"
#include "LightBuffer.h"
#include "GIVolumes.h"
#include "GIData.h"
#include "IblProbe.h"
#include <glm/gtc/quaternion.hpp>
#include "gl.h"

#include <algorithm>
#include <cmath>
#include <numeric>

using namespace VoxelGI;

namespace {
constexpr int kJobVertexColor = 1, kJobTriplanar = 2, kJobCutout = 4, kJobMap = 8, // Voxelize.comp.glsl
              kJobMetalMapB = 16, kJobMetalMapR = 32, kJobEmissive = 64, kJobEmissiveMap = 128;
constexpr unsigned kBindVertices = 41, kBindIndices = 42, kBindXforms = 43, kBindJobs = 44, kBindProbes = 45,
                   kBindLevelLights = 46, kBindLightTargets = 47;
} // namespace

VoxelScene::VoxelScene() = default;
VoxelScene::~VoxelScene() { Release(); }

void VoxelScene::Release() {
    const unsigned textures[6] = {m_Albedo, m_Normal, m_Coverage, m_Emissive, m_Radiance, m_RadianceNeg};
    if (m_Albedo) glDeleteTextures(6, textures);
    m_Albedo = m_Normal = m_Coverage = m_Emissive = m_Radiance = m_RadianceNeg = 0;
    if (m_JobBuffer) glDeleteBuffers(1, &m_JobBuffer);
    if (m_ProbeBuffer) glDeleteBuffers(1, &m_ProbeBuffer);
    if (m_LevelLightBuffer) glDeleteBuffers(1, &m_LevelLightBuffer);
    m_LevelLightBuffer = 0;
    if (m_LightTargetBuffer) glDeleteBuffers(1, &m_LightTargetBuffer);
    m_LightTargetBuffer = 0;
    m_ProbeBuffer = 0;
    m_ProbeCapacity = 0;
    m_Probes.clear();
    m_ProbeTraced.clear();
    m_ProbeGeneration = ~0u;
    m_JobBuffer = 0;
    m_JobCapacity = 0;
    if (m_EmptyVao) glDeleteVertexArrays(1, &m_EmptyVao);
    m_EmptyVao = 0;
    m_Slots.clear();
    m_Grid.Clear();
    m_WaitingUpload.clear();
    m_World = nullptr;
    m_Clipmap.Configure(m_Cfg); // forgets where the levels were
}

void VoxelScene::EnsureResources(const ClipmapConfig& cfg) {
    if (!m_ClearShader) {
        m_ClearShader = std::make_unique<Shader>(ShaderLibrary::ReadFileRequired("VoxelClear.comp.glsl"), "VoxelClear");
        m_VoxelizeShader = std::make_unique<Shader>(ShaderLibrary::ReadFileRequired("Voxelize.comp.glsl"), "Voxelize");
        m_LightCullShader = std::make_unique<Shader>(ShaderLibrary::ReadFileRequired("VoxelLightCull.comp.glsl"), "VoxelLightCull");
        m_ProbeShader = std::make_unique<Shader>(ShaderLibrary::ReadFileRequired("GIProbeTrace.comp.glsl"), "GIProbeTrace");
        m_LightShader = std::make_unique<Shader>(ShaderLibrary::ReadFileRequired("VoxelLight.comp.glsl"), "VoxelLight");
        m_DebugShader = std::make_unique<Shader>(ShaderLibrary::ReadFileRequired("Fullscreen.vert.glsl"),
                                                 ShaderLibrary::ReadFileRequired("VoxelDebug.frag.glsl"), "VoxelDebug");
    }
    Release();
    m_Cfg = cfg;
    m_Clipmap.Configure(cfg);
    m_Cfg = m_Clipmap.Config(); // as clamped
    const int r = m_Cfg.Resolution;
    unsigned textures[4] = {0, 0, 0, 0};
    glCreateTextures(GL_TEXTURE_3D, 4, textures);
    for (unsigned t : textures) {
        glTextureStorage3D(t, 1, GL_R32UI, r, r, r * m_Cfg.Levels);
        const unsigned zero = 0;
        glClearTexImage(t, 0, GL_RED_INTEGER, GL_UNSIGNED_INT, &zero);
    }
    m_Albedo = textures[0];
    m_Normal = textures[1];
    m_Coverage = textures[2];
    m_Emissive = textures[3];
    // Phase 2: the light each voxel sends back out (VoxelLight.comp.glsl), HDR; a: its coverage.
    glCreateTextures(GL_TEXTURE_3D, 1, &m_Radiance);
    glTextureStorage3D(m_Radiance, 1, GL_RGBA16F, r, r, r * m_Cfg.Levels);
    // A thin wall's other side (its - side along VoxFaceAxis; the + side is in m_Radiance), read only for such voxels.
    glCreateTextures(GL_TEXTURE_3D, 1, &m_RadianceNeg);
    glTextureStorage3D(m_RadianceNeg, 1, GL_RGBA16F, r, r, r * m_Cfg.Levels);
    {
        const float zero[4] = {0.0f, 0.0f, 0.0f, 0.0f};
        glClearTexImage(m_Radiance, 0, GL_RGBA, GL_FLOAT, zero);
        glClearTexImage(m_RadianceNeg, 0, GL_RGBA, GL_FLOAT, zero);
    }
    glCreateBuffers(1, &m_JobBuffer);
    glCreateVertexArrays(1, &m_EmptyVao);
    const double mb = (double)r * r * r * m_Cfg.Levels * 32.0 / (1024.0 * 1024.0);
    Log::Info("[Live GI] voxel clipmap: " + std::to_string(m_Cfg.Levels) + " levels of " + std::to_string(r) + "^3, " +
              std::to_string(m_Cfg.BaseVoxel) + " m voxels at level 0, " + std::to_string((int)(mb + 0.5)) + " MB");
}

void VoxelScene::SetLayoutUniforms(Shader& program) const {
    program.SetInt("uVoxRes", m_Cfg.Resolution);
    program.SetInt("uVoxLevels", m_Cfg.Levels);
    program.SetFloat("uVoxBase", m_Cfg.BaseVoxel);
    GLint origins[kMaxLevels * 4] = {};
    for (int l = 0; l < m_Cfg.Levels; ++l) {
        const glm::ivec3 o = m_Clipmap.Origin(l);
        origins[l * 4 + 0] = o.x;
        origins[l * 4 + 1] = o.y;
        origins[l * 4 + 2] = o.z;
    }
    const int loc = glGetUniformLocation(program.Program(), "uVoxOrigin");
    if (loc >= 0) glUniform4iv(loc, kMaxLevels, origins);
}

void VoxelScene::BindImages(bool write) const {
    const GLenum access = write ? GL_READ_WRITE : GL_READ_ONLY;
    glBindImageTexture(0, m_Albedo, 0, GL_TRUE, 0, access, GL_R32UI);
    glBindImageTexture(1, m_Normal, 0, GL_TRUE, 0, access, GL_R32UI);
    glBindImageTexture(2, m_Coverage, 0, GL_TRUE, 0, access, GL_R32UI);
    glBindImageTexture(3, m_Emissive, 0, GL_TRUE, 0, access, GL_R32UI);
    glBindImageTexture(4, m_Radiance, 0, GL_TRUE, 0, GL_READ_WRITE, GL_RGBA16F);
    glBindImageTexture(6, m_RadianceNeg, 0, GL_TRUE, 0, GL_READ_WRITE, GL_RGBA16F);
}

bool VoxelScene::BindForRead(Shader& program) const {
    if (!Active() || !m_Clipmap.Placed()) return false;
    program.Bind();
    SetLayoutUniforms(program);
    BindImages(false);
    return true;
}

bool VoxelScene::Eligible(World& world, std::uint32_t slot, glm::vec3& mn, glm::vec3& mx) {
    SceneSlot s;
    if (!ReadSceneSlot(slot, s)) return false;
    if (!s.Alive || !s.Renderable || !s.Mesh || !s.Bounded) return false;
    if (s.Flags & kSlotFlagTransparent) return false;
    const entt::entity e = s.Entity;
    if (e == entt::null || !world.Registry.valid(e)) return false;
    if (world.Registry.any_of<PlayerBodyTag>(e)) return false;
    // What blocks light for the shadows blocks it for GI: a renderable that casts no shadow (the first-person arms and
    // gun, which follow the camera every frame) stays out of the voxels too.
    if (s.Renderable->CastShadows == RenderableComponent::ShadowCasting::Off) return false;
    // Only skinned meshes: nothing to voxelize (BuildJobs skips them), and their pose changes every frame.
    bool anyRigid = false;
    for (int i = 0; i < s.Mesh->MeshCount() && !anyRigid; ++i) anyRigid = !s.Mesh->Mesh(i).Skinned();
    if (!anyRigid) return false;
    // A LOD group's levels are its first four children: only the last of them is voxelized (the voxels are coarser
    // than any level's detail, and one level keeps a tree from being voxelized four times over).
    if (const auto* h = world.Registry.try_get<HierarchyComponent>(e); h && h->Parent != entt::null &&
                                                                     world.Registry.valid(h->Parent) &&
                                                                     world.Registry.all_of<LODGroupComponent>(h->Parent)) {
        if (const auto* ph = world.Registry.try_get<HierarchyComponent>(h->Parent)) {
            const int levels = std::min((int)ph->Children.size(), 4);
            const auto it = std::find(ph->Children.begin(), ph->Children.end(), e);
            const int index = it == ph->Children.end() ? -1 : (int)(it - ph->Children.begin());
            if (index >= 0 && index < levels - 1) return false;
        }
    }
    mn = s.WorldMin;
    mx = s.WorldMax;
    return true;
}

void VoxelScene::RefreshSlot(World& world, std::uint32_t slot) {
    if (slot >= m_Slots.size()) m_Slots.resize((std::size_t)slot + 1);
    SlotInfo& info = m_Slots[slot];
    glm::vec3 mn, mx;
    info.Tracked = Eligible(world, slot, mn, mx);
    if (info.Tracked) {
        info.Min = mn;
        info.Max = mx;
        m_Grid.Set(slot, mn, mx);
    } else {
        m_Grid.Remove(slot);
    }
}

void VoxelScene::RebuildSlots(World& world) {
    m_Grid.Clear();
    m_Slots.clear();
    m_WaitingUpload.clear();
    const std::uint32_t count = Renderer::Get().Scene().Count();
    m_Slots.resize(count);
    for (std::uint32_t i = 0; i < count; ++i) RefreshSlot(world, i);
}

void VoxelScene::ClearRegion(const Region& r) {
    if (r.Empty()) return;
    const glm::ivec3 size = r.Max - r.Min;
    m_ClearShader->SetInt("uLevel", r.Level);
    const GLint rmin[4] = {r.Min.x, r.Min.y, r.Min.z, 0}, rsize[4] = {size.x, size.y, size.z, 0};
    glUniform4iv(glGetUniformLocation(m_ClearShader->Program(), "uRegionMin"), 1, rmin);
    glUniform4iv(glGetUniformLocation(m_ClearShader->Program(), "uRegionSize"), 1, rsize);
    m_ClearShader->DispatchCompute((unsigned)(size.x + 3) / 4, (unsigned)(size.y + 3) / 4, (unsigned)(size.z + 3) / 4);
}

namespace {
// A material's colour map still on its way (decoded on a worker, uploaded later, or not handed to the material yet):
// voxelizing now would bake the bare base colour (often white) for good, so the slot waits and is voxelized again.
bool MapWaiting(const Texture* t) { return t && (t->IsPendingUpload() || t->GLHandle() == 0); }
bool AlbedoMapWaiting(const Material& mat, const MaterialAsset* asset) {
    if (MapWaiting(mat.MetallicRoughnessMap.get()) || MapWaiting(mat.MetallicMap.get())) return true;
    if (mat.AlbedoMap) return MapWaiting(mat.AlbedoMap.get());
    return asset && !asset->AlbedoMapPath.empty();
}
} // namespace

// Everything a slot's voxels are built from is on the GPU: its meshes and their colour maps.
bool VoxelScene::SlotReady(World& world, std::uint32_t slot) {
    SceneSlot s;
    if (!ReadSceneSlot(slot, s) || !s.Mesh || !s.Renderable) return true; // gone: nothing to wait for
    const MaterialSlots& overrides = world.MaterialsOf(*s.Renderable);
    for (int i = 0; i < s.Mesh->MeshCount(); ++i) {
        const ModelMesh& mesh = s.Mesh->Mesh(i);
        if (mesh.NeedsUpload()) return false;
        const MaterialAsset* asset = i < (int)overrides.size() ? overrides[(std::size_t)i].get() : nullptr;
        if (AlbedoMapWaiting(asset ? asset->Mat : mesh.Mat, asset)) return false;
    }
    return true;
}

std::uint64_t VoxelScene::BuildJobs(World& world, const Region& r) {
    const float vs = m_Clipmap.VoxelSize(r.Level);
    m_Grid.Query(glm::vec3(r.Min) * vs, glm::vec3(r.Max) * vs, m_Query);
    std::uint64_t triangles = 0;
    const bool bindless = MaterialTable::MapsBindless(); // Voxelize.comp.glsl samples maps exactly then
    SceneSlot s;
    for (std::uint32_t slot : m_Query) {
        if (!ReadSceneSlot(slot, s) || !s.Mesh || !s.Renderable) continue;
        const MaterialSlots& overrides = world.MaterialsOf(*s.Renderable);
        bool waiting = false;
        for (int i = 0; i < s.Mesh->MeshCount(); ++i) {
            const ModelMesh& mesh = s.Mesh->Mesh(i);
            if (mesh.Skinned() || mesh.IndexCount() < 3) continue;
            if (mesh.NeedsUpload() || mesh.VertexBuffer() == 0 || mesh.IndexBuffer() == 0) {
                waiting = true;
                continue;
            }
            const MaterialAsset* asset = i < (int)overrides.size() ? overrides[(std::size_t)i].get() : nullptr;
            if (asset && asset->RenderQueue == MaterialAsset::Queue::Transparent) continue;
            const Material& mat = asset ? asset->Mat : mesh.Mat;
            if (AlbedoMapWaiting(mat, asset)) waiting = true; // voxelized now with what there is, again once it lands
            const MeshArena::Range& range = mesh.ArenaRange();

            Job job{};
            job.Draw[0] = slot;
            job.Draw[1] = range.Page != 0 ? range.FirstIndex : 0u;
            job.Draw[2] = mesh.IndexCount() / 3u;
            job.Draw[3] = range.Page != 0 ? range.BaseVertex : 0u;
            job.RegionMin[0] = r.Min.x;
            job.RegionMin[1] = r.Min.y;
            job.RegionMin[2] = r.Min.z;
            job.RegionMin[3] = r.Level;
            job.RegionMax[0] = r.Max.x;
            job.RegionMax[1] = r.Max.y;
            job.RegionMax[2] = r.Max.z;
            int flags = 0;
            if (mat.UseVertexColor) flags |= kJobVertexColor;
            if (mat.Triplanar) flags |= kJobTriplanar;
            if (mat.AlphaClip || (asset && asset->RenderQueue == MaterialAsset::Queue::AlphaTest)) flags |= kJobCutout;
            if (bindless && mat.AlbedoMap && mat.AlbedoMap->GLHandle() != 0) {
                const std::uint64_t handle = Bindless::HandleFor(mat.AlbedoMap->GLHandle());
                if (handle) {
                    flags |= kJobMap;
                    job.Map[0] = (std::uint32_t)(handle & 0xffffffffu);
                    job.Map[1] = (std::uint32_t)(handle >> 32);
                }
            }
            // GI bounces the diffuse part only: a metal's colour goes into its reflection, not into light it scatters.
            job.Surface[0] = mat.Metallic;
            {
                const Texture* metal = mat.MetallicRoughnessMap ? mat.MetallicRoughnessMap.get() : mat.MetallicMap.get();
                if (bindless && metal && metal->GLHandle() != 0) {
                    const std::uint64_t handle = Bindless::HandleFor(metal->GLHandle());
                    if (handle) {
                        flags |= mat.MetallicRoughnessMap ? kJobMetalMapB : kJobMetalMapR;
                        job.Map[2] = (std::uint32_t)(handle & 0xffffffffu);
                        job.Map[3] = (std::uint32_t)(handle >> 32);
                    }
                }
            }
            // Phase 2: what it emits (colour x strength, the map scaling it).
            {
                const glm::vec3 e = mat.EmissiveColor * mat.EmissiveStrength;
                const bool emits = glm::max(e.x, glm::max(e.y, e.z)) > 1e-4f;
                if (emits) {
                    flags |= kJobEmissive;
                    job.Emissive[0] = e.x;
                    job.Emissive[1] = e.y;
                    job.Emissive[2] = e.z;
                    if (bindless && mat.EmissiveMap && mat.EmissiveMap->GLHandle() != 0) {
                        const std::uint64_t handle = Bindless::HandleFor(mat.EmissiveMap->GLHandle());
                        if (handle) {
                            flags |= kJobEmissiveMap;
                            job.Map2[0] = (std::uint32_t)(handle & 0xffffffffu);
                            job.Map2[1] = (std::uint32_t)(handle >> 32);
                        }
                    }
                }
            }
            job.RegionMax[3] = flags;
            job.Color[0] = mat.BaseColor.r;
            job.Color[1] = mat.BaseColor.g;
            job.Color[2] = mat.BaseColor.b;
            job.Color[3] = mat.TriplanarScale;
            job.UV[0] = mat.UVTiling.x;
            job.UV[1] = mat.UVTiling.y;
            job.UV[2] = mat.UVOffset.x;
            job.UV[3] = mat.UVOffset.y;
            m_Jobs.push_back(job);
            m_JobKeys.push_back(JobKey{mesh.VertexBuffer(), mesh.IndexBuffer()});
            triangles += job.Draw[2];
        }
        if (waiting && std::find(m_WaitingUpload.begin(), m_WaitingUpload.end(), slot) == m_WaitingUpload.end())
            m_WaitingUpload.push_back(slot);
    }
    return triangles;
}

void VoxelScene::Dispatch() {
    if (m_Jobs.empty()) return;
    // One dispatch per vertex/index buffer pair (an arena page holds many meshes): the jobs sorted by it.
    std::vector<std::uint32_t> order(m_Jobs.size());
    std::iota(order.begin(), order.end(), 0u);
    std::stable_sort(order.begin(), order.end(), [&](std::uint32_t a, std::uint32_t b) {
        const JobKey& ka = m_JobKeys[a];
        const JobKey& kb = m_JobKeys[b];
        return ka.Vbo != kb.Vbo ? ka.Vbo < kb.Vbo : ka.Ebo < kb.Ebo;
    });
    std::vector<Job> sorted(m_Jobs.size());
    for (std::size_t i = 0; i < order.size(); ++i) sorted[i] = m_Jobs[order[i]];
    const std::size_t bytes = sorted.size() * sizeof(Job);
    if (bytes > m_JobCapacity) {
        m_JobCapacity = std::max<std::size_t>(bytes, m_JobCapacity * 2);
        glNamedBufferData(m_JobBuffer, (GLsizeiptr)m_JobCapacity, nullptr, GL_STREAM_DRAW);
    }
    glNamedBufferSubData(m_JobBuffer, 0, (GLsizeiptr)bytes, sorted.data());

    Shader& sh = *m_VoxelizeShader;
    sh.Bind();
    SetLayoutUniforms(sh);
    BindImages(true);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kBindXforms, Renderer::Get().Scene().XformBuffer());
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kBindJobs, m_JobBuffer);
    const int jobBase = glGetUniformLocation(sh.Program(), "uJobBase");
    std::size_t first = 0;
    while (first < order.size()) {
        const JobKey key = m_JobKeys[order[first]];
        std::size_t last = first + 1;
        while (last < order.size() && m_JobKeys[order[last]].Vbo == key.Vbo && m_JobKeys[order[last]].Ebo == key.Ebo) ++last;
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kBindVertices, key.Vbo);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kBindIndices, key.Ebo);
        glUniform1i(jobBase, (GLint)first);
        sh.DispatchCompute((unsigned)(last - first), 1, 1);
        first = last;
    }
}

void VoxelScene::Update(World& world, const glm::vec3& eye, const LightBuffer* lights, GIVolumes* gi,
                        const IblProbe* ibl) {
    m_Stats = {};
    const bool want = world.Render.LiveGIEnabled && GpuScene::Enabled();
    if (!want) {
        if (Active()) Release();
        return;
    }
    PROFILE_SCOPE("Live GI Voxels");
    PROFILE_GPU_SCOPE("Live GI Voxels");
    const ClipmapConfig cfg = ConfigForQuality(world.Render.LiveGIQuality);
    bool fresh = false;
    if (!Active() || cfg != m_Cfg) {
        EnsureResources(cfg);
        fresh = true;
    }
    GpuScene& scene = Renderer::Get().Scene();
    if (!scene.SyncOnce(world)) return;
    if (m_LogConsumer < 0) m_LogConsumer = scene.AddChangeLogConsumer();
    scene.TakeChangeLog(world, m_Log, m_LogConsumer);

    // What this frame changed: cleared at once (stale voxels never outlive the frame that moved them), voxelized as the
    // budget allows.
    std::vector<Region> clear;
    if (fresh || m_Log.All || m_World != &world) {
        m_World = &world;
        RebuildSlots(world);
        if (m_Clipmap.Placed()) {
            for (int l = 0; l < m_Cfg.Levels; ++l) clear.push_back(m_Clipmap.LevelBox(l));
            m_Clipmap.MarkAll();
        }
    } else {
        for (const GpuScene::SlotChange& c : m_Log.Changes) {
            // Where it was is in the change's box (GpuScene::LogChange joins before and after).
            const bool wasTracked = c.Slot < m_Slots.size() && m_Slots[c.Slot].Tracked;
            RefreshSlot(world, c.Slot);
            // Neither before nor now in the voxels (the player's body, a skinned character, a light's helper...):
            // nothing to clear or redo. These moved every frame in Play and re-voxelized the area around the player.
            if (!wasTracked && !m_Slots[c.Slot].Tracked) {
                ++m_Stats.IgnoredChanges;
                continue;
            }
            ++m_Stats.Changes;
            if (c.Bounded) {
                m_Clipmap.MarkWorldBox(c.Min, c.Max, &clear);
            } else {
                for (int l = 0; l < m_Cfg.Levels; ++l) clear.push_back(m_Clipmap.LevelBox(l));
                m_Clipmap.MarkAll();
            }
        }
    }
    // Meshes or colour maps that weren't on the GPU when their region was voxelized: their slot again, once all are.
    for (std::size_t i = 0; i < m_WaitingUpload.size();) {
        const std::uint32_t slot = m_WaitingUpload[i];
        if (!SlotReady(world, slot)) {
            ++i;
            continue;
        }
        if (slot < m_Slots.size() && m_Slots[slot].Tracked)
            m_Clipmap.MarkWorldBox(m_Slots[slot].Min, m_Slots[slot].Max);
        m_WaitingUpload[i] = m_WaitingUpload.back();
        m_WaitingUpload.pop_back();
    }
    m_Clipmap.Recenter(eye, &clear);

    // Clear what moved, then voxelize queued regions (each cleared again first: voxelizing is then idempotent).
    m_Jobs.clear();
    m_JobKeys.clear();
    std::uint64_t triangles = 0;
    std::vector<Region> work;
    while (m_Clipmap.Pending() > 0 && triangles < kTriangleBudget && (int)m_Jobs.size() < kMaxJobs) {
        const std::size_t had = work.size();
        m_Clipmap.TakeRegions(1, work); // one piece
        for (std::size_t i = had; i < work.size(); ++i) triangles += BuildJobs(world, work[i]);
    }
    m_ClearShader->Bind();
    SetLayoutUniforms(*m_ClearShader);
    BindImages(true);
    for (const Region& r : clear) ClearRegion(r);
    for (const Region& r : work) ClearRegion(r);
    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT);
    Dispatch();
    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT);
    GLStateCache::Invalidate(); // programs, buffers and image units changed behind the cache

    m_Stats.Regions = (int)work.size();
    m_Stats.Jobs = (int)m_Jobs.size();
    m_Stats.Triangles = triangles;
    m_Stats.PendingVoxels = m_Clipmap.PendingVoxels();
    m_Stats.WaitingSlots = m_WaitingUpload.size();
    m_Stats.Slots = m_Grid.Size();

    if (lights) LightVoxels(world, *lights, gi);
    if (gi && gi->Live()) UpdateProbes(world, eye, *gi, ibl);
}

// Phase 2: the light each voxel sends back out (VoxelLight.comp.glsl). Levels 0 and 1, where the player is, relight
// half their voxels a frame (a moving flashlight's bounce lags a frame); the coarser ones a quarter.
void VoxelScene::LightVoxels(const World& world, const LightBuffer& lights, GIVolumes* gi) {
    if (!m_Clipmap.Placed()) return;
    PROFILE_GPU_SCOPE("Live GI Voxel Light");
    m_DebugExposure = std::pow(2.0f, world.Render.ExposureEV);
    ++m_LightFrame;
    lights.Bind(0); // the lights (0) and their IES profiles (14)
    Shader& sh = *m_LightShader;
    sh.Bind();
    SetLayoutUniforms(sh);
    BindImages(false);
    sh.SetFloat("uEmissiveScale", kEmissiveScale);
    sh.SetInt("uMaxShadowSteps", kMaxShadowSteps);
    // More bounces: the probes' light at each voxel (last frame's, phase 3) x its albedo.
    const bool bounce = gi && gi->Live() && gi->Atlas() != 0;
    sh.SetFloat("uBounceScale", bounce ? kBounceScale : 0.0f);
    if (bounce) {
        gi->SetProgramUniforms(sh);
        gi->BindResources();
    } else {
        sh.SetInt("uGIEnabled", 0);
    }
    // The lights each level can see (VoxelLightCull.comp.glsl), into binding 46.
    {
        const std::size_t bytes = sizeof(std::uint32_t) * (8 + (std::size_t)kMaxLevels * kMaxLevelLights);
        if (!m_LevelLightBuffer) {
            glCreateBuffers(1, &m_LevelLightBuffer);
            glNamedBufferData(m_LevelLightBuffer, (GLsizeiptr)bytes, nullptr, GL_DYNAMIC_DRAW);
        }
        const std::uint32_t zero = 0;
        glClearNamedBufferSubData(m_LevelLightBuffer, GL_R32UI, 0, 8 * sizeof(std::uint32_t), GL_RED_INTEGER, GL_UNSIGNED_INT, &zero);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kBindLevelLights, m_LevelLightBuffer);
        if (!m_LightTargetBuffer) {
            glCreateBuffers(1, &m_LightTargetBuffer);
            glNamedBufferData(m_LightTargetBuffer, (GLsizeiptr)(sizeof(float) * 4 * LightBuffer::kMaxLights), nullptr,
                              GL_DYNAMIC_DRAW);
        }
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kBindLightTargets, m_LightTargetBuffer);
        Shader& cull = *m_LightCullShader;
        cull.Bind();
        SetLayoutUniforms(cull);
        if (lights.Count() > 0) cull.DispatchCompute((unsigned)(lights.Count() + 63) / 64, 1, 1);
        glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
    }
    sh.Bind();
    const unsigned groups = (unsigned)(m_Cfg.Resolution + 3) / 4;
    for (int l = 0; l < m_Cfg.Levels; ++l) {
        // Near levels a quarter of their voxels a frame, level 2 an eighth, the coarse ones (the whole house, every
        // light in it: 66-72 of 72 at the living room) a sixteenth: they light what is 6+ m away, which the probes
        // only take in through their hysteresis anyway (voxel light was 1.4 ms there).
        const int phases = l < 2 ? 4 : (l == 2 ? 8 : 16);
        sh.SetInt("uLevel", l);
        sh.SetInt("uPhaseCount", phases);
        sh.SetInt("uPhase", (int)(m_LightFrame % (std::uint32_t)phases));
        sh.DispatchCompute(groups, groups, groups);
    }
    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
    GLStateCache::Invalidate();
}

void VoxelScene::DrawDebug(const glm::mat4& viewProj, const glm::vec3& eye, int mode) {
    if (!Active() || !m_Clipmap.Placed()) return;
    PROFILE_GPU_SCOPE("Live GI Voxel View");
    GLboolean depthTest = glIsEnabled(GL_DEPTH_TEST);
    GLboolean depthWrite = GL_TRUE;
    glGetBooleanv(GL_DEPTH_WRITEMASK, &depthWrite);
    glDisable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    Shader& sh = *m_DebugShader;
    sh.Bind();
    SetLayoutUniforms(sh);
    BindImages(false);
    sh.SetMat4("uInvViewProj", glm::inverse(viewProj));
    sh.SetVec3("uEye", eye);
    sh.SetInt("uMode", mode);
    sh.SetFloat("uMinCoverage", 0.3f);
    sh.SetFloat("uExposure", m_DebugExposure);
    glBindVertexArray(m_EmptyVao);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glBindVertexArray(0);
    if (depthTest) glEnable(GL_DEPTH_TEST);
    glDepthMask(depthWrite);
    GLStateCache::Invalidate();
}

// Phase 3: the GI Volumes' probes, traced through the lit voxels into the volumes' atlas bricks (GIProbeTrace.comp.glsl).
// Probes in volumes near the camera are traced most (kNearProbesPerFrame a frame, round robin), the rest a few a frame.
void VoxelScene::UpdateProbes(const World& world, const glm::vec3& eye, GIVolumes& gi, const IblProbe* ibl) {
    if (!m_Clipmap.Placed() || !gi.Atlas()) return;
    PROFILE_GPU_SCOPE("Live GI Probes");
    const auto& vols = gi.Volumes();
    if (gi.AtlasGeneration() != m_ProbeGeneration || vols.size() != m_ProbeVolumeCount) {
        m_ProbeGeneration = gi.AtlasGeneration();
        m_ProbeVolumeCount = vols.size();
        m_Probes.clear();
        for (std::size_t v = 0; v < vols.size(); ++v) {
            const GIVolumes::Volume& vol = vols[v];
            const glm::ivec3 o = gi.BrickOrigin(v);
            for (int z = 0; z < vol.Dims.z; ++z)
                for (int y = 0; y < vol.Dims.y; ++y)
                    for (int x = 0; x < vol.Dims.x; ++x) {
                        const glm::ivec3 ijk(x, y, z);
                        // Face probes a little inside, in open air (the baker's nudge, without its furniture test).
                        const glm::vec3 nudge = GI::FaceProbeNudge(ijk, vol.Dims, vol.Bounds.Half, 0.1f);
                        const glm::vec3 local = GI::ProbeLocal(ijk, vol.Dims, vol.Bounds.Half) + nudge;
                        const glm::vec3 pos = vol.Bounds.ToWorld(local);
                        // The way into the box, for the shader to step a probe still in its wall's voxel out of it.
                        const glm::vec3 in = pos - vol.Bounds.ToWorld(local - nudge);
                        const float inLen = glm::length(in);
                        ProbeRef ref{pos, inLen > 1e-5f ? in / inLen : glm::vec3(0.0f), o + ijk, vol.Dims.z, (int)v};
                        m_Probes.push_back(ref);
                    }
        }
        m_ProbeTraced.assign(m_Probes.size(), 0);
        m_NearCursor = m_FarCursor = 0;
    }
    if (m_Probes.empty()) return;

    // This frame's batch: the next probes of near volumes, then of the rest.
    std::vector<std::uint8_t> nearVol(vols.size(), 0);
    for (std::size_t v = 0; v < vols.size(); ++v) {
        const glm::vec3 c = glm::clamp(eye, vols[v].WorldMin, vols[v].WorldMax);
        nearVol[v] = glm::distance(c, eye) <= kNearProbeMetres ? 1 : 0;
    }
    // The eye moved into another volume: the clipmap's fine levels now cover the rooms around it, whose probes had
    // traced them through coarser, flatter levels. Their next trace mostly replaces their history (w 2 below):
    // otherwise a room came up ~20% too bright for a second after walking in (round 12).
    int eyeVolume = -1;
    for (std::size_t v = 0; v < vols.size(); ++v)
        if (glm::all(glm::greaterThanEqual(eye, vols[v].WorldMin)) && glm::all(glm::lessThanEqual(eye, vols[v].WorldMax))) {
            eyeVolume = (int)v;
            break;
        }
    if (eyeVolume != m_EyeVolume) {
        m_EyeVolume = eyeVolume;
        for (std::size_t i = 0; i < m_Probes.size(); ++i) {
            const GIVolumes::Volume& vol = vols[(std::size_t)m_Probes[i].Volume];
            const glm::vec3 c = glm::clamp(eye, vol.WorldMin, vol.WorldMax);
            if (m_ProbeTraced[i] >= 2 && glm::distance(c, eye) <= kRefreshMetres) m_ProbeTraced[i] = 1;
        }
    }
    m_ProbeBatch.clear();
    auto add = [&](std::size_t i, bool wantNear, bool eyeVol = false) {
            const ProbeRef& p = m_Probes[i];
            LiveProbe lp{};
            lp.Position[0] = p.Position.x;
            lp.Position[1] = p.Position.y;
            lp.Position[2] = p.Position.z;
            // w: 1 never traced (no history), 2 near now but last traced from afar, through the coarse levels (its
            // history mostly replaced: walking into a room, its probes held the coarse levels' flatter, brighter light
            // and the room came up 16-21% too bright for half a second, round 11), 0 history as usual.
            // 3: the trace after that, half its history replaced too: one 75% step left the room ~6% off for 2 s
            // (the walk into the den), and replacing it all in one trace shows 64 rays' noise as blotches.
            const std::uint8_t was = m_ProbeTraced[i];
            lp.Position[3] = was == 0 ? 1.0f : (wantNear && was == 1 ? 2.0f : (wantNear && was == 3 ? 3.0f : 0.0f));
            m_ProbeTraced[i] = !wantNear ? 1 : (was == 1 ? 3 : 2); // 1 far, 2 near, 3 near after one refresh trace
            if (eyeVol) lp.Position[3] += 10.0f; // traced every frame: GIProbeTrace blends it with uEyeHysteresis
            lp.Texel[0] = p.Texel.x;
            lp.Texel[1] = p.Texel.y;
            lp.Texel[2] = p.Texel.z;
            lp.Texel[3] = p.Depth;
            lp.Inward[0] = p.Inward.x;
            lp.Inward[1] = p.Inward.y;
            lp.Inward[2] = p.Inward.z;
            lp.Inward[3] = kProbeRelocateMetres;
            m_ProbeBatch.push_back(lp);
    };
    // The volume the eye is in: every probe, every frame (~1-2k, a few hundredths of a ms). Its light loops through
    // the voxels' bounce, and traced every ~5 frames behind the hysteresis that loop took ~2 s to settle after
    // walking in (the den arrived 5-6% bright, motion capture); every frame it settles in a fraction of that, and
    // the room you stand in, the one you look at most, gets the most rays.
    int eyeTaken = 0;
    if (eyeVolume >= 0) {
        for (std::size_t i = 0; i < m_Probes.size() && eyeTaken < kEyeProbesPerFrame; ++i)
            if (m_Probes[i].Volume == eyeVolume) {
                add(i, true, true);
                ++eyeTaken;
            }
    }
    auto take = [&](std::size_t& cursor, bool wantNear, int budget) {
        const std::size_t n = m_Probes.size();
        for (std::size_t seen = 0; seen < n && budget > 0; ++seen) {
            const std::size_t i = cursor;
            cursor = (cursor + 1) % n;
            const ProbeRef& p = m_Probes[i];
            if ((nearVol[(std::size_t)p.Volume] != 0) != wantNear) continue;
            if (eyeTaken > 0 && p.Volume == eyeVolume) continue; // traced above
            add(i, wantNear);
            --budget;
        }
    };
    take(m_NearCursor, true, kNearProbesPerFrame);
    take(m_FarCursor, false, kFarProbesPerFrame);
    if (m_ProbeBatch.empty()) return;

    const std::size_t bytes = m_ProbeBatch.size() * sizeof(LiveProbe);
    if (!m_ProbeBuffer) glCreateBuffers(1, &m_ProbeBuffer);
    if (bytes > m_ProbeCapacity) {
        m_ProbeCapacity = std::max(bytes, m_ProbeCapacity * 2);
        glNamedBufferData(m_ProbeBuffer, (GLsizeiptr)m_ProbeCapacity, nullptr, GL_STREAM_DRAW);
    }
    glNamedBufferSubData(m_ProbeBuffer, 0, (GLsizeiptr)bytes, m_ProbeBatch.data());

    // A random turn of the ray set each frame: over a probe's updates its 64 rays cover the sphere.
    auto rnd = [this] {
        m_Rng ^= m_Rng << 13;
        m_Rng ^= m_Rng >> 17;
        m_Rng ^= m_Rng << 5;
        return (float)(m_Rng & 0xffffff) / 16777216.0f;
    };
    const float u1 = rnd(), u2 = rnd() * 6.2831853f, u3 = rnd() * 6.2831853f;
    const glm::quat q(std::sqrt(u1) * std::cos(u3), std::sqrt(1.0f - u1) * std::sin(u2), std::sqrt(1.0f - u1) * std::cos(u2),
                      std::sqrt(u1) * std::sin(u3));
    const glm::mat3 rot = glm::mat3_cast(glm::normalize(q));

    Shader& sh = *m_ProbeShader;
    sh.Bind();
    SetLayoutUniforms(sh);
    BindImages(false);
    glBindImageTexture(5, gi.Atlas(), 0, GL_TRUE, 0, GL_READ_WRITE, GL_RGBA16F);
    const bool sky = ibl && ibl->IsValid() && ibl->IrradianceMap() != 0;
    glBindTextureUnit(11, sky ? ibl->IrradianceMap() : 0);
    sh.SetFloat("uSkyScale", sky ? std::max(world.Render.SkyAmbientIntensity, 0.0f) : 0.0f);
    sh.SetMat4("uRayRotation", glm::mat4(rot));
    sh.SetFloat("uHysteresis", kProbeHysteresis);
    sh.SetFloat("uEyeHysteresis", kEyeProbeHysteresis);
    sh.SetInt("uMaxSteps", kMaxProbeSteps);
    sh.SetInt("uProbeBase", 0);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kBindProbes, m_ProbeBuffer);
    sh.DispatchCompute((unsigned)m_ProbeBatch.size(), 1, 1);
    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
    glBindImageTexture(5, 0, 0, GL_TRUE, 0, GL_READ_WRITE, GL_RGBA16F);
    GLStateCache::Invalidate();
    m_Stats.ProbesTraced = (int)m_ProbeBatch.size();
    m_Stats.ProbesTotal = m_Probes.size();
}
