#pragma once
// --smoke-test with TARTARUS_WEAPON_SOAK=<dir>: the hostile playtest of the player's gun. In a scene with a First Person
// Controller the harness plays it and this drives the player like a bored tester for kFrames frames, from a fixed seed
// (the same run every time): random moves (walk, jog, run, stop, crouch), the sights up and down, the view swapped to
// third person and back, and the gun's presses (fire, held fire, reload, holster, inspect, fire mode, a weapon switch)
// mashed at random.
//
// What it watches, every frame the first-person rig shows: the gun's muzzle in the camera's frame. Its frame-to-frame
// step is the gun's motion on screen; a POP is one frame's step that is both large (over kPopMetres) and far larger
// (kPopRatio x) than the steps either side of it: a discontinuity, not a fast motion (a recoil kick keeps moving the
// frame after). Frames with a shot, a view swap or a change of gun in hand next to them, and frames the
// rig is hidden (holstered), are not judged. Each pop is logged with what the gun was
// doing, and the first few are captured as PNGs. A non-finite muzzle is an error. The summary line counts what ran.
#include <glm/glm.hpp>

#include <cstdio>
#include <functional>
#include <string>
#include <utility>
#include <vector>

class FirstPersonWeapon;
class Player;
class PlayerBody;

class WeaponSoak {
public:
    using Capture = std::function<bool(const std::string& dir, const std::string& name)>;
    static constexpr int kFrames = 7200; // 2 minutes of 60 Hz steps
    static constexpr float kPopMetres = 0.02f;
    static constexpr float kPopRatio = 4.0f;
    static constexpr int kMaxCaptures = 8;

    explicit WeaponSoak(std::string dir) : m_Dir(std::move(dir)) {}
    bool Enabled() const { return !m_Dir.empty(); }
    bool Done() const { return m_Frame >= kFrames; }
    void Reset();
    void BeforeFrame(Player& player, FirstPersonWeapon* weapon);
    void AfterFrame(Player& player, FirstPersonWeapon* weapon, const PlayerBody* body, const Capture& capture);
    int Pops() const { return m_Fp.Pops + m_Tp.Pops; }
    std::function<void(int slot)> SelectWeapon; // keys 1 / 2 (unset: no switches)

private:
    float m_ArmHandWorst = 0.0f, m_ArmElbowWorst = 0.0f; // one body: the taken arms' worst miss (mm)
    int m_ArmHandWorstFrame = -1;
    int m_ArmFrames = 0;
    unsigned Rand();
    float Rand01() { return float(Rand() % 10000) / 10000.0f; }

    std::string m_Dir;
    unsigned m_Seed = 0x2545F491u; // TARTARUS_WEAPON_SOAK_SEED mixes in (Reset)
    int m_Frame = 0;
    // TARTARUS_WEAPON_SOAK_FRAMES: frames captured whole ("a-b,c,d-e": ranges and single frames)
    std::vector<std::pair<int, int>> m_Film;
    float m_GripWorst = -1.0f; // the first-person rig's right hand off the gun, worst (mm)
    bool Filming(int frame) const {
        for (const auto& r : m_Film)
            if (frame >= r.first && frame <= r.second) return true;
        return false;
    }
    // The script's state.
    float m_MoveLeft = 0.0f, m_AimLeft = 0.0f, m_HoldFireLeft = 0.0f;
    // TARTARUS_WEAPON_SOAK_LOOK: the look's own script (its own seed, so the moves and presses stay the same run).
    bool m_Look = false;
    unsigned m_LookSeed = 0x9E3779B9u;
    float m_LookLeft = 0.0f, m_PitchGoal = 0.0f, m_YawRate = 0.0f;
    // The watch, per view: the last two steps and what the gun was doing then.
    struct Track {
        bool Have = false;
        glm::vec3 Prev{0.0f};
        float StepPrev = 0.0f, StepPrevPrev = 0.0f;
        int Quiet = 0; // frames left not judged (a shot, a view swap)
        std::string PrevWhat;
        glm::vec3 PrevDelta{0.0f};
        int Reversals = 0; // big steps in a row each turned back on the last (a flicker the pop rule can't see)
        int Pops = 0, Flickers = 0, Judged = 0;
        float Worst = 0.0f;
        void Feed(const glm::vec3& at, const std::string& what, int frame, const char* name, const std::string& dir,
                  const Capture& capture, int& captures);
    };
    Track m_Fp, m_Tp; // first person: the rig's muzzle; third person: the body's gun
    int m_Captures = 0, m_Shots = 0, m_Swaps = 0, m_Switches = 0;
    float m_BodyY = 0.0f;
    bool m_HaveBodyY = false;
    const FirstPersonWeapon* m_LastGun = nullptr; // the gun in hand last frame (a switch changes it)
    std::FILE* m_Digest = nullptr; // <dir>/digest.txt: one line of state per frame, to diff two runs of one seed
};
