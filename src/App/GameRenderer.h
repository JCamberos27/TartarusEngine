#pragma once

#include <cstdint>
#include <functional>

#include <entt/entt.hpp>

#include "Bloom.h"
#include "CascadedShadowMap.h"
#include "ClusterGrid.h"
#include "DebugLineRenderer.h"
#include "DecalSystem.h"
#include "Framebuffer.h"
#include "GIVolumes.h"
#include "HdrTarget.h"
#include "IblProbe.h"
#include "LightBuffer.h"
#include "LightGather.h"
#include "PointShadowMap.h"
#include "ReflectionProbeArray.h"
#include "ReflectionProbeCapture.h"
#include "RenderStats.h"
#include "SceneRenderer.h"
#include "Shader.h"
#include "ShadowFrame.h"
#include "SkyAtmosphere.h"
#include "SpotShadowMap.h"
#include "Ssao.h"
#include "Tonemapper.h"
#include "Upscaler.h"
#include "VoxelScene.h"
#include "ViewPipeline.h"

#include "App/DebugLineGather.h"

class Camera;
class Window;
class World;
struct Flashlight;

// The game's renderer: every GPU resource a frame of the running game needs (the model and shadow programs, the
// sky and its IBL, the light and decal clusters, the shadow maps, the probes and GI volumes, the game view's HDR,
// SSAO, bloom, tonemap and upscale targets) and the once-a-frame work before any view draws. The editor and the
// player build both own one. The editor adds its Scene tab around it (Editor/SceneViewRender.cpp) and fills the
// view inputs' Scene-tab fields itself.
//
// Construct it after ShaderLibrary::Init and GpuScene::InitSlotStateSupport, while the GL context is current.
class GameRenderer {
public:
    GameRenderer();
    ~GameRenderer();
    GameRenderer(const GameRenderer&) = delete;
    GameRenderer& operator=(const GameRenderer&) = delete;

    // First-use stalls moved behind a scene load: the programs and volumes the scene is about to need, built now
    // instead of on its first frames (sky ~270 ms, SSAO ~100 ms, shadow array alloc).
    void WarmUp(World& world);

    // What the frame's preparation reads.
    struct FrameIn {
        World* world = nullptr;
        std::uint64_t frame = 0;
        float dt = 0.0f;               // real time (shadow fades, the sky while editing)
        float gameDt = 0.0f;           // the game clock (the sky while playing)
        bool playing = false;
        const Camera* viewCam = nullptr; // the view the lights fade by, the LOD and the sky are placed from
        const TorchLight* torch = nullptr; // the player's flashlight, lit (TorchFor)
        bool prefabMode = false;
        bool snapShadowFades = false;  // --bake-gi: every shadow at full strength
        std::function<bool(entt::entity)> lightSuppressed; // the editor's solo / mute (empty: every light)
        bool postFxOff = false;        // F8
        std::uint32_t layerVisibleMask = ~0u;
        int windowW = 0, windowH = 0;  // the default framebuffer, restored after the IBL bake
    };

    // The frame's shared work before any view draws: the wind, the sky's clock, the light SSBO and shadow slots,
    // the spot and point shadow maps, this frame's LOD levels, the sky's LUTs and IBL, the probe and GI volume
    // lists, then the scene-draw and view inputs (Lights(), SceneInputs(), View()).
    void PrepareFrame(const FrameIn& in);

    // The reflection probes' room captures: this frame's share, before any view draws.
    void StepProbeCaptures(int windowW, int windowH);

    // The game camera's frame into `outFbo` (0: the window), drawn at the internal resolution for `renderHeight`
    // (0: native) and upscaled. Returns its stats.
    RenderStats RenderGame(const Camera& cam, int outW, int outH, unsigned outFbo, int renderHeight,
                           bool overlayInPlayOnly);

    // The flashlight as the light gather wants it (its brightness folded in).
    static TorchLight TorchFor(const Flashlight& flashlight);

    // The view inputs: the game's half is filled here (PrepareFrame); the host sets window, playing, settings,
    // gatherPlayerStandIn and, in the editor, the Scene tab's targets.
    ViewPipelineInputs& View() { return m_View; }
    ViewPipeline& Pipeline() { return m_Pipeline; }
    FrameLights& Lights() { return m_Lights; }
    SceneRenderInputs& SceneInputs() { return m_SceneInputs; }

    SkyAtmosphere& Sky() { return m_Sky; }
    IblProbe& Ibl() { return m_Ibl; }
    ReflectionProbeCapture& ProbeCapture() { return m_ProbeCapture; }
    GIVolumes& GiVolumes() { return m_GiVolumes; }
    VoxelScene& Voxels() { return m_VoxelScene; }
    LightGather& LightGatherer() { return m_LightGather; }
    ClusterGrid& Clusters() { return m_Clusters; }
    DecalSystem& Decals() { return m_Decals; }
    Shader& SsaoComputeShader() { return m_SsaoComputeShader; }
    Shader& SsaoBlurShader() { return m_SsaoBlurShader; }
    Shader& BloomThreshShader() { return m_BloomThreshShader; }
    Shader& BloomDownsampleShader() { return m_BloomDownsampleShader; }
    Shader& BloomUpsampleShader() { return m_BloomUpsampleShader; }
    unsigned FullscreenVao() const { return m_FsQuadVao; }

private:
    // The core programs. ReadFileRequired: a missing shader directory throws at startup instead of reaching the
    // driver as an empty source.
    Shader m_ModelShader;
    Shader m_ShadowShader;
    Shader m_LocalShadowShader; // spot/point: linear depth
    Shader m_ClusterBuildShader;
    Shader m_ClusterCullShader;
    Shader m_ClusterDecalCullShader;
    unsigned m_FsQuadVao = 0;     // attribute-less: positions come from gl_VertexID
    DebugLineRenderer m_DebugLines;
    DebugLineGather m_DebugLineGather;
    SkyAtmosphere m_Sky;
    IblProbe m_Ibl;
    bool m_SkyCaptured = false;   // the sky's first environment capture forced
    ReflectionProbeArray m_ProbeArray;
    ReflectionProbeCapture m_ProbeCapture;
    GIVolumes m_GiVolumes;
    VoxelScene m_VoxelScene; // live GI, phase 1: the scene as voxels (off unless the scene turns Live GI on)
    Shader m_SsaoComputeShader;
    Shader m_SsaoBlurShader;
    Shader m_BloomThreshShader;
    Shader m_BloomDownsampleShader;
    Shader m_BloomUpsampleShader;
    // The game view's own targets (the editor's Scene tab keeps its own, at its own size).
    Ssao m_GameSsao;
    Bloom m_GameBloom;
    HdrTarget m_GameHdr;
    Tonemapper m_Tonemapper;
    Upscaler m_Upscaler;
    Framebuffer m_GameLdr;
    LightBuffer m_LightBuffer;
    ClusterGrid m_Clusters;
    DecalSystem m_Decals;
    CascadedShadowMap m_SunShadow;
    SpotShadowMap m_SpotShadow;
    PointShadowMap m_PointShadow;
    LightGather m_LightGather;
    ShadowFrame m_ShadowFrame;
    SceneRenderer m_SceneRenderer;
    ViewPipeline m_Pipeline;

    // This frame's.
    FrameLights m_Lights;
    ShadowFrameInputs m_ShadowIn;
    SceneRenderInputs m_SceneInputs;
    ViewPipelineInputs m_View;
};
