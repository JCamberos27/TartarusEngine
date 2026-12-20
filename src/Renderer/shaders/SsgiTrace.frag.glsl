#version 460 core
in vec2 vUV;
// Screen-space GI, near field (docs/LIVE_GI.md, phase 4). Half resolution, beside Ssao::Compute's occlusion.
// The technique follows OpenGL-SSGI by Saurav Sikarwar (MIT, github.com/Saurav280191/OpenGL-SSGI: cosine-weighted
// hemisphere rays marched against the depth buffer, each hit lit by the previous frame's colour), written for this
// renderer: a forward one with no G-buffer, so normals come from the depth pre-pass and the hit's radiance is the last
// frame's resolved HDR reprojected to it (Ssao::CaptureLit).
//
// R,G,B: the irradiance the hits send to this point, cosine-weighted, in E/pi units like the GI volumes (SampleGI):
//        the mean of the radiance over the rays, a miss counting 0.
// A:     the share of rays that missed (left the screen or went further than the radius): what the probes still light.
out vec4 FragColor;

uniform sampler2D uDepth;      // full-resolution depth pre-pass
uniform sampler2D uPrevLit;    // last frame's lit colour, half resolution (rgb), and its view z (a)
uniform mat4 uProjection;
uniform mat4 uInvProjection;
uniform mat4 uViewToPrevClip;  // this frame's view space -> last frame's clip space
uniform ivec2 uDepthSize;
uniform float uRadius;         // metres a ray may travel
uniform float uMaxRadiance;    // a hit's radiance is clamped to this luminance (a lamp's glowing shade is not a light)
uniform uint uFrame;

const int kRays = 4;
const int kSteps = 12;
const float PI = 3.14159265359;

vec3 ViewPos(vec2 uv, float depth) {
    vec4 v = uInvProjection * vec4(uv * 2.0 - 1.0, depth * 2.0 - 1.0, 1.0);
    return v.xyz / v.w;
}

float ViewZ(float depth) {
    float ndc = depth * 2.0 - 1.0;
    return uProjection[3][3] > 0.5 ? (ndc - uProjection[3][2]) / uProjection[2][2]
                                   : -uProjection[3][2] / (ndc + uProjection[2][2]);
}

vec3 ViewPosAt(ivec2 p) {
    p = clamp(p, ivec2(0), uDepthSize - 1);
    return ViewPos((vec2(p) + 0.5) / vec2(uDepthSize), texelFetch(uDepth, p, 0).r);
}

// Interleaved gradient noise (Jimenez 2014), shifted each frame so the temporal pass averages new rays.
float Ign(vec2 p, uint frame) {
    p += float(frame % 64u) * vec2(5.588238, 5.588238);
    return fract(52.9829189 * fract(dot(p, vec2(0.06711056, 0.00583715))));
}

void main() {
    ivec2 full = min(ivec2(gl_FragCoord.xy) * 2, uDepthSize - 1);
    float depth = texelFetch(uDepth, full, 0).r;
    if (depth >= 0.9999) { FragColor = vec4(0.0, 0.0, 0.0, 1.0); return; }
    vec3 P = ViewPosAt(full);

    // The normal from the nearer neighbour on each axis, so a silhouette's far side does not bend it.
    vec3 l = ViewPosAt(full - ivec2(1, 0)), r = ViewPosAt(full + ivec2(1, 0));
    vec3 d = ViewPosAt(full - ivec2(0, 1)), u = ViewPosAt(full + ivec2(0, 1));
    vec3 dx = abs(r.z - P.z) < abs(P.z - l.z) ? r - P : P - l;
    vec3 dy = abs(u.z - P.z) < abs(P.z - d.z) ? u - P : P - d;
    vec3 N = normalize(cross(dx, dy));
    if (dot(N, P) > 0.0) N = -N;

    vec3 T = normalize(abs(N.y) < 0.99 ? cross(N, vec3(0.0, 1.0, 0.0)) : cross(N, vec3(1.0, 0.0, 0.0)));
    vec3 B = cross(N, T);

    float n0 = Ign(gl_FragCoord.xy, uFrame);
    float n1 = Ign(gl_FragCoord.yx + 17.0, uFrame);
    // Start a little off the surface (more further away, where a depth texel spans more).
    vec3 origin = P + N * max(0.02, 0.004 * -P.z);

    vec3 sum = vec3(0.0);
    float misses = 0.0;
    float unknown = 0.0; // hits whose surface last frame never saw (a camera cut, a screen edge): occluded, colour unknown
    for (int i = 0; i < kRays; ++i) {
        // Cosine-weighted direction: the mean of the hits' radiance is then irradiance / pi.
        float e0 = fract(n0 + float(i) * 0.618034);
        float e1 = fract(n1 + float(i) * 0.754878);
        float sr = sqrt(e0), phi = 2.0 * PI * e1;
        vec3 dir = normalize(T * (sr * cos(phi)) + B * (sr * sin(phi)) + N * sqrt(max(1.0 - e0, 0.0)));

        bool hit = false, blocked = false;
        vec3 radiance = vec3(0.0);
        float jitter = fract(n0 * 7.31 + float(i) * 0.37);
        for (int s = 0; s < kSteps; ++s) {
            float f = (float(s) + jitter) / float(kSteps);
            float t = uRadius * f * f + 0.02; // finer steps near the point, where contact matters most
            vec3 q = origin + dir * t;
            if (q.z >= -1e-3) break; // behind the eye
            vec4 c = uProjection * vec4(q, 1.0);
            vec2 uv = c.xy / c.w * 0.5 + 0.5;
            if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0)))) break; // off screen: a miss
            ivec2 pix = ivec2(uv * vec2(uDepthSize));
            float sd = texelFetch(uDepth, pix, 0).r;
            if (sd >= 0.9999) continue;
            float sceneZ = ViewZ(sd);
            float behind = sceneZ - q.z; // > 0: the ray point is behind the visible surface
            float thickness = 0.15 + 0.1 * t;
            if (behind > 0.0 && behind < thickness) {
                // The surface the ray hit, where it was last frame.
                vec3 h = ViewPos((vec2(pix) + 0.5) / vec2(uDepthSize), sd);
                vec4 pc = uViewToPrevClip * vec4(h, 1.0);
                vec2 puv = pc.xy / pc.w * 0.5 + 0.5;
                if (pc.w > 0.0 && all(greaterThanEqual(puv, vec2(0.0))) && all(lessThanEqual(puv, vec2(1.0)))) {
                    radiance = textureLod(uPrevLit, puv, 0.0).rgb;
                    float lum = dot(radiance, vec3(0.2126, 0.7152, 0.0722));
                    if (lum > uMaxRadiance) radiance *= uMaxRadiance / lum;
                    hit = true;
                } else {
                    blocked = true;
                }
                break; // occluded either way
            }
        }
        if (hit) sum += max(radiance, vec3(0.0));
        else if (blocked) unknown += 1.0;
        else misses += 1.0;
    }
    // A hit last frame never saw still blocks the sky and the probes' light: counted as a miss it lifted the whole
    // frame after a camera cut (every hit unknown: +15% for one frame, round 14) and the screen edges while turning.
    // It takes the mean colour of this pixel's known hits, or none when there are none (a cut: one frame a little dark).
    const float known = float(kRays) - misses - unknown;
    if (known > 0.0) sum *= (known + unknown) / known;
    FragColor = vec4(sum / float(kRays), misses / float(kRays));
}
