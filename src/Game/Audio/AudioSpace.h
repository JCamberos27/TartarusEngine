#pragma once
#include <glm/glm.hpp>

#include <cstdint>
#include <map>
#include <string>
#include <vector>

class World;

// Where the listener is, acoustically. Reads project/audio/reverb.json:
//   { "presets": { "<name>": { "ir": "assets/Sound/...wav[#ms]", "wetDb": -8, "preDelayMs": 12, "hfDampDb": 2, "lowCutHz": 150 } },
//     "scenes":  { "<scene file stem>": { "outdoor": "<preset>" } },  "defaultOutdoor": "<preset>",
//     "rooms":   [ { "match": "stair", "preset": "<preset>" }, ..., { "match": "", "preset": "<preset>" } ] }
// Rooms are the scene's GI Volumes (each house room has one, named for the room): the smallest one around the listener picks its
// preset by the first `match` its name contains; outside every volume the scene's outdoor preset applies. The reverb crossfades
// on a change (AudioEngine::SetReverb).
//
// Also the geometry queries the player needs, kept to a ray budget per frame:
//   - occlusion: how many surfaces lie between the listener and a source;
//   - reflection probes: a ring of rays from the listener (refreshed a few per frame) whose hits are where a gunshot's echoes
//     come back from.
class AudioSpace {
public:
    struct Preset {
        std::string Ir;
        float WetDb = -10.0f, PreDelayMs = 0.0f, HfDampDb = 0.0f, LowCutHz = 0.0f;
    };
    struct RoomRule { std::string Match, Preset; };
    struct Room {
        std::string Name;
        glm::mat4 WorldToLocal{1.0f};
        glm::vec3 HalfSize{0.0f};
        float Volume = 0.0f;
    };

    bool ParseConfig(const std::string& json, std::string& error);
    bool LoadConfig(const std::string& path, std::string& error);

    // A new scene (or the first frame): gathers its GI Volumes as rooms. `sceneStem` picks the outdoor preset.
    void OnScene(World& world, const std::string& sceneStem);
    void AddRoom(const Room& r) { m_Rooms.push_back(r); } // (tests)

    // Per frame: the listener's room and preset (applied to the engine's reverb when it changes) and `probeRays` more probes.
    void Update(const glm::vec3& listener, int probeRays);

    // The room name ("" outdoors) and the preset that applies at a point, without changing anything.
    std::string RoomAt(const glm::vec3& p) const;
    std::string PresetFor(const std::string& room) const;

    // Surfaces crossed between two points (0..maxWalls), one ray query. 0 without physics.
    static int WallsBetween(const glm::vec3& from, const glm::vec3& to, int maxWalls = 3);
    // The same ray queued for the physics step's pass (PhysicsWorld::QueueRaycastCount) and its answer a frame later:
    // QueueWalls is kNoTicket when it can't be queued (too short to count, no physics, a full queue: WallsBetween then, at
    // once); TakeWalls is kWaiting until the pass has run it, kLost when a later pass has overwritten the answer, else the walls.
    static constexpr std::uint64_t kNoTicket = ~std::uint64_t(0);
    static constexpr int kWaiting = -1, kLost = -2;
    static std::uint64_t QueueWalls(const glm::vec3& from, const glm::vec3& to);
    static int TakeWalls(std::uint64_t ticket, int maxWalls = 3);

    struct Tap {
        glm::vec3 Point{0.0f};
        float Path = 0.0f;  // source -> surface -> listener, metres
        float Delay = 0.0f; // after the direct sound, seconds
    };
    // The echoes of a sound at `source`: up to `maxTaps` probe hits, nearest first, at least kMinEchoDelay after the direct sound.
    int Reflections(const glm::vec3& source, const glm::vec3& listener, Tap* out, int maxTaps) const;
    void SetProbeHit(int dir, bool hit, const glm::vec3& point); // (tests)

    static constexpr int kProbeDirs = 12;
    static constexpr float kProbeRange = 250.0f;
    static constexpr float kMinEchoDelay = 0.03f;
    static constexpr float kSpeedOfSound = 343.0f;

    // The Sound Test panel's override: a preset name forces it everywhere ("" = follow the rooms).
    std::string ForcedPreset;
    const std::string& CurrentRoom() const { return m_CurrentRoom; }
    const std::string& CurrentPreset() const { return m_CurrentPreset; }
    std::vector<std::string> PresetNames() const;
    const std::map<std::string, Preset>& Presets() const { return m_Presets; }
    int RoomCount() const { return (int)m_Rooms.size(); }

private:
    void ApplyPreset(const std::string& name);
    std::map<std::string, Preset> m_Presets;
    std::map<std::string, std::string> m_SceneOutdoor;
    std::string m_DefaultOutdoor, m_Outdoor;
    std::vector<RoomRule> m_Rules;
    std::vector<Room> m_Rooms;
    std::string m_CurrentRoom, m_CurrentPreset, m_Applied = "\x01";
    struct Probe { bool Hit = false; glm::vec3 Point{0.0f}; };
    Probe m_Probes[kProbeDirs];
    int m_NextProbe = 0;
    // The probes queued last frame (Update asks the physics step's pass for them and reads them next frame): the ticket
    // and the direction it was for. kNoTicket: nothing waiting in that slot.
    static constexpr int kQueuedProbes = 4;
    std::uint64_t m_ProbeTicket[kQueuedProbes] = {kNoTicket, kNoTicket, kNoTicket, kNoTicket};
    int m_ProbeDir[kQueuedProbes] = {0, 0, 0, 0};
};
