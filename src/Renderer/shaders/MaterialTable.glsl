#pragma once
// The material table (Renderer/MaterialTable.h): the model programs read their material's scalar parameters from one
// uniform buffer instead of per-draw uniforms, and (_MATERIAL_BINDLESS) its maps through bindless handles from a
// second one. A program compiled with _MATERIAL_TABLE (ModelVertex / ModelFragment, when the
// engine set _MATERIAL_TABLE_AVAILABLE) gets the old uniform names as accessors into this draw's record, so the
// shading code reads them unchanged; every other program (grass, impostors, effect sprites, the depth passes) keeps the
// uniforms.
#ifdef _MATERIAL_TABLE
struct MaterialRecord {
    vec4 A;      // base colour, metallic
    vec4 B;      // emission (x strength), roughness
    vec4 C;      // UV tiling, UV offset
    vec4 D;      // detail tiling, normal strength, parallax scale
    vec4 E;      // triplanar scale, triplanar breakup, alpha cutoff, translucency
    vec4 F;      // wind strength, frequency, flutter, height
    vec4 G;      // grunge strength, grunge scale
    uvec4 Flags; // x: the bits below; y: the substrate's row + 1 (0 = none)
};
layout(std140, binding = 5) uniform MaterialBlock { MaterialRecord uMaterials[MATERIAL_TABLE_CAPACITY]; };
uniform int uMaterialIndex; // a single draw's record (0: the default material)
#ifdef _MATERIAL_BINDLESS
// A multi-draw mixes materials: each command's record is uDrawMaterial[uDrawBase + gl_DrawID] (SceneViewPass.cpp's
// UploadDrawMaterials), worked out by the vertex stage and handed on flat. uDrawBase -1: a single draw, uMaterialIndex.
#ifdef _MATERIAL_VERTEX_STAGE
layout(std430, binding = 40) readonly buffer DrawMaterialBlock { int uDrawMaterial[]; };
uniform int uDrawBase = -1;
flat out int vMaterialIndex;
#define MATERIAL_INDEX_ (vMaterialIndex = uDrawBase >= 0 ? uDrawMaterial[uDrawBase + gl_DrawID] : uMaterialIndex)
#else
flat in int vMaterialIndex;
#define MATERIAL_INDEX_ vMaterialIndex
#endif
// The maps' handles: record i's 11 at uMaterialTex[i * 6 ..], two to a uvec4.
layout(std140, binding = 6) uniform MaterialTexBlock { uvec4 uMaterialTex[MATERIAL_TABLE_CAPACITY * 6]; };
int gMaterialTex = 0; // the record's first uMaterialTex row: a handle is read where its map is sampled
#define MATERIAL_TEX_(i) sampler2D((((i) & 1) == 0) ? uMaterialTex[gMaterialTex + ((i) >> 1)].xy : uMaterialTex[gMaterialTex + ((i) >> 1)].zw)
#define MATERIAL_LOAD() { const int materialIndex_ = MATERIAL_INDEX_; gMaterial = uMaterials[materialIndex_]; gMaterialTex = materialIndex_ * 6; }
#else
#define MATERIAL_LOAD() gMaterial = uMaterials[uMaterialIndex]
#endif
// The record read once, at the top of main (MATERIAL_LOAD): the accessors below are read all through the shading.
// Constant-initialised: Mesa's compiler can't see that main assigns it before any function reads it, and warns at
// every read (GL debug output, which the smoke and editor tests count as errors). The store is dead on NVIDIA.
MaterialRecord gMaterial = MaterialRecord(vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), uvec4(0u));
#define MATERIAL_ gMaterial
#define MATERIAL_FLAG_(bit) int((MATERIAL_.Flags.x >> (bit)) & 1u)

#define uBaseColor        (MATERIAL_.A.xyz)
#define uMetallic         (MATERIAL_.A.w)
#define uEmissiveColor    (MATERIAL_.B.xyz)
#define uRoughness        (MATERIAL_.B.w)
#define uUVTiling         (MATERIAL_.C.xy)
#define uUVOffset         (MATERIAL_.C.zw)
#define uDetailTiling     (MATERIAL_.D.xy)
#define uNormalStrength   (MATERIAL_.D.z)
#define uParallaxScale    (MATERIAL_.D.w)
#define uTriplanarScale   (MATERIAL_.E.x)
#define uTriplanarBreakup (MATERIAL_.E.y)
#define uAlphaCutoff      (MATERIAL_.E.z)
#define uTranslucency     (MATERIAL_.E.w)
#define uWindStrength     (MATERIAL_.F.x)
#define uWindFrequency    (MATERIAL_.F.y)
#define uWindFlutter      (MATERIAL_.F.z)
#define uWindHeight       (MATERIAL_.F.w)
#define uGrungeStrength   (MATERIAL_.G.x)
#define uGrungeScale      (MATERIAL_.G.y)
#ifdef _MATERIAL_BINDLESS
// The switches stay per-draw uniforms (MaterialTable::DrawsMerge's batch flags): read from a record through a
// per-command index, branches on them around fetches through per-command handles cost the small scenes' opaque pass
// ~25% of its GPU time. A batch that mixes materials mixes only those with the same switches.
uniform int uTriplanar, uAlphaClip, uNormalFlipY, uUseVertexColor, uWindVertexMask, uNoSpecularHighlights,
    uNoGlossyReflections, uReceiveDecals, uFoliage, uFoliageSurface, uMaterialSubstrate;
#else
// MaterialTable.cpp's flag bits.
#define uTriplanar            MATERIAL_FLAG_(0u)
#define uAlphaClip            MATERIAL_FLAG_(1u)
#define uNormalFlipY          MATERIAL_FLAG_(2u)
#define uUseVertexColor       MATERIAL_FLAG_(3u)
#define uWindVertexMask       MATERIAL_FLAG_(3u)
#define uNoSpecularHighlights MATERIAL_FLAG_(4u)
#define uNoGlossyReflections  MATERIAL_FLAG_(5u)
#define uReceiveDecals        MATERIAL_FLAG_(6u)
#define uFoliage              MATERIAL_FLAG_(7u)
#define uFoliageSurface       MATERIAL_FLAG_(7u)
#define uMaterialSubstrate    int(MATERIAL_.Flags.y)
#endif
#ifdef _MATERIAL_BINDLESS
// MaterialTable.cpp's map order (an absent map's handle is the 1x1 default its unit would hold).
// The has-map flags: switches too.
uniform int uHasAlbedoMap, uHasNormalMap, uHasMetallicRoughnessMap, uHasMetallicMap, uHasRoughnessMap, uHasAOMap,
    uHasEmissiveMap, uHasHeightMap, uHasDetailAlbedoMap, uHasDetailNormalMap, uHasGrungeMap;
#define uAlbedoMap            MATERIAL_TEX_(0)
#define uNormalMap            MATERIAL_TEX_(1)
#define uMetallicRoughnessMap MATERIAL_TEX_(2)
#define uMetallicMap          MATERIAL_TEX_(3)
#define uRoughnessMap         MATERIAL_TEX_(4)
#define uAOMap                MATERIAL_TEX_(5)
#define uEmissiveMap          MATERIAL_TEX_(6)
#define uHeightMap            MATERIAL_TEX_(7)
#define uDetailAlbedoMap      MATERIAL_TEX_(8)
#define uDetailNormalMap      MATERIAL_TEX_(9)
#define uGrungeMap            MATERIAL_TEX_(10)
#endif
#else
#define MATERIAL_LOAD()
#endif
