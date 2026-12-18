#version 460 core
// Live GI, phase 1: the voxel scene seen from the camera (F7 "Voxels", VoxelScene::DrawDebug). A ray per pixel walks
// the clipmap voxel by voxel, always in the finest level that holds it, and stops at the first voxel opaque enough.
// Mode 0: its albedo, lit by a fixed light from above so the shapes read; 1: its normal; 2: its level (finest red,
// then yellow, green, cyan, blue...) over the albedo; 3: its coverage (white opaque, dark a thin leaf voxel);
// 4: the light it sends back out (phase 2, VoxelLight.comp.glsl), at the scene's exposure.
in vec2 vUV;
layout(location = 0) out vec4 FragColor;

#include "VoxelCommon.glsl"

layout(binding = 0, r32ui) uniform readonly uimage3D uVoxAlbedo;
layout(binding = 1, r32ui) uniform readonly uimage3D uVoxNormal;
layout(binding = 2, r32ui) uniform readonly uimage3D uVoxCoverage;
layout(binding = 4, rgba16f) uniform readonly image3D uVoxRadiance;
uniform float uExposure; // mode 4: 2^EV, as the tonemapper would

uniform mat4 uInvViewProj;
uniform vec3 uEye;
uniform int uMode;
uniform float uMinCoverage; // a voxel this opaque (0..1) stops the ray

const vec3 kLevelTint[8] = vec3[8](vec3(1.0, 0.25, 0.2), vec3(1.0, 0.85, 0.2), vec3(0.35, 1.0, 0.3),
                                   vec3(0.2, 0.9, 1.0), vec3(0.3, 0.4, 1.0), vec3(0.8, 0.3, 1.0),
                                   vec3(1.0, 0.4, 0.8), vec3(0.9, 0.9, 0.9));

void main() {
    const vec4 farH = uInvViewProj * vec4(vUV * 2.0 - 1.0, 1.0, 1.0);
    const vec3 dir = normalize(farH.xyz / farH.w - uEye);
    const vec3 invDir = 1.0 / max(abs(dir), vec3(1e-6)) * sign(dir + 1e-12);
    float t = 0.0;
    for (int i = 0; i < 1024; ++i) {
        const vec3 p = uEye + dir * t;
        const int level = VoxLevelOf(p, 0.0);
        if (level < 0) break; // left the outermost level
        const float vs = VoxSize(level);
        const ivec3 voxel = ivec3(floor(p / vs));
        const ivec3 texel = VoxTexel(level, voxel);
        const float coverage = float(imageLoad(uVoxCoverage, texel).r & 255u) / 255.0;
        if (coverage >= uMinCoverage && coverage > 0.0) {
            const vec3 albedo = unpackUnorm4x8(imageLoad(uVoxAlbedo, texel).r).rgb;
            const vec3 normalRaw = unpackUnorm4x8(imageLoad(uVoxNormal, texel).r).rgb * 2.0 - 1.0;
            const float nl = length(normalRaw);
            const vec3 normal = nl > 1e-3 ? normalRaw / nl : -dir;
            vec3 c;
            // Normals and coverage are display values: to linear, so the tonemapper's sRGB step gives them back as is.
            if (uMode == 1) c = pow(normal * 0.5 + 0.5, vec3(2.2));
            else if (uMode == 3) c = vec3(pow(coverage, 2.2));
            else if (uMode == 4) {
                const vec3 r = imageLoad(uVoxRadiance, texel).rgb * uExposure;
                c = r / (1.0 + r); // Reinhard: the voxel view skips the tone curve (linear out, sRGB on the way)
            }
            else {
                const float lit = 0.35 + 0.65 * max(dot(normal, normalize(vec3(0.35, 1.0, 0.25))), 0.0);
                c = albedo * lit;
                if (uMode == 2) c = mix(c, kLevelTint[level], 0.45);
            }
            FragColor = vec4(c, 1.0);
            return;
        }
        // On to the voxel's far side, along whichever axis the ray leaves it first.
        const vec3 next = (vec3(voxel) + step(vec3(0.0), dir)) * vs;
        const vec3 tAxis = (next - p) * invDir;
        t += max(min(tAxis.x, min(tAxis.y, tAxis.z)), 0.0) + vs * 1e-3;
    }
    FragColor = vec4(0.05, 0.06, 0.08, 1.0); // nothing hit: a dark backdrop
}
