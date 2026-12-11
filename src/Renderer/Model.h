#pragma once
struct TerrainGrid; // Model::CreateTerrain

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>
#include <map>
#include <unordered_map>
#include <memory>
#include <functional>
#include <glm/glm.hpp>
#include "ModelMesh.h"
#include "../Core/CoreApi.h"
#include "ModelCache.h"
#include "Material.h"
#include "Animation.h"
#include "SkinPose.h"

namespace Anim { struct Skeleton; }

// The matrix that carries normals for the model matrix m: the inverse-transpose of its 3x3 part.
inline glm::mat3 NormalMatrix(const glm::mat4& m) { return glm::transpose(glm::inverse(glm::mat3(m))); }

struct MaterialAsset;

class Texture;
class Shader;
struct aiScene;
struct aiNode;
struct aiMesh;
struct aiMaterial;
struct aiTexture;

// Mirrors the knobs a Unity-style Model Importer would expose. Stored per-asset-path in
// AssetLibrary and applied whenever a Model is constructed or re-imported — see Model::Reimport.
struct ModelImportSettings {
    enum class MaterialMode {
        ImportEmbedded,   // read materials/textures from the source file (today's only behavior)
        CreateSynthetic,  // ignore the file's materials entirely; assign one neutral PBR material
        None              // leave every mesh at Material{}'s bare defaults
    };

    // Fed into Assimp's AI_CONFIG_GLOBAL_SCALE_FACTOR_KEY alongside aiProcess_GlobalScale —
    // multiplies whatever unit-scale correction the importer already derives from the file's
    // own metadata (see the comment on that in ModelImport.cpp), rather than replacing it.
    float GlobalScale = 1.0f;
    bool ImportNormals = true;   // generate smooth normals + tangent space if the file lacks them
    bool OptimizeGraph = true;   // aiProcess_JoinIdenticalVertices + OptimizeMeshes
    // Off: the file's bones are ignored and skinned meshes import as static copies of their bind pose.
    bool ImportSkeleton = true;
    bool ImportAnimations = true; // the file's clips (SampleLocalPose); off keeps only the skeleton
    // The share of each mesh's triangles kept (meshoptimizer's simplifier, at import), 1 = as authored: a scanned
    // statue, a film-grade prop or a character head can carry far more triangles than any camera distance in a level
    // needs, and pays for them in every pass that draws it (the view, the depth pre-pass, every shadow map).
    float SimplifyRatio = 1.0f;
    // The up axis the geometry was modelled in. Z stands a Z-up export upright (rotates the root
    // into the engine's Y-up frame: up +Z, front -Y); NegZ is the opposite turn (up -Z, front +Y),
    // for a piece exported lying on its face. Explicit rather than read from the FBX's own UpAxis:
    // exporters often record Z-up for geometry that is already Y-up.
    enum class UpAxis { Y, Z, NegZ };
    UpAxis SourceUpAxis = UpAxis::Y;
    // Moves the whole model (meters, after scale and up axis) so its pivot sits where it is useful -
    // packs exported from a level often keep each prop's position in that level.
    glm::vec3 PivotOffset{0.0f};
    // Nodes left out of the import, with everything under them: kit files that ship every variant
    // stacked in one place (a door with ten handles, ten lock sets and every house number).
    std::vector<std::string> ExcludeNodes;
    // Only these nodes' meshes are imported (their children still are, if listed): one piece out of a multi-mesh
    // file, where ExcludeNodes would also drop the pieces under a left-out parent. Empty = every node's meshes.
    std::vector<std::string> MeshNodes;
    // Applied to the whole model before the up axis and pivot, in the file's model space: a full correction (turn and
    // move) that brings a model into the space another engine drew it in (tools/assets/unity_import.py sets it so
    // Unity's prefab transforms carry over unchanged).
    glm::mat4 RootTransform{1.0f};
    // Nodes whose own rotation is dropped (their position and scale kept), with everything under them following:
    // kit files where a child was exported with a stray quarter turn against its parent (the model library's glass
    // panes lie flat across their door frames, the ceiling fan's blades stand on edge).
    std::vector<std::string> UnrotateNodes;
    // Nodes moved (meters, the file's model space, before up axis and pivot), everything under them following: a
    // child exported out of its place (the right glass door's pane sits a door's width to the left of it).
    struct NodeMove {
        std::string Node;
        glm::vec3 By{0.0f};
    };
    std::vector<NodeMove> MoveNodes;
    // Meshes sharing a material become one mesh (transforms baked in), so a kit of many parts draws once per
    // material instead of once per part.
    // Skinned meshes are never merged.
    bool MergeByMaterial = false;
    // Skinned meshes skip their own node's transform: for an export whose skin already binds the vertices where
    // the mesh node would move them again.
    bool SkinIgnoresMeshNode = false;
    // Bones pose in the frame the vertices were baked in, root node included (an Unreal FBX's -90 X RootNode wrapper,
    // RootNode -> <mesh> -> root). Off, bones pose in the root-less frame, so a limb turned on a rooted export moves
    // about the wrong axis. Identical for a file whose root node is the identity.
    bool RootNodeInModelSpace = true;
    MaterialMode MaterialImportMode = MaterialMode::ImportEmbedded;
};

// An imported 3D asset (FBX/glTF/OBJ via Assimp): one or more meshes and a PBR material per mesh as read from the source
// file. A file with bones imports skinned (ModelImportSettings::ImportSkeleton): its node tree, inverse bind matrices
// and clips, and a pose per placed instance that whatever animates it sets (SetLocalPose); no playback state lives here.
class Model {
public:
    explicit Model(const std::string& path);
    Model(const std::string& path, const ModelImportSettings& settings);
    ~Model();

    // Re-runs the Assimp import from disk with new settings, replacing the shared imported data
    // in place — every instance made by CreateInstance() (placed scene objects) sees the update,
    // since they all share it (#96). MaterialOverride (an editor-set look that
    // deliberately replaces whatever the file specifies) is left untouched. Returns false (and
    // leaves the previous import in place) if the file can't be re-read.
    bool Reimport(const ModelImportSettings& settings);
    const ModelImportSettings& ImportSettings() const { return m_D->Settings; }

    // #96 — a new placed instance of this model: shares the imported meshes, GPU buffers and
    // textures (no Assimp import, no extra VRAM). Imported mesh materials are shared too; per-object looks go through MaterialAsset
    // slots on the RenderableComponent.
    std::shared_ptr<Model> CreateInstance() const;
    // What the instances of one import share (meshes, GPU buffers, materials): two models with the same
    // value draw the same geometry, so GPU instancing groups placed copies by it (InstanceBatch.h).
    const void* ImportId() const { return m_D.get(); }
    // A hash of everything the import produced: each mesh's vertices (a deferred import's full vertices, else its CPU
    // copies) and indices, materials (texture paths included) and bounds. Two imports with equal digests drew the same.
    // Only a deferred import (ImportDeferred) still holds every vertex attribute; a mesh already uploaded contributes
    // its CPU copies (positions, indices).
    std::uint64_t ImportDigest() const;
    // Unique per import (a Reimport gets a new one; never reused, unlike an address): caches built from the
    // imported geometry compare it to notice a reimport.
    std::uint64_t ImportStamp() const { return m_D->ImportStamp; }

    // Async import (AsyncAssetLoader): the whole Assimp import and every texture decode, with no
    // GL at all, so it can run on a worker thread. The result has its meshes and textures
    // decoded but not uploaded; GpuUploadStep / FinishGpuUploadStep (main thread) create the GL objects, and
    // no one may draw or instance it before that. Settings as for the path constructor.
    static std::shared_ptr<Model> ImportDeferred(const std::string& path, const ModelImportSettings& settings);
    bool NeedsGpuUpload() const { return m_GpuPending; }
    // One mesh or one texture per call, so a loader can spread a big model over several frames.
    // Returns true once everything is uploaded.
    bool FinishGpuUploadStep();
    // The same through UploadStaging: Waiting = a staged copy isn't in yet (come back next pump).
    UploadStaging::Step GpuUploadStep();

    // Builds a procedural primitive (kind: "cube"/"sphere"/"cylinder"/"cone"/"plane") instead
    // of importing a file. `path` is stored as this Model's Path() so the editor's usual
    // per-path asset cache and scene-save/load round-trip both work unmodified — the caller
    // (AssetLibrary) is responsible for making that path unique per placed instance.
    static std::shared_ptr<Model> CreatePrimitive(const std::string& kind, const std::string& path);
    // A terrain's mesh (TerrainComponent / TerrainGrid), its own geometry (not shared), under `path`
    // ("primitive://terrain#<key>", so it is treated as generated geometry everywhere a primitive is).
    static std::shared_ptr<Model> CreateTerrain(const TerrainGrid& grid, float uvTile, const std::string& path);

    // #124 — the files a model file needs next to it to import completely: glTF buffers and
    // images, OBJ .mtl libraries, and every external texture the materials reference (resolved
    // the same way an import resolves them). Each entry is {absolute source file, path to copy it
    // to relative to the model's new folder} — the original relative layout when the file sits
    // under the model's directory, else just its filename (where the import also looks).
    static std::vector<std::pair<std::string, std::string>> SourceDependencies(const std::string& modelPath);

    // The texture-path resolver behind every import (see ModelTextures.cpp for the full order). Public
    // so the unit tests can drive it against a scratch folder layout.
    static std::string ResolveTexturePathIn(const std::string& modelDir, const std::string& raw);

    // The rotation from an FBX axis system (axis 0/1/2 = X/Y/Z, sign +1/-1) into the engine's
    // Y-up frame: up -> +Y, front -> +Z. Always a pure rotation (the right axis is derived from up
    // and front), so a mirrored file never flips its winding. Identity for invalid input.
    static glm::mat4 AxisCorrection(int upAxis, int upSign, int frontAxis, int frontSign);
    // ModelImportSettings::UpAxis <-> its .meta spelling ("Y", "Z", "-Z"); anything else reads as Y.
    static ModelImportSettings::UpAxis ParseUpAxis(const std::string& s);
    static const char* UpAxisName(ModelImportSettings::UpAxis a);

    // Asset packs are often re-exported with their textures renamed to <Set>_<MapType>
    // ("Garage_Props_Base_Color.png") while the model still names the originals. This finds the
    // map of `kind` whose <Set> is one of `setNames` (tried in order; a material name, then the
    // model's name), searching where ResolveTexturePathIn searches. Names compare loosely: case,
    // separators, a "M_" / "_Mat" on the material and a "T_" on the texture don't matter.
    // Returns "" when there is no such map.
    enum class TextureSetMap { Albedo, Normal, Metallic, Roughness, Occlusion, Emissive };
    static std::string FindTextureSetMap(const std::string& modelDir, const std::vector<std::string>& setNames,
                                         TextureSetMap kind);

    // Backward-compat: no material slots → uses every submesh's imported Material.
    void Draw(Shader& shader) { Draw(shader, {}); }

    const std::string& Path() const { return m_Path; }
    // #132 - the file was renamed or moved outside the editor; the loaded data stays valid.
    void SetPath(const std::string& path) { m_Path = path; }
    glm::vec3 BoundsMin() const { return m_D->BoundsMin; }
    glm::vec3 BoundsMax() const { return m_D->BoundsMax; }

    // Draw with per-submesh MaterialAsset slots (PR5). slot[i] non-null overrides submesh i's
    // imported material. Empty or short slots fall back to the imported mesh material.
    void Draw(Shader& shader, const std::vector<std::shared_ptr<MaterialAsset>>& slots);
    // Geometry only — no material binds, no texture units. For the shadow / depth pre-pass.
    // `instances` > 1 draws every mesh instanced (the sun's single-pass layered cascades).
    void DrawDepthOnly(Shader& shader, const std::vector<std::shared_ptr<MaterialAsset>>& slots, int instances = 1);

    // Scene-path draw (audit #354): per submesh, `selectProgram(slot)` picks the program (a
    // ShaderAsset variant, or `fallback` when it returns null / there's no linked shader). This
    // owns the per-program uModel / uNormalMatrix upload so a mesh can draw through a
    // different program than its neighbour. `xform` is the entity's world transform.
    using ProgramSelector = std::function<Shader*(const MaterialAsset*)>;
    // `forceDoubleSided` draws every sub-mesh as if its material were Double Sided.
    // #112 — which submeshes a DrawSelected call draws: the render queue is per material slot,
    // so a model can have opaque and transparent parts that belong in different passes.
    // `instances` > 1: each mesh draws that many copies, whose transforms the program reads from the instance buffer
    // (InstanceBatch.h; the caller sets uInstanced / uInstanceBase from `onProgramBound`).
    enum class MeshPass { All, Opaque, Transparent };
    void DrawSelected(Shader& fallback, const glm::mat4& xform,
                      const std::vector<std::shared_ptr<MaterialAsset>>& slots,
                      const ProgramSelector& selectProgram, float opacity = 1.0f,
                      const std::function<void(Shader&)>& onProgramBound = {},
                      MeshPass pass = MeshPass::All, bool forceDoubleSided = false, int instances = 1);
    // Multi-draw indirect (InstanceBatch.h). Whether every sub-mesh sits in the shared mesh arena (MeshArena.h), so
    // the model's meshes can join other models' in one indirect draw.
    bool InArena() const;
    const ModelMesh& Mesh(int index) const { return *m_D->Meshes[index]; }
    // Sub-mesh `index` as DrawDepthOnly draws it: false when the depth passes skip it (transparent). `cull`: the face
    // culling its shader or material asks for (ShaderRenderState::CullMode as an int, 0 = the pass's own), and
    // `stateKey` what its depth draw binds (0 for a plain opaque mesh: every such mesh draws alike).
    bool DepthMeshState(int index, const std::vector<std::shared_ptr<MaterialAsset>>& slots, int& cull, std::uint64_t& stateKey) const;
    // Binds what DrawDepthOnly binds before drawing sub-mesh `index` (the wind clock, its cutout and
    // sway), leaving the draw to the caller.
    void BindDepthMesh(Shader& shader, int index, const std::vector<std::shared_ptr<MaterialAsset>>& slots);
    // The opaque pass's per-mesh setup (DrawSelected's) for sub-mesh `index`, then `drawCount` indirect commands at
    // byte `indirect` of the bound GL_DRAW_INDIRECT_BUFFER through the mesh's arena page. Instanced: the program reads
    // transforms from the instance buffer (the caller sets uInstanced from `onProgramBound`). Returns false (nothing
    // drawn) when the pass skips that mesh.
    // A key for sub-mesh `index`'s render state in the opaque pass (its shader's, plus Double Sided): meshes with the
    // same key draw under the same GL state.
    std::uint64_t MeshStateKey(int index, const std::vector<std::shared_ptr<MaterialAsset>>& slots, bool forceDoubleSided) const;
    // The pass's cull / depth / blend state as a run of DrawMeshIndirect calls found it: read with glGet once for the
    // run instead of once per draw that overrides it (a double-sided material). A caller that changes one of these
    // between calls updates it here too.
    struct DrawPassState {
        bool Saved = false;
        bool CullEnabled = true, BlendEnabled = false, DepthMask = true;
        int CullFace = 0x0405 /* GL_BACK */, DepthFunc = 0x0201 /* GL_LESS */;
        int BlendSrcRgb = 1, BlendDstRgb = 0, BlendSrcA = 1, BlendDstA = 0;
    };
    bool DrawMeshIndirect(Shader& fallback, int index, const std::vector<std::shared_ptr<MaterialAsset>>& slots,
                          const ProgramSelector& selectProgram, const std::function<void(Shader&)>& onProgramBound,
                          bool forceDoubleSided, const void* indirect, int drawCount, DrawPassState* passState = nullptr,
                          int drawBase = -1);

    int MeshCount() const { return (int)m_D->Meshes.size(); }
    // Sub-mesh `index`'s triangle indices, local to it (ModelMesh::LocalIndices).
    const std::vector<unsigned int>& MeshLocalIndices(int index) const { return m_D->Meshes[index]->LocalIndices(); }
    Material& MeshMaterial(int index) { return m_D->Meshes[index]->Mat; }
    const Material& MeshMaterial(int index) const { return m_D->Meshes[index]->Mat; }
    // Editor sub-asset list (#236 G): per-mesh geometry counts.
    unsigned int MeshTriangleCount(int index) const { return m_D->Meshes[index]->IndexCount() / 3u; }
    unsigned int MeshVertexCount(int index) const { return m_D->Meshes[index]->VertexCount(); }

    // Flatten every sub-mesh's geometry into one vertex list + one triangle-index
    // list (indices rebased per sub-mesh) for PhysX mesh / convex collider cooking (#185 PR 6).
    // Local space — the caller applies the entity transform via PxMeshScale. Clears the outputs
    // first; leaves them empty for a model with no meshes.
    void CollisionGeometry(std::vector<glm::vec3>& outVertices,
                           std::vector<unsigned int>& outIndices) const;

    // #192: the material value-hash this model draws with, so the scene draw loop can sort
    // entities to put value-identical materials adjacent (which is what makes the BindMaterial
    // Per-model fallback sort key (first mesh). Callers that have a RenderableComponent
    // should prefer RenderableMaterialSortKey() which accounts for Materials slots.
    std::uint64_t MaterialSortKey() const {
        return m_D->Meshes.empty() ? 0 : m_D->Meshes[0]->Mat.Hash();
    }

    // Summed across every sub-mesh, for the editor's statistics overlay.
    unsigned int TriangleCount() const;
    unsigned int VertexCount() const;

    // Nearest bind-pose vertex to a screen-space point (e.g. the mouse cursor), within
    // maxPixelDist pixels. Used for the editor's "press V to grab a vertex" workflow — picks
    // which vertex on THIS model becomes the drag anchor. Returns the vertex in LOCAL space
    // so the caller can keep tracking it as the model's own transform changes during the drag.
    bool FindNearestVertexToScreenPoint(const glm::mat4& modelMatrix, const glm::mat4& viewProj,
        const glm::vec2& screenPoint, float viewportW, float viewportH, float maxPixelDist, glm::vec3& outLocalPos) const;

    // Lowest Y among every actual vertex (across all meshes), after being placed by
    // modelMatrix. Used for "Snap to Ground" — unlike BoundsMin()/BoundsMax() transformed as a
    // box, this is exact for a rotated or non-box-shaped mesh: a transformed AABB is a loose
    // fit around a rotated shape and sits below every real vertex, so snapping to ITS bottom
    // leaves the actual geometry floating above the ground instead of resting on it.
    float LowestVertexWorldY(const glm::mat4& modelMatrix) const;

    // #116/#117 — exact ray vs. the model's triangles, placed by modelMatrix. Ray in
    // world space (dir need not be normalised); on a hit returns the world-space distance along
    // normalize(dir) and the world-space face normal (facing the ray origin). Hits behind the
    // origin, and within minT of it, are ignored.
    bool RaycastTriangles(const glm::mat4& modelMatrix, const glm::vec3& worldOrigin, const glm::vec3& worldDir,
                          float& outT, glm::vec3* outNormal = nullptr, float minT = 1e-4f,
                          int* outMeshIndex = nullptr) const; // the mesh (= material slot) hit

    // --- Skeleton and pose (skinned models) -----------------------------------------------------------------------
    // Nodes are the file's node tree flattened parents first (NodeParent(i) < i); bones are the nodes vertices are
    // bound to, each with a palette slot (its bone id). A pose is one LocalTRS per node. Every placed instance
    // (CreateInstance) has its own pose; a static model has none and pays nothing for this.
    bool IsSkinned() const { return m_D->BoneCount > 0; }
    int BoneCount() const { return m_D->BoneCount; }
    int NodeCount() const { return (int)m_D->Nodes.size(); }
    int NodeIndex(const std::string& name) const; // -1 when absent (the first node of a repeated name)
    const std::string& NodeName(int node) const { return m_D->Nodes[node].Name; }
    int NodeParent(int node) const { return m_D->Nodes[node].Parent; }
    int NodeBoneId(int node) const { return m_D->Nodes[node].BoneId; } // -1: no vertex is bound to it
    int BoneId(const std::string& name) const;                          // -1 when no bone has that name
    int BoneNode(int boneId) const;                                     // the node of a bone id, -1 when out of range
    // A bone's inverse bind matrix: model space at bind -> the bone's space.
    glm::mat4 InverseBindMatrix(int boneId) const;
    // The authored (bind) pose.
    void BindLocalPose(std::vector<LocalTRS>& out) const;
    // The animation runtime's view of the node tree: names, parents first, the authored pose (anim::Skeleton).
    Anim::Skeleton MakeSkeleton() const;
    // The file's clips (ImportSettings().ImportAnimations).
    int AnimationCount() const { return (int)m_D->Animations.size(); }
    const std::string& AnimationName(int clip) const { return m_D->Animations[clip].Name; }
    float AnimationLength(int clip) const; // seconds
    int FindAnimation(const std::string& name) const; // -1 when no clip has that name
    // Clip `clip` sampled at `seconds` into a pose (nodes the clip doesn't animate keep their bind pose). False (and
    // `out` the bind pose) for a bad clip index.
    bool SampleLocalPose(int clip, float seconds, AnimationWrapMode wrap, std::vector<LocalTRS>& out) const;
    // Sets this instance's pose (NodeCount() entries, else ignored); the palette and bounds follow on first use.
    // `modelGlobals`: the caller's own forward kinematics of `pose` (every node's model-space matrix, as
    // Anim::LocalToModel makes them): taken instead of running FK again here, when this model's root transform is the
    // identity (else ignored and computed as usual). The animation runtime's character does its FK once per frame and
    // hands it over, so the palette is read straight off it.
    void SetLocalPose(const std::vector<LocalTRS>& pose, const std::vector<glm::mat4>* modelGlobals = nullptr);
    // One node's local transform, the rest of the pose kept.
    bool SetNodeLocal(int node, const LocalTRS& local);
    void ResetPose(); // back to the bind pose
    // This instance's pose (the bind pose until one is set).
    const std::vector<LocalTRS>& LocalPose() const;
    // A node's transform in model space (the frame the vertices are in) under this instance's pose: a socket. The
    // world transform of something attached to bone `node` is entityWorld * this. False for a bad index.
    bool NodeModelTransform(int node, glm::mat4& out) const;
    bool NodeTransform(const std::string& name, glm::mat4& out) const; // the same by node name
    // The skinning palette under this instance's pose, one matrix per bone id (BoneCount() entries): model space at
    // bind -> model space posed. Empty for a static model.
    const std::vector<glm::mat4>& SkinPalette() const;
    // Bumped whenever this instance's pose changes (0 for a static model): caches keyed on the pose compare it.
    std::uint64_t PoseVersion() const;
    // The model-space box of this instance's posed vertices (each bone's bind-pose box moved by its palette matrix, so
    // it never cuts a vertex off). A static model's: BoundsMin / BoundsMax.
    void PosedBounds(glm::vec3& outMin, glm::vec3& outMax) const;
    // Vertices weighted mostly to these bones are hidden from the camera passes (the view, the depth pre-pass, the
    // selection outline) but still cast shadows: a first-person body's head. `withDescendants`: each node's whole
    // subtree (the face bones under the head). Names that match no node are ignored; empty shows everything.
    // collapse: each listed node's hidden subtree shrinks onto that node's own joint (the skin closes over the cut; the
    // first four nodes get their own joint, the rest share the first's) instead of being cut away per pixel (which leaves
    // the cut open: looking into the body).
    void SetCameraHiddenBones(const std::vector<std::string>& nodes, bool withDescendants = true, bool collapse = false);
    void SetCameraHiddenNodes(const std::vector<int>& nodes, bool withDescendants = true, bool collapse = false);
    bool HasCameraHiddenBones() const;
    // A first-person view model (the FP arms and their gun): inside a ViewModelDepthScope (the game view's camera
    // passes) its depth is squeezed into the front `fraction` of the depth range, so it draws over the world even with
    // the gun's muzzle inside a wall. 0 = off (the default). Shadow passes never squeeze.
    void SetViewModelDepth(float fraction);
    float ViewModelDepth() const;
    // The view model drawn at its own FOV (the old first-person gun's): its screen x and y stretched by `scale` about the
    // view axis (tan(world FOV / 2) / tan(its FOV / 2): the same as projecting it at that FOV), by the same share
    // SetViewModelBones gives its depth. 1 = the world's FOV. Only where its depth is squeezed (not shadows).
    void SetViewModelScale(float scale);
    float ViewModelScale() const;
    // Only these bones (and those under them) are the view model: the rest of the mesh keeps its depth, and a vertex
    // weighted to both is squeezed by its share (the one-body player's arms in first person, with the gun they hold).
    // Empty: the whole mesh (the default).
    void SetViewModelBones(const std::vector<std::string>& names);
    // The skeleton under this instance's pose as world-space segments, each bone to its parent (the root's frame
    // nodes left out), for the editor's skeleton overlay (DebugLineGather).
    void SkeletonLines(const glm::mat4& world, std::vector<std::pair<glm::vec3, glm::vec3>>& out) const;
    // Editor: draw this instance's skeleton over the views (Mesh Renderer > Skeleton > Show Skeleton). Not saved.
    void SetShowSkeleton(bool on);
    bool ShowSkeleton() const { return m_ShowSkeleton; }
    static int SkeletonOverlays(); // instances with ShowSkeleton on: the overlay pass runs while any is
    // Once per rendered frame, before any pass draws: this frame's palettes go to a new slice of the bone ring.
    static void BeginRenderFrame();
    // While one is alive, model draws are shadow-map draws: the camera-hidden bones still cast.
    struct ShadowCasterScope {
        ShadowCasterScope();
        ~ShadowCasterScope();
        ShadowCasterScope(const ShadowCasterScope&) = delete;
        ShadowCasterScope& operator=(const ShadowCasterScope&) = delete;
        bool Prev;
    };
    static bool DrawingShadowCasters();
    // While one is alive, view models (SetViewModelDepth) draw squeezed in front: the game view's camera passes.
    struct ViewModelDepthScope {
        ViewModelDepthScope();
        ~ViewModelDepthScope();
        ViewModelDepthScope(const ViewModelDepthScope&) = delete;
        ViewModelDepthScope& operator=(const ViewModelDepthScope&) = delete;
        bool Prev;
    };
    static bool DrawingViewModels(); // a ViewModelDepthScope is alive

private:
    Model() = default; // used only by CreatePrimitive; file-based loading always goes through the path constructor

    // #96 — everything an import produces, shared by every instance of the same asset.
    struct SharedData {
        std::uint64_t ImportStamp = ++s_ImportStamps; // each SharedData (each import) its own
        std::string Directory;
        std::vector<std::unique_ptr<ModelMesh>> Meshes;
        std::map<std::string, std::shared_ptr<Texture>> TextureCache;
        glm::vec3 BoundsMin{1e30f}, BoundsMax{-1e30f};
        ModelImportSettings Settings;
        // The skeleton (empty for a static model). Nodes parents first; each bone's offset sits on its node.
        int BoneCount = 0;
        std::vector<AnimNode> Nodes;
        std::unordered_map<std::string, int> NodeLookup; // name -> first node of that name
        std::unordered_map<std::string, int> BoneLookup; // bone name -> bone id
        std::vector<int> BoneNodes;                      // bone id -> node
        glm::mat4 GlobalInverseTransform{1.0f};          // applied after the node globals (identity when rebased)
        std::vector<glm::mat4> BindPalette;              // the palette at the bind pose
        // PosedBounds: per bone id, the box of the bind-pose vertices it has any weight on, and the box of vertices
        // bound to no bone.
        std::vector<glm::vec3> BoneBoxMin, BoneBoxMax;
        glm::vec3 UnweightedMin{1e30f}, UnweightedMax{-1e30f};
        std::vector<AnimationClip> Animations;
    };
    std::shared_ptr<SharedData> m_D = std::make_shared<SharedData>();

    std::string m_Path;

    // A skinned instance's pose, made on first use (a static model never has one: a forest's ~150k cost a pointer).
    struct PoseState {
        const void* Skeleton = nullptr;       // the SharedData it was made for (a reimport makes a new skeleton)
        std::uint64_t Stamp = 0;              // ... and its ImportStamp
        Anim::SkinPose Skin;                  // the pose, node globals (GlobalInverseTransform applied) and palette
        std::uint64_t Version = 1;
        std::uint64_t BoundsVersion = 0;      // the box below is for this Version (0 = none yet)
        glm::vec3 BoundsMin{0.0f}, BoundsMax{0.0f};
        std::uint32_t HideMask[MAX_BONES / 32] = {}; // camera-hidden bone ids (Skin.glsl uHideBoneMask)
        bool AnyHidden = false;
        // SetCameraHiddenNodes(collapse): the joints the hidden parts collapse onto (one per listed node, up to
        // kHideCollapseSlots; -1 = none) and, two bits per bone, which of them each hidden bone collapses onto.
        static constexpr int kHideCollapseSlots = 4;
        int HideCollapseNodes[kHideCollapseSlots] = {-1, -1, -1, -1};
        std::uint32_t HideSlot[MAX_BONES / 16] = {}; // Skin.glsl uHideSlot
        float ViewModelDepth = 0.0f; // SetViewModelDepth
        float ViewModelScale = 1.0f; // SetViewModelScale
        std::uint32_t ViewModelMask[MAX_BONES / 32] = {}; // SetViewModelBones (Skin.glsl uViewModelBoneMask)
        bool ViewModelBones = false;
        // Where this frame's palette sits in the bone ring, and for which pose.
        std::uint64_t UploadEpoch = 0, UploadVersion = 0;
        std::ptrdiff_t UploadOffset = 0;
    };
    mutable std::unique_ptr<PoseState> m_Pose;
    PoseState& Pose() const; // made (or rebuilt after a reimport changed the skeleton) as needed
    Anim::SkinRig Rig() const; // the shared skeleton the pose is evaluated against
    void ResolveGlobals() const; // the node globals for the current local pose (a socket or bone query)
    void ResolvePalette() const; // ... and the palette (a skinned draw)
    // Binds this instance's palette (bone ring) and its skinning uniforms on `shader` (uUseSkinning 0 for a static
    // model: the programs are shared).
    void BindSkinning(Shader& shader) const;
    // Every skinned mesh's bind-pose positions, bone boxes and the bounds, from the bind palette.
    void FinishSkinnedMeshes();

    bool m_ShowSkeleton = false;   // SetShowSkeleton
    bool m_DeferGpu = false;       // ImportDeferred: build meshes/textures without GL
    bool m_GpuPending = false;     // ImportDeferred's result, until FinishGpuUploadStep
    static TARTARUS_CORE_API std::atomic<std::uint64_t> s_ImportStamps;

    // Import-time only state, on ImportFromFile's stack while it runs (null otherwise): not carried by every placed
    // instance (a forest has ~150k).
    struct MergeBucket {
        unsigned int MaterialIndex = 0;
        bool VertexColors = false;
        std::vector<ModelVertex> Vertices;
        std::vector<unsigned int> Indices;
    };
    struct ImportScratch {
        std::vector<MergeBucket> MergeBuckets;        // MergeByMaterial: each material's static meshes, one ModelMesh apiece
        std::vector<ModelCache::MaterialSource> Materials; // the file's materials, as ExtractMaterial reads them
        const aiScene* Scene = nullptr;               // the Assimp scene (null when built from the model cache)
        ModelCache::Cooked* Cook = nullptr;           // collects what the import makes, for the model cache (or null)
        std::unordered_map<std::string, glm::mat4> NodeGlobals; // the file's node globals by name (skinned imports)
        std::vector<glm::mat4> BoneOffsets;           // bone id -> inverse bind matrix, as ExtractBoneWeights reads them
    };
    ImportScratch* m_Import = nullptr;

    // False when the file couldn't be read or parsed (a reimport then keeps the previous import).
    bool ImportFromFile(const ModelImportSettings& settings);
    void ProcessNode(aiNode* node, const aiScene* scene, const glm::mat4& parentTransform);
    // Null when the mesh went into a MergeBucket instead (FlushMergeBuckets makes it later).
    std::unique_ptr<ModelMesh> ProcessMesh(aiMesh* mesh, const glm::mat4& nodeTransform, const aiNode* node);
    // A skinned mesh's bone ids and weights (the largest MAX_BONE_INFLUENCE, renormalized); new bones get ids.
    void ExtractBoneWeights(std::vector<SkinInfluence>& skin, const aiMesh* mesh, const glm::mat4& offsetFix);
    void CollectNodeGlobals(const aiNode* node, const glm::mat4& parentTransform);
    void ReadHierarchy(const aiNode* node, int parent);
    void ReadAnimations(const aiScene* scene);
    void IndexSkeleton(); // NodeLookup / BoneLookup / BoneNodes from Nodes
    void FlushMergeBuckets();
    // A new ModelMesh from an import's vertices (deferred or uploaded now), its material assigned; recorded for the
    // model cache when the import is being cooked.
    std::unique_ptr<ModelMesh> MakeImportedMesh(std::vector<ModelVertex>&& vertices, const std::vector<unsigned int>& indices,
                                                std::vector<SkinInfluence>&& skin, unsigned int materialIndex, bool vertexColors);
    // The mesh's material as the import settings ask (the file's, synthetic or none), keeping the file's name.
    void AssignImportedMaterial(ModelMesh& mesh, unsigned int materialIndex, bool vertexColors);
    // What ExtractMaterial needs from one of the scene's materials.
    static ModelCache::MaterialSource ReadMaterialSource(const aiScene* scene, unsigned int materialIndex);
    // `scene` only for embedded textures (a cooked model has none).
    Material ExtractMaterial(const ModelCache::MaterialSource& source, const aiScene* scene);
    // The model cache: the import's result as an entry, and an entry back into this model (no Assimp, no simplify).
    void CookInto(ModelCache::Cooked& cooked) const;
    void BuildFromCooked(ModelCache::Cooked&& cooked);
    // #95 — what a material slot's texture holds, which decides its colour space.
    enum class TextureRole { Color, Normal, Data };
    std::shared_ptr<Texture> LoadCachedTexture(const std::string& fullPath, TextureRole role);
    std::shared_ptr<Texture> LoadEmbeddedTexture(const aiTexture* tex, const std::string& ref, TextureRole role); // #113
    // Turns whatever path string a model file baked in for a texture (bare filename, path
    // relative to the model, a "..\tex\x.png" with junk separators, or an absolute path from
    // the machine the asset was authored on) into a real file on THIS disk. Tries the sensible
    // interpretations in order and returns the first that exists; falls back to a clean model-dir
    // join (so a failure logs a sane path, never "modelDir + C:\someone-else\..."). An embedded
    // ("*0") reference is returned unchanged for the caller to handle. See ModelTextures.cpp for the
    // full resolution order.
    std::string ResolveTexturePath(const std::string& raw) const;
};
