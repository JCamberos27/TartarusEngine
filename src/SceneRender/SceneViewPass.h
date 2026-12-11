#pragma once
// SceneRenderer::RenderScene's stages (SceneViewPass.cpp). Internal to the renderer: SceneRenderer.cpp and
// SceneViewPass.cpp include it, nothing else.
#include "SceneRenderer.h"
#include "Frustum.h"
#include "InstanceBatch.h"
#include "HiZCuller.h"
#include "Model.h"
#include "ReflectionProbeArray.h"

#include <glm/glm.hpp>
#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

struct MaterialAsset;

// VisibleRenderable::CandFlags (GatherVisible's candidate cache, SceneRenderer.cpp).
enum CandidateFlag : std::uint16_t {
    kCandInactive = 1 << 0, kCandHiddenInScene = 1 << 1,
    kCandPosed = 1 << 2, // a skinned model: its bounds follow its pose (read live, never in a static cell)
};

// One draw of the scene pass: a model's opaque or transparent sub-meshes with everything the per-draw hook sets.
// #192: the frustum-culled visible set is sorted by material before drawing, so entities sharing a material land
// adjacent - which is what makes the BindMaterial dedup (GLStateCache::MaterialAlreadyBound) actually hit.
struct SceneDrawItem {
    glm::mat4 Xform;
    Model* Ref;
    const std::vector<std::shared_ptr<MaterialAsset>>* Slots;
    std::uint64_t MatKey;
    const Shader* Prog;   // #112 - slot 0's program; the opaque pass groups by it first
    int Meshes, Tris, Verts;
    int  QueueIndex; // the material's render queue index: the transparent sort's first key
    float ViewDepth; // view-space -Z (more positive = farther) for back-to-front sort
    glm::vec3 Centre; // world-space bounds centre — picks this object's reflection probes (#108)
    Model::MeshPass Pass; // #112 — which of the model's submeshes this item draws
    bool ReceiveShadows;  // #163
    int  LayerBit;        // #203 - 1 << Layer, tested against each light's excluded layers
    bool NoSsao = false;  // left out of the SSAO depth pre-pass (ViewPipeline), so it must not sample the map
    bool DoubleSided = false; // every sub-mesh drawn as if its material were Double Sided
    std::uint64_t GIMask = ~0ull; // the GI Volumes its bounds touch (GIVolumes::MaskFor), uGIMask per draw
    // A rigidbody: drawn after the static world. Decals with Affect Dynamic off take only to the static
    // world, so a crate on a stain covers it.
    bool Dynamic = false;
    // The entity it draws: SortItems breaks exact ties by it, so equal
    // keys (coplanar surfaces) draw in the same order whatever order GatherVisible handed them out in.
    std::uint32_t SortId = 0xFFFFFFFFu;
    // Which decals take to it (Affect Static / Dynamic): StaticTag, or nothing simulated.
    bool StaticReceiver = true;
    // World bounds (HiZCuller box test); Bounded false = none, never culled.
    glm::vec3 WorldMin{0.0f}, WorldMax{0.0f};
    bool Bounded = false;
    glm::mat3 Normal{1.0f}; // transpose(inverse(mat3(Xform))), from the candidate cache (opaque items)
    float LodFade = 0.0f;   // World::LodFadeOf: a LOD cross-fade under way (dithered, drawn on its own)
    bool GIFlatL1 = false; // an OpenableComponent leaf: its GI lookup damps the directional term (GIVolumes::SetMask)
    std::uint32_t Slot = ~0u; // VisibleRenderable::Slot (opaque items): where GpuScene holds Xform and Normal
};

// An opaque multi-draw batch's sub-mesh. Prog/State/Mat/Object: how the batch binds, for drawing the pre-passed
// batches grouped by program and material.
struct SceneOpaqueTag {
    std::uint32_t Group;
    std::uint16_t Mesh;
    bool Prepassed;
    const Shader* Prog;
    std::uint64_t State, Mat, Object;
};

// A DrawItem is ~350 bytes: sorting the lists in place moved each one O(log n) times. The sort runs on a small key
// per item (its sort fields and its index), then every item moves once into its place.
struct SceneSortKey {
    std::uint64_t A, B; // A: Dynamic + program (opaque) or the queue index (transparent); B: material key
    float Depth;
    std::uint32_t Id;    // DrawItem::SortId: exact ties go by entity, then by Index
    std::uint32_t Index;
};

// The scene pass's per-frame lists, reused across views and frames rather than reallocated each call. Owned by the
// SceneRenderer; one view renders at a time.
// One job's share of BuildDrawLists' classify loop: its items in the visible list's order, joined in chunk order.
struct SceneClassifyChunk {
    std::vector<SceneDrawItem> Opaque, Transparent;
    int Culled = 0;
};

struct SceneViewScratch {
    std::vector<VisibleRenderable> Visible;
    std::vector<SceneClassifyChunk> ClassifyChunks;
    std::vector<SceneDrawItem> DrawList, TransparentList;
    std::vector<Shader*> AppliedPrograms;
    std::vector<SceneSortKey> SortKeys;
    std::vector<SceneDrawItem> SortScratch;
    std::vector<DepthCaster> Prepass;
    std::vector<std::uint32_t> ProbeKeys;
    std::vector<ReflectionProbeArray::Selection> ProbeSel; // G-MB: each item's probes as data (GpuScene::ObjectState)
    InstanceGroups OpaqueGroups;
    std::vector<int> GroupBase;
    std::vector<std::uint8_t> GroupIndirect; // 1: drawn by the multi-draw batches
    std::vector<SceneOpaqueTag> OpaqueTags;
    std::vector<IndirectItem> OpaqueItems;
    std::vector<IndirectCommand> OpaqueCommands;
    std::vector<IndirectBatch> OpaqueBatches;
    std::vector<std::uint32_t> OpaqueMaterials; // each command's material record (MaterialTable), when the maps are bindless
    std::vector<HiZCuller::Group> HizGroups;
    std::vector<std::uint32_t> HizCmdList, HizSlotGroup;
    std::vector<std::uint32_t> PrepassedBatches;
    std::vector<std::uint32_t> SlotStaging; // the multi-draw copies' GPU scene slots, in instance order (BuildBatches)
};

// One RenderScene call: this view's state, and its stages in the order Run() calls them.
class SceneRenderer::ViewPass {
public:
    ViewPass(SceneRenderer& renderer, World& world, const RenderFrameContext& ctx, const SceneRenderInputs& in);
    void Run();
    const RenderStats& Stats() const { return m_Stats; }

private:
    using DrawItem = SceneDrawItem;

    void PrepareView();       // aerial perspective, decals, cluster cull, volumetric fog, frame state
    void SetUpPrograms();     // program selection and the per-draw hook
    void BuildDrawLists();    // the visible set -> opaque / transparent lists
    void ReportTris() const;  // TARTARUS_TRIS_REPORT
    void DepthPrepass();      // static world depth, SSAO from it, grass depth, Hi-Z source, clouds
    void BuildBatches();      // instance groups, multi-draw batches, occlusion cull
    void DrawOpaque();        // batches + one-by-one draws, impostors, grass
    void DrawSky();

    // Program selection (audit #354): the program a material draws through, without touching GL state (also the
    // opaque sort key), and the selector that brings each distinct program up to the pass's frame state once.
    Shader* ProgramFor(const MaterialAsset* ma, std::uint32_t& key) const;
    Shader* SelectProgram(const MaterialAsset* ma);
    std::uint32_t FrameVariantBits() const;
    void PerDraw(Shader& prog);
    bool Prepassed(const DrawItem& it) const;
    bool Batchable(const DrawItem& it) const;
    std::uint32_t ProbeKey(std::uint32_t i) const;
    void SetAlphaBlend(int on);
    void DrawTransparentList(std::vector<DrawItem>& list);
    void BeginDepthDraw(Shader& depth, const glm::mat4& proj) const;
    void SortItems(std::vector<DrawItem>& list, bool transparent);
    void CountDraw(const DrawItem& it);

    SceneRenderer& m_R;
    World& m_World;
    const RenderFrameContext& m_Ctx;
    const SceneRenderInputs& m_In;
    SceneViewScratch& m_S;
    Shader& m_ModelShader;

    FrameState m_Fs{};
    // Which frame state the program selector pushes.
    const FrameState* m_ActiveFs = nullptr;
    RenderStats m_Stats;

    bool m_CloudsAfterDepth = false;
    bool m_GrassOn = false, m_GrassCulled = false, m_GrassInPrepass = false;
    Frustum m_CamFrustum{};

    // Program selection: passAlphaBlend is the opaque/transparent flag for whichever pass is running.
    int m_PassAlphaBlend = 0;
    bool m_NoLocalLights = false;
    Model::ProgramSelector m_Select;

    // The per-draw hook (#108 probes per object, #163 Receive Shadows per object, ...).
    std::function<void(Shader&)> m_PerDraw;
    const DrawItem* m_ProbeItem = nullptr;
    bool m_AnyProbes = false;
    int m_InstanceBase = -1; // the opaque pass's current group in the instance buffer, -1 = drawn with uModel
    int m_InstanceMode = 1;  // uInstanced while m_InstanceBase >= 0: 2 = through HiZCuller's remap
    // An opaque multi-draw batch sets m_PerDrawKey (what the hook reads for it): the hook then skips its ~20 uploads
    // when the previous call was the same program with the same key. Any other call resets it.
    std::uint64_t m_PerDrawKey = 0, m_LastPerDrawKey = 0;
    bool m_PerDrawKeyed = false;
    const Shader* m_LastPerDrawProg = nullptr;

    bool m_DepthPrepass = false;
    bool m_ImpostorsOn = false;
    unsigned m_HizDepth = 0; // the view's depth after the pre-pass, single sample: HiZCuller's occluders
    bool m_Instancing = false;
    bool m_HizCulled = false;
    // The opaque multi-draws mix materials: each command's record from OpaqueMaterials at binding 40 (MaterialTable).
    bool m_BindlessMaps = false;
    // The multi-draw batches read their transforms from the GPU scene (GpuScene.h): binding 27 holds its Xforms while
    // they draw and 28 each copy's slot (HiZCuller's remap, or SlotStaging as it is); the instance ring otherwise.
    bool m_SceneSlots = false;
    bool m_XformsOnScene = false; // binding 27 holds the GPU scene now, not this view's instance ring span
    // G-MB: the multi-draw batches read each copy's probes and GI mask from its GPU scene slot (GpuScene::ObjectState,
    // written by BuildBatches) - with the scene slots, unless TARTARUS_NO_SLOT_STATE. The programs the hook set
    // uSlotState on, reset when the opaque pass ends.
    bool m_SlotState = false;
    std::vector<Shader*> m_SlotStatePrograms;
    void BindInstanceXforms(bool scene);
};
