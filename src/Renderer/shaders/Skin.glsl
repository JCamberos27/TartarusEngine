// GPU skinning (ModelVertex.h SkinInfluence): a skinned mesh's second vertex stream carries up to eight bones and
// weights per vertex, and the palette (Model::SkinPalette) sits in the bone ring at SSBO binding 1. One copy, so every
// program that skins a vertex (the lit pass, the depth passes, the shadows, the outline) lands it in the same place.
// A static mesh's VAO leaves these attributes off and its draw sets uUseSkinning 0: the vertex is used as it is.
layout (location = 4) in uvec4 aBoneIDs;
layout (location = 5) in vec4 aWeights;
layout (location = 8) in uvec4 aBoneIDs2;
layout (location = 9) in vec4 aWeights2;
// 0 = static, 1 = skinned, 2 = skinned with camera-hidden bones (uHideBoneMask; Model::SetCameraHiddenBones). A shadow
// pass never sets 2: the hidden bones still cast.
uniform int uUseSkinning;
// One bit per bone id (MAX_BONES = 512): bone b is bit (b & 31) of word (b >> 5). Ints, read as uint (same bits).
uniform int uHideBoneMask[16];
// [0].w = 1: the hidden bones collapse onto a joint (model space xyz) instead of being discarded per pixel, so the skin
// closes over at the cut rather than leaving it open (Model::SetCameraHiddenBones, collapse). [0].w = 0: discarded.
// Which of the four joints a hidden bone collapses onto: two bits per bone id in uHideSlot (bone b: bits (b & 15) * 2 of
// word b >> 4), so a hidden head and two hidden arms each close over at their own joint.
uniform vec4 uHideCollapse[4];
uniform int uHideSlot[32];
layout(std430, binding = 1) readonly buffer BoneBlock { mat4 uBones[]; };
// A first-person view model (Model::SetViewModelDepth) in the game view's camera passes: the fraction of the depth range,
// at its front, its depth is squeezed into, so it draws over the world it pokes into. 0 = off (every other draw).
uniform float uViewModelDepth;
// And its own FOV (Model::SetViewModelScale): screen x and y stretched by this about the view axis, by the same share.
uniform float uViewModelScale;
// 1: only part of the mesh is the view model (Model::SetViewModelBones): a vertex's depth is squeezed by the share of
// its weight on the bones in uViewModelBoneMask (same bit layout as uHideBoneMask), so the seam blends. 0: all of it.
uniform int uViewModelBones;
uniform int uViewModelBoneMask[16];

float ViewModelShare();

// The clip position with the view model's depth squeezed (OpenGL's -1..1 depth: -w is the near plane).
vec4 ViewModelClip(vec4 clip) {
    if (uViewModelDepth > 0.0) {
        float share = uViewModelBones != 0 ? ViewModelShare() : 1.0;
        if (share > 0.0) {
            // Squeezed by distance (clip.w: the view depth) from a near plane of its own, 5 mm, not the camera's 5 cm:
            // the gun kicked back to the face in the sights (the AK's dust cover ~3 cm in recoil) drew cut open, its
            // insides showing. Linear in w (perspective-correct), the same front share of the range as before.
            const float kViewModelNear = 0.005;
            float vm = (-1.0 + 2.0 * uViewModelDepth) * clip.w - 2.0 * uViewModelDepth * kViewModelNear;
            clip.z = mix(clip.z, clip.w < kViewModelNear ? -clip.w : vm, share);
            if (uViewModelScale > 0.0) clip.xy *= mix(1.0, uViewModelScale, share);
        }
    }
    return clip;
}

bool SkinBoneHidden(uint bone);

// The weighted palette blend; the identity for a vertex bound to no bone.
mat4 SkinMatrix() {
    uint ids[8] = uint[8](aBoneIDs.x, aBoneIDs.y, aBoneIDs.z, aBoneIDs.w, aBoneIDs2.x, aBoneIDs2.y, aBoneIDs2.z, aBoneIDs2.w);
    float weights[8] = float[8](aWeights.x, aWeights.y, aWeights.z, aWeights.w, aWeights2.x, aWeights2.y, aWeights2.z, aWeights2.w);
    int last = uBones.length() - 1;
    mat4 skin = mat4(0.0);
    float total = 0.0;
    bool collapse = uUseSkinning == 2 && uHideCollapse[0].w > 0.5;
    for (int i = 0; i < 8; ++i) {
        if (weights[i] > 0.0) {
            mat4 m;
            if (collapse && SkinBoneHidden(ids[i])) {
                uint slot = (uint(uHideSlot[ids[i] >> 4u]) >> ((ids[i] & 15u) * 2u)) & 3u;
                m = mat4(vec4(0.0), vec4(0.0), vec4(0.0), vec4(uHideCollapse[slot].xyz, 1.0));
            } else {
                m = uBones[min(int(ids[i]), last)]; // never out of range
            }
            skin += m * weights[i];
            total += weights[i];
        }
    }
    return total <= 0.0001 ? mat4(1.0) : skin;
}

bool SkinBoneHidden(uint bone) {
    if (bone >= 512u) return false;
    return ((uint(uHideBoneMask[bone >> 5u]) >> (bone & 31u)) & 1u) != 0u;
}

// The share of the vertex's weight on the view-model bones (uViewModelBones).
float ViewModelShare() {
    uint ids[8] = uint[8](aBoneIDs.x, aBoneIDs.y, aBoneIDs.z, aBoneIDs.w, aBoneIDs2.x, aBoneIDs2.y, aBoneIDs2.z, aBoneIDs2.w);
    float weights[8] = float[8](aWeights.x, aWeights.y, aWeights.z, aWeights.w, aWeights2.x, aWeights2.y, aWeights2.z, aWeights2.w);
    float share = 0.0, total = 0.0;
    for (int i = 0; i < 8; ++i)
        if (weights[i] > 0.0) {
            total += weights[i];
            if (ids[i] < 512u && ((uint(uViewModelBoneMask[ids[i] >> 5u]) >> (ids[i] & 31u)) & 1u) != 0u) share += weights[i];
        }
    return total > 0.0001 ? share / total : 0.0;
}

// The share of the vertex's weight on camera-hidden bones (0 when nothing is hidden).
float SkinHiddenWeight() {
    if (uUseSkinning != 2 || uHideCollapse[0].w > 0.5) return 0.0; // collapsed: nothing left to discard
    uint ids[8] = uint[8](aBoneIDs.x, aBoneIDs.y, aBoneIDs.z, aBoneIDs.w, aBoneIDs2.x, aBoneIDs2.y, aBoneIDs2.z, aBoneIDs2.w);
    float weights[8] = float[8](aWeights.x, aWeights.y, aWeights.z, aWeights.w, aWeights2.x, aWeights2.y, aWeights2.z, aWeights2.w);
    float hidden = 0.0;
    for (int i = 0; i < 8; ++i)
        if (weights[i] > 0.0 && SkinBoneHidden(ids[i])) hidden += weights[i];
    return hidden;
}
