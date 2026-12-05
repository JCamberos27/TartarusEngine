#pragma once

#include <functional>
#include <string>

class FirstPersonWeapon;
class Player;

// --smoke-test with TARTARUS_CAMERA_SHOTS=<dir>: in a scene with a First Person Controller the harness plays it and this
// poses the player's camera rig and captures the Game view as PNGs into <dir>: first person, third person over the
// right and the left shoulder, aiming, the dolly mid-way out (over the shoulder), and the boom pulled in by a wall or
// tree behind the player (found by casting round the spawn). Then the player's gun (Game/Weapons), held on chosen
// frames of its timeline: first-person idle, mid tac reload (the magazine out), mid empty reload, sights up, a
// third-person shot (the first-person rig hidden, the shot's debug line from the muzzle), and first person facing a wall
// from 0.35 m (the gun reaches into it and still draws whole), and first person walking and jogging forward (the arms
// on their walk and sprint clips). The weapon shots are skipped,
// not failed, when the weapon's assets are not on disk. Each pose is held a few frames before its capture.
class CameraShots {
public:
    using Capture = std::function<bool(const std::string& dir, const std::string& name)>;

    explicit CameraShots(std::string dir) : m_Dir(std::move(dir)) {}
    bool Enabled() const { return !m_Dir.empty(); }
    bool Done() const { return m_Step >= kSteps; }
    int Failures() const { return m_Failures; }
    static constexpr int kFramesPerShot = 45;
    static int FramesNeeded() { return kSteps * kFramesPerShot + 200; }

    void Reset() { m_Step = 0; m_Frame = 0; m_Failures = 0; m_DollyCaught = false; }
    // Before the frame's simulation: poses the player for the current shot.
    void BeforeFrame(Player& player, FirstPersonWeapon* weapon);
    // After the frame rendered: captures when the pose has settled.
    void AfterFrame(Player& player, FirstPersonWeapon* weapon, const Capture& capture);

private:
    static constexpr int kSteps = 15;
    static constexpr int kFirstWeaponStep = 6;
    bool PlaceAgainstWall(Player& player);
    // Turns the player to the nearest wall round the eye and stands `distance` m short of it. False: none within 4 m.
    bool FaceNearestWall(Player& player, float distance);

    std::string m_Dir;
    int m_Step = 0, m_Frame = 0, m_Failures = 0;
    bool m_DollyCaught = false;
};
