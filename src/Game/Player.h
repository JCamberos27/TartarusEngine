#pragma once
#include <glm/glm.hpp>
#include "Camera.h"

class World;

// The Play-mode player: movement, look, gravity, jump, crouch and the kill height.
// The capsule is a PhysicsWorld service; the editor can inspect these values.
//
// Since #185 PR 3 the body is a kinematic capsule (moved by CharacterMover) living in PhysicsWorld's PhysX scene (built
// from the scene's colliders). Player::Update turns input into a displacement, sweeps the
// capsule through it, and reads the resolved foot position back into Cam. The old AABB
// push-out (World::ResolveCollisions) is gone.
class Player {
public:
    Camera Cam;
    glm::vec3 Velocity{0.0f};

    // Capsule dims: radius = Size.x/2, total height = Size.y (cylinder part = Size.y - Size.x).
    // Size.z is unused (kept for scene/pref compatibility). Eye height offset applied separately.
    glm::vec3 Size{0.6f, 1.8f, 0.6f};
    float EyeHeight = 1.6f;
    float MoveSpeed = 6.0f;
    float SprintMultiplier = 1.6f;
    // Off: the player cannot jump at all (the Jump key does nothing). The test harness turns it on to drive its jump legs.
    bool JumpEnabled = false;
    float JumpSpeed = 5.5f;
    float Gravity = -18.0f;
    bool Grounded = false;
    // #165 - were hard-coded.
    float MouseSensitivity = 0.1f;
    bool InvertY = false;
    float StickLookDegPerSec = 180.0f; // gamepad right stick turn rate
    float KillY = -20.0f;
    glm::vec3 RespawnFeet{0.0f, 1.0f, 0.0f};

    // A first-person body (FirstPersonBody.h) steering the capsule by root motion: the clips'
    // horizontal velocity (m/s, world) and how much of it replaces the input's (0 = input only,
    // 1 = root motion only). Set before each Update; zero weight is the plain controller.
    glm::vec3 RootMotionVelocity{0.0f};
    float RootMotionWeight = 0.0f;
    // The most the view may turn (yaw, degrees / second) beyond YawFreeRange degrees either side
    // of YawFreeCenter (Camera::Yaw degrees) - what a body turning on the spot can keep up with.
    // Inside the range, and back toward it, the view is free. 0 = unlimited. Set before each Update;
    // the turn beyond the limit is dropped.
    float MaxYawRate = 0.0f;
    // The steepest the view may look down (degrees, Camera::Pitch), set before each Update by a body keeping its own neck
    // opening out of the view (FirstPersonBody); -89 = only the camera's own clamp.
    float MinPitch = -89.0f;
    float YawDropped = 0.0f; // out, per Update: the view turn (degrees) MaxYawRate dropped
    glm::vec2 LookDeltaInput{0.0f}; // pitch/yaw degrees before camera clamps, mouse + stick
    glm::vec2 MoveInput{0.0f}; // right/forward action axes, before speed, acceleration and collisions
    // Crouching (the Input Manager's "Crouch", held): the capsule shrinks to CrouchHeight metres and
    // the move slows to CrouchSpeedMultiplier of MoveSpeed (no sprint, no jump). 0 = no crouching -
    // set by whatever wants it (a first-person body). Standing up waits for headroom.
    float CrouchHeight = 0.0f;
    float CrouchSpeedMultiplier = 0.45f;
    bool Crouched = false;
    // Per-gait speeds by direction (a motion matching body, FirstPersonBody: the mocap's gait table). When Active, the
    // move's speed is Forward[g] heading along the view, Strafe[g] from StrafeAngle degrees off it to sideways, and Back[g]
    // straight back (smoothsteps between; Back 0: the strafe speed), g = 0 the default gait (walk), 1 with Sprint held (the jog), 2 crouched, 3 the stroll
    // (the Walk action held, or a stick under StrollStick; 0 speeds: none) - in place of MoveSpeed, SprintMultiplier and
    // CrouchSpeedMultiplier. The stick picks the gait, not the speed: the body plays a gait's mocap at its own pace, so a
    // partial stick between two gaits would ask for a speed no take moves at. Set before each Update.
    struct DirectionalSpeeds {
        bool Active = false;
        float Forward[5] = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
        float Strafe[5] = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
        float Back[5] = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
        float StrafeAngle = 50.0f;
    } GaitSpeeds;
    float StrollStick = 0.6f; // a move stick under this (past its dead zone, 0..1) strolls (GaitSpeeds.Active only)
    int Gait = 0;             // out, per Update: the gait slot moved in (GaitSpeeds' index)
    bool SprintHeld = false;  // out: a sprint under way (a press of Sprint while moving, the key still held)
    bool Sprinting = false; // out, per Update: the sprint (jog) key counted this frame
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
    float YawFreeCenter = 0.0f;
    float YawFreeRange = 0.0f;
    // Out, per Update: the input as a horizontal velocity (m/s, world - what the player asked
    // for, before root motion), and whether a jump started this frame.
    glm::vec3 WishVelocity{0.0f};
    bool Jumped = false;
    // A script standing in for the move keys (--npc-test): with ScriptedMove on, the move is
    // ScriptMove (x right, y forward, -1..1) and ScriptSprint, whatever the input. Look is untouched.
    bool ScriptedMove = false;
    glm::vec2 ScriptMove{0.0f};
    bool ScriptSprint = false;
    bool AimHeld = false; // weapon aim intent blocks sprint without consuming the held sprint input
    bool SprintBlocked = false; // reload / mag check / inspect / melee suspension; the held/scripted sprint intent remains available
    bool ScriptCrouch = false; // ... and Crouch
    bool ScriptWalk = false;   // ... and Walk (the stroll)
    // ... and the sprint (gait slot 4, GaitSpeeds' Forward[4]: a motion matching body's held sprint), held - the player asks with
    // a press of Sprint (Left Shift) while moving and keeps it while the key is held (docs/MOTION_MATCHING_HANDOFF.md, "Asset
    // gaps": the sprint).
    bool ScriptRun = false;
    bool ScriptJump = false;   // ... and a Jump press (this frame)
    // A script's look turn for the next Update (yaw, degrees): taken as a mouse turn is - through MaxYawRate and the camera's
    // clamps - then cleared. (Setting Cam.Yaw directly skips those clamps.)
    float ScriptLookYaw = 0.0f;
    // Out, per Update: the input it read (the move axes and keys, scripted or not) and the look it ended with, before the
    // weapon's kick goes back on - what a saved moment replays (the animation debug overlay's Ctrl+F10, --npc-test animreplay).
    struct InputRead {
        glm::vec2 Move{0.0f};
        bool Sprint = false, Crouch = false, Walk = false, Jump = false;
        float Yaw = 0.0f, Pitch = 0.0f;
    } LastInput;

    // readInput == false keeps the body simulating (gravity, collision, resting on geometry)
    // but ignores mouse-look / WASD / jump — used while the game runs inside the docked Game
    // panel and the player hasn't clicked in to take control yet (Esc hands control back).
    void Update(float dt, bool readInput = true);
};

// The horizontal move one step closer to the target: an exponential approach with time constant
// accelTime (speeding up) or decelTime (slowing down or turning away), so it is the same at any frame
// rate. A time of 0 snaps to the target.
glm::vec3 PlayerApproachVelocity(const glm::vec3& current, const glm::vec3& target, float dt, float accelTime, float decelTime);

// Player::DirectionalSpeeds' speed for a move `local` (x right, y forward, as Player::MoveInput) in gait `gait` (0 default,
// 1 sprint, 2 crouched, 3 stroll): Forward along the view, Strafe from StrafeAngle off it to sideways, Back straight back
// (smoothsteps between).
float PlayerGaitSpeed(const Player::DirectionalSpeeds& s, const glm::vec2& local, int gait);

// Sprint travel follows input speed in every direction, independent of clip root distance.
// The view's yaw (Camera::Yaw degrees) after a look turn from `before` to `wanted`, with a body turning on the spot behind it
// (Player::MaxYawRate): free within `freeRange` degrees of `center`, and back toward it; past that the view goes on at most
// `maxRate` degrees a second. `dropped` (out) is the turn held back (degrees). maxRate <= 0: `wanted`, nothing dropped.
float PlayerLimitYaw(float before, float wanted, float center, float freeRange, float maxRate, float dt, float& dropped);
glm::vec3 PlayerMovementTarget(const glm::vec3& wish, const glm::vec3& rootVelocity, float rootWeight, bool sprint);
