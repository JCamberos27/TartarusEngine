#pragma once

#include <glm/glm.hpp>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>
#include <entt/entity/fwd.hpp>
#include "RenderStats.h"
#include "FrameUniforms.h"
#include "RenderAssets.h" // MaterialSlots

struct SceneViewScratch; // SceneViewPass.h

// Per-run tally of meshes drawn through each ShaderAsset variant key (audit #354). Key 0 means
// the default modelShader / a zero-keyword variant. Read by --smoke-test to report which lobes
// actually rendered; reset it per scene.
namespace SceneRendererDebug {
const std::unordered_map<std::uint32_t, std::uint64_t>& VariantDrawCounts();
void ResetVariantDrawCounts();
}

class World;
class Model;
struct Frustum;
struct AABB;
struct RenderableComponent;

// The one culling walk every pass shares (the camera view, the SSAO pre-pass, the sun and local shadow gathers):
// each active, LOD-visible renderable with a model, in registry order, filtered by what the pass asks for.
struct VisibilityQuery {
    // Shadow casters: Cast Shadows not Off. Otherwise what a camera sees: not Shadows Only.
    bool ShadowCasters = false;
    bool EditorView = false;         // the editor Scene view: its per-entity hide and layer visibility apply
    unsigned LayerVisibleMask = ~0u; //   which layers it shows
    bool SkipTransparent = false;    // a transparent first material slot left out
    const Frustum* Cull = nullptr;   // when set, anything with bounds outside it is left out
    const AABB* Within = nullptr;    // when set, anything with bounds missing this box is left out (GI bake: the house)
    // Small-object culling: when SizeCullEye is set, anything whose bounding sphere, seen from there, is shorter than
    // MinScreenHeight of the viewport is left out. Only camera views set it (the main view and the SSAO pre-pass);
    // the shadow passes leave it unset, so a culled prop still casts.
    const glm::vec3* SizeCullEye = nullptr;
    float SizeCullProjScale = 0.0f;  // the camera projection's [1][1] (1 / tan(fovY / 2))
    float MinScreenHeight = 0.0f;
    // A coarse test of whole ground-plan cells of renderables (see GatherVisible), for queries whose per-object test
    // happens later: a cell is skipped when its bounds miss every one of these CellCullCount frusta. Callers pass a
    // superset of what their own test accepts. Animated, unbounded, view-model and player-body renderables are never
    // in a cell, so they always come through.
    const Frustum* CellCull = nullptr;
    int CellCullCount = 0;
    // Which cells to read: all of them, only the static (ground-plan) cells, or only the Always cells (animated,
    // unbounded, view-model and player-body renderables). Static + Always together give what All gives.
    enum class Cells : std::uint8_t { All, Static, Always };
    Cells Part = Cells::All;
};
struct VisibleRenderable {
    entt::entity Entity;
    RenderableComponent* Renderable;
    Model* Mesh = nullptr;        // the renderable's model, resolved (World::ModelOf) when its bounds were read
    glm::mat4 Xform;              // the cached world transform
    glm::mat3 Normal;             // transpose(inverse(mat3(Xform))), kept with it so the instance buffer needn't invert per frame
    glm::vec3 LocalMin, LocalMax; // the model's bounds (Model::BoundsMin/BoundsMax)
    // Those bounds in world space; Bounded is false when the model has none (a never-populated pair), which draws or
    // casts without a frustum test.
    glm::vec3 WorldMin, WorldMax;
    bool Bounded;
    // The renderable's tags and layer as the candidate cache read them (SceneRenderer.cpp's CandidateFlag bits), so the
    // draw-list build needn't look them up again per view. Only set on what GatherVisible returns.
    std::uint16_t CandFlags = 0;
    int Layer = 0;
    // Its slot in the GPU scene (SceneSlot below: the candidate list's index), where GpuScene holds Xform and Normal.
    // Only set on what GatherVisible returns. Valid until another world's GatherVisible or GpuScene Sync (a world switch
    // rebuilds the list, possibly in another order): a world's gather and the draws that read its slots stay together
    // (one RenderScene; one ShadowFrame render).
    std::uint32_t Slot = ~0u;
};
// Clears `out` and fills it with what passes `q`.
void GatherVisible(World& world, const VisibilityQuery& q, std::vector<VisibleRenderable>& out);
// One static-cell renderable as GatherVisible(q) would give it now, for a caller that keeps a static-cell gather and
// patches it (ShadowFrame's sun, on LOD level flips): -1 when `e` is no candidate in a static cell (slot unset), else
// its slot, and 1 with `out` filled when q takes it (its cell's box passes q's cell test and it passes on its own),
// 0 when not.
int GatherStaticCandidate(World& world, const VisibilityQuery& q, entt::entity e, std::uint32_t& slot, VisibleRenderable& out);
// Tests: the next GatherVisible reads every renderable again (a from-scratch reference), and how many times it has.
void ForgetGatherCandidates();
std::uint64_t GatherCandidateFullBuilds();
// For a caller that keeps a static-cell gather across frames (ShadowFrame's sun): a count that moves whenever any
// candidate's flags, layer, model or component changed, one came or left, a static cell turned Always, or the list was
// rebuilt - anything that can change what the static cells give besides a move.
std::uint64_t GatherCandidateEdits();
// Brings the candidate list up to date with `world` now (what GatherVisible does first), so the two above are current.
void SyncGatherCandidates(World& world);
// ...and the static-cell candidates moved since the last call: each one's box before and after, joined. `all`: anything
// may have moved (the first call, one without bounds, or past the cap). Nothing is kept until the first call.
void TakeStaticCandidateMoves(std::vector<AABB>& out, bool& all);

// G-1 (GpuScene.h): GatherVisible's candidate list as stable slots. A slot is a list index: it keeps meaning the same
// renderable until the list is rebuilt in full (a renderable that leaves keeps its slot, flagged inactive; new ones are
// appended), which is when Full comes back true.
struct SceneSlot {
    glm::mat4 Xform{1.0f};
    glm::mat3 Normal{1.0f};       // transpose(inverse(mat3(Xform)))
    glm::vec3 WorldMin{0.0f}, WorldMax{0.0f};
    bool Bounded = false;
    bool Alive = false;           // false: nothing to draw from it (left, lost its model, or inactive)
    // The candidate's CandidateFlag bits (SceneViewPass.h, bits 0-7) and the renderable's own settings GatherVisible
    // reads live (the kSlot* bits below).
    std::uint16_t Flags = 0;
    int Layer = 0;
    entt::entity Entity{}; // who holds the slot; ReadSceneSlot sets it (entt::null when nobody does now). Not entt::null
                           // here: this header only forward-declares entt::entity.
    const RenderableComponent* Renderable = nullptr;  // its renderable (null: it left)
    const Model* Mesh = nullptr;                      // its model (null: none)
};
enum SceneSlotFlag : std::uint16_t {
    kSlotFlagCastOff = 1 << 8,      // Cast Shadows: Off
    kSlotFlagShadowsOnly = 1 << 9,  // Cast Shadows: Shadows Only
    kSlotFlagTransparent = 1 << 10, // first material slot in the Transparent queue
    kSlotFlagTwoSided = 1 << 11,    // Cast Shadows: Two Sided (a shadow cache's input: G4-c sees the slot change)
};
struct SceneSlotChanges {
    bool Full = true;                  // every slot [0, Count) must be read again
    std::uint32_t Count = 0;           // slots in the list now
    std::vector<std::uint32_t> Slots;  // when not Full: the slots changed since the last call, each once
};
// Brings the candidate list up to date for this frame (as GatherVisible would) and hands out what changed since the
// last call. The first call turns the change tracking on (and is Full).
void TakeSceneSlotChanges(World& world, SceneSlotChanges& out);
// Slot `slot` as GatherVisible would read it now. False past the list's end. Read after
// TakeSceneSlotChanges in the same frame.
bool ReadSceneSlot(std::uint32_t slot, SceneSlot& out);
// A box holding every renderable GatherVisible knows (a superset of any query's result), cheaply: the sun's cascades
// fit their near planes to it before the casters are gathered against them. False when there are none.
bool RenderableBounds(World& world, glm::vec3& outMin, glm::vec3& outMax);
// VisibilityQuery's small-object test: the box's bounding sphere seen from `eye` is shorter than `minScreenHeight`
// (a share of the viewport height). Never true from inside the sphere, or with the test off (a value <= 0).
bool TooSmallOnScreen(const glm::vec3& worldMin, const glm::vec3& worldMax, const glm::vec3& eye, float projScaleY,
                      float minScreenHeight);

class SkyAtmosphere;
class Shader;
class CascadedShadowMap;
class SpotShadowMap;
class PointShadowMap;
class IblProbe;
class ReflectionProbeArray;
class GIVolumes;
class LightBuffer;
class ClusterGrid;
class DecalSystem;
struct RenderFrameContext;
class VolumetricFog;

// Engine resources + this frame's light/shadow state that the scene-draw pass needs, gathered
// into one explicit value. Pointers to the stable subsystems are the same every frame; the scalars
// and the shadow arrays are refreshed per frame by the light gather + shadow passes (LightGather,
// ShadowFrame) before RenderScene() runs. The shadow-array pointers alias the caller's fixed-size
// arrays (SpotShadowMap::kMaxSpots / PointShadowMap::kMaxPoints entries); only the first *Count
// entries are read.
struct SceneRenderInputs {
    // --- stable engine resources ---
    SkyAtmosphere*       skyAtmosphere  = nullptr; // non-null => the physical sky draws and lights this frame
    Shader*              modelShader    = nullptr;
    // ShadowDepth: the opaque pass's depth pre-pass (Project Settings > Quality > Depth pre-pass); null skips it.
    Shader*              depthShader    = nullptr;
    Shader*              clusterBuildShader = nullptr;
    Shader*              clusterCullShader  = nullptr;
    CascadedShadowMap*   sunShadow      = nullptr;
    SpotShadowMap*       spotShadow     = nullptr;
    PointShadowMap*      pointShadow    = nullptr;
    IblProbe*            iblProbe       = nullptr;
    ReflectionProbeArray* probeArray    = nullptr;
    GIVolumes*            giVolumes     = nullptr; // baked GI (null = none)
    LightBuffer*         lightBuffer    = nullptr;
    ClusterGrid*         clusterGrid    = nullptr;
    // Clustered decals (docs/DECALS.md): gathered per view in RenderScene and binned by the cluster
    // cull. Either null = no decals.
    DecalSystem*         decals          = nullptr;
    Shader*              decalCullShader = nullptr;

    // --- this frame's environment / light state ---
    bool  sunShadowsReady   = false;   // the once-per-frame cascade pass actually ran
    int   frameLightCount   = 0;       // entries in lightBuffer this frame (incl. the sun)

    // Global render toggles (mirrors of EditorSettings, passed as plain values so the renderer
    // boundary doesn't depend on the editor). layerVisibleMask is only consulted for ctx.EditorView.
    bool     shadowsEnabled   = true;
    bool     ssaoEnabled      = false;
    float    ssaoIntensity    = 1.0f;  // #160 — occlusion exponent (World::SsaoIntensity)
    bool     postFxOff        = false; // F8: no SSAO, no volumetric fog in any view
    unsigned layerVisibleMask = 0xFFFFFFFFu;

    // sun shadow tuning (from the active directional light this frame)
    float sunAngularDeg       = 0.53f;
    float sunShadowSoftness   = 1.0f;
    float sunShadowBias       = 1.0f;
    float sunShadowNormalBias = 1.0f;

    // spot-light shadow maps allocated this frame (arrays alias the caller's storage)
    int              spotShadowCount      = 0;
    const glm::mat4* spotShadowVP         = nullptr;
    const glm::vec3* spotShadowPos        = nullptr;
    const float*     spotShadowFar        = nullptr;
    const float*     spotShadowHalfTan    = nullptr;
    const float*     spotShadowBias       = nullptr;
    const float*     spotShadowNormalBias = nullptr;
    const float*     spotShadowSoftness   = nullptr;
    const float*     spotShadowWeight     = nullptr; // 0..1 per slot: the shadow's fade (null = all full)

    // point-light cube shadow maps allocated this frame
    int          pointShadowCount      = 0;
    const float* pointShadowFar        = nullptr;
    const float* pointShadowBias       = nullptr;
    const float* pointShadowNormalBias = nullptr;
    const float* pointShadowSoftness   = nullptr; // per slot Shadow Softness (null = all 0: the hard compare)
    const float* pointShadowWeight     = nullptr; // 0..1 per slot (null = all full)
};

// The per-slot shadow weights to upload: `weights`, or all 1 when the caller has none (an offscreen preview).
const float* ShadowWeightsOrFull(const float* weights);

// The model-shader program state for one frame + view — computed once by RenderScene (the
// viewport read, the shadow/IBL/SSAO/cluster enable flags, the cluster near/far), then applied
// to whichever program(s) the draw loop selects via ApplyFrameState(). Non-owning: the pointers
// alias RenderScene's own arguments for the lifetime of the call (audit #354: this is the seam
// that lets a material select a ShaderAsset variant and still get the common per-frame state).
struct FrameState {
    const RenderFrameContext* ctx   = nullptr;
    const SceneRenderInputs*  in    = nullptr;
    World*                    world = nullptr; // SkyAmbientIntensity for uIBLIntensity

    bool shadowsOn = false, sunShadowsOn = false;
    bool iblOn = false, ssaoOn = false, clusterOn = false;
    int  ssaoMode = 0;          // uSSAOEnabled when on: 1 occlusion, 2 occlusion + screen-space GI (Ssao::Mode)
    bool volOn = false; // this view builds and applies the volumetric fog (VolumetricFog::WantedFor)
    float ssaoIntensity = 1.0f; // #160
    int  spotCountForView = 0, pointCountForView = 0;
    float clusterNearZ = 0.0f, clusterFarZ = 0.0f;
    int  vp[4] = {0, 0, 0, 0};
    int  decalCount = 0; // decals visible in this view (uDecalCount); 0 without clustering
    bool frameUbo = false;               // UploadFrameUniforms put this view's state in the uniform buffers (FrameUniforms.h)
    FrameUniforms::Slots uboSlots;       // ... at these
};

// The scene-draw pass. The host (App/Application, through ViewPipeline) owns lifecycle, the
// shadow/IBL/cluster prerequisite passes, framebuffer binding, and the viewport.
class SceneRenderer {
public:
    SceneRenderer();
    ~SceneRenderer();
    SceneRenderer(const SceneRenderer&) = delete;
    SceneRenderer& operator=(const SceneRenderer&) = delete;

    // Compiles the volumetric fog programs and builds its noise now (load-time warm-up).
    void WarmUpVolumetrics();

    // Compiles, at load, every shader-variant program the world's materials will draw through
    // (otherwise each compiles on the first frame that draws it). Returns how many programs it touched.
    static int WarmShaderVariants(World& world);
    // The same for one entity and everything under it: a prefab spawned mid-play would
    // otherwise compile its new variants on the frame that first draws it.
    static int WarmShaderVariants(World& world, entt::entity root);
    // The same for materials not on any entity yet (a gun's spent cases, made on its first shot).
    static int WarmShaderVariants(const MaterialSlots& slots);
    // The grass and impostor programs compiled now: each used to compile on its first use.
    static void WarmEffects(const World& world);
    // The next `frames` frames draw through the programs with point and spot lights and decals in, whether or not the
    // view has any (they then add nothing). A warmed program is linked but not yet drawn: the driver finishes it for
    // the GL state of its first draw, a few ms - the first muzzle flash or bullet hole would otherwise pay that.
    static void DrawFullVariants(int frames);

    // Draws sky + the opaque and transparent scene geometry for one viewport. `ctx` carries the
    // per-view params (see RenderFrameContext.h and its GL state contract); `in` carries the
    // engine resources + this frame's light/shadow state. `outStats` (optional) receives the
    // draw-call / triangle / cull / overflow counts for the Stats overlay.
    void RenderScene(World& world, const RenderFrameContext& ctx, const SceneRenderInputs& in,
                     RenderStats* outStats);

private:
    // Compute this frame's model-shader state (viewport, enable flags, cluster near/far). No GL
    // writes beyond reading GL_VIEWPORT.
    FrameState GatherFrameState(World& world, const RenderFrameContext& ctx,
                                const SceneRenderInputs& in) const;

    // Bind `program` and push the whole common per-frame uniform + texture-unit set onto it
    // (camera, cascaded/spot/point shadows, IBL, reflection probes, SSAO, clustered lighting,
    // unlit/tonemap flags). Safe to call once per distinct program used in a frame.
    void ApplyFrameState(Shader& program, const FrameState& fs) const;
    // Fills and binds the frame and view uniform buffers for this view (FrameUniforms.h), once its volumetric fog is built
    // and its decals are prepared: a program with both blocks (the model programs) then needs no uniforms from
    // ApplyFrameState. No-op when the buffers are off.
    void UploadFrameUniforms(FrameState& fs) const;
    // Only the texture units, SSBOs and the GI UBO of ApplyFrameState, no uniforms: after a pass that reused those
    // bindings, for programs whose uniforms (kept per program by GL) are still this frame's.
    void BindFrameResources(const FrameState& fs) const;

    // Froxel volumetric fog: per-view volumes, built in RenderScene before the opaque pass.
    std::unique_ptr<VolumetricFog> m_Volumetrics;
    // RenderScene's stages and the lists they reuse across views and frames (SceneViewPass.h).
    class ViewPass;
    std::unique_ptr<SceneViewScratch> m_Scratch;
};
