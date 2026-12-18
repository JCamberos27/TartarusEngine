#pragma once
#include <cstdint>
#include <vector>
#include <glm/glm.hpp>

// GPU-side scene light list for the lighting overhaul.
//
// Replaces the old per-frame string-built uniform arrays (uPointLightPos[i], uLightDir, ...)
// with one std430 SSBO bound at binding = 0:
//
//   layout(std430, binding = 0) readonly buffer LightBuffer {
//       uint  uLightCount;
//       uint  uDirectionalCount; // + 8 bytes implicit pad
//       Light uLights[];         // starts at byte 16
//   };
//
// Every light kind (directional / point / spot) lives in the same array; the shader branches on
// the type packed into PositionType.w. This is the shape the clustered-forward cull pass will
// consume later, so nothing about the storage changes when that lands.
//
// Directional lights are kept packed at the FRONT of the array (AddDirectional inserts rather
// than appends), and uDirectionalCount says how many - so the directional-light shading pass can
// loop `for (i < uDirectionalCount)` instead of scanning every light in the buffer and skipping
// non-directional ones by type (#188).
class LightBuffer {
public:
    // Forward path cap. Raised once clustered culling is in; 256 * 176B = 44 KB, trivial.
    static constexpr int kMaxLights = 256;

    enum class Type : int { Directional = 0, Point = 1, Spot = 2 };

    LightBuffer() = default;
    ~LightBuffer();
    LightBuffer(const LightBuffer&) = delete;
    LightBuffer& operator=(const LightBuffer&) = delete;

    void Clear() { m_Lights.clear(); m_DirectionalCount = 0; m_Overflowed = false; }

    // `colorLinear` is the light's colour, `intensity` its scalar strength — stored pre-multiplied,
    // matching what the old shader received. Drops lights past kMaxLights rather than crashing or
    // corrupting the buffer — but that drop is no longer silent: it flips m_Overflowed so the
    // caller can warn (#204).
    // `sampleSunShadow`: this is the directional light the cascaded shadow map was rendered for
    // (#102 — only that one samples it; any other directional is unshadowed).
    // `excludedLayers` (#203): bit N set = objects on layer N don't receive this light (the
    // complement of the light's Culling Mask; 0 = lights everything, so defaults stay correct).
    // `volumetric`: the light's Volumetric Intensity, a multiplier on what it scatters into the
    // volumetric fog (VolumetricFog.h; 0 = none).
    void AddDirectional(const glm::vec3& dirWorld, const glm::vec3& colorLinear, float intensity,
                        bool sampleSunShadow = true, std::uint32_t excludedLayers = 0, float volumetric = 1.0f);
    void AddPoint(const glm::vec3& posWorld, const glm::vec3& colorLinear, float intensity, float range,
                  int shadowSlot = -1, std::uint32_t excludedLayers = 0, float volumetric = 1.0f);
    void AddSpot(const glm::vec3& posWorld, const glm::vec3& dirWorld, const glm::vec3& colorLinear,
                 float intensity, float range, float cosOuter, float cosInner, int shadowSlot = -1,
                 std::uint32_t excludedLayers = 0, float volumetric = 1.0f);

    // Keeps the light just added (a point or spot) inside an oriented box: `axes` its unit axes (world), `centre` and
    // `half` its centre and half extents (world metres), fading to nothing over `fade` metres inside each face. The
    // cluster cull skips froxels outside the box; the shaders end the light at its faces (walls, floors, ceilings).
    // `fadeNeg` / `fadePos`: per-face fades for the -/+ faces along each axis (< 0 = `fade`).
    void BoundLast(const glm::mat3& axes, const glm::vec3& centre, const glm::vec3& half, float fade,
                   const glm::vec3& fadeNeg = glm::vec3(-1.0f), const glm::vec3& fadePos = glm::vec3(-1.0f));
    // The bounds weight at box coordinate q (the point projected on the box axes, centre at 0): the CPU mirror of
    // LightBuffer.glsl LightBoxFade. 1 well inside, 0 at and past a face, linear over that face's own fade.
    static float BoxWeight(const glm::vec3& q, const glm::vec3& half, const glm::vec3& fadeNeg, const glm::vec3& fadePos);
    // The world bounds of a box given as BoundLast's rows (q = A p + w): its centre and axis-aligned half extents,
    // right for non-orthogonal axes too (a sheared parent). False when the axes are degenerate. The CPU mirror of
    // ClusterCull.comp.glsl's light box.
    static bool BoxWorldBounds(const glm::vec4& rowX, const glm::vec4& rowY, const glm::vec4& rowZ, const glm::vec3& half,
                               glm::vec3& centre, glm::vec3& extent);
    // The box rows BoundLast stored on the last light, for tests.
    void BoxRowsOfLast(glm::vec4& x, glm::vec4& y, glm::vec4& z) const {
        if (m_Lights.empty()) return;
        x = m_Lights.back().BoxX, y = m_Lights.back().BoxY, z = m_Lights.back().BoxZ;
    }
    // The per-face fades BoundLast stored on the last light (+faces when `pos`), for tests.
    glm::vec3 FaceFadeOfLast(bool pos) const {
        return m_Lights.empty() ? glm::vec3(0.0f) : glm::vec3(pos ? m_Lights.back().BoxFadePos : m_Lights.back().BoxFadeNeg);
    }

    // Gives the light just added (a point or spot) a measured IES profile (LightProfiles): `layer` its row in the
    // profile texture, `aim` its nadir (world, the spot's aim; a point gets one here), `c0` its C0 axis (world,
    // made perpendicular to the aim), `sourceRadius` metres, the near-field softening of its inverse square.
    void ProfileLast(int layer, const glm::vec3& aim, const glm::vec3& c0, float sourceRadius);
    // The Profile vec4 and source radius^2 ProfileLast stored on the last light, for tests.
    glm::vec4 ProfileOfLast() const { return m_Lights.empty() ? glm::vec4(0.0f) : m_Lights.back().Profile; }
    float SourceRadius2OfLast() const { return m_Lights.empty() ? 0.0f : m_Lights.back().BoxFadePos.w; }
    glm::vec3 AimOfLast() const { return m_Lights.empty() ? glm::vec3(0.0f) : glm::vec3(m_Lights.back().DirCutoff); }

    // Orders the point/spot lights nearest-first (by the gap from `eye` to each light's range sphere), so a froxel
    // over the cluster cull's per-cluster cap (ClusterCull.comp.glsl MAX_PER_CLUSTER) keeps the near lights and
    // drops far ones. Directionals stay packed at the front. Insertion sort: no allocation, and the order barely
    // changes frame to frame.
    void SortLocalNearestFirst(const glm::vec3& eye);

    // (Lazily creates the SSBO on first call.) Uploads the current list.
    void Upload();
    // glBindBufferBase(GL_SHADER_STORAGE_BUFFER, binding, ...), and the IES profile texture the lights read
    // (LightProfiles::Bind). Bind after Upload(), before draws.
    void Bind(unsigned int binding = 0) const;

    int Count() const { return (int)m_Lights.size(); }
    int DirectionalCount() const { return m_DirectionalCount; } // packed at the front (#188)

    // True if an Add* call this frame (since the last Clear()) was refused because the buffer was
    // already at kMaxLights (#204). Also settable by a caller that stops enumerating scene lights
    // itself once the buffer reports full, so entities it never got to are still counted as a drop.
    bool Overflowed() const { return m_Overflowed; }
    void MarkOverflowed() { m_Overflowed = true; }

    // Allocates the light SSBO now (load-time warm-up).
    void WarmUp() { EnsureCreated(); }

    // Distant-light fade (night streets: ~100 lamps). A point/spot light far away still costs every fragment in
    // the froxels its range sphere touches - and a far froxel is a big one - while what it lights is a few pixels.
    // So a light fades out by its range sphere's projected radius, in pixels at a 1080p reference height (the same
    // fade at any resolution): full strength above kFadeFullPx, a smooth fall to nothing at kFadeGonePx, where it
    // leaves the buffer. Its lit pool is a fraction of its range, so at kFadeFullPx the pool is a few pixels wide.
    // `tanHalfFovY`: the camera's tan(vertical FOV / 2). Returns 1 inside the sphere, 0..1 outside.
    static constexpr float kFadeFullPx = 24.0f;
    static constexpr float kFadeGonePx = 10.0f;
    static float DistanceFade(float range, float dist, float tanHalfFovY) {
        if (dist <= range || range <= 0.0f) return 1.0f;
        const float px = range / dist * (540.0f / (tanHalfFovY > 1e-3f ? tanHalfFovY : 1e-3f));
        float t = (px - kFadeGonePx) / (kFadeFullPx - kFadeGonePx);
        t = t < 0.0f ? 0.0f : t > 1.0f ? 1.0f : t;
        return t * t * (3.0f - 2.0f * t);
    }

private:
    struct GpuLight {
        glm::vec4 PositionType; // xyz = world pos (point/spot); w = Type
        glm::vec4 ColorRange;   // rgb = colour * intensity; a = range (metres; unused for directional)
        glm::vec4 DirCutoff;    // xyz = normalized aim dir (spot/directional); w = spot outer-cone cos (-1 = none)
        glm::vec4 Params;       // x = spot inner-cone cos; y = shadow slot (-1 none, set later);
                                // z = excluded-layer bits (#203, reinterpreted as uint);
                                // w = volumetric fog multiplier (VolumetricFog)
        glm::vec4 BoxX, BoxY, BoxZ; // light bounds: rows world -> box (xyz = unit axis, w = -dot(axis, centre))
        glm::vec4 BoxHalf;          // xyz = half extents; w = fade metres (< 0: unbounded)
        glm::vec4 BoxFadeNeg;       // xyz = fade metres at the -x/-y/-z faces (BoundLast; unbounded: unused)
        glm::vec4 BoxFadePos;       // xyz = fade metres at the +x/+y/+z faces; w = source radius^2 (falloff 1/(d^2+r^2))
        glm::vec4 Profile;          // xyz = IES C0 axis (world, unit); w = LightProfiles layer (-1 = none)
    };
    static_assert(sizeof(GpuLight) == 11 * 16, "GpuLight must match LightTypes.glsl's Light (std430)");

    std::vector<GpuLight> m_Lights;
    int m_DirectionalCount = 0; // how many of m_Lights' front entries are directional (#188)
    bool m_Overflowed = false; // set when an Add* was dropped for being past kMaxLights (#204)
    std::vector<std::pair<float, std::uint32_t>> m_SortKeys; // SortLocalNearestFirst's scratch
    std::vector<GpuLight> m_SortScratch;
    unsigned int m_Ssbo = 0;

    void EnsureCreated();
    static GpuLight Pack(const glm::vec4& positionType, const glm::vec4& colorRange, const glm::vec4& dirCutoff,
                         float paramX, float paramY, std::uint32_t excludedLayers, float volumetric);
};
