#version 460 core
#ifdef _FRAME_UBO_AVAILABLE
#define _FRAME_UBO 1 // the per-frame and per-view state from uniform buffers (FrameBlock.glsl)
#endif
#ifdef _MATERIAL_TABLE_AVAILABLE
#define _MATERIAL_TABLE 1 // the material's parameters from its record (MaterialTable.glsl)
#ifdef _MATERIAL_BINDLESS_AVAILABLE
#extension GL_ARB_bindless_texture : require
#define _MATERIAL_BINDLESS 1 // ...and its maps through bindless handles; a multi-draw mixes materials
#endif
#endif
in vec3 vWorldPos;
in vec3 vNormal;
in vec2 vUV;
in mat3 vTBN;
in vec4 vColor; // #113
in float vHidden; // ModelVertex.glsl: weight on camera-hidden bones
layout(location = 0) out vec4 FragColor;

// G-MB: the opaque multi-draw's per-copy state (GpuScene::ObjectState, binding 38), read while uSlotState is 1 (the
// per-draw hook sets it for batches reading the GPU scene; everything else binds the uniforms per draw): the GI volume
// mask (Head.xy, through GIVolumes.glsl's GI_MASK_LO/HI) and the reflection probes (Head.z of them: Probe[2j] centre +
// layer, Probe[2j + 1] half size + blend). _NO_SLOT_STATE: a GPU without the SSBO budget (GpuScene.h).
#ifndef _NO_SLOT_STATE
flat in uint vSlot;
struct SlotState {
    uvec4 Head;
    vec4 Probe[4];
};
layout(std430, binding = 38) readonly buffer SlotStateBlock { SlotState uSlotStates[]; };
uniform int uSlotState;
#define GI_MASK_LO (uSlotState == 1 ? int(uSlotStates[vSlot].Head.x) : uGIMaskLo)
#define GI_MASK_HI (uSlotState == 1 ? int(uSlotStates[vSlot].Head.y) : uGIMaskHi)
#endif

// Every uniform and shading function (lights, shadows, IBL): ModelShading.glsl.
#include "ModelShading.glsl"

// A normal map's tangent-space normal. A BC5 one (Texture.cpp EncodeNormalBC5) stores only x and y, so it
// samples with blue 0: z is rebuilt from the unit length. Three-channel maps keep their own z.
vec3 UnpackNormal(vec3 s) {
    vec3 n = s * 2.0 - 1.0;
    if (s.b == 0.0) n.z = sqrt(max(1.0 - dot(n.xy, n.xy), 0.0));
    return n;
}

// Clustered decals and the material's Grunge map (ApplyDecals, ApplyGrunge).
#include "ModelDecals.glsl"

#ifndef _MATERIAL_TABLE
uniform int   uFoliageSurface; // Material::Foliage (ModelDraw.cpp)
#endif

#include "Noise.glsl" // Ign

// Captured room cubes (ReflectionProbeCapture) hold the room's UNCLAMPED HDR radiance: a bare lamp or its glare is hundreds of times a
// lit wall. Reflected by a smooth metal that is a blown-out, wrongly coloured glow (the red room's bed frame and closet hardware),
// so the room cube's specular is capped per pixel at kRoomSpecClamp (HDR, scene units), colour kept.
const float kRoomSpecClamp = 4.0;
// ...and a metal in a lit room never reflects darker than this fraction of the room's own diffuse radiance at that spot (the box-projected
// cube of a whole floor can show a dark far wall to a sink basin in a lit kitchen: near-black chrome). Scaled by the room-cube weight.
const float kRoomSpecFloor = 0.4;
vec3 ClampRoomSpec(vec3 c) {
    float m = max(c.r, max(c.g, c.b));
    return m > kRoomSpecClamp ? c * (kRoomSpecClamp / m) : c;
}

void main() {
    MATERIAL_LOAD();
    if (vHidden > 0.5) discard; // a camera-hidden bone's part (Model::SetCameraHiddenBones)
    if (uLodFade != 0.0) {
        // Interleaved gradient noise: a fine, even dither for the LOD dissolve.
        float n = Ign(gl_FragCoord.xy);
        if (uLodFade > 0.0 ? n >= uLodFade : n < -uLodFade) discard;
    }
    // Triplanar mode skips the mesh's own UVs entirely (they're what's stretching), sampling
    // every map from world position/normal instead, normal maps included (whiteout-blended per
    // plane below).
    bool tri = uTriplanar == 1;
    vec3 triW = tri ? TriplanarWeights(normalize(vNormal)) : vec3(0.0);
    if (tri) TriplanarBreakupSetup(vWorldPos);
    // #102 — per-material UV tiling / offset, then parallax offset from a height map.
    vec2 uv = vUV * (uUVTiling == vec2(0.0) ? vec2(1.0) : uUVTiling) + uUVOffset;
    bool backFace = uDoubleSided == 1 && !gl_FrontFacing;
#ifndef _ENGINE_NO_PARALLAX // ShaderVariant.h: compiled out where Parallax Scale is 0
    if (uHasHeightMap == 1 && !tri && uParallaxScale > 0.0) {
        // Parallax occlusion mapping: march the view ray through the height field in tangent
        // space (more layers at grazing angles), then interpolate between the last two samples.
        vec3 Vt = normalize(transpose(vTBN) * (uViewPos - vWorldPos));
        if (backFace) Vt.z = -Vt.z;
        float layers = mix(24.0, 8.0, clamp(Vt.z, 0.0, 1.0));
        float layerStep = 1.0 / layers;
        vec2 delta = Vt.xy / max(Vt.z, 0.1) * uParallaxScale * layerStep;
        float layerDepth = 0.0;
        // The loop's trip count differs between neighbouring pixels, so texture()'s implicit derivatives
        // inside it are undefined (the mip level jumped: shimmer). Take them from the unshifted UV, once.
        vec2 uvDx = dFdx(uv), uvDy = dFdy(uv);
        float depthHere = 1.0 - textureGrad(uHeightMap, uv, uvDx, uvDy).r;
        vec2 cur = uv;
        for (int k = 0; k < 32 && layerDepth < depthHere; ++k) {
            cur -= delta;
            depthHere = 1.0 - textureGrad(uHeightMap, cur, uvDx, uvDy).r;
            layerDepth += layerStep;
        }
        vec2 prev = cur + delta;
        float after = depthHere - layerDepth;
        float before = (1.0 - textureGrad(uHeightMap, prev, uvDx, uvDy).r) - layerDepth + layerStep;
        float w = after / (after - before + 1e-5);
        uv = mix(cur, prev, clamp(w, 0.0, 1.0));
    }
#endif

    vec4 albedoSample = tri ? SampleTriplanar(uAlbedoMap, vWorldPos, triW, uTriplanarScale)
                             : texture(uAlbedoMap, uv);
    if (uUseVertexColor == 1) albedoSample.a *= vColor.a; // #113
    if (uAlphaClip == 1 && uHasAlbedoMap == 1 && albedoSample.a < uAlphaCutoff) discard; // #101
    vec3 albedo = (uHasAlbedoMap == 1 ? albedoSample.rgb : vec3(1.0)) * uBaseColor;
    if (tri) albedo *= TriplanarMacroTint();
    if (uUseVertexColor == 1) albedo *= vColor.rgb; // #113
    vec2 detailUV = vUV * (uDetailTiling == vec2(0.0) ? vec2(1.0) : uDetailTiling);
    // Detail albedo, Unity-style "x2" in linear space: 50% grey (0.2159 linear) leaves the colour unchanged.
    if (uHasDetailAlbedoMap == 1) albedo *= texture(uDetailAlbedoMap, detailUV).rgb * 4.6317;

    // #102 — glTF / Unity semantics: a map is SCALED by its factor (factor * texture), it no
    // longer replaces it. Materials saved before this carry factor 1 where a map is set (see
    // MaterialAsset / SceneSerializer), so they render exactly as before.
    float metallic = uMetallic;
    float roughness = uRoughness;
    if (uHasMetallicRoughnessMap == 1) {
        vec3 mr = (tri ? SampleTriplanar(uMetallicRoughnessMap, vWorldPos, triW, uTriplanarScale)
                       : texture(uMetallicRoughnessMap, uv)).rgb;
        roughness *= mr.g;
        metallic *= mr.b;
    } else {
        if (uHasRoughnessMap == 1) roughness *= (tri ? SampleTriplanar(uRoughnessMap, vWorldPos, triW, uTriplanarScale)
                                                      : texture(uRoughnessMap, uv)).r;
        if (uHasMetallicMap == 1) metallic *= (tri ? SampleTriplanar(uMetallicMap, vWorldPos, triW, uTriplanarScale)
                                                    : texture(uMetallicMap, uv)).r;
    }
    float ao = uHasAOMap == 1 ? (tri ? SampleTriplanar(uAOMap, vWorldPos, triW, uTriplanarScale)
                                      : texture(uAOMap, uv)).r : 1.0;
    // A garment's inside (a collar's, a tucked shirt's past the waistband) is lit by what little gets in:
    // lit like the outside it read as a bright band.
    if (backFace && uClothInterior == 1) { albedo *= 0.3; ao *= 0.4; }

    vec3 N = normalize(vNormal);
    if (tri && uHasNormalMap == 1) {
        // Triplanar: each axis plane's tangent normal, sampled at the same world UVs as
        // SampleTriplanar, whiteout-blended onto the surface normal swizzled into that plane,
        // then swizzled back to world space (Golus, "Normal Mapping for a Triplanar Shader").
        // The mesh UVs and TBN would stretch it over a scaled plane, out of step with the albedo.
        vec3 n0 = backFace ? -N : N;
        float strength = uNormalStrength > 0.0 ? uNormalStrength : 1.0;
        vec3 tx = UnpackNormal(texture(uNormalMap, vWorldPos.zy * uTriplanarScale).rgb);
        vec3 ty = UnpackNormal(TriplanarTop(uNormalMap, vWorldPos.xz * uTriplanarScale).rgb);
        vec3 tz = UnpackNormal(texture(uNormalMap, vWorldPos.xy * uTriplanarScale).rgb);
        if (uNormalFlipY == 1) { tx.y = -tx.y; ty.y = -ty.y; tz.y = -tz.y; }
        tx.xy *= strength; ty.xy *= strength; tz.xy *= strength;
        tx = vec3(tx.xy + n0.zy, abs(tx.z) * n0.x);
        ty = vec3(ty.xy + n0.xz, abs(ty.z) * n0.y);
        tz = vec3(tz.xy + n0.xy, abs(tz.z) * n0.z);
        N = normalize(tx.zyx * triW.x + ty.xzy * triW.y + tz.xyz * triW.z);
    } else if (uHasNormalMap == 1 || uHasDetailNormalMap == 1) {
        // #102 — strength (scales the tangent-space slope), DirectX green flip, and a detail
        // normal map combined with whiteout blending.
        vec3 tn = uHasNormalMap == 1 ? UnpackNormal(texture(uNormalMap, uv).rgb) : vec3(0.0, 0.0, 1.0);
        if (uNormalFlipY == 1) tn.y = -tn.y;
        if (uHasDetailNormalMap == 1) {
            vec3 dn = UnpackNormal(texture(uDetailNormalMap, detailUV).rgb);
            if (uNormalFlipY == 1) dn.y = -dn.y;
            tn = vec3(tn.xy + dn.xy, tn.z * dn.z);
        }
        tn.xy *= uNormalStrength > 0.0 ? uNormalStrength : 1.0;
        // A back face is the same thin sheet seen from behind: its normal is the front's perturbed normal turned
        // round, bumps and all. (Flipping only the TBN's normal mirrored the bumps instead, and with a strong normal
        // map tipped whole patches of a leaf's underside away from the viewer - lit by nothing, near-black.)
        N = normalize(vTBN * tn);
        if (backFace) N = -N;
    } else if (backFace) {
        N = -N;
    }
    // A two-sided sheet is only ever seen from the side it faces: a normal-mapped normal that still turns away from
    // the viewer (a strong map at a grazing view) is bent back to the view's horizon instead of going unlit.
    if (uDoubleSided == 1 && !tri) {
        vec3 Vn = normalize(uViewPos - vWorldPos);
        float nv = dot(N, Vn);
        if (nv < 0.02) N = normalize(N + Vn * (0.02 - nv));
    }
    // Cover layer (moss / snow): up-facing surfaces take the second material, its edge broken up by the cover's height.
    // Skipped (with its three fetches) where the weight is zero and beyond ~100 m, where the base layer carries on alone.
#ifdef _COVER
    {
        vec3 upN = backFace ? -normalize(vNormal) : normalize(vNormal);
        float covDist = length(vWorldPos - uViewPos);
        vec2 cuv = vWorldPos.xz * uCoverScale;
        vec2 cdx = dFdx(cuv), cdy = dFdy(cuv);
        float coverBase = (upN.y - uCoverThreshold) * uCoverSharpness * 0.25;
        if (covDist < 110.0 && coverBase + uCoverHeight * 0.1 > 0.0) {
            vec4 cm = textureGrad(uCoverMaskMap, cuv, cdx, cdy);
            float cw = clamp(coverBase + (cm.r - 0.5) * uCoverHeight * 0.1 * uCoverSharpness * 0.25 + 0.0, 0.0, 1.0)
                       * uCoverStrength * (1.0 - smoothstep(60.0, 110.0, covDist));
            if (cw > 0.0) {
                vec3 ca = textureGrad(uCoverAlbedoMap, cuv, cdx, cdy).rgb;
                vec3 ct = UnpackNormal(textureGrad(uCoverNormalMap, cuv, cdx, cdy).rgb);
                albedo = mix(albedo, ca, cw);
                roughness = mix(roughness, 1.0 - cm.b, cw);
                ao = mix(ao, cm.g, cw);
                metallic *= 1.0 - cw;
                vec3 cn = normalize(vec3(N.x + ct.x, N.y * ct.z, N.z + ct.y));
                N = normalize(mix(N, cn, cw));
            }
        }
    }
#endif
    // Material -> Grunge -> decals -> lighting (docs/DECALS.md).
    vec3 geoN = backFace ? -normalize(vNormal) : normalize(vNormal);
    // This fragment's froxel, once: the decal list and the light loop below both read it.
    bool clustered = uClusterEnabled == 1;
    uint cluster = clustered ? clusterIndex() : 0u;
    // The surface's footprint, here in uniform control flow: Grunge's substrate and every decal's gradients use it
    // inside branches and the per-fragment decal loop, where implicit derivatives are undefined.
    vec3 dpx = dFdx(vWorldPos), dpy = dFdy(vWorldPos);
#ifndef _ENGINE_NO_GRUNGE // ShaderVariant.h: Grunge Strength 0, where ApplyGrunge returns at once
    ApplyGrunge(albedo, N, roughness, metallic, ao, geoN, dpx, dpy);
#endif
    vec3 decalEmissive = vec3(0.0);
#ifndef _ENGINE_NO_DECALS // ShaderVariant.h: no clustered decal in this view
    ApplyDecals(albedo, N, roughness, metallic, ao, decalEmissive, geoN, cluster, dpx, dpy);
#endif

    // --- Debug draw modes (#236 R2; 4-7 the F7 light views) ---
#ifndef _ENGINE_NO_DEBUG_VIEW // ShaderVariant.h: the view draws no debug mode
    if (uDebugView == 4) albedo = vec3(0.75); // Lighting only: lit as usual on a flat grey
    if (uDebugView != 0 && uDebugView != 4 && uDebugView != 8) { // 8 GI only: drawn at the ambient term
        if (uDebugView == 5) {            // Albedo
            FragColor = vec4(albedo, 1.0);
        } else if (uDebugView == 6) {     // Roughness (red) / Metallic (green)
            FragColor = vec4(roughness, metallic, 0.0, 1.0);
        } else if (uDebugView == 7) {     // Light complexity: this froxel's point + spot count, blue 0 -> red 16+
            float n = clustered ? float(uClusterRange[cluster].count) : 0.0;
            float t = clamp(n / 16.0, 0.0, 1.0);
            vec3 heat = t < 0.5 ? mix(vec3(0.05, 0.1, 0.5), vec3(0.1, 0.9, 0.3), t * 2.0) : mix(vec3(0.1, 0.9, 0.3), vec3(1.0, 0.15, 0.1), t * 2.0 - 1.0);
            FragColor = vec4(n == 0.0 ? vec3(0.03) : heat, 1.0);
        } else {                          // 1 = Normals
            FragColor = vec4(N * 0.5 + 0.5, 1.0);
        }
        return;
    }
#endif


    // #102 — the map is TINTED by Emissive Color x Strength (uEmissiveColor carries both), the
    // same as Unity and glTF; it used to replace them, so the colour/strength controls did
    // nothing once a map was assigned.
    vec3 emissiveEarly = uHasEmissiveMap == 1 ? (tri ? SampleTriplanar(uEmissiveMap, vWorldPos, triW, uTriplanarScale)
                                                      : texture(uEmissiveMap, uv)).rgb * uEmissiveColor : uEmissiveColor;
    emissiveEarly += decalEmissive;
    if (uUnlit == 1) {
        vec3 flatColor = albedo + emissiveEarly;
        FragColor = vec4(uApplyTonemap == 1 ? pow(flatColor, vec3(1.0 / 2.2)) : flatColor, 1.0);
        return;
    }

    vec3 V = normalize(uViewPos - vWorldPos);
    vec3 F0 = mix(vec3(0.04), albedo, metallic);

#ifdef _ANISO
    float anisoAngle = uAnisotropyRotation * 6.28318530718;
    float anisoC = cos(anisoAngle), anisoS = sin(anisoAngle);
    vec3 anisoT = anisoC * vTBN[0] + anisoS * vTBN[1];
    vec3 anisoB = -anisoS * vTBN[0] + anisoC * vTBN[1];
#endif
#ifdef _SUBSURFACE
    vec3 LoSSS = vec3(0.0);
    float sssThickness = uThickness;
    if (uHasThicknessMap == 1) sssThickness *= texture(uThicknessMap, uv).r;
#endif

    vec3 Lo = vec3(0.0);

    // Directional lights are not clustered (infinite extent) — one cheap pass for type 0.
    // Packed at the front of uLights[] (#188), so this loops exactly uDirectionalCount entries
    // instead of scanning the whole buffer and skipping non-directional ones by type.
    for (uint i = 0u; i < uDirectionalCount; ++i) {
        if (!LightAffects(i)) continue; // #203
        vec3 L = normalize(-uLights[i].DirCutoff.xyz); // DirCutoff.xyz travels forward; L points back
        // #102 — only the directional light that owns the cascade map samples it (Params.y 0);
        // any other directional used to be shadowed by the primary sun's map.
        // One cascade lookup per pixel, from whichever side the sun is on. Lit from the front, every
        // lobe below carries a clamped N.L and the leaf transmission's max(-N.L) is zero; lit from
        // behind, only the transmission can see the sun, and it wants the lookup biased toward it
        // (along -N). So a sun-facing surface samples along N, a translucent back-lit one along -N,
        // and the rest skip the soft PCF altogether - and the shader carries one inlined copy of
        // it instead of two. Subsurface wraps light past the terminator, so it keeps both lookups.
        bool sunShadowed = uLights[i].Params.y >= 0.0;
#ifdef _SUBSURFACE
        vec3 radiance = uLights[i].ColorRange.rgb * (sunShadowed ? SunShadow(vWorldPos, N, L) * CloudShadow(vWorldPos) : 1.0);
#else
        bool sunFront = dot(N, L) > 0.0;
        float sunVis = 1.0;
        if (sunShadowed)
            sunVis = (sunFront || uTranslucency > 0.0) ? SunShadow(vWorldPos, sunFront ? N : -N, L) * CloudShadow(vWorldPos) : 0.0;
        vec3 radiance = uLights[i].ColorRange.rgb * sunVis;
#endif
#ifdef _ANISO
        Lo += ShadeLightAniso(N, V, L, radiance, albedo, F0, metallic, roughness, anisoT, anisoB);
#else
        Lo += ShadeLight(N, V, L, radiance, albedo, F0, metallic, roughness);
#endif
        if (uTranslucency > 0.0) {
            // Leaf transmission: the sun behind the surface (the normal already faces the viewer, so a two-sided leaf
            // seen from either side works). Shadowed with the bias pushed TOWARD the sun - the usual bias along N
            // would put the lookup behind the leaf's own shadow caster. Brighter when looking toward the sun.
            float back = max(dot(-N, L), 0.0);
            float fwd = pow(max(dot(-V, L), 0.0), 3.0);
#ifdef _SUBSURFACE
            vec3 rad = uLights[i].ColorRange.rgb * (sunShadowed ? SunShadow(vWorldPos, -N, L) * CloudShadow(vWorldPos) : 1.0);
#else
            vec3 rad = radiance; // back-lit: radiance was looked up along -N above
#endif
            // A thin leaf transmits about what it reflects: Translucency 1 lights the back as the sun lights the front
            // (it was 0.35 of that, and a leaf seen from below stayed dark at noon), plus the forward-scatter glow.
            Lo += albedo * rad * (back * (1.0 + 1.4 * fwd) * uTranslucency / PI);
        }
#ifdef _SUBSURFACE
        // Wrap the base diffuse and accumulate back-lit transmission for directional lights.
        float wrapDot = WrappedDiffuse(dot(N, L), 0.5);
        Lo += (uSubsurfaceColor * albedo / PI) * radiance * wrapDot;
        LoSSS += SubsurfaceTransmission(N, L, radiance, sssThickness);
#endif
    }

    // Point + spot lights: this fragment's froxel list when clustering is active (#120),
    // otherwise every light (offscreen preview path, no compute pass).
    // One loop for both: the light index comes from the froxel's list or straight from uLights.
#ifndef _ENGINE_NO_LOCAL_LIGHTS // ShaderVariant.h: the frame has no point or spot light
    uint lightOffset = 0u;
    uint lightCount = uLightCount;
    if (clustered) {
        lightOffset = uClusterRange[cluster].offset;
        lightCount = uClusterRange[cluster].count;
    }
    for (uint j = 0u; j < lightCount; ++j) {
        uint li = clustered ? uClusterLightIndices[lightOffset + j] : j;
        if (!clustered && int(uLights[li].PositionType.w) == 0) continue; // the sun is shaded above
        if (!LightAffects(li)) continue; // #203
        vec3 L, radiance;
        if (!PointSpotLight(li, N, geoN, L, radiance)) continue;
#ifdef _ANISO
        Lo += ShadeLightAniso(N, V, L, radiance, albedo, F0, metallic, roughness, anisoT, anisoB);
#else
        Lo += ShadeLight(N, V, L, radiance, albedo, F0, metallic, roughness);
#endif
#ifdef _SUBSURFACE
        LoSSS += SubsurfaceTransmission(N, L, radiance, sssThickness);
#endif
    }
#endif


    // PR15 — SSAO: sample the blurred occlusion map at this fragment's screen position.
    // ssaoFactor == 1.0 when SSAO is off (uSSAOEnabled == 0, the GL default) — no change.
    // uSSAOEnabled 2: the map also holds the screen-space GI (Ssao::SetSsgi): RGB the near-field bounce, A the occlusion.
    vec4 ssaoSample = uSSAOEnabled >= 1 ? texture(uSSAOMap, gl_FragCoord.xy / uScreenSize) : vec4(1.0);
    float ssaoFactor = uSSAOEnabled >= 1
        ? pow(uSSAOEnabled == 2 ? ssaoSample.a : ssaoSample.r, uSSAOIntensity > 0.0 ? uSSAOIntensity : 1.0)
        : 1.0;
    // The bounce from what is on screen nearby. It replaces the probes' light on the rays that hit something (A has
    // already taken those out), so it is added after the occlusion, never under it.
    const vec3 ssgi = uSSAOEnabled == 2 ? ssaoSample.rgb : vec3(0.0);
    vec3 ssgiDiffuse = vec3(0.0); // kD * albedo * ssgi * ao, set with the IBL ambient below

    // Ambient. With IBL probes bound (#196) this is the standard split-sum approximation:
    // a direction-dependent diffuse term from the cosine-convolved irradiance cube, plus a
    // specular term from the roughness-mipped prefiltered cube scaled by the BRDF LUT's
    // (scale, bias) on F0. Purely ADDITIVE with the direct lighting in Lo above - nothing
    // about the Cook-Torrance path changed, so directly lit surfaces shade exactly as before
    // and only what used to be a flat vec3(0.03) is different. Without probes (the offscreen
    // preview renderers, which have no sky to bake from) it falls back to that old constant.
    vec3 ambient;
    if (uIBLEnabled == 1) {
        float NdotV = max(dot(N, V), 0.0);
        vec3 F = FresnelSchlickRoughness(NdotV, F0, roughness);
        // Metals have no diffuse; what isn't reflected is what's left to scatter.
        vec3 kD = (1.0 - F) * (1.0 - metallic);

        // The sky's irradiance, scaled by the scene's Ambient intensity. Inside a captured room probe the probe's own
        // cube replaces it below: indoors the open sky is not what lights a wall.
        vec3 irradiance = texture(uIrradianceMap, N).rgb * uIBLIntensity;
        // A translucent leaf is lit through as well: what lights its other side (-N) shows on this one. Seen from
        // below, a double-sided leaf's normal faces the dark ground, and with only the sun's transmission below its
        // underside went near-black against a bright sky.
        if (uTranslucency > 0.0) irradiance += texture(uIrradianceMap, -N).rgb * uIBLIntensity * uTranslucency;
        const vec3 skyIrradiance = irradiance; // before a room probe's stand-in replaces it (GI below)

        vec3 R = reflect(-V, N);
        vec3 prefiltered = textureLod(uPrefilteredMap, R, roughness * uIBLSpecularMaxLod).rgb;
        // How much of `prefiltered` came from a captured room's own cube (0..1). The sky's Ambient intensity scales the
        // SKY's specular only: a room cube is the scene's own radiance (lamps, lit walls), so scaling it by 0.08 left every
        // metal and mirror in a lit room near black (the kitchen sink, the bathroom mirrors).
        float roomSpecW = 0.0;
#ifdef _REFLECTION_PROBES
        // Parallax box projection: for each bound probe, clip R to the probe box and sample
        // the sky specular cube with the corrected direction, then blend by weight.
        // Zero probes → uProbeCount == 0 → falls through to the sky sample above.
        // This draw's probes: the uniforms, or the copy's own (G-MB slot state, the same values).
        int probeCount = uProbeCount;
        vec3 probeCenter[2] = vec3[2](uProbeCenter[0], uProbeCenter[1]);
        vec3 probeHalfSize[2] = vec3[2](uProbeHalfSize[0], uProbeHalfSize[1]);
        float probeBlend[2] = float[2](uProbeBlend[0], uProbeBlend[1]);
        int probeLayer[2] = int[2](uProbeLayer[0], uProbeLayer[1]);
#ifndef _NO_SLOT_STATE
        if (uSlotState == 1) {
            probeCount = int(uSlotStates[vSlot].Head.z);
            for (int pj = 0; pj < 2; ++pj) {
                vec4 a = uSlotStates[vSlot].Probe[2 * pj], b = uSlotStates[vSlot].Probe[2 * pj + 1];
                probeCenter[pj] = a.xyz;
                probeLayer[pj] = int(a.w);
                probeHalfSize[pj] = b.xyz;
                probeBlend[pj] = b.w;
            }
        }
#endif
        if (probeCount > 0) {
            vec3 blendedPrefilter = vec3(0.0);
            vec3 roomIrradiance = vec3(0.0);
            float roomW = 0.0;
            for (int pi = 0; pi < probeCount; ++pi) {
                // Lagarde's box intersection: find t where R exits the probe box.
                vec3 rInv = vec3(
                    abs(R.x) > 1e-6 ? 1.0 / R.x : (R.x >= 0.0 ? 1e6 : -1e6),
                    abs(R.y) > 1e-6 ? 1.0 / R.y : (R.y >= 0.0 ? 1e6 : -1e6),
                    abs(R.z) > 1e-6 ? 1.0 / R.z : (R.z >= 0.0 ? 1e6 : -1e6));
                vec3 rbmax = (probeCenter[pi] + probeHalfSize[pi] - vWorldPos) * rInv;
                vec3 rbmin = (probeCenter[pi] - probeHalfSize[pi] - vWorldPos) * rInv;
                vec3 rbminmax;
                rbminmax.x = (R.x >= 0.0) ? rbmax.x : rbmin.x;
                rbminmax.y = (R.y >= 0.0) ? rbmax.y : rbmin.y;
                rbminmax.z = (R.z >= 0.0) ? rbmax.z : rbmin.z;
                float fa = max(min(min(rbminmax.x, rbminmax.y), rbminmax.z), 0.0);
                vec3 intersect = vWorldPos + R * fa;
                vec3 correctedR = normalize(intersect - probeCenter[pi]);
                // Lagarde's box projection holds only for a point inside the box. Outside it (the porch, outside the House
                // probe) the far-slab distance flips between a real hit and 0 where R crosses an axis plane, and for a
                // floor, ceiling or wall that is where the view ray is parallel to it: a hard shade line through the
                // camera's own position that followed the player along the porch. Fade to the plain R over the box's
                // outer 15% so the correction is continuous everywhere and gone outside.
                {
                    vec3 qb = abs(vWorldPos - probeCenter[pi]) / max(probeHalfSize[pi], vec3(1e-3));
                    vec3 m = mix(R, correctedR, 1.0 - smoothstep(0.85, 1.0, max(qb.x, max(qb.y, qb.z))));
                    correctedR = dot(m, m) > 1e-6 ? normalize(m) : R;
                }
                // A captured room's cube only lights a surface that faces INTO the room: the siding outside a probe's box
                // (or inside its core, as the front wall inside the House probe) looks away from the probe's centre and keeps
                // the sky's - the room's lit interior is not what an exterior wall sees. roomFace is 1 facing the centre, 0
                // looking away (a smooth step on the angle, per pixel). Leaves keep the sky's: a canopy's inside never sees
                // the lit street the probe saw, and the room's average on every leaf greyed the night trees.
                float roomFace = 0.0;
                if (probeLayer[pi] >= 0 && uFoliageSurface == 0 && uGIBake == 0) {
                    vec3 toCentre = probeCenter[pi] - vWorldPos;
                    roomFace = smoothstep(-0.15, 0.05, dot(N, toCentre) / max(length(toCentre), 1e-3));
                }
                vec3 probeSpec = textureLod(uPrefilteredMap, correctedR, roughness * uIBLSpecularMaxLod).rgb;
                if (roomFace > 0.0)
                    probeSpec = mix(probeSpec, ClampRoomSpec(textureLod(uProbeCubes, vec4(correctedR, float(probeLayer[pi])), roughness * uIBLSpecularMaxLod).rgb), roomFace);
                blendedPrefilter += probeSpec * probeBlend[pi];
                roomSpecW += probeBlend[pi] * roomFace;
                // Room diffuse (a stand-in for baked GI): the captured room's widest GGX mip along N is close to its
                // cosine-weighted irradiance - the lamps, the lit walls and the windows, not the open sky. It is the
                // scene's own radiance, so the sky's Ambient intensity does not scale it. Full weight in the box's
                // core, fading to the sky's over its outer 20% so an outdoor neighbour shows no seam.
                if (roomFace > 0.0) {
                    vec3 q = abs(vWorldPos - probeCenter[pi]) / max(probeHalfSize[pi], vec3(1e-3));
                    float inBox = (1.0 - smoothstep(0.8, 1.0, max(q.x, max(q.y, q.z)))) * roomFace;
                    if (inBox > 0.0) {
                        vec3 roomIrr = textureLod(uProbeCubes, vec4(N, float(probeLayer[pi])), uIBLSpecularMaxLod).rgb;
                        roomIrradiance += roomIrr * probeBlend[pi] * inBox;
                        roomW += probeBlend[pi] * inBox;
                    }
                }
            }
            prefiltered = blendedPrefilter;
            if (roomW > 0.0) irradiance = irradiance * (1.0 - roomW) + roomIrradiance;
        }
#endif
        // Baked bounce light (GI Volumes, GIVolumes.glsl). Inside a volume it takes over from the room probe's diffuse
        // stand-in above (both are the room's bounce: never both), and adds to the sky's ambient - or, in a volume with
        // an Outside layer (moon, sun and sky baked through the windows), replaces that too. Faded at the box faces.
        {
            float giFade, giSky;
            vec3 gi = SampleGIOffset(vWorldPos, N, geoN, giFade, giSky);
            if (giFade > 0.0) irradiance = mix(irradiance, skyIrradiance * (1.0 - giSky) + gi, giFade);
#ifndef _ENGINE_NO_DEBUG_VIEW
            if (uDebugView == 8) { // GI only: the baked bounce on flat grey, with its SSAO
                FragColor = vec4((gi * giFade * ssaoFactor + ssgi) * 0.75, 1.0);
                return;
            }
#endif
        }
        vec2 ab = texture(uBrdfLut, vec2(NdotV, roughness)).rg;
        vec3 specW = F * ab.x + ab.y;
        // Room-cube specular only (roomSpecW is 0 on the sky's share): a floor of the local diffuse radiance, and Lagarde's specular
        // occlusion from the material AO, so a corner or under-bed metal does not mirror the lit room at full strength.
        // Both act on the blended prefiltered by the room-cube weight: exact at k = 0 / 1, approximate in the blend zone.
        float roomSpecK = clamp(roomSpecW, 0.0, 1.0);
        if (roomSpecK > 0.0) {
            prefiltered = mix(prefiltered, max(prefiltered, irradiance * kRoomSpecFloor), roomSpecK);
            float specAO = clamp(pow(NdotV + ao, exp2(-16.0 * roughness - 1.0)) - 1.0 + ao, 0.0, 1.0);
            // Lagarde's term REPLACES the material ao for this share (ambient multiplies everything by ao below).
            prefiltered *= mix(1.0, specAO / max(ao, 1e-3), roomSpecK);
        }
        vec3 specularIBL = uNoGlossyReflections == 1 ? vec3(0.0) : prefiltered * specW;

        vec3 diffuseIBL = irradiance * albedo; // already in Ambient-intensity terms (see above)
        const float specIntensity = mix(uIBLIntensity, 1.0, clamp(roomSpecW, 0.0, 1.0)); // the sky's share keeps Ambient intensity
        ambient = (kD * diffuseIBL + specularIBL * specIntensity) * ao;
        ssgiDiffuse = kD * albedo * ssgi * ao;
    } else {
        ambient = vec3(0.03) * albedo * ao;
    }
    ambient = ambient * ssaoFactor + ssgiDiffuse;
    vec3 emissive = emissiveEarly;
    if (uGIBake == 1) emissive *= uGIBakeEmissive;

    vec3 color = ambient + Lo + emissive;
#ifdef _SUBSURFACE
    color += LoSSS;
#endif
    color = ApplyAerialPerspective(color);
    color = ApplyVolumetricFog(color); // the air nearest the eye goes on last

    if (uApplyTonemap == 1) {
        color = color / (color + vec3(1.0)); // Reinhard tonemap
        color = pow(color, vec3(1.0 / 2.2)); // gamma correct
    }
    // else: leave linear HDR for the shared Tonemapper pass.

    // #102 — the albedo map's alpha drives transparency too (a PNG with alpha fades where it's
    // transparent), multiplied by the material's Opacity.
    float surfaceAlpha = uOpacity * (uHasAlbedoMap == 1 ? albedoSample.a : 1.0);
    FragColor = vec4(color, uAlphaBlend != 0 ? surfaceAlpha : 1.0);
    // GI bake: a one-sided surface seen from behind means the probe is inside a wall or a piece of furniture.
    if (uGIBake == 1 && uDoubleSided == 0 && !gl_FrontFacing) FragColor = vec4(0.0);
}
// OIT (order-independent transparency) is explicitly out of scope for PR 9.
// Transparent materials use back-to-front painter's algorithm via the transparent draw list.
