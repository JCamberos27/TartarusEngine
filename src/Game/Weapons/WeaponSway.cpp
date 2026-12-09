#include "WeaponSway.h"

#include <glm/gtx/euler_angles.hpp>
#include <json.hpp>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <limits>
#include <sstream>
#include <stdexcept>

namespace {
using json = nlohmann::json;

float Alpha(float rate, float dt) { return std::clamp(1.0f - std::exp(-rate * dt), 0.0f, 1.0f); }
float Smooth01(float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}
// Unity's Quaternion.Euler (z, then x, then y) of degrees.
glm::quat Euler(const glm::vec3& v) {
    return glm::normalize(glm::quat_cast(glm::yawPitchRoll(glm::radians(v.y), glm::radians(v.x), glm::radians(v.z))));
}
// Unity's axes (+Z forward) to the camera's (-Z forward).
glm::vec3 Mirror(const glm::vec3& p) { return p * glm::vec3(1.0f, 1.0f, -1.0f); }
glm::quat Mirror(const glm::quat& q) { return glm::quat(q.w, -q.x, -q.y, q.z); }

glm::vec3 Spring(glm::vec3 current, glm::vec3 target, const WeaponSwaySpring& s, WeaponSwaySpringState* state, float dt) {
    for (int i = 0; i < 3; ++i) {
        const float limit = s.Clamp[i]; // Mathf.Clamp's order: a negative (or zero) clamp pins the target
        if (target[i] < -limit) target[i] = -limit;
        else if (target[i] > limit) target[i] = limit;
        current[i] = WeaponSwaySpringInterp(current[i], target[i], s.Speed[i], s.Damping[i], s.Stiffness[i], s.Scale[i], state[i], dt);
    }
    return current;
}

float Number(const json& o, const char* key, float fallback) {
    auto it = o.find(key);
    if (it == o.end()) return fallback;
    if (!it->is_number() || !std::isfinite(it->get<float>())) throw std::runtime_error(std::string(key) + " must be a number");
    return it->get<float>();
}
glm::vec3 Vector(const json& o, const char* key, const glm::vec3& fallback) {
    auto it = o.find(key);
    if (it == o.end()) return fallback;
    if (!it->is_array() || it->size() != 3) throw std::runtime_error(std::string(key) + " must be [x, y, z]");
    glm::vec3 v;
    for (int i = 0; i < 3; ++i) {
        if (!(*it)[i].is_number() || !std::isfinite((*it)[i].get<float>())) throw std::runtime_error(std::string(key) + " must be [x, y, z]");
        v[i] = (*it)[i].get<float>();
    }
    return v;
}
bool Flag(const json& o, const char* key, bool fallback) {
    auto it = o.find(key);
    if (it == o.end()) return fallback;
    if (!it->is_boolean()) throw std::runtime_error(std::string(key) + " must be true or false");
    return it->get<bool>();
}
Curve CurveOf(const json& o, const char* key) {
    Curve c;
    auto it = o.find(key);
    if (it == o.end()) return c;
    if (!Curve::FromJson(*it, c)) throw std::runtime_error(std::string(key) + " must be a curve: [[time, value, in, out], ...]");
    return c;
}
WeaponSwaySpring SpringOf(const json& o, const char* key, const WeaponSwaySpring& fallback) {
    auto it = o.find(key);
    if (it == o.end()) return fallback;
    if (!it->is_object()) throw std::runtime_error(std::string(key) + " must be an object");
    WeaponSwaySpring s;
    s.Damping = Vector(*it, "damping", fallback.Damping);
    s.Stiffness = Vector(*it, "stiffness", fallback.Stiffness);
    s.Speed = Vector(*it, "speed", fallback.Speed);
    s.Scale = Vector(*it, "scale", fallback.Scale);
    s.Clamp = Vector(*it, "clamp", fallback.Clamp);
    if (glm::any(glm::lessThan(s.Stiffness, glm::vec3(0.0f))) || glm::any(glm::lessThan(s.Speed, glm::vec3(0.0f))))
        throw std::runtime_error(std::string(key) + ": stiffness and speed must not be negative");
    return s;
}
WeaponSwayLayer LayerOf(const json& o, const char* key) {
    WeaponSwayLayer l;
    auto it = o.find(key);
    if (it == o.end()) return l;
    if (!it->is_object()) throw std::runtime_error(std::string(key) + " must be an object");
    l.Position = SpringOf(*it, "position", l.Position);
    l.Rotation = SpringOf(*it, "rotation", l.Rotation);
    l.DampingFactor = Number(*it, "dampingFactor", l.DampingFactor);
    l.AdsScale = Number(*it, "adsScale", l.AdsScale);
    if (!(l.AdsScale >= 0.0f && l.AdsScale <= 1.0f)) throw std::runtime_error(std::string(key) + ".adsScale must be 0..1");
    if (l.DampingFactor < 0.0f) throw std::runtime_error(std::string(key) + ".dampingFactor must not be negative");
    l.InputGain = Number(*it, "inputGain", l.InputGain);
    if (!(l.InputGain >= 0.0f && l.InputGain <= 20.0f)) throw std::runtime_error(std::string(key) + ".inputGain must be 0..20");
    return l;
}
} // namespace

float WeaponSwaySpringInterp(float current, float target, float speed, float criticalDamping, float stiffness, float scale,
                             WeaponSwaySpringState& state, float dt) {
    const float interpSpeed = std::min(dt * speed, 1.0f);
    if (std::abs(interpSpeed) < 1e-6f) return current;
    const float damping = 2.0f * std::sqrt(stiffness) * criticalDamping;
    const float error = target * scale - current;
    const float errorDeriv = error - state.Error;
    state.Velocity += error * stiffness * interpSpeed + errorDeriv * damping;
    state.Error = error;
    return current + state.Velocity * interpSpeed;
}

float WeaponSwayNoise(double x, unsigned channel) {
    auto lattice = [channel](long long i) {
        unsigned h = (unsigned)i * 374761393u + channel * 668265263u;
        h = (h ^ (h >> 13)) * 1274126177u;
        h ^= h >> 16;
        return (float)(h & 0xffffu) / 32767.5f - 1.0f;
    };
    const double f = std::floor(x);
    const float t = (float)(x - f);
    const float e = t * t * t * (t * (t * 6.0f - 15.0f) + 10.0f);
    const long long i = (long long)f;
    return lattice(i) + (lattice(i + 1) - lattice(i)) * e;
}

bool WeaponSwayAsset::FromJsonString(const std::string& text, WeaponSwayAsset& out, std::string* error) {
    const json j = json::parse(text, nullptr, false);
    try {
        if (!j.is_object()) throw std::runtime_error("not a JSON object");
        if (j.value("version", 0) != 1) throw std::runtime_error("version must be 1");
        WeaponSwayAsset a;
        if (auto s = j.find("sway"); s != j.end()) {
            if (!s->is_object()) throw std::runtime_error("sway must be an object");
            a.SwayEnabled = Flag(*s, "enabled", true);
            a.Aim = LayerOf(*s, "aimingSway");
            a.Move = LayerOf(*s, "movementSway");
            a.AdsCurveScale = Number(*s, "adsCurveScale", a.AdsCurveScale);
            a.AdsCurveSmoothing = Number(*s, "adsCurveSmoothing", a.AdsCurveSmoothing);
        } else {
            a.SwayEnabled = false;
        }
        WeaponBreath& b = a.Breath;
        if (auto br = j.find("breath"); br != j.end()) {
            if (!br->is_object()) throw std::runtime_error("breath must be an object");
            b.Enabled = Flag(*br, "enabled", true);
            b.Period = Number(*br, "period", b.Period);
            b.Pitch = CurveOf(*br, "pitch");
            if (auto p = br->find("position"); p != br->end()) {
                if (!p->is_object()) throw std::runtime_error("breath.position must be {x, y, z} curves");
                b.PositionX = CurveOf(*p, "x");
                b.PositionY = CurveOf(*p, "y");
                b.PositionZ = CurveOf(*p, "z");
            }
            b.HipScale = Number(*br, "hipScale", b.HipScale);
            b.AdsScale = Number(*br, "adsScale", b.AdsScale);
            b.DriftPosition = Vector(*br, "driftPosition", b.DriftPosition);
            b.DriftRotation = Vector(*br, "driftRotation", b.DriftRotation);
            b.DriftFrequency = Number(*br, "driftFrequency", b.DriftFrequency);
            b.ExertionScale = Number(*br, "exertionScale", b.ExertionScale);
            b.ExertionRate = Number(*br, "exertionRate", b.ExertionRate);
            b.ExertionBuild = Number(*br, "exertionBuild", b.ExertionBuild);
            b.ExertionRecover = Number(*br, "exertionRecover", b.ExertionRecover);
            if (!(b.Period >= 0.05f)) throw std::runtime_error("breath.period must be at least 0.05 s");
            if (b.HipScale < 0.0f || b.AdsScale < 0.0f || b.DriftFrequency < 0.0f || b.ExertionScale < 0.0f || b.ExertionRate < 0.0f ||
                b.ExertionBuild < 0.0f || b.ExertionRecover < 0.0f)
                throw std::runtime_error("breath: scales, rates and times must not be negative");
        } else {
            b.Enabled = false;
        }
        out = std::move(a);
        if (error) error->clear();
        return true;
    } catch (const std::exception& e) {
        if (error) *error = std::string("sway: ") + e.what();
        return false;
    }
}

bool WeaponSwayAsset::LoadFile(const std::string& path, WeaponSwayAsset& out, std::string* error) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        if (error) *error = "sway: cannot open " + path;
        return false;
    }
    std::stringstream ss;
    ss << in.rdbuf();
    return FromJsonString(ss.str(), out, error);
}

void WeaponSway::Update(const WeaponSwayAsset& a, const glm::vec2& move, const glm::vec2& look, float aim, bool sprinting, float dt) {
    if (!(dt > 0.0f)) return;
    aim = std::clamp(aim, 0.0f, 1.0f);
    glm::vec3 swayPos(0.0f);
    glm::quat swayRot(1.0f, 0.0f, 0.0f, 0.0f);
    if (a.SwayEnabled) {
        // The movement layer: the keys (right, forward) lean the gun, eased, then each axis through its spring.
        const WeaponSwayLayer& m = a.Move;
        const float moveScale = (1.0f + (m.AdsScale - 1.0f) * aim) * m.InputGain;
        const glm::vec3 moveRot = glm::vec3(move.y, move.x, move.x) * moveScale;
        const glm::vec3 movePos = glm::vec3(move.x, move.y, move.y) * moveScale / 100.0f;
        const float alpha = Alpha(m.DampingFactor, dt);
        m_MovePositionTarget = glm::mix(m_MovePositionTarget, movePos, alpha);
        m_MoveRotationTarget = glm::mix(m_MoveRotationTarget, moveRot, alpha);
        m_MovePosition = Spring(m_MovePosition, m_MovePositionTarget, m.Position, m_MovePosState, dt);
        m_MoveRotation = Spring(m_MoveRotation, m_MoveRotationTarget, m.Rotation, m_MoveRotState, dt);
        // The look layer: the turn (yaw, pitch; a hundredth of a degree a unit) builds a target that bleeds away.
        const WeaponSwayLayer& l = a.Aim;
        m_AimTarget += glm::vec2(look.y, look.x) * 0.01f * l.InputGain;
        m_AimTarget = glm::mix(m_AimTarget, glm::vec2(0.0f), Alpha(l.DampingFactor, dt));
        const float aimScale = 1.0f + (l.AdsScale - 1.0f) * aim;
        const glm::vec3 aimPos = glm::vec3(m_AimTarget, 0.0f) * aimScale / 100.0f;
        const glm::vec3 aimRot = glm::vec3(m_AimTarget.y, m_AimTarget.x, m_AimTarget.x) * aimScale;
        m_AimPosition = Spring(m_AimPosition, aimPos, l.Position, m_AimPosState, dt);
        m_AimRotation = Spring(m_AimRotation, aimRot, l.Rotation, m_AimRotState, dt);
        // Movement, then look, in the character's frame (Unity's), into the camera's.
        swayPos = Mirror(m_MovePosition + m_AimPosition);
        swayRot = Mirror(Euler(m_AimRotation) * Euler(m_MoveRotation));
    }

    // Breathing: the breath and the drift, calmer with the sights up, bigger and faster winded.
    const WeaponBreath& br = a.Breath;
    m_Exertion = sprinting ? std::min(1.0f, m_Exertion + (br.ExertionBuild > 0.0f ? dt / br.ExertionBuild : 1.0f))
                           : std::max(0.0f, m_Exertion - (br.ExertionRecover > 0.0f ? dt / br.ExertionRecover : 1.0f));
    const float winded = Smooth01(m_Exertion);
    const float rate = 1.0f + (std::max(br.ExertionRate, 0.0f) - 1.0f) * winded;
    m_BreathPhase = std::fmod(m_BreathPhase + dt * rate / std::max(br.Period, 0.05f), 1.0f);
    m_DriftTime += (double)(dt * rate * std::max(br.DriftFrequency, 0.0f)); // never wrapped: a wrap would jump the noise
    glm::vec3 breathPos(0.0f), breathRot(0.0f);
    if (br.Enabled) {
        const float scale = (br.HipScale + (br.AdsScale - br.HipScale) * aim) * (1.0f + (std::max(br.ExertionScale, 0.0f) - 1.0f) * winded);
        breathPos = glm::vec3(br.PositionX.Evaluate(m_BreathPhase), br.PositionY.Evaluate(m_BreathPhase), br.PositionZ.Evaluate(m_BreathPhase)) * scale;
        breathRot.x = br.Pitch.Evaluate(m_BreathPhase) * scale;
        auto drift = [&](unsigned ch) { return 0.75f * WeaponSwayNoise(m_DriftTime, ch) + 0.25f * WeaponSwayNoise(m_DriftTime * 2.7, ch + 17u); };
        breathPos += glm::vec3(drift(11u), drift(12u), drift(13u)) * br.DriftPosition * scale;
        breathRot += glm::vec3(drift(14u), drift(15u), drift(16u)) * br.DriftRotation * scale;
    }
    // (pitch, yaw, roll) degrees about the camera's x, y, z.
    const glm::quat breathQ = glm::angleAxis(glm::radians(breathRot.y), glm::vec3(0.0f, 1.0f, 0.0f)) *
                              glm::angleAxis(glm::radians(breathRot.x), glm::vec3(1.0f, 0.0f, 0.0f)) *
                              glm::angleAxis(glm::radians(breathRot.z), glm::vec3(0.0f, 0.0f, 1.0f));
    m_Position = swayPos + breathPos;
    m_Rotation = glm::normalize(breathQ * swayRot);
}
