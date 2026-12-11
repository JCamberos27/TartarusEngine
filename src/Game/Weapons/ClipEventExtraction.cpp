#include "ClipEventExtraction.h"

#include "Animation/Animation.h"
#include "WeaponClip.h"

#include <algorithm>
#include <cmath>

namespace ClipEvents {

float Offset(const glm::mat4& a, const glm::mat4& b, float leverArm) {
    const float moved = glm::length(glm::vec3(a[3]) - glm::vec3(b[3]));
    const glm::quat qa = glm::normalize(glm::quat_cast(glm::mat3(a)));
    const glm::quat qb = glm::normalize(glm::quat_cast(glm::mat3(b)));
    const float d = std::min(1.0f, std::abs(glm::dot(qa, qb)));
    const float angle = 2.0f * std::acos(d);
    return moved + leverArm * angle;
}

int FirstDepartureFromStart(const BoneTrack& t, const ClipEventSettings& s) {
    if (t.Transforms.empty()) return -1;
    for (int i = 1; i < (int)t.Transforms.size(); ++i)
        if (Offset(t.Transforms[(std::size_t)i], t.Transforms.front(), s.LeverArm) > s.Threshold) return i;
    return -1;
}

int SettledAtEnd(const BoneTrack& t, const ClipEventSettings& s) {
    if (t.Transforms.empty()) return -1;
    for (int i = (int)t.Transforms.size() - 2; i >= 0; --i)
        if (Offset(t.Transforms[(std::size_t)i], t.Transforms.back(), s.LeverArm) > s.Threshold) return i + 1;
    return -1;
}

int FurthestFromStart(const BoneTrack& t, const ClipEventSettings& s) {
    int best = -1;
    float bestOffset = s.Threshold;
    for (int i = 1; i < (int)t.Transforms.size(); ++i) {
        const float o = Offset(t.Transforms[(std::size_t)i], t.Transforms.front(), s.LeverArm);
        if (o > bestOffset) { bestOffset = o; best = i; }
    }
    return best;
}

int ReturnToStartAfter(const BoneTrack& t, int from, const ClipEventSettings& s) {
    if (from < 0) return -1;
    for (int i = from + 1; i < (int)t.Transforms.size(); ++i)
        if (Offset(t.Transforms[(std::size_t)i], t.Transforms.front(), s.LeverArm) <= s.Threshold) return i;
    return -1;
}

int LastBeforeJump(const BoneTrack& t, const ClipEventSettings& s) {
    int best = -1;
    float bestStep = s.Threshold;
    for (int i = 1; i < (int)t.Transforms.size(); ++i) {
        const float o = Offset(t.Transforms[(std::size_t)i], t.Transforms[(std::size_t)i - 1], s.LeverArm);
        if (o > bestStep) { bestStep = o; best = i - 1; }
    }
    return best;
}

bool TrackFromClip(const WeaponClip& clip, const std::string& bone, const std::string& frame, float rate, BoneTrack& out) {
    const int b = clip.NodeIndex(bone), f = clip.NodeIndex(frame);
    if (b < 0 || f < 0 || !(rate > 0.0f)) return false;
    out.SampleRate = rate;
    out.Transforms.clear();
    const int samples = (int)std::lround(clip.Length() * rate) + 1;
    std::vector<LocalTRS> pose;
    std::vector<glm::mat4> globals;
    for (int i = 0; i < samples; ++i) {
        clip.SamplePose((float)i / rate, pose);
        clip.Globals(pose, globals);
        out.Transforms.push_back(AffineInverse(globals[f]) * globals[b]);
    }
    return true;
}

namespace {
float SpeedAt(const HandTrack& t, size_t i) {
    return i == 0 ? 0.0f : glm::length(t.Points[i] - t.Points[i - 1]) * t.SampleRate;
}
bool SpeedMinimum(const HandTrack& t, size_t i) {
    return i > 0 && i + 1 < t.Points.size() && SpeedAt(t, i) <= SpeedAt(t, i - 1) && SpeedAt(t, i) < SpeedAt(t, i + 1);
}
} // namespace

bool MagazineEventsFromHand(const HandTrack& t, const glm::vec3& magwell, const glm::vec3& grip, float& magOut, float& magIn) {
    const size_t n = t.Points.size();
    auto dist = [&](size_t i, const glm::vec3& p) { return glm::length(t.Points[i] - p); };
    size_t i = 0;
    while (i < n && dist(i, grip) <= 0.03f) ++i; // leaves the grip
    size_t grab = n;
    for (; i < n && grab == n; ++i)
        if (SpeedMinimum(t, i) && dist(i, magwell) < 0.25f) grab = i;
    if (grab == n) return false;
    size_t out = grab + 1;
    while (out < n && glm::length(t.Points[out] - t.Points[grab]) <= 0.01f) ++out;
    size_t away = out;
    while (away < n && dist(away, magwell) <= 0.4f) ++away;
    if (out >= n || away >= n) return false;
    size_t back = away;
    while (back < n && dist(back, grip) > 0.03f) ++back;
    size_t seat = n;
    for (size_t k = away; k < back; ++k)
        if (SpeedMinimum(t, k) && (seat == n || dist(k, magwell) < dist(seat, magwell))) seat = k;
    if (seat == n) return false;
    magOut = (float)out / t.SampleRate;
    magIn = (float)seat / t.SampleRate;
    return true;
}

int NearestSample(const HandTrack& t, const glm::vec3& point) {
    int best = -1;
    for (size_t i = 0; i < t.Points.size(); ++i)
        if (best < 0 || glm::length(t.Points[i] - point) < glm::length(t.Points[(size_t)best] - point)) best = (int)i;
    return best;
}

} // namespace ClipEvents
