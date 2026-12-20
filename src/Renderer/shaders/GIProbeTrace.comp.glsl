#version 460 core
// Live GI, phase 3: the GI Volumes' probes, traced live through the lit voxels (VoxelScene::UpdateProbes) and written
// into the same atlas bricks the bake fills (GIVolumes.glsl), so every shader that reads baked GI reads live GI.
//
// One work group per probe, one ray per thread: 64 directions spread evenly over the sphere (a spherical Fibonacci
// set, turned by a random rotation each frame), each marched front to back through the voxel radiance (VoxelLight)
// in the finest level that holds the point, a step a voxel long, so the walk gets coarser - a cone - with distance.
// A ray that leaves the clipmap sees the sky (the IBL irradiance cube, as the bake's Outside sees it). A voxel whose
// surface faces away from the ray is passed through: a probe in or just behind a wall would otherwise see the
// wall's back and go black, and pull the room's light down with it.
//
// The 64 radiance samples project to L1 SH convolved with the cosine lobe, in GIData.h's units (E / pi): with
// uniform directions the DC term is the mean radiance and the linear band 2 x the mean of radiance x direction. The
// result is blended into the brick's texels with the old value (hysteresis), faster where the light changed a lot.
layout(local_size_x = 64) in;

#include "VoxelCommon.glsl"

layout(binding = 2, r32ui) uniform readonly uimage3D uVoxCoverage;
layout(binding = 1, r32ui) uniform readonly uimage3D uVoxNormal;
layout(binding = 4, rgba16f) uniform readonly image3D uVoxRadiance;
layout(binding = 6, rgba16f) uniform readonly image3D uVoxRadianceNeg; // a thin wall's - side (VoxFaceAxis)
layout(binding = 5, rgba16f) uniform image3D uGIAtlasImage;   // the GI Volumes' atlas (GIVolumes::Atlas)
layout(binding = 11) uniform samplerCube uSkyIrradiance;       // IblProbe::IrradianceMap

struct LiveProbe {
    vec4 Position; // xyz: world; w: 1 the first trace (no history), 2 the first near trace after far ones, 3 the next, 0 else
    ivec4 Texel;   // xyz: the probe's R texel in the atlas; w: the brick's z depth (the G and B slabs follow at +w, +2w)
    vec4 Inward;   // xyz: a face probe's way into its box (unit, world), zero inside; w: the most it may be moved, metres
};
layout(std430, binding = 45) readonly buffer LiveProbes { LiveProbe uProbes[]; };

uniform int uProbeBase;
uniform mat4 uRayRotation; // a rotation (upper 3x3)
uniform float uSkyScale;      // world.Render.SkyAmbientIntensity (0 = no IBL)
uniform float uHysteresis;    // the old value's weight, 0..1
uniform int uMaxSteps;

const float PI = 3.14159265359;
const int kRays = 64;

shared vec3 sRadiance[kRays];
shared vec3 sDir[kRays];

vec3 FibonacciDir(int i) {
    const float golden = 2.39996322972865332; // pi (3 - sqrt 5)
    const float z = 1.0 - (2.0 * float(i) + 1.0) / float(kRays);
    const float r = sqrt(max(1.0 - z * z, 0.0));
    const float phi = float(i) * golden;
    return vec3(r * cos(phi), r * sin(phi), z);
}

// What the ray meets in one voxel of `level` at q: rgb its light x coverage, a how much it stops the ray.
vec4 VoxelHit(int level, vec3 q, vec3 dir) {
    const float vs = VoxSize(level);
    const ivec3 texel = VoxTexel(level, ivec3(floor(q / vs)));
    const uint covWord = imageLoad(uVoxCoverage, texel).r;
    const float coverage = float(covWord & 255u) / 255.0;
    if (coverage <= 0.0) return vec4(0.0);
    const int wallAxis = VoxFaceAxis(covWord);
    if (wallAxis >= 0) {
        // A thin wall: solid from both sides, showing the ray the side that faces it (VoxelLight lit each alone).
        const vec3 side = dir[wallAxis] < 0.0 ? imageLoad(uVoxRadiance, texel).rgb : imageLoad(uVoxRadianceNeg, texel).rgb;
        return vec4(coverage * side, coverage);
    }
    const vec3 nRaw = unpackUnorm4x8(imageLoad(uVoxNormal, texel).r).rgb * 2.0 - 1.0;
    // A back face (its normal along the ray): passed through, see above. A voxel whose normals cancelled (both
    // faces of a thin wall in one voxel) is solid from both sides: passing it would leak the next room in.
    const float nLen = length(nRaw);
    if (nLen < 0.35 || dot(nRaw, dir) < 0.25 * nLen) return vec4(coverage * imageLoad(uVoxRadiance, texel).rgb, coverage);
    return vec4(0.0);
}

vec3 TraceRadiance(vec3 origin, vec3 dir) {
    vec3 sum = vec3(0.0);
    float transmit = 1.0;
    float t = 0.5 * uVoxBase;
    for (int i = 0; i < uMaxSteps; ++i) {
        const vec3 q = origin + dir * t;
        float coarser;
        const int level = VoxLevelStable(q, coarser);
        if (level < 0) {
            sum += transmit * textureLod(uSkyIrradiance, dir, 0.0).rgb * uSkyScale;
            return sum;
        }
        vec4 hit = VoxelHit(level, q, dir);
        if (coarser > 0.0) hit = mix(hit, VoxelHit(level + 1, q, dir), coarser);
        if (hit.a > 0.0) {
            sum += transmit * hit.rgb;
            transmit *= 1.0 - hit.a;
            if (transmit < 0.02) return sum;
        }
        t += VoxSize(level);
    }
    return sum; // ran out of steps inside the clipmap: what was found (no sky)
}

// A probe in a covered voxel traces only that voxel: a face probe still in its wall slab (the box faces sit a few cm
// in the walls and the 0.1 m nudge often stays in the wall's 0.2 m voxel) sees the wall in every direction, and a
// thin wall's far side on half of them. Small rooms are mostly face probes, so they went dark (the closet black).
// Step it out a voxel at a time: a face probe into its box (the room), a probe in furniture along the voxel's normal.
// An interior probe in a thin wall has no side to choose and stays (the baker's FillInvalid case).
vec3 Relocate(vec3 p, vec3 inward, float maxMove) {
    float moved = 0.0;
    for (int k = 0; k < 4; ++k) {
        float unused;
        const int level = VoxLevelStable(p, unused);
        if (level < 0) return p;
        const float vs = VoxSize(level);
        const ivec3 texel = VoxTexel(level, ivec3(floor(p / vs)));
        const uint covWord = imageLoad(uVoxCoverage, texel).r;
        if ((covWord & 255u) == 0u) return p;
        vec3 d = inward;
        if (dot(d, d) < 0.5) {
            if (VoxFaceAxis(covWord) >= 0) return p;
            const vec3 n = unpackUnorm4x8(imageLoad(uVoxNormal, texel).r).rgb * 2.0 - 1.0;
            if (length(n) < 0.35) return p;
            d = normalize(n);
        }
        const float stepLen = min(vs, maxMove - moved);
        if (stepLen <= 1e-3) return p;
        p += d * stepLen;
        moved += stepLen;
    }
    return p;
}

void main() {
    const LiveProbe probe = uProbes[uProbeBase + int(gl_WorkGroupID.x)];
    const int ray = int(gl_LocalInvocationID.x);
    const vec3 dir = normalize(mat3(uRayRotation) * FibonacciDir(ray));
    sDir[ray] = dir;
    sRadiance[ray] = TraceRadiance(Relocate(probe.Position.xyz, probe.Inward.xyz, probe.Inward.w), dir);
    barrier();
    if (ray >= 3) return;

    // Thread c (0, 1, 2) projects colour channel c.
    vec4 sh = vec4(0.0);
    float sumSq = 0.0;
    for (int i = 0; i < kRays; ++i) {
        const float L = sRadiance[i][ray];
        sh += vec4(L, 2.0 * L * sDir[i]);
        sumSq += L * L;
    }
    sh *= 1.0 / float(kRays);
    // This trace's own noise: the standard error of the 64 rays' mean.
    const float noise = sqrt(max(sumSq / float(kRays) - sh.x * sh.x, 0.0) / float(kRays));
    const ivec3 texel = probe.Texel.xyz + ivec3(0, 0, ray * probe.Texel.w);
    const vec4 old = imageLoad(uGIAtlasImage, texel);
    // Faster where the light changed a lot (a switch, a door): up to half the old value goes in one frame. Only past
    // what 64 rays' own noise reaches: a probe that sees a small bright patch (a lamp's splash) swings 20-40% trace to
    // trace, and from 25% (as before) that noise sped its blend up and the walls shimmered in probe-sized blotches.
    // Only the part of the change past 3 standard errors counts: in a dark hall lit by a sliver of the bright
    // landing upstairs, a few rays more or less hitting it swung the mean 50-100% and fast-blended that noise in, so
    // probes lit up at random while walking (round 22).
    const float change = max(abs(sh.x - old.x) - 3.0 * noise, 0.0) / max(max(sh.x, old.x), 1e-3);
    const float keep = probe.Position.w > 2.5 ? 0.5  // the trace after that: half again (VoxelScene::UpdateProbes)
                     : probe.Position.w > 1.5 ? 0.25 // near again after far traces: mostly the fine levels' light now
                     : probe.Position.w > 0.5 ? 0.0
                     : mix(uHysteresis, min(uHysteresis, 0.5), clamp((change - 0.45) * 2.5, 0.0, 1.0));
    imageStore(uGIAtlasImage, texel, mix(sh, old, keep));
}
