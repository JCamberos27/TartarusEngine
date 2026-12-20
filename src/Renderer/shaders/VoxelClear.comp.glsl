#version 460 core
// Live GI, phase 1: empties one region of one clipmap level (VoxelScene::ClearRegion), before it is voxelized again.
layout(local_size_x = 4, local_size_y = 4, local_size_z = 4) in;

#include "VoxelCommon.glsl"

layout(binding = 0, r32ui) uniform writeonly uimage3D uVoxAlbedo;
layout(binding = 1, r32ui) uniform writeonly uimage3D uVoxNormal;
layout(binding = 2, r32ui) uniform writeonly uimage3D uVoxCoverage;
layout(binding = 3, r32ui) uniform writeonly uimage3D uVoxEmissive;

uniform int uLevel;
uniform ivec4 uRegionMin;  // xyz: the region, in the level's absolute voxels
uniform ivec4 uRegionSize; // xyz

void main() {
    const ivec3 local = ivec3(gl_GlobalInvocationID);
    if (any(greaterThanEqual(local, uRegionSize.xyz))) return;
    const ivec3 texel = VoxTexel(uLevel, uRegionMin.xyz + local);
    imageStore(uVoxAlbedo, texel, uvec4(0u));
    imageStore(uVoxNormal, texel, uvec4(0u));
    imageStore(uVoxCoverage, texel, uvec4(0u));
    imageStore(uVoxEmissive, texel, uvec4(0u));
}
