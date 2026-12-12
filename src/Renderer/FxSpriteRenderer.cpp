#include "FxSpriteRenderer.h"

#include "GLStateCache.h"
#include "HdrTarget.h"
#include "Model.h"
#include "Shader.h"
#include "ShaderLibrary.h"
#include "gl.h"
#include "Core/Profiler.h"

#include <algorithm>
#include <array>
#include <utility>

namespace {
struct GpuSprite { // std430, matches FxSpriteCommon.glsl
    glm::vec4 PosSize;
    glm::vec4 AxisRot;
    glm::vec4 Color;
    glm::vec4 Smoke;
    glm::vec4 Motion; // age, seed, evolution, aspect
    glm::ivec4 Info;  // texture slot, mode, red mask, distant
    glm::vec4 Extra;  // view-model depth, view-model FOV stretch
};
static_assert(sizeof(GpuSprite) == 112, "std430 layout");
constexpr unsigned kSpriteBinding = 10, kDepthUnit = 17;
constexpr std::array<unsigned, 4> kTexUnits{18, 19, 20, 29};
} // namespace

FxSpriteRenderer::FxSpriteRenderer() = default;

FxSpriteRenderer::~FxSpriteRenderer() {
    if (m_Buffer) glDeleteBuffers(1, &m_Buffer);
    if (m_Vao) glDeleteVertexArrays(1, &m_Vao);
}

int FxSpriteRenderer::Draw(const glm::mat4& view, const glm::mat4& proj, const HdrTarget* target,
                           const std::function<void(Shader&)>& applyFrameState) {
    if (m_Sprites.empty()) return 0;
    static std::vector<std::pair<float, GpuSprite>> sorted;
    sorted.clear();
    std::array<unsigned, kTexUnits.size()> slots{};
    int slotCount = 0;
    for (const Sprite& s : m_Sprites) {
        const float depth = -(view * glm::vec4(s.Pos, 1.0f)).z;
        if (depth < 0.02f - s.Size) continue; // behind the eye
        if (!s.Distant && (depth > 150.0f || s.Size / std::max(depth, 0.01f) < 0.002f)) continue; // too far / too small to see
        int slot = -1;
        if (s.Texture) {
            for (int i = 0; i < slotCount; ++i)
                if (slots[(size_t)i] == s.Texture) slot = i;
            if (slot < 0) {
                if (slotCount == (int)slots.size()) continue; // a fifth texture this frame: nothing to draw it with
                slot = slotCount;
                slots[(size_t)slotCount++] = s.Texture;
            }
        }
        GpuSprite g;
        g.PosSize = glm::vec4(s.Pos, s.Size);
        g.AxisRot = glm::vec4(s.Axis, s.Rot);
        g.Color = s.Color;
        g.Smoke = s.Smoke;
        g.Motion = glm::vec4(s.Age, s.Seed, s.Evolution, s.Aspect);
        g.Info = glm::ivec4(slot, (int)s.Shade, s.RedMask ? 1 : 0, s.Distant ? 1 : 0);
        g.Extra = glm::vec4(s.ViewModelDepth, s.ViewModelScale, 0.0f, 0.0f);
        sorted.emplace_back(depth, g);
    }
    if (sorted.empty()) return 0;
    PROFILE_GPU_SCOPE("FX Sprites");
    std::stable_sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    static std::vector<GpuSprite> gpu;
    gpu.clear();
    for (const auto& p : sorted) gpu.push_back(p.second);

    WarmUp();
    if (gpu.size() > m_Capacity) {
        if (m_Buffer) glDeleteBuffers(1, &m_Buffer);
        m_Capacity = std::max<size_t>(gpu.size() * 2, 64);
        glCreateBuffers(1, &m_Buffer);
        glNamedBufferStorage(m_Buffer, (GLsizeiptr)(m_Capacity * sizeof(GpuSprite)), nullptr, GL_DYNAMIC_STORAGE_BIT);
    }
    glNamedBufferSubData(m_Buffer, 0, (GLsizeiptr)(gpu.size() * sizeof(GpuSprite)), gpu.data());

    // Soft against what's behind: the scene's depth so far.
    const bool soft = target && target->IsValid();
    if (soft) {
        PROFILE_GPU_SCOPE("FX Depth Resolve");
        target->ResolveDepthOnly();
    }
    Shader& prog = *m_Program;
    applyFrameState(prog);
    prog.SetMat4("uView", view);
    prog.SetMat4("uProj", proj);
    prog.SetInt("uSoft", soft ? 1 : 0);
    prog.SetInt("uViewModels", Model::DrawingViewModels() ? 1 : 0);
    if (soft) glBindTextureUnit(kDepthUnit, target->ResolvedDepthTexture());
    for (size_t i = 0; i < kTexUnits.size(); ++i)
        if (slots[i]) glBindTextureUnit(kTexUnits[i], slots[i]);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kSpriteBinding, m_Buffer);
    glBindVertexArray(m_Vao);
    glEnable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    glDisable(GL_CULL_FACE);
    glEnable(GL_BLEND);
    glBlendEquation(GL_FUNC_ADD);
    glBlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA); // premultiplied; additive = no coverage
    glDrawArraysInstancedBaseInstance(GL_TRIANGLES, 0, 6, (GLsizei)gpu.size(), 0);
    glDisable(GL_BLEND);
    glDepthMask(GL_TRUE);
    glEnable(GL_CULL_FACE);
    glBindVertexArray(0);
    GLStateCache::Invalidate();
    return 1;
}

void FxSpriteRenderer::WarmUp() {
    if (m_Program) return;
    m_Program = std::make_unique<Shader>(ShaderLibrary::ReadFile("FxSprite.vert.glsl"), ShaderLibrary::ReadFile("FxSprite.frag.glsl"), "FxSprite");
    glCreateVertexArrays(1, &m_Vao);
}
