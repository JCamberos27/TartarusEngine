#include "App/GameRenderer.h"

#include <string>
#include <vector>

#include "Camera.h"
#include "Flashlight.h"
#include "GLStateCache.h"
#include "gl.h"
#include "GpuScene.h"
#include "Log.h"
#include "Material.h"
#include "Profiler.h"
#include "ShaderLibrary.h"
#include "TimeOfDay.h"
#include "World.h"

#include <GLFW/glfw3.h>
#include <glm/glm.hpp>

namespace {
// The sun's direction when the scene has no lit directional light (the sky still gets a sun, just no light from it).
const glm::vec3 kDefaultSunDir(-0.4f, -1.0f, -0.3f);
} // namespace

GameRenderer::GameRenderer()
    : m_ModelShader{ShaderLibrary::ReadFileRequired("ModelVertex.glsl"), ShaderLibrary::ReadFileRequired("ModelFragment.glsl"),
                    "modelShader"},
      m_ShadowShader{ShaderLibrary::ReadFileRequired("ShadowDepth.vert.glsl"),
                     ShaderLibrary::ReadFileRequired("ShadowDepth.frag.glsl"), "shadowShader"},
      m_LocalShadowShader{ShaderLibrary::ReadFileRequired("ShadowDepth.vert.glsl"),
                          ShaderLibrary::ReadFileRequired("ShadowDepthLocal.frag.glsl"), "localShadowShader"},
      m_ClusterBuildShader{ShaderLibrary::ReadFileRequired("ClusterBuild.comp.glsl"), "clusterBuildShader"},  // #120: froxel AABBs
      m_ClusterCullShader{ShaderLibrary::ReadFileRequired("ClusterCull.comp.glsl"), "clusterCullShader"},     // #120: lights -> froxels
      m_ClusterDecalCullShader{ShaderLibrary::ReadFileRequired("ClusterDecalCull.comp.glsl"), "clusterDecalCullShader"},
      m_SsaoComputeShader{ShaderLibrary::ReadFile("Fullscreen.vert.glsl"), ShaderLibrary::ReadFile("Ssao.frag.glsl")},
      m_SsaoBlurShader{ShaderLibrary::ReadFile("Fullscreen.vert.glsl"), ShaderLibrary::ReadFile("SsaoBlur.frag.glsl")},
      m_BloomThreshShader{ShaderLibrary::ReadFile("Fullscreen.vert.glsl"), ShaderLibrary::ReadFile("BloomThreshold.frag.glsl")},
      m_BloomDownsampleShader{ShaderLibrary::ReadFile("Fullscreen.vert.glsl"), ShaderLibrary::ReadFile("BloomDownsample.frag.glsl")},
      m_BloomUpsampleShader{ShaderLibrary::ReadFile("Fullscreen.vert.glsl"), ShaderLibrary::ReadFile("BloomUpsample.frag.glsl")} {
    m_ModelShader.SetInstancing(true); // per-instance transforms (InstanceBatch.h); its fragment stage never reads uModel
    // G-MB: the full model fragment's SSBO blocks against the GPU's limit (GpuScene::kSlotStateFragmentBlocks).
    const int blocks = GpuScene::FragmentBlocks(m_ModelShader.Program());
    const std::string line = "modelShader: " + std::to_string(blocks) + " fragment SSBO blocks, limit " +
                             std::to_string(GpuScene::MaxFragmentBlocks()) + ", slot state " +
                             (GpuScene::SlotStateSupported() ? "on" : "off");
    if (blocks > GpuScene::MaxFragmentBlocks()) Log::Error(line + " (over the limit)");
    else Log::Info(line);
    glGenVertexArrays(1, &m_FsQuadVao);

    // #158: these programs re-compile themselves when a source file (or an #include) changes on disk.
    ShaderLibrary::RegisterForHotReload(m_ModelShader, "ModelVertex.glsl", "ModelFragment.glsl");
    ShaderLibrary::RegisterForHotReload(m_ShadowShader, "ShadowDepth.vert.glsl", "ShadowDepth.frag.glsl");
    ShaderLibrary::RegisterForHotReload(m_LocalShadowShader, "ShadowDepth.vert.glsl", "ShadowDepthLocal.frag.glsl");
    ShaderLibrary::RegisterForHotReload(m_SsaoComputeShader, "Fullscreen.vert.glsl", "Ssao.frag.glsl");
    ShaderLibrary::RegisterForHotReload(m_SsaoBlurShader, "Fullscreen.vert.glsl", "SsaoBlur.frag.glsl");
    ShaderLibrary::RegisterForHotReload(m_BloomThreshShader, "Fullscreen.vert.glsl", "BloomThreshold.frag.glsl");
    ShaderLibrary::RegisterForHotReload(m_BloomDownsampleShader, "Fullscreen.vert.glsl", "BloomDownsample.frag.glsl");
    ShaderLibrary::RegisterForHotReload(m_BloomUpsampleShader, "Fullscreen.vert.glsl", "BloomUpsample.frag.glsl");

    // The view inputs' game half: fixed for the renderer's life.
    m_ShadowIn.lights = &m_Lights;
    m_ShadowIn.sunShader = &m_ShadowShader;
    m_ShadowIn.localShader = &m_LocalShadowShader;
    m_ShadowIn.sunMap = &m_SunShadow;
    m_ShadowIn.spotMap = &m_SpotShadow;
    m_ShadowIn.pointMap = &m_PointShadow;

    m_View.sceneRenderer = &m_SceneRenderer;
    m_View.sceneInputs = &m_SceneInputs;
    m_View.shadowFrame = &m_ShadowFrame;
    m_View.shadowIn = &m_ShadowIn;
    m_View.depthShader = &m_ShadowShader;
    m_View.ssaoComputeShader = &m_SsaoComputeShader;
    m_View.ssaoBlurShader = &m_SsaoBlurShader;
    m_View.bloomThreshShader = &m_BloomThreshShader;
    m_View.bloomDownsampleShader = &m_BloomDownsampleShader;
    m_View.bloomUpsampleShader = &m_BloomUpsampleShader;
    m_View.fsQuadVao = m_FsQuadVao;
    m_View.tonemapper = &m_Tonemapper;
    m_View.voxelScene = &m_VoxelScene;
    m_View.debugLines = &m_DebugLines;
    m_View.gatherDebugLines = [gather = &m_DebugLineGather](const World& w, bool shapes,
                                                           const std::function<bool(entt::entity)>* only,
                                                           std::vector<float>& out) { gather->Gather(w, shapes, only, out); };
    m_View.game = {&m_GameHdr, &m_GameSsao, &m_GameBloom};
    m_View.gameLdr = &m_GameLdr;
    m_View.upscaler = &m_Upscaler;
}

GameRenderer::~GameRenderer() {
    // Drops the raw pointers to the programs above before they go (and any the host registered: it clears its own
    // first when it owns programs that outlive this).
    ShaderLibrary::ClearHotReload();
    if (m_FsQuadVao) glDeleteVertexArrays(1, &m_FsQuadVao); // the GL context (the window) outlives the renderer
}

void GameRenderer::WarmUp(World& world) {
    m_Sky.WarmUp(world.Render.Sky.CloudsEnabled);
    if (world.Render.SsaoEnabled) Ssao::WarmUp(m_SsaoComputeShader, m_SsaoBlurShader);
    if (world.Render.ShadowsEnabled) m_SunShadow.Configure(world.Render.ShadowResolution, world.Render.ShadowCascades);
    m_Ibl.WarmUp();
    m_Tonemapper.WarmUp();
    m_LightBuffer.WarmUp();
    m_Clusters.WarmUp();
    m_Decals.BindForShading(); // valid (placeholder) arrays on units 22-25 before any preview draws
    if (world.Render.VolumetricEnabled) m_SceneRenderer.WarmUpVolumetrics();
    SceneRenderer::WarmShaderVariants(world);
    SceneRenderer::WarmEffects(world);
    glUseProgram(0);
    GLStateCache::Invalidate();
}

TorchLight GameRenderer::TorchFor(const Flashlight& f) {
    TorchLight torch;
    torch.Position = f.Position; torch.Aim = f.Aim; torch.Color = f.Color;
    torch.HotIntensity = f.HotIntensity * f.Brightness(); torch.HotRange = f.HotRange;
    torch.HotOuterDeg = f.HotOuterDeg; torch.HotInnerDeg = f.HotInnerDeg;
    torch.SpillIntensity = f.SpillIntensity * f.Brightness(); torch.SpillRange = f.SpillRange;
    torch.SpillOuterDeg = f.SpillOuterDeg; torch.SpillInnerDeg = f.SpillInnerDeg;
    torch.ShadowNear = f.ShadowNear;
    torch.Profile = f.Profile ? f.Profile : "";
    torch.ProfileLevel = f.ProfileDimmer * f.Brightness();
    return torch;
}

void GameRenderer::PrepareFrame(const FrameIn& in) {
    World& world = *in.world;
    const Camera& viewCam = *in.viewCam;
    const glm::vec3 skyCameraPos = viewCam.Position;
    // The scene's one wind (SkySettings): grass, plants, trees and impostors all read it, toward the clouds' bearing.
    {
        Material::WindField wind;
        wind.Strength = world.Render.Sky.WindStrength;
        wind.Gustiness = world.Render.Sky.WindGustiness;
        wind.GustSpeed = world.Render.Sky.WindGustSpeed;
        wind.CameraPos = skyCameraPos;
        Material::SetWind(TimeOfDay::BearingToXZ(world.Render.Sky.CloudWindDirectionDegrees, world.Render.Sky.NorthOffsetDegrees), wind);
    }
    // Physical sky: its clock places the sun and moon, and the first lit directional light takes the resolved direction
    // and the atmosphere-filtered colour (SkyAtmosphere) - warm and dim at sunset, the moon's by night.
    m_Sky.Tick(world.Render.Sky, in.playing ? in.gameDt : in.dt);

    // The frame's lights and shadow slots, built ONCE per frame and shared by every view (#122).
    std::vector<entt::entity> overBudget = std::move(m_Lights.OverBudget); // kept for its storage (Gather clears it)
    m_Lights = FrameLights{};
    m_Lights.OverBudget = std::move(overBudget);
    {
        LightGatherInputs lightIn;
        lightIn.world = &world;
        lightIn.lights = &m_LightBuffer;
        lightIn.atmosphere = &m_Sky;
        lightIn.viewCam = &viewCam; // the view the point/spot lights fade by
        lightIn.skyCameraPos = skyCameraPos;
        lightIn.defaultSunDir = kDefaultSunDir;
        lightIn.physicalSky = true;
        lightIn.prefabMode = in.prefabMode;
        lightIn.frame = in.frame;
        lightIn.dt = in.dt; // real time: the shadow fades run while paused too, like the editor camera
        lightIn.snapShadowFades = in.snapShadowFades;
        lightIn.torch = in.torch;
        lightIn.suppressed = in.lightSuppressed;
        m_LightGather.Gather(lightIn, m_Lights);
    }
    m_ShadowIn.world = &world;
    m_ShadowIn.frame = in.frame;

    // #163 - spot/point shadows render once per frame, so they use the LOD levels of the camera the user is mainly
    // looking through (each view's draw re-applies its own).
    {
        PROFILE_SCOPE("LOD Select");
        world.ApplyLod(viewCam.Position, viewCam.ProjectionMatrix(1.0f));
    }
    m_ShadowFrame.RenderLocal(m_ShadowIn); // spot and point maps (#119), once per frame

    // Physical sky: the frame's LUTs, cloud shadows and (when the sky has changed) the environment capture the IBL
    // bake below convolves. A scene without a lit directional light still gets a sun in its sky, just no light from it.
    if (!m_Lights.SkyResolved)
        m_Lights.Sky = m_Sky.ResolveLighting(world.Render.Sky, glm::normalize(kDefaultSunDir),
                                             glm::vec3(1.0f, 0.95f, 0.85f) * 5.0f, 0.53f, skyCameraPos);
    if (!m_SkyCaptured) m_Sky.ForceEnvironmentCapture();
    m_SkyCaptured = true;
    m_Sky.PrepareFrame(world.Render.Sky, m_Lights.Sky, skyCameraPos);

    // IBL probes (#196): baked from the sky, NOT per frame. A forced capture (scene load) convolves at once; the
    // periodic re-captures (drifting clouds every 4 s, the sun moving, edits) are small changes, so their convolution
    // is spread over the next 12 frames instead of spiking one.
    {
        const bool urgent = m_Sky.EnvironmentDirty() && (m_Sky.EnvironmentUrgent() || !m_Ibl.IsValid());
        if (m_Sky.EnvironmentDirty() && !urgent) {
            m_Ibl.RequestAmortizedBake();
            m_Sky.MarkEnvironmentBaked();
        }
        if (urgent || m_Ibl.AmortizedBakeRunning()) {
            PROFILE_SCOPE("IBL Bake (Sky)");
            PROFILE_GPU_SCOPE("IBL Bake (Sky)");
            if (urgent) {
                m_Ibl.BakeFromCubemap(m_Sky.EnvironmentCube(), SkyAtmosphere::kEnvSize, 0.0f, 0.0f);
                m_Sky.MarkEnvironmentBaked();
            } else {
                m_Ibl.StepAmortizedBake(m_Sky.EnvironmentCube(), SkyAtmosphere::kEnvSize, 0.0f, 0.0f);
            }
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            glViewport(0, 0, in.windowW, in.windowH);
            GLStateCache::Invalidate();
        }
    }

    // PR14: the probe list from the scene (a cheap CPU gather, once per frame).
    {
        PROFILE_SCOPE("Probe Gather");
        m_ProbeArray.Update(world);
        m_ProbeCapture.Sync(m_ProbeArray, m_Ibl.IsValid(), glfwGetTime());
        // Live GI (phase 3) writes the volumes' bricks itself while it runs; the baker keeps them.
        m_GiVolumes.SetLive(world.Render.LiveGIEnabled && GpuScene::Enabled() && !m_GiVolumes.Baking());
        m_GiVolumes.Update(world);
    }
    // Live GI (phase 1): the voxel scene follows the camera the user is mainly looking through and takes this frame's
    // scene changes. After the local shadows' Sync, so the GPU scene is current.
    m_VoxelScene.Update(world, viewCam.Position, &m_LightBuffer, &m_GiVolumes, &m_Ibl);

    // audit #359 pass 2: what every view's scene draw reads, gathered once the shadow / IBL / cluster prerequisites
    // above have run.
    SceneRenderInputs& s = m_SceneInputs;
    s = SceneRenderInputs{};
    s.skyAtmosphere      = &m_Sky;
    s.modelShader        = &m_ModelShader;
    s.depthShader        = &m_ShadowShader;
    s.clusterBuildShader = &m_ClusterBuildShader;
    s.clusterCullShader  = &m_ClusterCullShader;
    s.sunShadow          = &m_SunShadow;
    s.spotShadow         = &m_SpotShadow;
    s.pointShadow        = &m_PointShadow;
    s.iblProbe           = &m_Ibl;
    s.probeArray         = &m_ProbeArray;
    s.giVolumes          = &m_GiVolumes;
    s.lightBuffer        = &m_LightBuffer;
    s.clusterGrid        = &m_Clusters;
    s.decals             = &m_Decals;
    s.decalCullShader    = &m_ClusterDecalCullShader;
    s.sunShadowsReady    = false; // set per view in ViewPipeline::DrawScene (#109)
    s.frameLightCount    = m_Lights.LightCount;
    s.sunAngularDeg       = m_Lights.SunAngularDeg;
    s.sunShadowSoftness   = m_Lights.SunShadowSoftness;
    s.sunShadowBias       = m_Lights.SunShadowBias;
    s.sunShadowNormalBias = m_Lights.SunShadowNormalBias;
    s.spotShadowCount      = m_Lights.SpotCount;
    s.spotShadowVP         = m_Lights.SpotVP;
    s.spotShadowPos        = m_Lights.SpotPos;
    s.spotShadowFar        = m_Lights.SpotFar;
    s.spotShadowHalfTan    = m_Lights.SpotHalfTan;
    s.spotShadowBias       = m_Lights.SpotBias;
    s.spotShadowNormalBias = m_Lights.SpotNormalBias;
    s.spotShadowSoftness   = m_Lights.SpotSoftness;
    s.spotShadowWeight     = m_Lights.SpotWeight;
    s.pointShadowCount      = m_Lights.PointCount;
    s.pointShadowFar        = m_Lights.PointFar;
    s.pointShadowBias       = m_Lights.PointBias;
    s.pointShadowNormalBias = m_Lights.PointNormalBias;
    s.pointShadowSoftness   = m_Lights.PointSoftness;
    s.pointShadowWeight     = m_Lights.PointWeight;
    s.shadowsEnabled   = world.Render.ShadowsEnabled;
    s.ssaoEnabled      = world.Render.SsaoEnabled;
    s.postFxOff        = in.postFxOff;
    s.ssaoIntensity    = world.Render.SsaoIntensity;
    s.layerVisibleMask = in.layerVisibleMask;

    m_View.world = &world;
}

void GameRenderer::StepProbeCaptures(int windowW, int windowH) {
    if (!m_ProbeCapture.Busy()) return;
    PROFILE_SCOPE("Probe Capture");
    PROFILE_GPU_SCOPE("Probe Capture");
    m_ProbeCapture.Step(m_Ibl, m_ProbeArray, [&](const RenderFrameContext& c) { m_Pipeline.DrawScene(m_View, c, nullptr); });
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, windowW, windowH);
    GLStateCache::Invalidate();
}

RenderStats GameRenderer::RenderGame(const Camera& cam, int outW, int outH, unsigned outFbo, int renderHeight,
                                     bool overlayInPlayOnly) {
    int rw = outW, rh = outH; // internal 3D resolution
    Upscaler::InternalSize(outW, outH, renderHeight, rw, rh);
    const float aspect = (float)outW / (float)outH;
    RenderStats stats;
    m_Pipeline.RenderGameFrame(m_View, cam.ViewMatrix(), cam.ProjectionMatrix(aspect), cam.Position, rw, rh, outFbo, outW,
                               outH, overlayInPlayOnly, stats);
    return stats;
}
