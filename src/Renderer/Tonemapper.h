#pragma once

#include "FullscreenPass.h"

#include <memory>

class Shader;

// #162 - everything the final HDR -> display pass applies, gathered so call sites don't grow
// a parameter per effect. Defaults are neutral (grading off).
struct PostSettings {
    float ExposureEV = 0.0f;
    int Operator = 1; // Tonemapper::Operator
    unsigned int BloomTexture = 0;
    float BloomIntensity = 0.0f;

    // Colour grading, Unity's ranges: -100..100, 0 = neutral.
    float Temperature = 0.0f, Tint = 0.0f, Contrast = 0.0f, Saturation = 0.0f;
    float ColorFilter[3] = {1.0f, 1.0f, 1.0f};

    bool Dither = true;
};

// Fullscreen HDR -> LDR resolve. Samples a linear RGBA16F texture (the resolved HdrTarget),
// applies exposure, a tone-mapping curve, and gamma, and writes 8-bit into a destination
// framebuffer (the Framebuffer the editor shows via ImGui::Image, or FBO 0 for maximized play).
//
// This replaces the Reinhard + gamma that used to be baked into the model fragment shader, so
// every 3D pass now outputs linear HDR and the mapping happens exactly once, here.
class Tonemapper {
public:
    enum class Operator { Reinhard = 0, ACES = 1, AgX = 2,
                          None = 3 }; // None: clamp only, for debug views that show stored values (not a scene option)

    Tonemapper();
    ~Tonemapper();
    Tonemapper(const Tonemapper&) = delete;
    Tonemapper& operator=(const Tonemapper&) = delete;

    // srcHdrTexture: linear RGBA16F, single-sample (HdrTarget::ResolvedColorTexture()).
    // dstFbo: target framebuffer object (0 = default). dstW/dstH: its viewport.
    // exposureEV: stops of exposure compensation applied before the curve (0 = neutral).
    // bloomTexture: half-res blurred glow (Bloom::GlowTexture()); 0 = bloom disabled.
    // bloomIntensity: additive scale for the glow before the tone curve.
    void Apply(unsigned int srcHdrTexture, unsigned int dstFbo, int dstW, int dstH, const PostSettings& post);

    // Builds the tone-map program now (load-time warm-up) instead of on the first frame.
    void WarmUp() { EnsureCreated(); }

private:
    void EnsureCreated();

    std::unique_ptr<Shader> m_Shader;
};
