#pragma once
// A gun's muzzle effects per shot (a weapon file's feel.muzzleFx, a .muzzlefx file): the flash and its hot core
// (textured additive sprites that ride the muzzle), smoke from the muzzle and the chamber (procedural lit sprites
// that drift in the world), and a short point light at the muzzle. The values are the pre-overhaul prefabs' particle
// systems and muzzle light, as they were tuned.
//
// MuzzleFx plays them: Fire once per round, Update every frame with the muzzle as drawn (the first-person gun's, or the
// body's in third person), Submit to FxSpriteRenderer, and the light is one runtime entity whose intensity it drives
// (0 between shots: LightGather uploads nothing for it then).
#include <entt/entt.hpp>
#include <glm/glm.hpp>

#include <algorithm>
#include <memory>
#include <random>
#include <string>
#include <vector>

class AssetLibrary;
class FxSpriteRenderer;
class Texture;
class World;

struct MuzzleFxAsset {
    struct Burst {
        std::string Name;
        enum class Look { Flash, Smoke };
        Look Shade = Look::Flash;
        // Where it leaves from: the bore (out of the muzzle, or of the device on it: a suppressor's own effects replace
        // these), or the chamber (the ejection port, a cylinder gap: the gun's own, whatever is on the muzzle; Offset is
        // from the bare muzzle, so a device that moves the muzzle out leaves it where it was).
        enum class From { Bore, Chamber };
        From Anchor = From::Bore;
        // The frame it leaves from: the muzzle (bore along -Z, +Y up the gun). Offset and Direction are in it.
        glm::vec3 Offset{0.0f};
        glm::vec3 Direction{0.0f, 0.0f, -1.0f};
        std::string Texture;      // project-relative; empty = none (smoke is procedural)
        bool RedMask = true;      // the texture's red channel is the shape
        int Count = 1;            // sprites per shot
        float Life = 0.05f, LifeRandom = 0.0f;   // s; each sprite's life x (1 +- LifeRandom)
        float StartSize = 0.1f, EndSize = 0.1f, SizeRandom = 0.0f; // m (height); x (1 +- SizeRandom)
        glm::vec3 StartColor{1.0f}, EndColor{1.0f};
        float Intensity = 1.0f;
        float StartAlpha = 1.0f, EndAlpha = 1.0f;
        std::vector<glm::vec2> AlphaCurve; // (t 0..1, x), linear between keys; empty = 1
        float RotationMax = 360.0f;  // degrees: a random start turn in 0..this
        float SpinMax = 0.0f;        // degrees/s: a random spin in +-this
        bool Local = true;           // rides the muzzle (else it is left in the world where it was made)
        float Speed = 0.0f, SpeedRandom = 0.0f; // m/s along Direction, within Spread degrees of it
        float Spread = 0.0f;
        float Drag = 0.0f;           // 1/s
        glm::vec3 Acceleration{0.0f};   // m/s^2, world
        glm::vec3 VelocityOverLife{0.0f}; // m/s added to the motion, world
        glm::vec4 Smoke{1.0f, 3.0f, 0.55f, 0.65f}; // density, noise scale, turbulence, softness
        float Evolution = 0.65f;
    };
    struct Light {
        float Intensity = 0.0f;  // 0 = no light
        float Range = 7.0f;
        glm::vec3 Color{1.0f, 0.72f, 0.38f};
        float FlashTime = 0.055f;  // s: the peak fades out over this, with the square of the time left
        float PlayerScale = 0.35f; // the player's own gun: x this (the flash fills the view; full would blind it)
        glm::vec3 Offset{0.0f, 0.0f, -0.05f}; // in the muzzle frame: just out in front of it
    };
    std::vector<Burst> Bursts;
    Light Flash;

    static bool FromJsonString(const std::string& text, MuzzleFxAsset& out, std::string* error = nullptr);
    static bool LoadFile(const std::string& path, MuzzleFxAsset& out, std::string* error = nullptr);
    // The value a burst's alpha curve gives at t (0..1).
    static float CurveAt(const std::vector<glm::vec2>& curve, float t);
};

class MuzzleFx {
public:
    // The textures loaded (main thread). A texture that won't load drops its burst, logged once.
    void Load(const MuzzleFxAsset& asset, AssetLibrary* assets);
    const MuzzleFxAsset& Asset() const { return m_Asset; }
    // Play: the light's runtime entity (hidden from the Scene view, never saved, no shadow).
    void Spawn(World& world);
    void Despawn(World& world);
    void Clear();

    // A frame: Update ages and moves what is live (the sprites riding the muzzle follow it as drawn this frame), Fire
    // adds this frame's rounds (drawn at their first age), then PlaceLight sets the light from both.
    // viewModelDepth > 0: the muzzle is the first-person gun's, drawn squeezed in front (its flash shares that range).
    void Update(float dt, const glm::mat4& muzzle, float viewModelDepth = 0.0f);
    // One round leaving the muzzle (world, -Z the bore). The flash rides `muzzle` (as the gun is drawn); what leaves into
    // the world (the smoke) starts from `released`, the barrel as seen (a view model drawn at its own FOV), when given.
    void Fire(const glm::mat4& muzzle, const glm::mat4* released = nullptr);
    void PlaceLight();
    // Queues every live sprite.
    void Submit(FxSpriteRenderer& renderer) const;

    // The gun's view-model FOV stretch (Model::SetViewModelScale): the flash riding it is drawn with the same.
    float ViewModelScale = 1.0f;
    // A muzzle device's own effects (a suppressor's .muzzlefx, after Load and before Spawn): while it is fitted they play
    // instead of the gun's bore bursts and light (the gun's chamber bursts still play). Returns its index for Fit (1..).
    int AddDevice(const MuzzleFxAsset& device, AssetLibrary* assets);
    // What is on the muzzle for the rounds fired from now on: `device` (0 the gun's own effects), `flashScale` (the gun's
    // bore bursts' size and its light x this, for a device without effects of its own) and `advance` (m the device moves
    // the muzzle out along the bore: the chamber bursts stay where they were).
    void Fit(int device, float flashScale = 1.0f, float advance = 0.0f);
    int Device() const { return m_Device; }
    int Live() const { return (int)m_Particles.size(); }
    float LightIntensity() const { return m_LightNow; }
    // Seeds the spread and the per-sprite randomness (tests and captures repeat exactly).
    void Seed(unsigned seed) { m_Rng.seed(seed); }

private:
    struct Particle {
        int Burst = 0;
        float Age = 0.0f, Life = 0.1f;
        glm::vec3 Pos{0.0f}, Vel{0.0f}; // the muzzle frame when local, else world
        float Rot = 0.0f, Spin = 0.0f, SizeScale = 1.0f, Seed = 0.0f;
    };
    float Range(float lo, float hi);
    const MuzzleFxAsset::Light& LightNow() const { return m_Lights[(size_t)std::min<int>(m_LightDevice, (int)m_Lights.size() - 1)]; }
    void LoadTextures(size_t from, AssetLibrary* assets);
    static constexpr size_t kMaxParticles = 96; // sprites alive at once; the oldest is dropped past it (storage made once, in Load)

    MuzzleFxAsset m_Asset; // the gun's bursts, then each device's
    std::vector<int> m_BurstDevice; // per burst: whose it is (0 the gun's)
    std::vector<MuzzleFxAsset::Light> m_Lights{MuzzleFxAsset::Light{}}; // per device (0 the gun's)
    int m_Device = 0, m_LightDevice = 0;
    float m_FlashScale = 1.0f, m_Advance = 0.0f;
    std::vector<std::shared_ptr<Texture>> m_Textures; // per burst (null: none)
    std::vector<Particle> m_Particles;
    glm::mat4 m_Muzzle{1.0f};
    float m_ViewModelDepth = 0.0f;
    std::mt19937 m_Rng{0x6d757a};
    float m_LightAge = 1e9f;
    float m_LightNow = 0.0f;
    float m_LightScale = 1.0f; // the flash scale as the last round left
    World* m_World = nullptr; // the Play world the light lives in (Spawn .. Despawn)
    std::uint64_t m_SceneLoads = 0;
    entt::entity m_Light = entt::null;
};
