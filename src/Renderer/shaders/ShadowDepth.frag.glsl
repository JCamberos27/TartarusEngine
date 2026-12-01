#version 460 core
in vec2 vUV;
uniform int uAlphaTest;
uniform float uAlphaCutoff; // #101
// A dissolving caster (RenderableComponent::Dissolve), as ModelShading.glsl's uLodFade: its shadow dithers with it.
uniform float uLodFade;
#include "Noise.glsl"
uniform sampler2D uAlbedo;
uniform vec2 uUVTiling; // #102 — (0,0) = unset -> (1,1)
uniform vec2 uUVOffset;
void main() {
    vec2 uv = vUV * (uUVTiling == vec2(0.0) ? vec2(1.0) : uUVTiling) + uUVOffset;
    if (uAlphaTest == 1 && texture(uAlbedo, uv).a < uAlphaCutoff) discard;
    if (uLodFade != 0.0) {
        float n = Ign(gl_FragCoord.xy);
        if (uLodFade > 0.0 ? n >= uLodFade : n < -uLodFade) discard;
    }
}
