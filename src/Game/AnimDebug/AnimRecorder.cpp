#include "AnimRecorder.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <utility>

namespace AnimDebug {

void Recorder::Reserve(std::size_t frames) {
    m_Ring.assign(std::max<std::size_t>(frames, 1), Frame{});
    m_Head = m_Count = 0;
}

void Recorder::Push(const Frame& f) {
    if (m_Ring.empty()) Reserve(kDefaultCapacity);
    if (m_Count < m_Ring.size()) {
        m_Ring[(m_Head + m_Count) % m_Ring.size()] = f;
        ++m_Count;
    } else {
        m_Ring[m_Head] = f;
        m_Head = (m_Head + 1) % m_Ring.size();
    }
}

std::size_t Recorder::FirstWithin(std::size_t last, float seconds) const {
    if (m_Count == 0) return 0;
    last = std::min(last, m_Count - 1);
    const float from = At(last).Time - seconds;
    std::size_t i = last;
    while (i > 0 && At(i - 1).Time >= from) --i;
    return i;
}

std::vector<Step> Steps(const Recorder& r, std::size_t from, std::size_t to) {
    std::vector<Step> out;
    if (r.Empty() || from > to) return out;
    to = std::min(to, r.Size() - 1);
    for (int s = 0; s < 2; ++s) {
        // The planted runs (the first frame of the window planted: not a step - it came down before), lifts shorter than
        // kMinLift merged into the run they break, then runs shorter than kMinPlant dropped (the lock's one-frame catches).
        struct Run { std::size_t First; float Start, End; bool Counted; };
        std::vector<Run> runs;
        for (std::size_t i = from; i <= to; ++i) {
            const Frame& f = r.At(i);
            if (!f.Planted(s)) continue;
            const bool continues = i > from && r.At(i - 1).Planted(s);
            if (continues) { runs.back().End = f.Time; continue; }
            if (!runs.empty() && f.Time - f.Dt - runs.back().End < kMinLift) { runs.back().End = f.Time; continue; }
            runs.push_back({i, f.Time, f.Time, i > from});
        }
        for (const Run& run : runs)
            if (run.Counted && run.End - run.Start + r.At(run.First).Dt >= kMinPlant) out.push_back({s, run.Start, run.First});
    }
    std::sort(out.begin(), out.end(), [](const Step& a, const Step& b) { return a.Time < b.Time; });
    return out;
}

std::vector<Interval> StepIntervals(const std::vector<Step>& steps) {
    std::vector<Interval> out;
    for (std::size_t i = 0; i + 1 < steps.size(); ++i) {
        // The next plant of the other foot (a foot replanting itself - a shuffle - is not a step of the rhythm).
        for (std::size_t j = i + 1; j < steps.size(); ++j) {
            if (steps[j].Side == steps[i].Side) break;
            out.push_back({steps[i].Side, steps[j].Time - steps[i].Time});
            break;
        }
    }
    return out;
}

float Rhythm::Unevenness() const {
    if (LeftToRight <= 0.0f || RightToLeft <= 0.0f) return 0.0f;
    return std::max(LeftToRight, RightToLeft) / std::min(LeftToRight, RightToLeft);
}

Rhythm StepRhythm(const std::vector<Step>& steps, int count) {
    Rhythm r;
    const std::vector<Interval> iv = StepIntervals(steps);
    // The median of each kind over the last `count` intervals: the first step off a stand (a second or more) or one hitch
    // doesn't move it, a gait that is uneven step after step does.
    std::vector<float> kind[2];
    for (std::size_t k = iv.size(); k-- > 0 && (int)(kind[0].size() + kind[1].size()) < count;) kind[iv[k].From].push_back(iv[k].Seconds);
    auto median = [](std::vector<float>& v) {
        if (v.empty()) return 0.0f;
        std::sort(v.begin(), v.end());
        const std::size_t m = v.size() / 2;
        return v.size() % 2 ? v[m] : 0.5f * (v[m - 1] + v[m]);
    };
    r.Pairs = (int)(kind[0].size() + kind[1].size());
    r.LeftToRight = median(kind[0]);
    r.RightToLeft = median(kind[1]);
    return r;
}

float JumpsPerSecond(const Recorder& r, std::size_t from, std::size_t to) {
    if (r.Empty() || from >= to) return 0.0f;
    to = std::min(to, r.Size() - 1);
    int jumps = 0;
    for (std::size_t i = from + 1; i <= to; ++i)
        if (r.At(i).Flags & kJumped) ++jumps;
    const float span = r.At(to).Time - r.At(from).Time;
    return span > 1e-3f ? (float)jumps / span : 0.0f;
}

Flicker FindFlicker(const Recorder& r, std::size_t from, std::size_t to, float window) {
    Flicker best;
    if (r.Empty() || from >= to) return best;
    to = std::min(to, r.Size() - 1);
    // The takes in the order they played (a jump within one take keeps it), with when each began.
    std::vector<std::pair<int, float>> runs;
    for (std::size_t i = from; i <= to; ++i) {
        const Frame& f = r.At(i);
        if (!(f.Flags & kMm) || f.Clip < 0) continue;
        if (runs.empty() || runs.back().first != f.Clip) runs.push_back({f.Clip, f.Time});
    }
    std::map<std::pair<int, int>, int> returns;
    for (std::size_t k = 2; k < runs.size(); ++k)
        if (runs[k].first == runs[k - 2].first && runs[k].second - runs[k - 1].second <= window) {
            const int a = std::min(runs[k].first, runs[k - 1].first), b = std::max(runs[k].first, runs[k - 1].first);
            ++returns[{a, b}];
        }
    for (const auto& [pair, n] : returns)
        if (n > best.Returns) best = {pair.first, pair.second, n};
    return best;
}

float WorstSlide(const Recorder& r, std::size_t from, std::size_t to, int* side) {
    float worst = 0.0f;
    int at = -1;
    if (!r.Empty()) {
        to = std::min(to, r.Size() - 1);
        for (std::size_t i = from; i <= to; ++i)
            for (int s = 0; s < 2; ++s)
                if (r.At(i).Slide[s] > worst) { worst = r.At(i).Slide[s]; at = s; }
    }
    if (side) *side = at;
    return worst;
}

} // namespace AnimDebug
