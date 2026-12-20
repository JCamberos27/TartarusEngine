// The scene's lights for shading: every light (directional sun, point, spot) in one std430 SSBO filled by
// LightBuffer on the CPU (binding 0, directional lights packed at the front, #188), and the clustered-forward
// lists ClusterGrid builds each frame (bindings 3/4, #120/#208). Read by the model shader (ModelShading.glsl)
// and the volumetric fog's light injection.
#pragma once
#include "LightTypes.glsl"
layout(std430, binding = 0) readonly buffer LightBuffer {
    uint uLightCount;
    uint uDirectionalCount;
    Light uLights[];
};
layout(std430, binding = 3) readonly buffer ClusterCounts { ClusterRange uClusterRange[]; };
layout(std430, binding = 4) readonly buffer ClusterIndex  { uint uClusterLightIndices[]; };

// Measured IES distributions (LightProfiles.h): a layer per profile, x = vertical angle / 180 from nadir (the
// light's aim), y = horizontal angle / 360 from its C0 axis, value 1 in the brightest direction.
layout(binding = 14) uniform sampler2DArray uLightProfiles; // TextureUnits::LightProfiles

// The falloff every point/spot light shares, wherever it is shaded (surfaces, fog).

// The light's bounds (Light component > Bounds) at world point p: 1 well inside the box, falling to 0 at its faces.
float LightBoxFade(uint i, vec3 p) {
    vec4 h = uLights[i].BoxHalf;
    if (h.w < 0.0) return 1.0;
    vec3 q = vec3(dot(uLights[i].BoxX.xyz, p) + uLights[i].BoxX.w, dot(uLights[i].BoxY.xyz, p) + uLights[i].BoxY.w,
                  dot(uLights[i].BoxZ.xyz, p) + uLights[i].BoxZ.w);
    // Each face its own fade (LightBuffer::BoxWeight is the CPU mirror): the -faces where q < 0, the +faces otherwise.
    vec3 f = max(mix(uLights[i].BoxFadeNeg.xyz, uLights[i].BoxFadePos.xyz, step(0.0, q)), vec3(1e-3));
    vec3 w = clamp((h.xyz - abs(q)) / f, 0.0, 1.0);
    return min(w.x, min(w.y, w.z));
}
// How far a light holding a shadow map shines past its Bounds box (out of an open door: its shadows are the walls),
// fading to nothing there. Unlimited (the box simply off), the bathroom, storeroom and stair lights shaded every
// living-room pixel and voxel in their 8 m reach: +3.1 ms. Mirrored in ClusterCull.comp.glsl.
const float kLightSpillMetres = 2.5;
// 1 inside light i's box, falling to 0 kLightSpillMetres past its faces (unbounded: 1).
float LightBoxSpill(uint i, vec3 p) {
    vec4 h = uLights[i].BoxHalf;
    if (h.w < 0.0) return 1.0;
    vec3 q = vec3(dot(uLights[i].BoxX.xyz, p) + uLights[i].BoxX.w, dot(uLights[i].BoxY.xyz, p) + uLights[i].BoxY.w,
                  dot(uLights[i].BoxZ.xyz, p) + uLights[i].BoxZ.w);
    vec3 d = abs(q) - h.xyz;
    return clamp(1.0 - max(max(d.x, d.y), d.z) / kLightSpillMetres, 0.0, 1.0);
}
// Windowed inverse-square: the contribution reaches exactly zero at range, no hard clip. `r2` softens the near
// field: 1 / (d^2 + r^2), the light's source radius squared.
float LightDistanceAtten(float dist, float range, float r2) {
    float t = dist / max(range, 1e-4);
    float window = clamp(1.0 - t * t * t * t, 0.0, 1.0);
    return window * window / (r2 + dist * dist);
}
// The engine's original falloff, 1 / (1 + d^2): a 1 m source.
float LightDistanceAtten(float dist, float range) { return LightDistanceAtten(dist, range, 1.0); }
// Light i's own falloff: a profiled light's physical inverse square past its luminous opening, the 1 m source
// for the rest (LightBuffer packs the radius).
float LightDistanceAtten(uint i, float dist) {
    return LightDistanceAtten(dist, uLights[i].ColorRange.a, uLights[i].BoxFadePos.w);
}
// A spot light's cone toward L (unit, surface -> light): 0 outside the outer cone, 1 inside the inner one.
float SpotConeAtten(uint i, vec3 L) {
    float cosAngle = dot(-uLights[i].DirCutoff.xyz, L); // aim normalised on upload (LightBuffer)
    float outerCos = uLights[i].DirCutoff.w;
    if (cosAngle < outerCos) return 0.0;
    return smoothstep(outerCos, max(uLights[i].Params.x, outerCos + 1e-3), cosAngle);
}
// Light i's IES profile toward L (unit, surface -> light): its measured brightness in that direction, 1 at the
// peak. One texture fetch. Nadir is the aim; the horizontal angle turns counter-clockwise seen from above (from
// behind the aim), C0 toward C90, as LM-63 has it.
float LightProfileAtten(uint i, vec3 L) {
    vec4 pr = uLights[i].Profile;
    vec3 d = -L;                                   // light -> surface
    vec3 n = uLights[i].DirCutoff.xyz;             // nadir
    vec3 x = pr.xyz;                               // C0
    vec3 y = cross(x, n);                          // C90: +X turned toward +Y about the light's up (-aim)
    float v = acos(clamp(dot(d, n), -1.0, 1.0)) * (1.0 / 3.14159265);
    float h = atan(dot(d, y), dot(d, x)) * (0.5 / 3.14159265);
    return texture(uLightProfiles, vec3(v, h, pr.w)).r;
}
// Light i's directional shape toward L: its profile when it has one (which replaces a spot's cone), else a spot's
// cone, else 1. 0 = this direction gets nothing.
float LightShapeAtten(uint i, vec3 L) {
    if (uLights[i].Profile.w >= 0.0) {
        // A spot's cone still bounds it (set to the profile's lit extent on the CPU): the cluster cull keeps the
        // light only inside it, so outside it the light must end here too.
        if (int(uLights[i].PositionType.w) == 2 && dot(-uLights[i].DirCutoff.xyz, L) < uLights[i].DirCutoff.w) return 0.0;
        return LightProfileAtten(i, L);
    }
    return int(uLights[i].PositionType.w) == 2 ? SpotConeAtten(i, L) : 1.0;
}
