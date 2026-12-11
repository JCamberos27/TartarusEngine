#version 460 core
#ifdef _FRAME_UBO_AVAILABLE
#define _FRAME_UBO 1 // the per-frame and per-view state from uniform buffers (FrameBlock.glsl)
#endif
#ifdef _MATERIAL_TABLE_AVAILABLE
#define _MATERIAL_TABLE 1 // the material's wind from its record (MaterialTable.glsl, via FoliageWind.glsl)
#ifdef _MATERIAL_BINDLESS_AVAILABLE
#define _MATERIAL_BINDLESS 1 // a multi-draw mixes materials: this stage picks each command's (vMaterialIndex)
#endif
#define _MATERIAL_VERTEX_STAGE 1
#endif
invariant gl_Position; // the depth pre-pass and the model program must land on bit-identical depth (GL_EQUAL)
layout (location = 0) in vec3 aPos;
layout (location = 1) in vec3 aNormal;
layout (location = 2) in vec2 aUV;
layout (location = 3) in vec3 aTangent;
layout (location = 6) in float aTangentSign;
layout (location = 7) in vec4 aColor; // #113 vertex colour (white when the mesh has none)

uniform mat4 uModel;
uniform mat4 uNormalMatrix; // mat3 inverse-transpose of uModel in a mat4 (loader has no mat3fv)
// Instanced draws (InstanceBatch.h): instance i takes its transform and normal matrix from the per-frame buffer at
// entry uInstanceBase + i (two mat4s each) instead of uModel / uNormalMatrix.
uniform int uInstanced;
uniform int uInstanceBase;
layout(std430, binding = 27) readonly buffer InstanceBlock { mat4 uInstances[]; };
// uInstanced 2: instance i of a command is the copy at slot uInstanceRemap[baseInstance + i] - the opaque multi-draw
// after occlusion culling (HiZCuller.h: the visible copies of its group packed at the group's own range), and/or reading
// the persistent GPU scene (GpuScene.h: binding 27 then holds the scene's transforms, and the remap their slots).
layout(std430, binding = 28) readonly buffer InstanceRemapBlock { int uInstanceRemap[]; };
#include "FrameBlock.glsl"
#ifndef _FRAME_UBO
uniform mat4 uView;
uniform mat4 uProj;
#endif
#include "FoliageWind.glsl"
#include "Skin.glsl"

out vec3 vWorldPos;
out vec3 vNormal;
// uInstanced 2: the copy's remapped index - its GPU scene slot when the batch reads the scene (ModelFragment.glsl
// SlotStateBlock, read only while uSlotState is 1); 0 otherwise.
flat out uint vSlot;
out vec2 vUV;
out mat3 vTBN;
out vec4 vColor;
out float vHidden; // the share of the vertex on camera-hidden bones (Skin.glsl); ModelFragment discards past half
void main() {
    MATERIAL_LOAD();
    vec4 localPos = vec4(aPos, 1.0);
    vec3 localNormal = aNormal;
    vec3 localTangent = aTangent;
    vHidden = 0.0;
    if (uUseSkinning != 0) {
        mat4 skin = SkinMatrix();
        localPos = skin * localPos;
        localNormal = mat3(skin) * localNormal;
        localTangent = mat3(skin) * localTangent;
        vHidden = SkinHiddenWeight();
    }

    mat4 model = uModel;
    mat3 normalMat = mat3(uNormalMatrix); // inverse-transpose of uModel, computed once on the CPU (#104)
    vSlot = 0u;
    if (uInstanced != 0) {
        // gl_BaseInstance: the multi-draw command's group
        int copy = uInstanced == 2 ? uInstanceRemap[gl_BaseInstance + gl_InstanceID] : uInstanceBase + gl_BaseInstance + gl_InstanceID;
        int at = copy * 2;
        model = uInstances[at];
        normalMat = mat3(uInstances[at + 1]);
        if (uInstanced == 2) vSlot = uint(copy);
    }
    precise vec4 world = model * localPos;
    world.xyz += FoliageWindOffset(localPos.xyz, aNormal, aColor, model); // opt-in; zero unless uFoliage (as ShadowDepth.vert)
    vWorldPos = world.xyz;

    vNormal = normalize(normalMat * localNormal);
    // Tangents transform with the model matrix's linear part directly (not the
    // inverse-transpose used for normals) — using normalMat here would skew tangents
    // under non-uniform scale.
    vec3 T = normalize(mat3(model) * localTangent);
    T = normalize(T - dot(T, vNormal) * vNormal);
    vec3 B = cross(vNormal, T) * aTangentSign;
    vTBN = mat3(T, B, vNormal);

    vUV = aUV;
    vColor = aColor;
    vec4 viewPos = uView * world;
    gl_Position = ViewModelClip(uProj * viewPos);
}
