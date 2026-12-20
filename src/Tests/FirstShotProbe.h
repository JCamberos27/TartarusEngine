#pragma once
// --smoke-test with TARTARUS_FIRST_SHOT_PROBE=1: the cost of a gun's first shot against its later ones. In a scene with a
// First Person Controller the harness plays it (60 Hz steps) and this stands the player still, lets the scene settle,
// then fires single shots from the gun in hand, switches to the other gun and fires that one the same way. Every frame
// around each shot is timed on the wall clock; any over kSlowMs is logged with what was loaded during it (FrameLoads) and
// the frame's biggest profiler scopes, and each shot gets a summary line: its worst frame against the settled frames
// before it. The first shot of a gun should cost what its later ones do. At the end, what any shot adds: each CPU and
// GPU scope's mean over the frames a shot lights (press+0..kLitFrames-1) against the quiet frames between shots.
// TARTARUS_FIRST_SHOT_CAPTURES=<dir>: also the Game view of each shot's frame, as <gun>_shot<n>.png there.
#include <chrono>
#include <functional>
#include <map>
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
    static constexpr int kLitFrames = 1;      // frames after a press counted as the shot's (the frame it fires)

    FirstShotProbe();
    bool Enabled() const { return m_On; }
    bool Done() const { return m_Frame >= FramesNeeded(); }
    static int FramesNeeded();
    void Reset();
    void BeforeFrame(Player& player, FirstPersonWeapon* weapon);
    // `capture` (dir, name): the Game view as last rendered, for TARTARUS_FIRST_SHOT_CAPTURES.
    void AfterFrame(FirstPersonWeapon* weapon, const std::function<bool(const std::string&, const std::string&)>& capture = {});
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
    std::string m_CaptureDir; // TARTARUS_FIRST_SHOT_CAPTURES
    int m_Frame = 0;
    std::chrono::steady_clock::time_point m_Last;
    bool m_HaveLast = false;
    std::vector<double> m_Recent; // the last frames' ms (the baseline)
    std::vector<Shot> m_Shots;
    std::string m_Pending; // a slow frame's line, printed with its scopes at the next call
    // Shot frames against quiet ones: [0] quiet, [1] shot. Scope sums by name, and frame counts.
    enum Kind { Other = -1, Quiet = 0, Lit = 1 };
    Kind KindOf(int frame) const;
    struct Sums {
        std::map<std::string, double> Scopes;
        double FrameMs = 0.0;
        int Frames = 0;
    };
    Sums m_Cpu[2], m_Gpu[2];
    std::map<unsigned, Kind> m_GpuKinds; // frame serial -> kind, until read back
    unsigned m_GpuSeen = 0;
    bool m_Reported = false;
    void Report() const;
};
