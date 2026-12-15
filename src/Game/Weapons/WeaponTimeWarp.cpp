#include "WeaponTimeWarp.h"

#include <algorithm>
#include <cmath>

namespace {
float Smooth01(float x) {
    x = std::clamp(x, 0.0f, 1.0f);
    return x * x * (3.0f - 2.0f * x);
}

// The y of the polyline through `knots` (x rising) at `x`, clamped to its ends; `xi` / `yi` pick the axes.
float Map(const std::vector<glm::vec2>& knots, float v, int xi, int yi) {
    if (knots.empty()) return 0.0f;
    if (!(v > knots.front()[xi])) return knots.front()[yi];
    if (!(v < knots.back()[xi])) return knots.back()[yi];
    // The segment holding v: the first knot past it, and the one before.
    std::size_t hi = 1;
    while (hi + 1 < knots.size() && knots[hi][xi] < v) ++hi;
    const glm::vec2 a = knots[hi - 1], b = knots[hi];
    const float span = b[xi] - a[xi];
    const float t = span > 0.0f ? (v - a[xi]) / span : 0.0f;
    return a[yi] + (b[yi] - a[yi]) * t;
}
} // namespace

WeaponTimeWarp WeaponTimeWarp::Identity(float length) {
    WeaponTimeWarp w;
    const float l = std::max(length, 0.0f);
    w.m_Knots = {glm::vec2(0.0f), glm::vec2(l, l)};
    return w;
}

bool WeaponTimeWarp::Build(float actionDuration, const std::vector<WeaponEvent>& actionEvents, float clipLength,
                           const std::vector<WeaponEvent>& clipEvents, WeaponTimeWarp& out, std::string* error) {
    auto fail = [&](const std::string& why) {
        if (error) *error = why;
        return false;
    };
    if (!(actionDuration > 0.0f) || !std::isfinite(actionDuration)) return fail("the action's duration is not positive");
    if (!(clipLength > 0.0f) || !std::isfinite(clipLength)) return fail("the clip's length is not positive");
    std::vector<glm::vec2> knots{glm::vec2(0.0f)};
    std::vector<std::string> names;
    // The shared events, in timeline order.
    std::vector<std::pair<float, float>> shared;
    std::vector<std::string> sharedNames;
    // An event that happens more than once pairs by occurrence: the action's nth with the clip's nth.
    for (std::size_t ai = 0; ai < actionEvents.size(); ++ai) {
        const WeaponEvent& a = actionEvents[ai];
        std::size_t nth = 0;
        for (std::size_t k = 0; k < ai; ++k) nth += actionEvents[k].Name == a.Name;
        for (const WeaponEvent& c : clipEvents) {
            if (c.Name != a.Name) continue;
            if (nth > 0) {
                --nth;
                continue;
            }
            if (a.Time < 0.0f || a.Time > actionDuration) return fail("event '" + a.Name + "' is outside the action");
            if (c.Time < 0.0f || c.Time > clipLength) return fail("event '" + a.Name + "' is outside the clip");
            shared.emplace_back(a.Time, c.Time);
            sharedNames.push_back(a.Name);
            break;
        }
    }
    std::vector<std::size_t> order(shared.size());
    for (std::size_t i = 0; i < order.size(); ++i) order[i] = i;
    std::stable_sort(order.begin(), order.end(), [&](std::size_t l, std::size_t r) { return shared[l].first < shared[r].first; });
    for (std::size_t i : order) {
        const glm::vec2 k(shared[i].first, shared[i].second);
        const glm::vec2 prev = knots.back();
        // An event at an end of both sides sits on the end knot already (shot at 0 of a fire clip).
        if (k.x == prev.x && k.y == prev.y) continue;
        // An event at the action's start but inside the clip starts the clip there: what comes before it in the clip is
        // skipped (a double-action revolver's trigger pull: the hammer falls as the shot leaves, on the press).
        if (names.empty() && k.x == 0.0f && prev == glm::vec2(0.0f) && k.y > 0.0f) {
            knots.back() = k;
            names.push_back(sharedNames[i]);
            continue;
        }
        if (!(k.x > prev.x) || !(k.y > prev.y)) {
            const std::string before = names.empty() ? std::string("the start") : "'" + names.back() + "'";
            return fail("event '" + sharedNames[i] + "' comes before " + before +
                        " on one side and after it on the other (or at the same time): the clip's event order must match "
                        "the timeline's");
        }
        knots.push_back(k);
        names.push_back(sharedNames[i]);
    }
    const glm::vec2 end(actionDuration, clipLength);
    if (knots.back() != end) {
        if (!(end.x > knots.back().x) || !(end.y > knots.back().y))
            return fail("event '" + names.back() + "' is at the end of one side but not the other");
        knots.push_back(end);
    }
    out.m_Knots = std::move(knots);
    return true;
}

void WeaponTimeWarp::Pace(const std::vector<float>& clipSpeed, float rate) {
    if (clipSpeed.size() < 2 || m_Knots.size() < 2 || !(rate > 0.0f)) return;
    double mean = 0.0;
    for (float v : clipSpeed) mean += std::max(v, 0.0f);
    mean /= (double)clipSpeed.size();
    if (!(mean > 1e-6)) return;
    auto speedAt = [&](float t) {
        const float x = std::clamp(t * rate, 0.0f, (float)(clipSpeed.size() - 1));
        const std::size_t i = std::min((std::size_t)x, clipSpeed.size() - 2);
        const float f = x - (float)i;
        return std::max(0.0f, clipSpeed[i] + (clipSpeed[i + 1] - clipSpeed[i]) * f);
    };
    std::vector<glm::vec2> out{m_Knots.front()};
    for (std::size_t s = 1; s < m_Knots.size(); ++s) {
        const glm::vec2 a = m_Knots[s - 1], b = m_Knots[s];
        const float C = b.y - a.y, A = b.x - a.x;
        const int n = std::max(2, (int)std::ceil(C * rate));
        if (!(C > 0.0f) || !(A > 0.0f) || std::fabs(A / C - 1.0f) < 0.02f || n > 4096) {
            out.push_back(b);
            continue;
        }
        // Each step's weight: 1 standing still, 0.5 at the clip's mean speed, 0.2 at twice it.
        const float h = C / (float)n;
        std::vector<float> q((std::size_t)n);
        for (int k = 0; k < n; ++k) {
            const float v = speedAt(a.y + h * ((float)k + 0.5f)) / (float)mean;
            q[(std::size_t)k] = 1.0f / (1.0f + v * v);
        }
        // Action time per step h * f(q): stretched, f = 1 + l*q (solved directly); squeezed, f = 1 / (1 + l*q), whose
        // sum falls as l rises (solved by halving).
        std::vector<float> f((std::size_t)n, 1.0f);
        if (A > C) {
            // Stretched: no step slower than kMinRate (f = 1 + l*q, capped), and what that leaves goes to one pause at
            // the stillest moment (a hand on the magazine, a held pose), eased in and out over kPauseSteps each side:
            // a 2.5x stretch was slow motion through the whole take.
            constexpr double kMaxF = 1.0 / 0.8;
            constexpr int kPauseSteps = 5;
            // (a still step, under half the clip's mean speed, may slow as far as it takes: nothing shows it). The cap
            // lifts over kStillFrom..kStillTo of the stillness, not at once: a switch at 0.8 changed the clip's rate
            // 0.29x -> 0.8x in one step as its motion began (the crouched AK reload's start), and 0.8x -> 0.2x as a
            // hand came to rest (the left hand seating the magazine: 19 -> 8 mm/step).
            constexpr float kStillFrom = 0.7f, kStillTo = 0.9f;
            auto capped = [&](double f, float q) {
                const double free = Smooth01((q - kStillFrom) / (kStillTo - kStillFrom));
                return f > kMaxF ? kMaxF + free * (f - kMaxF) : f;
            };
            auto total = [&](double l) {
                double t = 0.0;
                for (float x : q) t += capped(1.0 + l * x, x);
                return t;
            };
            const double want = (double)A / (double)h;
            double l = 0.0;
            if (total(1e6) <= want) {
                l = 1e6;
            } else {
                double lo = 0.0, hi = 1.0;
                while (total(hi) < want && hi < 1e6) hi *= 2.0;
                for (int it = 0; it < 60; ++it) {
                    const double mid = 0.5 * (lo + hi);
                    (total(mid) < want ? lo : hi) = mid;
                }
                l = hi;
            }
            for (int k = 0; k < n; ++k) f[(std::size_t)k] = (float)capped(1.0 + l * q[(std::size_t)k], q[(std::size_t)k]);
            double left = want - total(l);
            if (left > 1e-4) {
                int still = 0;
                for (int k = 1; k < n; ++k)
                    if (q[(std::size_t)k] > q[(std::size_t)still]) still = k;
                double wsum = 0.0;
                std::vector<double> w((std::size_t)n, 0.0);
                for (int k = std::max(0, still - kPauseSteps); k <= std::min(n - 1, still + kPauseSteps); ++k) {
                    const double u = (double)(k - still) / (double)(kPauseSteps + 1);
                    w[(std::size_t)k] = 0.5 * (1.0 + std::cos(3.14159265358979 * u));
                    wsum += w[(std::size_t)k];
                }
                for (int k = 0; k < n; ++k) f[(std::size_t)k] += (float)(left * w[(std::size_t)k] / wsum);
            }
        } else {
            auto total = [&](double l) {
                double t = 0.0;
                for (float x : q) t += 1.0 / (1.0 + l * x);
                return t * h;
            };
            double lo = 0.0, hi = 1.0;
            while (total(hi) > A && hi < 1e6) hi *= 2.0;
            for (int it = 0; it < 60; ++it) {
                const double mid = 0.5 * (lo + hi);
                (total(mid) > A ? lo : hi) = mid;
            }
            for (int k = 0; k < n; ++k) f[(std::size_t)k] = (float)(1.0 / (1.0 + hi * q[(std::size_t)k]));
        }
        float x = a.x;
        for (int k = 0; k + 1 < n; ++k) {
            x += h * f[(std::size_t)k];
            const glm::vec2 knot(std::min(x, b.x), a.y + h * (float)(k + 1));
            if (knot.x > out.back().x && knot.x < b.x) out.push_back(knot);
        }
        out.push_back(b); // the event exactly where it was
    }
    m_Knots = std::move(out);
}

float WeaponTimeWarp::ClipTime(float actionTime) const { return Map(m_Knots, actionTime, 0, 1); }
float WeaponTimeWarp::ActionTime(float clipTime) const { return Map(m_Knots, clipTime, 1, 0); }

float WeaponTimeWarp::RateAt(float actionTime) const {
    if (m_Knots.size() < 2) return 1.0f;
    std::size_t hi = 1;
    while (hi + 1 < m_Knots.size() && m_Knots[hi].x <= actionTime) ++hi;
    const glm::vec2 a = m_Knots[hi - 1], b = m_Knots[hi];
    return b.x > a.x ? (b.y - a.y) / (b.x - a.x) : 1.0f;
}
