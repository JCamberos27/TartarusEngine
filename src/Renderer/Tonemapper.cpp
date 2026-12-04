#include "Tonemapper.h"
#include "Shader.h"
#include "ShaderLibrary.h"
#include "GLStateCache.h"
#include "gl.h"

#include <algorithm>
#include <cmath>

Tonemapper::Tonemapper() = default;
Tonemapper::~Tonemapper() = default;

namespace {

std::unique_ptr<Shader> MakeFullscreenShader(const char* frag) {
    return std::make_unique<Shader>(ShaderLibrary::ReadFile("Fullscreen.vert.glsl"), ShaderLibrary::ReadFile(frag));
}

// #162 - Unity's white balance (ColorUtils.ComputeColorBalance): Temperature/Tint shift the
// white point along/across the Planckian locus; the result is a per-channel LMS gain.
void WhiteBalanceGains(float temperature, float tint, float out[3]) {
    const float t1 = temperature / 60.0f;
    const float t2 = tint / 60.0f;
    const float x = 0.31271f - t1 * (t1 < 0.0f ? 0.1f : 0.05f);
    const float standardIlluminantY = 2.87f * x - 3.0f * x * x - 0.27509507f;
    const float y = standardIlluminantY + t2 * 0.05f;

    auto xyToLms = [](float cx, float cy, float lms[3]) {
        const float Y = 1.0f;
        const float X = Y * cx / cy;
        const float Z = Y * (1.0f - cx - cy) / cy;
        lms[0] = 0.7328f * X + 0.4296f * Y - 0.1624f * Z;
        lms[1] = -0.7036f * X + 1.6975f * Y + 0.0061f * Z;
        lms[2] = 0.0030f * X + 0.0136f * Y + 0.9834f * Z;
    };
    const float w1[3] = {0.949237f, 1.03542f, 1.08728f}; // D65 white in LMS
    float w2[3];
    xyToLms(x, y, w2);
    for (int i = 0; i < 3; ++i) out[i] = w1[i] / w2[i];
}

} // namespace

void Tonemapper::EnsureCreated() {
    if (m_Shader) return;
    m_Shader = MakeFullscreenShader("Tonemapper.frag.glsl");
}

void Tonemapper::Apply(unsigned int srcHdrTexture, unsigned int dstFbo, int dstW, int dstH, const PostSettings& post) {
    EnsureCreated();
    FullscreenPass pass;

    glBindFramebuffer(GL_FRAMEBUFFER, dstFbo);
    glViewport(0, 0, dstW, dstH);

    m_Shader->Bind();
    GLStateCache::BindTexture2D(0, srcHdrTexture);
    m_Shader->SetInt("uHdr", 0);
    m_Shader->SetFloat("uExposure", std::pow(2.0f, post.ExposureEV));
    m_Shader->SetInt("uOperator", std::clamp(post.Operator, 0, 2));

    // PR16 - bloom: glow texture on unit 1; the shader adds it before the tone curve.
    const bool bloomOn = post.BloomTexture != 0 && post.BloomIntensity > 0.0f;
    if (bloomOn) {
        GLStateCache::BindTexture2D(1, post.BloomTexture);
        m_Shader->SetInt("uBloom", 1);
        m_Shader->SetFloat("uBloomIntensity", post.BloomIntensity);
    }
    m_Shader->SetInt("uBloomEnabled", bloomOn ? 1 : 0);

    // #162 - grading, dither.
    float wb[3];
    WhiteBalanceGains(std::clamp(post.Temperature, -100.0f, 100.0f), std::clamp(post.Tint, -100.0f, 100.0f), wb);
    m_Shader->SetVec3("uWhiteBalance", glm::vec3(wb[0], wb[1], wb[2]));
    m_Shader->SetVec3("uColorFilter", glm::vec3(post.ColorFilter[0], post.ColorFilter[1], post.ColorFilter[2]));
    m_Shader->SetFloat("uContrast", 1.0f + std::clamp(post.Contrast, -100.0f, 100.0f) / 100.0f);
    m_Shader->SetFloat("uSaturation", 1.0f + std::clamp(post.Saturation, -100.0f, 100.0f) / 100.0f);
    m_Shader->SetInt("uDither", post.Dither ? 1 : 0);
    FullscreenPass::Draw();
}
