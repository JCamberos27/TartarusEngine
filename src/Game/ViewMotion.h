#pragma once

// The first-person view's own motion, made from what the body and the gun are doing (no authored camera keys):
//
//   action     - the view follows the gun through an action (a reload, the pump, a melee, an inspect): a share of the
//                gun's turn and a look toward where it goes, through a lightly underdamped spring, so a hard stop (a
//                magazine seated, the pump racked, a melee's hit) carries on a little and settles.
//   locomotion - the body's movement: a lean into a strafe, a nod as the body speeds up or slows down, a roll onto
//                each planted foot in step with the stride, and a dip on landing from a fall.
//
// Both are additive camera poses (Weapons/WeaponCameraShake.h's CameraEffectPose) for the frame they are made in.
// The locomotion is put on the camera before the gun is hung from it (the gun moves with the head); the action after
// (the gun stays where its clip has it and the view turns toward it).

#include "Weapons/WeaponCameraShake.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

struct ViewMotionTuning {
    // Action: the share of the gun's own turn the view takes, the look toward the gun's move (degrees of view per
    // degree the gun's move subtends from the eye, at Depth m), the spring (Hz, damping ratio), and each axis's cap
    // (degrees: pitch, yaw, roll).
    float ActionTurnShare = 0.05f;
    float ActionLookShare = 0.10f;
    float ActionDepth = 0.45f;
    float ActionFrequency = 5.0f;
    float ActionDamping = 0.7f;
    float ActionRelease = 0.18f; // s: an action cut off (its end, a fire, a switch) lets go of its last pose this slowly
    glm::vec3 ActionMax{3.5f, 3.0f, 2.5f};
    float ActionAimScale = 0.35f; // with the sights up (an aimable action: the pump in the sights)

    // Locomotion. Strafe: roll (degrees) at RunSpeed sideways. Nod: pitch (degrees) per m/s^2 of the body's forward
    // acceleration, capped. Stride: the roll onto each planted foot (degrees, at WalkSpeed and at RunSpeed; 0 standing),
    // peaking StridePeak of a stride after each landing. Landing: dip (m) and nod (degrees) per m/s of fall, capped.
    float StrafeRoll = 1.2f;
    float NodPerAccel = 0.12f;
    float NodMax = 1.2f;
    float StrideRollWalk = 0.25f;
    float StrideRollRun = 0.55f;
    float StridePeak = 0.15f;
    float LandDipPerSpeed = 0.010f;
    float LandDipMax = 0.06f;
    float LandNodPerSpeed = 0.5f;
    float LandNodMax = 3.5f;
    float LandMinSpeed = 2.0f; // m/s of fall: below it no dip (a step down)
    float LandPulseTime = 0.035f; // s: the touchdown's push on the spring, rising then decaying (the dip starts from rest)
    float LandFrequency = 5.0f;   // the dip's spring: down over ~0.1 s, back over ~0.4
    float LandDamping = 0.8f;
    float LocoFrequency = 4.0f; // the lean and the nod's spring
    float LocoDamping = 0.8f;
    float LocoAimScale = 0.3f;
    float StrideFrequency = 6.0f; // the stride roll's spring (Hz, critically damped): a gait change or a stop never pops
    float WalkSpeed = 1.8f; // m/s
    float RunSpeed = 4.5f;  // m/s
};

struct ViewMotionLocomotion {
    float Dt = 0.0f;
    bool On = true;           // first person, the body's camera (off: everything eases back to rest)
    float Aim = 0.0f;         // 0 hip .. 1 sights
    glm::vec3 Velocity{0.0f}; // world, m/s
    glm::vec3 Forward{0.0f, 0.0f, -1.0f}; // the view's forward, flat
    bool Grounded = true;
    float StridePhase = -1.0f; // 0 right foot down, 0.5 left; -1: no stride
    float StrideRate = 0.0f;   // strides per second (the phase's rate)
};

struct ViewMotionAction {
    float Dt = 0.0f;
    bool On = true;
    float Aim = 0.0f;
    // The gun against the gun at rest, in the camera's frame (x right, y up, z back): its turn and its move (m), how
    // much of the action is showing (0: none, or a fire, which has its own recoil and shake; between, a blend from the
    // angle shown), and how much of it the view follows (a draw: half).
    glm::quat Turn{1.0f, 0.0f, 0.0f, 0.0f};
    glm::vec3 Move{0.0f};
    float Weight = 0.0f;
    float Share = 1.0f;
};

// A second-order spring on three values (critically damped at damping 1, overshooting a little below it).
struct ViewSpring3 {
    glm::vec3 Value{0.0f}, Velocity{0.0f};
    void Step(const glm::vec3& target, float frequency, float damping, float dt);
};

class ViewMotion {
public:
    ViewMotionTuning Tuning;

    void Reset();
    void UpdateLocomotion(const ViewMotionLocomotion& in);
    void UpdateAction(const ViewMotionAction& in);

    // This frame's poses (camera-local: x right, y up, z back).
    CameraEffectPose Locomotion() const;
    CameraEffectPose Action() const;

    // Meters (degrees: pitch, yaw, roll; metres).
    glm::vec3 ActionDegrees() const { return m_Action.Value; }
    glm::vec3 ActionTarget() const { return m_ActionTarget; }
    glm::vec3 LocomotionDegrees() const { return glm::vec3(m_Lean.Value.x - m_Land.Value.y, 0.0f, m_Lean.Value.z + m_Stride.Value.x); }
    float LandDip() const { return m_Land.Value.x; }

private:
    ViewSpring3 m_Action;
    glm::vec3 m_ActionTarget{0.0f};
    glm::vec3 m_ActionLeft{0.0f};   // the angle shown when a fade began (an action cut off, or one blending in): let go of
                                    // over ActionRelease, and blended from by the weight
    float m_ActionLastWeight = 0.0f;
    ViewSpring3 m_Lean;  // pitch (nod), 0, roll (strafe)
    ViewSpring3 m_Land;  // x: dip (m, down), y: pitch (degrees, down)
    glm::vec3 m_LandPulse{0.0f};          // the touchdown, decaying over LandPulseTime
    glm::vec3 m_LandPush{0.0f};           // the push on the spring: eased after m_LandPulse (rises from 0, then decays)
    float m_LandPeakPerUnit = 0.0f;       // the spring's peak for a unit push, at m_LandPeakKey's tuning
    glm::vec3 m_LandPeakKey{-1.0f};       // (LandFrequency, LandDamping, LandPulseTime) it was found at
    ViewSpring3 m_Stride; // x: the stride roll (degrees)
    float m_StrideLead = 0.0f; // the spring's lag at the stride's rate, as a share of a stride (led by it)
    glm::vec3 m_LastVelocity{0.0f};
    float m_Accel = 0.0f; // smoothed forward acceleration (m/s^2)
    bool m_HaveVelocity = false;
    bool m_WasGrounded = true;
    float m_FallSpeed = 0.0f;
};

// The pose from (pitch, yaw, roll) degrees about the camera's x, y, z (yaw, then pitch, then roll) and a move (m).
CameraEffectPose ViewMotionPose(const glm::vec3& degrees, const glm::vec3& move = glm::vec3(0.0f));
