#pragma once

#include <entt/entt.hpp>
#include <glm/glm.hpp>

#include <chrono>
#include <functional>
#include <string>
#include <vector>

class AssetLibrary;
class Player;
class PlayerBody;
class World;
class FirstPersonWeapon;
namespace Npc {
class NpcSystem;
}

// --smoke-test with TARTARUS_NPC_SHOTS=<dir> on a scene with scripted NPCs (scenes/NpcTestbed.json): in Play, the
// player becomes the camera (its body hidden, third person on a long boom) and films the NPCs: the conversation (the
// second talker walking in, facing, turns), an overview, the patrol's starts, pivots and stops, the idler's fidgets, the
// slope walker; then the player itself (first person, the gun) shoots the idler from its front, back, left and right and
// the walkers mid-stride, and (third person, the body back) walks into the idler from the front and from the side. Last,
// the scene's NPCs give way to crowds of 1, 5, 10 and 20 for the timings.
//
// Every other frame of the filmed segments (30 fps of the fixed 60 Hz steps) goes to <dir>/video/ for an MP4, with
// stills at the moments that matter (an NPC's start, pivot and stop clips as they play, each shot's react at its
// peak, each bump). Printed: the plant-slide meters per NPC per segment (flat and slope, CharacterBody's, the player's
// meter), every arrival's distance from its waypoint, the idler's fidget picks in order, each shot's side and the react
// it played, each bump's react, and the perf table. <dir>/npc_frames.csv has every NPC's state, clip, speed and slide per
// step.
class NpcShots {
public:
    using Capture = std::function<bool(const std::string& dir, const std::string& name)>;

    explicit NpcShots(std::string dir);
    bool Enabled() const { return !m_Dir.empty(); }
    bool Done() const { return m_Seg >= (int)m_Segs.size(); }
    int Failures() const { return m_Failures; }
    int FramesNeeded() const;

    void Reset();
    // Before the frame's simulation: the camera and the player's input for the current segment.
    void BeforeFrame(World& world, AssetLibrary* assets, Player& player, PlayerBody* body, FirstPersonWeapon* weapon, Npc::NpcSystem* npcs);
    // After the frame rendered: video frames, stills, the meters.
    void AfterFrame(Player& player, PlayerBody* body, Npc::NpcSystem* npcs, const Capture& capture);

private:
    struct Ctx;
    struct Segment {
        std::string Name;
        int Frames = 60;
        bool Video = true;
        std::function<void(Ctx&, int frame)> Drive;
    };
    void Build();
    void BuildAbuse();
    void AbuseCheck(Npc::NpcSystem& n, const std::string& seg);
    void AbuseReport(const std::string& seg);
    void Cameraman(Player& p, const glm::vec3& feet, float yaw, float pitch, float boom);
    void ShowBody(bool show);
    void Still(const std::string& name, const std::string& info);
    void SegmentReport(const std::string& seg);
    void ReportScripted(); // arrivals and fidget picks

    std::string m_Dir;
    std::vector<Segment> m_Segs;
    int m_Seg = 0, m_Frame = 0, m_Failures = 0, m_VideoFrames = 0, m_TotalFrames = 0;
    World* m_World = nullptr;
    Player* m_Player = nullptr;
    PlayerBody* m_Body = nullptr;
    FirstPersonWeapon* m_Weapon = nullptr;
    Npc::NpcSystem* m_Npcs = nullptr;
    Capture m_Capture;
    std::vector<std::pair<std::string, std::string>> m_PendingStills; // name, info: taken after the frame renders
    struct Timed {
        int AtFrame;
        std::string Name;
        int Npc;
    };
    std::vector<Timed> m_Timed; // stills due at a later frame of the segment
    std::vector<std::string> m_SeenClips;
    std::vector<int> m_PrevTransition; // per NPC: a transition clip was playing last frame
    // Shots and bumps.
    int m_ShotTarget = -1, m_ShotHitsBefore = 0, m_ShotFrame = -1, m_ShotTries = 0, m_HitAt = -1;
    std::string m_ShotName;
    glm::vec3 m_Spot{0.0f};
    float m_Yaw = 0.0f;
    std::vector<std::string> m_Results;
    // Perf.
    std::chrono::steady_clock::time_point m_LastFrame{};
    bool m_HaveLast = false;
    double m_FrameMsSum = 0.0, m_NpcMsSum = 0.0, m_FrameMsMax = 0.0;
    int m_PerfFrames = 0;
    std::vector<std::string> m_PerfRows;
    std::vector<std::string> m_Log;
    // Hostile QA (TARTARUS_NPC_ABUSE).
    struct AbuseTrack {
        glm::vec3 Anchor{0.0f};
        int Since = 0, InPlace = 0;
        bool Fell = false, Fast = false, BadPose = false, Stuck = false;
    };
    std::vector<AbuseTrack> m_AbuseTrack;
    unsigned m_AbuseSeed = 12345u;
    int m_AbuseShots = 0, m_AbuseHits = 0, m_AbuseFindings = 0, m_AbusePrinted = 0, m_AbuseOverlapFrames = 0, m_AbuseStuck = 0, m_AbuseInPlace = 0;
    float m_AbuseDeepest = 1e9f;
};
