#pragma once
#include <cstdint>

#include <glm/glm.hpp>

class BulletHoleList;
class CombatFx;
class FxSprites;
class ImpactFx;
class World;

// What the combat wiring hooks together (the Renderer/ShadowFrame pattern: pointers to the session's long-lived objects, no
// ownership). Every object here must outlive the CombatWiring that wired it.
struct CombatWiringInputs {
    World* world = nullptr;
    CombatFx* combatFx = nullptr;
    ImpactFx* impactFx = nullptr;
    FxSprites* fxSprites = nullptr;
    BulletHoleList* bulletHoles = nullptr;
};

// Play's combat hooked together once at start-up: the FX sharing the flipbook sprites, and a round into the world.
class CombatWiring {
public:
    CombatWiring() = default;
    CombatWiring(const CombatWiring&) = delete;
    CombatWiring& operator=(const CombatWiring&) = delete;

    void Wire(const CombatWiringInputs& in);

    // A round into the world: the surface's burst, and its textured hole on the static world (the procedural
    // one follows a moving prop).
    void WorldImpact(std::uint32_t entity, const glm::vec3& point, const glm::vec3& normal, const glm::vec3& dir,
                     float radius) const;

private:
    CombatWiringInputs m_In;
};
