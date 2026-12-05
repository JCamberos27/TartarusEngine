#pragma once

#include <functional>
#include <string>

class Player;

// --smoke-test with TARTARUS_CAMERA_SHOTS=<dir>: in a scene with a First Person Controller the harness plays it and this
// poses the player's camera rig and captures the Game view as PNGs into <dir>: first person, third person over the
// right and the left shoulder, aiming, the dolly mid-way out (over the shoulder), and the boom pulled in by a wall or
// tree behind the player (found by casting round the spawn). Each pose is held a few frames before its capture.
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
    void BeforeFrame(Player& player);
    // After the frame rendered: captures when the pose has settled.
    void AfterFrame(Player& player, const Capture& capture);

private:
    static constexpr int kSteps = 6;
    bool PlaceAgainstWall(Player& player);

    std::string m_Dir;
    int m_Step = 0, m_Frame = 0, m_Failures = 0;
    bool m_DollyCaught = false;
};
