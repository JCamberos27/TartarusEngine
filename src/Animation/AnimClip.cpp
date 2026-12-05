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
