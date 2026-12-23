#pragma once
// Piecewise-linear time warp: plays a clip so its own marked events land exactly on an action timeline's (the FP/TP
// sync contract, WeaponDefinition.h).
//
// Knots are (action time, clip time) pairs: (0, 0), one per event the clip and the timeline both name, and
// (duration, clip length). Between two knots the clip runs at a constant rate, so every shared event lands exactly on
// its timeline time and the clip still starts at its first frame and ends on its last. The knots must rise strictly in
// both times (an event order the two disagree on is an error, not a fold-back), so the map is monotonic and invertible.
// Events only one side names are not knots: the timeline's own (ammo_refill) are gameplay, the clip's own are free.
#include "WeaponDefinition.h"

#include <glm/glm.hpp>

#include <string>
#include <vector>

class WeaponTimeWarp {
public:
    // Identity over [0, length].
    static WeaponTimeWarp Identity(float length);

    // Builds the warp. False (and `error` set, `out` untouched) when a duration is not positive, a shared event lies
    // outside its side's range, two shared events are in a different order (or at the same time) on the two sides.
    static bool Build(float actionDuration, const std::vector<WeaponEvent>& actionEvents, float clipLength,
                      const std::vector<WeaponEvent>& clipEvents, WeaponTimeWarp& out, std::string* error = nullptr);

    // Re-paces each segment by the clip's motion, its knots (the shared events) kept exactly: the time a segment gains
    // or loses goes mostly to its slow frames (a hand at rest, a held pose), so a stretched take isn't slow motion
    // through its fast moves and a squeezed one doesn't blur them. `clipSpeed` the clip's motion per 1/`rate` s (any
    // unit: only its shape counts); empty or still, nothing changes.
    void Pace(const std::vector<float>& clipSpeed, float rate = 30.0f);

    // Clip time for an action time (clamped to the ends), and its inverse.
    float ClipTime(float actionTime) const;
    float ActionTime(float clipTime) const;
    // The clip's playback rate over the segment holding `actionTime` (clip seconds per action second).
    float RateAt(float actionTime) const;

    float ActionDuration() const { return m_Knots.empty() ? 0.0f : m_Knots.back().x; }
    float ClipLength() const { return m_Knots.empty() ? 0.0f : m_Knots.back().y; }
    const std::vector<glm::vec2>& Knots() const { return m_Knots; } // x action time, y clip time

private:
    std::vector<glm::vec2> m_Knots;
};
