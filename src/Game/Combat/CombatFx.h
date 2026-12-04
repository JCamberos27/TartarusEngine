#pragma once

#include <entt/entt.hpp>
#include <glm/glm.hpp>

#include <cstdint>
#include <vector>

#include "../Components.h"

class World;

// The light of the player's gun, Play only: muzzle flashes (a short point light, the flame and a puff of smoke).
// Everything it creates is runtime-only and destroyed by Stop.
class CombatFx {
public:
    CombatFx() = default;
    CombatFx(const CombatFx&) = delete;
    CombatFx& operator=(const CombatFx&) = delete;
    enum class Gun { Rifle, Shotgun };

    // Scene tuning (muzzle flash and flame); the defaults are the look before it was tunable. Set before Start.
    FxHudSettingsComponent Settings;
    // The Knife flipbook sprites the PRO Effects muzzle layers go to (Muzzle Style 1); none: the flame alone.
    void SetSprites(class FxSprites* fx) { m_Sprites = fx; }
    void Start(World& world);
    void Stop(World& world);
    bool Active() const { return m_Active; }

    // The player's round left the muzzle at `origin` heading for `end`: the flash light and the flame
    // riding the gun (FollowMuzzle).
    void Shot(World& world, Gun gun, const glm::vec3& origin, const glm::vec3& end, const MuzzleEffectSettings* muzzle = nullptr);
    // The player's gun this frame (FirstPersonPresentation::MuzzleFrames: the first-person gun's muzzle,
    // the world copy's, and the bore): the player's flames move with it.
    void FollowMuzzle(World& world, const glm::vec3& firstPerson, const glm::vec3& worldCopy, const glm::vec3& bore);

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
    std::vector<Flash> m_Flashes;
    size_t m_NextFlash = 0;
    entt::entity m_PlayerFlame = entt::null, m_PlayerWorldFlame = entt::null, m_Smoke = entt::null;
    std::uint32_t m_Rng = 0xC0FFEEu;

    float Rand01();
};
