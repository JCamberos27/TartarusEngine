#pragma once
#include <functional>
#include <memory>
#include <vector>
#include <glm/glm.hpp>

class Shader;
class HdrTarget;

// Draws the effect sprites the game queues each frame (muzzle flash and smoke): every sprite in one instanced
// draw, back to front, premultiplied - an additive sprite is just one with no coverage - soft against the scene's
// depth. Smoke is procedural and lit through ModelShading.glsl (sun with its shadows, clustered lights, sky, fog);
// a flash is a texture (up to four distinct ones a frame) x colour. Queue after BeginFrame, drawn by the world's
// view pass after its transparent list.
class FxSpriteRenderer {
public:
    // The renderer context owns the one (Renderer.h: Renderer::Get().Fx()); it frees its GL objects with it.
    FxSpriteRenderer();
    ~FxSpriteRenderer();
    FxSpriteRenderer(const FxSpriteRenderer&) = delete;
    FxSpriteRenderer& operator=(const FxSpriteRenderer&) = delete;

    enum class Mode { LitSmoke = 1, Additive = 2, Chip = 3 }; // Chip: a lit solid speck (an impact's debris)
    struct Sprite {
        glm::vec3 Pos{0.0f};
        float Size = 0.1f;          // height (metres)
        glm::vec3 Axis{0.0f};       // non-zero: drawn along it, |Axis| x Size long; zero: faces the camera
        float Rot = 0.0f;           // radians, about the view axis
        glm::vec4 Color{1.0f};      // rgb linear (x intensity), a opacity
        Mode Shade = Mode::Additive;
        unsigned Texture = 0;       // GL texture name; 0 = none (smoke and chips are procedural; an additive one a soft dot)
        bool RedMask = false;       // the texture's red channel is the shape, white
        float Aspect = 1.0f;        // width / height
        // > 0: part of the first-person view model (the player's own muzzle flash), its depth squeezed into this front
        // share of the range as the gun's is (Model::SetViewModelDepth) in the game view's camera passes: it draws in
        // front of the gun where it is in front of it, never behind the hand or sights the world-depth flash hid behind.
        float ViewModelDepth = 0.0f;
        float ViewModelScale = 1.0f; // and its FOV stretch, as the gun's (Model::SetViewModelScale)
        // Seen at any distance (a tracer): never dropped as too far or too small (it keeps its own size floor), and past
        // the far plane drawn on it, at the same place and size on screen (the quad scaled about the eye), as the sky is.
        bool Distant = false;
        // Procedural smoke.
        glm::vec4 Smoke{1.0f, 3.0f, 0.5f, 0.65f}; // density, noise scale, turbulence, softness
        float Age = 0.0f, Seed = 0.0f, Evolution = 0.65f;
    };
    void BeginFrame() { m_Sprites.clear(); }
    void Add(const Sprite& s) { m_Sprites.push_back(s); }
    int Queued() const { return (int)m_Sprites.size(); }
    const std::vector<Sprite>& Queue() const { return m_Sprites; }

    // Draws the queued sprites onto the bound target, soft against its depth (resolved here). Returns draw calls.
    int Draw(const glm::mat4& view, const glm::mat4& proj, const HdrTarget* target,
             const std::function<void(Shader&)>& applyFrameState);

    // The program compiled now (Play's start), not on the first shot mid-fight.
    void WarmUp();

private:
    std::vector<Sprite> m_Sprites;
    std::unique_ptr<Shader> m_Program;
    unsigned m_Buffer = 0, m_Vao = 0;
    size_t m_Capacity = 0;
};
