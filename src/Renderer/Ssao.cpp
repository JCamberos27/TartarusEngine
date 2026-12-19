#include "Ssao.h"
#include "GLStateCache.h"
#include "GLFramebufferCheck.h"
#include "Shader.h"
#include "ShaderLibrary.h"
#include "gl.h"
#include <glm/gtc/matrix_transform.hpp>
#include <algorithm>
#include <random>
#include <string>

// RG texture format constants — not exposed by the engine's minimal gl.h loader.
#ifndef GL_RG32F
#define GL_RG32F 0x8230
#endif

Ssao::~Ssao() { Release(); }

void Ssao::Release() {
    if (m_DepthFbo) { glDeleteFramebuffers(1, &m_DepthFbo); m_DepthFbo = 0; }
    if (m_DepthTex) { glDeleteTextures(1, &m_DepthTex);     m_DepthTex = 0; }
    m_Raw.Release();
    m_Blur.Release();
    ReleaseSsgi();
    if (m_NoiseTex) { glDeleteTextures(1, &m_NoiseTex);     m_NoiseTex = 0; }
    m_Width = m_Height = 0;
    m_Valid = false;
}

void Ssao::InitKernelAndNoise() {
    std::mt19937 rng(42u);
    std::uniform_real_distribution<float> rand01(0.0f, 1.0f);

    m_Kernel.clear();
    m_Kernel.reserve(32);
    for (int i = 0; i < 32; ++i) {
        glm::vec3 s(rand01(rng) * 2.0f - 1.0f,
                    rand01(rng) * 2.0f - 1.0f,
                    rand01(rng));
        s = glm::normalize(s) * rand01(rng);
        float scale = float(i) / 32.0f;
        scale = 0.1f + scale * scale * 0.9f;
        m_Kernel.push_back(s * scale);
    }

    float noiseData[32]; // 4x4 RG
    for (int i = 0; i < 16; ++i) {
        noiseData[i * 2]     = rand01(rng) * 2.0f - 1.0f;
        noiseData[i * 2 + 1] = rand01(rng) * 2.0f - 1.0f;
    }
    glCreateTextures(GL_TEXTURE_2D, 1, &m_NoiseTex);
    glTextureStorage2D(m_NoiseTex, 1, GL_RG32F, 4, 4);
    glTextureParameteri(m_NoiseTex, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTextureParameteri(m_NoiseTex, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTextureParameteri(m_NoiseTex, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTextureParameteri(m_NoiseTex, GL_TEXTURE_WRAP_T, GL_REPEAT);
    glTextureSubImage2D(m_NoiseTex, 0, 0, 0, 4, 4, GL_RG, GL_FLOAT, noiseData);
}

void Ssao::Create(int width, int height) {
    m_Width  = width;
    m_Height = height;

    if (m_Kernel.empty()) InitKernelAndNoise();

    // Depth pre-pass: depth-only FBO, no color attachment
    glCreateTextures(GL_TEXTURE_2D, 1, &m_DepthTex);
    glTextureStorage2D(m_DepthTex, 1, GL_DEPTH_COMPONENT32F, width, height);
    glTextureParameteri(m_DepthTex, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTextureParameteri(m_DepthTex, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTextureParameteri(m_DepthTex, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTextureParameteri(m_DepthTex, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTextureParameteri(m_DepthTex, GL_TEXTURE_COMPARE_MODE, GL_NONE);

    glCreateFramebuffers(1, &m_DepthFbo);
    glNamedFramebufferTexture(m_DepthFbo, GL_DEPTH_ATTACHMENT, m_DepthTex, 0);
    const GLenum kNone = GL_NONE;
    glNamedFramebufferDrawBuffers(m_DepthFbo, 1, &kNone); // depth-only: no colour writes

    // audit #358 — any incomplete target makes IsValid() false: callers then skip the SSAO passes
    // entirely and the scene renders without ambient occlusion, instead of the passes running
    // against a bad FBO. Raw occlusion at half resolution (nearest), the blurred map at full (linear,
    // for the model shader's bilinear fetch).
    bool ok = GLFramebufferCheck::Complete("Ssao depth pre-pass", m_DepthFbo, width, height);
    ok = m_Raw.Ensure((width + 1) / 2, (height + 1) / 2, GL_RG16F, "Ssao raw occlusion", false) && ok;
    ok = m_Blur.Ensure(width, height, m_Ssgi ? GL_RGBA16F : GL_R8, m_Ssgi ? "Ssao blur + SSGI" : "Ssao blur") && ok;
    m_Valid = ok;
}

void Ssao::Resize(int width, int height) {
    if (m_DepthFbo != 0 && width == m_Width && height == m_Height) return;
    GLuint savedNoise = m_NoiseTex; m_NoiseTex = 0;
    Release();
    m_NoiseTex = savedNoise;
    Create(width, height);
}

void Ssao::WarmUp(Shader& ssaoShader, Shader& blurShader) {
    Ssao tmp;
    tmp.Resize(16, 16);
    if (!tmp.IsValid()) return;
    tmp.Compute(ssaoShader, glm::perspective(glm::radians(60.0f), 1.0f, 0.1f, 100.0f));
    tmp.Blur(blurShader);
    // tmp's textures die with this scope; leaving the blur program current would sample them
    // (now texture 0) on the first draw of the next frame (KHR 131204).
    glUseProgram(0);
    GLStateCache::Invalidate();
}

void Ssao::Compute(Shader& ssaoShader, const glm::mat4& proj, float radius, float bias) {
    FullscreenPass pass; // #160 - depth/blend/cull back as the caller had them afterwards
    // A new projection (a resize, a zoom) or a camera cut leaves nothing in the history to reproject.
    if (proj != m_Proj) m_HistValid = false;
    m_Raw.Bind();
    m_Proj = proj;

    ssaoShader.Bind();
    glBindTextureUnit(0, m_DepthTex);
    ssaoShader.SetInt("uDepth", 0);
    glBindTextureUnit(1, m_NoiseTex);
    ssaoShader.SetInt("uNoise", 1);

    ssaoShader.SetMat4("uProjection",    proj);
    ssaoShader.SetMat4("uInvProjection", glm::inverse(proj));
    glUniform2i(ssaoShader.Loc("uDepthSize"), m_Width, m_Height);
    ssaoShader.SetFloat("uRadius",       radius);
    ssaoShader.SetFloat("uBias",         bias);
    // #160 - the kernel never changes, so upload it once per program (again only if the program
    // is recreated) instead of 32 string-built uniform names every frame.
    if (m_KernelUploadedTo != ssaoShader.Program()) {
        // The 32-sample kernel's even entries (short and long alike): the 16 the shader takes.
        for (int i = 0; i < (int)m_Kernel.size() / 2; ++i)
            ssaoShader.SetVec3("uKernel[" + std::to_string(i) + "]", m_Kernel[2 * i]);
        m_KernelUploadedTo = ssaoShader.Program();
    }

    FullscreenPass::Draw();

    m_SsgiRan = false;
    if (m_Ssgi) TraceSsgi();
}

void Ssao::Blur(Shader& blurShader) {
    FullscreenPass pass; // #160
    m_Blur.Bind();

    blurShader.Bind();
    glBindTextureUnit(0, m_Raw.Texture());
    blurShader.SetInt("uSsao", 0);
    glBindTextureUnit(1, m_DepthTex);
    blurShader.SetInt("uDepth", 1);
    blurShader.SetMat4("uProjection", m_Proj);
    // 0: SSAO alone (R8). 1: SSGI traced this frame. 2: SSGI on but nothing traced yet (its first frame, before a lit
    // colour was kept): the RGBA target with occlusion alone and no bounce.
    const int mode = !m_Ssgi ? 0 : m_SsgiRan ? 1 : 2;
    blurShader.SetInt("uSsgi", mode);
    if (mode == 1) {
        glBindTextureUnit(2, m_SsgiHist[m_HistIndex].Texture());
        blurShader.SetInt("uSsgiTex", 2);
        blurShader.SetFloat("uSsgiIntensity", m_SsgiIntensity);
    }
    FullscreenPass::Draw();
}

// ---- Screen-space GI (docs/LIVE_GI.md phase 4) --------------------------------------------------------------------

void Ssao::SetSsgi(bool on, float radius, float intensity) {
    m_SsgiRadius = std::clamp(radius, 0.25f, 10.0f);
    m_SsgiIntensity = std::max(intensity, 0.0f);
    if (on == m_Ssgi) return;
    m_Ssgi = on;
    if (!on) ReleaseSsgi();
    if (m_Width > 0) // the occlusion texture changes format
        m_Valid = m_Blur.Ensure(m_Width, m_Height, on ? GL_RGBA16F : GL_R8, on ? "Ssao blur + SSGI" : "Ssao blur") &&
                  m_Raw.IsValid() && m_DepthFbo != 0;
}

void Ssao::ReleaseSsgi() {
    m_SsgiRaw.Release();
    m_SsgiHist[0].Release();
    m_SsgiHist[1].Release();
    m_PrevLit.Release();
    m_HistValid = m_PrevLitValid = m_SsgiRan = false;
}

void Ssao::EnsureSsgi() {
    const int hw = (m_Width + 1) / 2, hh = (m_Height + 1) / 2;
    if (m_SsgiRaw.Width() != hw || m_SsgiRaw.Height() != hh) m_HistValid = m_PrevLitValid = false;
    m_SsgiRaw.Ensure(hw, hh, GL_RGBA16F, "SSGI rays", false);
    m_SsgiHist[0].Ensure(hw, hh, GL_RGBA16F, "SSGI history 0", true);
    m_SsgiHist[1].Ensure(hw, hh, GL_RGBA16F, "SSGI history 1", true);
    m_PrevLit.Ensure(hw, hh, GL_RGBA16F, "SSGI last lit frame", true);
    if (!m_TraceShader) {
        const std::string vs = ShaderLibrary::ReadFileRequired("Fullscreen.vert.glsl");
        m_TraceShader = std::make_unique<Shader>(vs, ShaderLibrary::ReadFileRequired("SsgiTrace.frag.glsl"), "SsgiTrace");
        m_TemporalShader =
            std::make_unique<Shader>(vs, ShaderLibrary::ReadFileRequired("SsgiTemporal.frag.glsl"), "SsgiTemporal");
        m_CaptureShader = std::make_unique<Shader>(vs, ShaderLibrary::ReadFileRequired("SsgiCapture.frag.glsl"), "SsgiCapture");
    }
}

void Ssao::TraceSsgi() {
    EnsureSsgi();
    if (!m_PrevLitValid || !m_SsgiRaw.IsValid() || !m_SsgiHist[0].IsValid() || !m_SsgiHist[1].IsValid()) return;
    ++m_Frame;
    const glm::mat4 invProj = glm::inverse(m_Proj);
    const glm::mat4 viewToPrevView = m_PrevView * glm::inverse(m_View);
    const glm::mat4 viewToPrevClip = m_PrevProj * viewToPrevView;

    // This frame's rays.
    m_SsgiRaw.Bind();
    Shader& tr = *m_TraceShader;
    tr.Bind();
    glBindTextureUnit(0, m_DepthTex);
    tr.SetInt("uDepth", 0);
    glBindTextureUnit(1, m_PrevLit.Texture());
    tr.SetInt("uPrevLit", 1);
    tr.SetMat4("uProjection", m_Proj);
    tr.SetMat4("uInvProjection", invProj);
    tr.SetMat4("uViewToPrevClip", viewToPrevClip);
    glUniform2i(tr.Loc("uDepthSize"), m_Width, m_Height);
    tr.SetFloat("uRadius", m_SsgiRadius);
    tr.SetFloat("uMaxRadiance", kSsgiMaxRadiance);
    glUniform1ui(tr.Loc("uFrame"), m_Frame);
    FullscreenPass::Draw();

    // Into the history.
    const int prev = m_HistIndex, next = 1 - m_HistIndex;
    m_SsgiHist[next].Bind();
    Shader& tp = *m_TemporalShader;
    tp.Bind();
    glBindTextureUnit(0, m_SsgiRaw.Texture());
    tp.SetInt("uCurrent", 0);
    glBindTextureUnit(1, m_SsgiHist[prev].Texture());
    tp.SetInt("uHistory", 1);
    glBindTextureUnit(2, m_PrevLit.Texture());
    tp.SetInt("uPrevLit", 2);
    glBindTextureUnit(3, m_DepthTex);
    tp.SetInt("uDepth", 3);
    tp.SetMat4("uInvProjection", invProj);
    tp.SetMat4("uViewToPrevClip", viewToPrevClip);
    tp.SetMat4("uViewToPrevView", viewToPrevView);
    glUniform2i(tp.Loc("uDepthSize"), m_Width, m_Height);
    tp.SetInt("uHistoryValid", m_HistValid ? 1 : 0);
    tp.SetFloat("uBlend", kSsgiBlend);
    FullscreenPass::Draw();
    m_HistIndex = next;
    m_HistValid = true;
    m_SsgiRan = true;
}

void Ssao::CaptureLit(unsigned int resolvedHdr) {
    if (!m_Ssgi || !m_Valid || resolvedHdr == 0) return;
    EnsureSsgi();
    if (!m_PrevLit.IsValid()) return;
    FullscreenPass pass;
    m_PrevLit.Bind();
    Shader& cs = *m_CaptureShader;
    cs.Bind();
    glBindTextureUnit(0, resolvedHdr);
    cs.SetInt("uColor", 0);
    glBindTextureUnit(1, m_DepthTex);
    cs.SetInt("uDepth", 1);
    cs.SetMat4("uProjection", m_Proj);
    glUniform2i(cs.Loc("uDepthSize"), m_Width, m_Height);
    FullscreenPass::Draw();
    m_PrevView = m_View;
    m_PrevProj = m_Proj;
    m_PrevLitValid = true;
    GLStateCache::Invalidate();
}
