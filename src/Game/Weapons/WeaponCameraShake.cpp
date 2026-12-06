#include "WeaponCameraShake.h"

#include "Camera.h"

#include <json.hpp>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <utility>

namespace {
bool Fail(std::string* error, const std::string& why) {
    if (error) *error = why;
    return false;
}
bool ValidCameraCurve(const Curve& curve) {
    return (curve.Empty() || (curve.StartTime() >= 0 && curve.EndTime() <= 1)) && std::abs(curve.Evaluate(0)) <= 1e-5f &&
           std::abs(curve.Evaluate(1)) <= 1e-5f;
}
} // namespace

void CameraEffectApplied::Remove(Camera& camera) {
    if (!On) return;
    camera.Position -= Position;
    camera.Pitch = std::clamp(camera.Pitch - Pitch, -89.0f, 89.0f);
    camera.Yaw -= Yaw;
    camera.Roll -= Roll;
    *this = CameraEffectApplied{};
}

CameraEffectApplied ApplyCameraEffect(Camera& camera, const CameraEffectPose& effect) {
    CameraEffectApplied applied;
    const float pitch = camera.Pitch, yaw = camera.Yaw, roll = camera.Roll;
    const glm::vec3 position = camera.Position;
    const glm::mat3 basis(camera.Right(), camera.Up(), -camera.Front());
    camera.Position += basis * effect.Position;
    const glm::mat3 posed = basis * glm::mat3_cast(effect.Rotation);
    const glm::vec3 forward = -posed[2];
    camera.Pitch = std::clamp(glm::degrees(std::asin(std::clamp(forward.y, -1.0f, 1.0f))), -89.0f, 89.0f);
    camera.Yaw += std::remainder(glm::degrees(std::atan2(forward.z, forward.x)) - camera.Yaw, 360.0f);
    const glm::vec3 right = glm::normalize(glm::cross(camera.Front(), glm::vec3(0, 1, 0)));
    const glm::vec3 up = glm::normalize(glm::cross(right, camera.Front()));
    camera.Roll = glm::degrees(std::atan2(glm::dot(posed[0], up), glm::dot(posed[0], right))); // the basis carried any roll already
    applied.Position = camera.Position - position;
    applied.Pitch = camera.Pitch - pitch;
    applied.Yaw = camera.Yaw - yaw;
    applied.Roll = camera.Roll - roll;
    applied.On = true;
    return applied;
}

bool CameraShakeAsset::FromJsonString(const std::string& text, CameraShakeAsset& out, std::string* error) {
    const nlohmann::json j = nlohmann::json::parse(text, nullptr, false);
    if (j.is_discarded() || !j.is_object()) return Fail(error, "camera shake must be a JSON object");
    if (j.value("version", 2) != 2) return Fail(error, "unsupported camera shake version");
    CameraShakeAsset s;
    const auto number = [&](const char* key, float& v, float lo, float hi) {
        if (j.contains(key)) {
            if (!j.at(key).is_number()) return false;
            v = j.at(key).get<float>();
        }
        return std::isfinite(v) && v >= lo && v <= hi;
    };
    if (!number("duration", s.Duration, 0.001f, 10.0f) || !number("adsScale", s.AdsScale, 0.0f, 2.0f))
        return Fail(error, "invalid camera shake duration or ADS scale");
    const auto vector = [&](const char* key, glm::vec3& v) {
        if (!j.contains(key)) return true;
        const auto& a = j.at(key);
        if (!a.is_array() || a.size() != 3) return false;
        for (int i = 0; i < 3; ++i) {
            if (!a[i].is_number()) return false;
            v[i] = a[i].get<float>();
            if (!std::isfinite(v[i])) return false;
        }
        return true;
    };
    if (!vector("rotationScalarMin", s.RotationScalarMin) || !vector("rotationScalarMax", s.RotationScalarMax) ||
        !vector("locationScalarMin", s.LocationScalarMin) || !vector("locationScalarMax", s.LocationScalarMax))
        return Fail(error, "camera shake scalar ranges need three finite components");
    for (int i = 0; i < 3; ++i)
        if (s.RotationScalarMin[i] > s.RotationScalarMax[i] || s.LocationScalarMin[i] > s.LocationScalarMax[i])
            return Fail(error, "camera shake scalar min must be <= max on every axis");
    for (auto [key, dst] : {std::pair{"rotationCurves", s.Rotation}, std::pair{"positionCurves", s.Position}}) {
        if (!j.contains(key)) continue;
        const auto& channels = j.at(key);
        if (!channels.is_array() || channels.size() != 3) return Fail(error, std::string(key) + " needs three curves");
        for (int i = 0; i < 3; ++i)
            if (!Curve::FromJson(channels[i], dst[i]) || !ValidCameraCurve(dst[i]))
                return Fail(error, std::string(key) + " curves must start and end at zero within 0..1");
    }
    out = std::move(s);
    if (error) error->clear();
    return true;
}

bool CameraShakeAsset::LoadFile(const std::string& path, CameraShakeAsset& out, std::string* error) {
    std::ifstream in(std::filesystem::u8path(path), std::ios::binary);
    if (!in) return Fail(error, "can't open '" + path + "'");
    return FromJsonString(std::string(std::istreambuf_iterator<char>(in), {}), out, error);
}

void CameraShakeState::Trigger(const CameraShakeAsset& asset, bool ads, float scale) {
    if (m_Shots.size() >= kMaxShots) m_Shots.erase(m_Shots.begin());
    const auto sample = [&](float a, float b) {
        const float lo = std::min(a, b), hi = std::max(a, b);
        return lo == hi ? lo : std::uniform_real_distribution<float>(lo, hi)(m_Rng);
    };
    glm::vec3 rotationScale, locationScale;
    for (int i = 0; i < 3; ++i) {
        rotationScale[i] = sample(asset.RotationScalarMin[i], asset.RotationScalarMax[i]);
        locationScale[i] = sample(asset.LocationScalarMin[i], asset.LocationScalarMax[i]);
    }
    const float s = (ads ? asset.AdsScale : 1.0f) * scale;
    m_Shots.push_back({&asset, 0.0f, rotationScale * s, locationScale * s});
}

CameraEffectPose CameraShakeState::Update(float dt) {
    CameraEffectPose out;
    glm::vec3 angles(0.0f);
    for (Shot& shot : m_Shots) {
        shot.Age += std::max(dt, 0.0f);
        if (shot.Age >= shot.Asset->Duration) continue;
        const float t = shot.Age / shot.Asset->Duration;
        for (int i = 0; i < 3; ++i) {
            angles[i] += shot.Asset->Rotation[i].Evaluate(t) * shot.RotationScale[i];
            out.Position[i] += shot.Asset->Position[i].Evaluate(t) * shot.LocationScale[i];
        }
    }
    m_Shots.erase(std::remove_if(m_Shots.begin(), m_Shots.end(), [](const Shot& s) { return s.Age >= s.Asset->Duration; }),
                  m_Shots.end());
    // Camera roll is positive about its forward (-Z), opposite the local quaternion's Z.
    out.Rotation = glm::normalize(glm::angleAxis(glm::radians(angles.y), glm::vec3(0, 1, 0)) *
                                  glm::angleAxis(glm::radians(angles.x), glm::vec3(1, 0, 0)) *
                                  glm::angleAxis(glm::radians(-angles.z), glm::vec3(0, 0, 1)));
    return out;
}
