#include "FrameUniforms.h"

#include "CascadedShadowMap.h"
#include "Log.h"
#include "PointShadowMap.h"
#include "ShaderLibrary.h"
#include "SpotShadowMap.h"
#include "gl.h"

#include <algorithm>
#include <cstddef>
#include <cstring>

namespace FrameUniforms {
namespace {
static_assert(kMaxCascades == CascadedShadowMap::kMaxCascades, "FrameBlock.glsl's uShadowMatrices size");
static_assert(kMaxSpots == SpotShadowMap::kMaxSpots, "FrameBlock.glsl's spot arrays");
static_assert(kMaxPoints == PointShadowMap::kMaxPoints, "FrameBlock.glsl's point arrays");
// std140: the offsets FrameBlock.glsl's declarations land on.
static_assert(sizeof(Std140Float) == 16, "a std140 float array element takes 16 bytes");
static_assert(offsetof(FrameBlock, SpotShadowVP) == 288, "std140 layout of FrameBlock");
static_assert(offsetof(FrameBlock, SpotShadowPos) == 288 + 1024, "std140 layout of FrameBlock");
static_assert(offsetof(FrameBlock, PointShadowFar) == 288 + 1024 + 256 + 6 * 256, "std140 layout of FrameBlock");
static_assert(offsetof(FrameBlock, ShadowSoftness) == 288 + 1024 + 256 + 6 * 256 + 5 * 192, "std140 layout of FrameBlock");
static_assert(sizeof(FrameBlock) % 16 == 0, "std140 pads a block to a vec4");
static_assert(offsetof(ViewBlock, AerialViewport) == 192, "std140 layout of ViewBlock");
static_assert(offsetof(ViewBlock, ViewPos) == 256, "std140 layout of ViewBlock");
static_assert(offsetof(ViewBlock, DebugView) == 268, "std140 layout of ViewBlock");
static_assert(offsetof(ViewBlock, ClusterScreenSize) == 288, "std140 layout of ViewBlock");
static_assert(offsetof(ViewBlock, AerialInvRange) == 304, "std140 layout of ViewBlock");
static_assert(offsetof(ViewBlock, VolOn) == 320, "std140 layout of ViewBlock");
static_assert(offsetof(ViewBlock, SSAOIntensity) == 368, "std140 layout of ViewBlock");
static_assert(sizeof(ViewBlock) == 384, "std140 layout of ViewBlock");

constexpr int kFrameSlots = 8;
constexpr int kViewSlots = 64;

bool g_Enabled = false;
unsigned g_FrameBuffer = 0, g_ViewBuffer = 0;
unsigned g_FrameStride = 0, g_ViewStride = 0; // a slot's size, rounded up to the GPU's offset alignment
int g_FrameNext = 0, g_ViewNext = 0;
FrameBlock g_LastFrame;
bool g_HaveLastFrame = false;
unsigned g_LastFrameOffset = 0;

unsigned RoundUp(unsigned v, unsigned to) { return (v + to - 1) / to * to; }
} // namespace

void Init() {
    GLint blockBytes = 0, align = 256;
    glGetIntegerv(GL_MAX_UNIFORM_BLOCK_SIZE, &blockBytes);
    glGetIntegerv(GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT, &align);
    if (blockBytes < (GLint)sizeof(FrameBlock) || align <= 0) {
        Log::Info("Frame uniform buffers: off (uniform blocks of " + std::to_string(blockBytes) + " bytes)");
        return;
    }
    g_FrameStride = RoundUp((unsigned)sizeof(FrameBlock), (unsigned)align);
    g_ViewStride = RoundUp((unsigned)sizeof(ViewBlock), (unsigned)align);
    glCreateBuffers(1, &g_FrameBuffer);
    glCreateBuffers(1, &g_ViewBuffer);
    if (!g_FrameBuffer || !g_ViewBuffer) return;
    glNamedBufferStorage(g_FrameBuffer, (GLsizeiptr)g_FrameStride * kFrameSlots, nullptr, GL_DYNAMIC_STORAGE_BIT);
    glNamedBufferStorage(g_ViewBuffer, (GLsizeiptr)g_ViewStride * kViewSlots, nullptr, GL_DYNAMIC_STORAGE_BIT);
    g_Enabled = true;
    ShaderLibrary::SetGlobalDefines(ShaderLibrary::GlobalDefines() + "#define _FRAME_UBO_AVAILABLE 1\n");
    Log::Info("Frame uniform buffers: on");
}

bool Enabled() { return g_Enabled; }

void Shutdown() {
    if (g_FrameBuffer) glDeleteBuffers(1, &g_FrameBuffer);
    if (g_ViewBuffer) glDeleteBuffers(1, &g_ViewBuffer);
    g_FrameBuffer = g_ViewBuffer = 0;
    g_HaveLastFrame = false;
    g_Enabled = false;
}

Slots Upload(const FrameBlock& frame, const ViewBlock& view) {
    Slots s;
    if (!g_Enabled) return s;
    if (!g_HaveLastFrame || std::memcmp(&g_LastFrame, &frame, sizeof(FrameBlock)) != 0) {
        g_LastFrameOffset = (unsigned)g_FrameNext * g_FrameStride;
        g_FrameNext = (g_FrameNext + 1) % kFrameSlots;
        glNamedBufferSubData(g_FrameBuffer, (GLintptr)g_LastFrameOffset, (GLsizeiptr)sizeof(FrameBlock), &frame);
        std::memcpy(&g_LastFrame, &frame, sizeof(FrameBlock));
        g_HaveLastFrame = true;
    }
    s.Frame = g_LastFrameOffset;
    s.View = (unsigned)g_ViewNext * g_ViewStride;
    g_ViewNext = (g_ViewNext + 1) % kViewSlots;
    glNamedBufferSubData(g_ViewBuffer, (GLintptr)s.View, (GLsizeiptr)sizeof(ViewBlock), &view);
    Bind(s);
    return s;
}

void Bind(const Slots& s) {
    if (!g_Enabled) return;
    glBindBufferRange(GL_UNIFORM_BUFFER, kFrameBinding, g_FrameBuffer, (GLintptr)s.Frame, (GLsizeiptr)sizeof(FrameBlock));
    glBindBufferRange(GL_UNIFORM_BUFFER, kViewBinding, g_ViewBuffer, (GLintptr)s.View, (GLsizeiptr)sizeof(ViewBlock));
}

} // namespace FrameUniforms
