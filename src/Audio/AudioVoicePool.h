#pragma once
#include <cstdint>

// The bookkeeping of the audio engine's voice pool: a fixed number of slots, caps (in total and per mixer bus), a priority per
// voice, and the rule for which voice gives way when a new one has no free slot (voice stealing). No miniaudio and no heap: the
// whole pool is one fixed array, so Decide / Occupy / Release can run in AudioEngine::Play without allocating, and the rules are
// unit-testable without an audio device.
//
// A voice is judged by (priority, audibility, age): the lowest priority gives way first, among equals the quietest as heard now,
// among equals the oldest. A new voice that ranks below every candidate is itself dropped rather than evicting a better one.
namespace AudioVoicePool {

constexpr std::uint32_t kMaxVoices = 128; // the hard cap: slots in the pool (a handle's index must fit 16 bits)
constexpr int kBuses = 3;                 // AudioEngine::kBusCount

// The distance models of AudioEngine::Rolloff, as the pool needs them to estimate how loud a voice is for the listener.
enum class Falloff : std::uint8_t { Inverse, Linear, Exponential };

// What the pool knows about a voice. The mixing code keeps it current (SetVolume, SetPosition, SetOcclusion ...) because the
// stealing rule judges a voice by what it sounds like now.
struct Info {
    std::uint8_t Bus = 0;
    std::uint8_t Priority = 128;   // higher = more important; 0..255
    bool Looping = false;
    float Gain = 1.0f;             // volume x the mix's duck x the occlusion gain: everything before the distance
    bool Spatial = false;
    float Position[3] = {0.0f, 0.0f, 0.0f};
    float MinDistance = 1.0f, MaxDistance = 40.0f, Rolloff = 1.0f;
    Falloff Model = Falloff::Inverse;
    std::uint64_t Seq = 0;         // start order, set by Occupy
};

// The linear gain of the distance model at `distance` (1 inside MinDistance), the same curves miniaudio applies.
float DistanceGain(const Info& v, float distance);
// How loud the voice is for a listener at `listener`: Gain x the distance gain (just Gain for a voice that isn't spatial).
float Audibility(const Info& v, const float listener[3]);

struct Limits {
    std::uint32_t Total = kMaxVoices;                  // voices alive at once, at most kMaxVoices
    std::uint32_t PerBus[kBuses] = {64, 48, 48};       // alive at once on one bus (Weapons, Footsteps, Ambience)
};

// The default priority of a voice whose caller states none: gunfire is never evicted by a footstep, an ambience bed outranks
// the one-shots around it.
std::uint8_t DefaultPriority(int bus);

class Pool {
public:
    enum class Verdict { Free, Steal, Reject };
    struct Decision {
        Verdict V = Verdict::Reject;
        std::uint32_t Slot = 0;     // Free: a free slot to take. Steal: the voice to evict first (Release it, then Occupy it).
    };

    Pool() { Reset(); }
    void Reset();
    void SetLimits(const Limits& limits);
    const Limits& GetLimits() const { return m_Limits; }

    // What to do with a new voice `incoming`: take a free slot, evict a voice, or be dropped. Doesn't change the pool.
    Decision Decide(const Info& incoming, const float listener[3]) const;
    // Marks `slot` taken by `info` (a Free slot, or a Stolen one after its Release); returns the slot's generation.
    std::uint16_t Occupy(std::uint32_t slot, const Info& info);
    // Frees `slot` and bumps its generation, so every handle to its previous occupant stops resolving. No-op on a free slot.
    void Release(std::uint32_t slot);

    bool Used(std::uint32_t slot) const { return slot < kMaxVoices && m_Slots[slot].Used; }
    std::uint16_t Generation(std::uint32_t slot) const { return slot < kMaxVoices ? m_Slots[slot].Generation : 0; }
    // The voice in `slot` (nullptr when free): its Info is what the mixing code updates.
    Info* Get(std::uint32_t slot) { return Used(slot) ? &m_Slots[slot].I : nullptr; }
    const Info* Get(std::uint32_t slot) const { return Used(slot) ? &m_Slots[slot].I : nullptr; }

    std::uint32_t Active() const { return m_Active; }
    std::uint32_t ActiveOnBus(int bus) const { return bus >= 0 && bus < kBuses ? m_PerBus[bus] : 0; }
    // Since Reset: voices evicted for a new one, and new voices dropped for want of a slot they could take.
    std::uint64_t Stolen() const { return m_Stolen; }
    std::uint64_t Rejected() const { return m_Rejected; }
    void NoteStolen() { ++m_Stolen; }
    void NoteRejected() { ++m_Rejected; }

private:
    struct Slot {
        bool Used = false;
        std::uint16_t Generation = 1; // never 0: a live handle is never InvalidHandle
        Info I;
    };
    Slot m_Slots[kMaxVoices];
    std::uint32_t m_FreeStack[kMaxVoices];
    std::uint32_t m_FreeCount = 0;
    std::uint32_t m_PerBus[kBuses] = {};
    std::uint32_t m_Active = 0;
    std::uint64_t m_Seq = 0, m_Stolen = 0, m_Rejected = 0;
    Limits m_Limits;
};

} // namespace AudioVoicePool
