#pragma once
// The per-frame and per-view state of the model programs (ModelVertex / ModelFragment, so every program the
// material shaders compile), as two uniform buffers instead of ~60 uniforms set on each program every view. Mirrors
// Renderer/FrameUniforms.h (std140), which fills them; the members keep the old uniform names, so the shading code
// reads them unchanged. A program compiled without _FRAME_UBO (the engine sets _FRAME_UBO_AVAILABLE, and the two model
// stages turn it into this) keeps the uniforms: grass, impostors and effect sprites, which light through
// ModelShading.glsl, still get them set one by one.
#ifdef _FRAME_UBO
// Once a frame: the shadow maps' own data, the same for every view.
layout(std140, binding = 7) uniform FrameBlock {
    mat4  uShadowMatrices[4];
    vec4  uCascadeSplits;           // per-cascade far distance, view space (positive)
    vec4  uShadowTexelWorld;        // world units per shadow texel, per cascade (#117)
    mat4  uSpotShadowVP[16];
    vec3  uSpotShadowPos[16];
    float uSpotShadowFar[16];
    float uSpotShadowHalfTan[16];   // tan(half-FOV) of each spot's map: the world texel footprint at distance d is 2*d*halfTan/res (#134)
    float uSpotShadowBias[16];      // per-light x depth bias   (#140 phase 2, default 1.0)
    float uSpotShadowNormalBias[16];// per-light x normal offset
    float uSpotShadowSoftness[16];  // PCF radius in spot-map texels (SpotShadowMap::KernelTexels), 0 = hard
    float uSpotShadowWeight[16];    // 0..1: the slot's shadow fading in or out (LightGather, GI Phase 1)
    float uPointShadowFar[12];
    float uPointShadowBias[12];
    float uPointShadowNormalBias[12];
    float uPointShadowSoftness[12]; // PCF radius in cube texels (PointShadowMap::KernelTexels), 0 = hard (S2)
    float uPointShadowWeight[12];
    float uShadowSoftness;          // PCF kernel radius in shadow-map texels (from the sun's angular size); 0 = hard
    float uSunShadowBias;           // x the sun's texel-proportional depth bias
    float uSunShadowNormalBias;     // x the sun's normal-offset term
    float uShadowMapResolution;     // known CPU-side (CascadedShadowMap::Configure) (#190)
    float uSpotShadowMapResolution; // (SpotShadowMap::Configure)
    float uPointShadowMapResolution;// (PointShadowMap::Configure)
    int   uShadowCascadeCount;
    int   uFramePad0;
};
// Per view: the camera, what this view has (shadows, sky, fog, clusters, decals) and how it ends.
layout(std140, binding = 8) uniform ViewBlock {
    mat4  uView;
    mat4  uProj;
    mat4  uVolViewProj;             // the froxel fog's own projection (the view-model sub-pass still finds its froxel)
    vec4  uAerialViewport;          // x, y, width, height of this view in the framebuffer
    vec4  uCloudShadowParams;       // xy = world XZ at the map's centre, z = 1 / world extent, w = sea level Y
    vec4  uVolParams;               // x = near, y = 1 / ln(far / near), z = slices, w = pixels per froxel column
    vec4  uClusterZParams;          // (near, far, GZ/ln(far/near), -GZ*ln(near)/ln(far/near))
    vec3  uViewPos;
    int   uDebugView;               // #236 R2 scene-view debug modes
    vec3  uCloudShadowLightDir;
    int   uAerialOn;
    vec2  uClusterScreenSize;
    vec2  uScreenSize;              // viewport size in pixels (SSAO's screen uv)
    float uAerialInvRange;          // 1 / world distance covered by the aerial volume's last slice
    float uIBLIntensity;            // scene's Ambient intensity control (World::SkyAmbientIntensity)
    float uIBLSpecularMaxLod;       // kSpecularMips - 1
    float uGIBakeEmissive;
    int   uVolOn;
    int   uCloudShadowOn;
    int   uClusterEnabled;
    int   uShadowEnabled;
    int   uSpotShadowCount;         // arrays above are sized to SpotShadowMap::kMaxSpots (#110)
    int   uPointShadowCount;        // ... PointShadowMap::kMaxPoints
    int   uIBLEnabled;
    int   uGIBake;
    int   uDecalCount;              // visible decals this view; 0 skips the decal code in one uniform branch
    int   uSubstrateOn;             // the substrate table and its arrays are bound (views that prepared decals)
    int   uUnlit;
    int   uApplyTonemap;            // 0: linear HDR for the shared tonemap pass; 1: a preview that tonemaps itself
    float uSSAOIntensity;           // #160: exponent on the occlusion; <= 0 means 1
    int   uViewPad0;
    int   uViewPad1;
    int   uViewPad2;
};
#endif
