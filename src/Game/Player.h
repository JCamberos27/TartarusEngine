#pragma once
#include <glm/glm.hpp>
#include "Camera.h"

class World;

// The Play-mode player, a bodiless walker: movement, look, gravity, jump, crouch and the kill height.
// The capsule is a PhysicsWorld service; the editor can inspect these values.
//
// The body is a kinematic capsule (moved by CharacterMover) living in PhysicsWorld's PhysX scene (built
// from the scene's colliders). Player::Update turns input into a displacement, sweeps the
// capsule through it, and reads the resolved foot position back into Cam.
class Player {
public:
    Camera Cam;
    glm::vec3 Velocity{0.0f};

    // Capsule dims: radius = Size.x/2, total height = Size.y (cylinder part = Size.y - Size.x).
    // Size.z is unused (kept for scene/pref compatibility). Eye height offset applied separately.
    glm::vec3 Size{0.6f, 1.8f, 0.6f};
    float EyeHeight = 1.6f;
    float MoveSpeed = 1.8f;   // walking, m/s
    float SprintSpeed = 3.5f; // with Sprint held, m/s
    // Off: the player cannot jump at all (the Jump key does nothing). The test harness turns it on to drive its jump legs.
    bool JumpEnabled = false;
    float JumpSpeed = 5.5f;
    float Gravity = -18.0f;
    bool Grounded = false;
    float MouseSensitivity = 0.1f;
    bool InvertY = false;
    float KillY = -20.0f;
    glm::vec3 RespawnFeet{0.0f, 1.0f, 0.0f};
    // Crouching (the Input Manager's "Crouch", held): the capsule shrinks to CrouchHeight metres and
    // the move slows to CrouchSpeedMultiplier of MoveSpeed (no sprint, no jump). 0 = no crouching
    // (the First Person Controller's Crouch Height). Standing up waits for headroom.
    float CrouchHeight = 0.0f;
    float CrouchSpeedMultiplier = 0.45f;
    bool Crouched = false;
    bool Sprinting = false; // out, per Update: the sprint key counted this frame
    // A jump pressed this long before landing still happens on landing, and one pressed this long
    // after stepping off an edge still counts (seconds).
    float JumpBufferTime = 0.12f;
    float CoyoteTime = 0.10f;
    // How quickly the move reaches the input's speed on the ground (speeding up / slowing down) and in
    // the air: the time constant (seconds) of an exponential approach, so about 2.3x this reaches 90%.
    // 0 = instantly (the move is the input).
    float GroundAccelTime = 0.15f;
    float GroundDecelTime = 0.25f;
    float AirAccelTime = 0.0f;
    float DoorwayAssist = 0.5f;          // the custom mover's nudge past a clipped jamb (FirstPersonControllerComponent)
    float DoorwayAssistMaxAngle = 35.0f;
    float m_SinceGrounded = 0.0f, m_JumpBuffer = 0.0f;
    float CrouchBlend = 0.0f; // 0 standing .. 1 crouched: eases the eye height
    float CrouchBlendRate = 0.0f; // ... its rate (per second): the ease is a spring, so the view starts and stops moving smoothly
    float StepEase = 0.0f;     // the eye's lag behind a step up or down the feet just took (m): eased out to 0
    float StepEaseRate = 0.0f; // ... its rate (per second)
    // A script standing in for the move keys (tests): with ScriptedMove on, the move is ScriptMove
    // (x right, y forward, -1..1), ScriptSprint, ScriptCrouch and ScriptJump (a press, this frame), whatever the input.
    // Look is untouched.
    bool ScriptedMove = false;
    glm::vec2 ScriptMove{0.0f};
    bool ScriptSprint = false;
    bool ScriptCrouch = false;
    bool ScriptJump = false;

    // readInput == false keeps the body simulating (gravity, collision, resting on geometry)
    // but ignores mouse-look / WASD / jump: used while the game runs inside the docked Game
    // panel and the player hasn't clicked in to take control yet (Esc hands control back).
    void Update(float dt, bool readInput = true);
};

// The horizontal move one step closer to the target: an exponential approach with time constant
// accelTime (speeding up) or decelTime (slowing down or turning away), so it is the same at any frame
// rate. A time of 0 snaps to the target.
glm::vec3 PlayerApproachVelocity(const glm::vec3& current, const glm::vec3& target, float dt, float accelTime, float decelTime);
