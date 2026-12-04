#include "ModelMesh.h"
#include "gl.h"
#include "GLStateCache.h"
#include "meshoptimizer.h"
#include "MeshArena.h"
#include <algorithm>
#include <cstddef>
#include <cstring>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <vector>

// Triangle order for the GPU's post-transform vertex cache: a vertex shared by neighbouring triangles
// is shaded once instead of once per triangle. Imported meshes arrive in authoring order (the Quantum
// heads shaded ~2.1 vertices per triangle, ~0.65 in this order), in every pass that draws the mesh. Only the
// triangles move: vertex IDs and what's drawn are unchanged.
static void OptimizeTriangleOrder(std::vector<unsigned int>& indices, size_t vertexCount) {
    if (indices.size() < 3 || indices.size() % 3 != 0 || vertexCount == 0) return;
    meshopt_optimizeVertexCache(indices.data(), indices.data(), indices.size(), vertexCount);
}

// Imported geometry is static, so the buffers use immutable storage (flags 0) and the VAO is
// configured entirely through Direct State Access — no glBind* to edit. Building a ModelMesh
// mid-frame (e.g. a drag-drop import) therefore leaves the renderer's bound VAO / array-buffer
// / element-buffer untouched, which the old bind-to-edit path silently clobbered (#97).
void ModelMesh::InitCpu(const std::vector<ModelVertex>& vertices, const std::vector<unsigned int>& indices) {
    m_IndexCount = static_cast<unsigned int>(indices.size());
    m_LocalPositions.reserve(vertices.size());
    for (const auto& v : vertices) m_LocalPositions.push_back(v.Position);
    m_LocalIndices = indices; // kept for #185 PR 6 mesh-collider cooking
    OptimizeTriangleOrder(m_LocalIndices, vertices.size());
}

ModelMesh::ModelMesh(const std::vector<ModelVertex>& vertices, const std::vector<unsigned int>& indices) {
    InitCpu(vertices, indices);
    CreateGpu(vertices);
}

ModelMesh::ModelMesh(std::vector<ModelVertex>&& vertices, const std::vector<unsigned int>& indices, bool deferUpload) {
    InitCpu(vertices, indices);
    if (deferUpload) m_PendingVertices = std::move(vertices);
    else CreateGpu(vertices);
}

ModelMesh::ModelMesh(const ModelMesh& source, ShareGeometry)
    : Mat(source.Mat), m_VAO(source.m_VAO), m_VBO(source.m_VBO), m_EBO(source.m_EBO), m_GpuOwner(source.m_GpuOwner), m_Range(source.m_Range),
      m_IndexCount(source.m_IndexCount), m_LocalPositions(source.m_LocalPositions), m_LocalIndices(source.m_LocalIndices) {}

void ModelMesh::FinishUpload() {
    if (m_VAO) return;
    UploadStaging::Abandon(m_Stage);
    CreateGpu(m_PendingVertices);
    m_PendingVertices.clear();
    m_PendingVertices.shrink_to_fit();
}

namespace {
constexpr std::size_t kIndexAlign = 256; // the indices start this far into the staged block, aligned
std::size_t StagedIndexOffset(std::size_t vertexBytes) { return (vertexBytes + kIndexAlign - 1) / kIndexAlign * kIndexAlign; }
}

UploadStaging::Step ModelMesh::UploadStep(bool stage) {
    using UploadStaging::Step;
    if (m_VAO) return Step::Done;
    const std::size_t vBytes = m_PendingVertices.size() * sizeof(ModelVertex);
    const std::size_t iBytes = m_LocalIndices.size() * sizeof(unsigned int);
    if (!m_Stage.Valid()) {
        const std::size_t bytes = StagedIndexOffset(vBytes) + iBytes;
        if (stage && vBytes && iBytes) m_Stage = UploadStaging::Reserve(bytes);
        if (!m_Stage.Valid() && stage && vBytes && iBytes && UploadStaging::Stageable(bytes)) return Step::Waiting; // ring full for now
        if (!m_Stage.Valid()) {
            FinishUpload();
            return Step::Progress;
        }
        const unsigned char* v = reinterpret_cast<const unsigned char*>(m_PendingVertices.data());
        const unsigned char* i = reinterpret_cast<const unsigned char*>(m_LocalIndices.data());
        const std::size_t iAt = StagedIndexOffset(vBytes);
        UploadStaging::StageCopy(m_Stage, [v, i, vBytes, iBytes, iAt](unsigned char* dst) {
            std::memcpy(dst, v, vBytes);
            std::memcpy(dst + iAt, i, iBytes);
        });
        return Step::Waiting;
    }
    if (!m_Stage.Ready()) return Step::Waiting;
    CreateGpu(m_PendingVertices, &m_Stage);
    UploadStaging::Retire(m_Stage);
    auto spent = std::make_shared<std::vector<ModelVertex>>(std::move(m_PendingVertices));
    m_PendingVertices = {};
    UploadStaging::Dispose([spent]() mutable { spent.reset(); });
    return Step::Progress;
}

// The ModelVertex attribute layout on `vao` over `vbo` / `ebo` (also each MeshArena page's VAO).
void ConfigureModelVao(unsigned vao, unsigned vbo, unsigned ebo) {
    const GLuint m_VAO = vao;
    glVertexArrayVertexBuffer(m_VAO, 0, vbo, 0, sizeof(ModelVertex));
    glVertexArrayElementBuffer(m_VAO, ebo);

    auto floatAttrib = [&](GLuint index, GLint size, std::size_t offset) {
        glEnableVertexArrayAttrib(m_VAO, index);
        glVertexArrayAttribFormat(m_VAO, index, size, GL_FLOAT, GL_FALSE, static_cast<GLuint>(offset));
        glVertexArrayAttribBinding(m_VAO, index, 0);
    };
    floatAttrib(0, 3, offsetof(ModelVertex, Position));
    floatAttrib(1, 3, offsetof(ModelVertex, Normal));
    floatAttrib(2, 2, offsetof(ModelVertex, UV));
    floatAttrib(3, 3, offsetof(ModelVertex, Tangent));
    floatAttrib(6, 1, offsetof(ModelVertex, TangentSign));
    floatAttrib(7, 4, offsetof(ModelVertex, Color)); // #113
}

void ModelMesh::CreateGpu(const std::vector<ModelVertex>& vertices, const UploadStaging::Region* staged) {
    const std::vector<unsigned int>& indices = m_LocalIndices;
    // glNamedBufferStorage rejects a zero size; a degenerate empty sub-mesh still needs a
    // valid buffer name for the VAO bindings, so floor the allocation at one element.
    const GLsizeiptr vboBytes = static_cast<GLsizeiptr>(
        (vertices.empty() ? 1 : vertices.size()) * sizeof(ModelVertex));
    const GLsizeiptr eboBytes = static_cast<GLsizeiptr>(
        (indices.empty() ? 1 : indices.size()) * sizeof(unsigned int));

    // Meshes share the arena's pages (MeshArena.h), so different meshes can go out in one indirect draw.
    if (!vertices.empty() && !indices.empty() &&
        MeshArena::Allocate(vertices.data(), (std::uint32_t)vertices.size(), indices.data(), (std::uint32_t)indices.size(), m_Range,
                            staged ? UploadStaging::Buffer() : 0u, staged ? staged->Offset : 0,
                            staged ? staged->Offset + StagedIndexOffset(vertices.size() * sizeof(ModelVertex)) : 0)) {
        m_VAO = MeshArena::PageVao(m_Range.Page);
        m_VBO = MeshArena::PageVbo(m_Range.Page);
        m_EBO = MeshArena::PageEbo(m_Range.Page);
        const MeshArena::Range range = m_Range;
        m_GpuOwner = std::shared_ptr<void>(new MeshArena::Range(range), [](void* p) {
            MeshArena::Free(*static_cast<MeshArena::Range*>(p));
            delete static_cast<MeshArena::Range*>(p);
        });
        return;
    }
    glCreateBuffers(1, &m_VBO);
    glCreateBuffers(1, &m_EBO);
    if (staged) {
        // Out of the staging ring on the GPU: the driver queues the copies, nothing is read from memory here.
        glNamedBufferStorage(m_VBO, vboBytes, nullptr, 0);
        glNamedBufferStorage(m_EBO, eboBytes, nullptr, 0);
        const GLuint ring = UploadStaging::Buffer();
        glCopyNamedBufferSubData(ring, m_VBO, (GLintptr)staged->Offset, 0, vboBytes);
        glCopyNamedBufferSubData(ring, m_EBO, (GLintptr)(staged->Offset + StagedIndexOffset((std::size_t)vboBytes)), 0, eboBytes);
    } else {
        glNamedBufferStorage(m_VBO, vboBytes, vertices.empty() ? nullptr : vertices.data(), 0);
        glNamedBufferStorage(m_EBO, eboBytes, indices.empty() ? nullptr : indices.data(), 0);
    }
    glCreateVertexArrays(1, &m_VAO);
    ConfigureModelVao(m_VAO, m_VBO, m_EBO);

    struct Ids { unsigned vao, vbo, ebo; };
    m_GpuOwner = std::shared_ptr<void>(new Ids{m_VAO, m_VBO, m_EBO}, [](void* p) {
        Ids* ids = static_cast<Ids*>(p);
        glDeleteBuffers(1, &ids->vbo);
        glDeleteBuffers(1, &ids->ebo);
        glDeleteVertexArrays(1, &ids->vao);
        delete ids;
    });
}

ModelMesh::~ModelMesh() { UploadStaging::Abandon(m_Stage); } // m_GpuOwner frees the buffers with the last mesh using them (none while deferred)

void ModelMesh::Draw(int instances) const {
    if (!m_VAO) return; // still deferred
    GLStateCache::BindVertexArray(m_VAO);
    const void* at = reinterpret_cast<const void*>((std::uintptr_t)m_Range.FirstIndex * sizeof(unsigned int));
    if (!m_Range.Page) {
        if (instances > 1) glDrawElementsInstanced(GL_TRIANGLES, m_IndexCount, GL_UNSIGNED_INT, nullptr, instances);
        else glDrawElements(GL_TRIANGLES, m_IndexCount, GL_UNSIGNED_INT, nullptr);
        return;
    }
    glDrawElementsInstancedBaseVertex(GL_TRIANGLES, m_IndexCount, GL_UNSIGNED_INT, at, std::max(instances, 1),
                                      (GLint)m_Range.BaseVertex);
}
