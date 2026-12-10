#pragma once
// The parameters the animation graph reads: one struct that every driver writes (the player's, an AI's) and nothing
// else. A generalized PlayerAnimParams: a weapon class and one-shot events added. Angles are degrees in the
// player's conventions (PlayerAnimParams.h): a relative angle is in [-180, 180), + to the right.
#include <cstdint>
#include <string>

struct PlayerAnimParams;

namespace Anim {

enum class AnimStance : std::uint8_t { Relaxed = 0, Aim = 1 };
enum class AnimPosture : std::uint8_t { Stand = 0, Crouch = 1 };
// The weapon action the upper body shows (its clip played at ActionTime: the action timeline's time warped onto the
// clip), and the fire layer's clip (FireTime into it). Pump and the per-round reload's parts are the shotgun's (its
// actions by their weapon-file ids).
enum class AnimAction : std::uint8_t {
    None = 0, Reload = 1, Draw = 2, Holster = 3, Inspect = 4,
    Pump = 5, ReloadStart = 6, ReloadStartEmpty = 7, ReloadLoop = 8, ReloadLoopEnd = 9, ReloadEnd = 10,
    MagCheck = 11, Melee = 12, Regrip = 13,
};
// The action's name in a graph's conditions (and the weapon file's action id for the shotgun's): "none", "reload", ...
const char* AnimActionName(AnimAction a);
// The action a weapon action shows on the body: draw, holster, inspect, pump, the per-round parts, the mag check, the
// melee and the regrip by id; any other
// (the magazine reloads) is a reload.
AnimAction AnimActionForWeaponAction(const std::string& id);
enum class AnimFire : std::uint8_t { None = 0, Single = 1, Auto = 2 };

// One-shot events: set for the frame they happen on, cleared by the driver (or AnimParams::ClearEvents) after Update.
enum AnimEventFlag : std::uint32_t {
    AnimEvent_Fire = 1u << 0,
    AnimEvent_Reload = 1u << 1,
    AnimEvent_Equip = 1u << 2,
    AnimEvent_Jump = 1u << 3,
    AnimEvent_Land = 1u << 4,
    AnimEvent_Hit = 1u << 5,
};

struct AnimParams {
    float Speed = 0.0f;        // horizontal speed, m/s
    float Direction = 0.0f;    // the move's heading relative to the facing (0 forward, +90 right, -180 back)
    AnimStance Stance = AnimStance::Relaxed;
    AnimPosture Posture = AnimPosture::Stand;
    float AimYaw = 0.0f;       // the aim's yaw relative to the facing (+ right)
    float AimPitch = 0.0f;     // + up
    float FacingYaw = 0.0f;    // the body's world yaw
    float HitDirection = 0.0f; // where the last hit came from, relative to the facing
    std::uint32_t WeaponClass = 0; // Anim::AnimHash of the class name ("rifle", "shotgun"); 0 = unarmed
    std::uint32_t Weapon = 0;      // Anim::AnimHash of the weapon's id ("makarov"): a gun's own clips; 0 = unarmed
    bool Grounded = true;
    std::uint32_t Events = 0;  // AnimEventFlag bits
    // Locomotion: what the move input asks for, and speeds as gait coordinates (0 still, 1 walk, 2 jog, 3 run: the
    // speed placed between the gaits' measured speeds for its direction), so a blend space's rows are the gaits.
    float WishSpeed = 0.0f;     // m/s the input asks for
    float WishDirection = 0.0f; // the input's heading relative to the facing (+ right)
    float GaitSpeed = 0.0f;     // Speed as a gait coordinate
    float WishGait = 0.0f;      // WishSpeed as a gait coordinate
    float FacingError = 0.0f;   // degrees the body has still to turn to face where it should (+ right)
    float StopDistance = 0.0f;  // m the body still slides before it stands, braking with no move input (0 otherwise)
    bool Strafe = false;        // the facing is held (first person, aiming): the body moves in any direction without turning
    // The upper body aims (the aim layer) under the relaxed stance too: first person standing still stands in the relaxed
    // idle (the aimed one is a crouched combat stance) with the chest still turned to the view.
    bool UpperAim = false;
    // Weapon presentation, driven from the weapon's own clock (a state with "time" plays its clip at these, not dt).
    AnimAction Action = AnimAction::None;
    float ActionTime = 0.0f;    // s into the action's third-person clip
    AnimFire Fire = AnimFire::None;
    float FireTime = 0.0f;      // s into the fire clip

    void Raise(AnimEventFlag e) { Events |= (std::uint32_t)e; }
    bool Has(AnimEventFlag e) const { return (Events & (std::uint32_t)e) != 0; }
    void ClearEvents() { Events = 0; }
};

// The player's parameters as AnimParams (Jumped / Landed become the Jump / Land events). Weapon class and the other
// events are the caller's to add.
AnimParams FromPlayerAnimParams(const PlayerAnimParams& p, std::uint32_t weaponClass = 0);

// The parameters a transition condition can read, by name in the graph JSON.
enum class AnimParamId : std::uint8_t {
    Speed, Direction, Stance, Posture, AimYaw, AimPitch, FacingYaw, HitDirection, WeaponClass, Grounded,
    WishSpeed, WishDirection, GaitSpeed, WishGait, FacingError, Strafe,
    Action, ActionTime, Fire, FireTime, Weapon, UpperAim,
    TransitionClip, // 1 while the layer plays a transition clip (the graph's own): guards a state's transition to itself
    StateTime,      // seconds in the layer's current state (the graph's own)
    NormalizedTime, // the current state's leading clip, 0..1 of its length (a loop's cycles counted: 1.5 = halfway through the 2nd)
    Count
};
bool ParseAnimParam(const std::string& name, AnimParamId& out);
bool ParseAnimEvent(const std::string& name, std::uint32_t& flag);
// Stance / posture / action / fire names ("relaxed", "aim", "stand", "crouch", "reload", "auto") as the numbers a
// condition compares against.
bool ParseAnimEnumValue(AnimParamId param, const std::string& name, float& out);
// A parameter's value (TransitionClip / StateTime / NormalizedTime: 0, the graph supplies them).
float AnimParamValue(const AnimParams& p, AnimParamId id);

} // namespace Anim
