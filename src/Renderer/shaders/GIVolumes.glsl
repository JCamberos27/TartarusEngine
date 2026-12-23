// Baked bounce light (GI Volumes, GIVolumes.h): the scene's volumes in a std140 block on binding 4 and every baked
// volume x layer as a brick of a 3D atlas on unit 28 - nx x ny x 3nz texels, the R, G and B channels' cosine-convolved
// L1 SH (vec4: DC, then the world-axis linear band) one slab after another along z. A layer's weight is its circuit's
// state this frame (the Outside's is always 1). uGIEnabled == 0 (the GL default: preview renderers, no bake) skips it.
#define GI_MAX_VOLUMES 64
struct GIVolume {
    vec4 BoxX, BoxY, BoxZ; // world -> box rows: xyz unit axis, w = -dot(axis, centre)
    vec4 HalfFade;         // xyz half extents, w fade metres (the volume's base Fade)
    vec4 FadeLo, FadeHi;   // xyz the fade of the -x/-y/-z faces, of the +x/+y/+z faces (box-local axes)
    vec4 Dims;             // xyz probe counts, w 1 = lit (the layers are mixed into one brick on the CPU), 0 = dark
    vec4 Params;           // x intensity, y replaces the sky's ambient, z normal bias (m)
    vec4 Brick;            // xyz brick origin in the atlas (texels)
};
layout(std140, binding = 4) uniform GIBlock {
    ivec4 uGICount;   // x volumes
    vec4  uGIAtlasInv; // xyz 1 / atlas size
    GIVolume uGIVolumes[GI_MAX_VOLUMES];
};
layout(binding = 28) uniform sampler3D uGIAtlas;
uniform int uGIEnabled;
uniform int uGIMaskLo;      // the volumes this draw can touch (bit i = volume i), bits 0-31 ...
uniform int uGIMaskHi;      // ... and 32-63; set per draw
// What SampleGI reads the mask through: the uniforms, unless the includer reads it from elsewhere (ModelFragment.glsl's
// per-copy slot state).
#ifndef GI_MASK_LO
#define GI_MASK_LO uGIMaskLo
#define GI_MASK_HI uGIMaskHi
#endif
uniform int uGIFlatL1;      // 1 = scale the directional (L1) term by GI_FLAT_L1_SCALE: a door leaf in a doorway samples one room's
                            // probes but faces the other, so its far face would read the clamped negative lobe = black
const float GI_FLAT_L1_SCALE = 0.3;
uniform vec3 uGIBoundsMin;  // every volume's AABB together: pixels outside it skip GI at once
uniform vec3 uGIBoundsMax;
// --bake-gi's captures (GIBaker): emission scaled by uGIBakeEmissive, one-sided back faces marked (alpha 0).
#ifndef _FRAME_UBO
uniform int uGIBake;
uniform float uGIBakeEmissive;
#endif

// The baked irradiance at p for world normal n (E / pi, like the sky's irradiance cube: x albedo), summed over the
// volumes holding p, each faded at its faces like a light's Bounds. `fade` = how much of p is inside volumes (0-1);
// `replaceSky` = how much of that is in volumes with an Outside layer (they carry the sky's light themselves).
// Overlapping volumes (a doorway) blend by their fades.
// offsetN: the normal p is pushed off the surface along. ModelFragment passes the geometric one: pushed along the
// normal-mapped one, a bumpy ceiling's texels sampled the probe grid at points scattered over ~10 cm, and where the grid
// steps from a dark probe to one lit by the landing that showed as specks that flickered with the probes (round 24).
vec3 SampleGIOffset(vec3 p, vec3 n, vec3 offsetN, out float fade, out float replaceSky) {
    vec3 sum = vec3(0.0);
    float wSum = 0.0, skySum = 0.0;
    fade = 0.0;
    replaceSky = 0.0;
    if (uGIEnabled != 1) return sum;
    int maskLo = GI_MASK_LO, maskHi = GI_MASK_HI;
    if (maskLo == 0 && maskHi == 0) return sum;
    if (any(lessThan(p, uGIBoundsMin)) || any(greaterThan(p, uGIBoundsMax))) return sum;
    uint lo = uint(maskLo), hi = uint(maskHi);
    while (lo != 0u || hi != 0u) {
        int v;
        if (lo != 0u) { v = findLSB(lo); lo &= lo - 1u; }
        else { v = 32 + findLSB(hi); hi &= hi - 1u; }
        if (v >= uGICount.x) break;
        // A little off the surface along its normal: a wall's own probes sit in or behind it.
        vec3 pb = p + offsetN * uGIVolumes[v].Params.z;
        vec3 q = vec3(dot(uGIVolumes[v].BoxX.xyz, pb) + uGIVolumes[v].BoxX.w,
                      dot(uGIVolumes[v].BoxY.xyz, pb) + uGIVolumes[v].BoxY.w,
                      dot(uGIVolumes[v].BoxZ.xyz, pb) + uGIVolumes[v].BoxZ.w);
        vec4 hf = uGIVolumes[v].HalfFade;
        vec3 in3 = hf.xyz - abs(q);
        // A fade per face (GI::Box::FadeFaces): the face a point is nearest on its side of the centre; 0 = a hard edge.
        // The fade lies outside the box, from its face out: the faces sit in the walls and ceilings, so a fade inside
        // dimmed the top 10 cm of every wall towards the ambient, a thin glow along the ceiling line in a dark room
        // (round 26). Neighbouring boxes still blend across a doorway (sum / wSum below).
        vec3 fd = mix(uGIVolumes[v].FadeLo.xyz, uGIVolumes[v].FadeHi.xyz, step(vec3(0.0), q));
        in3 += fd;
        vec3 fv = mix(vec3(greaterThanEqual(in3, vec3(0.0))), clamp(in3 / max(fd, vec3(1e-6)), 0.0, 1.0), greaterThan(fd, vec3(0.0)));
        float f = min(fv.x, min(fv.y, fv.z));
        if (f <= 0.0) continue;
        vec3 dims = uGIVolumes[v].Dims.xyz;
        // Probe-grid coordinate 0..dims-1 (probes sit on the faces), +0.5 to the texel centre.
        vec3 g = clamp((q + hf.xyz) / max(2.0 * hf.xyz, vec3(1e-4)), 0.0, 1.0) * (dims - 1.0) + 0.5;
        vec3 e = vec3(0.0);
        if (uGIVolumes[v].Dims.w > 0.0) {
            vec4 nb = vec4(1.0, uGIFlatL1 == 1 ? n * GI_FLAT_L1_SCALE : n);
            vec3 t = uGIVolumes[v].Brick.xyz + g;
            // The probe layers below and above, each filtered in X/Z by the hardware, weighed in Y by the trilinear
            // weight and by whether the surface faces them (DDGI's normal weight, on the vertical): a box spanning two
            // storeys (the stairwell) put probes over the upstairs floor ~0.5 m above the hall ceiling, and the
            // ceiling under it took ~20% of their light, a lit square that faded with the landing's lamp (round 26).
            float y0 = floor(g.y - 0.5) + 0.5;
            float fy = clamp(g.y - y0, 0.0, 1.0);
            y0 = clamp(y0, 0.5, dims.y - 0.5);
            float y1 = min(y0 + 1.0, dims.y - 0.5);
            float up = (n.y + 1.0) * 0.5; // facing the layer above
            float w0 = (1.0 - fy) * max((1.0 - up) * (1.0 - up), 0.02);
            float w1 = fy * max(up * up, 0.02);
            float wn = 1.0 / max(w0 + w1, 1e-5);
            w0 *= wn;
            w1 *= wn;
            vec3 t0 = vec3(t.x, uGIVolumes[v].Brick.y + y0, t.z), t1 = vec3(t.x, uGIVolumes[v].Brick.y + y1, t.z);
            vec3 dz = vec3(0.0, 0.0, dims.z) * uGIAtlasInv.xyz;
            vec3 a0 = t0 * uGIAtlasInv.xyz, a1 = t1 * uGIAtlasInv.xyz;
            vec4 cr = texture(uGIAtlas, a0) * w0 + texture(uGIAtlas, a1) * w1;
            vec4 cg = texture(uGIAtlas, a0 + dz) * w0 + texture(uGIAtlas, a1 + dz) * w1;
            vec4 cb = texture(uGIAtlas, a0 + 2.0 * dz) * w0 + texture(uGIAtlas, a1 + 2.0 * dz) * w1;
            e = max(vec3(dot(cr, nb), dot(cg, nb), dot(cb, nb)), vec3(0.0));
        }
        sum += e * uGIVolumes[v].Params.x * f;
        wSum += f;
        skySum += f * uGIVolumes[v].Params.y;
    }
    if (wSum <= 0.0) return sum;
    fade = min(wSum, 1.0);
    replaceSky = skySum / wSum;
    return wSum > 1.0 ? sum / wSum : sum;
}

vec3 SampleGI(vec3 p, vec3 n, out float fade, out float replaceSky) { return SampleGIOffset(p, n, n, fade, replaceSky); }
