#pragma once
// The material table (Renderer/MaterialTable.h): the model programs read their material's scalar parameters from one
// uniform buffer instead of per-draw uniforms. A program compiled with _MATERIAL_TABLE (ModelVertex / ModelFragment, when the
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
    uvec4 Flags; // x: the bits below
};
layout(std140, binding = 5) uniform MaterialBlock { MaterialRecord uMaterials[MATERIAL_TABLE_CAPACITY]; };
uniform int uMaterialIndex; // this draw's record (0: the default material)
// The record read once, at the top of main (MATERIAL_LOAD): the accessors below are read all through the shading.
MaterialRecord gMaterial;
#define MATERIAL_LOAD() gMaterial = uMaterials[uMaterialIndex]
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
#else
#define MATERIAL_LOAD()
#endif
