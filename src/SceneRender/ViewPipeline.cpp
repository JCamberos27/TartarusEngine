#include "ViewPipeline.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include "Bloom.h"
#include "FullscreenPass.h"
#include "Camera.h"
#include "DebugLineRenderer.h"
#include "Components.h"
#include "Framebuffer.h"
#include "Frustum.h"
#include "GLStateCache.h"
#include "gl.h"
#include "HdrTarget.h"
#include "Model.h"
#include "Profiler.h"
#include "ProjectSettings.h"
#include "RenderFrameContext.h"
#include "ShadowFrame.h"
#include "Shader.h"
#include "Ssao.h"
#include "Upscaler.h"
#include "VoxelScene.h"
#include "Window.h"
#include "World.h"

namespace {

// The collider overlay's line list, rebuilt per draw (single GL thread); kept to reuse its capacity.
std::vector<float> s_DebugLineVerts;
} // namespace

// F7's light views (1 Lighting, 2 Albedo, 3 Roughness / Metal, 4 Light complexity -> 4..7, 5 GI only -> 8) override
// Normals (1).
int ViewPipeline::DebugViewFor(const ViewRenderSettings& s) {
    const int light = std::clamp(s.lightDebug, 0, 5);
    if (light == 5) return 8;
    if (light != 0) return 3 + light;
    return s.shading == ViewShading::Normals ? 1 : 0;
}

void ViewPipeline::DrawDebugLines(const ViewPipelineInputs& in, const World& world, const glm::mat4& view, const glm::mat4& proj,
                    bool shapes, const std::function<bool(entt::entity)>* only) {
    if (!in.debugLines || !in.gatherDebugLines) return;
    in.gatherDebugLines(world, shapes, only, s_DebugLineVerts);
    in.debugLines->Draw(proj * view, s_DebugLineVerts.data(), s_DebugLineVerts.size());
}
// The skeletons of the models whose Show Skeleton is on (Model::SetShowSkeleton): bones yellow, to their parent.
void ViewPipeline::DrawSkeletonLines(const ViewPipelineInputs& in, const World& world, const glm::mat4& view, const glm::mat4& proj) {
    if (!in.debugLines) return;
    static std::vector<std::pair<glm::vec3, glm::vec3>> segments;
    static std::vector<float> verts;
    segments.clear();
    verts.clear();
    for (auto [e, r] : world.Registry.view<const RenderableComponent>(entt::exclude<InactiveTag>).each())
        if (Model* m = world.ModelOf(r); m && m->ShowSkeleton()) m->SkeletonLines(world.GetCachedWorldTransform(e), segments);
    const glm::vec3 c(1.0f, 0.85f, 0.2f);
    for (const auto& [a, b] : segments)
        verts.insert(verts.end(), {a.x, a.y, a.z, c.r, c.g, c.b, 1.0f, b.x, b.y, b.z, c.r, c.g, c.b, 1.0f});
    if (!verts.empty()) in.debugLines->Draw(proj * view, verts.data(), verts.size());
}
// #162 - the scene's post settings for the final tonemap pass.
PostSettings ViewPipeline::MakePostSettings(const ViewPipelineInputs& in, unsigned int bloomTex, float bloomIntensity) {
    const World& world = *in.world;
    PostSettings p;
    // Live GI's voxel view shows stored albedo / normals: no exposure, bloom, grade or tone curve on top, or a night
    // scene's exposure washes them out to white.
    if (in.voxelScene && in.settings.voxelDebug >= 0) {
        p.Operator = (int)Tonemapper::Operator::None;
        p.Dither = false;
        return p;
    }
    p.ExposureEV = world.Render.ExposureEV;
    p.Operator = world.Render.TonemapOperator;
    if (in.settings.postFxOff) return p; // F8: exposure and the tonemap only - no bloom or grade
    p.BloomTexture = bloomTex;
    p.BloomIntensity = bloomIntensity;
    p.Temperature = world.Render.GradeTemperature;
    p.Tint = world.Render.GradeTint;
    p.Contrast = world.Render.GradeContrast;
    p.Saturation = world.Render.GradeSaturation;
    for (int i = 0; i < 3; ++i) p.ColorFilter[i] = world.Render.GradeColorFilter[i];
    return p;
}

// Shared by the Scene view, the game camera and the probe captures, so they can never silently
// diverge. Editor-only visualization (selection outline/highlight, drag-preview
// ghost, grid, wireframe) is deliberately NOT part of this — the Game View should
// show exactly what Play Mode does, never editor debug shading.
// ctx.EditorView: the editor Scene viewport (not the Game view). Only that pass applies
// editor-only visibility filters — the per-layer visibility mask (#236 A1) and the
// per-entity HiddenInSceneTag (#236 B). The running game and its Game view draw everything.
void ViewPipeline::DrawScene(const ViewPipelineInputs& in, const RenderFrameContext& ctx,
                             RenderStats* outStats) {
    World& world = *in.world;
    { PROFILE_SCOPE("LOD Select"); world.LodSmooth = !(ctx.GIBake && ctx.GIBakePinClocks); world.ApplyLod(ctx.ViewPos, ctx.Proj); } // #163 - this view's LOD levels (sun shadows too)
    in.sceneInputs->sunShadowsReady = in.shadowFrame->RenderSun(*in.shadowIn, ctx.View, ctx.Proj); // #109
    in.sceneRenderer->RenderScene(world, ctx, *in.sceneInputs, outStats);
}

// The occlusion + blur from `target`'s depth, however that depth was filled.
void ViewPipeline::SsaoCompute(const ViewPipelineInputs& in, Ssao& target, const glm::mat4& proj) {
    PROFILE_GPU_SCOPE("SSAO Compute + Blur");
    FullscreenPass pass; // one state save/restore for both passes
    target.Compute(*in.ssaoComputeShader, proj, in.world->Render.SsaoRadius, in.world->Render.SsaoBias);
    target.Blur(*in.ssaoBlurShader);
    GLStateCache::Invalidate();
}

// #111 — the SSAO depth pre-pass, shared by the Scene view, the docked Game view and
// maximised Play (it was pasted three times). Uses the main pass's visibility rules:
// inactive entities, and in the editor Scene view HiddenInScene + the layer mask, are
// skipped (they used to leave AO "ghosts"); transparent-queue objects write no depth
// in the main pass so they don't here either; everything outside the view is culled.
void ViewPipeline::SsaoDepthPrepass(const ViewPipelineInputs& in, Ssao& target, int w, int h, const glm::mat4& view,
                                    const glm::mat4& proj, bool editorView) {
    World& world = *in.world;
    Shader& shadowShader = *in.depthShader;
    world.ApplyLod(glm::vec3(glm::inverse(view)[3]), proj); // #163 - same levels as the draw
    glBindFramebuffer(GL_FRAMEBUFFER, target.DepthFbo());
    glViewport(0, 0, w, h);
    glClear(GL_DEPTH_BUFFER_BIT);
    glEnable(GL_DEPTH_TEST);
    glDepthMask(GL_TRUE);
    glEnable(GL_CULL_FACE);
    glCullFace(GL_BACK);
    glDisable(GL_BLEND);

    shadowShader.Bind();
    shadowShader.SetMat4("uLightViewProj", proj * view);
    const Frustum frustum = Frustum::FromViewProj(proj * view);
    // What the view sees: opaque, in the frustum like the main pass.
    VisibilityQuery seen;
    seen.EditorView = editorView;
    seen.LayerVisibleMask = in.sceneInputs->layerVisibleMask;
    seen.SkipTransparent = true;
    seen.Cull = &frustum;
    // Same small-object cull as the main pass (SceneRenderer), so the two agree on what stands in front.
    const glm::vec3 seenEye = glm::vec3(glm::inverse(view)[3]);
    if (std::abs(proj[3][3]) < 0.5f) {
        seen.SizeCullEye = &seenEye;
        seen.SizeCullProjScale = proj[1][1];
        seen.MinScreenHeight = ProjectSettings::Quality().SmallObjectCullHeight;
    }
    GatherVisible(world, seen, m_PrepassVisible);
    m_PrepassDraws.clear();
    for (const VisibleRenderable& v : m_PrepassVisible) {
        auto& rc = *v.Renderable;
        m_PrepassDraws.push_back({v.Mesh, &world.MaterialsOf(rc), &v.Xform, false, 0, 1, v.Slot});
    }
    DrawDepthCasters(shadowShader, m_PrepassDraws, -1, &world);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    GLStateCache::Invalidate();

    SsaoCompute(in, target, proj);
}

// The view's HDR target sized, cleared and bound.
void ViewPipeline::BeginView(const ViewPipelineInputs& in, const ViewTargets& t, int w, int h) {
    HdrTarget& hdr = *t.hdr;
    hdr.Resize(w, h, in.world->Render.MsaaSamples);
    hdr.BindForRender();
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
}

// PR15: SSAO depth pre-pass — runs before the world draw so the occlusion map is ready.
// Reuses the depth shader (ShadowDepth.vert.glsl) with uLightViewProj = proj * view.
// audit #358 — if any SSAO FBO came back incomplete, skip the passes outright
// (the scene just renders without ambient occlusion) instead of drawing into a
// zero/invalid framebuffer. True = SSAO takes the depth pre-pass's depth instead (RenderFrameContext::SsaoFromPrepass).
bool ViewPipeline::SsaoPrepass(const ViewPipelineInputs& in, const ViewTargets& t, bool ssaoOn, int w, int h,
                               const glm::mat4& view, const glm::mat4& proj, bool editorView, const char* scope) {
    Ssao& ssao = *t.ssao;
    if (ssaoOn) {
        const SceneRenderSettings& r = in.world->Render;
        ssao.SetSsgi(r.SsgiEnabled, r.SsgiRadius, r.SsgiIntensity); // before Resize: it picks the occlusion format
        ssao.Resize(w, h);
        ssao.SetView(view);
    }
    const bool fromPrepass = ssaoOn && ssao.IsValid() && ProjectSettings::Quality().DepthPrepass;
    if (ssaoOn && ssao.IsValid() && !fromPrepass) {
        PROFILE_SCOPE(scope);
        PROFILE_GPU_SCOPE(scope);
        SsaoDepthPrepass(in, ssao, w, h, view, proj, editorView);

        t.hdr->BindForRender(); // restore for the main scene draw
    }
    return fromPrepass;
}

// The world pass into the view's HDR target: ctx carries the view; this adds SSAO-from-prepass.
void ViewPipeline::DrawWorld(const ViewPipelineInputs& in, const ViewTargets& t, RenderFrameContext& ctx,
                             bool ssaoFromPrepass, RenderStats* stats) {
    if (ssaoFromPrepass) {
        Ssao* ssao = t.ssao;
        const glm::mat4 proj = ctx.Proj;
        ctx.SsaoFromPrepass = [this, &in, ssao, proj] { SsaoCompute(in, *ssao, proj); };
    }
    DrawScene(in, ctx, stats);
    // Live GI's voxel debug view replaces the lit scene, in either view.
    if (in.voxelScene && in.settings.voxelDebug >= 0 && !ctx.ProbeCapture && ctx.GIBake == 0)
        in.voxelScene->DrawDebug(ctx.Proj * ctx.View, ctx.ViewPos, in.settings.voxelDebug);
}

// PR16: Bloom — soft-knee threshold + mip-pyramid blur before tonemapping.
// Resize takes the FULL view resolution; Bloom halves it internally for mip 0.
void ViewPipeline::ComputeBloom(const ViewPipelineInputs& in, const ViewTargets& t, unsigned int srcTex, int w, int h,
                                const char* scope, unsigned int& glowTex, float& glowIntensity) {
    World& world = *in.world;
    glowTex = 0u;
    glowIntensity = 0.0f;
    if (!world.Render.BloomEnabled || in.settings.postFxOff) return; // F8 off: no bloom
    PROFILE_GPU_SCOPE(scope);
    Bloom& bloom = *t.bloom;
    bloom.Resize(w, h);
    // audit #358 — only run the pyramid passes if every mip FBO validated
    // complete; otherwise the frame simply has no bloom glow added.
    if (bloom.IsValid()) {
        bloom.Compute(*in.bloomThreshShader, *in.bloomDownsampleShader, *in.bloomUpsampleShader,
                      srcTex,
                      world.Render.BloomThreshold,
                      world.Render.BloomKnee);
        glowTex = bloom.GlowTexture();
        glowIntensity = world.Render.BloomIntensity;
    }
    GLStateCache::Invalidate();
}

void ViewPipeline::RenderGameFrame(const ViewPipelineInputs& in, const glm::mat4& view, const glm::mat4& proj,
                                   const glm::vec3& eye, int rw, int rh, unsigned outFbo, int outW, int outH,
                                   bool overlayInPlayOnly, RenderStats& stats) {
    World& world = *in.world;
    const ViewTargets& t = in.game;
    HdrTarget& gameHdr = *t.hdr;
    const bool playing = *in.playing;
    const bool scaled = rw != outW || rh != outH;
    BeginView(in, t, rw, rh);
    // First-person view models draw squeezed in front in the game view's camera passes (Model::SetViewModelDepth).
    const Model::ViewModelDepthScope viewModels;
    // SSAO depth pre-pass - the Game view's own Ssao instance/resolution, apart from the Scene view's (see the
    // gameSsao declaration). The two callers are mutually exclusive per frame, so no resize thrash.
    const bool gameSsaoOn = world.Render.SsaoEnabled && !in.settings.postFxOff; // F8
    const bool gameSsaoFromPrepass = SsaoPrepass(in, t, gameSsaoOn, rw, rh, view, proj, /*editorView=*/false,
                                                 "SSAO Depth Pre-pass (Game)");

    // F5's draw mode and F7's light view reach the game camera too.
    const ViewShading gameShading = in.settings.shading;
    const bool gameWire = gameShading == ViewShading::Wireframe;
    if (gameWire) glPolygonMode(GL_FRONT_AND_BACK, GL_LINE);
    {
        RenderFrameContext gameCtx{ view, proj, eye, /*Unlit=*/gameShading == ViewShading::Unlit,
                                    /*EditorView=*/false, /*DebugView=*/DebugViewFor(in.settings),
                                    &gameHdr, t.ssao };
        DrawWorld(in, t, gameCtx, gameSsaoFromPrepass, &stats);
    }
    if (gameWire) glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);

    // Physics debug overlay over the game view (#185, F6 Physics) - depth-tested, no depth write.
    if ((playing || !overlayInPlayOnly) && in.settings.playDebugOverlay) {
        glEnable(GL_DEPTH_TEST); glDepthMask(GL_FALSE);
        DrawDebugLines(in, world, view, proj, in.settings.showColliders, nullptr);
        glDepthMask(GL_TRUE);
    }
    // The player's stand-in body (third person, no character model yet).
    if (playing && in.debugLines && in.gatherPlayerStandIn) {
        static std::vector<float> s_StandIn;
        in.gatherPlayerStandIn(s_StandIn);
        if (!s_StandIn.empty()) {
            glEnable(GL_DEPTH_TEST); glDepthMask(GL_FALSE);
            in.debugLines->Draw(proj * view, s_StandIn.data(), s_StandIn.size());
            glDepthMask(GL_TRUE);
        }
    }

    gameHdr.ResolveTo();
    if (gameSsaoOn) { PROFILE_GPU_SCOPE("SSGI Capture (Game)"); t.ssao->CaptureLit(gameHdr.ResolvedColorTexture()); }
    {
    FullscreenPass postChain; // bloom, tonemap, upscale: one state save/restore for the chain
    unsigned int gameColorTex = gameHdr.ResolvedColorTexture();

    // PR16: Bloom for the Game view - own Bloom instance (see gameBloom declaration).
    unsigned int bloomGlowTex   = 0u;
    float        bloomGlowIntensity = 0.0f;
    ComputeBloom(in, t, gameColorTex, rw, rh, "Bloom (Game)", bloomGlowTex, bloomGlowIntensity);
    {
    PROFILE_GPU_SCOPE("Tonemap");
    const PostSettings post = MakePostSettings(in, bloomGlowTex, bloomGlowIntensity);
    if (scaled) {
        in.gameLdr->Resize(rw, rh);
        in.tonemapper->Apply(gameColorTex, in.gameLdr->Handle(), rw, rh, post);
    } else {
        in.tonemapper->Apply(gameColorTex, outFbo, outW, outH, post);
    }
    }
    if (scaled) {
        PROFILE_GPU_SCOPE("Upscale");
        in.upscaler->Apply(in.gameLdr->ColorTexture(), rw, rh, outFbo, 0, 0, outW, outH, in.settings.renderSharpness);
    }
    }
}
