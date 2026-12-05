#version 460 core
in vec2 vUV;
in float vHidden; // ShadowDepth.vert.glsl: weight on camera-hidden bones (camera depth passes only)
uniform int uAlphaTest;
uniform float uAlphaCutoff; // #101
uniform sampler2D uAlbedo;
uniform vec2 uUVTiling; // #102 — (0,0) = unset -> (1,1)
uniform vec2 uUVOffset;
void main() {
    if (vHidden > 0.5) discard;
    vec2 uv = vUV * (uUVTiling == vec2(0.0) ? vec2(1.0) : uUVTiling) + uUVOffset;
    if (uAlphaTest == 1 && texture(uAlbedo, uv).a < uAlphaCutoff) discard;
}
