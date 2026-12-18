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
#include "gl.h"

#include <algorithm>
#include <cmath>
#include <numeric>

using namespace VoxelGI;

namespace {
constexpr int kJobVertexColor = 1, kJobTriplanar = 2, kJobCutout = 4, kJobMap = 8, // Voxelize.comp.glsl
              kJobMetalMapB = 16, kJobMetalMapR = 32, kJobEmissive = 64, kJobEmissiveMap = 128;
constexpr unsigned kBindVertices = 41, kBindIndices = 42, kBindXforms = 43, kBindJobs = 44;
} // namespace

VoxelScene::VoxelScene() = default;
VoxelScene::~VoxelScene() { Release(); }

void VoxelScene::Release() {
    const unsigned textures[5] = {m_Albedo, m_Normal, m_Coverage, m_Emissive, m_Radiance};
    if (m_Albedo) glDeleteTextures(5, textures);
    m_Albedo = m_Normal = m_Coverage = m_Emissive = m_Radiance = 0;
    if (m_JobBuffer) glDeleteBuffers(1, &m_JobBuffer);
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
    {
        const float zero[4] = {0.0f, 0.0f, 0.0f, 0.0f};
        glClearTexImage(m_Radiance, 0, GL_RGBA, GL_FLOAT, zero);
    }
    glCreateBuffers(1, &m_JobBuffer);
    glCreateVertexArrays(1, &m_EmptyVao);
    const double mb = (double)r * r * r * m_Cfg.Levels * 24.0 / (1024.0 * 1024.0);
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

void VoxelScene::Update(World& world, const glm::vec3& eye, const LightBuffer* lights) {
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

    if (lights) LightVoxels(world, *lights);
}

// Phase 2: the light each voxel sends back out (VoxelLight.comp.glsl). Levels 0 and 1, where the player is, relight
// half their voxels a frame (a moving flashlight's bounce lags a frame); the coarser ones a quarter.
void VoxelScene::LightVoxels(const World& world, const LightBuffer& lights) {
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
    const unsigned groups = (unsigned)(m_Cfg.Resolution + 3) / 4;
    for (int l = 0; l < m_Cfg.Levels; ++l) {
        const int phases = l < 2 ? 2 : 4;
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
