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

#include <functional>
#include <string>

class FirstPersonWeapon;
class Player;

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
    void AfterFrame(Player& player, FirstPersonWeapon* weapon, const Capture& capture);
    int Pops() const { return m_Pops; }
    std::function<void(int slot)> SelectWeapon; // keys 1 / 2 (unset: no switches)

private:
    unsigned Rand();
    float Rand01() { return float(Rand() % 10000) / 10000.0f; }

    std::string m_Dir;
    unsigned m_Seed = 0x2545F491u; // TARTARUS_WEAPON_SOAK_SEED mixes in (Reset)
    int m_Frame = 0;
    // The script's state.
    float m_MoveLeft = 0.0f, m_AimLeft = 0.0f, m_HoldFireLeft = 0.0f;
    // The watch: the last two steps and what the gun was doing then.
    bool m_Have = false;
    glm::vec3 m_Prev{0.0f};
    float m_StepPrev = 0.0f, m_StepPrevPrev = 0.0f;
    int m_Quiet = 0; // frames left not judged (a shot, a view swap)
    std::string m_PrevWhat;
    int m_Pops = 0, m_Captures = 0, m_Shots = 0, m_Swaps = 0, m_Judged = 0, m_Switches = 0;
    const FirstPersonWeapon* m_LastGun = nullptr; // the gun in hand last frame (a switch changes it)
    float m_WorstStep = 0.0f;
};
