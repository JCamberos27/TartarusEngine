#include "Tracers.h"

#include "Renderer/FxSpriteRenderer.h"

#include <algorithm>
#include <cmath>

namespace {
constexpr float kAirDensity = 1.225f; // kg/m^3
constexpr float kBurnFade = 0.8f;     // s: a tracer burning out fades over this
} // namespace

float WeaponBallistics::DragPerMetre() const {
    const float r = 0.0005f * std::max(DiameterMm, 0.1f);
    const float area = 3.14159265f * r * r;
    return kAirDensity * std::max(DragCoefficient, 0.0f) * area / (2.0f * 0.001f * std::max(MassGrams, 0.01f));
}

void Tracers::Step(glm::vec3& pos, glm::vec3& vel, float k, float dt) {
    if (!(dt > 0.0f)) return;
    const int n = std::max(1, (int)std::ceil(dt * 240.0f));
    const float h = dt / (float)n;
    for (int i = 0; i < n; ++i) {
        const glm::vec3 a = glm::vec3(0.0f, -kGravity, 0.0f) - k * glm::length(vel) * vel;
        vel += a * h;
        pos += vel * h;
    }
}

void Tracers::Streak::Record(const glm::vec3& p, float age) {
    if (HistN == kHistory) {
        std::rotate(Hist.begin(), Hist.begin() + 1, Hist.end());
        --HistN;
    }
    Hist[HistN++] = glm::vec4(p, age);
}

void Tracers::Fire(const WeaponTracer& look, const WeaponBallistics& b, const glm::vec3& from, const glm::vec3& toward,
                   const glm::vec3* end, bool pellet, float lead) {
    if (!look.Enabled || !(b.Velocity > 0.0f)) return;
    const glm::vec3 aim = (end ? *end : toward) - from;
    const float dist = glm::length(aim);
    if (!(dist > 0.05f)) return;
    if ((int)m_Live.size() >= kMax) m_Live.erase(m_Live.begin());
    Streak s;
    s.Start = s.Pos = from;
    s.Dir0 = aim / dist;
    s.Vel = s.Dir0 * b.Velocity;
    s.K = b.DragPerMetre();
    s.HasEnd = end != nullptr;
    if (end) {
        s.End = *end;
        s.EndDist = dist;
    }
    const float size = pellet ? look.PelletScale : 1.0f;
    s.Trail = std::max(0.0f, look.Trail);
    s.Burn = std::max(0.05f, look.BurnTime);
    s.Width = std::max(0.001f, look.Width * size);
    s.MinAngle = std::max(0.0f, look.MinAngle * size);
    s.HeadSize = std::max(0.0f, look.HeadSize * size);
    s.Color = look.Color * (look.Intensity * (pellet ? look.PelletIntensity : 1.0f));
    s.Record(from, 0.0f);
    m_Live.push_back(s);
    if (lead > 0.0f) {
        Streak& n = m_Live.back(); // advanced alone (the others moved in this frame's Update)
        const glm::vec3 prev = n.Pos;
        Step(n.Pos, n.Vel, n.K, lead);
        n.Age = lead;
        if (n.HasEnd && glm::dot(n.Pos - n.Start, n.Dir0) >= n.EndDist) {
            const float a = glm::dot(prev - n.Start, n.Dir0), c = glm::dot(n.Pos - n.Start, n.Dir0);
            n.Pos = n.End;
            n.Stopped = true;
            n.StopAge = lead * std::clamp((n.EndDist - a) / std::max(c - a, 1e-6f), 0.0f, 1.0f);
            n.Record(n.End, n.StopAge);
        } else n.Record(n.Pos, n.Age);
        n.LastDt = 2.0f * lead;
    }
}

void Tracers::Update(float dt, const Raycast& ray) {
    if (!(dt > 0.0f)) return;
    for (Streak& s : m_Live) {
        s.Age += dt;
        s.LastDt = dt;
        if (s.Stopped) continue;
        const glm::vec3 prev = s.Pos;
        Step(s.Pos, s.Vel, s.K, dt);
        float stopFrac = -1.0f;
        if (s.HasEnd) {
            const float a = glm::dot(prev - s.Start, s.Dir0), c = glm::dot(s.Pos - s.Start, s.Dir0);
            if (c >= s.EndDist) {
                stopFrac = std::clamp((s.EndDist - a) / std::max(c - a, 1e-6f), 0.0f, 1.0f);
                s.Pos = s.End;
            }
        } else if (ray) {
            glm::vec3 hit;
            if (ray(prev, s.Pos, hit)) {
                const float whole = glm::length(s.Pos - prev);
                stopFrac = whole > 1e-6f ? std::clamp(glm::length(hit - prev) / whole, 0.0f, 1.0f) : 0.0f;
                s.Pos = hit;
            }
        }
        if (stopFrac >= 0.0f) {
            s.Stopped = true;
            s.StopAge = s.Age - dt + stopFrac * dt;
            s.Record(s.Pos, s.StopAge);
        } else s.Record(s.Pos, s.Age);
    }
    m_Live.erase(std::remove_if(m_Live.begin(), m_Live.end(),
                                [](const Streak& s) {
                                    const float trail = std::max(s.Trail, 1.2f * s.LastDt);
                                    return s.Age >= s.Burn || (s.Stopped && s.Age - s.StopAge > trail);
                                }),
                 m_Live.end());
}

void Tracers::Submit(FxSpriteRenderer& renderer, const glm::vec3* eye) const {
    for (const Streak& s : m_Live) {
        if (s.HistN < 2) continue;
        const float fade = std::clamp((s.Burn - s.Age) / kBurnFade, 0.0f, 1.0f);
        if (!(fade > 0.0f)) continue;
        const glm::vec3 color = s.Color * fade;
        const float trail = std::max(s.Trail, 1.2f * s.LastDt);
        const float tail = s.Age - trail;
        // The path from the tail's age to the head: the recorded points, the first cut where the tail is.
        auto add = [&](const glm::vec3& a, const glm::vec3& b) {
            const glm::vec3 d = b - a;
            const float len = glm::length(d);
            if (!(len > 1e-3f)) return;
            FxSpriteRenderer::Sprite q;
            q.Shade = FxSpriteRenderer::Mode::Additive;
            q.Distant = true; // a round seen over a kilometre off, past the far plane
            q.Pos = 0.5f * (a + b);
            q.Size = eye ? std::max(s.Width, glm::length(q.Pos - *eye) * s.MinAngle) : s.Width;
            q.Axis = d / len * (len / q.Size);
            q.Color = glm::vec4(color, 1.0f);
            renderer.Add(q);
        };
        for (int i = 1; i < s.HistN; ++i) {
            const glm::vec4 p0 = s.Hist[i - 1], p1 = s.Hist[i];
            if (p1.w <= tail) continue;
            glm::vec3 a(p0);
            if (p0.w < tail && p1.w > p0.w) a = glm::mix(glm::vec3(p0), glm::vec3(p1), (tail - p0.w) / (p1.w - p0.w));
            add(a, glm::vec3(p1));
        }
        // The head: a round glow facing the camera. A round flying away from the eye (the player's own) is seen end-on,
        // its streak a few pixels; this is what reads as the round going in.
        if (s.HeadSize > 0.0f && !s.Stopped) {
            FxSpriteRenderer::Sprite h;
            h.Shade = FxSpriteRenderer::Mode::Additive;
            h.Distant = true;
            h.Pos = s.Pos;
            h.Size = eye ? std::max(s.HeadSize, glm::length(h.Pos - *eye) * s.MinAngle * 2.0f) : s.HeadSize;
            h.Color = glm::vec4(color * 0.8f, 1.0f);
            renderer.Add(h);
        }
    }
}
