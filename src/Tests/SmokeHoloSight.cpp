// SmokeChecks::HoloSight: the holographic sight shader (HoloSight.shader) drawn for real on a test window quad, into a
// float target of its own, and its reticle measured in pixels - where the dot lands as the eye moves, the ring's size,
// the view model's FOV stretch, where it must not show, and that a moving sub-pixel dot keeps its light.
#include "Tests/SmokeChecks.h"
#include "App/ScratchProfile.h"
#include "Components.h"
#include "GLStateScope.h"
#include "GLStateCache.h"
#include "HoloSight.h"
#include "Log.h"
#include "PngWrite.h"
#include "Shader.h"
#include "ShaderAsset.h"
#include "ShaderLibrary.h"
#include "World.h"
#include "gl.h"

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

namespace SmokeChecks {

namespace {

constexpr int kPx = 256;
constexpr float kMoa = 1.0f / 3437.74677f; // radians

struct Target {
    unsigned Fbo = 0, Color = 0, Vao = 0, Vbo = 0;
    bool Make() {
        glCreateTextures(GL_TEXTURE_2D, 1, &Color);
        glTextureStorage2D(Color, 1, GL_RGBA16F, kPx, kPx);
        glCreateFramebuffers(1, &Fbo);
        glNamedFramebufferTexture(Fbo, GL_COLOR_ATTACHMENT0, Color, 0);
        // The window: 4 x 3 cm in model XY, facing +Z. Position, normal, uv, tangent, tangent sign (ModelVertex.glsl's
        // locations 0..3 and 6).
        const float w = 0.02f, h = 0.015f;
        const float v[6][12] = {
            {-w, -h, 0, 0, 0, 1, 0, 0, 1, 0, 0, 1}, {w, -h, 0, 0, 0, 1, 1, 0, 1, 0, 0, 1}, {w, h, 0, 0, 0, 1, 1, 1, 1, 0, 0, 1},
            {-w, -h, 0, 0, 0, 1, 0, 0, 1, 0, 0, 1}, {w, h, 0, 0, 0, 1, 1, 1, 1, 0, 0, 1}, {-w, h, 0, 0, 0, 1, 0, 1, 1, 0, 0, 1}};
        glCreateBuffers(1, &Vbo);
        glNamedBufferStorage(Vbo, sizeof(v), v, 0);
        glCreateVertexArrays(1, &Vao);
        glVertexArrayVertexBuffer(Vao, 0, Vbo, 0, 12 * sizeof(float));
        const int locations[5] = {0, 1, 2, 3, 6}, offsets[5] = {0, 3, 6, 8, 11}, sizes[5] = {3, 3, 2, 3, 1};
        for (int i = 0; i < 5; ++i) {
            glEnableVertexArrayAttrib(Vao, locations[i]);
            glVertexArrayAttribFormat(Vao, locations[i], sizes[i], GL_FLOAT, GL_FALSE, offsets[i] * sizeof(float));
            glVertexArrayAttribBinding(Vao, locations[i], 0);
        }
        return glCheckNamedFramebufferStatus(Fbo, GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    }
    ~Target() {
        if (Vao) glDeleteVertexArrays(1, &Vao);
        if (Vbo) glDeleteBuffers(1, &Vbo);
        if (Fbo) glDeleteFramebuffers(1, &Fbo);
        if (Color) glDeleteTextures(1, &Color);
    }
};

struct View {
    glm::vec3 Eye{0.0f};
    glm::vec3 Forward{0.0f, 0.0f, -1.0f};
    float FovDeg = 8.0f;          // the projection drawn with (the view model's, when Stretch != 1)
    float Stretch = 1.0f;         // uViewModelStretch
    glm::vec3 Axis{0.0f, 0.0f, -1.0f}; // the sight line, world (the quad's model has no rotation: model = world)
    float Brightness = 1000.0f;
    float RingDiameter = 68.0f;
};

// Draws the window 12 cm ahead of the origin and reads back the red channel (the reticle; the glass adds no light
// with the image-based light off) and alpha (the glass).
bool Render(Shader& prog, const Target& t, const View& v, std::vector<float>& red, std::vector<float>& alpha) {
    glBindFramebuffer(GL_FRAMEBUFFER, t.Fbo);
    glViewport(0, 0, kPx, kPx);
    const float clear[4] = {0, 0, 0, 0};
    glClearNamedFramebufferfv(t.Fbo, GL_COLOR, 0, clear);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA); // HoloSight.shader's
    prog.Bind();
    const glm::mat4 model = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, -0.12f));
    const glm::mat4 view = glm::lookAt(v.Eye, v.Eye + v.Forward, glm::vec3(0, 1, 0));
    prog.SetMat4("uModel", model);
    prog.SetMat4("uNormalMatrix", glm::mat4(glm::transpose(glm::inverse(glm::mat3(model)))));
    prog.SetMat4("uView", view);
    prog.SetMat4("uProj", glm::perspective(glm::radians(v.FovDeg), 1.0f, 0.01f, 100.0f));
    prog.SetVec3("uViewPos", v.Eye);
    for (const char* zero : {"uInstanced", "uUseSkinning", "uHideVerts", "uCollarVerts", "uHideBoneCount", "uBoneMaskMode",
                             "uTaaVelocity", "uApplyTonemap", "uIBLEnabled"})
        prog.SetInt(zero, 0);
    prog.SetFloat("uLayerPull", 0.0f);
    prog.SetFloat("uLodFade", 0.0f);
    prog.SetFloat("uOpacity", 1.0f);
    prog.SetFloat("uViewModelStretch", v.Stretch);
    prog.SetInt("uHoloState", 2);
    prog.SetVec3("uHoloAxis", glm::normalize(v.Axis));
    prog.SetFloat("uHoloBrightness", v.Brightness);
    prog.SetVec3("uReticleColor", glm::vec3(1.0f, 0.0f, 0.0f));
    prog.SetFloat("uRingDiameterMOA", v.RingDiameter);
    prog.SetFloat("uRingWidthMOA", 1.0f);
    prog.SetFloat("uDotDiameterMOA", 1.0f);
    prog.SetFloat("uReticleGlow", 0.0f);
    prog.SetVec3("uGlassTint", glm::vec3(0.55f, 0.78f, 0.9f));
    prog.SetVec3("uCoatingTint", glm::vec3(0.8f, 0.7f, 1.0f));
    prog.SetFloat("uGlassAbsorption", 0.07f);
    prog.SetFloat("uGlassHaze", 0.012f);
    prog.SetFloat("uReflectance", 0.025f);
    prog.SetFloat("uGlassRoughness", 0.05f);
    glBindVertexArray(t.Vao);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glBindVertexArray(0);
    std::vector<float> px((size_t)kPx * kPx * 4);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, t.Fbo);
    glReadPixels(0, 0, kPx, kPx, GL_RGBA, GL_FLOAT, px.data());
    red.resize((size_t)kPx * kPx);
    alpha.resize(red.size());
    for (size_t i = 0; i < red.size(); ++i) { red[i] = px[i * 4]; alpha[i] = px[i * 4 + 3]; }
    return glGetError() == GL_NO_ERROR;
}

// Light-weighted centroid and mean radius of the reticle's red, in window pixels (x right, y up; a pixel's centre at
// index + 0.5). `around`/`rMin`/`rMax`: only pixels that far from `around`.
struct Measure { glm::vec2 Centre{0.0f}; float Radius = 0.0f, Sum = 0.0f, Peak = 0.0f; };
Measure Measured(const std::vector<float>& red, glm::vec2 around, float rMin, float rMax) {
    Measure m;
    glm::vec2 c(0.0f);
    float rs = 0.0f;
    for (int y = 0; y < kPx; ++y)
        for (int x = 0; x < kPx; ++x) {
            const float r = red[(size_t)y * kPx + x];
            if (r <= 0.0f) continue;
            const glm::vec2 p((float)x + 0.5f, (float)y + 0.5f);
            const float d = glm::length(p - around);
            if (d < rMin || d > rMax) continue;
            c += p * r;
            rs += d * r;
            m.Sum += r;
            m.Peak = std::max(m.Peak, r);
        }
    if (m.Sum > 0.0f) { m.Centre = c / m.Sum; m.Radius = rs / m.Sum; }
    return m;
}

// Where a world direction lands in the window (the world projection at `fovDeg`, looking down -Z).
glm::vec2 Pixel(glm::vec3 dir, float fovDeg) {
    const float s = 1.0f / std::tan(glm::radians(fovDeg) * 0.5f);
    return glm::vec2(kPx * 0.5f) * (glm::vec2(1.0f) + glm::vec2(dir.x, dir.y) / -dir.z * s);
}

void SavePng(const std::filesystem::path& dir, const std::string& name, const std::vector<float>& red,
             const std::vector<float>& alpha) {
    std::vector<unsigned char> rgba((size_t)kPx * kPx * 4);
    for (int y = 0; y < kPx; ++y)
        for (int x = 0; x < kPx; ++x) {
            const size_t src = (size_t)(kPx - 1 - y) * kPx + x, dst = ((size_t)y * kPx + x) * 4; // top-down rows
            const float r = std::min(red[src] / 50.0f, 1.0f), g = std::min(alpha[src] * 2.0f, 1.0f);
            rgba[dst] = (unsigned char)(r * 255.0f);
            rgba[dst + 1] = (unsigned char)(g * 80.0f);
            rgba[dst + 2] = (unsigned char)(g * 120.0f);
            rgba[dst + 3] = 255;
        }
    PngWrite::ToFile((dir / (name + ".png")).u8string(), kPx, kPx, 4, rgba.data(), kPx * 4);
}

} // namespace

void HoloSight(World& world) {
    namespace fs = std::filesystem;
    int bad = 0;
    auto fail = [&](const std::string& what) {
        ++bad;
        Log::Error("[SmokeTest] holo sight: " + what);
    };
    // The scene's own window (the real pipeline drew it these 15 frames): HoloSight::Update gave it a sight line.
    int sceneSights = 0, resolved = 0;
    for (auto [e, s] : world.Registry.view<HoloSightDrawState>().each()) {
        ++sceneSights;
        resolved += s.HasAxis && s.Brightness > 0.0f;
    }
    if (sceneSights == 0 || resolved != sceneSights)
        fail("the scene's sight has no resolved draw state (sights " + std::to_string(sceneSights) + ", resolved " +
             std::to_string(resolved) + ")");

    auto asset = ShaderAsset::ParseFile(ShaderLibrary::ResolveRef("engine://HoloSight.shader", ShaderLibrary::Dir()));
    Shader* prog = asset ? asset->Variant(0) : nullptr;
    if (!prog) {
        fail("HoloSight.shader did not compile");
        return;
    }
    GLint prevFbo = 0, prevRead = 0, prevVp[4] = {0, 0, 0, 0}, prevSrc = 0, prevDst = 0;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &prevFbo);
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &prevRead);
    glGetIntegerv(GL_VIEWPORT, prevVp);
    glGetIntegerv(GL_BLEND_SRC_RGB, &prevSrc);
    glGetIntegerv(GL_BLEND_DST_RGB, &prevDst);
    {
        GLStateScope state;
        Target t;
        if (!t.Make()) fail("render target incomplete");
        std::error_code ec;
        const fs::path dir = fs::temp_directory_path(ec) / ScratchFolderName("TartarusSmokeHoloSight", ScratchInstanceName());
        fs::create_directories(dir, ec);
        std::vector<float> red, alpha;
        const glm::vec2 centre(kPx * 0.5f);
        const float ringPx = kPx * 0.5f * std::tan(34.0f * kMoa) / std::tan(glm::radians(4.0f)); // 34 MOA at 8 deg FOV
        char line[256];

        // 1-3: aiming (8 deg), the eye centred then 8 mm left and right. The dot stays on the sight line, the ring 68 MOA.
        float worstDot = 0.0f, worstRing = 0.0f;
        for (float eyeX : {0.0f, -0.008f, 0.008f}) {
            View v;
            v.Eye = glm::vec3(eyeX, 0.0f, 0.0f);
            if (!Render(*prog, t, v, red, alpha)) fail("GL error drawing the window");
            const Measure dot = Measured(red, centre, 0.0f, 6.0f), ring = Measured(red, centre, 10.0f, 60.0f);
            worstDot = std::max(worstDot, glm::length(dot.Centre - centre));
            worstRing = std::max(worstRing, std::abs(ring.Radius - ringPx));
            SavePng(dir, eyeX == 0.0f ? "ads_centre" : eyeX < 0.0f ? "ads_eye_left" : "ads_eye_right", red, alpha);
            if (dot.Sum <= 0.0f || ring.Sum <= 0.0f) fail("no reticle drawn (eye x " + std::to_string(eyeX) + ")");
        }
        std::snprintf(line, sizeof line, "dot off the sight line %.3f px (eye moved +-8 mm), ring radius off %.3f px of %.2f",
                      worstDot, worstRing, ringPx);
        std::cout << "[SmokeTest]   holo sight " << line << "\n";
        if (worstDot > 0.25f) fail(std::string("the dot moved with the eye: ") + line);
        if (worstRing > 0.5f) fail(std::string("the ring is the wrong size: ") + line);

        // 4: the sight line half a degree right: the dot follows it, on the world point it covers.
        {
            View v;
            v.Axis = glm::normalize(glm::vec3(std::tan(glm::radians(0.5f)), 0.0f, -1.0f));
            Render(*prog, t, v, red, alpha);
            const glm::vec2 want = Pixel(v.Axis, v.FovDeg);
            const Measure dot = Measured(red, want, 0.0f, 6.0f);
            std::snprintf(line, sizeof line, "turned sight line: dot at %.2f,%.2f want %.2f,%.2f", dot.Centre.x,
                          dot.Centre.y, want.x, want.y);
            std::cout << "[SmokeTest]   holo sight " << line << "\n";
            if (dot.Sum <= 0.0f || glm::length(dot.Centre - want) > 0.25f) fail(line);
        }

        // 5: the view model's pass: drawn at a narrower FOV with its stretch; the ring stays 68 MOA of the world.
        {
            View v;
            const float k = 1.5f;
            v.FovDeg = glm::degrees(2.0f * std::atan(std::tan(glm::radians(4.0f)) / k));
            v.Stretch = k;
            Render(*prog, t, v, red, alpha);
            const Measure dot = Measured(red, centre, 0.0f, 6.0f), ring = Measured(red, centre, 10.0f, 60.0f);
            SavePng(dir, "viewmodel_stretch", red, alpha);
            std::snprintf(line, sizeof line, "view-model stretch 1.5: ring radius %.2f px want %.2f (unstretched %.2f)",
                          ring.Radius, ringPx, ringPx * k);
            std::cout << "[SmokeTest]   holo sight " << line << "\n";
            if (std::abs(ring.Radius - ringPx) > 0.5f || glm::length(dot.Centre - centre) > 0.25f) fail(line);
        }

        // 6-7: no reticle where the eye cannot look down the sight: 3 cm to the side (the window in view, the sight line
        // missing it), and from in front of the window looking back.
        {
            View side;
            side.FovDeg = 60.0f;
            side.Eye = glm::vec3(0.03f, 0.0f, 0.0f);
            Render(*prog, t, side, red, alpha);
            const float sideRed = *std::max_element(red.begin(), red.end());
            const float sideGlass = *std::max_element(alpha.begin(), alpha.end());
            SavePng(dir, "eye_off_window", red, alpha);
            View front;
            front.FovDeg = 60.0f;
            front.Eye = glm::vec3(0.0f, 0.0f, -0.24f);
            front.Forward = glm::vec3(0.0f, 0.0f, 1.0f);
            Render(*prog, t, front, red, alpha);
            const float frontRed = *std::max_element(red.begin(), red.end());
            const float frontGlass = *std::max_element(alpha.begin(), alpha.end());
            std::snprintf(line, sizeof line, "off the sight line: reticle %.4f (glass %.3f), from the front %.4f (glass %.3f)",
                          sideRed, sideGlass, frontRed, frontGlass);
            std::cout << "[SmokeTest]   holo sight " << line << "\n";
            if (sideRed > 1e-3f || frontRed > 1e-3f || sideGlass < 0.05f || frontGlass < 0.05f) fail(line);
        }

        // 8: the hip's ~9 MOA a pixel (60 deg): a 1 MOA dot drifting a quarter pixel at a time keeps its light.
        {
            float lo = 1e30f, hi = 0.0f;
            for (int i = 0; i < 8; ++i) {
                View v;
                v.FovDeg = 60.0f;
                v.RingDiameter = 600.0f; // the ring well away from the dot
                const float step = 2.0f * std::tan(glm::radians(30.0f)) / kPx * 0.25f;
                v.Axis = glm::normalize(glm::vec3(step * (float)i, step * 0.5f * (float)i, -1.0f));
                Render(*prog, t, v, red, alpha);
                const Measure dot = Measured(red, Pixel(v.Axis, v.FovDeg), 0.0f, 5.0f);
                lo = std::min(lo, dot.Sum);
                hi = std::max(hi, dot.Sum);
            }
            std::snprintf(line, sizeof line, "sub-pixel drift: dot light %.3f..%.3f (%.2f%%)", lo, hi,
                          lo > 0.0f ? (hi / lo - 1.0f) * 100.0f : 999.0f);
            std::cout << "[SmokeTest]   holo sight " << line << "\n";
            if (!(lo > 0.0f) || hi / lo > 1.04f) fail(std::string("the dot shimmers: ") + line);
        }

        // 9: a night-vision step is that much dimmer, and nothing else changes.
        {
            HoloSightComponent c;
            View day, night;
            day.Brightness = ::HoloSight::SettingBrightness(c, c.Setting) * 1000.0f;
            night.Brightness = ::HoloSight::SettingBrightness(c, 1) * 1000.0f;
            Render(*prog, t, day, red, alpha);
            const float daySum = Measured(red, centre, 0.0f, 60.0f).Sum;
            Render(*prog, t, night, red, alpha);
            const float nightSum = Measured(red, centre, 0.0f, 60.0f).Sum;
            const float want = night.Brightness / day.Brightness;
            std::snprintf(line, sizeof line, "night-vision step / day step light %.6f want %.6f", nightSum / daySum, want);
            std::cout << "[SmokeTest]   holo sight " << line << "\n";
            if (!(daySum > 0.0f) || std::abs(nightSum / daySum / want - 1.0f) > 0.02f) fail(line);
        }
        std::cout << "[SmokeTest]   holo sight renders in " << dir.u8string() << "\n";
    }
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)prevFbo);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)prevRead);
    glViewport(prevVp[0], prevVp[1], prevVp[2], prevVp[3]);
    glBlendFunc((GLenum)prevSrc, (GLenum)prevDst);
    GLStateCache::Invalidate();
    std::cout << "[SmokeTest]   holo sight checks " << (bad == 0 ? "passed" : "FAILED") << "\n";
    std::cout.flush();
}

} // namespace SmokeChecks
