#pragma once
// --smoke-test with TARTARUS_FIRST_SHOT_PROBE=1: the cost of a gun's first shot against its later ones. In a scene with a
// First Person Controller the harness plays it (60 Hz steps) and this stands the player still, lets the scene settle,
// then fires single shots from the gun in hand, switches to the other gun and fires that one the same way. Every frame
// around each shot is timed on the wall clock; any over kSlowMs is logged with what was loaded during it (FrameLoads) and
// the frame's biggest profiler scopes, and each shot gets a summary line: its worst frame against the settled frames
// before it. The first shot of a gun should cost what its later ones do.
#include <chrono>
#include <functional>
#include <string>
#include <vector>

class FirstPersonWeapon;
class Player;

class FirstShotProbe {
public:
    static constexpr int kSettleFrames = 300; // after Play: the scene streamed in, the gun drawn
    static constexpr int kShotGap = 120;      // between shots of one gun
    static constexpr int kShotsPerGun = 3;
    static constexpr int kSwitchSettle = 240; // after a switch: the other gun drawn
    static constexpr int kWindow = 20;        // frames timed after each press
    static constexpr double kSlowMs = 20.0;

    FirstShotProbe();
    bool Enabled() const { return m_On; }
    bool Done() const { return m_Frame >= FramesNeeded(); }
    static int FramesNeeded();
    void Reset();
    void BeforeFrame(Player& player, FirstPersonWeapon* weapon);
    void AfterFrame(FirstPersonWeapon* weapon);
    std::function<void(int slot)> SelectWeapon;
    int InitialSlot = 0; // the slot in hand at Play: the switch goes to the other one

private:
    struct Shot {
        std::string Gun;
        int Press = 0;       // probe frame of the press
        int Fired = -1;      // probe frame the round left (ShotsThisStep), -1 none yet
        double Worst = 0.0;  // ms, over the window
        int WorstFrame = -1;
        double Baseline = 0.0; // median ms of the settled frames before the press
    };
    bool m_On = false;
    int m_Frame = 0;
    std::chrono::steady_clock::time_point m_Last;
    bool m_HaveLast = false;
    std::vector<double> m_Recent; // the last frames' ms (the baseline)
    std::vector<Shot> m_Shots;
    std::string m_Pending; // a slow frame's line, printed with its scopes at the next call
};
