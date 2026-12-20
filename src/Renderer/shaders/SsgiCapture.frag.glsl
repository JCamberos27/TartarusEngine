#version 460 core
in vec2 vUV;
// Screen-space GI: keep this frame's lit colour at half resolution for next frame's rays to light their hits with
// (SsgiTrace), and its view z for the temporal pass's reprojection test (SsgiTemporal). Drawn after the MSAA resolve.
out vec4 FragColor;

uniform sampler2D uColor;      // the resolved HDR scene, full resolution
uniform sampler2D uDepth;      // the depth pre-pass, full resolution
uniform mat4 uProjection;
uniform ivec2 uDepthSize;

float ViewZ(float depth) {
    float ndc = depth * 2.0 - 1.0;
    return uProjection[3][3] > 0.5 ? (ndc - uProjection[3][2]) / uProjection[2][2]
                                   : -uProjection[3][2] / (ndc + uProjection[2][2]);
}

void main() {
    ivec2 full = min(ivec2(gl_FragCoord.xy) * 2, uDepthSize - 1);
    ivec2 cmax = textureSize(uColor, 0) - 1;
    vec3 c = vec3(0.0);
    for (int y = 0; y < 2; ++y)
        for (int x = 0; x < 2; ++x) c += texelFetch(uColor, min(full + ivec2(x, y), cmax), 0).rgb;
    c *= 0.25;
    // A NaN or Inf from any pass would spread through every later frame's bounce: drop it here.
    if (any(isnan(c)) || any(isinf(c))) c = vec3(0.0);
    float depth = texelFetch(uDepth, full, 0).r;
    FragColor = vec4(c, depth >= 0.9999 ? -1e6 : ViewZ(depth)); // the same texel SsgiTrace and SsgiTemporal read
}
