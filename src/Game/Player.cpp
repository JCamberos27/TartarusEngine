#include "Player.h"
#include "Core/Env.h"
#include "Input.h"
#include "InputMap.h"
#include "PhysicsWorld.h"
#include <GLFW/glfw3.h>
#include <algorithm>
#include <cmath>

namespace {
constexpr float kPlayerArriveSnap = 0.01f; // m/s: the move is "there" this close to its target
glm::vec3 CharacterFeet() { glm::vec3 f; PhysicsWorld::GetCharacterFootPosition(&f.x); return f; }
void SetCharacterFeet(const glm::vec3& f) { PhysicsWorld::SetCharacterFootPosition(&f.x); }
unsigned MoveCharacter(const glm::vec3& d, float dt, bool snap = false) { return PhysicsWorld::MoveCharacter(&d.x, dt, snap); }
}

void Player::Update(float dt, bool readInput) {
    dt = std::max(0.0f, dt);
    glm::vec2 move(ScriptedMove ? ScriptMove.x : (readInput ? InputMap::GetAxis("Horizontal") : 0.0f),
                   ScriptedMove ? ScriptMove.y : (readInput ? InputMap::GetAxis("Vertical") : 0.0f));
    const bool sprintKey = ScriptedMove ? ScriptSprint : (readInput && InputMap::GetButton("Sprint"));
    const bool crouchKey = ScriptedMove ? ScriptCrouch : (readInput && InputMap::GetButton("Crouch"));
    const bool jumpDown = JumpEnabled && (ScriptedMove ? ScriptJump : (readInput && InputMap::GetButtonDown("Jump")));
    if (readInput) {
        const float mousePitch = static_cast<float>(Input::GetMouseDeltaY()) * (InvertY ? -1.0f : 1.0f) * MouseSensitivity;
        // TARTARUS_PERF_TURN: a steady turn, so --perf-bench measures a turning view (the worst case for anything
        // cached across frames) rather than a still one.
        static const float s_PerfTurn = Env::Float(Env::Var::PerfTurn, 0.0f);
        Cam.Pitch = std::clamp(Cam.Pitch + mousePitch, -89.0f, 89.0f);
        Cam.Yaw += static_cast<float>(Input::GetMouseDeltaX()) * MouseSensitivity + s_PerfTurn * dt;
    }
    const float yaw = glm::radians(Cam.Yaw);
    const glm::vec3 forward(std::cos(yaw), 0.0f, std::sin(yaw)), right(-std::sin(yaw), 0.0f, std::cos(yaw));
    glm::vec3 wish = right * move.x + forward * move.y;
    if (glm::dot(wish, wish) > 1.0f) wish = glm::normalize(wish);

    const float radius = std::max(0.05f, Size.x * 0.5f);
    const float stand = std::max(0.05f, Size.y * 0.5f - radius), crouch = std::max(0.05f, CrouchHeight * 0.5f - radius);
    const bool hasCharacter = PhysicsWorld::HasCharacter();
    if (CrouchHeight <= 0.0f) {
        if (Crouched && hasCharacter) PhysicsWorld::ResizeCharacter(stand);
        Crouched = false;
    } else if (hasCharacter) {
        if (crouchKey && !Crouched && Grounded) { if (PhysicsWorld::ResizeCharacter(crouch)) Crouched = true; }
        else if (!crouchKey && Crouched && PhysicsWorld::CharacterFitsAt(stand)) { PhysicsWorld::ResizeCharacter(stand); Crouched = false; }
    }
    // The eye's crouch: a critically damped spring (as quick as the old ease, ~0.3 s), so the view never jolts into
    // the move the way an exponential's first frame did.
    {
        const float w = 14.0f;
        const float goal = Crouched ? 1.0f : 0.0f, x = CrouchBlend - goal, v = CrouchBlendRate;
        const float e = std::exp(-w * dt), k = (v + w * x) * dt;
        CrouchBlend = goal + (x + k) * e;
        CrouchBlendRate = (v - w * k) * e;
        if (std::abs(CrouchBlend - goal) < 1e-4f && std::abs(CrouchBlendRate) < 1e-3f) { CrouchBlend = goal; CrouchBlendRate = 0.0f; }
    }
    const float eye = EyeHeight * (1.0f - CrouchBlend * (1.0f - std::clamp(CrouchHeight / std::max(0.1f, Size.y), 0.0f, 1.0f)) * (CrouchHeight > 0.0f ? 1.0f : 0.0f));
    const bool sprint = !Crouched && sprintKey;
    Sprinting = sprint;
    const glm::vec3 target = wish * (MoveSpeed * (sprint ? SprintMultiplier : 1.0f) * (Crouched ? CrouchSpeedMultiplier : 1.0f));
    const glm::vec3 horizontal = PlayerApproachVelocity(glm::vec3(Velocity.x, 0.0f, Velocity.z), target, dt,
                                                        Grounded ? GroundAccelTime : AirAccelTime, Grounded ? GroundDecelTime : AirAccelTime);
    Velocity.x = horizontal.x; Velocity.z = horizontal.z;
    const bool wasGrounded = Grounded;
    bool jumped = false;
    m_SinceGrounded = wasGrounded ? 0.0f : m_SinceGrounded + dt;
    m_JumpBuffer = jumpDown ? JumpBufferTime : std::max(0.0f, m_JumpBuffer - dt);
    if (m_JumpBuffer > 0.0f && (wasGrounded || m_SinceGrounded < CoyoteTime) && Velocity.y <= 0.1f) {
        const bool canStand = !Crouched || (hasCharacter && PhysicsWorld::CharacterFitsAt(stand));
        if (canStand) {
            if (Crouched) { PhysicsWorld::ResizeCharacter(stand); Crouched = false; }
            Velocity.y = JumpSpeed; jumped = true; m_JumpBuffer = 0.0f; m_SinceGrounded = 1000.0f;
        }
    }
    Velocity.y += Gravity * dt;
    const glm::vec3 feet = Cam.Position - glm::vec3(0.0f, eye, 0.0f);
    if (!PhysicsWorld::IsActive()) {
        // No physics: nothing to stand on, so the fall ends at KillY like the mover's (it used to fall forever, ever faster).
        Cam.Position += Velocity * dt;
        Grounded = false;
        if (Cam.Position.y < KillY) {
            Cam.Position = RespawnFeet + glm::vec3(0.0f, eye, 0.0f);
            Velocity = glm::vec3(0.0f);
        }
        return;
    }
    if (!hasCharacter) PhysicsWorld::CreateCharacter(radius, stand, &feet.x);
    PhysicsWorld::SetCharacterDoorwayAssist(DoorwayAssist, DoorwayAssistMaxAngle);
    const unsigned flags = MoveCharacter(Velocity * dt, dt, wasGrounded && !jumped && Velocity.y <= 0.0f);
    float moverVelocity[3], stepDelta = 0.0f;
    bool moverGrounded = false;
    // The mover slid the velocity along what it hit and followed the floor down itself.
    const bool mover = PhysicsWorld::LastMoverResult(moverVelocity, &moverGrounded, &stepDelta);
    if (mover && (GroundAccelTime > 0.0f || GroundDecelTime > 0.0f || AirAccelTime > 0.0f)) { Velocity.x = moverVelocity[0]; Velocity.z = moverVelocity[2]; }
    Grounded = mover && moverGrounded;
    if ((Grounded && Velocity.y < 0.0f) || ((flags & PhysicsWorld::CC_UP) && Velocity.y > 0.0f)) Velocity.y = 0.0f;
    Cam.Yaw += PhysicsWorld::PlatformYawDelta();
    // A step up or down: the eye eases over it (a critically damped spring, ~0.15 s) rather than jumping with the feet.
    {
        const float w = 20.0f;
        const float x = std::clamp(StepEase - stepDelta, -0.4f, 0.4f), v = StepEaseRate;
        const float e = std::exp(-w * dt), k = (v + w * x) * dt;
        StepEase = (x + k) * e;
        StepEaseRate = (v - w * k) * e;
        if (std::abs(StepEase) < 1e-4f && std::abs(StepEaseRate) < 1e-3f) StepEase = StepEaseRate = 0.0f;
    }
    Cam.Position = CharacterFeet() + glm::vec3(0.0f, eye + StepEase, 0.0f);
    if (Cam.Position.y < KillY) {
        SetCharacterFeet(RespawnFeet);
        Cam.Position = RespawnFeet + glm::vec3(0.0f, eye, 0.0f);
        Velocity = glm::vec3(0.0f);
        StepEase = StepEaseRate = 0.0f;
    }
}

glm::vec3 PlayerApproachVelocity(const glm::vec3& current, const glm::vec3& target, float dt, float accelTime, float decelTime) {
    // Speeding up toward the target uses the acceleration time; slowing down (letting go, or turning
    // to a slower move) the deceleration time.
    const float t = glm::length(target) >= glm::length(current) ? accelTime : decelTime;
    if (!(t > 0.0f) || !(dt > 0.0f)) return target;
    const glm::vec3 next = current + (target - current) * (1.0f - std::exp(-dt / t));
    return glm::length(target - next) < kPlayerArriveSnap ? target : next; // arrive, rather than creep for ever
}
