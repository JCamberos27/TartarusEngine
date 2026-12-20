// SceneRenderer::RenderScene, stage by stage (SceneViewPass.h): one ViewPass per call holds the view's state, and
// Run() calls the stages in drawing order.
#include "SceneViewPass.h"
#include "OpaqueBatchKey.h"
#include "RenderFrameContext.h"

#include "World.h"
#include "Components.h"
#include "SkyAtmosphere.h"
#include "VolumetricFog.h"
#include "Shader.h"
#include "ReflectionProbeArray.h"
#include "GIVolumes.h"
#include "LightBuffer.h"
#include "ClusterGrid.h"
#include "DecalSystem.h"
#include "FxSpriteRenderer.h"
#include "HdrTarget.h"
#include "Ssao.h"
#include "MaterialAsset.h"
#include "MaterialTable.h"
#include "ShaderVariant.h"
#include "ProjectSettings.h"
#include "GrassRenderer.h"
#include "GpuScene.h"
#include "ImpostorRenderer.h"
#include "Renderer.h"
#include "GLStateCache.h"
#include "gl.h"
#include "Core/Profiler.h"
#include "Core/Env.h"
#include "Core/Jobs.h"
#include "TimeService.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>

// Per-run tally of how many meshes drew through each ShaderAsset variant key (audit #354). Read
// by --smoke-test to log which lobes actually rendered; harmless in normal runs.
namespace {
std::unordered_map<std::uint32_t, std::uint64_t> g_variantDrawCounts;
bool g_countVariants = false; // set by ResetVariantDrawCounts: only a run that reads the tally pays for it

bool Perspective(const glm::mat4& proj) { return std::abs(proj[3][3]) < 0.5f; }

// Each opaque command's material record as MaterialTable.glsl's uDrawMaterial (binding 40): through the instance ring
// like the commands, or (the ring can't take it) a buffer of its own, re-specified.
void UploadDrawMaterials(const std::vector<std::uint32_t>& records) {
    const std::size_t bytes = records.size() * sizeof(std::uint32_t);
    if (InstanceBuffer::UploadRange(40, records.data(), bytes)) return;
    GLuint& buffer = Renderer::Get().Rings().DrawMaterials;
    if (!buffer) glCreateBuffers(1, &buffer);
    glNamedBufferData(buffer, (GLsizeiptr)bytes, records.data(), GL_STREAM_DRAW);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 40, buffer);
}
} // namespace

namespace SceneRendererDebug {
const std::unordered_map<std::uint32_t, std::uint64_t>& VariantDrawCounts() { return g_variantDrawCounts; }
void ResetVariantDrawCounts() {
    g_variantDrawCounts.clear();
    g_countVariants = true;
}
}

void SceneRenderer::RenderScene(World& world, const RenderFrameContext& ctx,
                                const SceneRenderInputs& in, RenderStats* outStats) {
    ViewPass pass(*this, world, ctx, in);
    pass.Run();
    if (outStats) *outStats = pass.Stats();
}

SceneRenderer::ViewPass::ViewPass(SceneRenderer& renderer, World& world, const RenderFrameContext& ctx,
                                  const SceneRenderInputs& in)
    : m_R(renderer), m_World(world), m_Ctx(ctx), m_In(in), m_S(*renderer.m_Scratch), m_ModelShader(*in.modelShader) {
    m_Select = [this](const MaterialAsset* ma) { return SelectProgram(ma); };
    m_PerDraw = [this](Shader& prog) { PerDraw(prog); };
}

void SceneRenderer::ViewPass::Run() {
    PrepareView();
    { // scope limits PROFILE_SCOPE to the draws, not the view's setup above
    PROFILE_SCOPE("Scene Draw");
    PROFILE_GPU_SCOPE("Scene Draw"); // shared by both Scene-tab and Game-tab draws
    SetUpPrograms();
    BuildDrawLists();
    SortItems(m_S.DrawList, false);
    ReportTris();
    DepthPrepass();
    BuildBatches();
    DrawOpaque();
    DrawSky();
    // --- Transparent pass: back-to-front sorted, blended, no depth write -----------
    if (!m_S.TransparentList.empty()) {
        PROFILE_GPU_SCOPE("Transparent");
        DrawTransparentList(m_S.TransparentList);
    }
    // Effect sprites last (muzzle flash and smoke): depth-tested against everything above, blended, no depth write.
    // A probe's room capture keeps only the room.
    if (!m_Ctx.ProbeCapture && m_Ctx.DebugView == 0 && Perspective(m_Ctx.Proj) && Renderer::Get().Fx().Queued() > 0) {
        m_Stats.DrawCalls += Renderer::Get().Fx().Draw(m_Ctx.View, m_Ctx.Proj, m_Ctx.TxHdr,
                                                          [&](Shader& p) { m_R.ApplyFrameState(p, m_Fs); });
        m_R.BindFrameResources(m_Fs);
    }
    } // end "Scene Draw" profile scope
}

void SceneRenderer::ViewPass::PrepareView() {
    const SceneRenderInputs& in = m_In;
    const RenderFrameContext& ctx = m_Ctx;
    // The physical sky renders this view's aerial perspective and clouds up front (compute
    // passes, no FBO change): the model shader samples the aerial volume. The sky itself draws
    // after the opaque pass (DrawSky), only where no geometry landed.
    // With a depth pre-pass, the clouds wait for it (DepthPrepass): what the scene hides isn't marched.
    m_CloudsAfterDepth = in.skyAtmosphere && in.depthShader && ProjectSettings::Quality().DepthPrepass;
    if (in.skyAtmosphere) in.skyAtmosphere->RenderView(ctx.TxHdr, ctx.View, ctx.Proj, ctx.ViewPos, m_CloudsAfterDepth);

    FrameState gathered = m_R.GatherFrameState(m_World, ctx, in);
    // Grass Areas (GrassRenderer): gathered once a frame; scattered and drawn per view, never in a probe's room
    // capture, a debug view or an orthographic one.
    GrassRenderer& grass = Renderer::Get().Grass();
    grass.Gather(m_World);
    m_GrassOn = grass.HasAreas() && !ctx.ProbeCapture && ctx.DebugView == 0 && Perspective(ctx.Proj);
    // Clustered decals (docs/DECALS.md): this view's visible set, uploaded before the cluster cull
    // bins it. They need the froxel lists, so nothing without clustering (the previews) gets any.
    if (in.decals && in.decalCullShader && gathered.clusterOn) {
        PROFILE_SCOPE("Decal Prepare");
        DecalGrading grading;
        for (auto [e, g] : m_World.Registry.view<const DecalGradingComponent>().each()) {
            if (m_World.Registry.all_of<InactiveTag>(e)) continue;
            grading.Age = std::clamp(g.Age, 0.0f, 1.0f);
            grading.Wear = std::clamp(g.Wear, 0.0f, 1.0f);
            break; // the first one in the scene wins
        }
        gathered.decalCount = in.decals->Prepare(m_World, ctx.Proj * ctx.View, ctx.ViewPos,
                                                 ProjectSettings::Quality().DecalMaxDistance, grading, ctx.EditorView);
        in.decals->BindForCull();
    }
    m_Fs = gathered;
    m_ActiveFs = &m_Fs;
    const FrameState& fs = m_Fs;

    // Clustered-forward light culling (#120) — one compute dispatch per frame, before any
    // program that reads the froxel lists is bound.
    if (fs.clusterOn) {
        PROFILE_GPU_SCOPE("Cluster Cull");
        // The cull reads the lights at binding 0: this frame's, not whatever an editor preview (the material
        // preview, lit by its own fixed lights) left bound there - binned from those, every lamp went dark.
        in.lightBuffer->Bind(0);
        in.clusterGrid->Cull(*in.clusterBuildShader, *in.clusterCullShader, ctx.View, ctx.Proj,
                             fs.clusterNearZ, fs.clusterFarZ, fs.vp[2], fs.vp[3], in.decalCullShader, fs.decalCount);
    }

    // Froxel volumetric fog: inject + light this view's froxels (reading the cluster lists just
    // culled and this frame's shadow maps), then integrate them, before any program samples it.
    if (fs.volOn) {
        PROFILE_GPU_SCOPE("Volumetric Fog");
        m_R.m_Volumetrics->Render(fs);
        GLStateCache::Invalidate(); // it rebinds material units 6 and 7
    }

    // Bind the default program and push the common per-frame state onto it. Meshes with a linked
    // ShaderAsset select a variant program in the draw loop and get this same state via ApplyFrameState.
    m_R.UploadFrameUniforms(m_Fs);
    m_R.ApplyFrameState(m_ModelShader, fs);

    m_Stats.PointLights = std::max(0, in.frameLightCount - 1); // minus the directional sun
    m_Stats.LightBufferOverflowed = in.lightBuffer->Overflowed();  // #204
    m_Stats.ClusterSaturated = fs.clusterOn && in.clusterGrid->Saturated(); // #204
    m_CamFrustum = Frustum::FromViewProj(ctx.Proj * ctx.View);
}

void SceneRenderer::ViewPass::SetUpPrograms() {
    // Program selection (audit #354). A mesh whose slot-0 material links a ShaderAsset draws
    // through that asset's variant program (keyword mask from the material's authored lobes);
    // everything else draws through the model shader, which already got ApplyFrameState. Each
    // distinct program is brought up to this frame's state exactly once.
    m_S.AppliedPrograms.clear();
    m_S.AppliedPrograms.push_back(&m_ModelShader);
    m_PassAlphaBlend = 0;
    m_NoLocalLights = m_In.lightBuffer->Count() == m_In.lightBuffer->DirectionalCount();
}

// The code this view's programs can leave out (ShaderVariant.h engine bits): no point or spot light this frame,
// no clustered decal in the view, no debug mode. m_ActiveFs is the pass's own state.
namespace {
std::uint64_t g_FullVariantsUntil = 0; // Time::FrameCount() the full programs are drawn up to (DrawFullVariants)
}

void SceneRenderer::DrawFullVariants(int frames) {
    g_FullVariantsUntil = std::max(g_FullVariantsUntil, Time::FrameCount() + (std::uint64_t)std::max(frames, 0));
}

std::uint32_t SceneRenderer::ViewPass::FrameVariantBits() const {
    if (!EngineVariantsEnabled()) return 0u;
    std::uint32_t bits = 0u;
    const bool full = Time::FrameCount() < g_FullVariantsUntil;
    if (m_NoLocalLights && !full) bits |= kVariantNoLocalLights;
    if (m_ActiveFs->decalCount == 0 && !full) bits |= kVariantNoDecals;
    if (m_Ctx.DebugView == 0) bits |= kVariantNoDebugView;
    return bits;
}

Shader* SceneRenderer::ViewPass::ProgramFor(const MaterialAsset* ma, std::uint32_t& key) const {
    key = 0;
    if (ma && ma->Shader) {
        key = ShaderVariantKeyForCached(ma->Mat, *ma->Shader) | ShaderVariantEngineBits(ma->Mat) | FrameVariantBits();
        if (Shader* v = ma->Shader->Variant(key)) return v;
    }
    return &m_ModelShader;
}

Shader* SceneRenderer::ViewPass::SelectProgram(const MaterialAsset* ma) {
    std::uint32_t key = 0;
    Shader* prog = ProgramFor(ma, key);
    std::vector<Shader*>& applied = m_S.AppliedPrograms;
    if (std::find(applied.begin(), applied.end(), prog) == applied.end()) {
        m_R.ApplyFrameState(*prog, *m_ActiveFs);
        prog->SetInt("uAlphaBlend", m_PassAlphaBlend);
        applied.push_back(prog);
    }
    if (g_countVariants) g_variantDrawCounts[prog == &m_ModelShader ? 0u : key]++;
    return prog;
}

void SceneRenderer::ViewPass::BuildDrawLists() {
    const RenderFrameContext& ctx = m_Ctx;
    World& world = m_World;
    m_S.DrawList.clear();
    m_S.TransparentList.clear();

    // What this camera sees (GatherVisible): the editor Scene view's own hide filters, no Shadows Only. The frustum
    // test is below.
    VisibilityQuery inView;
    inView.EditorView = ctx.EditorView;
    inView.LayerVisibleMask = m_In.layerVisibleMask;
    if (ctx.ProbeCapture) inView.SkipTransparent = true; // a probe's room capture: the room, not what's in the air
    // A GI bake capture draws only what's near the volumes being baked (the house, its yard through the windows): the
    // forest beyond was most of every tiny capture's cost and lights nothing inside.
    const AABB giClip{ctx.GIBakeClipMin, ctx.GIBakeClipMax};
    if (ctx.GIBake && ctx.GIBakeClipMin.x <= ctx.GIBakeClipMax.x) inView.Within = &giClip;
    // Too small to see from here (Project Settings > Quality); perspective views only. The SSAO depth pre-pass culls
    // with the same test, so the two agree on what stands in front.
    if (Perspective(ctx.Proj)) {
        inView.SizeCullEye = &ctx.ViewPos;
        inView.SizeCullProjScale = ctx.Proj[1][1];
        inView.MinScreenHeight = ProjectSettings::Quality().SmallObjectCullHeight;
    }
    // Whole cells outside the frustum the test below uses are skipped up front.
    inView.CellCull = &m_CamFrustum;
    inView.CellCullCount = 1;
    GatherVisible(world, inView, m_S.Visible);
    {
        PROFILE_SCOPE("Scene: Classify Visible"); // per visible: cull, registry reads, draw items (P-42)
        // On the job workers, in chunks: the cull, the registry reads and the items. Only reads: the registry through
        // its const storages (a non-const lookup may create a pool), no GL. The program and the material key, which
        // fill lazy caches (a variant compiles on first use), are filled in after, on this thread.
        const entt::registry& reg = world.Registry;
        const auto* rigidbodies = reg.storage<RigidbodyComponent>();
        const auto* staticTags = reg.storage<StaticTag>();
        const auto* openables = reg.storage<OpenableComponent>();
        const std::size_t visibleCount = m_S.Visible.size();
        constexpr std::size_t kGrain = 256;
        const std::size_t chunkCount =
            std::max<std::size_t>(1, std::min<std::size_t>((visibleCount + kGrain - 1) / kGrain, Jobs::ThreadCount() + 1));
        if (m_S.ClassifyChunks.size() < chunkCount) m_S.ClassifyChunks.resize(chunkCount);
        const auto classify = [&](std::size_t chunk) {
            SceneClassifyChunk& out = m_S.ClassifyChunks[chunk];
            out.Opaque.clear();
            out.Transparent.clear();
            out.Culled = 0;
            const std::size_t begin = visibleCount * chunk / chunkCount, end = visibleCount * (chunk + 1) / chunkCount;
            for (std::size_t vi = begin; vi < end; ++vi) {
                const VisibleRenderable& vis = m_S.Visible[vi];
                const entt::entity entity = vis.Entity;
                auto& renderable = *vis.Renderable;
                const glm::mat4& model = vis.Xform;

                // Frustum culling: skip the draw call entirely for anything outside the camera's view.
                // An invalid (never-populated) bounds pair draws unconditionally.
                const glm::vec3& boundsMin = vis.LocalMin; // (their centre also sorts the transparent draws)
                const glm::vec3& boundsMax = vis.LocalMax;
                const bool validBounds = vis.Bounded;
                if (validBounds) {
                    if (!m_CamFrustum.Intersects(AABB{vis.WorldMin, vis.WorldMax})) {
                        out.Culled++;
                        continue;
                    }
                }

                // Registry reads only the drawn items need (after the cull: a culled one never pays for them).
                // A skinned model poses per placed copy (its own palette), so it is drawn on its own like a moving one.
                Model* m = vis.Mesh;
                const bool dynamicItem = m->IsSkinned() || (rigidbodies && rigidbodies->contains(entity));
                const bool staticReceiver = !dynamicItem || (staticTags && staticTags->contains(entity)); // the tag only matters on a dynamic one
                const auto& slots = world.MaterialsOf(renderable);
                // PR9 / #112: classify per submesh — a model whose slot 1 is transparent used to draw
                // entirely opaque because only slot 0's queue was checked (and vice versa). A model
                // with both kinds is queued in both passes, each drawing only its own submeshes.
                const int layerBit = (int)(1u << std::clamp(vis.Layer, 0, 31)); // #203 lighting layers (0 without a LayerComponent)
                bool anyOpaque = false, anyTransparent = false;
                int qi = 2000; // QueueIndex of the first transparent slot
                for (int i = 0; i < m->MeshCount(); ++i) {
                    const bool hasSlot = i < (int)slots.size() && slots[i];
                    if (hasSlot && slots[i]->RenderQueue == MaterialAsset::Queue::Transparent) {
                        if (!anyTransparent) qi = slots[i]->QueueIndex;
                        anyTransparent = true;
                    } else {
                        anyOpaque = true;
                    }
                }
                const Model::MeshPass opaquePass = anyTransparent ? Model::MeshPass::Opaque : Model::MeshPass::All;
                // #112 — depth from the world-space bounds centre, not the entity origin (a large mesh
                // whose pivot sits at one end sorted as if it were all at that end).
                const glm::vec3 centre = validBounds ? glm::vec3(model * glm::vec4((boundsMin + boundsMax) * 0.5f, 1.0f))
                                                     : glm::vec3(model[3]);
                const float viewDepth = -(ctx.View * glm::vec4(centre, 1.0f)).z;
                const std::uint64_t giMask =
                    m_In.giVolumes ? (validBounds ? m_In.giVolumes->MaskFor(vis.WorldMin, vis.WorldMax) : m_In.giVolumes->AllMask()) : 0ull;
                // What both passes' items share; each pass then fills its own fields.
                const auto makeItem = [&](int queueIndex, Model::MeshPass pass) {
                    DrawItem item{ model, m, &slots, 0, nullptr, // MatKey and Prog: after the jobs
                        m->MeshCount(), (int)m->TriangleCount(), (int)m->VertexCount(),
                        queueIndex, viewDepth, centre, pass,
                        renderable.ReceiveShadows, layerBit };
                    item.StaticReceiver = staticReceiver;
                    item.GIMask = giMask;
                    if (openables && openables->contains(entity)) item.GIFlatL1 = openables->get(entity).IsLeaf();
                    item.SortId = (std::uint32_t)entt::to_integral(entity);
                    item.LodFade = world.LodFadeOf(entity);
                    return item;
                };
                if (anyTransparent) {
                    out.Transparent.push_back(makeItem(qi, Model::MeshPass::Transparent));
                }
                if (anyOpaque) {
                    DrawItem item = makeItem(2000, opaquePass);
                    item.Dynamic = dynamicItem;
                    item.WorldMin = vis.WorldMin;
                    item.WorldMax = vis.WorldMax;
                    item.Bounded = validBounds;
                    item.Normal = vis.Normal;
                    item.Slot = vis.Slot;
                    out.Opaque.push_back(item);
                }
            }
        };
        if (chunkCount == 1) classify(0);
        else Jobs::ParallelFor(chunkCount, classify); // Core/Jobs
        // Joined in the visible list's order (the sort's last tie-break), with slot 0's program and material key. One
        // model's items share them, and the list runs by model, so the last answer is usually the next one's too.
        const std::vector<std::shared_ptr<MaterialAsset>>* lastSlots = nullptr;
        const Model* lastModel = nullptr;
        std::uint64_t lastKey = 0;
        const Shader* lastProg = nullptr;
        const auto fill = [&](DrawItem& item) {
            if (item.Slots != lastSlots || item.Ref != lastModel) {
                lastSlots = item.Slots;
                lastModel = item.Ref;
                const auto& slots = *item.Slots;
                lastKey = (!slots.empty() && slots[0]) ? slots[0]->Mat.Hash() : item.Ref->MaterialSortKey();
                std::uint32_t progKeyUnused = 0;
                lastProg = ProgramFor(!slots.empty() ? slots[0].get() : nullptr, progKeyUnused);
            }
            item.MatKey = lastKey;
            item.Prog = lastProg;
        };
        for (std::size_t c = 0; c < chunkCount; ++c) {
            SceneClassifyChunk& chunk = m_S.ClassifyChunks[c];
            m_Stats.Culled += chunk.Culled;
            for (DrawItem& item : chunk.Opaque) {
                fill(item);
                m_S.DrawList.push_back(item);
            }
            for (DrawItem& item : chunk.Transparent) {
                fill(item);
                m_S.TransparentList.push_back(item);
            }
        }
    }
}

// Opaque: the static world first, then by program (the costliest switch), material, and front to back within a
// material (#112 — cheaper overdraw: nearer surfaces fill depth first). A user-space pointer leaves the top bit free
// for Dynamic. Transparent: QueueIndex ascending, then ViewDepth descending (farthest first), then MatKey. Equal keys
// go by the entity drawn (SortId), then by list order (one entity's items), not by the order GatherVisible handed them
// out in, which a patched candidate list changes: the order is the same every frame, patched or not.
void SceneRenderer::ViewPass::SortItems(std::vector<DrawItem>& list, bool transparent) {
    std::vector<SceneSortKey>& keys = m_S.SortKeys;
    keys.clear();
    for (std::uint32_t i = 0; i < (std::uint32_t)list.size(); ++i) {
        const DrawItem& d = list[i];
        if (transparent)
            keys.push_back({(std::uint64_t)((std::int64_t)d.QueueIndex) ^ (1ull << 63), d.MatKey, d.ViewDepth, d.SortId, i});
        else
            keys.push_back({(d.Dynamic ? 1ull << 63 : 0ull) | (std::uint64_t)(std::uintptr_t)d.Prog, d.MatKey, d.ViewDepth, d.SortId, i});
    }
    const auto less = [transparent](const SceneSortKey& a, const SceneSortKey& b) {
        if (a.A != b.A) return a.A < b.A;
        if (transparent) {
            if (a.Depth != b.Depth) return a.Depth > b.Depth;
            return a.B < b.B;
        }
        if (a.B != b.B) return a.B < b.B;
        return a.Depth < b.Depth;
    };
    std::sort(keys.begin(), keys.end(), [&less](const SceneSortKey& a, const SceneSortKey& b) {
        if (less(a, b)) return true;
        if (less(b, a)) return false;
        if (a.Id != b.Id) return a.Id < b.Id;
        return a.Index < b.Index;
    });
    m_S.SortScratch.clear();
    for (const SceneSortKey& k : keys) m_S.SortScratch.push_back(std::move(list[k.Index]));
    list.swap(m_S.SortScratch);
}

// TARTARUS_TRIS_REPORT=<frame>: the opaque pass's triangles on that frame (Time::FrameCount) of the Game view, by
// model (for budgeting). ShadowFrame prints the sun casters' on the same frame.
void SceneRenderer::ViewPass::ReportTris() const {
    static const int reportAt = Env::Int(Env::Var::TrisReport, -1);
    if (reportAt < 0 || m_Ctx.EditorView || Time::FrameCount() != (std::uint64_t)reportAt) return;
    struct Row { long long Tris = 0; int Items = 0; bool Dynamic = false; };
    std::unordered_map<std::string, Row> byModel;
    long long total = 0;
    for (const DrawItem& it : m_S.DrawList) {
        Row& r = byModel[it.Ref->Path()];
        r.Tris += it.Tris;
        ++r.Items;
        r.Dynamic |= it.Dynamic;
        total += it.Tris;
    }
    std::vector<std::pair<std::string, Row>> v(byModel.begin(), byModel.end());
    std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) { return a.second.Tris > b.second.Tris; });
    std::printf("[TrisReport] frame %llu opaque: %zu items, %zu models, %lld tris\n", (unsigned long long)Time::FrameCount(),
                m_S.DrawList.size(), v.size(), total);
    for (size_t i = 0; i < v.size() && i < 30; ++i)
        std::printf("[TrisReport]   opaque %8lld tris  %5d items  %s%s\n", v[i].second.Tris, v[i].second.Items, v[i].first.c_str(),
                    v[i].second.Dynamic ? " (dynamic)" : "");
    std::fflush(stdout);
}

// #108 — reflection probes are chosen per object (from its bounds centre), not once per frame from the camera
// position, which gave every object in view the same two probes and made reflections pop as the camera moved. Only
// when the scene has probes at all. #163 - and Receive Shadows is per object too; both go through this per-draw hook.
void SceneRenderer::ViewPass::PerDraw(Shader& prog) {
    if (m_PerDrawKeyed) {
        if (&prog == m_LastPerDrawProg && m_PerDrawKey == m_LastPerDrawKey) return;
        m_LastPerDrawProg = &prog;
        m_LastPerDrawKey = m_PerDrawKey;
    } else {
        m_LastPerDrawProg = nullptr;
    }
    const DrawItem& it = *m_ProbeItem;
    prog.SetInt("uInstanced", m_InstanceBase >= 0 ? m_InstanceMode : 0);
    if (m_InstanceBase >= 0) prog.SetInt("uInstanceBase", m_InstanceBase);
    // G-MB: a multi-draw batch reading the GPU scene takes each copy's probes and GI mask from its slot (BuildBatches
    // wrote them), so only the openable-leaf flag is the batch's.
    const bool slotState = m_PerDrawKeyed && m_SlotState;
    prog.SetInt("uSlotState", slotState ? 1 : 0);
    if (slotState) {
        if (m_SlotStatePrograms.empty() || m_SlotStatePrograms.back() != &prog) m_SlotStatePrograms.push_back(&prog);
        if (m_In.giVolumes) prog.SetInt("uGIFlatL1", it.GIFlatL1 ? 1 : 0);
    } else {
        if (m_AnyProbes) m_In.probeArray->Bind(prog, it.Centre);
        if (m_In.giVolumes) GIVolumes::SetMask(prog, it.GIMask, it.GIFlatL1);
    }
    prog.SetInt("uNoReceiveShadows", it.ReceiveShadows ? 0 : 1);
    prog.SetInt("uObjectLayerBit", it.LayerBit); // #203
    prog.SetInt("uDecalStatic", it.StaticReceiver ? 1 : 0);
    prog.SetFloat("uLodFade", it.LodFade);
    prog.SetInt("uSSAOEnabled", m_ActiveFs->ssaoOn && !it.NoSsao ? 1 : 0);
}

// Depth pre-pass (Project Settings > Quality): only what draws whole is in it: nothing moving (Dynamic) or
// mid LOD fade, which the model program dithers.
bool SceneRenderer::ViewPass::Prepassed(const DrawItem& it) const {
    return m_DepthPrepass && !(it.Dynamic || it.LodFade != 0.0f || it.Ref->IsSkinned());
}

// The depth program set up for this view's camera: the model VS's own uProj * (uView * world) (ShadowDepth.vert.glsl),
// not layered.
void SceneRenderer::ViewPass::BeginDepthDraw(Shader& depth, const glm::mat4& proj) const {
    depth.Bind();
    depth.SetMat4("uLightViewProj", proj * m_Ctx.View);
    depth.SetInt("uSplitViewProj", 1);
    depth.SetMat4("uView", m_Ctx.View);
    depth.SetMat4("uProj", proj);
    depth.SetInt("uCascadeLayered", 0);
}

void SceneRenderer::ViewPass::DepthPrepass() {
    const RenderFrameContext& ctx = m_Ctx;
    const SceneRenderInputs& in = m_In;
    const FrameState& fs = m_Fs;
    // The per-draw hook's per-view inputs.
    m_AnyProbes = in.probeArray->Count() > 0;

    // Depth pre-pass (Project Settings > Quality): the static world's depth first, colour off, so the opaque pass
    // shades each pixel once - the drawList's order is by program and material, front to back only within one, and a
    // room's floor, walls and props otherwise each ran the full lighting where the next one covered them. Both
    // programs compute an invariant gl_Position by the same expressions, so the opaque pass tests what this pass laid
    // down GL_EQUAL (it used GL_LEQUAL over a polygon offset): a cut-out leaf's clear texels then fail the depth test
    // before the model program runs - ~0.8 ms of the Forest's opaque pass.
    m_DepthPrepass = in.depthShader && ProjectSettings::Quality().DepthPrepass;
    // Octahedral impostors (ImpostorRenderer): the trees this view's ApplyLod put on theirs, in its frustum. Into the
    // pre-pass with the static world, then lit over it with the opaque pass.
    m_ImpostorsOn = !ctx.GIBake && Renderer::Get().Impostors().Gather(m_World, m_CamFrustum, ctx.ViewPos);
    if (!m_DepthPrepass) return;

    constexpr float kPrepassSlopeOffset = 0.02f;
    PROFILE_SCOPE("Scene: Depth Pre-pass");
    PROFILE_GPU_SCOPE("Depth Pre-pass");
    Shader& depth = *in.depthShader;
    BeginDepthDraw(depth, ctx.Proj);
    glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
    // No polygon offset: both programs compute an invariant gl_Position by the same expressions (ShadowDepth.vert /
    // ModelVertex.glsl), so the opaque pass tests the pre-passed draws GL_EQUAL - a cut-out leaf's clear
    // texels then fail the depth test before the model program runs, instead of shading up to its discard.
    std::vector<DepthCaster>& prepass = m_S.Prepass;
    prepass.clear();
    for (const DrawItem& it : m_S.DrawList)
        if (Prepassed(it)) prepass.push_back({it.Ref, it.Slots, &it.Xform, false, 0, 1, it.Slot});
    DrawDepthCasters(depth, prepass, -1, &m_World);
    if (m_ImpostorsOn) {
        Renderer::Get().Impostors().DrawDepth(ctx.View, ctx.Proj, ctx.ViewPos);
        m_Stats.DrawCalls += Renderer::Get().Impostors().DrawCalls();
        depth.Bind();
    }

    // SSAO from this pre-pass (RenderFrameContext::SsaoFromPrepass): copy the depth into SSAO's own target and
    // add only what the pre-pass left out, rather than SSAO drawing the whole visible scene a second time. What
    // SSAO's own pass leaves out stays out (DrawItem::NoSsao). So does a LOD level mid cross-fade (DrawItem::LodFade): this depth would hold it whole while the screen shows
    // it dithered, and the occlusion culler below tests against this copy - every tree behind a fading one went.
    bool viewDepthCopied = false; // SSAO's depth target holds this view's depth now
    if (ctx.SsaoFromPrepass && fs.ssaoOn && ctx.TxHdr && ctx.TxHdr->IsValid() &&
        ctx.SsaoSrc->Width() == ctx.TxHdr->Width() && ctx.SsaoSrc->Height() == ctx.TxHdr->Height()) {
        PROFILE_GPU_SCOPE("SSAO Depth From Pre-pass");
        const int w = ctx.TxHdr->Width(), h = ctx.TxHdr->Height();
        { PROFILE_GPU_SCOPE("SSAO Depth Blit");
        glBlitNamedFramebuffer(ctx.TxHdr->MultisampleFbo(), ctx.SsaoSrc->DepthFbo(), 0, 0, w, h, 0, 0, w, h,
                               GL_DEPTH_BUFFER_BIT, GL_NEAREST); }
        glBindFramebuffer(GL_FRAMEBUFFER, ctx.SsaoSrc->DepthFbo());
        glViewport(0, 0, w, h);
        prepass.clear();
        for (const DrawItem& it : m_S.DrawList)
            if (!Prepassed(it) && !it.NoSsao && it.LodFade == 0.0f)
                prepass.push_back({it.Ref, it.Slots, &it.Xform, false, 0, 1, it.Slot});
        DrawDepthCasters(depth, prepass, -1, &m_World);
        depth.SetInt("uSplitViewProj", 0);
        viewDepthCopied = true;
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE); // the occlusion passes write colour
        ctx.SsaoFromPrepass();
        GLStateCache::Invalidate();
        ctx.TxHdr->BindForRender();
        glViewport(fs.vp[0], fs.vp[1], fs.vp[2], fs.vp[3]);
        glEnable(GL_DEPTH_TEST);
        glDepthMask(GL_TRUE);
        glEnable(GL_CULL_FACE);
        glCullFace(GL_BACK);
        glDisable(GL_BLEND);
        // The occlusion passes used texture units 0 and 1 and other programs: the model shader's uniforms are still
        // this frame's, only the bindings come back.
        m_ModelShader.Bind();
        m_R.BindFrameResources(fs);
    }
    // The grass into the view's depth after SSAO has taken its copy: the lit pass then shades each grass pixel
    // once, but SSAO and Hi-Z never see the blades - thin, swaying, half-transparent to the eye, they only left
    // dark noisy halos in the occlusion and hid nothing worth culling.
    if (m_GrassOn) {
        GrassRenderer& grass = Renderer::Get().Grass();
        m_GrassCulled = grass.Cull(ctx.View, ctx.Proj, ctx.ViewPos);
        if (m_GrassCulled) {
            glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
            glEnable(GL_POLYGON_OFFSET_FILL);
            glPolygonOffset(kPrepassSlopeOffset, 4.0f);
            grass.DrawDepth(ctx.View, ctx.Proj);
            glPolygonOffset(0.0f, 0.0f);
            glDisable(GL_POLYGON_OFFSET_FILL);
            m_GrassInPrepass = true;
            depth.Bind();
        }
    }
    // The shadow passes share this program. Bind it first: the SSAO copy above left the model shader current, and a
    // uniform set by the depth program's location then landed on whatever the model program keeps there.
    depth.Bind();
    depth.SetInt("uSplitViewProj", 0);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    GLStateCache::Invalidate();
    // GPU occlusion culling (HiZCuller.h) tests against SSAO's copy (the pre-pass plus what it left out, all of
    // which the opaque pass draws in front of the culled copies too), else the pre-pass's own depth.
    if (ctx.TxHdr && ctx.TxHdr->IsValid() && !ctx.ProbeCapture && ctx.DebugView == 0 && Perspective(ctx.Proj) &&
        ProjectSettings::Quality().GpuInstancing && HiZCuller::Enabled()) {
        if (viewDepthCopied) {
            m_HizDepth = ctx.SsaoSrc->DepthTexture();
        } else {
            ctx.TxHdr->ResolveDepthOnly();
            m_HizDepth = ctx.TxHdr->ResolvedDepthTexture();
        }
    }
    m_ModelShader.Bind();
    if (m_CloudsAfterDepth) {
        // The clouds, skipping the sky the scene hides all around (a street, a room) - with SSAO off there is no
        // single-sample copy of the depth to read, and every texel is marched as before.
        in.skyAtmosphere->RenderClouds(ctx.TxHdr, ctx.View, ctx.Proj, ctx.ViewPos,
                                       viewDepthCopied ? ctx.SsaoSrc->DepthTexture() : 0u);
        // The cloud passes bound their own programs and used texture units up to 12: the model shader is current
        // again (its uniforms are still this frame's), only the bindings come back.
        m_ModelShader.Bind();
        m_R.BindFrameResources(fs);
    }
}

std::uint32_t SceneRenderer::ViewPass::ProbeKey(std::uint32_t i) const {
    return i < m_S.ProbeKeys.size() ? m_S.ProbeKeys[i] : 0u;
}

// GPU instancing: copies of a static model that draw exactly alike. Anything moving or mid LOD fade draws one by one;
// every program its meshes draw through must read the per-instance transforms.
bool SceneRenderer::ViewPass::Batchable(const DrawItem& it) const {
    if (!m_Instancing || it.Dynamic || it.LodFade != 0.0f || it.Ref->IsSkinned()) return false;
    std::uint32_t key = 0;
    for (int i = 0; i < it.Ref->MeshCount(); ++i) {
        const MaterialAsset* ma = i < (int)it.Slots->size() ? (*it.Slots)[i].get() : nullptr;
        if (!ProgramFor(ma, key)->Instancing()) return false;
    }
    return true;
}

void SceneRenderer::ViewPass::BuildBatches() {
    const RenderFrameContext& ctx = m_Ctx;
    const FrameState& fs = m_Fs;
    const std::vector<DrawItem>& drawList = m_S.DrawList;
    InstanceGroups& groups = m_S.OpaqueGroups;
    m_PassAlphaBlend = 0;
    m_ModelShader.SetInt("uAlphaBlend", 0); // explicit: ensure opaque pass outputs alpha=1
    // GPU instancing (Project Settings > Quality): copies of a static model that draw exactly alike - the same
    // materials and programs, sidedness, shadow receiving, lighting layer and SSAO - go out as one instanced draw at the
    // first copy's place in the sorted list. With reflection probes, only copies that pick the same probes with the same
    // blend (ReflectionProbeArray::SelectionKey) - every city scene has probes, and the whole pass used to fall back to
    // one draw per copy for them. The groups keep the list's order: the static world (all the batches) first, then
    // the moving things.
    m_Instancing = ProjectSettings::Quality().GpuInstancing;
    m_S.ProbeKeys.assign(m_AnyProbes && m_Instancing ? drawList.size() : 0, 0u);
    // G-MB: the multi-draw batches reading the GPU scene take each copy's probes and GI mask from its slot
    // (GpuScene::ObjectState) instead of binding them per batch, so those leave the batch key. Each copy's probes are
    // resolved here, right after its SelectionKey (the same centre: ReflectionProbeArray's memo answers).
    static const bool slotStateOff = Env::Flag(Env::Var::NoSlotState);
    const bool slotStateWanted = !slotStateOff && GpuScene::SlotStateSupported() && m_Instancing && MultiDrawEnabled() &&
                                 GpuScene::Enabled();
    m_S.ProbeSel.resize(slotStateWanted ? m_S.ProbeKeys.size() : 0);
    for (std::size_t i = 0; i < m_S.ProbeKeys.size(); ++i) {
        m_S.ProbeKeys[i] = m_In.probeArray->SelectionKey(drawList[i].Centre);
        if (slotStateWanted) m_S.ProbeSel[i] = m_In.probeArray->Resolve(drawList[i].Centre);
    }
    {
        PROFILE_SCOPE("Scene: Group Instances");
        GroupInstances(
            drawList.size(),
            [&](std::uint32_t i) -> std::uint64_t {
                const DrawItem& it = drawList[i];
                if (!Batchable(it)) return kNoBatch;
                std::uint64_t seed = (std::uint64_t)(std::uintptr_t)it.Ref->ImportId() * 0x9E3779B97F4A7C15ull;
                seed ^= (std::uint64_t)it.Pass | ((std::uint64_t)it.DoubleSided << 4) | ((std::uint64_t)it.ReceiveShadows << 5) |
                        ((std::uint64_t)it.NoSsao << 6) | ((std::uint64_t)it.GIFlatL1 << 7) | ((std::uint64_t)(std::uint32_t)it.LayerBit << 8) |
                        ((std::uint64_t)ProbeKey(i) << 32) ^ ((std::uint64_t)it.GIMask * 0xC2B2AE3D27D4EB4Full);
                return HashSlots(*it.Slots, seed);
            },
            [&](std::uint32_t a, std::uint32_t b) {
                const DrawItem& x = drawList[a];
                const DrawItem& y = drawList[b];
                return x.Ref->ImportId() == y.Ref->ImportId() && x.Pass == y.Pass && x.DoubleSided == y.DoubleSided &&
                       x.ReceiveShadows == y.ReceiveShadows && x.NoSsao == y.NoSsao && x.GIFlatL1 == y.GIFlatL1 && x.LayerBit == y.LayerBit &&
                       ProbeKey(a) == ProbeKey(b) && x.GIMask == y.GIMask && SameSlots(*x.Slots, *y.Slots);
            },
            groups);
    }
    PROFILE_SCOPE("Scene: Build Batches");
    m_S.GroupBase.assign(groups.Groups.size(), -1);
    // GPU-driven draws (InstanceBatch.h): every batchable group of an arena model - a single copy too - goes into the
    // instance buffer, and each of its opaque sub-meshes becomes one indirect command in the batch of sub-meshes that
    // bind alike: the same program, material, render state and per-object state (probes, shadows, layer, SSAO). A
    // batch draws where its first group stood in the sorted list, so the static world still goes out first.
    const bool multiDraw = m_Instancing && MultiDrawEnabled();
    const bool bindlessMaps = multiDraw && MaterialTable::MapsBindless();
    m_BindlessMaps = bindlessMaps;
    m_S.GroupIndirect.assign(groups.Groups.size(), 0);
    m_S.OpaqueTags.clear();
    m_S.OpaqueItems.clear();
    m_S.OpaqueBatches.clear();
    const bool hiz = multiDraw && m_HizDepth != 0;
    std::vector<HiZCuller::Group>& hizGroups = m_S.HizGroups;
    hizGroups.clear();
    HiZCuller::Boxes().clear();
    m_HizCulled = false;

    // The persistent GPU scene (GpuScene.h): the multi-draw copies stage their slot (4 bytes) instead of their two
    // matrices (128), and the vertex programs read the matrices the scene already holds. Brought up to this view's world
    // first (its candidate list is the one GatherVisible just read: nothing to patch, unless another world drew
    // since). Every opaque item carries its slot; one that doesn't (none should) keeps the view on the ring.
    m_SceneSlots = false;
    if (multiDraw && GpuScene::Enabled()) {
        GpuScene& scene = Renderer::Get().Scene();
        scene.Sync(m_World);
        m_SceneSlots = scene.Ready();
        for (std::size_t i = 0; m_SceneSlots && i < drawList.size(); ++i)
            m_SceneSlots = drawList[i].Slot < scene.Count();
    }
    // The slot state needs the slots (the vertex program hands the fragment its copy's slot) and its buffer.
    m_SlotState = m_SceneSlots && slotStateWanted && Renderer::Get().Scene().UploadObjectState();
    static const bool slotStateLead = Env::Flag(Env::Var::SlotStateLead);
    std::vector<std::uint32_t>& slotStaging = m_S.SlotStaging;
    slotStaging.clear();
    std::vector<glm::mat4>& staging = InstanceBuffer::Staging();
    staging.clear();
    for (std::size_t g = 0; multiDraw && g < groups.Groups.size(); ++g) {
        const auto& grp = groups.Groups[g];
        const std::uint32_t leadIndex = groups.Order[grp.First];
        const DrawItem& lead = drawList[leadIndex];
        if (lead.Pass == Model::MeshPass::Transparent || !Batchable(lead) || !lead.Ref->InArena()) continue;
        m_S.GroupIndirect[g] = 1;
        const std::uint32_t base = (std::uint32_t)(m_SceneSlots ? slotStaging.size() : staging.size() / 2);
        m_S.GroupBase[g] = (int)base;
        static const ReflectionProbeArray::Selection kNoProbes;
        const auto stateOf = [&](std::uint32_t i) {
            return GpuScene::MakeObjectState(drawList[i].GIMask, i < m_S.ProbeSel.size() ? m_S.ProbeSel[i] : kNoProbes);
        };
        GpuScene::ObjectState leadState;
        if (m_SlotState && slotStateLead) leadState = stateOf(leadIndex);
        for (std::uint32_t k = 0; k < grp.Count; ++k) {
            const std::uint32_t memberIndex = groups.Order[grp.First + k];
            const DrawItem& member = drawList[memberIndex];
            if (m_SlotState) Renderer::Get().Scene().SetObjectState(member.Slot, slotStateLead ? leadState : stateOf(memberIndex));
            if (m_SceneSlots) {
                slotStaging.push_back(member.Slot);
            } else {
                staging.push_back(member.Xform);
                staging.push_back(glm::mat4(member.Normal));
            }
        }
        if (hiz) {
            // Foliage sways past its bounds: the box grows by the most any of its materials can move a vertex.
            float sway = 0.0f;
            for (int m = 0; m < lead.Ref->MeshCount(); ++m) {
                const MaterialAsset* ma = m < (int)lead.Slots->size() ? (*lead.Slots)[m].get() : nullptr;
                const Material& mat = ma ? ma->Mat : lead.Ref->MeshMaterial(m);
                if (mat.Foliage) sway = std::max(sway, HiZCuller::FoliageSway(std::abs(mat.WindStrength), Material::Wind().Strength));
            }
            for (std::uint32_t k = 0; k < grp.Count; ++k) {
                const DrawItem& member = drawList[groups.Order[grp.First + k]];
                HiZCuller::AddBox(member.WorldMin, member.WorldMax, member.Bounded, sway);
            }
            hizGroups.push_back({base, grp.Count, 0, 0});
        }
        // Everything the per-draw hook and the material bind read, but the transforms: the GI volume mask and the whole
        // probe selection too, or groups in different rooms share a batch and draw with its lead's (OpaqueBatchKey.h).
        OpaqueBatchKey::ObjectState objectState;
        objectState.ReceiveShadows = lead.ReceiveShadows;
        objectState.StaticReceiver = lead.StaticReceiver;
        objectState.NoSsao = lead.NoSsao;
        objectState.DoubleSided = lead.DoubleSided;
        objectState.Prepassed = Prepassed(lead);
        objectState.LayerBit = (std::uint32_t)lead.LayerBit;
        objectState.ProbeKey = m_SlotState ? 0u : ProbeKey(leadIndex); // per copy: GpuScene::ObjectState
        objectState.GIMask = m_SlotState ? 0ull : lead.GIMask;
        objectState.GIFlatL1 = lead.GIFlatL1;
        const std::uint64_t objectKey = OpaqueBatchKey::Object(objectState);
        for (int m = 0; m < lead.Ref->MeshCount(); ++m) {
            const MaterialAsset* ma = m < (int)lead.Slots->size() ? (*lead.Slots)[m].get() : nullptr;
            if (ma && ma->RenderQueue == MaterialAsset::Queue::Transparent) continue;
            const MeshArena::Range& r = lead.Ref->Mesh(m).ArenaRange();
            if (!r.IndexCount) continue;
            std::uint32_t variant = 0;
            const Shader* prog = ProgramFor(ma, variant);
            const Material& mat = ma ? ma->Mat : lead.Ref->MeshMaterial(m);
            std::uint64_t key = objectKey;
            const auto mix = [&key](std::uint64_t v) { key ^= v + 0x9E3779B97F4A7C15ull + (key << 6) + (key >> 2); };
            mix((std::uint64_t)(std::uintptr_t)prog);
            const std::uint64_t state = lead.Ref->MeshStateKey(m, *lead.Slots, lead.DoubleSided);
            const bool alphaTest = mat.AlphaClip || (ma && ma->RenderQueue == MaterialAsset::Queue::AlphaTest);
            const std::uint64_t shaderId = ma ? (std::uint64_t)(std::uintptr_t)ma->Shader.get() : 1ull;
            // Bindless maps: each command reads its own material's record (uDrawBase + gl_DrawID), so a batch keys
            // on what stays a per-draw uniform - the switches (MaterialTable::DrawsMerge) - instead of the material. The lobes with uniforms of their own (anisotropy, subsurface, cover) still key
            // on it (MaterialTable::DrawsMerge).
            std::uint32_t record = 0;
            bool merges = false;
            std::uint64_t switches = 0;
            if (bindlessMaps) {
                record = (std::uint32_t)MaterialTable::IndexFor(mat, ma && ma->Shader ? alphaTest : mat.AlphaClip);
                merges = MaterialTable::DrawsMerge(ma, mat, switches);
            }
            const std::uint64_t materialKey = merges ? (0xB1D1E55ull ^ switches) * 0x9E3779B97F4A7C15ull
                                                     : mat.HashWithExtraProps();
            std::uint64_t matKey = materialKey;
            matKey ^= shaderId * 0x9E3779B97F4A7C15ull;
            matKey ^= alphaTest ? 0x5bd1e995ull : 0ull;
            mix(materialKey);
            mix(shaderId);
            mix(state);
            mix(r.Page);
            mix(alphaTest ? 1ull : 0ull);
            m_S.OpaqueTags.push_back({(std::uint32_t)g, (std::uint16_t)m, Prepassed(lead), prog, state, matKey, objectKey});
            m_S.OpaqueItems.push_back({key, (std::uint32_t)m_S.OpaqueTags.size() - 1,
                                       {r.IndexCount, grp.Count, r.FirstIndex, (std::int32_t)r.BaseVertex, base}, record});
        }
    }
    if (!m_S.OpaqueItems.empty())
        BuildIndirectBatches(m_S.OpaqueItems, m_S.OpaqueCommands, m_S.OpaqueBatches, bindlessMaps ? &m_S.OpaqueMaterials : nullptr);
    for (std::size_t g = 0; g < groups.Groups.size(); ++g) {
        const auto& grp = groups.Groups[g];
        if (m_S.GroupIndirect[g] || grp.Count < 2) continue;
        m_S.GroupBase[g] = (int)(staging.size() / 2);
        for (std::uint32_t k = 0; k < grp.Count; ++k) {
            const DrawItem& member = drawList[groups.Order[grp.First + k]];
            staging.push_back(member.Xform);
            staging.push_back(glm::mat4(member.Normal));
        }
    }
    if (m_SlotState) Renderer::Get().Scene().UploadObjectState(); // this view's copies' states (only what changed)
    InstanceBuffer::Upload();
    m_XformsOnScene = false; // the upload bound the ring at 27
    if (!m_S.OpaqueItems.empty()) IndirectBuffer::Upload(m_S.OpaqueCommands);
    if (bindlessMaps && !m_S.OpaqueItems.empty()) UploadDrawMaterials(m_S.OpaqueMaterials); // 40, beside the commands
    // The slots as the multi-draw reads them (28) - unless the occlusion cull below writes 28 from them (its input, 25).
    const bool cullSlots = hiz && !m_S.OpaqueItems.empty() && !hizGroups.empty();
    if (m_SceneSlots && !m_S.OpaqueItems.empty()) Renderer::Get().Scene().BindSlotList(cullSlots ? 25u : 28u, slotStaging);
    if (hiz && !m_S.OpaqueItems.empty() && !hizGroups.empty()) {
        PROFILE_GPU_SCOPE("Occlusion Cull");
        const std::vector<IndirectCommand>& commands = m_S.OpaqueCommands;
        // Each group's commands (a command's baseInstance is its group's first slot), listed group by group.
        const std::uint32_t mdiSlots = hizGroups.back().Base + hizGroups.back().Count;
        m_S.HizSlotGroup.assign(mdiSlots, ~0u);
        for (std::uint32_t i = 0; i < (std::uint32_t)hizGroups.size(); ++i) m_S.HizSlotGroup[hizGroups[i].Base] = i;
        for (const IndirectCommand& c : commands) ++hizGroups[m_S.HizSlotGroup[c.BaseInstance]].CmdCount;
        std::uint32_t at = 0;
        for (HiZCuller::Group& g : hizGroups) {
            g.CmdFirst = at;
            at += g.CmdCount;
            g.CmdCount = 0;
        }
        m_S.HizCmdList.resize(at);
        for (std::uint32_t i = 0; i < (std::uint32_t)commands.size(); ++i) {
            HiZCuller::Group& g = hizGroups[m_S.HizSlotGroup[commands[i].BaseInstance]];
            m_S.HizCmdList[g.CmdFirst + g.CmdCount++] = i;
        }
        m_HizCulled = HiZCuller::Cull(m_HizDepth, ctx.TxHdr->Width(), ctx.TxHdr->Height(),
                                      glm::vec4(fs.vp[0], fs.vp[1], fs.vp[2], fs.vp[3]), ctx.Proj * ctx.View, ctx.ViewPos,
                                      hizGroups, m_S.HizCmdList, IndirectBuffer::Handle(), mdiSlots, m_SceneSlots);
        // It did not run: the draws read the slots unculled.
        if (!m_HizCulled && m_SceneSlots) Renderer::Get().Scene().BindSlotList(28u, slotStaging);
        m_ModelShader.Bind();
    }
}

// Binding 27 for the opaque pass's next draw: the GPU scene's transforms (multi-draw batches reading slots) or this
// view's span of the instance ring (the one-by-one instanced groups).
void SceneRenderer::ViewPass::BindInstanceXforms(bool scene) {
    if (scene == m_XformsOnScene) return;
    if (scene) glBindBufferBase(GL_SHADER_STORAGE_BUFFER, InstanceBuffer::kXformBinding, Renderer::Get().Scene().XformBuffer());
    else InstanceBuffer::Rebind();
    m_XformsOnScene = scene;
}

void SceneRenderer::ViewPass::CountDraw(const DrawItem& it) {
    m_Stats.DrawCalls += it.Meshes;
    m_Stats.Triangles += it.Tris;
    m_Stats.Vertices += it.Verts;
}

void SceneRenderer::ViewPass::DrawOpaque() {
    const RenderFrameContext& ctx = m_Ctx;
    const std::vector<DrawItem>& drawList = m_S.DrawList;
    const InstanceGroups& groups = m_S.OpaqueGroups;
    const std::vector<SceneOpaqueTag>& tags = m_S.OpaqueTags;
    const std::vector<IndirectBatch>& batches = m_S.OpaqueBatches;
    {
    PROFILE_SCOPE("Scene: Opaque");
    PROFILE_GPU_SCOPE("Opaque");
    // What the pre-pass laid down draws without writing depth again: the model program can discard (alpha clip, hidden
    // parts), and a program that discards while writing depth loses early depth testing - every hidden layer of a
    // street or a forest was shaded in full. With writes off the test runs first, and the pre-pass depth (the same
    // clip) already holds the answer.
    GLboolean depthWrites = GL_TRUE;
    Model::DrawPassState passState; // read once for the batches below (not per double-sided batch)
    const auto drawBatch = [&](const IndirectBatch& b) {
        const SceneOpaqueTag& t = tags[b.Tag];
        const DrawItem& lead = drawList[groups.Order[groups.Groups[t.Group].First]];
        const GLboolean leadWrites = t.Prepassed ? GL_FALSE : GL_TRUE;
        if (leadWrites != depthWrites) {
            glDepthMask(depthWrites = leadWrites);
            glDepthFunc(depthWrites ? GL_LEQUAL : GL_EQUAL);
            passState.DepthMask = depthWrites == GL_TRUE; // what the batches' render-state scopes restore to
            passState.DepthFunc = depthWrites ? GL_LEQUAL : GL_EQUAL;
        }
        m_ProbeItem = &lead;
        m_InstanceBase = 0; // uInstanced on; each command's baseInstance is its group's
        // 2: through the remap at 28 (the occlusion cull's output, or the GPU scene slots as staged).
        m_InstanceMode = m_HizCulled || m_SceneSlots ? 2 : 1;
        BindInstanceXforms(m_SceneSlots);
        // Everything the per-draw hook reads for a batch's lead (batchable leads have no fade).
        m_PerDrawKey = t.Object ^ ((std::uint64_t)m_InstanceMode << 32) ^ ((std::uint64_t)m_SlotState << 40) ^ (m_SlotState ? 0ull : (std::uint64_t)lead.GIMask * 0x9E3779B97F4A7C15ull);
        m_PerDrawKeyed = true;
        if (lead.Ref->DrawMeshIndirect(m_ModelShader, t.Mesh, *lead.Slots, m_Select, m_PerDraw, lead.DoubleSided,
                                       IndirectBuffer::Offset(b.First), (int)b.Count, &passState,
                                       m_BindlessMaps ? (int)b.First : -1))
            ++m_Stats.DrawCalls;
        m_PerDrawKeyed = false;
    };
    // The pre-passed batches test GL_EQUAL against the pre-pass depth with writes off, so their order doesn't change
    // the picture: they draw together, grouped by program, render state and material (the material bind and the
    // per-draw hook then skip their uploads between batches that bind alike). The rest keep the list's order.
    std::vector<std::uint32_t>& prepassedBatches = m_S.PrepassedBatches;
    prepassedBatches.clear();
    for (std::uint32_t i = 0; i < (std::uint32_t)batches.size(); ++i)
        if (tags[batches[i].Tag].Prepassed) prepassedBatches.push_back(i);
    std::sort(prepassedBatches.begin(), prepassedBatches.end(), [&](std::uint32_t a, std::uint32_t b) {
        const SceneOpaqueTag& x = tags[batches[a].Tag];
        const SceneOpaqueTag& y = tags[batches[b].Tag];
        if (x.Prog != y.Prog) return x.Prog < y.Prog;
        if (x.State != y.State) return x.State < y.State;
        if (x.Mat != y.Mat) return x.Mat < y.Mat;
        if (x.Object != y.Object) return x.Object < y.Object;
        return a < b;
    });
    const auto countGroup = [&](const InstanceGroups::Group& grp) {
        for (std::uint32_t k = 0; k < grp.Count; ++k) {
            const DrawItem& member = drawList[groups.Order[grp.First + k]];
            m_Stats.Triangles += member.Tris;
            m_Stats.Vertices += member.Verts;
        }
    };
    bool prepassedDrawn = false;
    std::uint32_t nextBatch = 0; // the other batches draw in order, each at the first group it holds
    for (std::size_t g = 0; g < groups.Groups.size(); ++g) {
        const auto& grp = groups.Groups[g];
        const DrawItem& it = drawList[groups.Order[grp.First]];
        if (m_S.GroupIndirect[g]) {
            if (!prepassedDrawn) {
                for (std::uint32_t i : prepassedBatches) drawBatch(batches[i]);
                prepassedDrawn = true;
            }
            for (; nextBatch < batches.size() && tags[batches[nextBatch].Tag].Group == g; ++nextBatch)
                if (!tags[batches[nextBatch].Tag].Prepassed) drawBatch(batches[nextBatch]);
            countGroup(grp);
            continue;
        }
        const GLboolean wantWrites = Prepassed(it) ? GL_FALSE : GL_TRUE;
        if (wantWrites != depthWrites) {
            glDepthMask(depthWrites = wantWrites);
            glDepthFunc(depthWrites ? GL_LEQUAL : GL_EQUAL);
        }
        m_ProbeItem = &it;
        m_InstanceBase = m_S.GroupBase[g];
        m_InstanceMode = 1;
        if (m_InstanceBase >= 0) BindInstanceXforms(false);
        it.Ref->DrawSelected(m_ModelShader, it.Xform, *it.Slots, m_Select, 1.0f, m_PerDraw, it.Pass, it.DoubleSided,
                             m_InstanceBase >= 0 ? (int)grp.Count : 1);
        m_Stats.DrawCalls += it.Meshes;
        countGroup(grp);
    }
    // The programs stay shared: a later draw that skips the per-draw hook must not read slot state. A uniform write
    // goes to the bound program, so each is bound for it, and the one bound before comes back.
    if (!m_SlotStatePrograms.empty()) {
        const unsigned bound = GLStateCache::CurrentProgram();
        for (Shader* p : m_SlotStatePrograms) {
            p->Bind();
            p->SetInt("uSlotState", 0);
        }
        if (bound) GLStateCache::UseProgram(bound);
        m_SlotStatePrograms.clear();
    }
    if (depthWrites != GL_TRUE) {
        glDepthMask(GL_TRUE);
        glDepthFunc(GL_LEQUAL);
    }
    if (m_ImpostorsOn) {
        const bool viewDepth = ctx.TxHdr && ctx.TxHdr->IsValid();
        Renderer::Get().Impostors().DrawLit(ctx.View, ctx.Proj, ctx.ViewPos, m_DepthPrepass,
                                        viewDepth ? ctx.TxHdr->MultisampleDepthTexture() : 0u,
                                        viewDepth ? ctx.TxHdr->Samples() : 0, [&](Shader& p) { m_R.ApplyFrameState(p, m_Fs); });
        m_Stats.DrawCalls += Renderer::Get().Impostors().DrawCalls();
        m_ModelShader.Bind();
    }
    }
    m_InstanceBase = -1;
    BindInstanceXforms(false); // what was bound at 27 before this pass, for whatever reads it next
    // Grass, lit (GrassRenderer): with the opaque pass.
    if (m_GrassOn) {
        GrassRenderer& grass = Renderer::Get().Grass();
        if (!m_GrassCulled) m_GrassCulled = grass.Cull(ctx.View, ctx.Proj, ctx.ViewPos);
        if (m_GrassCulled) {
            grass.DrawLit(ctx.View, ctx.Proj, !m_GrassInPrepass, [&](Shader& p) { m_R.ApplyFrameState(p, m_Fs); });
            m_ModelShader.Bind();
        }
    }
    // Nothing after this pass draws instanced: leave every program it used reading uModel again (the previews share
    // the material shaders' programs).
    for (Shader* p : m_S.AppliedPrograms) {
        p->Bind();
        p->SetInt("uInstanced", 0);
    }
    m_ModelShader.Bind();
}

void SceneRenderer::ViewPass::DrawSky() {
    const RenderFrameContext& ctx = m_Ctx;
    // PR13: sky - the physical sky - at the far plane under a GL_LEQUAL test, so the opaque pass has already
    // rejected every covered pixel. Before the transparent pass (it blends over the sky).
    // A circuit's GI bake (GIBake 1): the sky is black (the Outside layer carries it).
    if (ctx.GIBake != 1 && m_In.skyAtmosphere) m_In.skyAtmosphere->DrawSky(ctx.TxHdr);
    // The volumetric fog over the sky's pixels (every surface applied it in its own shading).
    if (m_Fs.volOn) {
        m_R.m_Volumetrics->DrawSky(ctx.TxHdr, m_Fs.vp);
        GLStateCache::Invalidate();
        m_ModelShader.Bind();
    }
}

void SceneRenderer::ViewPass::SetAlphaBlend(int on) {
    for (Shader* p : m_S.AppliedPrograms) { p->Bind(); p->SetInt("uAlphaBlend", on); }
}

// Blended, no depth write, back to front: the world's transparent pass.
void SceneRenderer::ViewPass::DrawTransparentList(std::vector<DrawItem>& list) {
    m_PassAlphaBlend = 1;
    // Every program already brought up flips to blended output; new programs picked up below get m_PassAlphaBlend via
    // the selector.
    SetAlphaBlend(1);
    SortItems(list, true);

    glEnable(GL_BLEND);
    glDepthMask(GL_FALSE);
    glBlendFuncSeparate(GL_SRC_ALPHA,  GL_ONE_MINUS_SRC_ALPHA,
                        0x0001/*GL_ONE*/, GL_ONE_MINUS_SRC_ALPHA);
    for (const DrawItem& it : list) {
        m_ProbeItem = &it;
        // Opacity comes from each transparent submesh's own slot (#112).
        it.Ref->DrawSelected(m_ModelShader, it.Xform, *it.Slots, m_Select, 1.0f, m_PerDraw, it.Pass, it.DoubleSided);
        CountDraw(it);
    }
    glDepthMask(GL_TRUE);
    glDisable(GL_BLEND);
    SetAlphaBlend(0); // restore for next frame's opaque pass
}
