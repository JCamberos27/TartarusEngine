#pragma once
#include "AudioEngine.h"
#include "AudioSpace.h"
#include "SoundBank.h"
#include "Core/StringId.h"

#include <glm/glm.hpp>

#include <algorithm>

#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

class AudioSpace;

// Plays SoundBank events as engine voices: one voice per layer, a take picked per layer, a shared random pitch and level per play,
// near / far layers weighted by distance, the event's instance cap and the global voice cap (lowest priority, then oldest, stolen
// with a fade), the distance low-pass and wall occlusion kept up to date, and the environment's echoes for events that ask.
class SoundPlayer {
public:
    using InstanceId = std::uint32_t;
    static constexpr InstanceId kNone = 0;

    struct Params {
        glm::vec3 Position{0.0f};
        bool Positioned = false;     // false: 2D (at the listener), whatever the event says
        std::uint64_t StartFrame = 0; // sample-accurate start (AudioEngine::EngineTimeFrames base); 0 = now
        float GainDb = 0.0f;
        float Pitch = 1.0f;          // on top of the event's random pitch
    };

    explicit SoundPlayer(SoundBank& bank) : m_Bank(bank) {}

    InstanceId Play(const std::string& eventId, const Params& p);
    void Stop(InstanceId id, float fadeMs = -1.0f); // -1: the event's steal fade
    void StopAll(float fadeMs = 0.0f);
    void SetPosition(InstanceId id, const glm::vec3& p);
    bool IsPlaying(InstanceId id) const;

    // Per frame: reaps finished instances, follows the listener (distance low-pass) and refreshes occlusion for up to
    // `occlusionRays` positioned instances (round robin). `space` may be null (no occlusion, no echoes).
    void Update(const glm::vec3& listener, AudioSpace* space, float dt, int occlusionRays);
    void SetListener(const glm::vec3& p) { m_Listener = p; }

    int InstanceCount() const { return (int)m_Instances.size(); }
    int MaxVoices = 48;
    int ForcedWalls = -1; // the Sound Test panel's occluder: >= 0 replaces the occlusion rays' answer
    // The listener inside (1) or out (0): outdoor events (SoundEvent::Outdoor) are muffled by as much, eased over kIndoorEaseSeconds.
    float IndoorTarget = 0.0f;
    float Indoor() const { return m_Indoor; }
    static constexpr float kIndoorGain = 0.22f, kIndoorCutoffHz = 650.0f, kIndoorEaseSeconds = 0.35f;
    // The outdoor muffle at an indoor amount: its gain, and its low-pass (log-eased from open to kIndoorCutoffHz). (Pure: tests.)
    static float IndoorGain(float indoor) { return 1.0f + (kIndoorGain - 1.0f) * std::clamp(indoor, 0.0f, 1.0f); }
    static float IndoorCutoffHz(float indoor);
    int Stolen() const { return m_Stolen; }
    int Dropped() const { return m_Dropped; }

    // The distance low-pass: 20 kHz near, halving every 60 m / airAbsorption, not below 1.5 kHz. (Pure: tests.)
    static float AirCutoffHz(float distance, float airAbsorption);
    // Occlusion: per surface crossed, the level and cutoff it leaves.
    static float OcclusionGain(int walls) { return walls <= 0 ? 1.0f : std::pow(0.35f, (float)walls); }
    static float OcclusionCutoffHz(int walls) { return walls <= 0 ? 20000.0f : 1800.0f / (float)walls; }

private:
    struct Voice {
        AudioEngine::SoundHandle Handle = AudioEngine::InvalidHandle;
    };
    struct Instance {
        InstanceId Id = kNone;
        std::string EventId;
        std::uint64_t CapKey = 0; // CapKey(): the event's id hash, and a bit for its echoes (compared per play, no string)
        int Priority = 50;
        float StealFadeMs = 30.0f;
        bool Spatial = false, Occlusion = false, Loop = false, Outdoor = false;
        float AirAbsorption = 0.0f;
        glm::vec3 Position{0.0f};
        std::uint64_t Order = 0;
        std::vector<Voice> Voices;
        int Walls = 0;
        std::uint64_t WallsTicket = AudioSpace::kNoTicket; // its occlusion ray, queued for the physics step's pass (answered a frame later)
        float OccGain = 1.0f, OccCutoff = 20000.0f; // smoothed toward the walls' target
    };

    // Makes room for `voices` more: false when even stealing cannot (everything playing outranks `priority`).
    bool MakeRoom(int voices, int priority);
    void StopInstance(size_t index, float fadeMs);
    static std::uint64_t CapKey(const std::string& eventId, bool echo) { return ((std::uint64_t)StringId(eventId).Value << 1) | (echo ? 1u : 0u); }
    void CapInstances(std::uint64_t capKey, int maxInstances);
    void StartEchoes(const SoundEvent& e, const glm::vec3& source, std::uint64_t startFrame, float gain, float pitch, AudioSpace* space);
    void ApplyFilter(Instance& in);

    SoundBank& m_Bank;
    std::vector<Instance> m_Instances;
    InstanceId m_NextId = 1;
    std::uint64_t m_Order = 0;
    glm::vec3 m_Listener{0.0f};
    AudioSpace* m_Space = nullptr;
    size_t m_OcclusionCursor = 0;
    int m_Stolen = 0, m_Dropped = 0;
    float m_Indoor = 0.0f;
};
