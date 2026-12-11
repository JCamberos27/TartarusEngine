#pragma once
// ModelDraw.cpp's per-program uniform locations (not a public header).

#include "Shader.h"

namespace ModelInternal {

// #194: per-material uniform locations for one Draw() call, resolved ONCE before the per-mesh
// loop (below) instead of re-hashing all these literal names for every mesh of every model.
struct MaterialLocs {
    int baseColor, metallic, roughness, emissiveColor, triplanar, triplanarScale, triplanarBreakup;
    int hasAlbedo, albedoMap;
    int hasNormal, normalMap;
    int hasMetallicRoughness, metallicRoughnessMap;
    int hasMetallic, metallicMap;
    int hasRoughness, roughnessMap;
    int hasAO, aoMap;
    int hasEmissive, emissiveMap;
    int alphaClip, alphaCutoff; // #101
    int hasHeight, heightMap, hasDetailAlbedo, detailAlbedoMap, hasDetailNormal, detailNormalMap; // #102
    int hasGrunge, grungeMap; // docs/DECALS.md
    // DrawDepthOnly (the shadow / depth pre-pass programs).
    int uvTiling, uvOffset, depthAlbedo, alphaTest;
    // SetSurfaceOptions / SetFoliageUniforms and the per-draw uniforms of the multi-program draw: resolved here too, so
    // a material bind does no name lookups at all (a forest binds a few thousand a frame).
    int normalStrength, normalFlipY, doubleSided, useVertexColor, noSpecularHighlights, noGlossyReflections;
    int parallaxScale, detailTiling, grungeStrength, grungeScale, receiveDecals, foliageSurface;
    int materialIndex; // MaterialTable.glsl uMaterialIndex: -1 when no stage reads the material table
    // Some stage still declares the scalar uniforms (a project fragment stage beside ModelVertex's table read): they
    // are set as well as the index.
    bool scalarUniforms;
    // The maps are bindless handles in the table (MaterialTable::MapsBindless and every stage on the table): BindMaterial
    // binds none. uDrawBase: a multi-draw's first command, for its per-command records (-1: a single draw).
    bool bindlessMaps;
    int drawBase;
    int materialSubstrate, foliage, windVertexMask, translucency, windStrength, windFrequency, windFlutter, windHeight;
    int opacity, clothInterior, model, normalMatrix;
    // Skin.glsl: 0 static / 1 skinned / 2 skinned with camera-hidden bones, and the hidden bones' bits.
    int useSkinning, hideBoneMask, hideCollapse, hideSlot;
    int viewModelDepth; // Skin.glsl uViewModelDepth (Model::SetViewModelDepth)
    int viewModelScale; // Skin.glsl uViewModelScale (Model::SetViewModelScale)
    int viewModelBones, viewModelBoneMask; // Skin.glsl uViewModelBones / uViewModelBoneMask (Model::SetViewModelBones)
};

// The program's MaterialLocs, resolved once and kept on the Shader (Shader::LocationBlock).
const MaterialLocs& CachedMaterialLocs(Shader& shader);

} // namespace ModelInternal
