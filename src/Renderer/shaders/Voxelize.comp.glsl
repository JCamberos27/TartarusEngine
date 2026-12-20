#version 460 core
// Live GI, phase 1: voxelizes renderables' triangles into one region of one clipmap level (VoxelScene::Voxelize).
//
// One work group per job: a job is one mesh of one scene slot against one region. Its 64 threads stride over the
// mesh's triangles, read straight from the mesh's vertex and index buffers (the mesh arena's page, or the mesh's own)
// and placed with the slot's world transform from the GPU scene. Each triangle visits only the voxels near its plane:
// for every column of voxels along its dominant axis inside the region, the plane's depth range over the column picks
// the one to three voxels to test, and a separating-axis test (VoxelClipmap.h TriBoxOverlap's twin) keeps the ones the
// triangle really touches. Each such voxel gets the surface at the triangle's point nearest its centre: the material's
// albedo (its map sampled at a mip about one voxel wide, so a leaf card's cutout averages into partial coverage),
// normal and opacity, averaged with what other triangles wrote there (a compare-and-swap running mean).
// NVIDIA's compiler wants every #extension before the first non-preprocessor token, so the layout comes after them.
#ifdef _MATERIAL_BINDLESS_AVAILABLE
#extension GL_ARB_bindless_texture : require
#define VOX_BINDLESS 1
#endif

#include "VoxelCommon.glsl"

layout(local_size_x = 64) in;

layout(binding = 0, r32ui) uniform coherent volatile uimage3D uVoxAlbedo;
layout(binding = 1, r32ui) uniform coherent volatile uimage3D uVoxNormal;
layout(binding = 2, r32ui) uniform coherent volatile uimage3D uVoxCoverage;
// Emitted light (phase 2): an emissive surface's colour x strength, stored as e / (1 + e) so RGBA8 holds HDR.
layout(binding = 3, r32ui) uniform coherent volatile uimage3D uVoxEmissive;

// ModelVertex (ModelVertex.h), 16 floats: position 0-2, normal 3-5, uv 6-7, tangent 8-11, colour 12-15.
layout(std430, binding = 41) readonly buffer VoxVertices { float VoxV[]; };
layout(std430, binding = 42) readonly buffer VoxIndices { uint VoxI[]; };
// The GPU scene's transforms (GpuScene::XformBuffer): two per slot, the world transform then its normal matrix.
layout(std430, binding = 43) readonly buffer VoxXforms { mat4 VoxX[]; };

const int kJobVertexColor = 1;
const int kJobTriplanar = 2;
const int kJobCutout = 4;
const int kJobMap = 8;
const int kJobMetalMapB = 16; // Map.zw: a packed metallic-roughness map (metallic in b)
const int kJobMetalMapR = 32; // Map.zw: a metallic map (r)
const int kJobEmissive = 64;  // Emissive.rgb is lit (colour x strength)
const int kJobEmissiveMap = 128; // Map2.xy: its emissive map's bindless handle
struct VoxJob {
    uvec4 Draw;      // slot, first index, triangle count, base vertex
    ivec4 RegionMin; // xyz: the region's min voxel; w: the level
    ivec4 RegionMax; // xyz: one past its max voxel; w: kJob* flags
    vec4 Color;      // the material's base colour; a: the triplanar scale (tiles per metre)
    vec4 UV;         // the material's UV tiling (xy) and offset (zw)
    uvec4 Map;       // xy: the albedo map's bindless handle (kJobMap); zw: the metallic map's (kJobMetalMap*)
    vec4 Surface;    // x: the metallic factor (the map scales it)
    vec4 Emissive;   // rgb: emissive colour x strength (kJobEmissive)
    uvec4 Map2;      // xy: the emissive map's bindless handle (kJobEmissiveMap)
};
layout(std430, binding = 44) readonly buffer VoxJobs { VoxJob Jobs[]; };
uniform int uJobBase; // this dispatch's first job

vec3 VertexPos(uint i) { return vec3(VoxV[i * 16u], VoxV[i * 16u + 1u], VoxV[i * 16u + 2u]); }
vec3 VertexNormal(uint i) { return vec3(VoxV[i * 16u + 3u], VoxV[i * 16u + 4u], VoxV[i * 16u + 5u]); }
vec2 VertexUV(uint i) { return vec2(VoxV[i * 16u + 6u], VoxV[i * 16u + 7u]); }
vec4 VertexColor(uint i) { return vec4(VoxV[i * 16u + 12u], VoxV[i * 16u + 13u], VoxV[i * 16u + 14u], VoxV[i * 16u + 15u]); }

// --- triangle / box overlap (Akenine-Moeller 2001), the twin of VoxelClipmap.cpp's ---
bool AxisSeparates(vec3 L, vec3 v0, vec3 v1, vec3 v2, vec3 h) {
    const float p0 = dot(L, v0), p1 = dot(L, v1), p2 = dot(L, v2);
    const float r = dot(h, abs(L));
    return min(p0, min(p1, p2)) > r || max(p0, max(p1, p2)) < -r;
}
bool TriBoxOverlap(vec3 c, vec3 h, vec3 a, vec3 b, vec3 d, vec3 n) {
    const vec3 v0 = a - c, v1 = b - c, v2 = d - c;
    const vec3 e0 = v1 - v0, e1 = v2 - v1, e2 = v0 - v2;
    // The box's faces.
    if (any(greaterThan(min(v0, min(v1, v2)), h)) || any(lessThan(max(v0, max(v1, v2)), -h))) return false;
    // The triangle's plane.
    if (abs(dot(n, v0)) > dot(h, abs(n))) return false;
    // The 9 edge cross axes.
    if (AxisSeparates(vec3(0.0, -e0.z, e0.y), v0, v1, v2, h)) return false;
    if (AxisSeparates(vec3(0.0, -e1.z, e1.y), v0, v1, v2, h)) return false;
    if (AxisSeparates(vec3(0.0, -e2.z, e2.y), v0, v1, v2, h)) return false;
    if (AxisSeparates(vec3(e0.z, 0.0, -e0.x), v0, v1, v2, h)) return false;
    if (AxisSeparates(vec3(e1.z, 0.0, -e1.x), v0, v1, v2, h)) return false;
    if (AxisSeparates(vec3(e2.z, 0.0, -e2.x), v0, v1, v2, h)) return false;
    if (AxisSeparates(vec3(-e0.y, e0.x, 0.0), v0, v1, v2, h)) return false;
    if (AxisSeparates(vec3(-e1.y, e1.x, 0.0), v0, v1, v2, h)) return false;
    if (AxisSeparates(vec3(-e2.y, e2.x, 0.0), v0, v1, v2, h)) return false;
    return true;
}

// The barycentrics of the triangle's point nearest `p` (Ericson, Real-Time Collision Detection 5.1.5).
vec3 ClosestBarycentric(vec3 p, vec3 a, vec3 b, vec3 c) {
    const vec3 ab = b - a, ac = c - a, ap = p - a;
    const float d1 = dot(ab, ap), d2 = dot(ac, ap);
    if (d1 <= 0.0 && d2 <= 0.0) return vec3(1.0, 0.0, 0.0);
    const vec3 bp = p - b;
    const float d3 = dot(ab, bp), d4 = dot(ac, bp);
    if (d3 >= 0.0 && d4 <= d3) return vec3(0.0, 1.0, 0.0);
    const float vc = d1 * d4 - d3 * d2;
    if (vc <= 0.0 && d1 >= 0.0 && d3 <= 0.0) {
        const float v = d1 / (d1 - d3);
        return vec3(1.0 - v, v, 0.0);
    }
    const vec3 cp = p - c;
    const float d5 = dot(ab, cp), d6 = dot(ac, cp);
    if (d6 >= 0.0 && d5 <= d6) return vec3(0.0, 0.0, 1.0);
    const float vb = d5 * d2 - d1 * d6;
    if (vb <= 0.0 && d2 >= 0.0 && d6 <= 0.0) {
        const float w = d2 / (d2 - d6);
        return vec3(1.0 - w, 0.0, w);
    }
    const float va = d3 * d6 - d5 * d4;
    if (va <= 0.0 && (d4 - d3) >= 0.0 && (d5 - d6) >= 0.0) {
        const float w = (d4 - d3) / ((d4 - d3) + (d5 - d6));
        return vec3(0.0, 1.0 - w, w);
    }
    const float denom = 1.0 / (va + vb + vc);
    const float v = vb * denom, w = vc * denom;
    return vec3(1.0 - v - w, v, w);
}

// Folds `value` into the running mean an RGBA8 texel holds, its alpha counting the samples so far (Crassin & Green,
// OpenGL Insights ch. 22). A macro: an image can't be passed with its memory qualifiers.
#define VOX_ATOMIC_AVERAGE(img, texel, value)                                                   \
    {                                                                                           \
        uint next = packUnorm4x8(vec4((value), 1.0 / 255.0));                                   \
        uint prev = 0u;                                                                         \
        for (int it = 0; it < 32; ++it) {                                                       \
            const uint cur = imageAtomicCompSwap(img, texel, prev, next);                       \
            if (cur == prev) break;                                                             \
            prev = cur;                                                                         \
            const vec4 had = unpackUnorm4x8(cur);                                               \
            const float n = had.a * 255.0;                                                      \
            const vec3 mean = (had.rgb * n + (value)) / (n + 1.0);                              \
            next = packUnorm4x8(vec4(mean, min(n + 1.0, 255.0) / 255.0));                      \
        }                                                                                       \
    }

void main() {
    const VoxJob job = Jobs[uJobBase + int(gl_WorkGroupID.x)];
    const uint slot = job.Draw.x, firstIndex = job.Draw.y, triCount = job.Draw.z, baseVertex = job.Draw.w;
    const int level = job.RegionMin.w, flags = job.RegionMax.w;
    const float vs = VoxSize(level);
    const vec3 halfSize = vec3(vs * 0.5);
    const ivec3 rmin = job.RegionMin.xyz, rmax = job.RegionMax.xyz - 1;
    const mat4 world = VoxX[slot * 2u];
    const mat3 normalMat = mat3(VoxX[slot * 2u + 1u]);

    for (uint t = gl_LocalInvocationID.x; t < triCount; t += 64u) {
        const uint i0 = VoxI[firstIndex + t * 3u] + baseVertex;
        const uint i1 = VoxI[firstIndex + t * 3u + 1u] + baseVertex;
        const uint i2 = VoxI[firstIndex + t * 3u + 2u] + baseVertex;
        const vec3 p0 = (world * vec4(VertexPos(i0), 1.0)).xyz;
        const vec3 p1 = (world * vec4(VertexPos(i1), 1.0)).xyz;
        const vec3 p2 = (world * vec4(VertexPos(i2), 1.0)).xyz;
        const vec3 n = cross(p1 - p0, p2 - p0);
        const float n2 = dot(n, n);
        if (n2 < 1e-14) continue; // degenerate

        // The triangle's voxels inside the region.
        const ivec3 vmin = max(ivec3(floor(min(p0, min(p1, p2)) / vs)), rmin);
        const ivec3 vmax = min(ivec3(floor(max(p0, max(p1, p2)) / vs)), rmax);
        if (any(greaterThan(vmin, vmax))) continue;

        // Its dominant axis d and the two others (u, v).
        const vec3 an = abs(n);
        const int d = an.x >= an.y && an.x >= an.z ? 0 : (an.y >= an.z ? 1 : 2);
        const int u = d == 0 ? 1 : 0, v = d == 2 ? 1 : 2;
        const float planeD = dot(n, p0);

        // What every voxel's sample needs: the UV per metre for the map's mip, the corners' attributes.
        vec2 uv0 = VertexUV(i0), uv1 = VertexUV(i1), uv2 = VertexUV(i2);
        const vec3 nrm0 = VertexNormal(i0), nrm1 = VertexNormal(i1), nrm2 = VertexNormal(i2);
        const vec4 col0 = VertexColor(i0), col1 = VertexColor(i1), col2 = VertexColor(i2);
        float mapLod = 0.0;
#ifdef VOX_BINDLESS
        if ((flags & kJobMap) != 0) {
            const vec2 texSize = vec2(textureSize(sampler2D(job.Map.xy), 0));
            float uvArea;
            if ((flags & kJobTriplanar) != 0) {
                uvArea = job.Color.a * job.Color.a; // a planar projection: tiles^2 per square metre
            } else {
                const vec2 du = (uv1 - uv0) * job.UV.xy, dv = (uv2 - uv0) * job.UV.xy;
                uvArea = abs(du.x * dv.y - du.y * dv.x) / (sqrt(n2) + 1e-12); // tiles^2 per square metre
            }
            const float texelsPerMetre = sqrt(uvArea * texSize.x * texSize.y);
            mapLod = log2(max(texelsPerMetre * vs, 1.0));
        }
#endif

        for (int cu = vmin[u]; cu <= vmax[u]; ++cu) {
            for (int cv = vmin[v]; cv <= vmax[v]; ++cv) {
                // The plane's depth along d over this column's square: its extremes are at the corners.
                float lo = 1e30, hi = -1e30;
                for (int k = 0; k < 4; ++k) {
                    const float xu = float(cu + (k & 1)) * vs, xv = float(cv + (k >> 1)) * vs;
                    const float xd = (planeD - n[u] * xu - n[v] * xv) / n[d];
                    lo = min(lo, xd);
                    hi = max(hi, xd);
                }
                const int w0 = max(int(floor(lo / vs)), vmin[d]);
                const int w1 = min(int(floor(hi / vs)), vmax[d]);
                for (int cw = w0; cw <= w1; ++cw) {
                    ivec3 voxel;
                    voxel[u] = cu;
                    voxel[v] = cv;
                    voxel[d] = cw;
                    const vec3 centre = (vec3(voxel) + 0.5) * vs;
                    if (!TriBoxOverlap(centre, halfSize, p0, p1, p2, n)) continue;

                    // The surface at the triangle's point nearest the voxel's centre.
                    const vec3 bary = ClosestBarycentric(centre, p0, p1, p2);
                    vec3 albedo = job.Color.rgb;
                    float coverage = 1.0;
                    float metallic = job.Surface.x;
                    vec3 emissive = job.Emissive.rgb;
                    vec2 metalUv = (uv0 * bary.x + uv1 * bary.y + uv2 * bary.z) * job.UV.xy + job.UV.zw;
                    if ((flags & kJobVertexColor) != 0) albedo *= (col0 * bary.x + col1 * bary.y + col2 * bary.z).rgb;
#ifdef VOX_BINDLESS
                    if ((flags & kJobMap) != 0) {
                        vec2 uv;
                        if ((flags & kJobTriplanar) != 0) {
                            const vec3 at = p0 * bary.x + p1 * bary.y + p2 * bary.z;
                            uv = vec2(at[u], at[v]) * job.Color.a;
                        } else {
                            uv = (uv0 * bary.x + uv1 * bary.y + uv2 * bary.z) * job.UV.xy + job.UV.zw;
                        }
                        const vec4 texel = textureLod(sampler2D(job.Map.xy), uv, mapLod);
                        albedo *= texel.rgb;
                        if ((flags & kJobCutout) != 0) coverage = texel.a;
                        metalUv = uv;
                    }
                    if ((flags & kJobEmissiveMap) != 0)
                        emissive *= textureLod(sampler2D(job.Map2.xy), metalUv, mapLod).rgb;
                    if ((flags & (kJobMetalMapB | kJobMetalMapR)) != 0) {
                        const vec4 m = textureLod(sampler2D(job.Map.zw), metalUv, mapLod);
                        metallic *= (flags & kJobMetalMapB) != 0 ? m.b : m.r;
                    }
#endif
                    // What GI bounces is the diffuse colour: a metal scatters (almost) none.
                    albedo *= 1.0 - clamp(metallic, 0.0, 1.0);
                    if (coverage < 1.0 / 255.0) continue;
                    vec3 normal = normalMat * (nrm0 * bary.x + nrm1 * bary.y + nrm2 * bary.z);
                    const float nl = length(normal);
                    normal = nl > 1e-6 ? normal / nl : n * inversesqrt(n2);

                    const ivec3 texel = VoxTexel(level, voxel);
                    VOX_ATOMIC_AVERAGE(uVoxAlbedo, texel, clamp(albedo, 0.0, 1.0));
                    VOX_ATOMIC_AVERAGE(uVoxNormal, texel, normal * 0.5 + 0.5);
                    // Coverage (bits 0-7, the most any surface in the voxel covers) and which faces it holds (bits
                    // 8-13: +X -X +Y -Y +Z -Z by the normal's main axis), so a thin wall with both faces in one voxel
                    // can be lit per side (VoxelLight, VoxFaceAxis).
                    {
                        const vec3 an = abs(normal);
                        const int axis = an.x >= an.y && an.x >= an.z ? 0 : (an.y >= an.z ? 1 : 2);
                        const uint faceBit = 1u << (8u + uint(axis) * 2u + (normal[axis] >= 0.0 ? 0u : 1u));
                        const uint cov = uint(clamp(coverage, 0.0, 1.0) * 255.0 + 0.5);
                        uint prev = 0u;
                        for (int it = 0; it < 32; ++it) {
                            const uint next = max(prev & 255u, cov) | (prev & ~255u) | faceBit;
                            const uint cur = imageAtomicCompSwap(uVoxCoverage, texel, prev, next);
                            if (cur == prev) break;
                            prev = cur;
                        }
                    }
                    if ((flags & kJobEmissive) != 0) {
                        const vec3 e = max(emissive, vec3(0.0));
                        VOX_ATOMIC_AVERAGE(uVoxEmissive, texel, e / (1.0 + e));
                    }
                }
            }
        }
    }
}
