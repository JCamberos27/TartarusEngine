// Live GI, phase 1: the voxel clipmap's layout (VoxelScene.h, VoxelClipmap.h), shared by its passes.
//
// Each of the clipmap's uVoxLevels levels is a cube of uVoxRes^3 voxels, uVoxBase * 2^level metres each, whose min
// corner is uVoxOrigin[level] (in that level's voxels). The levels are stacked along z in one 3D image per channel
// (uVoxRes x uVoxRes x uVoxRes * levels), each stored toroidally: world voxel v of a level lives at texel v mod uVoxRes,
// so a level that moves rewrites only the slabs it exposed.
//
// The channels, all r32ui:
//   albedo   - RGBA8: the running average of the albedo voxelized into the voxel, alpha = how many samples (<= 255)
//   normal   - RGBA8: the running average of their normals (xyz * 0.5 + 0.5), alpha = how many samples
//   coverage - low 8 bits: how opaque the voxel is (0..255, the largest sample's: a leaf card's alpha coverage)
// A voxel with coverage 0 is empty.

uniform int uVoxRes;
uniform int uVoxLevels;
uniform float uVoxBase;
uniform ivec4 uVoxOrigin[8]; // xyz: each level's min corner, in its voxels

float VoxSize(int level) { return uVoxBase * float(1 << level); }

// Any integer folded into [0, uVoxRes) (GLSL's % is undefined for negatives).
ivec3 VoxWrap(ivec3 v) {
    return v - uVoxRes * ivec3(floor(vec3(v) / float(uVoxRes)));
}
// The texel world voxel `v` of `level` lives at.
ivec3 VoxTexel(int level, ivec3 v) {
    const ivec3 w = VoxWrap(v);
    return ivec3(w.x, w.y, w.z + level * uVoxRes);
}
// Whether world voxel `v` is inside `level`'s cube now.
bool VoxInLevel(int level, ivec3 v) {
    const ivec3 o = uVoxOrigin[level].xyz;
    return all(greaterThanEqual(v, o)) && all(lessThan(v, o + ivec3(uVoxRes)));
}
// The finest level whose cube holds world point `p` (with `margin` voxels to spare), or -1.
int VoxLevelOf(vec3 p, float margin) {
    for (int l = 0; l < uVoxLevels; ++l) {
        const float vs = VoxSize(l);
        const vec3 lo = (vec3(uVoxOrigin[l].xyz) + margin) * vs;
        const vec3 hi = (vec3(uVoxOrigin[l].xyz + ivec3(uVoxRes)) - margin) * vs;
        if (all(greaterThanEqual(p, lo)) && all(lessThan(p, hi))) return l;
    }
    return -1;
}
// A level's outer slabs are where it moves: kSnap (4) voxels at a time, cleared at once, then voxelized and relit over
// the next frames. Read there, a probe ray saw unlit walls or none (the next room's light, the sky) in a band that
// travelled with the camera: blotches that came and went while walking. Readers that must be stable (the probe
// trace, the voxel lighting's shadow rays) keep kVoxStableMargin voxels off every level's faces but the coarsest's,
// where the next level out holds the same place settled, and fade into that level over kVoxBlendBand voxels so the
// fine and coarse levels' differences (finer walls, thinner leaks) don't show as a hard edge that moves with the eye.
// One snap (VoxelClipmap kSnap): the slab a move exposes. Its refill and relight take a few frames, less than walking
// another snap takes. 8 + 6 (437b3276) took the den's far half off the fine level: it settled 10% brighter (the
// coarse levels leak more) and walking in, the whole room arrived 11% bright and took 2-3 s to settle.
const float kVoxStableMargin = 4.0;
const float kVoxBlendBand = 3.0;
// The finest level that holds `p` clear of its moving edge, or -1; `coarser`: the next level's weight there (0..1).
int VoxLevelStable(vec3 p, out float coarser) {
    coarser = 0.0;
    for (int l = 0; l < uVoxLevels; ++l) {
        const bool last = l == uVoxLevels - 1;
        const float m = last ? 0.0 : kVoxStableMargin;
        const float vs = VoxSize(l);
        const vec3 lo = (vec3(uVoxOrigin[l].xyz) + m) * vs;
        const vec3 hi = (vec3(uVoxOrigin[l].xyz + ivec3(uVoxRes)) - m) * vs;
        if (all(greaterThanEqual(p, lo)) && all(lessThan(p, hi))) {
            if (!last) {
                const vec3 d = min(p - lo, hi - p) / vs;
                coarser = clamp(1.0 - min(d.x, min(d.y, d.z)) / kVoxBlendBand, 0.0, 1.0);
            }
            return l;
        }
    }
    return -1;
}
// A thin wall: the axis (0 X, 1 Y, 2 Z) along which the voxel holds faces looking both ways (Voxelize's coverage bits
// 8-13), or -1. Such a voxel is lit and seen per side: its + side's light in uVoxRadiance, its - side's in
// uVoxRadianceNeg (VoxelLight), so the room on one side of a wall never sees the light of the room on the other.
// Y first: a coarse voxel holding a floor slab and a wall's two faces (a wall meeting the ceiling) was split along X,
// so a ray up from the room below saw the upstairs floor's light half the time (round 26, light through the floor).
int VoxFaceAxis(uint coverageWord) {
    const uint f = coverageWord >> 8u;
    if (((f >> 2u) & 3u) == 3u) return 1;
    if ((f & 3u) == 3u) return 0;
    if (((f >> 4u) & 3u) == 3u) return 2;
    return -1;
}
