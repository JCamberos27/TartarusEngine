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

void main() {
    const uint i = gl_GlobalInvocationID.x;
    if (i >= uLightCount) return;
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
