#include "AnimRecorder.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <utility>

namespace AnimDebug {

void Recorder::Reserve(std::size_t frames) {
    m_Ring.assign(std::max<std::size_t>(frames, 1), Frame{});
    m_Head = m_Count = 0;
}

void Recorder::Push(const Frame& f) {
    if (m_Ring.empty()) Reserve(kDefaultCapacity);
    // Byte copies (Frame is plain data): the padding goes with it, as the capture zeroed it (a saved moment is the bytes).
    if (m_Count < m_Ring.size()) {
        std::memcpy(&m_Ring[(m_Head + m_Count) % m_Ring.size()], &f, sizeof(Frame));
        ++m_Count;
    } else {
        std::memcpy(&m_Ring[m_Head], &f, sizeof(Frame));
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

std::vector<Step> Steps(const Recorder& r, std::size_t from, std::size_t to, std::vector<Step>* replants) {
    std::vector<Step> out;
    if (replants) replants->clear();
    if (r.Empty() || from > to) return out;
    to = std::min(to, r.Size() - 1);
    for (int s = 0; s < 2; ++s) {
        // The planted runs (the first frame of the window planted: not a step - it came down before), lifts shorter than
        // kMinLift merged into the run they break, then runs shorter than kMinPlant dropped (the lock's one-frame catches).
        // Each run remembers whether the foot swung since the last one; before the window's first run that is unknown
        // unless a swing is seen.
        struct Run { std::size_t First; float Start, End; bool Counted, Swung, Known; };
        std::vector<Run> runs;
        bool swung = false, known = false;
        for (std::size_t i = from; i <= to; ++i) {
            const Frame& f = r.At(i);
            if (f.Swinging(s)) swung = known = true;
            if (!f.Planted(s)) continue;
            const bool continues = i > from && r.At(i - 1).Planted(s);
            if (continues) { runs.back().End = f.Time; continue; }
            if (!runs.empty() && f.Time - f.Dt - runs.back().End < kMinLift && !swung) { runs.back().End = f.Time; continue; }
            runs.push_back({i, f.Time, f.Time, i > from, swung, known});
            swung = false;
            known = true; // (from here on the foot's swings are seen)
        }
        // A dropped run's swing carries to the next (a catch just before the real plant doesn't take the swing with it).
        bool carry = false;
        for (const Run& run : runs) {
            const bool swungBefore = run.Swung || carry;
            if (run.End - run.Start + r.At(run.First).Dt < kMinPlant) { carry = swungBefore; continue; }
            carry = false;
            if (!run.Counted) continue;
            if (swungBefore) out.push_back({s, run.Start, run.First});
            else if (run.Known && replants) replants->push_back({s, run.Start, run.First});
        }
    }
    auto byTime = [](const Step& a, const Step& b) { return a.Time < b.Time; };
    std::sort(out.begin(), out.end(), byTime);
    if (replants) std::sort(replants->begin(), replants->end(), byTime);
    return out;
}

std::size_t FrameAt(const Recorder& r, float t) {
    if (r.Empty()) return 0;
    std::size_t lo = 0, hi = r.Size() - 1; // the first frame at or after t
    if (t >= r.At(hi).Time) return hi;
    while (lo < hi) {
        const std::size_t mid = (lo + hi) / 2;
        if (r.At(mid).Time < t) lo = mid + 1;
        else hi = mid;
    }
    return lo > 0 && t - r.At(lo - 1).Time < r.At(lo).Time - t ? lo - 1 : lo;
}

float ScrubViewEnd(float prevEnd, float cursor, float oldest, float newest, float window) {
    float end = std::clamp(prevEnd, cursor + window * 0.25f, cursor + window * 0.75f);
    end = std::min(end, newest);
    return std::max(end, std::min(oldest + window, newest));
}

Flights WalkFlights(const Recorder& r, std::size_t from, std::size_t to) {
    Flights out;
    if (r.Empty() || from > to) return out;
    to = std::min(to, r.Size() - 1);
    std::size_t start = 0;
    int frames = 0;
    float air = 0.0f; // s the run has lasted (its frames' steps: the same at any frame rate)
    auto close = [&](std::size_t last) {
        if (air >= kMinFlight - 1e-4f) {
            const float a = r.At(start).Time - r.At(start).Dt, b = r.At(last).Time;
            ++out.Count;
            out.Longest = std::max(out.Longest, b - a);
            out.Spans.push_back({a, b});
        }
        frames = 0;
        air = 0.0f;
    };
    for (std::size_t i = from; i <= to; ++i) {
        const Frame& f = r.At(i);
        const bool up = (f.Flags & kMm) && f.Gait == kGaitWalk && (f.Flags & kGrounded) && !f.Planted(0) && !f.Planted(1);
        if (up) {
            if (frames++ == 0) start = i;
            air += f.Dt;
        }
        else if (frames) close(i - 1);
    }
    if (frames) close(to);
    return out;
}

FootContact::Result FootContact::Step(const glm::vec3& ankle, const glm::vec3& ball, float ground, float dt) {
    Result r;
    const float h = ankle.y - ground, hb = ball.y - ground;
    // The flat pose is learnt only from a foot over the ground: one under it (a crouch's first frames, a teleport's body
    // catching up, a lower stair) would drag the floors down, and at 1 cm/s they took 30-40 s to come back - every foot
    // read as up meanwhile.
    const bool overGround = h > kFloorAnkleMin && hb > -kSoleContact;
    if (m_HaveFloor) {
        m_AnkleFloor += 0.01f * dt;
        m_BallFloor += 0.01f * dt;
    }
    if (overGround) {
        m_AnkleFloor = m_HaveFloor ? std::min(m_AnkleFloor, h) : h;
        m_BallFloor = m_HaveFloor ? std::min(m_BallFloor, hb) : hb;
        m_HaveFloor = true;
    }
    const glm::vec2 at(ankle.x, ankle.z), atBall(ball.x, ball.z);
    const bool had = m_Have && dt > 0.0f;
    // The foot's own speed over the ground (the slower of the ankle and the ball): a swing.
    r.Swinging = had && std::min(glm::length(at - m_Prev), glm::length(atBall - m_PrevBall)) / dt > kSwingSpeed;
    m_Prev = at;
    m_PrevBall = atBall;
    m_Have = true;
    // The sole. Flat, the ankle stands A over the ground and the ball B, the line between them (length L) dropping s = (A-B)/L;
    // the heel is kHeelBack behind the ankle and the toe tip kToeAhead past the ball, both on the ground. In the line's own
    // frame - f along it, n perpendicular to it in the vertical plane, toward the ground - those two points have fixed
    // coordinates, and the foot (a rigid body) carries them round as it rolls onto its heel or its toe.
    float sole = std::min(h, hb);
    m_Heel = ankle;
    m_Toe = ball;
    const glm::vec3 d = ball - ankle;
    const float L = glm::length(d);
    if (L > 0.03f && m_HaveFloor) {
        const float s = std::clamp((m_AnkleFloor - m_BallFloor) / L, -0.95f, 0.95f), c = std::sqrt(1.0f - s * s);
        auto coords = [&](const glm::vec2& v) { return glm::vec2(v.x * c - v.y * s, -v.x * s - v.y * c); }; // (along f, along n)
        const glm::vec2 heel = coords(glm::vec2(-kHeelBack, -m_AnkleFloor)), toe = coords(glm::vec2(L * c + kToeAhead, -m_AnkleFloor));
        const glm::vec3 f = d / L, down(0.0f, -1.0f, 0.0f);
        glm::vec3 n = down - glm::dot(down, f) * f;
        if (glm::length(n) > 1e-3f) {
            n = glm::normalize(n);
            m_Heel = ankle + f * heel.x + n * heel.y;
            m_Toe = ankle + f * toe.x + n * toe.y;
            sole = std::min(m_Heel.y, m_Toe.y) - ground;
        }
    }
    r.Sole = sole;
    // The contact point's speed: the lower of the heel and the toe tip, against where that same point was last frame. A foot
    // rolling over its heel (or its toe) keeps that point still while its ankle and ball move on.
    const bool heelLow = m_Heel.y <= m_Toe.y;
    const glm::vec2 pivot = heelLow ? glm::vec2(m_Heel.x, m_Heel.z) : glm::vec2(m_Toe.x, m_Toe.z);
    const float speed = had && m_HavePivot ? glm::length(pivot - (heelLow ? m_PrevHeel : m_PrevToe)) / dt : 0.0f;
    m_PrevHeel = glm::vec2(m_Heel.x, m_Heel.z);
    m_PrevToe = glm::vec2(m_Toe.x, m_Toe.z);
    m_HavePivot = true;
    // (A swinging foot passes within a centimetre of the ground mid-swing: down only while slower than kPlantSpeed.)
    const bool down = speed < kPlantSpeed && (sole < kSoleContact || (sole < kStillHeight && speed < kStillSpeed));
    if (!down) {
        m_DownTime = 0.0f;
        m_Planted = false;
        return r;
    }
    // Down for kSettle s before it counts (the foot coming down; 3 frames at 60 fps, 8 at 144).
    if ((m_DownTime += dt) < kSettle - 1e-4f) return r;
    r.Planted = true;
    const bool first = !m_Planted;
    m_Planted = true;
    if (first || h < m_Low - 0.001f) { // settling: the slide counts from the foot's lowest point in the plant
        m_Low = first ? h : std::min(h, m_Low);
        m_At = at;
        m_Ball = atBall;
    }
    r.Slide = std::min(glm::length(at - m_At), glm::length(atBall - m_Ball));
    return r;
}

ShortSteps FindShortSteps(const std::vector<Interval>& gaps, float since) {
    ShortSteps out;
    for (const Interval& v : gaps) {
        if (v.Start < since || v.Speed < kShortStepSpeed || v.FromStand) continue;
        out.Repeats += v.Repeat ? 1 : 0;
        if (v.Meters >= kShortStep) continue;
        out.Shortest = out.Count ? std::min(out.Shortest, v.Meters) : v.Meters;
        ++out.Count;
    }
    return out;
}

namespace {
// The capsule's travel over a step (its mean speed times the time), from step a's frame to step b's.
void Measure(Interval& v, const Step& a, const Step& b, const Recorder* rec) {
    if (!rec || b.Index <= a.Index || b.Index >= rec->Size()) return;
    float sum = 0.0f;
    for (std::size_t k = a.Index + 1; k <= b.Index; ++k) sum += rec->At(k).Speed * rec->At(k).Dt;
    v.Meters = sum;
    v.Speed = v.Seconds > 1e-4f ? sum / v.Seconds : 0.0f;
    for (std::size_t k = a.Index + 1; k-- > 0;) { // a stand within kFromStand before the first step
        if (rec->At(k).Time < rec->At(a.Index).Time - kFromStand) break;
        if (rec->At(k).Speed < 0.3f) { v.FromStand = true; break; }
    }
}
} // namespace

std::vector<Interval> StepGaps(const std::vector<Step>& steps, const Recorder* rec) {
    std::vector<Interval> out;
    for (std::size_t i = 1; i < steps.size(); ++i) {
        Interval v;
        v.From = steps[i].Side;
        v.Seconds = steps[i].Time - steps[i - 1].Time;
        v.Start = steps[i - 1].Time;
        v.Repeat = steps[i].Side == steps[i - 1].Side;
        Measure(v, steps[i - 1], steps[i], rec);
        out.push_back(v);
    }
    return out;
}

std::vector<Interval> StepIntervals(const std::vector<Step>& steps, const Recorder* rec) {
    std::vector<Interval> out;
    for (std::size_t i = 0; i + 1 < steps.size(); ++i) {
        // The next plant of the other foot (a foot replanting itself - a shuffle - is not a step of the rhythm).
        for (std::size_t j = i + 1; j < steps.size(); ++j) {
            if (steps[j].Side == steps[i].Side) break;
            Interval v;
            v.From = steps[i].Side;
            v.Seconds = steps[j].Time - steps[i].Time;
            v.Start = steps[i].Time;
            Measure(v, steps[i], steps[j], rec);
            out.push_back(v);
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
