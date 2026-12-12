#include "MuzzleFx.h"

#include "Renderer/Resources/AssetLibrary.h"
#include "Components.h"
#include "Core/Paths.h"
#include "Log.h"
#include "Renderer/FxSpriteRenderer.h"
#include "Renderer/Texture.h"
#include "World.h"

#include <glm/gtc/quaternion.hpp>
#include <json.hpp>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>

namespace {
bool Fail(std::string* error, const std::string& why) {
    if (error) *error = why;
    return false;
}

// A unit direction within `spread` (radians) of `axis`, uniform over the cap.
glm::vec3 InCone(std::mt19937& rng, const glm::vec3& axis, float spread) {
    std::uniform_real_distribution<float> u(0.0f, 1.0f);
    const float cosMax = std::cos(spread);
    const float z = 1.0f - u(rng) * (1.0f - cosMax);
    const float r = std::sqrt(std::max(0.0f, 1.0f - z * z));
    const float phi = 6.2831853f * u(rng);
    const glm::vec3 a = glm::normalize(axis);
    const glm::vec3 t = glm::normalize(std::fabs(a.y) < 0.9f ? glm::cross(a, glm::vec3(0, 1, 0)) : glm::cross(a, glm::vec3(1, 0, 0)));
    const glm::vec3 b = glm::cross(a, t);
    return a * z + (t * std::cos(phi) + b * std::sin(phi)) * r;
}
} // namespace

float MuzzleFxAsset::CurveAt(const std::vector<glm::vec2>& curve, float t) {
    if (curve.empty()) return 1.0f;
    if (t <= curve.front().x) return curve.front().y;
    for (size_t i = 1; i < curve.size(); ++i)
        if (t <= curve[i].x) {
            const float span = std::max(curve[i].x - curve[i - 1].x, 1e-6f);
            return glm::mix(curve[i - 1].y, curve[i].y, (t - curve[i - 1].x) / span);
        }
    return curve.back().y;
}

bool MuzzleFxAsset::FromJsonString(const std::string& text, MuzzleFxAsset& out, std::string* error) {
    const nlohmann::json j = nlohmann::json::parse(text, nullptr, false);
    if (j.is_discarded() || !j.is_object()) return Fail(error, "muzzle fx must be a JSON object");
    if (j.value("version", 1) != 1) return Fail(error, "unsupported muzzle fx version");
    MuzzleFxAsset a;
    std::string why;
    const auto number = [&](const nlohmann::json& o, const char* key, float& v, float lo, float hi) {
        if (!o.contains(key)) return true;
        if (!o.at(key).is_number()) { why = std::string(key) + " is not a number"; return false; }
        v = o.at(key).get<float>();
        if (!std::isfinite(v) || v < lo || v > hi) { why = std::string(key) + " is out of range"; return false; }
        return true;
    };
    const auto vec3 = [&](const nlohmann::json& o, const char* key, glm::vec3& v) {
        if (!o.contains(key)) return true;
        const auto& x = o.at(key);
        if (!x.is_array() || x.size() != 3) { why = std::string(key) + " must be [x, y, z]"; return false; }
        for (int i = 0; i < 3; ++i) {
            if (!x[i].is_number() || !std::isfinite(x[i].get<float>())) { why = std::string(key) + " must be numbers"; return false; }
            v[i] = x[i].get<float>();
        }
        return true;
    };
    if (j.contains("light")) {
        const auto& l = j.at("light");
        if (!l.is_object()) return Fail(error, "light must be an object");
        if (!number(l, "intensity", a.Flash.Intensity, 0.0f, 1000.0f) || !number(l, "range", a.Flash.Range, 0.01f, 100.0f) ||
            !number(l, "flashTime", a.Flash.FlashTime, 0.001f, 2.0f) || !number(l, "playerScale", a.Flash.PlayerScale, 0.0f, 4.0f) ||
            !vec3(l, "color", a.Flash.Color) || !vec3(l, "offset", a.Flash.Offset))
            return Fail(error, "light: " + why);
    }
    if (j.contains("bursts")) {
        if (!j.at("bursts").is_array()) return Fail(error, "bursts must be an array");
        for (const auto& o : j.at("bursts")) {
            if (!o.is_object()) return Fail(error, "a burst must be an object");
            Burst b;
            b.Name = o.value("name", std::string());
            const std::string look = o.value("look", std::string("flash"));
            if (look == "flash") b.Shade = Burst::Look::Flash;
            else if (look == "smoke") b.Shade = Burst::Look::Smoke;
            else return Fail(error, "burst '" + b.Name + "': look must be flash or smoke");
            b.Texture = o.value("texture", std::string());
            b.RedMask = o.value("redMask", true);
            b.Local = o.value("local", b.Shade == Burst::Look::Flash);
            const std::string from = o.value("from", std::string("bore"));
            if (from == "bore") b.Anchor = Burst::From::Bore;
            else if (from == "chamber") b.Anchor = Burst::From::Chamber;
            else return Fail(error, "burst '" + b.Name + "': from must be bore or chamber");
            float count = 1.0f;
            const bool ok = number(o, "count", count, 0.0f, 16.0f) && vec3(o, "offset", b.Offset) && vec3(o, "direction", b.Direction) &&
                number(o, "life", b.Life, 0.001f, 10.0f) && number(o, "lifeRandom", b.LifeRandom, 0.0f, 1.0f) &&
                number(o, "startSize", b.StartSize, 0.0f, 10.0f) && number(o, "endSize", b.EndSize, 0.0f, 10.0f) &&
                number(o, "sizeRandom", b.SizeRandom, 0.0f, 1.0f) && vec3(o, "startColor", b.StartColor) &&
                vec3(o, "endColor", b.EndColor) && number(o, "intensity", b.Intensity, 0.0f, 1000.0f) &&
                number(o, "startAlpha", b.StartAlpha, 0.0f, 1.0f) && number(o, "endAlpha", b.EndAlpha, 0.0f, 1.0f) &&
                number(o, "rotation", b.RotationMax, 0.0f, 360.0f) && number(o, "spin", b.SpinMax, 0.0f, 3600.0f) &&
                number(o, "speed", b.Speed, 0.0f, 100.0f) && number(o, "speedRandom", b.SpeedRandom, 0.0f, 1.0f) &&
                number(o, "spread", b.Spread, 0.0f, 180.0f) && number(o, "drag", b.Drag, 0.0f, 100.0f) &&
                vec3(o, "acceleration", b.Acceleration) && vec3(o, "velocityOverLife", b.VelocityOverLife) &&
                number(o, "smokeDensity", b.Smoke.x, 0.0f, 10.0f) && number(o, "smokeNoiseScale", b.Smoke.y, 0.5f, 12.0f) &&
                number(o, "smokeTurbulence", b.Smoke.z, 0.0f, 1.0f) && number(o, "smokeSoftness", b.Smoke.w, 0.05f, 1.0f) &&
                number(o, "smokeEvolution", b.Evolution, 0.0f, 4.0f);
            if (!ok) return Fail(error, "burst '" + b.Name + "': " + why);
            b.Count = (int)count;
            if (glm::length(b.Direction) < 1e-4f) return Fail(error, "burst '" + b.Name + "': direction is zero");
            if (o.contains("alpha")) {
                const auto& c = o.at("alpha");
                if (!c.is_array()) return Fail(error, "burst '" + b.Name + "': alpha must be [[t, value], ...]");
                for (const auto& k : c) {
                    if (!k.is_array() || k.size() != 2 || !k[0].is_number() || !k[1].is_number())
                        return Fail(error, "burst '" + b.Name + "': alpha must be [[t, value], ...]");
                    const glm::vec2 key(k[0].get<float>(), k[1].get<float>());
                    if (!b.AlphaCurve.empty() && key.x < b.AlphaCurve.back().x)
                        return Fail(error, "burst '" + b.Name + "': alpha keys must rise in t");
                    b.AlphaCurve.push_back(key);
                }
            }
            a.Bursts.push_back(std::move(b));
        }
    }
    out = std::move(a);
    return true;
}

bool MuzzleFxAsset::LoadFile(const std::string& path, MuzzleFxAsset& out, std::string* error) {
    std::ifstream in(std::filesystem::u8path(path), std::ios::binary);
    if (!in) return Fail(error, "can't open '" + path + "'");
    return FromJsonString(std::string(std::istreambuf_iterator<char>(in), {}), out, error);
}

void MuzzleFx::Load(const MuzzleFxAsset& asset, AssetLibrary* assets) {
    m_Asset = asset;
    m_BurstDevice.assign(m_Asset.Bursts.size(), 0);
    m_Lights.assign(1, m_Asset.Flash);
    m_Device = m_LightDevice = 0;
    m_FlashScale = 1.0f;
    m_Advance = 0.0f;
    m_Particles.reserve(kMaxParticles); // the sprites never outgrow it: a shot allocates nothing
    m_Textures.clear();
    LoadTextures(0, assets);
}

int MuzzleFx::AddDevice(const MuzzleFxAsset& device, AssetLibrary* assets) {
    const int index = (int)m_Lights.size();
    const size_t first = m_Asset.Bursts.size();
    for (const MuzzleFxAsset::Burst& b : device.Bursts) {
        m_Asset.Bursts.push_back(b);
        m_BurstDevice.push_back(index);
    }
    m_Lights.push_back(device.Flash);
    LoadTextures(first, assets);
    return index;
}

void MuzzleFx::Fit(int device, float flashScale, float advance) {
    m_Device = device >= 0 && device < (int)m_Lights.size() ? device : 0;
    m_FlashScale = std::max(0.0f, flashScale);
    m_Advance = advance;
}

void MuzzleFx::LoadTextures(size_t from, AssetLibrary* assets) {
    m_Textures.resize(m_Asset.Bursts.size());
    if (!assets) return;
    for (size_t i = from; i < m_Asset.Bursts.size(); ++i) {
        const std::string& rel = m_Asset.Bursts[i].Texture;
        if (rel.empty()) continue;
        // A mask: its values are the shape, not a colour (linear, no sRGB decode).
        m_Textures[i] = assets->LoadTexture(ProjectPaths::Resolve(rel), AssetLibrary::TextureUse::Data);
        if (!m_Textures[i] || !m_Textures[i]->GLHandle())
            Log::Warn("[Weapon] muzzle fx '" + m_Asset.Bursts[i].Name + "': can't load '" + rel + "' (not drawn)");
    }
}

void MuzzleFx::Spawn(World& world) {
    Clear();
    // One light for the gun and its devices (a suppressor's has none): only when one of them flashes.
    const auto flashes = [](const MuzzleFxAsset::Light& l) { return l.Intensity > 0.0f; };
    if (std::none_of(m_Lights.begin(), m_Lights.end(), flashes)) return;
    m_Light = world.CreateEmptyEntity(glm::vec3(0.0f), glm::vec3(0.0f), glm::vec3(1.0f), "Muzzle Light (runtime)");
    LightComponent lc;
    lc.Kind = LightComponent::Type::Point;
    lc.Color = m_Asset.Flash.Color;
    lc.Intensity = 0.0f; // dark until a shot (LightGather uploads nothing for it then)
    lc.Range = m_Asset.Flash.Range;
    lc.Shadow.Enabled = false;
    world.Registry.emplace<LightComponent>(m_Light, lc);
    world.Registry.emplace<HiddenInSceneTag>(m_Light);
    world.Registry.emplace<SceneLockedTag>(m_Light);
    m_World = &world;
    m_SceneLoads = world.SceneLoads;
}

void MuzzleFx::Despawn(World& world) {
    if (world.SceneLoads == m_SceneLoads && world.Registry.valid(m_Light)) world.DestroyEntityAndChildren(m_Light);
    m_Light = entt::null;
    m_World = nullptr;
    Clear();
}

void MuzzleFx::Clear() {
    m_Particles.clear();
    m_ViewModelDepth = 0.0f;
    m_LightAge = 1e9f;
    m_LightNow = 0.0f;
}

float MuzzleFx::Range(float lo, float hi) { return std::uniform_real_distribution<float>(lo, hi)(m_Rng); }

void MuzzleFx::Fire(const glm::mat4& muzzle, const glm::mat4* released) {
    // The flash on the shot's own frame must ride the muzzle as drawn, as Update has it every frame after: placed from
    // the barrel as seen, the view model's stretch was applied twice and the brightest frame sat off the muzzle.
    m_Muzzle = muzzle;
    const glm::mat4& world = released ? *released : muzzle;
    m_LightAge = 0.0f;
    m_LightDevice = m_Device;
    m_LightScale = m_Device == 0 ? m_FlashScale : 1.0f;
    for (size_t bi = 0; bi < m_Asset.Bursts.size(); ++bi) {
        const MuzzleFxAsset::Burst& b = m_Asset.Bursts[bi];
        const int owner = m_BurstDevice[bi];
        const bool chamber = b.Anchor == MuzzleFxAsset::Burst::From::Chamber;
        // The fitted device's bursts, or the gun's own; the gun's chamber bursts whatever is on the muzzle.
        if (owner != m_Device && !(owner == 0 && chamber)) continue;
        if (!b.Texture.empty() && (!m_Textures[bi] || !m_Textures[bi]->GLHandle())) continue;
        // A device's effects are authored at their size; the gun's bore bursts scale with a device that has none.
        const float scale = owner == 0 && !chamber ? m_FlashScale : 1.0f;
        const glm::vec3 offset = chamber ? b.Offset + glm::vec3(0.0f, 0.0f, m_Advance) : b.Offset;
        for (int n = 0; n < b.Count; ++n) {
            if (m_Particles.size() >= kMaxParticles) m_Particles.erase(m_Particles.begin());
            Particle p;
            p.Burst = (int)bi;
            p.Life = std::max(0.001f, b.Life * (1.0f + Range(-1.0f, 1.0f) * b.LifeRandom));
            p.SizeScale = std::max(0.0f, 1.0f + Range(-1.0f, 1.0f) * b.SizeRandom) * scale;
            p.Rot = glm::radians(Range(0.0f, b.RotationMax));
            p.Spin = glm::radians(Range(-b.SpinMax, b.SpinMax));
            p.Seed = Range(0.0f, 1.0f);
            const glm::vec3 dir = b.Spread > 0.0f ? InCone(m_Rng, b.Direction, glm::radians(b.Spread)) : glm::normalize(b.Direction);
            const float speed = b.Speed * (1.0f + Range(-1.0f, 1.0f) * b.SpeedRandom);
            if (b.Local) {
                p.Pos = offset;
                p.Vel = dir * speed;
            } else {
                p.Pos = glm::vec3(world * glm::vec4(offset, 1.0f));
                p.Vel = glm::normalize(glm::mat3(world) * dir) * speed;
            }
            m_Particles.push_back(p);
        }
    }
}

void MuzzleFx::Update(float dt, const glm::mat4& muzzle, float viewModelDepth) {
    m_Muzzle = muzzle;
    m_ViewModelDepth = viewModelDepth;
    dt = std::max(dt, 0.0f);
    const glm::mat3 toLocal = glm::transpose(glm::mat3(muzzle)); // the muzzle frame is a rotation (no scale)
    for (Particle& p : m_Particles) {
        const MuzzleFxAsset::Burst& b = m_Asset.Bursts[(size_t)p.Burst];
        p.Age += dt;
        const glm::vec3 accel = b.Local ? toLocal * b.Acceleration : b.Acceleration;
        const glm::vec3 drift = b.Local ? toLocal * b.VelocityOverLife : b.VelocityOverLife;
        p.Vel = (p.Vel + accel * dt) * std::exp(-b.Drag * dt);
        p.Pos += (p.Vel + drift) * dt;
        p.Rot += p.Spin * dt;
    }
    m_Particles.erase(std::remove_if(m_Particles.begin(), m_Particles.end(), [](const Particle& p) { return p.Age >= p.Life; }),
                      m_Particles.end());

    m_LightAge += dt;
}

void MuzzleFx::PlaceLight() {
    // The peak at the shot, out with the square of the time left.
    const MuzzleFxAsset::Light& l = LightNow();
    const float left = 1.0f - std::min(m_LightAge / std::max(l.FlashTime, 1e-4f), 1.0f);
    m_LightNow = l.Intensity * l.PlayerScale * m_LightScale * left * left;
    if (m_World && m_World->SceneLoads == m_SceneLoads && m_World->Registry.valid(m_Light)) {
        if (auto* lc = m_World->Registry.try_get<LightComponent>(m_Light)) {
            lc->Intensity = m_LightNow;
            if (m_LightNow > 0.0f) {
                lc->Color = l.Color;
                lc->Range = l.Range;
            }
            if (m_LightNow > 0.0f)
                m_World->SetWorldPose(m_Light, glm::vec3(m_Muzzle * glm::vec4(l.Offset, 1.0f)), glm::quat(1, 0, 0, 0));
        }
    }
}

void MuzzleFx::Submit(FxSpriteRenderer& renderer) const {
    for (const Particle& p : m_Particles) {
        const MuzzleFxAsset::Burst& b = m_Asset.Bursts[(size_t)p.Burst];
        const float t = std::clamp(p.Age / p.Life, 0.0f, 1.0f);
        FxSpriteRenderer::Sprite s;
        s.Pos = b.Local ? glm::vec3(m_Muzzle * glm::vec4(p.Pos, 1.0f)) : p.Pos;
        s.Size = glm::mix(b.StartSize, b.EndSize, t) * p.SizeScale;
        s.Rot = p.Rot;
        const float alpha = std::clamp(glm::mix(b.StartAlpha, b.EndAlpha, t) * MuzzleFxAsset::CurveAt(b.AlphaCurve, t), 0.0f, 1.0f);
        if (alpha <= 0.0f || s.Size <= 0.0f) continue;
        s.Color = glm::vec4(glm::mix(b.StartColor, b.EndColor, t) * (b.Shade == MuzzleFxAsset::Burst::Look::Flash ? b.Intensity : 1.0f), alpha);
        if (b.Shade == MuzzleFxAsset::Burst::Look::Flash) {
            s.Shade = FxSpriteRenderer::Mode::Additive;
            const auto& tex = m_Textures[(size_t)p.Burst];
            s.Texture = tex ? tex->GLHandle() : 0u;
            s.RedMask = b.RedMask;
            if (b.Local) { // riding the gun: drawn with it
                s.ViewModelDepth = m_ViewModelDepth;
                if (m_ViewModelDepth > 0.0f) s.ViewModelScale = ViewModelScale;
            }
        } else {
            s.Shade = FxSpriteRenderer::Mode::LitSmoke;
            s.Smoke = b.Smoke;
            s.Age = p.Age;
            s.Seed = p.Seed;
            s.Evolution = b.Evolution;
        }
        renderer.Add(s);
    }
}
