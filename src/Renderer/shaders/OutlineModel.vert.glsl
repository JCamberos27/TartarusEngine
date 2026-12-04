#version 460 core
layout (location = 0) in vec3 aPos;
layout (location = 1) in vec3 aNormal;
layout (location = 2) in vec2 aUV;
layout (location = 3) in vec3 aTangent;
layout (location = 6) in float aTangentSign;

uniform mat4 uModel;
uniform mat4 uView;
uniform mat4 uProj;

void main() {
    // Flat silhouette for the selection/hover mask (SelectionOutline): position only, no
    // normal push, so no per-vertex normal matrix.
    vec4 localPos = vec4(aPos, 1.0);
    gl_Position = uProj * uView * (uModel * localPos);
}
