#pragma once
#include <memory>
#include <cstdint>
#include <vector>
#include "ModelVertex.h"
#include "Material.h"
#include "UploadStaging.h"
#include "MeshArena.h"

// One drawable sub-mesh of an imported Model (own vertex/index buffers, own PBR material
// as extracted from the source file's own material assignment).
class ModelMesh {
public:
    // `skin`: one SkinInfluence per vertex for a skinned mesh (its own buffers and a second vertex stream, never the
    // shared arena), empty for a static one.
    ModelMesh(const std::vector<ModelVertex>& vertices, const std::vector<unsigned int>& indices,
              std::vector<SkinInfluence> skin = {});
    // Deferred: keeps the vertices on the CPU and creates no GL objects, so an import can run on
    // a worker thread (AsyncAssetLoader). FinishUpload() creates the buffers later, main thread.
    ModelMesh(std::vector<ModelVertex>&& vertices, const std::vector<unsigned int>& indices, bool deferUpload,
              std::vector<SkinInfluence> skin = {});
    // A copy that shares `source`'s GPU buffers (own material and CPU data): the placed primitives of one
    // kind draw from one vertex/index buffer instead of each uploading their own (Model::CreatePrimitive).
    struct ShareGeometry {};
    ModelMesh(const ModelMesh& source, ShareGeometry);
    ~ModelMesh();

    bool NeedsUpload() const { return m_VAO == 0; }
    // Where the mesh sits in the shared arena (Page 0: its own buffers). An arena mesh draws at its base vertex and
    // first index of the page's buffers, which one indirect draw can share with other meshes (InstanceBatch.h).
    const MeshArena::Range& ArenaRange() const { return m_Range; }
    // The vertex (ModelVertex) and 32-bit index buffers the mesh draws from - its arena page's (at ArenaRange()'s base
    // vertex and first index) or, outside the arena, its own - for the live GI's voxelizer to read. 0 until uploaded.
    unsigned int VertexBuffer() const { return m_VBO; }
    unsigned int IndexBuffer() const { return m_EBO; }
    void FinishUpload();
    // One step of a deferred upload through UploadStaging (`stage` false: straight from memory, as FinishUpload).
    UploadStaging::Step UploadStep(bool stage);

    // `instances` > 1 draws that many instances (the sun's layered cascade pass).
    void Draw(int instances = 1) const;

    Material Mat;

    // Local-space vertex positions, kept on the CPU alongside the GPU buffer for vertex-snapping
    // queries and mesh/convex collider cooking (#185 PR 6). A skinned mesh's are its bind-pose positions (the
    // vertices skinned by the bind palette), not re-skinned per frame.
    const std::vector<glm::vec3>& LocalPositions() const { return m_LocalPositions; }
    void SetLocalPositions(std::vector<glm::vec3> positions) { m_LocalPositions = std::move(positions); }

    // A skinned mesh's bone influences, one per vertex (the GPU's second vertex stream), kept on the CPU for posed
    // queries and the skin bounds. Empty for a static mesh.
    bool Skinned() const { return !m_Skin.empty(); }
    const std::vector<SkinInfluence>& Skin() const { return m_Skin; }

    // The triangle index list (matches LocalPositions()), kept for triangle-mesh collider
    // cooking (#185 PR 6). size() == IndexCount().
    const std::vector<unsigned int>& LocalIndices() const { return m_LocalIndices; }
    // A deferred mesh's full vertices until FinishUpload (empty after it, and for a mesh uploaded at once).
    const std::vector<ModelVertex>& PendingVertices() const { return m_PendingVertices; }

    // Geometry counts for the editor's statistics overlay.
    unsigned int IndexCount() const { return m_IndexCount; }
    unsigned int VertexCount() const { return (unsigned int)m_LocalPositions.size(); }

private:
    // `staged`: the vertices then the indices are in the staging ring there (UploadStaging), not read from memory.
    void CreateGpu(const std::vector<ModelVertex>& vertices, const UploadStaging::Region* staged = nullptr);
    UploadStaging::Region m_Stage; // a deferred mesh's bytes on their way up

    std::vector<ModelVertex> m_PendingVertices; // deferred meshes only, until FinishUpload
    unsigned int m_VAO = 0, m_VBO = 0, m_EBO = 0;
    unsigned int m_SkinVBO = 0; // a skinned mesh's SkinInfluence stream (VAO binding 1)
    // Owns the objects above; every mesh sharing them holds it, the last one deletes them.
    std::shared_ptr<void> m_GpuOwner;
    MeshArena::Range m_Range;
    unsigned int m_IndexCount = 0;
    std::vector<glm::vec3> m_LocalPositions;
    std::vector<unsigned int> m_LocalIndices;
    std::vector<SkinInfluence> m_Skin;
    // The building constructors' shared CPU side: counts, collision copies, the cache-optimised order.
    void InitCpu(const std::vector<ModelVertex>& vertices, const std::vector<unsigned int>& indices);
};
