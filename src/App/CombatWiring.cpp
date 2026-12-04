#include "CombatWiring.h"

#include <functional>
#include <string>
#include <vector>

#include <entt/entt.hpp>

#include "Audio/FoleyAudio.h"
#include "BulletHoles.h"
#include "Combat/BloodFx.h"
#include "Combat/BloodLab.h"
#include "Combat/CombatFx.h"
#include "Combat/FxSprites.h"
#include "Combat/ImpactFx.h"
#include "Components.h"
#include "FirstPersonPresentation.h"
#include "GameModuleAPI.h" // QueryFilter / RaycastHit, kPlayerEntity
#include "KnifeFxLibrary.h"
#include "Model.h"
#include "PhysicsWorld.h"
#include "Player.h"
#include "World.h"

namespace {

void WorldImpactWith(const CombatWiringInputs& in, std::uint32_t entity, const glm::vec3& point, const glm::vec3& normal,
                     const glm::vec3& dir, float radius) {
    World& world = *in.world;
    ImpactFx& impactFx = *in.impactFx;
    const glm::vec3 p = point, n = normal;
    const std::string surface = impactFx.SurfaceOf(world, entity);
    impactFx.Spawn(surface, p, n, dir);
    int decal = -1;
    if (ImpactFx::IsStatic(world, entity)) decal = KnifeFxLibrary::Get().Find(ImpactFx::HoleEntry(surface));
    in.bulletHoles->Add(world, static_cast<entt::entity>(entity), point, normal, radius, decal, ImpactFx::HoleSize(surface, radius),
                        ImpactFx::HoleRim(surface));
}

// Blood on a loose prop is pinned to its mesh.
// A mesh's world -> bind transform through its bone nearest `point` (as posed now), or its own for a rigid
// one; false when its nearest bone is further than `reach` (the blood isn't on that piece).
bool MeshSpace(World& world, entt::entity e, const glm::vec3& point, float reach, glm::mat4& worldToBind) {
    const auto* r = world.Registry.valid(e) ? world.Registry.try_get<RenderableComponent>(e) : nullptr;
    if (!r || !r->ModelRef) return false;
    const Model& m = *r->ModelRef;
    const glm::mat4 w = world.GetCachedWorldTransform(e);
    if (!m.HasBones()) { worldToBind = glm::inverse(w); return true; }
    int best = -1;
    float bestD = reach;
    for (int i = 0; i < m.NodeCount(); ++i) {
        const int b = m.BoneId(m.NodeName(i));
        glm::mat4 node;
        if (b < 0 || !m.NodeTransformAt(i, node)) continue;
        if (const float d = glm::length(glm::vec3(w * node[3]) - point); d < bestD) { bestD = d; best = b; }
    }
    if (best < 0) return false;
    worldToBind = glm::inverse(w * m.FinalBoneMatrix(best));
    return true;
}

unsigned GunKey(const std::string& model) { return (unsigned)(std::hash<std::string>{}(model) | 1u); }

// What the crosshair is on (entity, point, normal). False: nothing in reach.
bool AimAt(const CombatWiringInputs& in, glm::vec3& point, glm::vec3& normal, unsigned& entity) {
    const Player& player = *in.player;
    const glm::vec3 o = player.Cam.Position, d = player.Cam.Front();
    const float oo[3] = {o.x, o.y, o.z}, dd[3] = {d.x, d.y, d.z};
    QueryFilter f;
    f.HitTriggers = 0;
    RaycastHit h;
    if (!PhysicsWorld::RaycastFiltered(oo, dd, 200.0f, f, h) || !h.Hit) return false;
    point = glm::vec3(h.Point[0], h.Point[1], h.Point[2]);
    normal = glm::vec3(h.Normal[0], h.Normal[1], h.Normal[2]);
    entity = h.Entity;
    return true;
}

} // namespace

CombatWiring::~CombatWiring() {
    if (m_StepListener) FoleyAudio::Get().SetStepListener(nullptr);
}

void CombatWiring::WorldImpact(std::uint32_t entity, const glm::vec3& point, const glm::vec3& normal, const glm::vec3& dir,
                               float radius) const {
    WorldImpactWith(m_In, entity, point, normal, dir, radius);
}

// Every closure below captures `in` (pointers) by value: they outlive this call, and main's objects outlive them.
void CombatWiring::Wire(const CombatWiringInputs& in) {
    m_In = in;
    BloodFx& bloodFx = *in.bloodFx;
    BloodLab& bloodLab = *in.bloodLab;

    bloodFx.SetSprites(in.fxSprites);
    in.impactFx->SetSprites(in.fxSprites);
    in.combatFx->SetSprites(in.fxSprites); // PRO Effects' muzzle layers (Muzzle Style 1)

    // F7 -> Blood Lab: fire any blood / impact effect at the crosshair.
    bloodLab.Actions.FireAtCrosshair = [in](float, int, bool) { // (no characters to hit: a round into the world)
        glm::vec3 p, n;
        unsigned e = 0;
        if (!AimAt(in, p, n, e)) return;
        WorldImpactWith(in, e, p, n, glm::normalize(p - in.player->Cam.Position), 0.0027f);
    };
    bloodLab.Actions.PoolAtCrosshair = [in] {
        glm::vec3 p, n;
        unsigned e = 0;
        if (AimAt(in, p, n, e) && n.y > 0.6f) in.bloodFx->SpawnPoolAt(p, n, 1.2f);
    };
    bloodLab.Actions.DripsAtCrosshair = [in] {
        glm::vec3 p, n;
        unsigned e = 0;
        if (AimAt(in, p, n, e)) in.bloodFx->SpatterWallAt(p, n, 0.6f);
    };
    bloodLab.Actions.ImpactAtCrosshair = [in] {
        glm::vec3 p, n;
        unsigned e = 0;
        if (AimAt(in, p, n, e)) {
            in.combatFx->Impact(*in.world, e, p);
            WorldImpactWith(in, e, p, n, glm::normalize(p - in.player->Cam.Position), 0.0027f);
        }
    };
    bloodLab.Actions.ClearAll = [in] {
        in.bloodFx->Clear();
        in.fxSprites->Clear();
        in.bulletHoles->Clear();
    };

    FoleyAudio::Get().SetStepListener([bloodFx = in.bloodFx, player = in.player](int walker, const glm::vec3& feet, const glm::vec3& vel, int foot) {
        // Bloody footprints out of fresh blood; the player's point the way they face (turning on the spot too).
        bloodFx->OnFootstep(walker, feet, vel, foot, walker < 0 ? player->Cam.Front() : glm::vec3(0.0f));
    });
    m_StepListener = true; // dropped in the destructor, before the blood and the player are destroyed
    bloodFx.SetMemberResolver([in](unsigned key) -> unsigned { // the gun out now, if it's that one
        const FirstPersonPresentation& firstPersonPresentation = *in.firstPersonPresentation;
        if (!firstPersonPresentation.IsActive()) return 0xFFFFFFFFu;
        const entt::entity g = firstPersonPresentation.WeaponEntity();
        if (g == entt::null || GunKey(firstPersonPresentation.Set().WeaponModel) != key) return 0xFFFFFFFFu;
        return (unsigned)entt::to_integral(g);
    });
    bloodFx.SetSplatSpace([in](unsigned entity, int part, bool, const glm::vec3& point, BloodFx::SplatSpace& out) {
        World& world = *in.world;
        const FirstPersonPresentation& firstPersonPresentation = *in.firstPersonPresentation;
        if (entity == kPlayerEntity) { // the player's own body pieces, arms and gun near the point
            out.Group = entity;
            glm::mat4 w2b;
            // Tight reach: the view-model arms and the world body's copies stand in different places, and blood
            // meant for the hands the player sees mustn't land on the hidden ones (or the other way round).
            for (auto e : world.Registry.view<PlayerBodyTag, RenderableComponent>())
                if (!world.Registry.all_of<PoseSourceTag>(e) && MeshSpace(world, e, point, 0.16f, w2b))
                    out.Members.emplace_back((unsigned)entt::to_integral(e), w2b);
            // The gun: speckles off a point-blank hit - never the player's own wound (kBodyOnlyPart). Keyed by its model,
            // so the blood comes back with it after a weapon swap rebuilds it.
            if (part != BloodFx::kBodyOnlyPart && firstPersonPresentation.IsActive())
                if (entt::entity g = firstPersonPresentation.WeaponEntity(); g != entt::null && MeshSpace(world, g, point, 0.6f, w2b)) {
                    out.Keys.resize(out.Members.size(), 0u);
                    out.Members.emplace_back((unsigned)entt::to_integral(g), w2b);
                    out.Keys.push_back(GunKey(firstPersonPresentation.Set().WeaponModel));
                }
            return !out.Members.empty();
        }
        const entt::entity e = static_cast<entt::entity>(entity);
        if (!world.Registry.valid(e) || !world.Registry.all_of<RigidbodyComponent, RenderableComponent>(e)) return false;
        out.Group = entity;
        out.Members.emplace_back(entity, glm::inverse(world.GetCachedWorldTransform(e)));
        return true;
    });
    bloodFx.SetPlayerGear([in](glm::vec3* points, glm::vec3* normals, int max) {
        World& world = *in.world;
        const FirstPersonPresentation& firstPersonPresentation = *in.firstPersonPresentation;
        // Along the barrel from the muzzle back, and the hands on it (the view model's world positions).
        int n = 0;
        glm::vec3 fpMuzzle, worldMuzzle, bore;
        if (!firstPersonPresentation.IsActive() || !firstPersonPresentation.MuzzleFrames(fpMuzzle, worldMuzzle, bore)) return 0;
        const glm::vec3 up(0.0f, 1.0f, 0.0f);
        const glm::vec3 side = glm::normalize(glm::cross(bore, up));
        for (float t : {0.08f, 0.2f, 0.35f}) {
            if (n >= max) break;
            points[n] = fpMuzzle - bore * t + up * 0.02f;
            normals[n++] = glm::normalize(up + bore * 0.6f);
        }
        for (auto e : world.Registry.view<PlayerBodyTag, RenderableComponent, ViewModelTag>()) { // the arms the player sees
            const auto& r = world.Registry.get<RenderableComponent>(e);
            if (!r.ModelRef || !r.ModelRef->HasBones()) continue;
            for (const char* hand : {"hand_r", "hand_l"}) {
                glm::mat4 node;
                if (n >= max || !r.ModelRef->NodeTransform(hand, node)) continue;
                points[n] = glm::vec3(world.GetCachedWorldTransform(e) * node[3]) + up * 0.03f;
                normals[n++] = glm::normalize(up + bore * 0.5f + side * (hand[5] == 'r' ? 0.3f : -0.3f));
            }
            break; // one piece carries the hand bones for all
        }
        return n;
    });
    bloodFx.SetSplatMembers([in](unsigned group, std::vector<unsigned>& out) {
        World& world = *in.world;
        if (group == kPlayerEntity) return true;
        const entt::entity e = static_cast<entt::entity>(group);
        if (!world.Registry.valid(e) || !world.Registry.all_of<RigidbodyComponent, RenderableComponent>(e)) return false;
        out.push_back(group);
        return true;
    });
    bloodFx.SetPropRay([in](const glm::vec3& o, const glm::vec3& d, float maxD, glm::vec3& p, glm::vec3& n, unsigned& entity) {
        World& world = *in.world;
        const float oo[3] = {o.x, o.y, o.z}, dd[3] = {d.x, d.y, d.z};
        QueryFilter f;
        f.HitTriggers = 0;
        RaycastHit h;
        if (!PhysicsWorld::RaycastFiltered(oo, dd, maxD, f, h) || !h.Hit) return false;
        const entt::entity e = static_cast<entt::entity>(h.Entity);
        if (!world.Registry.valid(e) || !world.Registry.all_of<RigidbodyComponent, RenderableComponent>(e)) return false;
        p = glm::vec3(h.Point[0], h.Point[1], h.Point[2]);
        n = glm::vec3(h.Normal[0], h.Normal[1], h.Normal[2]);
        entity = h.Entity;
        return true;
    });
}
