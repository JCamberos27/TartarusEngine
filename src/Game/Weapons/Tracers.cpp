#include "Tracers.h"

#include "Renderer/FxSpriteRenderer.h"

#include <algorithm>

Tracers::Span Tracers::SpanAt(float age, float speed, float length, float dist) {
    Span s;
    const float travelled = std::max(0.0f, age) * std::max(0.0f, speed);
    s.Head = std::min(travelled, dist);
    s.Tail = std::clamp(travelled - std::max(0.0f, length), 0.0f, dist);
    s.Done = travelled - std::max(0.0f, length) >= dist;
    return s;
}

void Tracers::Fire(const WeaponTracer& look, const glm::vec3& from, const glm::vec3& to, float scale) {
    if (!look.Enabled || !(look.Speed > 0.0f)) return;
    const glm::vec3 d = to - from;
    const float dist = glm::length(d);
    if (!(dist > 0.05f)) return;
    if ((int)m_Live.size() >= kMax) m_Live.erase(m_Live.begin());
    Streak s;
    s.From = from;
    s.Dir = d / dist;
    s.Dist = dist;
    s.Speed = look.Speed;
    s.Length = look.Length;
    s.Width = std::max(0.001f, look.Width * scale);
    s.MinAngle = std::max(0.0f, look.MinAngle * scale);
    s.HeadSize = std::max(0.0f, look.HeadSize * scale);
    s.Color = look.Color * (look.Intensity * scale);
    // Already half a streak out on the frame it is fired (the flash covers the muzzle end), not a dot at the muzzle.
    s.Age = 0.5f * look.Length / look.Speed;
    m_Live.push_back(s);
}

void Tracers::Update(float dt) {
    for (Streak& s : m_Live) s.Age += std::max(0.0f, dt);
    m_Live.erase(std::remove_if(m_Live.begin(), m_Live.end(),
                                [](const Streak& s) { return SpanAt(s.Age, s.Speed, s.Length, s.Dist).Done; }),
                 m_Live.end());
}

void Tracers::Submit(FxSpriteRenderer& renderer, const glm::vec3* eye) const {
    for (const Streak& s : m_Live) {
        const Span sp = SpanAt(s.Age, s.Speed, s.Length, s.Dist);
        const float len = sp.Head - sp.Tail;
        if (!(len > 1e-3f)) continue;
        FxSpriteRenderer::Sprite q;
        q.Shade = FxSpriteRenderer::Mode::Additive;
        q.Pos = s.From + s.Dir * (0.5f * (sp.Head + sp.Tail));
        q.Size = eye ? std::max(s.Width, glm::length(q.Pos - *eye) * s.MinAngle) : s.Width;
        q.Axis = s.Dir * (len / q.Size); // drawn along the flight, len long
        q.Color = glm::vec4(s.Color, 1.0f);
        renderer.Add(q);
        // The head: a round glow facing the camera. A round flying away from the eye (the player's own) is seen end-on,
        // its streak a few pixels; this is what reads as the round going in.
        if (s.HeadSize > 0.0f && sp.Head < s.Dist) {
            FxSpriteRenderer::Sprite h;
            h.Shade = FxSpriteRenderer::Mode::Additive;
            h.Pos = s.From + s.Dir * sp.Head;
            h.Size = eye ? std::max(s.HeadSize, glm::length(h.Pos - *eye) * s.MinAngle * 2.5f) : s.HeadSize;
            h.Color = glm::vec4(s.Color * 0.8f, 1.0f);
            renderer.Add(h);
        }
    }
}
