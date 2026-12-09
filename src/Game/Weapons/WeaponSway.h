#pragma once
// The gun's own life in the hands, as before the purge: the sway and the breathing.
//   - Sway (the KINEMATION SwayModifier port): two springs on the gun, one driven by the player's look (it lags the
//     turn and settles), one by the movement keys (it leans into the walk). Each has a position and a rotation
//     spring per axis, in the character's frame (Unity's axes: x right, y up, z forward), smaller with the sights up.
//   - Breathing: a slow breath (a curve over one breath for the lift / side drift and the pitch) and two octaves of
//     noise on top so it never loops visibly; sprinting winds the player: bigger and faster, easing back after.
// A .sway file holds both, in the old .fpsanim's "sway" and "breath" blocks as they were. The result is a small
// offset of the gun in the camera's frame (-Z forward), applied about the hand's gun bone like the recoil kick, so the
// hands stay on the gun.
#include "Core/Curve.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <string>

struct WeaponSwaySpring {
    glm::vec3 Damping{0.4f}, Stiffness{0.8f}, Speed{7.0f}, Scale{1.0f}, Clamp{1.0f};
};
struct WeaponSwayLayer {
    WeaponSwaySpring Position, Rotation;
    float DampingFactor = 8.0f; // how fast the target eases (1/s)
    float AdsScale = 0.0f;      // of the input with the sights up
    float InputGain = 1.0f;     // the input's scale into the target (1: the old port's, where a 180 deg/s turn barely shows)
};
struct WeaponBreath {
    bool Enabled = true;
    float Period = 4.0f;           // s per breath
    Curve PositionX, PositionY, PositionZ; // metres over 0..1 of a breath (side, up, back)
    Curve Pitch;                   // degrees
    float HipScale = 1.0f, AdsScale = 0.35f;
    glm::vec3 DriftPosition{0.0004f, 0.0003f, 0.0f}; // metres
    glm::vec3 DriftRotation{0.10f, 0.14f, 0.18f};    // degrees (pitch, yaw, roll)
    float DriftFrequency = 0.3f;   // Hz
    float ExertionScale = 2.2f, ExertionRate = 1.7f, ExertionBuild = 4.0f, ExertionRecover = 5.0f;
};

struct WeaponSwayAsset {
    bool SwayEnabled = true;
    WeaponSwayLayer Aim, Move;
    float AdsCurveScale = 1.0f, AdsCurveSmoothing = 10.0f; // (the additive-bone curve: kept for the file, unused)
    WeaponBreath Breath;

    static bool FromJsonString(const std::string& text, WeaponSwayAsset& out, std::string* error = nullptr);
    static bool LoadFile(const std::string& path, WeaponSwayAsset& out, std::string* error = nullptr);
};

// One float through the old spring (KSpringMath's FloatSpringInterp).
struct WeaponSwaySpringState {
    float Velocity = 0.0f, Error = 0.0f;
};
float WeaponSwaySpringInterp(float current, float target, float speed, float damping, float stiffness, float scale,
                             WeaponSwaySpringState& state, float dt);
// Smooth value noise in -1..1 (the old breath drift's).
float WeaponSwayNoise(double x, unsigned channel);

class WeaponSway {
public:
    void Reset() { *this = WeaponSway{}; }
    // move: the movement keys (right, forward; length up to 1). look: the player's own turn this frame (degrees:
    // pitch, yaw). aim: 0 hip .. 1 sights. winded: sprinting this frame.
    void Update(const WeaponSwayAsset& a, const glm::vec2& move, const glm::vec2& look, float aim, bool sprinting, float dt);

    // The gun's offset in the camera's frame (metres, -Z forward) and its turn there.
    const glm::vec3& Position() const { return m_Position; }
    const glm::quat& Rotation() const { return m_Rotation; }
    float Exertion() const { return m_Exertion; }
    float BreathPhase() const { return m_BreathPhase; }

private:
    glm::vec3 m_MovePositionTarget{0.0f}, m_MoveRotationTarget{0.0f};
    glm::vec3 m_MovePosition{0.0f}, m_MoveRotation{0.0f}, m_AimPosition{0.0f}, m_AimRotation{0.0f};
    glm::vec2 m_AimTarget{0.0f};
    WeaponSwaySpringState m_MovePosState[3], m_MoveRotState[3], m_AimPosState[3], m_AimRotState[3];
    float m_Exertion = 0.0f, m_BreathPhase = 0.0f;
    double m_DriftTime = 0.0;
    glm::vec3 m_Position{0.0f};
    glm::quat m_Rotation{1.0f, 0.0f, 0.0f, 0.0f};
};
