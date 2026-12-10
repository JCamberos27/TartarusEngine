#pragma once
// Tracers: every round (every pellet) draws a hot streak from the muzzle as seen to where it struck (or the range's
// end). The head flies at Speed m/s (well under a real round's, so the eye catches it), the streak trailing Length
// metres behind it (shorter just out of the muzzle), then the tail runs into the end point and it is gone. Additive
// FxSpriteRenderer streaks with a glow at the head, soft against the scene's depth: a wall in between hides it.
#include <glm/glm.hpp>

#include <vector>

class FxSpriteRenderer;

// A gun's tracer look (a weapon file's fire.tracer).
struct WeaponTracer {
    bool Enabled = true;
    float Speed = 320.0f;   // m/s the head flies at
    float Length = 4.0f;    // m: the streak behind the head
    float Width = 0.022f;   // m, up close
    // ... and never thinner than this angle (radians) seen from the eye: ~2 px at 1080p, so a streak 20 m off still reads.
    float MinAngle = 0.003f;
    float HeadSize = 0.07f; // m: the glow at the head (x 2.5 the angle floor far off); 0 = none
    float Intensity = 7.0f; // x Color (HDR)
    glm::vec3 Color{1.0f, 0.74f, 0.42f};
    // A round of pellets: each pellet's streak this much of the width and the intensity.
    float PelletScale = 0.6f;
};

class Tracers {
public:
    // One round's (one pellet's) streak from `from` to `to`; `scale` shrinks it (a pellet's). Past kMax the oldest go.
    void Fire(const WeaponTracer& look, const glm::vec3& from, const glm::vec3& to, float scale = 1.0f);
    void Update(float dt);
    // `eye`: the camera, for the width's floor (none: the width as set).
    void Submit(FxSpriteRenderer& renderer, const glm::vec3* eye = nullptr) const;
    void Clear() { m_Live.clear(); }
    int Live() const { return (int)m_Live.size(); }

    // Where a streak is `age` seconds after it left: its tail and head along from -> to (distance `dist`), clamped to
    // the line. Done once the tail reaches the end.
    struct Span {
        float Tail = 0.0f, Head = 0.0f;
        bool Done = false;
    };
    static Span SpanAt(float age, float speed, float length, float dist);

    static constexpr int kMax = 96;

private:
    struct Streak {
        glm::vec3 From{0.0f}, Dir{0.0f, 0.0f, -1.0f};
        float Dist = 0.0f, Age = 0.0f;
        float Speed = 320.0f, Length = 4.0f, Width = 0.018f, MinAngle = 0.003f, HeadSize = 0.07f;
        glm::vec3 Color{1.0f};
    };
    std::vector<Streak> m_Live;
};
