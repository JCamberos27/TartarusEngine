#include "WeaponTimeWarp.h"

#include <algorithm>
#include <cmath>

namespace {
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

float WeaponTimeWarp::ClipTime(float actionTime) const { return Map(m_Knots, actionTime, 0, 1); }
float WeaponTimeWarp::ActionTime(float clipTime) const { return Map(m_Knots, clipTime, 1, 0); }

float WeaponTimeWarp::RateAt(float actionTime) const {
    if (m_Knots.size() < 2) return 1.0f;
    std::size_t hi = 1;
    while (hi + 1 < m_Knots.size() && m_Knots[hi].x <= actionTime) ++hi;
    const glm::vec2 a = m_Knots[hi - 1], b = m_Knots[hi];
    return b.x > a.x ? (b.y - a.y) / (b.x - a.x) : 1.0f;
}
