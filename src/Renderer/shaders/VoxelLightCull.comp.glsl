#version 460 core
// Live GI, phase 2: which lights can reach each clipmap level (VoxelScene::LightVoxels), so VoxelLight.comp.glsl's
// voxels loop over a level's few lights instead of every light in the scene. A thread per light: a directional light
// reaches every level, a point or spot light the levels its range sphere touches.
layout(local_size_x = 64) in;

#include "VoxelCommon.glsl"
#include "LightBuffer.glsl"

const int kMaxLevelLights = 256; // VoxelScene::kMaxLevelLights
layout(std430, binding = 46) buffer VoxLevelLights {
    uint uLevelLightCount[8];
    uint uLevelLights[]; // level l's lights at [l * kMaxLevelLights, ...)
};
// Per light: where VoxelLight's shadow rays aim (xyz) and whether they are traced at all (w 1). Once a light here
// instead of once a light per voxel.
layout(std430, binding = 47) writeonly buffer VoxLightTargets { vec4 uShadowTargets[]; };
layout(binding = 1, r32ui) uniform readonly uimage3D uVoxNormal;
layout(binding = 2, r32ui) uniform readonly uimage3D uVoxCoverage;

// A downlight 5 cm under the ceiling sits inside the ceiling's voxels, and every shadow ray to it from across the room
// ran through that solid layer the last stretch: the room went dark exactly where its lights are. The target is pushed
// out of a covered voxel along that voxel's normal (down from a ceiling, out from a wall), a voxel and a quarter, so
// the ray ends in the open air under the fitting.
vec3 ShadowTarget(vec3 lightPos) {
    float unused;
    const int level = VoxLevelStable(lightPos, unused); // the level the shadow rays read there (VoxelLight)
    if (level < 0) return lightPos;
    const float lvs = VoxSize(level);
    const ivec3 t = VoxTexel(level, ivec3(floor(lightPos / lvs)));
    if ((imageLoad(uVoxCoverage, t).r & 255u) == 0u) return lightPos;
    const vec3 nRaw = unpackUnorm4x8(imageLoad(uVoxNormal, t).r).rgb * 2.0 - 1.0;
    const float nLen = length(nRaw);
    const vec3 n = nLen > 0.35 ? nRaw / nLen : vec3(0.0, -1.0, 0.0);
    return lightPos + n * lvs * 1.25;
}

void main() {
    const uint i = gl_GlobalInvocationID.x;
    if (i >= uLightCount) return;
    // Shadowed in the voxels: the sun and moon, and every point or spot light set to cast shadows, whether or not it
    // holds a shadow map this frame (Params.y >= 0, or -2 for one that wants a map but is past the slots: LightGather).
    // Going by the slot alone, the light walking in and out of the nearest few changed the GI as the camera moved.
    // A light that casts no shadow lights its range unshadowed, as on screen and in the bake.
    const float slot = uLights[i].Params.y;
    const bool shadowed = i < uDirectionalCount || slot > -0.5 || slot < -1.5;
    uShadowTargets[i] = vec4(i < uDirectionalCount ? vec3(0.0) : ShadowTarget(uLights[i].PositionType.xyz),
                             shadowed ? 1.0 : 0.0);
    // A light that is off (its circuit switched off, colour or intensity 0) lights nothing: no level shades it.
    if (max(uLights[i].ColorRange.r, max(uLights[i].ColorRange.g, uLights[i].ColorRange.b)) <= 0.0) return;
    for (int l = 0; l < uVoxLevels; ++l) {
        if (i >= uDirectionalCount) {
            const float vs = VoxSize(l);
            const vec3 lo = vec3(uVoxOrigin[l].xyz) * vs, hi = vec3(uVoxOrigin[l].xyz + ivec3(uVoxRes)) * vs;
            const vec3 p = uLights[i].PositionType.xyz;
            const float r = uLights[i].ColorRange.a;
            const vec3 d = p - clamp(p, lo, hi);
            if (dot(d, d) > r * r) continue;
        }
        const uint at = atomicAdd(uLevelLightCount[l], 1u);
        if (at < uint(kMaxLevelLights)) uLevelLights[l * kMaxLevelLights + int(at)] = i;
    }
}
