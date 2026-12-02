#version 460 core
// Holographic sight window (HoloSight.shader): a reticle collimated at optical infinity over a tinted, faintly
// reflective glass. The reticle is not a texture on the glass. Each fragment asks which direction the eye looks
// through it and draws the reticle where that direction lies within the ring/dot of the sight line, measured as an
// angle (MOA). A direction does not depend on where the eye is, so the reticle holds on the point of aim as the eye
// moves (no parallax), and it shows only through the window: the mesh is the aperture.
// HoloSightMath.h restates the reticle maths in C++ for the unit tests; keep the two in step.
in vec3 vWorldPos;
in vec3 vNormal;
in float vHidden;
layout(location = 0) out vec4 FragColor;
// The view-model pass's TAA motion: zero (moves with the camera) where the reticle is, untouched elsewhere. The
// premultiplied blend (One, OneMinusSrcAlpha) applies to this target too: dst = 0 + dst * (1 - a). Only written
// while the pass enables velocity writes for this draw (SceneViewPass::DrawTransparentList).
layout(location = 1) out vec4 oVelocityMask;

uniform vec3 uViewPos;
uniform mat4 uView;
uniform mat4 uModel;
uniform float uOpacity;
uniform int uApplyTonemap;
uniform float uLodFade;
// The view-model pass draws at its own FOV: on screen that is the world projection stretched about the view axis by
// tan(worldFov/2) / tan(viewModelFov/2). The eye ray and the sight line are compared in world terms, through that same
// stretch, so the reticle sits on the world point it covers (FirstPersonPresentation aims through the same stretch).
// 0 (never set) or 1 outside that pass.
uniform float uViewModelStretch;

// Per draw, from the entity's HoloSightComponent (HoloSight::Update): the sight line in model space and the
// reticle radiance of the selected brightness step. Without one: the material's own Sight Line and Brightness.
uniform int uHoloState;
uniform vec3 uHoloAxis;
uniform float uHoloBrightness;

// Material (HoloSight.shader properties).
uniform vec3 uReticleColor;
uniform float uReticleBrightness;
uniform float uRingDiameterMOA, uRingWidthMOA, uDotDiameterMOA, uReticleGlow;
uniform vec3 uOpticalAxis;
uniform vec3 uGlassTint, uCoatingTint;
uniform float uGlassAbsorption, uGlassHaze, uReflectance, uGlassRoughness;

// The scene's image-based light (SceneRenderer::ApplyFrameState binds units 11 and 12 when it is on).
uniform int uIBLEnabled;
uniform float uIBLIntensity;
uniform float uIBLSpecularMaxLod;
layout(binding = 11) uniform samplerCube uIrradianceMap;
layout(binding = 12) uniform samplerCube uPrefilteredMap;

const float kMoaPerRadian = 3437.74677; // 60 * 180 / pi

// Reticle lines are filtered to the pixel, so they are crisp at any distance and never shimmer. A line (or the dot)
// at least about a pixel wide is box-filtered: its exact coverage of the pixel. Thinner (a 1 MOA dot at the hip's
// ~3 MOA a pixel), it becomes a soft footprint of the same energy, never narrower than kMinSigma pixels: sampled on
// the pixel grid that sums to the same light wherever it lands, so a moving dot neither flickers nor crawls.
// All in MOA: `dist` from the line's centre, `halfWidth` its half width, `px` one pixel's angular size.
const float kMinSigma = 0.6;   // pixels
const float kSqrt2Pi = 2.50662827;
// The dot's edge: a smooth (C1) step kDiscEdge pixels either side of its rim, the rim drawn in a touch so the light is
// the disc's own.
// A hard-ramped small disc gains or loses a few percent of its light as it crosses the pixel grid; this holds it
// within about 2% at every size.
const float kDiscEdge = 0.75; // pixels
float LineCoverage(float dist, float halfWidth, float px) {
    float h = halfWidth / px, x = dist / px;
    float box = clamp(h + 0.5 - abs(x), 0.0, 1.0);
    float sigma = max(kMinSigma, 0.577 * h);
    float soft = (2.0 * h) / (kSqrt2Pi * sigma) * exp(-0.5 * x * x / (sigma * sigma));
    return mix(soft, box, smoothstep(0.5, 1.0, h));
}
float DotCoverage(float r, float radius, float px) {
    float R = radius / px, x = r / px;
    float rim = sqrt(max(R * R - 0.2 * kDiscEdge * kDiscEdge, 0.0));
    float disc = 1.0 - smoothstep(rim - kDiscEdge, rim + kDiscEdge, x);
    float sigma = max(kMinSigma, 0.5 * R);
    float soft = (R * R) / (2.0 * sigma * sigma) * exp(-0.5 * x * x / (sigma * sigma));
    return mix(soft, disc, smoothstep(0.75, 1.5, R));
}

float Ign(vec2 p) { return fract(52.9829189 * fract(dot(p, vec2(0.06711056, 0.00583715)))); }

void main() {
    if (vHidden > 0.5) discard;
    if (uLodFade != 0.0) { // the gun's draw / holster dissolve, as ModelFragment
        float n = Ign(gl_FragCoord.xy);
        if (uLodFade > 0.0 ? n >= uLodFade : n < -uLodFade) discard;
    }

    // --- Reticle ------------------------------------------------------------------------------------------------
    float stretch = uViewModelStretch > 0.0 ? uViewModelStretch : 1.0;
    vec3 eyeRay = (uView * vec4(vWorldPos, 1.0)).xyz;  // view space, the eye at the origin
    vec3 axisModel = uHoloState != 0 ? uHoloAxis : uOpticalAxis;
    vec3 axis = mat3(uView) * (mat3(uModel) * axisModel);
    eyeRay.xy *= stretch;
    axis.xy *= stretch;
    vec3 d = normalize(eyeRay);
    vec3 a = normalize(axis);
    float along = dot(d, a);
    // Angular offset from the sight line on the reticle's tangent plane, in MOA. The frame only has to be smooth
    // (the reticle is round); the reference flips well away from any axis the sight can have.
    vec3 ref = abs(a.y) < 0.9 ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0);
    vec3 right = normalize(cross(ref, a));
    vec3 up = cross(a, right);
    vec2 t = vec2(dot(d, right), dot(d, up)) / max(along, 1e-4) * kMoaPerRadian;
    // One pixel's angular size, from the derivatives of t (smooth across the window, unlike its length at the centre).
    float px = max(max(length(dFdx(t)), length(dFdy(t))), 1e-3);
    float r = length(t);
    float reticle = 0.0;
    if (along > 0.0) { // in front: looking down the sight, not into the muzzle end of the window
        float ring = LineCoverage(r - 0.5 * uRingDiameterMOA, 0.5 * uRingWidthMOA, px);
        float dot_ = DotCoverage(r, 0.5 * uDotDiameterMOA, px);
        // A faint halo hugging the lines, as the real emitter's scatter; bloom does the rest at bright steps.
        // Never narrower than a pixel (and as much light), so it is as steady as the lines.
        float hw = max(1.5, px);
        float halo = (exp(-abs(r - 0.5 * uRingDiameterMOA) / hw) + exp(-r / hw)) * (1.5 / hw);
        reticle = max(ring, dot_) + uReticleGlow * halo;
    }
    float brightness = uHoloState != 0 ? uHoloBrightness : uReticleBrightness;
    vec3 reticleLight = uReticleColor * (max(brightness, 0.0) * reticle);

    // --- Glass -------------------------------------------------------------------------------------------------
    vec3 V = normalize(uViewPos - vWorldPos);
    vec3 N = normalize(vNormal);
    if (dot(N, V) < 0.0) N = -N; // two-sided: the window is seen from either face
    float NoV = clamp(dot(N, V), 1e-4, 1.0);
    // Specular anti-aliasing: the roughness widens by how much the normal turns across a pixel, so a curved or
    // bevelled window never sparkles at a glancing angle (a flat pane gets its authored roughness).
    vec3 dN = fwidth(N);
    float rough = clamp(sqrt(uGlassRoughness * uGlassRoughness + min(2.0 * dot(dN, dN), 0.25)), 0.02, 1.0);
    // Roughness-aware Schlick: a rough surface never reaches a mirror at grazing. A cap keeps it faint.
    float F0 = clamp(uReflectance, 0.0, 1.0);
    float F = F0 + (max(1.0 - rough, F0) - F0) * pow(1.0 - NoV, 5.0);
    // Where NoV changes fast across a pixel (a silhouette rim), fall back toward the facing value.
    F = mix(F, F0, clamp(fwidth(NoV) * 2.0, 0.0, 1.0));
    F = min(F, 0.5);
    vec3 reflection = vec3(0.0), ambient = vec3(0.0);
    if (uIBLEnabled == 1) {
        vec3 R = reflect(-V, N);
        // Pre-filtered: never sharper than the roughness, nor than the cube's own footprint for this pixel.
        float lod = max(rough * uIBLSpecularMaxLod, textureQueryLod(uPrefilteredMap, R).y);
        reflection = textureLod(uPrefilteredMap, R, min(lod, uIBLSpecularMaxLod)).rgb * uIBLIntensity;
        ambient = texture(uIrradianceMap, N).rgb * uIBLIntensity;
    }
    // Premultiplied: the glass absorbs a little and reflects F of what is behind it; it scatters a faint tinted haze
    // from the light around it (dark at night, never a glow of its own) and reflects the sky through its coating.
    float absorb = clamp(uGlassAbsorption, 0.0, 1.0);
    float alpha = 1.0 - (1.0 - F) * (1.0 - absorb);
    vec3 color = uCoatingTint * reflection * F + uGlassTint * ambient * uGlassHaze + reticleLight;

    color *= uOpacity;
    alpha *= uOpacity;
    if (uApplyTonemap != 0) color = pow(max(color, vec3(0.0)), vec3(1.0 / 2.2));
    FragColor = vec4(color, alpha);
    oVelocityMask = vec4(0.0, 0.0, 0.0, reticle * uOpacity > 0.02 ? 1.0 : 0.0);
}
