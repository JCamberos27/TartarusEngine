#pragma once
// What the player's body is doing, for the animation system to read (it never writes back): Player::Update fills one
// every frame (Player::AnimParams()). Plain data plus the small angle helpers the player's facing uses.
//
// Angles are degrees in the camera's yaw convention: yaw 0 faces +X, forward = (cos yaw, 0, sin yaw), and a larger yaw
// is turned to the right. A relative angle is wrapped to [-180, 180): + to the right of the facing, - to the left.

#include <algorithm>
#include <cmath>
#include <cstdint>

enum class PlayerStance : std::uint8_t {
    Relaxed, // the body turns toward where it walks; the camera looks around freely
    Aim,     // Aim held: the body faces the camera's yaw and the move strafes
};

enum class PlayerPosture : std::uint8_t { Stand, Crouch };

struct PlayerAnimParams {
    float Speed = 0.0f;         // horizontal speed, m/s
    float MoveDirection = 0.0f; // the horizontal velocity's heading relative to the facing (0 forward, +90 right,
                                // -90 left, -180 back); 0 while standing still
    PlayerStance Stance = PlayerStance::Relaxed;
    PlayerPosture Posture = PlayerPosture::Stand;
    float AimYaw = 0.0f;        // the camera's yaw relative to the facing (+ right)
    float AimPitch = 0.0f;      // the camera's pitch (+ up), -89..89
    float FacingYaw = 0.0f;     // the body's world yaw (wrapped)
    bool Grounded = false;
    bool Jumped = false;        // event: the jump left the ground this frame
    bool Landed = false;        // event: touched down this frame after being airborne
    float LandSpeed = 0.0f;     // with Landed: how fast it was falling (m/s); 0 otherwise
};

// `deg` wrapped to [-180, 180).
inline float WrapDegrees(float deg) {
    if (!std::isfinite(deg)) return 0.0f;
    deg = std::fmod(deg + 180.0f, 360.0f);
    if (deg < 0.0f) deg += 360.0f;
    return deg - 180.0f;
}

// One frame of the facing turning toward `target` (both degrees): an exponential approach with time constant
// `turnTime` (s; 0 = straight there), never faster than `maxRate` degrees a second (0 = no limit), the short way round.
// Arrives exactly once within 0.01 degrees. Returns the new facing, wrapped.
inline float StepFacingYaw(float facing, float target, float dt, float turnTime, float maxRate) {
    const float delta = WrapDegrees(target - facing);
    if (!(dt > 0.0f)) return WrapDegrees(facing);
    float step = turnTime > 0.0f ? delta * (1.0f - std::exp(-dt / turnTime)) : delta;
    if (maxRate > 0.0f) step = std::clamp(step, -maxRate * dt, maxRate * dt);
    if (std::abs(delta - step) < 0.01f) step = delta;
    return WrapDegrees(facing + step);
}

namespace Anim {
struct AnimParams;
// The player's parameters as AnimParams (Jumped / Landed become the Jump / Land events). Weapon class and the other
// events are the caller's to add. (Game/PlayerAnimParams.cpp: Animation must not include Game.)
AnimParams FromPlayerAnimParams(const PlayerAnimParams& p, std::uint32_t weaponClass = 0);
} // namespace Anim
