#pragma once
#include <glm/glm.hpp>
#include "Camera.h"
#include "PlayerAnimParams.h"
#include "PlayerCamera.h"

class World;
namespace Anim { struct LocomotionGaits; }

// The Play-mode player, a bodiless walker: movement, look, gravity, jump, crouch and the kill height.
// The capsule is a PhysicsWorld service; the editor can inspect these values.
//
// The body is a kinematic capsule (moved by CharacterMover) living in PhysicsWorld's PhysX scene (built
// from the scene's colliders). Player::Update turns input into a displacement, sweeps the
// capsule through it, and reads the resolved foot position back into Cam.
//
// The view and the body are separate: Cam.Yaw / Cam.Pitch are the mouse look, FacingYaw is where the body faces. Relaxed,
// the facing turns (smoothly, rate-limited) toward the way the player walks and the camera looks around freely; with Aim
// held, or in first person, it locks to the camera's yaw and the move strafes. The move itself is always relative to the
// camera. The camera is the rig (PlayerCamera.h) on the Pivot: V first <-> third person, X the shoulder, Aim the pull-in.
class Player {
public:
    Camera Cam;   // out: the camera this frame (the rig's position and FOV, the mouse look's yaw / pitch)
    glm::vec3 Pivot{0.0f, 1.7f, 0.0f}; // the eye: feet + the stance's eased eye height. The rig's pivot; the state the
                                       // move starts from (set it, not Cam.Position, to place the player)
    glm::vec3 Feet{0.0f};              // out: the capsule's feet this frame
    float BaseFov = 60.0f;             // the first-person vertical FOV (the controller's); Cam.Fov is the rig's
    PlayerCameraRig View;
    glm::vec3 HeadEyeOffset{0.0f};    // in: the body's eyes from the Pivot (PlayerBody, smoothed); the first-person camera's
    float FacingYaw = -90.0f;          // degrees, the camera's yaw convention, wrapped
    // Relaxed: the facing's time constant toward the walk's heading (s) and its fastest turn (deg/s). Aim / first person:
    // the same toward the camera's yaw.
    float FacingTurnTime = 0.08f;
    float FacingTurnRate = 800.0f;
    float AimFacingTurnTime = 0.0f;     // 0: a constant-rate turn that lands exactly on the camera's yaw and stays locked
    float AimFacingTurnRate = 1080.0f;
    bool Aiming = false; // out, per Update: Aim held this frame
    float SinceLook = 0.0f; // out: seconds since the view was last turned by the mouse (or a script); auto-follow waits on it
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
    float LookScale = 1.0f; // the mouse's share this frame (the sights' zoom slows it: PlayFrame sets it)
    bool InvertY = false;
    // The weapon's recoil climb (degrees: pitch, yaw), added to the view at the next Update with the mouse; and the
    // player's own look that Update (the mouse alone, degrees), which the recoil counts a pull-down against.
    glm::vec2 ViewKick{0.0f};
    glm::vec2 LookDelta{0.0f};
    float KillY = -20.0f;
    glm::vec3 RespawnFeet{0.0f, 1.0f, 0.0f};
    // Crouching (the Input Manager's "Crouch", held): the capsule shrinks to CrouchHeight metres and
    // the move slows to CrouchSpeedMultiplier of MoveSpeed (no sprint, no jump). 0 = no crouching
    // (the First Person Controller's Crouch Height). Standing up waits for headroom.
    float CrouchHeight = 0.0f;
    float CrouchSpeedMultiplier = 0.45f;
    bool Crouched = false;
    // The keys' gears: walking unless Shift is held, which jogs (Run is not on a key). Off: jog, Shift runs, Alt walks.
    // A script (ScriptWalk / ScriptSprint) always asks for its gear directly.
    bool WalkByDefault = true;
    bool Sprinting = false; // out, per Update: the sprint key counted this frame
    bool Walking = false;   // out, per Update: the walk key was held this frame
    // A jump pressed this long before landing still happens on landing, and one pressed this long
    // after stepping off an edge still counts (seconds).
    float JumpBufferTime = 0.12f;
    float CoyoteTime = 0.10f;
    // How quickly the move reaches the input's speed on the ground (speeding up / slowing down) and in
    // the air: the time constant (seconds) of an exponential approach, so about 2.3x this reaches 90%.
    // 0 = instantly (the move is the input).
    float GroundAccelTime = 0.08f;
    // ... and slowing down (letting go, or turning to a slower move).
    float GroundDecelTime = 0.06f;
    // A body's limits on top of those times (m/s^2; 0 = none: the times alone). How hard the feet can push the body up
    // to speed, brake it on letting go, and cut it sideways or back round when the input turns. A person tops out near
    // 1 g speeding up (an elite sprinter's first step) and brakes a jog in about a metre; the times alone reached a jog
    // at 4.6 g and stopped it in 21 cm, so a start was a blend into the middle of a loop and the stop clips (fitted to
    // the distance left, ~1.5 m from a jog as captured) had 20 cm to play. The times still shape the ends: the first
    // steps answer the keys at once (the cap, not a slow ease), and the last few cm/s come in as before.
    float GroundMaxAccel = 9.0f;
    float GroundMaxBrake = 6.5f;
    float GroundMaxCut = 14.0f;
    float AirAccelTime = 0.0f;
    float DoorwayAssist = 0.5f;          // the custom mover's nudge past a clipped jamb (FirstPersonControllerComponent)
    float DoorwayAssistMaxAngle = 35.0f;
    float m_SinceGrounded = 0.0f, m_JumpBuffer = 0.0f;
    float m_FallSpeed = 0.0f; // m/s downward as the last move ended, before a landing zeroes it (PlayerAnimParams::LandSpeed)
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
    bool ScriptAim = false;          // Aim held
    glm::vec2 ScriptLook{0.0f};      // a turn this frame as the mouse would make it (degrees: pitch, yaw; consumed)
    bool ScriptToggleView = false;   // a V press, this frame
    bool ScriptSwapShoulder = false; // an X press, this frame
    bool ScriptInteract = false;     // an Interact (E) press, this frame (consumed)
    bool ScriptWalk = false;         // Walk held
    // A test films this frame from outside (Spectate: side, up, forward from the eyes, in the body's frame, looking at the
    // chest): the frame's camera is swapped after the step and put back before the next (Cam stays the look's state).
    bool Spectate = false;
    glm::vec3 SpectateOffset{0.0f};
    // ...or looking at SpectatePoint (world), from SpectateOffset off it in the body's frame (a close-up of the hands).
    bool SpectateAtPoint = false;
    glm::vec3 SpectatePoint{0.0f};
    bool SpectateSwapped = false;
    Camera SpectateSaved;

    // ---- With a body (PlayerBody) ----
    // Gaits set: the move's speeds are the body's locomotion loops' measured ones (LocomotionGaits): Walk held walks,
    // Sprint held runs, otherwise it jogs (an analog stick part way scales the gait coordinate), each for the way the
    // body moves relative to its facing; backward tops out at the jog, crouched at the crouch walk. Unset: MoveSpeed /
    // SprintSpeed as before.
    const Anim::LocomotionGaits* Gaits = nullptr;
    // An authored clip (a start, stop, pivot or turn) moving the body this frame: the body sets it before Update, and
    // the capsule then moves at Velocity (world, horizontal) and the facing turns at YawRate (degrees/s, + right)
    // instead of steering. Cleared by Update.
    struct ClipMotion {
        bool Active = false;
        glm::vec3 Velocity{0.0f};
        float YawRate = 0.0f;
    } BodyMotion;
    // With a body, an idle facing held to the camera (aim, first person) no longer locks to it: it holds until the body
    // turns in place (FacingError, the degrees it is behind, + right).
    bool HoldIdleFacing = false;
    // First person: the most a still body waiting for its turn in place falls behind the view (degrees). The legs are on
    // screen there: spun faster than the turn clips go, they're dragged round rather than left facing the back.
    float FirstPersonMaxTwist = 70.0f;
    // In: the body holds the aim stance without Aim held (a gun just fired): the facing locks to the camera and the move
    // strafes, as with Aim (the camera does not pull in).
    bool HoldAim = false;
    // Out, per Update: what the input asks (the animation reads these).
    float WishSpeed = 0.0f;     // m/s
    // How far the body still slides braking with no move input on the ground (PlayerBrakeDistance: the capped brake,
    // then the decel's exponential tail); 0 otherwise. The stop clips are fitted to it.
    float StopDistance() const;
    float WishDirection = 0.0f; // the input's heading relative to the facing, degrees (+ right)
    float FacingError = 0.0f;
    bool Strafing = false;      // the facing is held to the camera (aim, first person)

    // readInput == false keeps the body simulating (gravity, collision, resting on geometry)
    // but ignores mouse-look / WASD / jump: used while the game runs inside the docked Game
    // panel and the player hasn't clicked in to take control yet (Esc hands control back).
    void Update(float dt, bool readInput = true);

    // What the body is doing this frame, for the animation system (read-only).
    const PlayerAnimParams& AnimParams() const { return m_Anim; }
    // The crossover rule (PlayerCamera.h): which of the first-person rig and the third-person body draw for Cam.
    bool ShowFirstPersonRig() const { return View.ShowFirstPersonRig(); }
    bool ShowThirdPersonUpperBody() const { return View.ShowThirdPersonUpperBody(); }
    bool HideThirdPersonHeadFromCamera() const { return View.HideThirdPersonHeadFromCamera(); }
    // Cam as seen from the eye (the body's eyes) rather than the rig: what the player's own eyes and hands use (interaction,
    // the torch).
    Camera EyeCamera() const { Camera c = Cam; c.Position = Pivot + HeadEyeOffset; return c; }

private:
    PlayerAnimParams m_Anim;
    // The facing, the rig and the animation parameters, after the move. `wish`: the move input in the world (y 0).
    void UpdateBodyAndView(float dt, const glm::vec3& wish, bool aimKey, bool jumped, bool wasGrounded);
};

// The horizontal move one step closer to the target: an exponential approach with time constant
// accelTime (speeding up) or decelTime (slowing down or turning away), so it is the same at any frame
// rate. A time of 0 snaps to the target.
glm::vec3 PlayerApproachVelocity(const glm::vec3& current, const glm::vec3& target, float dt, float accelTime, float decelTime);

// A body's limits on that approach (m/s^2; 0 = none). Accel: speeding up along the way it moves. Brake: slowing along it.
// Cut: sideways (the move turning), and slowing when the input points back the other way (a plant to reverse).
struct PlayerAccelLimits {
    float Accel = 0.0f, Brake = 0.0f, Cut = 0.0f;
    bool Any() const { return Accel > 0.0f || Brake > 0.0f || Cut > 0.0f; }
};
// The approach above with the change in velocity held within the limits: split along the current motion (speeding up,
// slowing) and across it (turning), each capped. Still the same at any frame rate (the capped part is a constant
// acceleration). No limits: exactly the approach above.
glm::vec3 PlayerApproachVelocity(const glm::vec3& current, const glm::vec3& target, float dt, float accelTime, float decelTime,
                                 const PlayerAccelLimits& limits);
// How far a body at `speed` slides to a stop under that approach with no input: the capped brake down to where the
// exponential takes over (maxBrake x decelTime), then the exponential's own speed x time constant.
float PlayerBrakeDistance(float speed, float decelTime, float maxBrake);
