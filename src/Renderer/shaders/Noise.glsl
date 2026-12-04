// Small shared noises. Guarded: several includers can meet in one program.
#ifndef NOISE_GLSL
#define NOISE_GLSL

// Interleaved gradient noise (Jimenez 2014): a cheap, even per-pixel dither (LOD fades, banding, ray jitter). Offset
// the pixel by 5.588238 * (frame % 64) to animate it for temporal accumulation.
float Ign(vec2 p) { return fract(52.9829189 * fract(dot(p, vec2(0.06711056, 0.00583715)))); }

#endif // NOISE_GLSL
