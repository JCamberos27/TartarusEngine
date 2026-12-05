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
layout(std430, binding = 1) readonly buffer BoneBlock { mat4 uBones[]; };
// A first-person view model (Model::SetViewModelDepth) in the game view's camera passes: the fraction of the depth range,
// at its front, its depth is squeezed into, so it draws over the world it pokes into. 0 = off (every other draw).
uniform float uViewModelDepth;

// The clip position with the view model's depth squeezed (OpenGL's -1..1 depth: -w is the near plane).
vec4 ViewModelClip(vec4 clip) {
    if (uViewModelDepth > 0.0) clip.z = -clip.w + uViewModelDepth * (clip.z + clip.w);
    return clip;
}

// The weighted palette blend; the identity for a vertex bound to no bone.
mat4 SkinMatrix() {
    uint ids[8] = uint[8](aBoneIDs.x, aBoneIDs.y, aBoneIDs.z, aBoneIDs.w, aBoneIDs2.x, aBoneIDs2.y, aBoneIDs2.z, aBoneIDs2.w);
    float weights[8] = float[8](aWeights.x, aWeights.y, aWeights.z, aWeights.w, aWeights2.x, aWeights2.y, aWeights2.z, aWeights2.w);
    int last = uBones.length() - 1;
    mat4 skin = mat4(0.0);
    float total = 0.0;
    for (int i = 0; i < 8; ++i) {
        if (weights[i] > 0.0) {
            skin += uBones[min(int(ids[i]), last)] * weights[i]; // never out of range
            total += weights[i];
        }
    }
    return total <= 0.0001 ? mat4(1.0) : skin;
}

bool SkinBoneHidden(uint bone) {
    if (bone >= 512u) return false;
    return ((uint(uHideBoneMask[bone >> 5u]) >> (bone & 31u)) & 1u) != 0u;
}

// The share of the vertex's weight on camera-hidden bones (0 when nothing is hidden).
float SkinHiddenWeight() {
    if (uUseSkinning != 2) return 0.0;
    uint ids[8] = uint[8](aBoneIDs.x, aBoneIDs.y, aBoneIDs.z, aBoneIDs.w, aBoneIDs2.x, aBoneIDs2.y, aBoneIDs2.z, aBoneIDs2.w);
    float weights[8] = float[8](aWeights.x, aWeights.y, aWeights.z, aWeights.w, aWeights2.x, aWeights2.y, aWeights2.z, aWeights2.w);
    float hidden = 0.0;
    for (int i = 0; i < 8; ++i)
        if (weights[i] > 0.0 && SkinBoneHidden(ids[i])) hidden += weights[i];
    return hidden;
}
