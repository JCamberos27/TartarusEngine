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
    bool Grounded = true;
    std::uint32_t Events = 0;  // AnimEventFlag bits
    // Locomotion: what the move input asks for, and speeds as gait coordinates (0 still, 1 walk, 2 jog, 3 run: the
    // speed placed between the gaits' measured speeds for its direction), so a blend space's rows are the gaits.
    float WishSpeed = 0.0f;     // m/s the input asks for
    float WishDirection = 0.0f; // the input's heading relative to the facing (+ right)
    float GaitSpeed = 0.0f;     // Speed as a gait coordinate
    float WishGait = 0.0f;      // WishSpeed as a gait coordinate
    float FacingError = 0.0f;   // degrees the body has still to turn to face where it should (+ right)
    bool Strafe = false;        // the facing is held (first person, aiming): the body moves in any direction without turning
    // A standing act the driver asks for by number, 0 none: an NPC's idle fidget, a line of a conversation, a bump react.
    // The graph's states say which number is theirs (act == n); the numbers mean nothing here.
    int Act = 0;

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
    WishSpeed, WishDirection, GaitSpeed, WishGait, FacingError, Strafe, Act,
    TransitionClip, // 1 while the layer plays a transition clip (the graph's own): guards a state's transition to itself
    StateTime,      // seconds in the layer's current state (the graph's own)
    NormalizedTime, // the current state's leading clip, 0..1 of its length (a loop's cycles counted: 1.5 = halfway through the 2nd)
    Count
};
bool ParseAnimParam(const std::string& name, AnimParamId& out);
bool ParseAnimEvent(const std::string& name, std::uint32_t& flag);
// Stance / posture names ("relaxed", "aim", "stand", "crouch") as the numbers a condition compares against.
bool ParseAnimEnumValue(AnimParamId param, const std::string& name, float& out);
// A parameter's value (TransitionClip / StateTime / NormalizedTime: 0, the graph supplies them).
float AnimParamValue(const AnimParams& p, AnimParamId id);

} // namespace Anim
