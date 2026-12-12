#pragma once
// Tracers: every round (every pellet) is a burning streak that leaves the barrel as seen, on the line to the crosshair's
// point (a pellet on its own line in the spread), and flies as the round would: at the ammunition's muzzle velocity,
// slowed by the air (quadratic drag from its mass, calibre and drag coefficient) and pulled down by gravity. A round
// that struck something (the shot's ray) ends there; one that struck nothing (into the sky, past the range) flies on,
// arcing down, until it meets the world (a ray along each frame's flight) or burns out. The streak is its path over the
// last Trail seconds (at least a frame's flight, so a fast round draws a line, not dashes); additive FxSpriteRenderer
// sprites, soft against the scene's depth, with a glow at the head.
#include <glm/glm.hpp>

#include <array>
#include <functional>
#include <vector>

class FxSpriteRenderer;

// The round in flight (a weapon file's fire.ballistics): a pellet's own, for a shotgun.
struct WeaponBallistics {
    float Velocity = 715.0f;      // m/s at the muzzle
    float MassGrams = 3.4f;
    float DiameterMm = 5.6f;
    float DragCoefficient = 0.3f; // Cd: a pointed rifle round ~0.3, a round-nosed pistol round ~0.27, a ball ~0.47
    // k (1/m): drag slows the round by k |v|^2, against its motion (sea-level air, 1.225 kg/m^3).
    float DragPerMetre() const;
};

// A gun's tracer look (a weapon file's fire.tracer).
struct WeaponTracer {
    bool Enabled = true;
    float Width = 0.012f;     // m, up close
    // ... and never thinner than this angle (radians) seen from the eye: ~1.7 px at 1080p, so one far off still reads.
    float MinAngle = 0.0016f;
    float HeadSize = 0.035f;  // m: the glow at the head (and never under 2 x the angle floor); 0 = none
    float Intensity = 7.0f;   // x Color (HDR)
    glm::vec3 Color{1.0f, 0.74f, 0.42f};
    float Trail = 0.022f;     // s of flight the streak spans (at least one frame's)
    // s: it goes out (fading over the last 0.8 s) if it has not struck anything by then; long enough to watch a round
    // fired into the sky arc over and fall.
    float BurnTime = 10.0f;
    // A round of pellets: each pellet's streak this much of the width (and glow) and of the intensity.
    float PelletScale = 1.0f, PelletIntensity = 0.6f;
};

class Tracers {
public:
    // Does the segment a -> b meet the world? `hit` the point. (None: a round that struck nothing flies until it burns out.)
    using Raycast = std::function<bool(const glm::vec3& a, const glm::vec3& b, glm::vec3& hit)>;

    // One round (pellet) leaving `from` (the muzzle as seen) aimed at `toward`; `end`: where it struck (its flight ends
    // there), null when it struck nothing. `lead` s of flight it already has (half the frame it was fired in: the flash
    // covers the muzzle end). Past kMax the oldest go.
    void Fire(const WeaponTracer& look, const WeaponBallistics& ballistics, const glm::vec3& from, const glm::vec3& toward,
              const glm::vec3* end, bool pellet = false, float lead = 0.0f);
    void Update(float dt, const Raycast& ray = nullptr);
    // `eye`: the camera, for the width's floor (none: the width as set).
    void Submit(FxSpriteRenderer& renderer, const glm::vec3* eye = nullptr) const;
    void Clear() { m_Live.clear(); }
    int Live() const { return (int)m_Live.size(); }

    // One flight step: gravity and drag (k 1/m) over dt, in steps of at most 1/240 s.
    static void Step(glm::vec3& pos, glm::vec3& vel, float k, float dt);
    static constexpr float kGravity = 9.81f;
    static constexpr int kMax = 256; // (rounds into the sky live BurnTime: a mag dump and a few 870 shells in flight)
    static constexpr int kHistory = 8;

private:
    struct Streak {
        glm::vec3 Start{0.0f}, Dir0{0.0f, 0.0f, -1.0f};
        glm::vec3 Pos{0.0f}, Vel{0.0f};
        float K = 0.0f, Age = 0.0f, LastDt = 1.0f / 60.0f;
        bool HasEnd = false, Stopped = false;
        glm::vec3 End{0.0f};
        float EndDist = 0.0f, StopAge = 0.0f;
        float Trail = 0.022f, Burn = 10.0f, Width = 0.012f, MinAngle = 0.0016f, HeadSize = 0.035f;
        glm::vec3 Color{1.0f};
        std::array<glm::vec4, kHistory> Hist{}; // (position, age), oldest first
        int HistN = 0;
        void Record(const glm::vec3& p, float age);
    };
    std::vector<Streak> m_Live;
};
