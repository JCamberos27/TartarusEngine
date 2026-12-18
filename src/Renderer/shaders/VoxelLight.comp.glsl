#version 460 core
// Live GI, phase 2: lights the voxel scene (VoxelScene::Light). Every voxel with a surface gets the radiance it sends
// back out, as a Lambertian surface of its albedo: albedo / pi x the light arriving from the scene's lights (the
// shading model's falloff, IES profile or spot cone and light bounds, LightBuffer.glsl), each one's visibility traced
// through the voxels themselves, plus what it emits. That is what a GI probe's ray sees when it hits the voxel.
//
// Shadows are traced, not read from the shadow maps: those follow the camera (the sun's cascades, the nearest local
// lights' slots), and voxels behind the camera or past the cascades would otherwise be lit through walls. A ray walks
// from just off the surface toward the light, in the finest level that holds each step, a step a voxel long, and
// lets through what each voxel's coverage doesn't stop.
//
// Amortized: a frame lights 1 in uPhaseCount voxels of a level (a fixed checkerboard of 2x2x2 phases), so a level is
// relit in full every uPhaseCount frames. Each level loops over only the lights that reach it (VoxelLightCull).
layout(local_size_x = 4, local_size_y = 4, local_size_z = 4) in;

#include "VoxelCommon.glsl"
#include "LightBuffer.glsl"
#include "GIVolumes.glsl"

layout(binding = 0, r32ui) uniform readonly uimage3D uVoxAlbedo;
layout(binding = 1, r32ui) uniform readonly uimage3D uVoxNormal;
layout(binding = 2, r32ui) uniform readonly uimage3D uVoxCoverage;
layout(binding = 3, r32ui) uniform readonly uimage3D uVoxEmissive;
layout(binding = 4, rgba16f) uniform writeonly image3D uVoxRadiance;

uniform int uLevel;
const int kMaxLevelLights = 256; // VoxelLightCull.comp.glsl
layout(std430, binding = 46) readonly buffer VoxLevelLights {
    uint uLevelLightCount[8];
    uint uLevelLights[];
};
uniform int uPhase;       // which of the uPhaseCount voxels in each 2x2x2 block this frame lights
uniform int uPhaseCount;  // 1 (every voxel), 2, 4 or 8
uniform float uEmissiveScale;
uniform int uMaxShadowSteps;
uniform float uBounceScale; // > 0: add the live probes' light at the voxel x its albedo (more bounces, phase 3)

const float PI = 3.14159265359;

// How much of the light leaving p toward `dir` gets `maxDist` metres without a voxel stopping it.
float TraceVisibility(vec3 p, vec3 dir, float maxDist, float startVoxel) {
    float vis = 1.0;
    float t = startVoxel;
    for (int i = 0; i < uMaxShadowSteps && t < maxDist; ++i) {
        const vec3 q = p + dir * t;
        const int level = VoxLevelOf(q, 0.0);
        if (level < 0) break; // left the clipmap: open sky as far as the voxels know
        const float vs = VoxSize(level);
        const float c = float(imageLoad(uVoxCoverage, VoxTexel(level, ivec3(floor(q / vs)))).r & 255u) / 255.0;
        vis *= 1.0 - c;
        if (vis < 0.02) return 0.0;
        t += vs;
    }
    return vis;
}

void main() {
    const ivec3 local = ivec3(gl_GlobalInvocationID);
    if (any(greaterThanEqual(local, ivec3(uVoxRes)))) return;
    // The world voxel at this texel: the level's origin plus the texel's offset from it, wrapped.
    const ivec3 origin = uVoxOrigin[uLevel].xyz;
    const ivec3 voxel = origin + VoxWrap(local - origin);
    const ivec3 parity = voxel & 1;
    if (uPhaseCount > 1 && ((parity.x + 2 * parity.y + 4 * parity.z) % uPhaseCount) != uPhase) return;

    const ivec3 texel = VoxTexel(uLevel, voxel);
    const float coverage = float(imageLoad(uVoxCoverage, texel).r & 255u) / 255.0;
    if (coverage <= 0.0) {
        imageStore(uVoxRadiance, texel, vec4(0.0));
        return;
    }
    const vec3 albedo = unpackUnorm4x8(imageLoad(uVoxAlbedo, texel).r).rgb;
    const vec3 nRaw = unpackUnorm4x8(imageLoad(uVoxNormal, texel).r).rgb * 2.0 - 1.0;
    const float nLen = length(nRaw);
    // Normals that cancelled out (both faces of a thin wall, a leaf cluster): lit from every side, half as much.
    const bool twoSided = nLen < 0.35;
    const vec3 n = twoSided ? vec3(0.0, 1.0, 0.0) : nRaw / nLen;
    const float vs = VoxSize(uLevel);
    const vec3 centre = (vec3(voxel) + 0.5) * vs;
    // Shadow rays start a voxel and a half off the surface, so the voxel itself and its neighbours on the same
    // surface don't shadow it.
    const vec3 p = centre + (twoSided ? vec3(0.0) : n * vs * 0.75);

    vec3 irradiance = vec3(0.0);
    const uint count = min(uLevelLightCount[uLevel], uint(kMaxLevelLights));
    for (uint k = 0u; k < count; ++k) {
        const uint i = uLevelLights[uLevel * kMaxLevelLights + int(k)];
        const Light lt = uLights[i];
        vec3 L;
        float atten;
        float maxDist;
        if (i < uDirectionalCount) {
            L = normalize(-lt.DirCutoff.xyz);
            atten = 1.0;
            maxDist = 1e9;
        } else {
            const vec3 toLight = lt.PositionType.xyz - centre;
            const float dist2 = dot(toLight, toLight);
            const float range = lt.ColorRange.a;
            if (dist2 > range * range) continue;
            const float dist = sqrt(dist2);
            L = toLight / max(dist, 1e-4);
            atten = LightDistanceAtten(i, dist) * LightBoxFade(i, centre);
            if (atten <= 0.0) continue;
            atten *= LightShapeAtten(i, L);
            maxDist = max(dist - vs, 0.0);
        }
        const float nl = twoSided ? 0.5 : dot(n, L);
        if (nl <= 0.0 || atten <= 0.0) continue;
        const vec3 e = lt.ColorRange.rgb * (atten * nl);
        if (max(e.r, max(e.g, e.b)) < 1e-4) continue;
        irradiance += e * TraceVisibility(p, L, maxDist, vs);
    }

    vec3 radiance = albedo * (1.0 / PI) * irradiance;
    if (uBounceScale > 0.0) {
        // The probes hold E / pi: x albedo is the light this voxel sends back out of what reached it indirectly.
        float fade, replaceSky;
        const vec3 gi = SampleGI(centre, twoSided ? vec3(0.0, 1.0, 0.0) : n, fade, replaceSky);
        radiance += albedo * gi * uBounceScale;
    }
    const vec3 em = unpackUnorm4x8(imageLoad(uVoxEmissive, texel).r).rgb;
    radiance += em / max(vec3(1.0) - em, vec3(1.0 / 255.0)) * uEmissiveScale;
    imageStore(uVoxRadiance, texel, vec4(radiance, coverage));
}
