#pragma once
#include "AudioSpace.h"
#include "Jobs.h"
#include "SoundBank.h"
#include "SoundPlayer.h"

#include <glm/glm.hpp>

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <future>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

class Camera;
class World;

// The game's audio, one per session (Application owns it). Loads project/audio/ (sounds/*.sound.json, mix.json, reverb.json),
// reloads any of them when they change on disk (tuning is heard without a restart), decodes the sounds on a worker thread, and
// each frame follows the listener, the listener's room and the occlusion and reflection rays.
//
// Timing: game code states when a sound happens in game time (seconds, GameAudio::Now() base); FrameFor() turns that into an
// engine frame for a sample-accurate start. The mapping runs a steady clock locked loosely to the device (a slow correction, a snap
// past a big drift) a fixed lookahead ahead of it, so shots 85.7 ms apart in game time are 85.7 ms apart at the speaker, however
// the frames and the device periods fall.
class GameAudio {
public:
    struct FrameIn {
        World* World = nullptr;
        const Camera* Listener = nullptr;
        bool Playing = false;
        float Dt = 0.0f;
        std::string_view ScenePath; // the scene file (its name picks the ambience); not copied unless it changes
    };

    GameAudio();
    ~GameAudio();
    GameAudio(const GameAudio&) = delete;
    GameAudio& operator=(const GameAudio&) = delete;

    static GameAudio* Get(); // the session's instance (null before Application makes it)

    void Update(const FrameIn& in);

    SoundBank& Bank() { return m_Bank; }
    SoundPlayer& Player() { return m_Player; }
    AudioSpace& Space() { return m_Space; }

    // Plays an event now, or at a game time `at` (>= 0) inside this frame.
    SoundPlayer::InstanceId Play(const std::string& eventId, const glm::vec3* position = nullptr, double at = -1.0, float gainDb = 0.0f);

    double Now() const { return m_GameTime; }        // game seconds at this frame
    std::uint64_t FrameFor(double gameTime) const;   // the engine frame a game instant plays on
    static constexpr double kLookaheadSeconds = 0.012;

    glm::vec3 ListenerPosition() const { return m_ListenerPos; }
    glm::vec3 ListenerForward() const { return m_ListenerFwd; }

    // The outdoor bed for a scene at a time of day (mix.json "ambience": { "day": id, "night": id, "nightFrom": 18.5,
    // "nightUntil": 6.0, "scenes": { "<scene stem>": id } }): a scene's own entry first, else day or night by the hour.
    struct AmbienceConfig {
        std::string Day, Night;
        float NightFrom = 18.5f, NightUntil = 6.0f;
        std::map<std::string, std::string> Scenes;
    };
    static const std::string& AmbienceFor(const AmbienceConfig& c, const std::string& sceneStem, float hours);
    const AmbienceConfig& Ambience() const { return m_AmbienceConfig; }
    const std::string& AmbienceEvent() const { return m_AmbienceEvent; }

    // Load state, for the panel.
    const std::vector<std::string>& Errors() const { return m_Errors; }
    int PendingDecodes() const { return m_Decoding ? 1 : 0; }
    void ReloadAll();

    // Sound Test ratings: project/audio/ratings.json, { "<event id>": { "rating": 1..5, "notes": "..." } }.
    struct Rating { int Stars = 0; std::string Notes; };
    std::map<std::string, Rating>& Ratings() { return m_Ratings; }
    void SaveRatings();
    void SaveVariantSelection(); // the selected variants into mix.json's "variants"

private:
    void LoadMix();
    void StartDecode();
    void PollHotReload(float dt);

    SoundBank m_Bank;
    SoundPlayer m_Player{m_Bank};
    AudioSpace m_Space;
    std::vector<std::string> m_Errors;
    std::map<std::string, Rating> m_Ratings;

    double m_GameTime = 0.0;
    double m_ClockFrame = -1.0; // the engine frame Now() maps to (fractional)
    glm::vec3 m_ListenerPos{0.0f}, m_ListenerFwd{0.0f, 0.0f, -1.0f};

    std::uint64_t m_SceneLoads = ~0ull;
    std::string m_ScenePath;
    std::string m_SceneStem; // m_ScenePath's file name without the extension, made when the scene changes
    bool m_WasPlaying = false;

    Jobs::Task<std::shared_ptr<AudioEngine::DecodedSounds>> m_DecodeJob;
    bool m_Decoding = false;
    std::atomic<bool> m_CancelDecode{false};

    std::map<std::string, int> m_Played; // this Play session's sounds by event, for the log line at its end
    void LogPlayed();
    AmbienceConfig m_AmbienceConfig;
    std::string m_AmbienceEvent;            // the bed playing (or tried) this Play session
    SoundPlayer::InstanceId m_Ambience = SoundPlayer::kNone;

    float m_ReloadPoll = 0.0f;
    std::map<std::string, std::filesystem::file_time_type> m_Stamps;
    Jobs::Task<std::map<std::string, std::filesystem::file_time_type>> m_StampJob;
};
