#include "ClipEventExtraction.h"

#include "Renderer/Animation.h"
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

} // namespace ClipEvents
