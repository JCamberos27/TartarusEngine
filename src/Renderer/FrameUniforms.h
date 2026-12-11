#pragma once

#include <glm/glm.hpp>

// Phase 4d: the state every model program shares - the camera, the shadow maps' data, the sky, fog, clusters, decals
// and how a pass ends - in two uniform buffers instead of ~60 uniforms set on each program in every view. FrameBlock
// (binding 7) is the shadows, the same for every view of a frame; ViewBlock (binding 8) is the rest, per view. Both
// mirror shaders/FrameBlock.glsl (std140), which the model programs (ModelVertex / ModelFragment) compile in when the
// engine sets _FRAME_UBO_AVAILABLE. Grass, impostors and effect sprites keep their uniforms.
//
// An upload goes into the next slot of a small ring and is bound by range, so a view's draws never read the next view's
// numbers; a FrameBlock identical to the last one reuses its slot.
namespace FrameUniforms {

constexpr unsigned kFrameBinding = 7;
constexpr unsigned kViewBinding = 8;
constexpr int kMaxCascades = 4, kMaxSpots = 16, kMaxPoints = 12; // CascadedShadowMap, SpotShadowMap, PointShadowMap (checked in the .cpp)

// A float of a std140 array: each element takes 16 bytes.
struct Std140Float {
    float V = 0.0f;
    float Pad[3] = {0.0f, 0.0f, 0.0f};
};

struct FrameBlock {
    glm::mat4 ShadowMatrices[kMaxCascades];
    glm::vec4 CascadeSplits{0.0f};
    glm::vec4 ShadowTexelWorld{0.0f};
    glm::mat4 SpotShadowVP[kMaxSpots];
    glm::vec4 SpotShadowPos[kMaxSpots]; // a vec3 array's stride is 16
    Std140Float SpotShadowFar[kMaxSpots];
    Std140Float SpotShadowHalfTan[kMaxSpots];
    Std140Float SpotShadowBias[kMaxSpots];
    Std140Float SpotShadowNormalBias[kMaxSpots];
    Std140Float SpotShadowSoftness[kMaxSpots];
    Std140Float SpotShadowWeight[kMaxSpots];
    Std140Float PointShadowFar[kMaxPoints];
    Std140Float PointShadowBias[kMaxPoints];
    Std140Float PointShadowNormalBias[kMaxPoints];
    Std140Float PointShadowSoftness[kMaxPoints];
    Std140Float PointShadowWeight[kMaxPoints];
    float ShadowSoftness = 0.0f;
    float SunShadowBias = 1.0f;
    float SunShadowNormalBias = 1.0f;
    float ShadowMapResolution = 0.0f;
    float SpotShadowMapResolution = 0.0f;
    float PointShadowMapResolution = 0.0f;
    int ShadowCascadeCount = 0;
    int Pad0 = 0;
};

struct ViewBlock {
    glm::mat4 View{1.0f};
    glm::mat4 Proj{1.0f};
    glm::mat4 VolViewProj{1.0f};
    glm::vec4 AerialViewport{0.0f};
    glm::vec4 CloudShadowParams{0.0f};
    glm::vec4 VolParams{0.0f};
    glm::vec4 ClusterZParams{0.0f};
    glm::vec3 ViewPos{0.0f};
    int DebugView = 0;
    glm::vec3 CloudShadowLightDir{0.0f};
    int AerialOn = 0;
    glm::vec2 ClusterScreenSize{0.0f};
    glm::vec2 ScreenSize{0.0f};
    float AerialInvRange = 0.0f;
    float IBLIntensity = 0.0f;
    float IBLSpecularMaxLod = 0.0f;
    float GIBakeEmissive = 0.0f;
    int VolOn = 0;
    int CloudShadowOn = 0;
    int ClusterEnabled = 0;
    int ShadowEnabled = 0;
    int SpotShadowCount = 0;
    int PointShadowCount = 0;
    int IBLEnabled = 0;
    int GIBake = 0;
    int DecalCount = 0;
    int SubstrateOn = 0;
    int Unlit = 0;
    int ApplyTonemap = 0;
    float SSAOIntensity = 1.0f;
    int Pad0 = 0, Pad1 = 0, Pad2 = 0;
};

// Where an upload landed: its ring slots' byte offsets, for Bind.
struct Slots {
    unsigned Frame = 0;
    unsigned View = 0;
};

// Before any model program compiles (Engine): on unless the GPU's uniform blocks are too
// small; adds the global define _FRAME_UBO_AVAILABLE.
void Init();
bool Enabled();
void Shutdown();

// Uploads both blocks (a FrameBlock equal to the last one keeps its slot) and binds them.
Slots Upload(const FrameBlock& frame, const ViewBlock& view);
// Binds the blocks at `slots` again: after something else bound its own uniform buffers at 7 and 8.
void Bind(const Slots& slots);

} // namespace FrameUniforms
