#version 460 core
// Effect sprites (FxSpriteRenderer.h): one quad per instance from gl_VertexID, no vertex buffer. A sprite faces the
// camera (turned by its rotation), or stands along a world axis, turned about it to face the eye.

#include "FxSpriteCommon.glsl"

uniform mat4 uView;
uniform mat4 uProj;
uniform int uViewModels; // the game view's camera passes: view-model sprites squeeze their depth as the gun does

out vec2 vUV;          // 0..1 across the quad, v up
out vec3 vWorld;
out vec3 vFacing;      // world: towards the eye
out float vViewDepth;
flat out int vSprite;

const vec2 kCorners[6] = vec2[6](vec2(-1.0, -1.0), vec2(1.0, -1.0), vec2(1.0, 1.0),
                                 vec2(-1.0, -1.0), vec2(1.0, 1.0), vec2(-1.0, 1.0));

void main() {
    vSprite = gl_BaseInstance + gl_InstanceID;
    FxSprite s = uSprites[vSprite];
    vec2 c = kCorners[gl_VertexID];
    vec3 viewPos = (uView * vec4(s.PosSize.xyz, 1.0)).xyz;
    float h = s.PosSize.w;
    // A distant sprite (a tracer) past the far plane: the whole quad scaled about the eye onto it. Every point keeps its
    // place on screen and the sprite its size; it draws over the sky and behind anything nearer (perspective only).
    if (s.Info.w == 1 && uProj[2][3] != 0.0) {
        float farPlane = uProj[3][2] / (uProj[2][2] + 1.0);
        float limit = 0.995 * farPlane, depth = -viewPos.z;
        if (depth > limit) {
            float k = limit / depth;
            viewPos *= k;
            h *= k;
        }
    }
    vec3 right, up; // view space, scaled to the half-extents
    float axisLen = length(s.AxisRot.xyz);
    if (axisLen > 1e-4) {
        vec3 axis = mat3(uView) * (s.AxisRot.xyz / axisLen);
        vec3 side = cross(axis, -viewPos);
        if (dot(side, side) < 1e-10) side = cross(axis, vec3(0.0, 0.0, 1.0));
        right = axis * (0.5 * h * axisLen);
        up = normalize(side) * (0.5 * h);
    } else {
        float cr = cos(s.AxisRot.w), sr = sin(s.AxisRot.w);
        right = vec3(cr, sr, 0.0) * (0.5 * h * s.Motion.w);
        up = vec3(-sr, cr, 0.0) * (0.5 * h);
    }
    viewPos += right * c.x + up * c.y;
    gl_Position = uProj * vec4(viewPos, 1.0);
    if (uViewModels == 1 && s.Extra.x > 0.0) { // Skin.glsl's ViewModelClip: OpenGL's -1..1 depth, -w the near plane
        const float kViewModelNear = 0.005; // Skin.glsl's: the same squeeze, from the view model's own near plane
        gl_Position.z = gl_Position.w < kViewModelNear ? -gl_Position.w
                                                       : (-1.0 + 2.0 * s.Extra.x) * gl_Position.w - 2.0 * s.Extra.x * kViewModelNear;
        if (s.Extra.y > 0.0) gl_Position.xy *= s.Extra.y;
    }
    mat3 toWorld = transpose(mat3(uView)); // the view's rotation is orthonormal
    vWorld = toWorld * (viewPos - uView[3].xyz);
    vFacing = normalize(cross(toWorld * right, toWorld * up));
    vUV = c * 0.5 + 0.5;
    vViewDepth = -viewPos.z;
}
