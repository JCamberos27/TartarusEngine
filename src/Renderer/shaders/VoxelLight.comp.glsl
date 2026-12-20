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
// Amortized: a frame lights 1 in uPhaseCount voxels of a level (a fixed checkerboard of 2x2x2 phases, 4x2x2 for 16), so a level is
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
layout(binding = 6, rgba16f) uniform writeonly image3D uVoxRadianceNeg; // a thin wall's - side (VoxFaceAxis)

uniform int uLevel;
const int kMaxLevelLights = 256; // VoxelLightCull.comp.glsl
layout(std430, binding = 46) readonly buffer VoxLevelLights {
    uint uLevelLightCount[8];
    uint uLevelLights[];
};
layout(std430, binding = 47) readonly buffer VoxLightTargets { vec4 uShadowTargets[]; }; // VoxelLightCull
uniform int uPhase;       // which of the uPhaseCount voxels in each 2x2x2 block this frame lights
uniform int uPhaseCount;  // 1 (every voxel), 2, 4, 8 or 16
uniform float uEmissiveScale;
uniform int uMaxShadowSteps;
uniform float uBounceScale; // > 0: add the live probes' light at the voxel x its albedo (more bounces, phase 3)

const float PI = 3.14159265359;

// A lamp's own shade, a sconce's cup, a pendant's glass: at 0.2 m a voxel can't hold the opening the light comes out
// of, so the fitting around the bulb is a solid block in the voxels and shadowed most of what its light should reach
// (the wall splash under a sconce, the pool under a shaded lamp). Occluders this close to a point or spot light's own
// position don't count: the fitting is the light's business (its IES profile already shapes it).
const float kFixtureRadius = 0.3;

// Fine-level voxels from each face of the next finer level inside which this level isn't lit (main).
const float kSkipInsideFiner = 16.0;

// The specular lobe's share of what a dielectric surface reflects, averaged over the hemisphere (see VoxelRadiance).
const float kSpecularShare = 0.06;

// How much of the light leaving p toward `dir` gets `maxDist` metres without a voxel stopping it. Samples within
// `skipRadius` of `skipCentre` (the light's fitting) are passed through.
float TraceVisibility(vec3 p, vec3 dir, float maxDist, float startVoxel, vec3 skipCentre, float skipRadius) {
    float vis = 1.0;
    float t = startVoxel;
    for (int i = 0; i < uMaxShadowSteps && t < maxDist; ++i) {
        const vec3 q = p + dir * t;
        if (skipRadius > 0.0 && distance(q, skipCentre) < skipRadius) break; // at the fitting: nothing past it counts

        float unused;
        const int level = VoxLevelStable(q, unused); // clear of the levels' moving edges (VoxelCommon)
        if (level < 0) break; // left the clipmap: open sky as far as the voxels know
        const float vs = VoxSize(level);
        const float c = float(imageLoad(uVoxCoverage, VoxTexel(level, ivec3(floor(q / vs)))).r & 255u) / 255.0;
        vis *= 1.0 - c;
        if (vis < 0.02) return 0.0;
        t += vs;
    }
    return vis;
}

// The light a voxel surface with normal `n` (or, `twoSided`, every way at half) sends back out: direct light from the
// level's lights, shadowed through the voxels, plus (uBounceScale) the live probes' light where it faces.
vec3 VoxelRadiance(vec3 centre, vec3 n, bool twoSided, float vs, vec3 albedo) {
    // Normals that cancelled out (both faces of a thin wall, a leaf cluster): lit from every side, half as much.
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
        float box = 1.0;   // the light's Bounds at this voxel (1 inside, 0 outside)
        float spill = 1.0; // how far past them it may still go, traced (LightBoxSpill)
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
            // A room light's Bounds stand in for the walls on screen, where most lights cast no shadow; the box can't
            // know a door is open, so no light reached the hall through one. In the voxels the walls and doors are
            // there: past its box a light goes on for kLightSpillMetres, traced through them like a shadow (an open
            // door lets it out, a shut one or a wall stops it), so its bounce spills out of the room as the door opens.
            box = LightBoxFade(i, centre);
            // Only a light traced in the voxels anyway (it casts shadows: the doored rooms' main lights) goes past its
            // box: tracing every bounded light's 2.5 m shell cost +0.66 ms at the living room, for rooms with no door.
            spill = uShadowTargets[i].w > 0.5 ? LightBoxSpill(i, centre) : box;
            if (spill <= 0.0) continue;
            atten = LightDistanceAtten(i, dist) * LightShapeAtten(i, L);
            maxDist = max(dist - vs, 0.0);
        }
        const float nl = twoSided ? 0.5 : dot(n, L);
        if (nl <= 0.0 || atten <= 0.0) continue;
        const vec3 e = lt.ColorRange.rgb * (atten * nl);
        if (max(e.r, max(e.g, e.b)) < 1e-4) continue;
        float vis = 1.0;
        const vec4 target = uShadowTargets[i]; // VoxelLightCull: w 1 traced, xyz where to (clear of the fitting)
        // Unshadowed inside its box (as on screen); past it, only what the trace lets through (see above).
        const bool traced = target.w > 0.5;
        if (traced) {
            if (i < uDirectionalCount) {
                vis = TraceVisibility(p, L, maxDist, vs, vec3(0.0), 0.0);
            } else {
                const vec3 toTarget = target.xyz - p;
                const float targetDist = length(toTarget);
                vis = TraceVisibility(p, toTarget / max(targetDist, 1e-4), max(targetDist - vs, 0.0), vs,
                                      lt.PositionType.xyz, kFixtureRadius);
            }
        }
        irradiance += e * (target.w > 0.5 ? spill * vis : box);
    }

    // What a surface sends back is its diffuse part AND its specular lobe: a dielectric's Fresnel reflection (F0 0.04,
    // ~6% over the hemisphere at everyday roughness) leaves uncoloured and is lit and seen like the rest. The screen
    // and the bake (whose probe captures render the full BRDF) both have it; diffuse-only voxels dropped it, which
    // costs a dark surface most: the closet's red wallpaper bounced 0.61x the bake's light, 1.35x as red (round 17).
    // Spread evenly (no voxel roughness or view), its energy joins the diffuse share.
    const vec3 reflectance = albedo * (1.0 - kSpecularShare) + vec3(kSpecularShare);
    vec3 radiance = reflectance * (1.0 / PI) * irradiance;
    if (uBounceScale > 0.0) {
        // The probes hold E / pi: x albedo is the light this voxel sends back out of what reached it indirectly.
        float fade, replaceSky;
        const vec3 gi = SampleGI(p, twoSided ? vec3(0.0, 1.0, 0.0) : n, fade, replaceSky);
        // Later bounces with 65% of the colour washed out (luminance kept): each pass through the probes multiplies by
        // the albedo again, and beige walls over a red wood floor went peach-orange after a few frames (at 40% the
        // landing's red/blue was still 6.8 against the bake's 4.2, round 13). The first bounce (direct light x albedo
        // above) keeps the full colour bleed.
        const vec3 bounceAlbedo = mix(vec3(dot(albedo, vec3(0.2126, 0.7152, 0.0722))), albedo, 0.35) * (1.0 - kSpecularShare)
                                + vec3(kSpecularShare);
        radiance += bounceAlbedo * gi * uBounceScale;
    }
    return radiance;
}

void main() {
    const ivec3 local = ivec3(gl_GlobalInvocationID);
    if (any(greaterThanEqual(local, ivec3(uVoxRes)))) return;
    // The world voxel at this texel: the level's origin plus the texel's offset from it, wrapped.
    const ivec3 origin = uVoxOrigin[uLevel].xyz;
    const ivec3 voxel = origin + VoxWrap(local - origin);
    const ivec3 parity = voxel & 1;
    const int phaseIndex = parity.x + 2 * parity.y + 4 * parity.z + 8 * ((voxel.x >> 1) & 1); // 16 phases
    if (uPhaseCount > 1 && (phaseIndex % uPhaseCount) != uPhase) return;

    // Deep inside the next finer level nothing reads this level's light: probe rays and shadow rays take the finest
    // level that holds a point clear of its edge (VoxLevelStable: 4 voxels plus a 3-voxel fade). The coarse levels
    // shaded the whole house there with every light in it (66-72 of 72). Skipped 16 fine voxels in: the ring between
    // stays lit, two snaps of walking ahead of where it is needed, and a skipped voxel keeps its last light.
    if (uLevel > 0) {
        const float fvs = VoxSize(uLevel - 1);
        const vec3 c = (vec3(voxel) + 0.5) * VoxSize(uLevel);
        const vec3 lo = (vec3(uVoxOrigin[uLevel - 1].xyz) + kSkipInsideFiner) * fvs;
        const vec3 hi = (vec3(uVoxOrigin[uLevel - 1].xyz + ivec3(uVoxRes)) - kSkipInsideFiner) * fvs;
        const float h = 0.5 * VoxSize(uLevel); // the whole coarse voxel inside
        if (all(greaterThanEqual(c - h, lo)) && all(lessThanEqual(c + h, hi))) return;
    }

    const ivec3 texel = VoxTexel(uLevel, voxel);
    const uint covWord = imageLoad(uVoxCoverage, texel).r;
    const float coverage = float(covWord & 255u) / 255.0;
    if (coverage <= 0.0) {
        imageStore(uVoxRadiance, texel, vec4(0.0));
        return;
    }
    const vec3 albedo = unpackUnorm4x8(imageLoad(uVoxAlbedo, texel).r).rgb;
    const vec3 nRaw = unpackUnorm4x8(imageLoad(uVoxNormal, texel).r).rgb * 2.0 - 1.0;
    const float nLen = length(nRaw);
    const vec3 em = unpackUnorm4x8(imageLoad(uVoxEmissive, texel).r).rgb;
    const vec3 emitted = em / max(vec3(1.0) - em, vec3(1.0 / 255.0)) * uEmissiveScale;
    const float vs = VoxSize(uLevel);
    const vec3 centre = (vec3(voxel) + 0.5) * vs;
    // A thin wall or slab (faces looking both ways along one axis in this voxel): each side lit on its own, from its
    // own side, with the GI of the room it faces. Lit as one (its normals averaged, often cancelled), a lamp on one
    // side lit both, and every dark room next to a lit one filled with its light.
    const int wallAxis = VoxFaceAxis(covWord);
    if (wallAxis >= 0) {
        vec3 a = vec3(0.0);
        a[wallAxis] = 1.0;
        imageStore(uVoxRadiance, texel, vec4(VoxelRadiance(centre, a, false, vs, albedo) + emitted, coverage));
        imageStore(uVoxRadianceNeg, texel, vec4(VoxelRadiance(centre, -a, false, vs, albedo) + emitted, coverage));
        return;
    }
    const bool twoSided = nLen < 0.35; // cancelled some other way (a thin pole, foliage): lit from every side at half
    const vec3 n = twoSided ? vec3(0.0, 1.0, 0.0) : nRaw / nLen;
    imageStore(uVoxRadiance, texel, vec4(VoxelRadiance(centre, n, twoSided, vs, albedo) + emitted, coverage));
}
