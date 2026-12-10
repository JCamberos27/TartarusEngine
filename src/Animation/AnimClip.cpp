#include "AnimClip.h"

#include "Model.h"

#include <algorithm>
#include <cmath>

namespace Anim {

std::uint32_t AnimHash(std::string_view name) {
    if (name.empty()) return 0;
    std::uint32_t h = 2166136261u;
    for (char c : name) {
        h ^= (std::uint8_t)c;
        h *= 16777619u;
    }
    return h ? h : 1u;
}

void ClipMeta::Finalize() {
    for (ClipEvent& e : Events) e.Hash = AnimHash(e.Name);
    std::stable_sort(Events.begin(), Events.end(), [](const ClipEvent& a, const ClipEvent& b) { return a.Time < b.Time; });
    std::stable_sort(SyncMarkers.begin(), SyncMarkers.end(), [](const SyncMarker& a, const SyncMarker& b) { return a.Time < b.Time; });
    std::stable_sort(LeftHandIK.begin(), LeftHandIK.end(), [](const CurveKey& a, const CurveKey& b) { return a.Time < b.Time; });
}

float ClipMeta::Wrap(float t) const {
    if (!(Length > 0.0f) || !std::isfinite(t)) return 0.0f;
    if (!Loop) return std::clamp(t, 0.0f, Length);
    float m = std::fmod(t, Length);
    if (m < 0.0f) m += Length;
    return m;
}

bool ClipMeta::InContact(int foot, float t) const {
    if (foot < 0 || foot > 1) return false;
    t = Wrap(t);
    for (const ContactWindow& w : Contacts[foot]) {
        if (w.Start <= w.End) {
            if (t >= w.Start && t <= w.End) return true;
        } else if (t >= w.Start || t <= w.End) {
            return true; // wraps over the loop's end
        }
    }
    return false;
}

FootPhase ClipMeta::PhaseAt(float t) const {
    if (Contacts[0].empty() && Contacts[1].empty()) return FootPhase::Any;
    const bool l = InContact(0, t), r = InContact(1, t);
    if (l == r) return FootPhase::Any;
    return l ? FootPhase::RU : FootPhase::LU;
}

float ClipMeta::LeftHandIKAt(float t) const {
    if (LeftHandIK.empty()) return 1.0f;
    t = Wrap(t);
    if (t <= LeftHandIK.front().Time) return LeftHandIK.front().Value;
    for (size_t i = 1; i < LeftHandIK.size(); ++i) {
        const CurveKey& a = LeftHandIK[i - 1];
        const CurveKey& b = LeftHandIK[i];
        if (t <= b.Time) {
            const float span = b.Time - a.Time;
            return span > 1e-6f ? a.Value + (b.Value - a.Value) * ((t - a.Time) / span) : b.Value;
        }
    }
    return LeftHandIK.back().Value;
}

RootMotionKey ClipMeta::RootMotionAt(float t) const {
    RootMotionKey k;
    if (RootMotion.empty()) {
        if (Length > 0.0f) k.YawRate = TurnDeg / Length;
        return k;
    }
    t = Wrap(t);
    const float x = std::max(0.0f, t * RootMotionRate);
    const size_t i = std::min((size_t)x, RootMotion.size() - 1);
    const size_t j = std::min(i + 1, RootMotion.size() - 1);
    const float f = std::clamp(x - (float)i, 0.0f, 1.0f);
    const RootMotionKey& a = RootMotion[i];
    const RootMotionKey& b = RootMotion[j];
    k.Forward = a.Forward + (b.Forward - a.Forward) * f;
    k.Right = a.Right + (b.Right - a.Right) * f;
    k.YawRate = a.YawRate + (b.YawRate - a.YawRate) * f;
    return k;
}

glm::vec3 ClipMeta::RootDelta(float t0, float t1) const {
    glm::vec3 d(0.0f);
    if (!(t1 > t0) || !HasRootMotion()) return d;
    if (!Loop) {
        t0 = std::clamp(t0, 0.0f, Length);
        t1 = std::clamp(t1, 0.0f, Length);
    }
    const float step = 1.0f / std::max(1.0f, RootMotionRate * 4.0f);
    float yaw = 0.0f; // degrees turned since t0
    for (float t = t0; t < t1 - 1e-6f; t += step) {
        const float h = std::min(step, t1 - t);
        const RootMotionKey k = RootMotionAt(t + 0.5f * h); // midpoint
        const float mid = glm::radians(yaw + 0.5f * k.YawRate * h);
        const float c = std::cos(mid), s = std::sin(mid);
        // The body's forward and right after turning `mid` to the right: forward (sin, cos), right (cos, -sin) in (x, y).
        d.x += (k.Forward * s + k.Right * c) * h;
        d.y += (k.Forward * c - k.Right * s) * h;
        yaw += k.YawRate * h;
    }
    d.z = yaw;
    return d;
}

float ClipMeta::SpeedMatchTime(float speed) const {
    if (RootMotion.empty()) return 0.0f;
    auto at = [&](size_t i) { return std::hypot(RootMotion[i].Forward, RootMotion[i].Right); };
    // Whether the clip speeds up (a start) or slows down (a stop) is its own curve's, not the entry speed's: a stop
    // entered faster than it ever moves starts at its beginning.
    const bool rising = at(0) < at(RootMotion.size() - 1);
    if (rising ? speed <= at(0) : speed >= at(0)) return 0.0f;
    for (size_t i = 1; i < RootMotion.size(); ++i) {
        const float a = at(i - 1), b = at(i);
        if (rising ? b >= speed : b <= speed) {
            const float f = std::fabs(b - a) > 1e-6f ? std::clamp((speed - a) / (b - a), 0.0f, 1.0f) : 1.0f;
            return std::min(Length, ((float)(i - 1) + f) / RootMotionRate);
        }
    }
    return Length;
}

float ClipMeta::DistanceMatchTime(float distance) const {
    if (RootMotion.size() < 2) return 0.0f;
    auto at = [&](size_t i) { return std::hypot(RootMotion[i].Forward, RootMotion[i].Right); };
    const float step = 1.0f / std::max(1.0f, RootMotionRate);
    float total = 0.0f;
    for (size_t i = 1; i < RootMotion.size(); ++i) total += 0.5f * (at(i - 1) + at(i)) * step;
    const float want = std::max(distance, 1e-3f);
    if (total <= want) return 0.0f;
    float left = total;
    for (size_t i = 1; i < RootMotion.size(); ++i) {
        const float seg = 0.5f * (at(i - 1) + at(i)) * step;
        if (left - seg <= want) {
            const float f = seg > 1e-9f ? std::clamp((left - want) / seg, 0.0f, 1.0f) : 1.0f;
            return std::min(Length, ((float)(i - 1) + f) * step);
        }
        left -= seg;
    }
    return std::min(Length, (float)(RootMotion.size() - 1) * step);
}

int ClipMeta::MarkerBefore(float t, float& secondsSince) const {
    secondsSince = 0.0f;
    if (SyncMarkers.empty()) return -1;
    t = Wrap(t);
    for (int i = (int)SyncMarkers.size() - 1; i >= 0; --i)
        if (SyncMarkers[(size_t)i].Time <= t) {
            secondsSince = t - SyncMarkers[(size_t)i].Time;
            return i;
        }
    if (!Loop) return -1;
    // Before the first marker of a loop: the last one, a cycle back.
    secondsSince = t + (Length - SyncMarkers.back().Time);
    return (int)SyncMarkers.size() - 1;
}

float ClipMeta::StridePhaseAt(float t) const {
    if (!Loop || !(Length > 0.0f) || SyncMarkers.empty()) return -1.0f;
    const int n = (int)SyncMarkers.size();
    for (int i = 0; i + 1 < n; ++i)
        if (SyncMarkers[(size_t)i + 1].Time - SyncMarkers[(size_t)i].Time < 0.05f) return -1.0f;
    if (n > 1 && SyncMarkers.front().Time + Length - SyncMarkers.back().Time < 0.05f) return -1.0f;
    float since = 0.0f;
    const int k = MarkerBefore(t, since);
    if (k < 0) return -1.0f;
    const SyncMarker& m = SyncMarkers[(size_t)k];
    const SyncMarker& next = SyncMarkers[(size_t)((k + 1) % n)];
    const float span = k + 1 < n ? next.Time - m.Time : next.Time + Length - m.Time;
    const float f = std::clamp(since / std::max(span, 1e-4f), 0.0f, 1.0f);
    // Landings alternate: each is half a stride; one foot's only: a whole one.
    const float p = (m.Foot == 1 ? 0.0f : 0.5f) + (next.Foot != m.Foot ? 0.5f : 1.0f) * f;
    return p - std::floor(p);
}

const ClipSource* MapClipProvider::FindClip(const std::string& id) const {
    const auto it = m_Clips.find(id);
    return it == m_Clips.end() ? nullptr : it->second;
}

void MapClipProvider::Add(const std::string& id, std::unique_ptr<ClipSource> clip) {
    if (!clip) return;
    m_Clips[id] = clip.get();
    m_Owned.push_back(std::move(clip));
}

void MapClipProvider::AddRef(const std::string& id, const ClipSource* clip) {
    if (clip) m_Clips[id] = clip;
}

namespace {
// Key-to-key interpolation: nlerp (keys are close in time, so it matches slerp to well under a hundredth of a degree)
// at a fraction of slerp's cost.
inline LocalTRS KeyLerp(const LocalTRS& a, const LocalTRS& b, float t) {
    LocalTRS o;
    o.T = a.T + (b.T - a.T) * t;
    o.S = a.S + (b.S - a.S) * t;
    const float sign = glm::dot(a.R, b.R) < 0.0f ? -1.0f : 1.0f;
    const glm::quat q(a.R.w + (b.R.w * sign - a.R.w) * t, a.R.x + (b.R.x * sign - a.R.x) * t,
                      a.R.y + (b.R.y * sign - a.R.y) * t, a.R.z + (b.R.z * sign - a.R.z) * t);
    o.R = q * (1.0f / std::sqrt(glm::dot(q, q)));
    return o;
}
} // namespace

void KeyedPoseClip::Locate(float seconds, size_t& a, size_t& b, float& f) const {
    const float t = M.Wrap(seconds);
    const size_t n = std::min(Times.size(), Keys.size());
    size_t i = 0;
    while (i + 1 < n && Times[i + 1] <= t) ++i;
    a = i;
    b = i;
    f = 0.0f;
    if (i + 1 < n) {
        b = i + 1;
        const float span = Times[i + 1] - Times[i];
        f = span > 1e-6f ? (t - Times[i]) / span : 1.0f;
    } else if (M.Loop && n > 1 && M.Length > Times[i]) {
        // Past the last key: a loop blends back to the first key over the rest of the cycle.
        b = 0;
        f = (t - Times[i]) / (M.Length - Times[i]);
    }
}

void KeyedPoseClip::Sample(float seconds, Pose& out) const {
    if (Keys.empty()) return;
    size_t ia, ib;
    float f;
    Locate(seconds, ia, ib, f);
    const Pose& a = Keys[ia];
    const Pose& b = Keys[ib];
    out.resize(a.size());
    for (size_t k = 0; k < a.size() && k < b.size(); ++k) out[k] = KeyLerp(a[k], b[k], f);
}

void KeyedPoseClip::SampleBones(float seconds, Pose& out, const std::vector<int>& bones) const {
    if (Keys.empty()) return;
    size_t ia, ib;
    float f;
    Locate(seconds, ia, ib, f);
    const Pose& a = Keys[ia];
    const Pose& b = Keys[ib];
    if (out.size() != a.size()) out.resize(a.size());
    for (int k : bones)
        if ((size_t)k < a.size() && (size_t)k < b.size()) out[(size_t)k] = KeyLerp(a[(size_t)k], b[(size_t)k], f);
}

ModelClip::ModelClip(const Model& model, int clip, bool loop) : m_Model(&model), m_Clip(clip) {
    M.Length = model.AnimationLength(clip);
    M.Loop = loop;
}

void ModelClip::Sample(float seconds, Pose& out) const {
    m_Model->SampleLocalPose(m_Clip, M.Wrap(seconds), M.Loop ? AnimationWrapMode::Loop : AnimationWrapMode::ClampForever, out);
}

} // namespace Anim
