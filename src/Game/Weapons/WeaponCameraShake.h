#pragma once
// Gun feel: the per-shot camera shake (the pre-purge CameraEffects shake, restored for the new weapons). Each round
// starts a short shake: signed pitch / yaw / roll (degrees) and right / up / back (metres) curves over the shot's
// normalized time, each axis scaled by a random pick between its min and max, less with the sights up. The live shots
// sum; the sum is an offset on the render camera for that frame only (it never moves the player's aim).

#include "Curve.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <random>
#include <string>
#include <vector>

class Camera;

struct CameraEffectPose {
    glm::vec3 Position{0.0f}; // camera-local metres: right, up, back
    glm::quat Rotation{1.0f, 0.0f, 0.0f, 0.0f};
};

// The effect on a camera: its pitch, yaw and roll and its position, as they come out. Returns what changed, so it can
// be taken off again before the next update (CameraEffectApplied::Remove).
struct CameraEffectApplied {
    glm::vec3 Position{0.0f};
    float Pitch = 0.0f, Yaw = 0.0f, Roll = 0.0f;
    bool On = false;
    void Remove(Camera& camera);
};
CameraEffectApplied ApplyCameraEffect(Camera& camera, const CameraEffectPose& effect);

struct CameraShakeAsset {
    float Duration = 0.18f, AdsScale = 0.55f;
    glm::vec3 RotationScalarMin{1.0f}, RotationScalarMax{1.0f}; // X pitch, Y yaw, Z roll
    glm::vec3 LocationScalarMin{1.0f}, LocationScalarMax{1.0f}; // X right, Y up, Z back
    // Signed offsets over normalized shot time 0..1 (zero at both ends), scaled per axis per shot.
    Curve Rotation[3] = {Curve::Line(0, 0, 1, 0), Curve::Line(0, 0, 1, 0), Curve::Line(0, 0, 1, 0)}; // degrees
    Curve Position[3] = {Curve::Line(0, 0, 1, 0), Curve::Line(0, 0, 1, 0), Curve::Line(0, 0, 1, 0)}; // metres
    // The .camerashake file (version 2). On failure `out` is unchanged and `error` says why.
    static bool FromJsonString(const std::string& text, CameraShakeAsset& out, std::string* error = nullptr);
    static bool LoadFile(const std::string& path, CameraShakeAsset& out, std::string* error = nullptr);
};

class CameraShakeState {
public:
    explicit CameraShakeState(unsigned seed = 0x5ac3u) : m_Rng(seed) {}
    void Reset() { m_Shots.clear(); }
    // A round: `asset` must outlive the shot (the weapon's own). `scale` multiplies it (third person's share).
    void Trigger(const CameraShakeAsset& asset, bool ads, float scale = 1.0f);
    CameraEffectPose Update(float dt);
    int Live() const { return (int)m_Shots.size(); }

private:
    struct Shot {
        const CameraShakeAsset* Asset = nullptr;
        float Age = 0.0f;
        glm::vec3 RotationScale{1.0f}, LocationScale{1.0f};
    };
    std::vector<Shot> m_Shots; // at most kMaxShots, reused (no allocation once grown)
    std::mt19937 m_Rng;
    static constexpr size_t kMaxShots = 32;
};
