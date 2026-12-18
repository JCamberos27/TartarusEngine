#pragma once
// The first-person controller: the player in Play (a capsule that walks and looks, no body).
// Part of the component set; Components.h includes every part.

#include <algorithm>
#include <cmath>
#include <glm/glm.hpp>

#include "PlayerCamera.h"

// In Play the player spawns at this entity's position (feet) facing its forward (-Z), with these
// settings. Without one, Play drops a default player in at the editor camera.
struct FirstPersonControllerComponent {
    float MoveSpeed = 1.8f;   // walking, metres per second
    float SprintSpeed = 3.5f; // with Sprint held, metres per second
    bool JumpEnabled = false;     // off: the player cannot jump at all (the Jump key does nothing)
    float JumpSpeed = 5.5f;
    float JumpBufferTime = 0.12f; // a jump pressed this long (seconds) before landing still happens on landing
    float CoyoteTime = 0.10f;     // a jump pressed this long after stepping off an edge still counts
    // Seconds (time constants) the move takes to reach the input's speed on the ground, to slow down,
    // and to steer in the air. 0 = instant.
    float GroundAccelTime = 0.08f; // 90% of the asked speed in ~0.18 s (0.15: 0.35 s, the keys felt late)
    float GroundDecelTime = 0.06f;
    // A body's limits on those (m/s^2; 0 = none): speeding up, braking on letting go, and cutting (turning, or the
    // input reversed). About 0.9 g, 0.65 g and 1.4 g: a jog in ~0.45 s, a jog's stop in ~1 m, a run's in ~3.2 m.
    float GroundMaxAccel = 9.0f;
    float GroundMaxBrake = 6.5f;
    float GroundMaxCut = 14.0f;
    float AirAccelTime = 0.0f;
    // Clipping a doorway's jamb while walking mostly into it eases the capsule sideways past it (0..1 of its radius;
    // 0 = off), when the jamb is met within this many degrees of head on.
    float DoorwayAssist = 0.5f;
    float DoorwayAssistMaxAngle = 35.0f;
    float EyeHeight = 1.6f;
    float CapsuleRadius = 0.3f;
    float CapsuleHeight = 1.8f;
    float MouseSensitivity = 0.1f;  // degrees per pixel
    bool  InvertY = false;
    // HORIZONTAL degrees on a 16:9 screen - the "FOV 90" of a shooter's settings menu. The
    // camera itself is vertical (VerticalFov); a wider screen sees more at the sides (Hor+).
    float FieldOfView = 90.0f;
    float VerticalFov() const {
        const float h = glm::radians(std::clamp(FieldOfView, 1.0f, 179.0f));
        return glm::degrees(2.0f * std::atan(std::tan(0.5f * h) * (9.0f / 16.0f)));
    }
    float KillY = -20.0f;           // falling below this respawns at the spawn point
    float Gravity = 18.0f;          // m/s^2 pulling the player down - game feel, separate from the physics world's
    // Crouching (hold the Crouch action): the capsule's height while crouched (0 = no crouching) and
    // the move speed while crouched, as a fraction of Move Speed.
    float CrouchHeight = 0.0f;
    float CrouchSpeed = 0.45f;
    // The body's facing (Player.h): relaxed, its time constant (s) toward the way the player walks and its fastest turn
    // (degrees a second).
    float FacingTurnTime = 0.08f;
    float FacingTurnRate = 800.0f;
    // The camera rig: first / third person, the shoulder boom, its collision and the crossover (PlayerCamera.h).
    PlayerCameraSettings Camera;
};
