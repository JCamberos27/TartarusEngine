#pragma once
#include <glm/glm.hpp>

struct ModelVertex {
    glm::vec3 Position{0.0f};
    glm::vec3 Normal{0.0f};
    glm::vec2 UV{0.0f};
    glm::vec3 Tangent{0.0f};
    float TangentSign = 1.0f; // +1/-1: handedness, needed to get bitangent right on mirrored UV islands
    glm::vec4 Color{1.0f}; // #113 — vertex colour (shader location 7); white when the mesh has none
};
