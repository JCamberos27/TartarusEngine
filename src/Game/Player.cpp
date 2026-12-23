#include "Player.h"
#include "Animation/LocomotionGaits.h"
#include "Core/Env.h"
#include "Input.h"
#include "InputMap.h"
#include "PhysicsTypes.h"
#include "PhysicsWorld.h"
#include <GLFW/glfw3.h>
#include <algorithm>
#include <cmath>

namespace {
constexpr float kPlayerArriveSnap = 0.01f; // m/s: the move is "there" this close to its target
glm::vec3 CharacterFeet() { glm::vec3 f; PhysicsWorld::GetCharacterFootPosition(&f.x); return f; }
void SetCharacterFeet(const glm::vec3& f) { PhysicsWorld::SetCharacterFootPosition(&f.x); }
unsigned MoveCharacter(const glm::vec3& d, float dt, bool snap = false) { return PhysicsWorld::MoveCharacter(&d.x, dt, snap); }

// The rig's casts against the PhysX scene: solid colliders only (no triggers); the player's own capsule never answers.
struct PhysicsCameraProbe final : ICameraProbe {
    float Clearance(const glm::vec3& from, const glm::vec3& dir, float radius, float maxDistance) override {
        QueryFilter f;
        f.HitTriggers = 0;
        RaycastHit hit;
        if (!PhysicsWorld::SphereCast(&from.x, radius, &dir.x, maxDistance, f, hit) || !hit.Hit) return maxDistance;
        return std::clamp(hit.Distance, 0.0f, maxDistance);
    }
};
}

void Player::Update(float dt, bool readInput) {
    dt = std::max(0.0f, dt);
    glm::vec2 move(ScriptedMove ? ScriptMove.x : (readInput ? InputMap::GetAxis("Horizontal") : 0.0f),
                   ScriptedMove ? ScriptMove.y : (readInput ? InputMap::GetAxis("Vertical") : 0.0f));
    const bool shiftKey = readInput && InputMap::GetButton("Sprint");
    const bool sprintKey = ScriptedMove ? ScriptSprint : (!WalkByDefault && shiftKey);
    const bool crouchKey = ScriptedMove ? ScriptCrouch : (readInput && InputMap::GetButton("Crouch"));
    const bool jumpDown = JumpEnabled && (ScriptedMove ? ScriptJump : (readInput && InputMap::GetButtonDown("Jump")));
    const bool aimKey = ScriptedMove ? ScriptAim : (readInput && InputMap::GetButton("Aim"));
    const bool walkKey = ScriptedMove ? ScriptWalk : WalkByDefault ? !shiftKey : (readInput && InputMap::GetButton("Walk"));
    if (View.Config.ThirdPersonAllowed && (ScriptedMove ? ScriptToggleView : (readInput && InputMap::GetButtonDown("Toggle View"))))
        View.Config.BlinkSwitch ? View.BlinkToggle() : View.ToggleView();
    else if (!View.Config.ThirdPersonAllowed)
        View.SetThirdPerson(false);
    if (ScriptedMove ? ScriptSwapShoulder : (readInput && InputMap::GetButtonDown("Swap Shoulder"))) View.SwapShoulder();
    LookDelta = glm::vec2(0.0f);
    if (readInput) {
        const float mousePitch = static_cast<float>(Input::GetMouseDeltaY()) * (InvertY ? -1.0f : 1.0f) * MouseSensitivity * LookScale;
        const float mouseYaw = static_cast<float>(Input::GetMouseDeltaX()) * MouseSensitivity * LookScale;
        // TARTARUS_PERF_TURN: a steady turn, so --perf-bench measures a turning view (the worst case for anything
        // cached across frames) rather than a still one.
        static const float s_PerfTurn = Env::Float(Env::Var::PerfTurn, 0.0f);
        const float before = Cam.Pitch;
        Cam.Pitch = std::clamp(Cam.Pitch + mousePitch, -89.0f, 89.0f);
        Cam.Yaw += mouseYaw + s_PerfTurn * dt;
        LookDelta = glm::vec2(Cam.Pitch - before, mouseYaw);
    }
    if (ScriptLook != glm::vec2(0.0f)) {
        const float before = Cam.Pitch;
        Cam.Pitch = std::clamp(Cam.Pitch + ScriptLook.x, -89.0f, 89.0f);
        Cam.Yaw += ScriptLook.y;
        LookDelta += glm::vec2(Cam.Pitch - before, ScriptLook.y);
        ScriptLook = glm::vec2(0.0f);
    }
    SinceLook = (std::abs(LookDelta.x) > 1e-3f || std::abs(LookDelta.y) > 1e-3f) ? 0.0f : SinceLook + dt;
    if (ViewKick != glm::vec2(0.0f)) {
        Cam.Pitch = std::clamp(Cam.Pitch + ViewKick.x, -89.0f, 89.0f);
        Cam.Yaw += ViewKick.y;
        ViewKick = glm::vec2(0.0f);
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
    Walking = walkKey;
    const float wishLen = glm::length(wish);
    const float wishHeading = wishLen > 1e-3f ? glm::degrees(std::atan2(wish.z, wish.x)) : FacingYaw;
    Strafing = aimKey || HoldAim || View.ShowFirstPersonRig();
    WishDirection = wishLen > 1e-3f ? WrapDegrees(wishHeading - FacingYaw) : 0.0f;
    glm::vec3 target;
    if (Gaits) {
        // The gait the keys ask for (an analog stick part way: that much of it), at the speed its loop moves that way
        // relative to the facing (relaxed, the body turns to face the move: forward).
        const float gait = (Crouched || walkKey) ? 1.0f : (sprint ? 3.0f : 2.0f);
        const float speed = Gaits->SpeedAtCoordinate(gait * std::min(1.0f, wishLen), Strafing ? WishDirection : 0.0f, Crouched);
        target = wishLen > 1e-3f ? wish / wishLen * speed : glm::vec3(0.0f);
    } else {
        target = wish * ((sprint ? SprintSpeed : MoveSpeed) * (Crouched ? CrouchSpeedMultiplier : 1.0f));
    }
    WishSpeed = glm::length(target);
    PlayerAccelLimits limits;
    if (Grounded) limits = {GroundMaxAccel, GroundMaxBrake, GroundMaxCut};
    glm::vec3 horizontal = PlayerApproachVelocity(glm::vec3(Velocity.x, 0.0f, Velocity.z), target, dt,
                                                  Grounded ? GroundAccelTime : AirAccelTime, Grounded ? GroundDecelTime : AirAccelTime,
                                                  limits);
    if (BodyMotion.Active && Grounded) horizontal = glm::vec3(BodyMotion.Velocity.x, 0.0f, BodyMotion.Velocity.z);
    Velocity.x = horizontal.x; Velocity.z = horizontal.z;
    const bool wasGrounded = Grounded;
    bool jumped = false;
    m_SinceGrounded = wasGrounded ? 0.0f : m_SinceGrounded + dt;
    m_JumpBuffer = jumpDown ? JumpBufferTime : std::max(0.0f, m_JumpBuffer - dt);
    // No jump while crouched.
    if (m_JumpBuffer > 0.0f && !Crouched && (wasGrounded || m_SinceGrounded < CoyoteTime) && Velocity.y <= 0.1f) {
        Velocity.y = JumpSpeed; jumped = true; m_JumpBuffer = 0.0f; m_SinceGrounded = 1000.0f;
    }
    Velocity.y += Gravity * dt;
    const glm::vec3 feet = Pivot - glm::vec3(0.0f, eye, 0.0f);
    if (!PhysicsWorld::IsActive()) {
        // No physics: nothing to stand on, so the fall ends at KillY like the mover's (it used to fall forever, ever faster).
        Pivot += Velocity * dt;
        Grounded = false;
        if (Pivot.y < KillY) {
            Pivot = RespawnFeet + glm::vec3(0.0f, eye, 0.0f);
            Velocity = glm::vec3(0.0f);
        }
        Feet = Pivot - glm::vec3(0.0f, eye, 0.0f);
        UpdateBodyAndView(dt, wish, aimKey, jumped, wasGrounded);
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
    m_FallSpeed = std::max(0.0f, -Velocity.y); // before the floor takes it: how hard a landing this frame is
    if ((Grounded && Velocity.y < 0.0f) || ((flags & PhysicsWorld::CC_UP) && Velocity.y > 0.0f)) Velocity.y = 0.0f;
    const float platformYaw = PhysicsWorld::PlatformYawDelta();
    Cam.Yaw += platformYaw;
    FacingYaw = WrapDegrees(FacingYaw + platformYaw);
    // A step up or down: the eye eases over it (a critically damped spring, ~0.15 s) rather than jumping with the feet.
    {
        const float w = 20.0f;
        const float x = std::clamp(StepEase - stepDelta, -0.4f, 0.4f), v = StepEaseRate;
        const float e = std::exp(-w * dt), k = (v + w * x) * dt;
        StepEase = (x + k) * e;
        StepEaseRate = (v - w * k) * e;
        if (std::abs(StepEase) < 1e-4f && std::abs(StepEaseRate) < 1e-3f) StepEase = StepEaseRate = 0.0f;
    }
    Feet = CharacterFeet();
    Pivot = Feet + glm::vec3(0.0f, eye + StepEase, 0.0f);
    if (Pivot.y < KillY) {
        SetCharacterFeet(RespawnFeet);
        Feet = RespawnFeet;
        Pivot = RespawnFeet + glm::vec3(0.0f, eye, 0.0f);
        Velocity = glm::vec3(0.0f);
        StepEase = StepEaseRate = 0.0f;
        View.Snap();
    }
    UpdateBodyAndView(dt, wish, aimKey, jumped, wasGrounded);
}

void Player::UpdateBodyAndView(float dt, const glm::vec3& wish, bool aimKey, bool jumped, bool wasGrounded) {
    Aiming = aimKey;
    // The facing. Aim (and first person, where the rig is the camera's) locks it to the camera's yaw; relaxed, it turns
    // toward the way the input walks (camera-relative) and stays put when the input lets go. An authored clip moving the
    // body turns it instead; with HoldIdleFacing a still body held to the camera waits for its turn in place.
    const bool moving = glm::dot(wish, wish) > 0.01f;
    if (BodyMotion.Active) {
        FacingYaw = WrapDegrees(FacingYaw + BodyMotion.YawRate * dt);
    } else if (aimKey || HoldAim || View.ShowFirstPersonRig()) {
        if (!(HoldIdleFacing && !moving)) FacingYaw = StepFacingYaw(FacingYaw, Cam.Yaw, dt, AimFacingTurnTime, AimFacingTurnRate);
    } else if (moving) {
        FacingYaw = StepFacingYaw(FacingYaw, glm::degrees(std::atan2(wish.z, wish.x)), dt, FacingTurnTime, FacingTurnRate);
    } else {
        FacingYaw = WrapDegrees(FacingYaw);
    }
    if (View.ShowFirstPersonRig()) {
        const float twist = WrapDegrees(Cam.Yaw - FacingYaw);
        if (std::abs(twist) > FirstPersonMaxTwist) FacingYaw = WrapDegrees(Cam.Yaw - std::copysign(FirstPersonMaxTwist, twist));
    }
    FacingError = (aimKey || HoldAim || View.ShowFirstPersonRig()) ? WrapDegrees(Cam.Yaw - FacingYaw) : 0.0f;
    BodyMotion = ClipMotion{}; // one frame's

    // Third person, not aiming: running with the mouse left alone, the view swings round behind the move (auto-follow).
    if (View.WantsThirdPerson() && !View.ShowFirstPersonRig() && !aimKey && !HoldAim) {
        const glm::vec2 v(Velocity.x, Velocity.z);
        if (glm::length(v) > 1e-3f)
            Cam.Yaw = PlayerCameraRig::AutoFollowYaw(View.Config, Cam.Yaw, glm::degrees(std::atan2(v.y, v.x)), glm::length(v), SinceLook, dt);
    }

    // The camera: the rig on the pivot.
    PhysicsCameraProbe probe;
    PlayerCameraFrame frame;
    frame.Pivot = Pivot;
    frame.HeadEye = HeadEyeOffset;
    frame.Yaw = Cam.Yaw;
    frame.Pitch = Cam.Pitch;
    frame.BaseFov = BaseFov;
    frame.Aim = aimKey;
    frame.Dt = dt;
    frame.Probe = PhysicsWorld::IsActive() ? &probe : nullptr;
    View.Update(frame);
    Cam.Position = View.Position();
    Cam.Fov = View.Fov();

    // What the body is doing, for the animation system.
    PlayerAnimParams& a = m_Anim;
    const glm::vec2 v(Velocity.x, Velocity.z);
    a.Speed = glm::length(v);
    a.MoveDirection = a.Speed > 0.05f ? WrapDegrees(glm::degrees(std::atan2(v.y, v.x)) - FacingYaw) : 0.0f;
    a.Stance = aimKey ? PlayerStance::Aim : PlayerStance::Relaxed;
    a.Posture = Crouched ? PlayerPosture::Crouch : PlayerPosture::Stand;
    a.FacingYaw = FacingYaw;
    a.AimYaw = WrapDegrees(Cam.Yaw - FacingYaw);
    a.AimPitch = Cam.Pitch;
    a.Grounded = Grounded;
    a.Jumped = jumped;
    a.Landed = Grounded && !wasGrounded && !jumped;
    a.LandSpeed = a.Landed ? m_FallSpeed : 0.0f;
}

glm::vec3 PlayerApproachVelocity(const glm::vec3& current, const glm::vec3& target, float dt, float accelTime, float decelTime) {
    // Speeding up toward the target uses the acceleration time; slowing down (letting go, or turning
    // to a slower move) the deceleration time.
    const float t = glm::length(target) >= glm::length(current) ? accelTime : decelTime;
    if (!(t > 0.0f) || !(dt > 0.0f)) return target;
    const glm::vec3 next = current + (target - current) * (1.0f - std::exp(-dt / t));
    return glm::length(target - next) < kPlayerArriveSnap ? target : next; // arrive, rather than creep for ever
}

glm::vec3 PlayerApproachVelocity(const glm::vec3& current, const glm::vec3& target, float dt, float accelTime, float decelTime,
                                 const PlayerAccelLimits& limits) {
    const glm::vec3 next = PlayerApproachVelocity(current, target, dt, accelTime, decelTime);
    if (!limits.Any() || !(dt > 0.0f)) return next;
    const float cs = glm::length(current), ts = glm::length(target);
    // The frame: along the way it moves (from standing, the way it is asked to go) and across it.
    const glm::vec3 along = cs > 1e-3f ? current / cs : ts > 1e-3f ? target / ts : glm::vec3(0.0f);
    if (glm::dot(along, along) < 0.5f) return next;
    const glm::vec3 dv = next - current;
    float lon = glm::dot(dv, along);
    glm::vec3 lat = dv - along * lon;
    if (lon > 0.0f) {
        if (limits.Accel > 0.0f) lon = std::min(lon, limits.Accel * dt);
    } else {
        // Letting go brakes; the input pointing back the other way is a plant, as hard as a cut.
        const float back = ts > 1e-3f ? std::clamp(-glm::dot(target / ts, along), 0.0f, 1.0f) : 0.0f;
        float cap = limits.Brake;
        if (limits.Cut > 0.0f && back > 0.0f) cap = cap > 0.0f ? glm::mix(cap, std::max(cap, limits.Cut), back) : limits.Cut;
        if (cap > 0.0f) lon = std::max(lon, -cap * dt);
    }
    // Across: a cut once it moves; from (near) standing it is the start's push, not a cut.
    float latCap = limits.Cut;
    if (limits.Accel > 0.0f) latCap = latCap > 0.0f ? glm::mix(limits.Accel, latCap, std::clamp(cs, 0.0f, 1.0f)) : 0.0f;
    if (latCap > 0.0f) {
        const float l = glm::length(lat);
        if (l > latCap * dt) lat *= latCap * dt / l;
    }
    const glm::vec3 out = current + along * lon + lat;
    return glm::length(target - out) < kPlayerArriveSnap ? target : out;
}

float PlayerBrakeDistance(float speed, float decelTime, float maxBrake) {
    if (!(speed > 0.0f) || !(decelTime > 0.0f)) return 0.0f;
    if (!(maxBrake > 0.0f) || speed <= maxBrake * decelTime) return speed * decelTime;
    const float vc = maxBrake * decelTime; // where the exponential's own brake falls under the cap
    return (speed * speed - vc * vc) / (2.0f * maxBrake) + vc * decelTime;
}

float Player::StopDistance() const {
    if (!Grounded || WishSpeed >= 0.1f) return 0.0f;
    return PlayerBrakeDistance(glm::length(glm::vec2(Velocity.x, Velocity.z)), std::max(0.0f, GroundDecelTime), GroundMaxBrake);
}
