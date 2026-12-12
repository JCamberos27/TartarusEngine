// One effect sprite as FxSpriteRenderer uploads it (FxSpriteRenderer.cpp's GpuSprite): shared by FxSprite.vert/.frag.
struct FxSprite {
    vec4 PosSize;  // xyz world, w height (metres)
    vec4 AxisRot;  // xyz axis (|axis| = length / height; 0 = camera-facing), w rotation (radians)
    vec4 Color;    // rgb linear x intensity, a opacity
    vec4 Smoke;    // procedural smoke: density, noise scale, turbulence, softness
    vec4 Motion;   // x age (s), y seed (0..1), z evolution speed, w aspect (width / height)
    ivec4 Info;    // x texture slot (-1 none), y mode (1 lit smoke, 2 additive), z 1 = the texture's red is the shape, w 1 = distant
    vec4 Extra;    // x > 0: the view model's front share of the depth range (the player's own muzzle flash); y its FOV stretch
};
layout(std430, binding = 10) readonly buffer FxSprites { FxSprite uSprites[]; };
