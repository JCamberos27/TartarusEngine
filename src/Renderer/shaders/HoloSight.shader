// HS-1 holographic sight window: a reticle collimated at optical infinity (parallax-free), drawn analytically
// (a ring and a centre dot, sized in MOA) over a slightly tinted glass with a faint Fresnel reflection.
// The reticle follows the sight line: the HoloSightComponent's (its Aim Point's -Z, resolved each frame), else
// Sight Line below. The window mesh is the aperture: the reticle shows only through it.
Properties {
    [Header(Reticle)] [HDR] _ReticleColor ("Reticle Color", Color) = (1, 0.05, 0.03)
    [Tooltip(Reticle radiance without a Holo Sight component. With one, its brightness step sets it.)] _ReticleBrightness ("Reticle Brightness", Range(0, 50)) = 4
    _RingDiameterMOA ("Ring Diameter MOA", Range(0, 200)) = 68
    _RingWidthMOA ("Ring Line Width MOA", Range(0.1, 10)) = 1
    _DotDiameterMOA ("Dot Diameter MOA", Range(0.1, 10)) = 1
    _ReticleGlow ("Reticle Glow", Range(0, 1)) = 0.05
    [Tooltip(The sight line in the mesh's model space, used without a Holo Sight component. Bore +Z by the attachment convention.)] _OpticalAxis ("Sight Line (model space)", Vec3) = (0, 0, 1)
    [Header(Glass)] _GlassTint ("Glass Tint", Color) = (0.55, 0.78, 0.9)
    _GlassAbsorption ("Glass Absorption", Range(0, 1)) = 0.07
    _GlassHaze ("Glass Haze", Range(0, 0.2)) = 0.012
    _Reflectance ("Reflectance F0", Range(0, 0.2)) = 0.025
    _GlassRoughness ("Glass Roughness", Range(0, 1)) = 0.05
    _CoatingTint ("Coating Tint", Color) = (0.8, 0.7, 1)
}
Cull Off
ZWrite Off
ZTest LEqual
Blend One OneMinusSrcAlpha
Queue Transparent
Vertex { ModelVertex.glsl }
Fragment { HoloSight.frag.glsl }
