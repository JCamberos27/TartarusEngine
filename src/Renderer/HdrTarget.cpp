#include "GLFramebufferCheck.h"
#include "HdrTarget.h"
#include "GLStateCache.h"
#include "Log.h"
#include "gl.h"

#include <algorithm>
#include <string>

namespace {
int MaxSamples() {
    static int s = []() {
        GLint m = 1;
        glGetIntegerv(GL_MAX_SAMPLES, &m);
        return m < 1 ? 1 : m;
    }();
    return s;
}

} // namespace

HdrTarget::~HdrTarget() { Release(); }

void HdrTarget::Release() {
    // Textures and framebuffers share the same delete entry points whether created via DSA or
    // not, so no special-casing here.
    if (m_ResolveFbo)   { glDeleteFramebuffers(1, &m_ResolveFbo); m_ResolveFbo = 0; }
    if (m_ResolveColor) { glDeleteTextures(1, &m_ResolveColor);   m_ResolveColor = 0; }
    if (m_ResolveDepth) { glDeleteTextures(1, &m_ResolveDepth);   m_ResolveDepth = 0; }
    if (m_MsFbo)        { glDeleteFramebuffers(1, &m_MsFbo);       m_MsFbo = 0; }
    if (m_MsColor)      { glDeleteTextures(1, &m_MsColor);         m_MsColor = 0; }
    if (m_MsDepth)      { glDeleteTextures(1, &m_MsDepth);         m_MsDepth = 0; }
    // m_DepthRequested is deliberately NOT reset - a Resize() calls Release() then Create(),
    // and if depth was already provisioned before that resize, Create() needs to know to
    // re-provision it rather than silently dropping it (#206).
}

void HdrTarget::Resize(int width, int height, int samples) {
    width  = width  > 0 ? width  : 1;
    height = height > 0 ? height : 1;
    samples = std::clamp(samples, 1, MaxSamples());
    if (m_MsFbo != 0 && width == m_Width && height == m_Height && samples == m_Samples) return;
    // The last attempt at exactly this size came out incomplete: don't rebuild and re-log it every frame.
    if (m_MsFbo == 0 && width == m_FailW && height == m_FailH && samples == m_FailSamples) return;
    Create(width, height, samples);
}

void HdrTarget::Create(int width, int height, int samples) {
    Release();
    m_Width = width;
    m_Height = height;
    m_Samples = samples;

    // --- Scene target: RGBA16F colour + 32F depth, both as textures so depth is readable later (SSAO / screen-space
    //     passes). With one sample (MSAA off) they are plain 2D textures and serve as their own resolve: no
    //     resolve copies, and ResolveTo / ResolveDepthOnly do nothing.
    const bool single = samples == 1;
    auto plain = [width, height](unsigned int& tex, GLenum format, GLint filter) {
        glCreateTextures(GL_TEXTURE_2D, 1, &tex);
        glTextureStorage2D(tex, 1, format, width, height);
        glTextureParameteri(tex, GL_TEXTURE_MIN_FILTER, filter);
        glTextureParameteri(tex, GL_TEXTURE_MAG_FILTER, filter);
        glTextureParameteri(tex, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTextureParameteri(tex, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    };
    if (single) {
        plain(m_MsColor, GL_RGBA16F, GL_LINEAR);
        plain(m_MsDepth, GL_DEPTH_COMPONENT32F, GL_NEAREST);
    } else {
        glCreateTextures(GL_TEXTURE_2D_MULTISAMPLE, 1, &m_MsColor);
        glTextureStorage2DMultisample(m_MsColor, samples, GL_RGBA16F, width, height, GL_TRUE);
        glCreateTextures(GL_TEXTURE_2D_MULTISAMPLE, 1, &m_MsDepth);
        glTextureStorage2DMultisample(m_MsDepth, samples, GL_DEPTH_COMPONENT32F, width, height, GL_TRUE);
    }

    glCreateFramebuffers(1, &m_MsFbo);
    glNamedFramebufferTexture(m_MsFbo, GL_COLOR_ATTACHMENT0, m_MsColor, 0);
    glNamedFramebufferTexture(m_MsFbo, GL_DEPTH_ATTACHMENT, m_MsDepth, 0);
    const GLenum drawBuf = GL_COLOR_ATTACHMENT0;
    glNamedFramebufferDrawBuffers(m_MsFbo, 1, &drawBuf);

    if (single) { // nothing to resolve into
        const bool ok = GLFramebufferCheck::Complete("HdrTarget", m_MsFbo, width, height);
        if (!ok) {
            Log::Error("HdrTarget: incomplete framebuffer at " + std::to_string(width) + "x" + std::to_string(height) +
                       " - the view is off until the size or sample count changes.");
            Release();
            m_FailW = width;
            m_FailH = height;
            m_FailSamples = samples;
        }
        return;
    }

    // --- Single-sample resolve target the tonemap pass samples.
    glCreateTextures(GL_TEXTURE_2D, 1, &m_ResolveColor);
    glTextureStorage2D(m_ResolveColor, 1, GL_RGBA16F, width, height);
    glTextureParameteri(m_ResolveColor, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTextureParameteri(m_ResolveColor, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTextureParameteri(m_ResolveColor, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTextureParameteri(m_ResolveColor, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    // Single-sample depth in the same resolve FBO, so a screen-space pass after ResolveTo() has
    // a plain sampler2D depth to read instead of decoding sampler2DMS by hand (#121). Skipped
    // here unless something has already asked for it via ResolvedDepthTexture() - see #206: this
    // texture and its per-frame blit are otherwise dead weight nothing reads.
    if (m_DepthRequested) CreateResolveDepth();

    glCreateFramebuffers(1, &m_ResolveFbo);
    glNamedFramebufferTexture(m_ResolveFbo, GL_COLOR_ATTACHMENT0, m_ResolveColor, 0);
    if (m_ResolveDepth) glNamedFramebufferTexture(m_ResolveFbo, GL_DEPTH_ATTACHMENT, m_ResolveDepth, 0);
    glNamedFramebufferDrawBuffers(m_ResolveFbo, 1, &drawBuf);

    const bool msOk = GLFramebufferCheck::Complete("HdrTarget (multisampled)", m_MsFbo, width, height);
    const bool rsOk = GLFramebufferCheck::Complete("HdrTarget (resolve)", m_ResolveFbo, width, height);
    if (!msOk || !rsOk) {
        Log::Error("HdrTarget: incomplete framebuffer at " + std::to_string(width) + "x" + std::to_string(height) + " x" +
                   std::to_string(samples) + " samples - the view is off until the size or sample count changes.");
        Release();
        m_FailW = width;
        m_FailH = height;
        m_FailSamples = samples;
    } else {
        m_FailW = m_FailH = m_FailSamples = 0;
    }
}

void HdrTarget::BindForRender() const {
    glBindFramebuffer(GL_FRAMEBUFFER, m_MsFbo);
    glViewport(0, 0, m_Width, m_Height);
}

void HdrTarget::CreateResolveDepth() const {
    glCreateTextures(GL_TEXTURE_2D, 1, &m_ResolveDepth);
    glTextureStorage2D(m_ResolveDepth, 1, GL_DEPTH_COMPONENT32F, m_Width, m_Height);
    glTextureParameteri(m_ResolveDepth, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTextureParameteri(m_ResolveDepth, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTextureParameteri(m_ResolveDepth, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTextureParameteri(m_ResolveDepth, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
}

unsigned int HdrTarget::ResolvedDepthTexture() const {
    m_DepthRequested = true;
    if (m_Samples == 1) return m_MsDepth; // its own resolve
    if (!m_ResolveDepth && m_ResolveFbo) {
        // Target already sized - provision depth into the existing FBO right away (DSA allows
        // attaching to a complete framebuffer without rebinding it). If not sized yet, the next
        // Create() sees m_DepthRequested and provisions it from the start instead.
        CreateResolveDepth();
        glNamedFramebufferTexture(m_ResolveFbo, GL_DEPTH_ATTACHMENT, m_ResolveDepth, 0);
    }
    return m_ResolveDepth;
}

void HdrTarget::ResolveDepthOnly() const {
    if (m_Samples == 1 && m_MsFbo) {
        // The depth is its own resolve, read while it stays attached (depth writes off): make the draws so far
        // visible to texel fetches.
        if (glTextureBarrier) glTextureBarrier();
        return;
    }
    if (!m_MsFbo || !m_ResolveFbo) return;
    ResolvedDepthTexture();
    glBlitNamedFramebuffer(m_MsFbo, m_ResolveFbo,
        0, 0, m_Width, m_Height,
        0, 0, m_Width, m_Height,
        GL_DEPTH_BUFFER_BIT, GL_NEAREST);
}

void HdrTarget::ResolveTo() const {
    if (!m_MsFbo || !m_ResolveFbo) return; // (one sample: the target is its own resolve)
    // MSAA down-resolve. Colour always, for the tonemap pass.
    // Depth (#121) only once something has asked for it via ResolvedDepthTexture() - see #206.
    glBlitNamedFramebuffer(m_MsFbo, m_ResolveFbo,
        0, 0, m_Width, m_Height,
        0, 0, m_Width, m_Height,
        GL_COLOR_BUFFER_BIT, GL_NEAREST);
    if (m_ResolveDepth) {
        // Depth must use GL_NEAREST. m_MsDepth stays available too.
        glBlitNamedFramebuffer(m_MsFbo, m_ResolveFbo,
            0, 0, m_Width, m_Height,
            0, 0, m_Width, m_Height,
            GL_DEPTH_BUFFER_BIT, GL_NEAREST);
    }
}
