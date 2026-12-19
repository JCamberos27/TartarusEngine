#version 460 core
in vec2 vUV;
// R8 (SSAO alone): R = occlusion. RGBA16F with screen-space GI (Ssao::SetSsgi): RGB = the near-field bounce, A = the
// occlusion, the stronger of SSAO's and the share of SSGI rays the probes still light (ModelFragment's uSSAOEnabled 2).
out vec4 FragColor;

// Ssao::Compute's half-resolution occlusion (R) and each texel's view-space z (G).
uniform sampler2D uSsao;
// The full-resolution depth pre-pass, and the projection it was drawn with.
uniform sampler2D uDepth;
uniform mat4 uProjection;
uniform int uSsgi;              // 0 SSAO alone; 1 also upsample SsgiTemporal's bounce; 2 RGBA layout, no bounce yet
uniform sampler2D uSsgiTex;
uniform float uSsgiIntensity;

float ViewZ(float depth) {
    float ndc = depth * 2.0 - 1.0;
    return uProjection[3][3] > 0.5 ? (ndc - uProjection[3][2]) / uProjection[2][2]
                                   : -uProjection[3][2] / (ndc + uProjection[2][2]);
}

// Full resolution: a 4x4 box over the half-resolution occlusion around this pixel (the noise tile's
// size, so its pattern averages out), each texel weighed by how close its surface's depth is to this
// pixel's - the upsample keeps occlusion from bleeding across silhouettes.
void main() {
    ivec2 p = ivec2(gl_FragCoord.xy);
    float depth = texelFetch(uDepth, p, 0).r;
    if (depth >= 0.9999) { FragColor = uSsgi != 0 ? vec4(0.0, 0.0, 0.0, 1.0) : vec4(1.0); return; } // sky: nothing reads it
    float z = ViewZ(depth);
    ivec2 halfSize = textureSize(uSsao, 0);
    ivec2 h0 = ((p - 1) >> 1) - 1;
    // Relative depth tolerance: a few percent of the distance (surfaces that slope away still blend).
    float tolerance = max(abs(z) * 0.04, 0.02);
    float sum = 0.0, weights = 0.0, nearest = 1.0, nearestGap = 1e9;
    vec4 gi = vec4(0.0), giNearest = vec4(0.0, 0.0, 0.0, 1.0);
    for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 4; ++x) {
            ivec2 hp = clamp(h0 + ivec2(x, y), ivec2(0), halfSize - 1);
            vec2 s = texelFetch(uSsao, hp, 0).rg;
            vec4 g = uSsgi == 1 ? texelFetch(uSsgiTex, hp, 0) : vec4(0.0, 0.0, 0.0, 1.0);
            float gap = abs(s.g - z);
            float w = max(1.0 - gap / tolerance, 0.0);
            sum += s.r * w;
            gi += g * w;
            weights += w;
            if (gap < nearestGap) { nearestGap = gap; nearest = s.r; giNearest = g; }
        }
    // Nothing in the footprint is this surface (a thin sliver): take the closest in depth.
    float occlusion = weights > 1e-3 ? sum / weights : nearest;
    if (uSsgi == 0) { FragColor = vec4(occlusion); return; }
    vec4 g = weights > 1e-3 ? gi / weights : giNearest;
    FragColor = vec4(g.rgb * uSsgiIntensity, min(occlusion, g.a));
}
