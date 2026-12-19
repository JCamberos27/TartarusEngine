#pragma once
// A scene's render and post settings: the physical sky, exposure and tone curve, MSAA, SSAO,
// bloom, grading, volumetric fog and shadows. Scene-authored (saved
// in the scene file); World::Render holds the live scene's.
#include <glm/glm.hpp>
#include "SkySettings.h"

struct SceneRenderSettings {
    // Multiplier on the image-based ambient term the sky probes produce (#196). 1.0 is the
    // physically-consistent value: a surface fully open to a sky of radiance L receives L.
    // Pulls the ambient back (or up) without changing the sky itself. Purely a shader uniform:
    // changing it does NOT rebake the probes.
    float SkyAmbientIntensity{1.0f};

    // Engine light units per candela, for lights whose brightness comes from their IES profile (Light >
    // Profile, "Use Profile Brightness"): such a light's intensity is its measured peak candela times this.
    // One number for the whole scene, so a 1600 lm fixture is twice a 800 lm one, as in a real house; raise
    // or lower it with the exposure. 0.002 sits measured house fixtures next to the hand-tuned lights.
    float PhotometricScale{0.002f};

    // The physical sky (SkyAtmosphere): atmospheric scattering, volumetric clouds, sun, moon, stars and a
    // fixed time of day. The only sky a scene has.
    SkySettings Sky;

    // Post-processing / shadow settings (#9, Phase M item 1) — scene-authored content, moved off
    // EditorSettings/editor_prefs.json onto the scene itself: these are look choices the scene's
    // author makes, not per-user editor preferences, so they belong in the file that travels with
    // the scene. See EditorLayer::DrawPostProcessSettings/DrawShadowSettings for the editing UI.
    float ExposureEV{0.0f};        // photographic stops applied before the tone curve, 0 = neutral
    int   TonemapOperator{1};      // 0 Reinhard, 1 ACES, 2 AgX
    int   MsaaSamples{4};          // 1 / 2 / 4 / 8 for the HDR target

    bool  SsaoEnabled{false};
    // #160 — SSAO tuning (were hard-coded): sample radius in view-space units, depth bias against
    // self-occlusion, and an exponent on the result (1 = as computed, 2 = darker contact shadows).
    float SsaoRadius{0.5f};
    float SsaoBias{0.025f};
    float SsaoIntensity{1.0f};

    bool  BloomEnabled{false};
    float BloomThreshold{1.0f};
    float BloomKnee{0.5f};
    float BloomIntensity{0.25f};

    // #162 - colour grading, applied in the final tonemap pass.
    float GradeTemperature{0.0f};  // -100..100, 0 = neutral (Unity's White Balance)
    float GradeTint{0.0f};
    float GradeContrast{0.0f};
    float GradeSaturation{0.0f};
    glm::vec3 GradeColorFilter{1.0f};

    // Froxel volumetric fog (VolumetricFog.h): light shafts through the air from the directional
    // light and every point / spot light, shadowed by their shadow maps. Each light's share is
    // LightComponent::VolumetricIntensity. Off by default (older scenes load without it).
    bool  VolumetricEnabled{false};
    float VolumetricDensity{0.02f};        // extinction per metre at the base height (0.02 = light haze)
    float VolumetricAnisotropy{0.6f};      // Henyey-Greenstein g: 0 even, > 0 bright looking toward a light
    float VolumetricHeightFalloff{0.0f};   // 0 = same everywhere; higher = thins out above the base height
    float VolumetricBaseHeight{0.0f};      // world Y below which the density is full
    glm::vec3 VolumetricAlbedo{0.9f};      // how much of what it absorbs it scatters, per channel
    float VolumetricDistance{64.0f};       // metres from the camera the froxel grid reaches
    int   VolumetricQuality{1};            // 0 Low (128x72x48), 1 Medium (160x90x64), 2 High (240x135x96)

    // Live GI (docs/LIVE_GI.md), in development: real-time bounce light from the scene as voxels. Phase 1 builds the
    // voxel scene only (VoxelScene.h) - nothing it makes is lit or shown yet but in the voxel debug view. Off by
    // default; saved only when changed, so older scenes load and save as before.
    bool  LiveGIEnabled{false};
    int   LiveGIQuality{1};                // 0 Low, 1 Medium, 2 High (VoxelGI::ConfigForQuality)
    // Screen-space GI (phase 4): the near-field bounce from what is on screen, over the probes. Rides on SSAO (its
    // depth pre-pass and blur), so it needs SSAO on. Saved only when changed, like Live GI.
    bool  SsgiEnabled{false};
    float SsgiRadius{3.0f};                // metres a ray may travel
    float SsgiIntensity{1.0f};             // 1 = physically matched to the probes; an artistic trim

    bool  ShadowsEnabled{true};
    int   ShadowResolution{4096};
    int   ShadowCascades{4};
    float ShadowDistance{500.0f};
    // Cascade split blend (CascadedShadowMap::SetSplitLambda): higher = tighter, sharper near
    // cascades. 0.75 matches every scene saved before the setting existed.
    float ShadowCascadeSplit{0.75f};
    // #110 - shadow budgets for local lights: how many shadowed spot / point lights get a map
    // each frame (the most important ones, scored in LightGather.cpp). Clamped to 0..SpotShadowMap::
    // kMaxSpots / PointShadowMap::kMaxPoints on load and in the UI.
    int   MaxSpotShadows{4};
    int   MaxPointShadows{2};
};
