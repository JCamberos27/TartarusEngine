#pragma once
// Helpers the FirstPersonWeapon parts share (FirstPersonWeapon*.cpp only).
#include "Components.h"
#include "Core/Paths.h"
#include "Core/StringId.h"
#include "FirstPersonWeapon.h"
#include "World.h"

#include <entt/entt.hpp>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtx/quaternion.hpp>

#include <algorithm>
#include <filesystem>
#include <string>
#include <vector>

namespace FpwDetail {
inline constexpr float kShotLineSeconds = 1.5f;

// The action ids the rig itself knows (the weapon's own actions are looked up by their StringId).
inline constexpr StringId kFire = "fire", kDraw = "draw", kHolster = "holster";

inline float Smooth01(float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

inline void BlendPose(std::vector<LocalTRS>& a, const std::vector<LocalTRS>& b, float w) {
    const size_t n = std::min(a.size(), b.size());
    for (size_t i = 0; i < n; ++i) {
        a[i].T = glm::mix(a[i].T, b[i].T, w);
        a[i].R = glm::slerp(a[i].R, b[i].R, w);
        a[i].S = glm::mix(a[i].S, b[i].S, w);
    }
}

inline glm::mat4 Rigid(const glm::vec3& t, const glm::quat& r) {
    glm::mat4 m = glm::mat4_cast(r);
    m[3] = glm::vec4(t, 1.0f);
    return m;
}

inline glm::quat RotationOf(const glm::mat4& m) {
    return glm::normalize(glm::quat_cast(glm::mat3(glm::normalize(glm::vec3(m[0])), glm::normalize(glm::vec3(m[1])),
                                                   glm::normalize(glm::vec3(m[2])))));
}

// A node's model transform in a local pose (its chain only).
inline glm::mat4 ModelOf(const std::vector<LocalTRS>& pose, const std::vector<int>& parents, int i) {
    glm::mat4 m(1.0f);
    for (; i >= 0; i = parents[(size_t)i]) m = pose[(size_t)i].ToMatrix() * m;
    return m;
}

inline glm::mat4 BlendRigidMat(const glm::mat4& a, const glm::mat4& b, float w) {
    return Rigid(glm::mix(glm::vec3(a[3]), glm::vec3(b[3]), w), glm::slerp(RotationOf(a), RotationOf(b), w));
}

inline bool FileOnDisk(const std::string& rel) {
    std::error_code ec;
    return std::filesystem::is_regular_file(ProjectPaths::Resolve(rel), ec);
}

inline void SetShown(World& world, entt::entity e, bool shown) {
    if (!world.Registry.valid(e)) return;
    if (shown) world.Registry.remove<DeactivatedTag>(e);
    else world.Registry.emplace_or_replace<DeactivatedTag>(e);
}
} // namespace FpwDetail
