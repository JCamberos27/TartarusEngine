#pragma once
#include <cstdint>
#include <glm/glm.hpp>

struct ModelVertex {
    glm::vec3 Position{0.0f};
    glm::vec3 Normal{0.0f};
    glm::vec2 UV{0.0f};
    glm::vec3 Tangent{0.0f};
    float TangentSign = 1.0f; // +1/-1: handedness, needed to get bitangent right on mirrored UV islands
    glm::vec4 Color{1.0f}; // #113 — vertex colour (shader location 7); white when the mesh has none
};

// Up to eight bones skin a vertex: character clothing is often weighted to many more, and at four a shoulder or a
// hood lost up to 40% of its weight (the rest renormalized onto too few bones). Eight keeps all but a sliver.
constexpr int MAX_BONE_INFLUENCE = 8;
// The most bones one skinned model can use (the palette is an SSBO, so this is a sanity cap, not a GL limit). The
// camera hide mask (Skin.glsl uHideBoneMask) holds one bit per bone up to this.
constexpr int MAX_BONES = 512;

// A skinned vertex's bones, in a second vertex stream beside ModelVertex (shader locations 4/5 and 8/9): only skinned
// meshes have one, so a static mesh's vertices stay exactly ModelVertex. A weight of 0 marks an unused influence.
struct SkinInfluence {
    std::uint16_t Bones[MAX_BONE_INFLUENCE] = {};
    float Weights[MAX_BONE_INFLUENCE] = {};
};
static_assert(sizeof(SkinInfluence) == 48, "SkinInfluence is a GPU vertex stream: keep it packed");
