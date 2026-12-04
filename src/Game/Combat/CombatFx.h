#pragma once

#include <entt/entt.hpp>
#include <glm/glm.hpp>

#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

struct SoundSet; // Audio/SoundManifest.h

#include "../Components.h"

class World;

// The noise and light of the player's gun, Play only: the report (2D), muzzle flashes (a short point light, the flame
// and a puff of smoke) and bullet impacts. Every sound is a recorded set played through Game/Audio (WeaponAudio, ImpactAudio).
// Everything it creates is runtime-only and destroyed by Stop.
class CombatFx {
public:
    CombatFx() = default;
    ~CombatFx();
    CombatFx(const CombatFx&) = delete; // (owns the audio log's FILE*)
    CombatFx& operator=(const CombatFx&) = delete;
    enum class Gun { Rifle, Shotgun };

    // Scene tuning (muzzle flash and flame); the defaults are the look before it was tunable. Set before Start.
    FxHudSettingsComponent Settings;
    // The Knife flipbook sprites the PRO Effects muzzle layers go to (Muzzle Style 1); none: the flame alone.
    void SetSprites(class FxSprites* fx) { m_Sprites = fx; }
    void Start(World& world);
    void Stop(World& world);
    bool Active() const { return m_Active; }

    // The listener (the player's eye) for choosing near / distant reports.
    void SetListener(const glm::vec3& eye, const glm::vec3& forward) { m_Listener = eye; m_ListenerFwd = forward; }
    // Tests: every sound started, and the listener each frame, as text lines in `path` (a video's
    // soundtrack can be mixed from it offline). Empty closes it.
    void SetAudioLog(const std::string& path);

    // The player's round left the muzzle at `origin` heading for `end`: the 2D report, the flash light and the flame
    // riding the gun (FollowMuzzle).
    void Shot(World& world, Gun gun, const glm::vec3& origin, const glm::vec3& end, const MuzzleEffectSettings* muzzle = nullptr);
    // The player's gun this frame (FirstPersonPresentation::MuzzleFrames: the first-person gun's muzzle,
    // the world copy's, and the bore): the player's flames move with it.
    void FollowMuzzle(World& world, const glm::vec3& firstPerson, const glm::vec3& worldCopy, const glm::vec3& bore);
    // A round struck `entity` at `point` (a wall, a prop): snd.impact.<surface>.
    void Impact(World& world, std::uint32_t entity, const glm::vec3& point);

    void Update(World& world, float dt);

private:
    class FxSprites* m_Sprites = nullptr;
    void MuzzleSpritesFor(bool shotgun, const glm::vec3& origin, const glm::vec3& dir, const MuzzleEffectSettings& settings);
    struct Flash {
        entt::entity Light = entt::null;
        float Left = 0.0f;
        float Peak = 0.0f;
        float Duration = 0.055f, Range = 7.0f;
    };
    bool m_Active = false;
    glm::vec3 m_Listener{0.0f}, m_ListenerFwd{0.0f, 0.0f, -1.0f};
    std::FILE* m_Log = nullptr;
    std::vector<Flash> m_Flashes;
    size_t m_NextFlash = 0;
    std::unordered_map<std::string, std::unique_ptr<SoundSet>> m_AttachmentSounds; // a muzzle's FiringSounds, parsed once
    entt::entity m_PlayerFlame = entt::null, m_PlayerWorldFlame = entt::null, m_Smoke = entt::null;
    float m_Now = 0.0f;
    std::uint32_t m_Rng = 0xC0FFEEu;

    float Rand01();
};
