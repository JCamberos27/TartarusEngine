#pragma once
// HoloSight.frag.glsl's reticle maths, restated in C++ for the unit tests (and anything that needs to know where a
// holographic sight's reticle lands without a GPU). Keep the two in step.
#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>

namespace HoloSightMath {

constexpr float kMoaPerRadian = 3437.74677f; // 60 * 180 / pi

// The eye ray and the sight line as the screen shows them: a view-model draw is the world projection stretched about
// the view axis by `stretch` (tan(worldFov/2) / tan(viewModelFov/2)); 1 for anything drawn at the world's FOV.
// Both are view-space vectors (the eye at the origin).
inline glm::vec3 Seen(glm::vec3 viewSpace, float stretch) {
    return glm::vec3(viewSpace.x * stretch, viewSpace.y * stretch, viewSpace.z);
}

// The angular offset (MOA, on the reticle's tangent plane) of the view direction `d` from the sight line `a`. Only
// meaningful while `d` points along `a` (Along > 0).
struct Offset {
    glm::vec2 T{0.0f};  // the offset, in a smooth frame about the sight line
    float Along = 0.0f; // cos of the angle between them
    float Moa() const { return glm::length(T); }
};
inline Offset AngularOffset(glm::vec3 d, glm::vec3 a) {
    d = glm::normalize(d);
    a = glm::normalize(a);
    const glm::vec3 ref = std::abs(a.y) < 0.9f ? glm::vec3(0.0f, 1.0f, 0.0f) : glm::vec3(1.0f, 0.0f, 0.0f);
    const glm::vec3 right = glm::normalize(glm::cross(ref, a));
    const glm::vec3 up = glm::cross(a, right);
    Offset o;
    o.Along = glm::dot(d, a);
    o.T = glm::vec2(glm::dot(d, right), glm::dot(d, up)) / std::max(o.Along, 1e-4f) * kMoaPerRadian;
    return o;
}

// Reticle lines filtered to the pixel (see the shader): box-filtered from about a pixel wide, an energy-matched soft
// footprint (sigma >= kMinSigma pixels) below that, so a moving sub-pixel dot keeps its light wherever it lands.
constexpr float kMinSigma = 0.6f;
constexpr float kDiscEdge = 0.75f; // the dot's smooth edge, pixels either side of its rim
inline float SmoothStep(float e0, float e1, float x) {
    const float t = std::clamp((x - e0) / (e1 - e0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}
inline float LineCoverage(float dist, float halfWidth, float px) {
    const float h = halfWidth / px, x = dist / px;
    const float box = std::clamp(h + 0.5f - std::abs(x), 0.0f, 1.0f);
    const float sigma = std::max(kMinSigma, 0.577f * h);
    const float soft = (2.0f * h) / (2.50662827f * sigma) * std::exp(-0.5f * x * x / (sigma * sigma));
    return soft + (box - soft) * SmoothStep(0.5f, 1.0f, h);
}
inline float DotCoverage(float r, float radius, float px) {
    const float R = radius / px, x = r / px;
    const float rim = std::sqrt(std::max(R * R - 0.2f * kDiscEdge * kDiscEdge, 0.0f));
    const float disc = 1.0f - SmoothStep(rim - kDiscEdge, rim + kDiscEdge, x);
    const float sigma = std::max(kMinSigma, 0.5f * R);
    const float soft = (R * R) / (2.0f * sigma * sigma) * std::exp(-0.5f * x * x / (sigma * sigma));
    return soft + (disc - soft) * SmoothStep(0.75f, 1.5f, R);
}

struct Reticle {
    float RingDiameterMoa = 68.0f;
    float RingWidthMoa = 1.0f;
    float DotDiameterMoa = 1.0f;
};
// The reticle's light per pixel at brightness 1 (before glow), `offsetMoa` from the sight line, a pixel `px` MOA wide.
inline float Coverage(const Reticle& r, float offsetMoa, float px) {
    return std::max(LineCoverage(offsetMoa - 0.5f * r.RingDiameterMoa, 0.5f * r.RingWidthMoa, px),
                    DotCoverage(offsetMoa, 0.5f * r.DotDiameterMoa, px));
}

} // namespace HoloSightMath
