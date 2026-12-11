#pragma once
// What the runtime needs from a clip, without depending on how clips are stored: a ClipSource samples a pose at a time
// and carries its metadata (length, loop, measured speed, timed events, foot sync markers, foot contact windows, the
// left-hand IK weight curve). Clips are found by string id through a ClipProvider the caller injects, so the state
// machine never sees the bake format: the baked library, a Model's own imported clips (ModelClip) and synthetic test
// clips (KeyedPoseClip) all plug in the same way.
#include "AnimPose.h"
#include "StringId.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

class Model;

namespace Anim {

// FNV-1a of a name: event names, weapon classes. 0 is never returned for a non-empty name. StringId's hash: a literal
// hashes at compile time (`StringId("footstep_l").Value` or a constexpr StringId), so prefer that on a per-frame path.
constexpr std::uint32_t AnimHash(std::string_view name) { return StringId(name).Value; }

// A timed clip event ("footstep_l", "footstep_r", "mag_out", ...), at `Time` seconds into the clip.
struct ClipEvent {
    float Time = 0.0f;
    std::string Name;
    std::uint32_t Hash = 0; // AnimHash(Name); filled by ClipMeta::Finalize
};

// A foot plant used to keep blended clips in step: the moment foot `Foot` (0 left, 1 right) lands, `Time` seconds in.
struct SyncMarker {
    float Time = 0.0f;
    int Foot = 0;
};

// Seconds a foot is planted; Start > End wraps over a looping clip's end.
struct ContactWindow {
    float Start = 0.0f, End = 0.0f;
};

struct CurveKey {
    float Time = 0.0f, Value = 0.0f;
};

// The clip's root motion at one instant, in the body's own frame: what an in-place clip's capsule has to do to move as
// the take did (measured on its root-motion twin at bake).
struct RootMotionKey {
    float Forward = 0.0f; // m/s along the facing
    float Right = 0.0f;   // m/s to the right
    float YawRate = 0.0f; // degrees/s, + right
};

// Which foot is in the air: LU = the left foot up (the right planted), RU = the right foot up.
enum class FootPhase : std::uint8_t { Any, LU, RU };

struct ClipMeta {
    float Length = 0.0f; // seconds
    bool Loop = true;
    float Speed = 0.0f;  // m/s the clip's root travels at (measured at bake); 0 = in place / unknown
    std::vector<ClipEvent> Events;       // sorted by time (Finalize)
    std::vector<SyncMarker> SyncMarkers; // sorted by time (Finalize)
    std::vector<ContactWindow> Contacts[2];
    std::vector<CurveKey> LeftHandIK;    // the left hand's IK weight over the clip; empty = 1 throughout
    // Root motion: the curve (keys RootMotionRate apart from t = 0), and the turn over the clip (+ right; a loop: per
    // cycle). A clip with a turn but no curve turns at the even rate TurnDeg / Length.
    std::vector<RootMotionKey> RootMotion;
    float RootMotionRate = 30.0f;
    float TurnDeg = 0.0f;

    // Sorts events and markers, fills event hashes. Call once the metadata is filled in.
    void Finalize();
    // `t` (seconds, any value) folded into [0, Length]: wrapped for a loop, clamped otherwise.
    float Wrap(float t) const;
    bool InContact(int foot, float t) const; // t as Wrap
    // A foot is up when it isn't in contact and the other is. Any when both or neither are down, or no contacts are known.
    FootPhase PhaseAt(float t) const;
    float LeftHandIKAt(float t) const;
    // Calls f(const ClipEvent&) for every event in [t0, t1) of unwrapped clip time (t1 >= t0; a loop's events repeat
    // every Length, so one long step can cross several). A clip that doesn't loop also fires its events at exactly
    // Length once t1 reaches it.
    template <class F> void ForEachEvent(float t0, float t1, F&& f) const;
    bool HasRootMotion() const { return !RootMotion.empty() || std::fabs(TurnDeg) > 1e-3f; }
    // The root motion at `t` (as Wrap; linear between keys).
    RootMotionKey RootMotionAt(float t) const;
    // Where the root gets from `t0` to `t1` (clip seconds, t1 >= t0, not wrapped: a loop's cycles add up) in the frame
    // the body has at t0: x right, y forward (m), z the turn (degrees, + right). Integrated over the curve's keys.
    glm::vec3 RootDelta(float t0, float t1) const;
    // The first time the curve's speed (forward and right) meets `speed`: rising for a clip that ends faster than it
    // starts (a start), falling for one that ends slower (a stop). 0 without a curve or when the clip's first key is
    // already past `speed` that way; the end when it never gets there.
    float SpeedMatchTime(float speed) const;
    // The first time the root has no more than `distance` (m, forward and right) still to go before the clip ends: a
    // stop fitted to how far the body really slides. 0 without a curve or when the clip goes no farther than that;
    // `distance` 0: where its motion ends (within a millimetre).
    float DistanceMatchTime(float distance) const;
    // The last sync marker at or before `t` (wrapped; a loop looks back across its start): its index, -1 when none.
    int MarkerBefore(float t, float& secondsSince) const;
    // Where `t` falls in the stride, 0..1: 0 the right foot landing, 0.5 the left's, even between landings (a loop
    // marked for one foot only: its landing at 0 or 0.5, the cycle even from there). -1 when the clip doesn't loop, has
    // no landings, or two of them fall together (a stand: both feet down from the start).
    float StridePhaseAt(float t) const;
};

class ClipSource {
public:
    virtual ~ClipSource() = default;
    virtual const ClipMeta& Meta() const = 0;
    // The pose `seconds` into the clip (as ClipMeta::Wrap). `out` is resized to the skeleton's bone count; every bone is
    // written (bones the clip doesn't animate get their bind transform).
    virtual void Sample(float seconds, Pose& out) const = 0;
    // Only `bones` (ascending) need be written (a masked layer's): the rest of `out` may be left as it is. `out` must
    // already have the skeleton's size. Default: the whole pose.
    virtual void SampleBones(float seconds, Pose& out, const std::vector<int>& bones) const {
        (void)bones;
        Sample(seconds, out);
    }
};

class ClipProvider {
public:
    virtual ~ClipProvider() = default;
    // The clip with id `id`, null when there is none. Pointers stay valid as long as the provider lives.
    virtual const ClipSource* FindClip(const std::string& id) const = 0;
};

// A provider over clips held in a map: owned (Add) or borrowed (AddRef).
class MapClipProvider : public ClipProvider {
public:
    const ClipSource* FindClip(const std::string& id) const override;
    void Add(const std::string& id, std::unique_ptr<ClipSource> clip);
    void AddRef(const std::string& id, const ClipSource* clip);

private:
    std::vector<std::unique_ptr<ClipSource>> m_Owned;
    std::unordered_map<std::string, const ClipSource*> m_Clips;
};

// A synthetic clip: key poses at times, interpolated (lerp / nlerp). Tests, procedural poses, tools.
class KeyedPoseClip : public ClipSource {
public:
    ClipMeta M;
    std::vector<float> Times; // ascending; the first at 0
    std::vector<Pose> Keys;   // one per time, each the skeleton's bone count
    const ClipMeta& Meta() const override { return M; }
    void Sample(float seconds, Pose& out) const override;
    void SampleBones(float seconds, Pose& out, const std::vector<int>& bones) const override;

private:
    // The key pair around `seconds` and the fraction between them (b == a past the last key of a clip that doesn't loop).
    void Locate(float seconds, size_t& a, size_t& b, float& f) const;
};

// One of a Model's own imported clips (Model::SampleLocalPose) as a ClipSource; `Meta` filled from the model (length)
// and whatever the caller adds (events, contacts).
class ModelClip : public ClipSource {
public:
    ModelClip(const Model& model, int clip, bool loop);
    ClipMeta M;
    const ClipMeta& Meta() const override { return M; }
    void Sample(float seconds, Pose& out) const override;

private:
    const Model* m_Model;
    int m_Clip;
};

// ---------------------------------------------------------------------------------------------------------------------

template <class F> void ClipMeta::ForEachEvent(float t0, float t1, F&& f) const {
    if (Events.empty() || !(t1 > t0) || !(Length > 0.0f)) return;
    if (!Loop) {
        const float a = std::max(0.0f, t0), b = std::min(t1, Length);
        for (const ClipEvent& e : Events)
            if ((e.Time >= a && e.Time < b) || (t1 >= Length && t0 < Length && e.Time >= Length)) f(e);
        return;
    }
    // Loop: walk the cycles [t0, t1) touches.
    const float cycleStart = std::floor(t0 / Length) * Length;
    for (float base = cycleStart; base < t1; base += Length) {
        for (const ClipEvent& e : Events) {
            const float at = base + std::min(e.Time, Length - 1e-6f);
            if (at >= t0 && at < t1) f(e);
        }
        if (base > t0 + 1000.0f * Length) break; // a runaway step (huge dt): enough
    }
}

} // namespace Anim
