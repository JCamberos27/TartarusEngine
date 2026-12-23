#pragma once

#include <entt/entt.hpp>
#include <glm/glm.hpp>

#include <functional>
#include <string>
#include <vector>

class FirstPersonWeapon;
class Player;
class PlayerBody;
class World;

// --smoke-test with TARTARUS_LOCO_SHOTS=<dir>: in a scene with a First Person Controller the harness plays it and this
// drives the player's animated body (PlayerBody) through its locomotion with the scripted input (Player::ScriptMove and
// friends), in third person from the side: idle, a jog start, jog, run, a 180 pivot, a stop, walk, crouch walk, a jump
// and its landing. Every other frame of that run (30 fps of the fixed 60 Hz steps) goes to <dir>/video/ for an MP4,
// with a stills set at the moments named below, then turn in place (aiming, the view swung past the body), the feet on
// the steepest nearby slope, and first person looking down at the legs. Each still prints what the body was doing; the
// run ends with the plant-slide meters (flat and slope) and the footsteps counted.
//
// The run starts where the path and the camera's line beside it are clear and the ground is even (the spawn, or a
// spot near it: the player is moved there). The Forest is night: a fill light rides beside the camera so the body
// reads in the captures (the scene's own lights and the torch are unchanged). For the slope close-up the grass is cut
// short while it's taken, so the feet show.
//
// With TARTARUS_RIFLE_SHOTS=<dir> instead (RifleShots.cpp), the same harness drives the armed body: the rifle's relaxed
// idle, walk, jog, run and stop from the side; then down the runway the aim idle, the aim walk and jog in 8 directions,
// an aim sweep (pitch, then yaw past the facing), single and auto fire standing, from the hip and jogging, the tac and
// empty reloads standing, jogging and crouched, crouch aim, holster (and the unarmed body with the gun on its back),
// draw, the first-person / third-person dolly, first-person fire, a third-person shot with its muzzle -> hit line, and
// the muzzle blocked by a tree. Every 60 Hz step's weapon measures go to <dir>/rifle_frames.csv.
// With TARTARUS_SHOTGUN_SHOTS=<dir> (ShotgunShots.cpp; TARTARUS_WEAPON a shotgun) the 870's sequence instead.
class ViewMotion;

class LocomotionShots {
public:
    std::function<void(int slot)> SelectWeapon; // a weapon switch (the shotgun sequence's last part)
    ViewMotion* Motion = nullptr; // the view's own motion: logged (TARTARUS_VIEW_MOTION=0 turns it off, in PlayFrame)
    using Capture = std::function<bool(const std::string& dir, const std::string& name)>;

    explicit LocomotionShots(std::string dir, bool rifle = false, bool shotgun = false);
    bool Enabled() const { return !m_Dir.empty(); }
    bool Done() const { return m_Seg >= (int)m_Segs.size(); }
    int Failures() const { return m_Failures; }
    int FramesNeeded() const;

    void Reset();
    // Before the frame's simulation: the scripted input for the current segment, and the fill light placed.
    void BeforeFrame(World& world, Player& player, PlayerBody* body, FirstPersonWeapon* weapon = nullptr);
    // After the frame rendered: video frames and stills.
    void AfterFrame(Player& player, PlayerBody* body, const Capture& capture);

private:
    struct Shot {
        int Frame;
        std::string Name;
    };
    struct Segment {
        std::string Name;
        int Frames = 60;
        bool Video = false;
        std::function<void(Player&, PlayerBody*, int frame)> Drive; // frame 0..Frames-1
        std::vector<Shot> Shots;
    };
    void Build();
    void BuildRifle(); // RifleShots.cpp
    void BuildShotgun(); // ShotgunShots.cpp
    void LogRifle(const Player& p, const PlayerBody* body);
    bool FaceTree(Player& p, float distance);
    void Still(Player& p, PlayerBody* body, const Capture& capture, const std::string& name);
    bool FindRunway(Player& p);
    void GoHome(Player& p);
    void PlaceFill(World& world, const Player& p);
    void ShortGrass(bool shorten);
    bool PlaceOnSlope(Player& p);

    std::string m_Dir;
    bool m_Rifle = false;
    bool m_CloseUps = false; // TARTARUS_GRIP_CLOSEUPS: the frames after each still film the hands on the gun
    int CloseUp(const Segment& s, std::string* name) const; // this frame's close-up view (1..3), or 0
    FirstPersonWeapon* m_Weapon = nullptr;
    std::vector<std::string> m_HandLog; // TARTARUS_SHOTS_HANDDUMP: the left hand's bones in the gun root's frame (hand_dump.csv)
    std::vector<std::string> m_RifleLog; // per 60 Hz step: the gun's measures (rifle_frames.csv)
    std::vector<Segment> m_Segs;
    int m_Seg = 0, m_Frame = 0, m_Failures = 0, m_VideoFrames = 0, m_TotalFrames = 0;
    float m_Heading = 0.0f;  // camera yaw: the run goes to its right
    glm::vec3 m_Home{0.0f};  // where the run starts (the stills go back there)
    bool m_HaveHome = false;
    entt::entity m_Fill = entt::null;
    World* m_World = nullptr;
    std::vector<std::pair<entt::entity, float>> m_GrassHeights; // the slope shot's cut grass, to put back
    bool m_WasAirborne = false;
    int m_SinceLanding = -1;
    bool m_LandingShot = false;
    std::vector<std::string> m_Log;    // per video frame: state, clip, speed, slide (video/frames.csv)
    std::vector<std::string> m_AllLog; // per 60 Hz step, every segment: slide at the weight-bearing point, ankle, ball (frames_all.csv)
};
