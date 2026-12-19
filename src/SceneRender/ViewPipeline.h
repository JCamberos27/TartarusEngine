#pragma once
#include <functional>
#include <vector>

#include <entt/entt.hpp>
#include <glm/glm.hpp>

#include "RenderStats.h"
#include "InstanceBatch.h"
#include "SceneRenderer.h"
#include "Tonemapper.h" // PostSettings

class World;
class Camera;
class Window;
class Shader;
class Framebuffer;
class HdrTarget;
class Ssao;
class Bloom;
class Tonemapper;
class Upscaler;
class VoxelScene;
class Grid;
class DebugLineRenderer;
class TintOverlayRenderer;
class SelectionOutline;
class ShadowFrame;
struct ShadowFrameInputs;
struct RenderFrameContext;

// How a view is drawn, as the editor's view modes set it (F5 draw mode, F7 light views, F8 post off, F6 physics
// overlay, the upscale sharpness). Plain data so the render paths read no editor state; the host fills it from the
// editor's settings each time it renders a view (EditorViewSettings in Editor/SceneViewRender.h). A player build
// leaves it at its defaults.
enum class ViewShading { Shaded, Wireframe, Unlit, Normals };
struct ViewRenderSettings {
    ViewShading shading = ViewShading::Shaded;
    int lightDebug = 0;             // F7: 0 off, 1 Lighting, 2 Albedo, 3 Roughness / Metal, 4 Light complexity, 5 GI only
    bool postFxOff = false;         // F8: no post chain, fog or AO
    bool playDebugOverlay = false;  // the physics overlay over the game view
    bool showColliders = false;     // that overlay's collider shapes
    float renderSharpness = 0.5f;   // RCAS strength for the upscale, 0..1
    int voxelDebug = -1;            // live GI: the voxel scene over the view (VoxelScene::DrawDebug's mode), -1 off
};

// One view's offscreen targets: the Scene tab and the game camera each keep their own, sized independently
// (both can render in the same frame at different resolutions, so sharing would thrash their Resize()).
struct ViewTargets {
    HdrTarget* hdr = nullptr;            // MSAA linear HDR the world draws into
    Ssao* ssao = nullptr;                // PR15: depth pre-pass FBO + occlusion
    Bloom* bloom = nullptr;              // PR16: threshold + mip-pyramid blur
};

// What the Scene and Game view render paths read, gathered once per frame (the Renderer/ShadowFrame pattern: pointers
// to main's long-lived objects, no ownership). `playing` is a pointer because Play can start or
// stop between the Scene view's render and the Game view's (the action bar's Play/Stop runs in between).
struct ViewPipelineInputs {
    World* world = nullptr;
    const Window* window = nullptr;
    const bool* playing = nullptr;
    ViewRenderSettings settings;

    // The scene draw (drawScene): the renderer, its per-frame inputs and the sun's cascades.
    SceneRenderer* sceneRenderer = nullptr;
    SceneRenderInputs* sceneInputs = nullptr; // sunShadowsReady is set per view
    ShadowFrame* shadowFrame = nullptr;
    const ShadowFrameInputs* shadowIn = nullptr;

    // Shaders
    Shader* depthShader = nullptr; // ShadowDepth: the SSAO depth pre-pass (uLightViewProj = proj * view)
    Shader* ssaoComputeShader = nullptr;
    Shader* ssaoBlurShader = nullptr;
    Shader* bloomThreshShader = nullptr;
    Shader* bloomDownsampleShader = nullptr;
    Shader* bloomUpsampleShader = nullptr;
    Shader* outlineModelShader = nullptr;
    Shader* outlineDilateShader = nullptr;
    unsigned int fsQuadVao = 0;

    // Shared passes
    Tonemapper* tonemapper = nullptr;
    DebugLineRenderer* debugLines = nullptr;
    VoxelScene* voxelScene = nullptr; // live GI's voxels (settings.voxelDebug draws them)
    // Fills the collider overlay's line list (world, draw collider shapes, optional entity filter, out). The App
    // wires it to its DebugLineGather, which reads Physics / Game state the Renderer doesn't include.
    std::function<void(const World&, bool, const std::function<bool(entt::entity)>*, std::vector<float>&)>
        gatherDebugLines;
    // Fills (replaces) the player's stand-in body lines for the game view while playing: empty when nothing should draw
    // (first person, no player). Drawn depth-tested whatever the debug overlay's prefs; the App wires it.
    std::function<void(std::vector<float>&)> gatherPlayerStandIn;

    // The Scene tab (editor viewport)
    ViewTargets scene;
    Framebuffer* sceneLdr = nullptr; // tonemap output the Scene tab shows via ImGui::Image
    TintOverlayRenderer* tintOverlay = nullptr;
    Grid* grid = nullptr;
    SelectionOutline* selectionOutline = nullptr;

    // The game camera (docked Game view and maximized Play)
    ViewTargets game;
    Framebuffer* gameLdr = nullptr; // the internal-resolution tonemap target the upscaler scales from
    Upscaler* upscaler = nullptr;
};

// The Scene view and game camera render paths: one pipeline both views call (HDR target set-up, the SSAO depth
// pre-pass, the world draw, bloom), with each view's own overlays and post around it.
class ViewPipeline {
public:
    // Renders the lit scene (sky + every Transform+Renderable entity) into whatever framebuffer/viewport is currently
    // bound: this view's LOD levels and sun cascades, then SceneRenderer::RenderScene. Also the probe capture's draw.
    void DrawScene(const ViewPipelineInputs& in, const RenderFrameContext& ctx, RenderStats* outStats);

    // The game camera's frame, from the HDR clear to the HUD: drawn at rw x rh, shown at outW x outH in `outFbo`
    // (upscaled when smaller). The docked Game view and Free-Aspect maximized play differ only in what they pass:
    // `overlayInPlayOnly` keeps the physics debug overlay to Play.
    void RenderGameFrame(const ViewPipelineInputs& in, const glm::mat4& view, const glm::mat4& proj, const glm::vec3& eye,
                         int rw, int rh, unsigned outFbo, int outW, int outH, bool overlayInPlayOnly,
                         RenderStats& stats);

    // The shared stages, in the order each view runs them. Public so the editor's Scene tab pass
    // (Editor/SceneViewRender.cpp) runs the same ones around its own overlays.
    void BeginView(const ViewPipelineInputs& in, const ViewTargets& t, int w, int h);
    bool SsaoPrepass(const ViewPipelineInputs& in, const ViewTargets& t, bool ssaoOn, int w, int h, const glm::mat4& view,
                     const glm::mat4& proj, bool editorView, const char* scope);
    void DrawWorld(const ViewPipelineInputs& in, const ViewTargets& t, RenderFrameContext& ctx, bool ssaoFromPrepass,
                   RenderStats* stats);
    void ComputeBloom(const ViewPipelineInputs& in, const ViewTargets& t, unsigned int srcTex, int w, int h,
                      const char* scope, unsigned int& glowTex, float& glowIntensity);

    // The model shader's uDebugView for a view drawn with these settings.
    static int DebugViewFor(const ViewRenderSettings& s);
    // The collider overlay (in.gatherDebugLines), and the skeletons of the models whose Show Skeleton is on.
    static void DrawDebugLines(const ViewPipelineInputs& in, const World& world, const glm::mat4& view,
                               const glm::mat4& proj, bool shapes, const std::function<bool(entt::entity)>* only);
    static void DrawSkeletonLines(const ViewPipelineInputs& in, const World& world, const glm::mat4& view,
                                  const glm::mat4& proj);
    // The scene's post settings for the final tonemap pass.
    static PostSettings MakePostSettings(const ViewPipelineInputs& in, unsigned int bloomTex, float bloomIntensity);

private:
    void SsaoCompute(const ViewPipelineInputs& in, Ssao& target, const glm::mat4& proj);
    void SsaoDepthPrepass(const ViewPipelineInputs& in, Ssao& target, int w, int h, const glm::mat4& view,
                          const glm::mat4& proj, bool editorView);

    std::vector<VisibleRenderable> m_PrepassVisible; // the SSAO depth pre-pass's gather, reused frame to frame
    std::vector<DepthCaster> m_PrepassDraws;
};
