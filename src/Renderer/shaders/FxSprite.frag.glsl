#version 460 core
// Effect sprites (FxSpriteRenderer.h). Two looks, both output premultiplied (dst = src + dst * (1 - a)):
//   1 lit smoke - procedural (two scrolling value-noise layers x gradient noise, shaped by soft lobes), lit soft:
//                 half-Lambert sun and moon with their shadows, the clustered lamps (the muzzle light among them), the sky.
//   2 additive  - muzzle flash: the texture (or its red channel as the shape) x colour, no coverage; untextured, a
//                 soft round dot (an impact's spark, stretched along its Axis).
//   3 chip      - a solid speck of debris (an impact's chips): a ragged disc, lit like the smoke.
// Soft against the scene's depth so nothing cuts a hard line where it meets a surface.

vec3 vWorldPos = vec3(0.0); // ModelShading's functions read it: here the sprite's fragment
#include "ModelShading.glsl"

#include "FxSpriteCommon.glsl"

layout(binding = 17) uniform sampler2D uSceneDepth; // single-sample resolve of the scene so far
layout(binding = 18) uniform sampler2D uFxTex0;
layout(binding = 19) uniform sampler2D uFxTex1;
layout(binding = 20) uniform sampler2D uFxTex2;
layout(binding = 29) uniform sampler2D uFxTex3;
uniform mat4 uProj;
uniform int uSoft;
uniform int uViewModels;

in vec2 vUV;
in vec3 vWorld;
in vec3 vFacing;
in float vViewDepth;
flat in int vSprite;
out vec4 FragColor;

float LinearDepth(float d) {
    return uProj[3][2] / ((d * 2.0 - 1.0) + uProj[2][2]);
}

vec4 FxTexture(int slot, vec2 uv) {
    if (slot == 0) return texture(uFxTex0, uv);
    if (slot == 1) return texture(uFxTex1, uv);
    if (slot == 2) return texture(uFxTex2, uv);
    return texture(uFxTex3, uv);
}

float hash(vec2 p) {
    vec3 q = fract(vec3(p.xyx) * vec3(.1031, .1030, .0973));
    q += dot(q, q.yxz + 33.33);
    return fract((q.x + q.y) * q.z);
}
float valueNoise(vec2 p) {
    vec2 cell = floor(p), f = fract(p);
    f = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
    return mix(mix(hash(cell), hash(cell + vec2(1, 0)), f.x),
               mix(hash(cell + vec2(0, 1)), hash(cell + vec2(1, 1)), f.x), f.y);
}
float simpleNoise(vec2 uv, float scale) {
    float sum = 0.0, weight = .125;
    for (int i = 0; i < 3; ++i) {
        sum += weight * valueNoise(uv * scale);
        scale *= .5; weight *= 2.0;
    }
    return sum / .875;
}
vec2 gradient(vec2 cell) {
    float angle = hash(cell) * 6.2831853;
    return vec2(cos(angle), sin(angle));
}
float gradientNoise(vec2 p) {
    vec2 cell = floor(p), f = fract(p);
    vec2 blend = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
    float n = mix(mix(dot(gradient(cell), f), dot(gradient(cell + vec2(1, 0)), f - vec2(1, 0)), blend.x),
                  mix(dot(gradient(cell + vec2(0, 1)), f - vec2(0, 1)), dot(gradient(cell + vec2(1, 1)), f - vec2(1, 1)), blend.x), blend.y);
    return clamp(.5 + n * .75, 0.0, 1.0);
}
float lobe(vec2 p, vec2 center, vec2 extent) {
    vec2 q = (p - center) / extent;
    return exp(-2.0 * dot(q, q));
}
// The procedural smoke's coverage (0..1) at corner c (-1..1): the old ProceduralSmoke.frag, unchanged, except that a
// fragment whose shape (the lobes) times `opacity` can't reach the cut-off returns before the noise.
float SmokeCoverage(FxSprite s, vec2 corner, float opacity) {
    float seed = s.Motion.y * 999.0;
    float age = s.Motion.x * s.Motion.z;
    vec2 direction = (vec2(hash(vec2(seed, 1.7)), hash(vec2(seed, 8.3))) - .5) * .6;
    float angle = (hash(vec2(seed, 15.2)) - .5) * 20.0;
    mat2 rotation = mat2(cos(angle), sin(angle), -sin(angle), cos(angle));
    vec2 uv = rotation * (corner * .5 + direction * (seed + age)) + .5;
    vec2 curl = vec2(valueNoise(uv * 3.0), valueNoise(uv * 3.0 + vec2(19.1, 7.3))) - .5;
    vec2 maskPos = rotation * corner + curl * s.Smoke.z * .6;
    float softness = mix(.7, 1.3, s.Smoke.w);
    vec2 offset = (vec2(hash(vec2(seed, 31.7)), hash(vec2(seed, 42.1))) - .5) * .3;
    float mask = lobe(maskPos, offset, vec2(.72, .42) * softness);
    mask = max(mask, .8 * lobe(maskPos, vec2(.32, .24) + offset, vec2(.42, .35) * softness));
    mask = max(mask, .65 * lobe(maskPos, vec2(-.37, .17) - offset, vec2(.38, .5) * softness));
    vec2 edge = 1.0 - smoothstep(vec2(.72), vec2(1.0), abs(corner));
    float shape = mask * edge.x * edge.y;
    if (shape * opacity < 0.002) return 0.0; // the noise (at most 1) can't lift it over the cut-off
    vec2 domain = uv + curl * s.Smoke.z * .3;
    float scale = s.Smoke.y / 3.0;
    float cloud = simpleNoise(domain, 20.0 * scale) * simpleNoise(domain, 10.0 * scale) * gradientNoise(domain * 4.0 * scale);
    return clamp(cloud * s.Smoke.x * 3.0, 0.0, 1.0) * shape;
}

void main() {
    FxSprite s = uSprites[vSprite];
    int mode = s.Info.y;
    vWorldPos = vWorld;

    float soft = 1.0;
    // A view-model sprite meets the gun in the squeezed depth range: the depth test orders them, no fade.
    if (uSoft == 1 && !(uViewModels == 1 && s.Extra.x > 0.0)) {
        float scene = LinearDepth(texelFetch(uSceneDepth, ivec2(gl_FragCoord.xy), 0).r);
        float fadeDist = max(0.02, s.PosSize.w * (mode == 1 ? 0.35 : 0.15));
        soft = clamp((scene - vViewDepth) / fadeDist, 0.0, 1.0);
    }

    if (mode == 2) {
        vec4 tex = vec4(1.0);
        if (s.Info.x >= 0) tex = FxTexture(s.Info.x, vUV);
        else {
            vec2 c = vUV * 2.0 - 1.0;
            float r2 = dot(c, c);
            tex.a = r2 < 1.0 ? (1.0 - r2) * (1.0 - r2) : 0.0;
        }
        if (s.Info.x >= 0 && s.Info.z == 1) tex = vec4(1.0, 1.0, 1.0, tex.r);
        float a = tex.a * s.Color.a * soft;
        if (a < 0.002) discard;
        // Through the fog as a lamp is: what the volume lets through from here to the eye.
        FragColor = vec4(s.Color.rgb * tex.rgb * a * VolumetricFogAt(vWorldPos).a, 0.0);
        return;
    }

    float alpha;
    if (mode == 3) {
        vec2 c = vUV * 2.0 - 1.0;
        float ang = atan(c.y, c.x), seed = s.Motion.y * 40.0;
        float edge = 0.8 + 0.12 * sin(ang * 3.0 + seed) + 0.08 * sin(ang * 7.0 + seed * 1.7);
        alpha = (1.0 - smoothstep(edge - 0.15, edge, length(c))) * s.Color.a;
    } else {
        alpha = SmokeCoverage(s, vUV * 2.0 - 1.0, s.Color.a * soft) * s.Color.a * soft;
    }
    if (alpha < 0.002) discard;
    vec3 V = normalize(uViewPos - vWorld);
    vec3 N = dot(vFacing, V) < 0.0 ? -vFacing : vFacing;
    vec3 albedo = s.Color.rgb;
    vec3 lit = vec3(0.0);
    for (uint i = 0u; i < uDirectionalCount; ++i) {
        vec3 L = normalize(-uLights[i].DirCutoff.xyz);
        float wrap = dot(N, L) * 0.5 + 0.5;
        vec3 radiance = uLights[i].ColorRange.rgb * (uLights[i].Params.y >= 0.0 ? SunShadow(vWorld, L, L) * CloudShadow(vWorld) : 1.0);
        lit += albedo * radiance * (wrap * wrap * 0.6 + 0.15 * pow(clamp(dot(-V, L), 0.0, 1.0), 6.0)) / PI;
    }
    if (uClusterEnabled == 1) {
        uint cl = clusterIndex();
        uint off = uClusterRange[cl].offset, count = uClusterRange[cl].count;
        for (uint j = 0u; j < count; ++j) {
            uint li = uClusterLightIndices[off + j];
            if (int(uLights[li].PositionType.w) == 0) continue;
            vec3 toL = uLights[li].PositionType.xyz - vWorld;
            float d = length(toL);
            // A spot (the flashlight) lights only inside its cone: without it the light stopped at the clusters' edges.
            float cone = int(uLights[li].PositionType.w) == 2 ? SpotConeAtten(li, toL / max(d, 1e-4)) : 1.0;
            lit += albedo * uLights[li].ColorRange.rgb * (cone * LightDistanceAtten(d, uLights[li].ColorRange.a) * LightBoxFade(li, vWorld)) * 0.5 / PI;
        }
    }
    lit += albedo * (uIBLEnabled == 1 ? texture(uIrradianceMap, vec3(0.0, 1.0, 0.0)).rgb * uIBLIntensity : vec3(0.03));
    vec3 c = ApplyVolumetricFog(ApplyAerialPerspective(lit));
    FragColor = vec4(c * alpha, alpha);
}
