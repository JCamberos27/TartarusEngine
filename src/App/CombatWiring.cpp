#include "CombatWiring.h"

#include <string>

#include <entt/entt.hpp>

#include "BulletHoles.h"
#include "Combat/CombatFx.h"
#include "Combat/FxSprites.h"
#include "Combat/ImpactFx.h"
#include "KnifeFxLibrary.h"
#include "World.h"

void CombatWiring::WorldImpact(std::uint32_t entity, const glm::vec3& point, const glm::vec3& normal, const glm::vec3& dir,
                               float radius) const {
    World& world = *m_In.world;
    ImpactFx& impactFx = *m_In.impactFx;
    const std::string surface = impactFx.SurfaceOf(world, entity);
    impactFx.Spawn(surface, point, normal, dir);
    int decal = -1;
    if (ImpactFx::IsStatic(world, entity)) decal = KnifeFxLibrary::Get().Find(ImpactFx::HoleEntry(surface));
    m_In.bulletHoles->Add(world, static_cast<entt::entity>(entity), point, normal, radius, decal,
                          ImpactFx::HoleSize(surface, radius), ImpactFx::HoleRim(surface));
}

void CombatWiring::Wire(const CombatWiringInputs& in) {
    m_In = in;
    in.impactFx->SetSprites(in.fxSprites);
    in.combatFx->SetSprites(in.fxSprites); // PRO Effects' muzzle layers (Muzzle Style 1)
}
