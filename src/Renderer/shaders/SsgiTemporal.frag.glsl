#version 460 core
in vec2 vUV;
// Screen-space GI, temporal accumulation (half resolution): this frame's 4 rays a pixel (SsgiTrace) blended into the
// history reprojected from last frame, so a still view converges to ~40 rays a pixel. History whose surface moved
// (last frame's depth there does not match) is dropped and the pixel starts again from this frame's rays, averaged
// with its neighbours on the same surface (one pixel's 4 rays alone showed as speckles while moving).
// A pixel far brighter than every neighbour (a ray or two caught a lamp's shade) is cut to its brightest neighbour
// first: one such hit, kept 10 frames by the history, showed as a bright square on walls and ceilings (round 22).
out vec4 FragColor;

uniform sampler2D uCurrent;    // SsgiTrace, this frame
uniform sampler2D uHistory;    // this pass's output last frame
uniform sampler2D uPrevLit;    // a: last frame's view z, half resolution
uniform sampler2D uDepth;      // full-resolution depth pre-pass
uniform mat4 uInvProjection;
uniform mat4 uViewToPrevClip;
uniform mat4 uViewToPrevView;
uniform ivec2 uDepthSize;
uniform int uHistoryValid;
uniform float uBlend;          // weight of this frame's rays when the history holds

float Lum(vec3 c) { return dot(c, vec3(0.2126, 0.7152, 0.0722)); }

void main() {
    ivec2 h = ivec2(gl_FragCoord.xy);
    ivec2 full = min(h * 2, uDepthSize - 1);
    float depth = texelFetch(uDepth, full, 0).r;
    vec4 cur = texelFetch(uCurrent, h, 0);
    if (depth >= 0.9999) { FragColor = cur; return; }
    vec4 v = uInvProjection * vec4((vec2(full) + 0.5) / vec2(uDepthSize) * 2.0 - 1.0, depth * 2.0 - 1.0, 1.0);
    vec3 P = v.xyz / v.w;

    // The 3x3 neighbours on the same surface (view depth within 5%).
    ivec2 halfSize = textureSize(uCurrent, 0);
    vec4 n[8];
    float nl[8];
    int count = 0;
    float max1 = 0.0, max2 = 0.0, max3 = 0.0; // the three brightest neighbours
    for (int y = -1; y <= 1; ++y)
        for (int x = -1; x <= 1; ++x) {
            if (x == 0 && y == 0) continue;
            ivec2 q = clamp(h + ivec2(x, y), ivec2(0), halfSize - 1);
            float qd = texelFetch(uDepth, min(q * 2, uDepthSize - 1), 0).r;
            if (qd >= 0.9999) continue;
            vec4 qv = uInvProjection * vec4((vec2(q * 2) + 0.5) / vec2(uDepthSize) * 2.0 - 1.0, qd * 2.0 - 1.0, 1.0);
            if (abs(qv.z / qv.w - P.z) > 0.05 * abs(P.z)) continue;
            n[count] = texelFetch(uCurrent, q, 0);
            nl[count] = Lum(n[count].rgb);
            if (nl[count] > max1) { max3 = max2; max2 = max1; max1 = nl[count]; }
            else if (nl[count] > max2) { max3 = max2; max2 = nl[count]; }
            else max3 = max(max3, nl[count]);
            ++count;
        }
    if (count >= 2) {
        // Cut to the brightest neighbour, and to twice the third brightest once there are enough neighbours: a
        // cluster of two or three bright texels (a lamp's shade caught by neighbouring rays) passed the first cut and,
        // spread by the blur's 4x4 upsample, showed as small square blobs beside door frames (round 23).
        float capLum = count >= 5 ? min(max1, 2.0 * max3 + 0.01) : max1;
        float lum = Lum(cur.rgb);
        if (lum > capLum && lum > 1e-4) cur.rgb *= capLum / lum;
    }
    // No history: start from the surface's local mean, each neighbour cut to the second brightest so one speck
    // does not spread over its neighbours either.
    vec4 fresh = cur;
    float cap = max(count >= 5 ? min(max2, 2.0 * max3 + 0.01) : max2, Lum(cur.rgb));
    for (int i = 0; i < count; ++i) {
        vec4 c = n[i];
        if (nl[i] > cap && nl[i] > 1e-4) c.rgb *= cap / nl[i];
        fresh += c;
    }
    fresh /= float(1 + count);
    if (uHistoryValid == 0) { FragColor = fresh; return; }
    vec4 pc = uViewToPrevClip * vec4(P, 1.0);
    vec2 puv = pc.xy / pc.w * 0.5 + 0.5;
    if (pc.w <= 0.0 || any(lessThan(puv, vec2(0.0))) || any(greaterThan(puv, vec2(1.0)))) { FragColor = fresh; return; }
    float expectZ = (uViewToPrevView * vec4(P, 1.0)).z;
    float histZ = textureLod(uPrevLit, puv, 0.0).a;
    if (abs(histZ - expectZ) > max(0.03 * abs(expectZ), 0.05)) { FragColor = fresh; return; } // disoccluded
    vec4 hist = textureLod(uHistory, puv, 0.0);
    FragColor = mix(hist, cur, uBlend);
}
