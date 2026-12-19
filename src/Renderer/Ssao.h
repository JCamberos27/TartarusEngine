#pragma once
#include "FullscreenPass.h"

#include <glm/glm.hpp>
#include <memory>
#include <vector>

class Shader;

// Screen-space ambient occlusion (PR15). Owns:
//   - A depth-only FBO for the camera pre-pass (filled by ViewPipeline or copied from SceneRenderer's depth pre-pass).
//   - A half-resolution RG16F raw occlusion FBO written by Compute() (occlusion + view z).
//   - A full-resolution R8 blurred occlusion FBO written by Blur() (a depth-aware upsample) —
//     this is what the model shader reads.
// Noise texture and kernel samples are fixed-seed so the output is deterministic.
class Ssao {
public:
    ~Ssao();
    Ssao() = default;
    Ssao(const Ssao&) = delete;
    Ssao& operator=(const Ssao&) = delete;

    // Runs the compute and blur programs once on a tiny throwaway target, so the driver finishes
    // building them at load instead of on the first frame that uses SSAO (~100 ms stall).
    static void WarmUp(Shader& ssaoShader, Shader& blurShader);

    // Lazily (re)creates all GL objects. No-op when width/height already match.
    void Resize(int width, int height);

    // Depth-only FBO to bind for the camera pre-pass. GL_DEPTH_ATTACHMENT only;
    // glDrawBuffer is GL_NONE. Clear GL_DEPTH_BUFFER_BIT before drawing into it.
    unsigned int DepthFbo() const { return m_DepthFbo; }
    unsigned int DepthTexture() const { return m_DepthTex; } // DEPTH_COMPONENT32F, this frame's view depth

    // SSAO compute pass — reads DepthTexture() and the noise texture, writes the raw occlusion at half
    // resolution (a quarter of the 32-tap work; occlusion is low-frequency and Blur() upsamples it
    // by depth). proj is the same projection matrix used for the depth pre-pass.
    // #160: radius (view-space units) and depth bias used to be hard-coded 0.5 / 0.025.
    void Compute(Shader& ssaoShader, const glm::mat4& proj, float radius = 0.5f, float bias = 0.025f);

    // Full-resolution 4x4 (half-resolution texel) box blur, weighed by depth — reads the raw
    // occlusion and DepthTexture(), writes the final blurred occlusion.
    void Blur(Shader& blurShader);

    // Final blurred R8 occlusion texture. Bind as uSSAOMap (unit 15) before drawScene.
    unsigned int OcclusionTexture() const { return m_Blur.Texture(); }

    // Screen-space GI, near field (docs/LIVE_GI.md phase 4; SsgiTrace.frag.glsl). On, the occlusion texture becomes
    // RGBA16F: RGB the bounce from what is on screen within `radius`, A the occlusion (Mode() 2). Its rays are lit by
    // the last frame's colour, which CaptureLit keeps once the view is resolved; until then it adds nothing.
    void SetSsgi(bool on, float radius, float intensity);
    void SetView(const glm::mat4& view) { m_View = view; } // this frame's view matrix, before Compute
    void CaptureLit(unsigned int resolvedHdr);              // after the scene draw and MSAA resolve
    // What the model shader's uSSAOEnabled reads the occlusion texture as: 1 R8 occlusion, 2 SSGI + occlusion.
    int  Mode() const { return m_Ssgi ? 2 : 1; }

    // True only when every owned FBO created AND validated complete (audit #358). Callers must
    // gate both the SSAO passes and the model shader's uSSAOMap read on this.
    bool IsValid() const { return m_DepthFbo != 0 && m_Valid; }
    int  Width()   const { return m_Width; }
    int  Height()  const { return m_Height; }

private:
    unsigned int m_DepthFbo = 0, m_DepthTex = 0;
    ColorTarget  m_Raw;  // half resolution RG16F: occlusion + view z
    ColorTarget  m_Blur; // full resolution R8, linear: what the model shader samples
    unsigned int m_NoiseTex = 0;

    std::vector<glm::vec3> m_Kernel;
    unsigned int m_KernelUploadedTo = 0; // program the kernel uniforms were last set on (#160)

    int m_Width = 0, m_Height = 0;
    glm::mat4 m_Proj{1.0f};                // Compute()'s projection, for Blur()'s view depths
    bool m_Valid = false; // all FBOs validated complete this Create() (audit #358)

    // Screen-space GI (SetSsgi).
    // A hit's radiance is clamped to this luminance (scene-linear, before exposure): a lamp's glowing shade is not the
    // light (the lamp's own light already lights the room, as in the bake, whose emissive scale is 0), and one bright
    // texel seen by a few rays would flicker as a firefly. Lit walls and floors sit well under it.
    static constexpr float kSsgiMaxRadiance = 2.0f;
    static constexpr float kSsgiBlend = 0.1f; // this frame's share in the temporal blend (~40 rays a pixel when still)
    bool  m_Ssgi = false;
    float m_SsgiRadius = 3.0f, m_SsgiIntensity = 1.0f;
    ColorTarget m_SsgiRaw;      // half resolution RGBA16F: SsgiTrace's rays this frame
    ColorTarget m_SsgiHist[2];  // half resolution RGBA16F: SsgiTemporal's accumulation, ping-pong
    ColorTarget m_PrevLit;      // half resolution RGBA16F: last frame's lit colour (rgb) and view z (a)
    int  m_HistIndex = 0;       // m_SsgiHist[m_HistIndex] holds the newest
    bool m_HistValid = false, m_PrevLitValid = false, m_SsgiRan = false;
    unsigned m_Frame = 0;
    glm::mat4 m_View{1.0f}, m_PrevView{1.0f}, m_PrevProj{1.0f};
    std::unique_ptr<Shader> m_TraceShader, m_TemporalShader, m_CaptureShader;
    void EnsureSsgi();
    void ReleaseSsgi();
    void TraceSsgi();

    void Release();
    void Create(int width, int height);
    void InitKernelAndNoise();
};
