#version 460 core
in vec2 vUV;
// Screen-space GI, temporal accumulation (half resolution): this frame's 4 rays a pixel (SsgiTrace) blended into the
// history reprojected from last frame, so a still view converges to ~40 rays a pixel. History whose surface moved
// (last frame's depth there does not match) is dropped and the pixel starts again from this frame's rays.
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

void main() {
    ivec2 h = ivec2(gl_FragCoord.xy);
    vec4 cur = texelFetch(uCurrent, h, 0);
    ivec2 full = min(h * 2, uDepthSize - 1);
    float depth = texelFetch(uDepth, full, 0).r;
    if (depth >= 0.9999 || uHistoryValid == 0) { FragColor = cur; return; }
    vec4 v = uInvProjection * vec4((vec2(full) + 0.5) / vec2(uDepthSize) * 2.0 - 1.0, depth * 2.0 - 1.0, 1.0);
    vec3 P = v.xyz / v.w;
    vec4 pc = uViewToPrevClip * vec4(P, 1.0);
    vec2 puv = pc.xy / pc.w * 0.5 + 0.5;
    if (pc.w <= 0.0 || any(lessThan(puv, vec2(0.0))) || any(greaterThan(puv, vec2(1.0)))) { FragColor = cur; return; }
    float expectZ = (uViewToPrevView * vec4(P, 1.0)).z;
    float histZ = textureLod(uPrevLit, puv, 0.0).a;
    if (abs(histZ - expectZ) > max(0.03 * abs(expectZ), 0.05)) { FragColor = cur; return; } // disoccluded
    vec4 hist = textureLod(uHistory, puv, 0.0);
    FragColor = mix(hist, cur, uBlend);
}
