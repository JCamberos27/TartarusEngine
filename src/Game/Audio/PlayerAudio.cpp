#include "PlayerAudio.h"

#include "Components.h"
#include "GameAudio.h"
#include "Physics/PhysicsTypes.h"
#include "Physics/PhysicsWorld.h"
#include "Player.h"
#include "Renderer/MaterialAsset.h"
#include "Renderer/Model.h"
#include "World.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <filesystem>

namespace fs = std::filesystem;

const char* FootSurfaceName(FootSurface s) {
    switch (s) {
    case FootSurface::Wood: return "wood";
    case FootSurface::Metal: return "metal";
    case FootSurface::Carpet: return "carpet";
    case FootSurface::Grass: return "grass";
    case FootSurface::Gravel: return "gravel";
    case FootSurface::Dirt: return "dirt";
    case FootSurface::Sand: return "sand";
    case FootSurface::Snow: return "snow";
    case FootSurface::Water: return "water";
    default: return "concrete";
    }
}

FootSurface FootSurfaceFromName(const std::string& name) {
    std::string n = name;
    std::transform(n.begin(), n.end(), n.begin(), [](unsigned char c) { return (char)std::tolower(c); });
    // First match wins. The ground before grass (a forest's terrain may name a grass layer), tiles before a "Floor_" (a bathroom's
    // floor is tiled), the generic floor before the rest of the hard surfaces (the house's floors are boards).
    struct Row {
        FootSurface S;
        const char* Words[14];
    };
    static const Row kRows[] = {
        {FootSurface::Water, {"water", "puddle", "stream", nullptr}},
        {FootSurface::Carpet, {"carpet", "rug", "fabric", "cloth", nullptr}},
        {FootSurface::Metal, {"metal", "steel", "iron", "grate", "grating", "alumin", "sheet", nullptr}},
        {FootSurface::Snow, {"snow", "ice", nullptr}},
        {FootSurface::Sand, {"sand", "beach", "dune", nullptr}},
        {FootSurface::Gravel, {"gravel", "pebble", "rubble", "shingle", nullptr}},
        {FootSurface::Dirt, {"forest", "ground", "terrain", "soil", "dirt", "mud", "leaf", "leaves", "moss", "debris", "trail", nullptr}},
        {FootSurface::Grass, {"grass", "lawn", "clover", "turf", "meadow", nullptr}},
        {FootSurface::Concrete, {"tile", "marble", "ceramic", "porcelain", nullptr}},
        {FootSurface::Wood, {"wood", "plank", "timber", "porch", "deck", "parquet", "laminate", "board", "floor", "stair", nullptr}},
        {FootSurface::Concrete, {"concrete", "cement", "asphalt", "road", "stone", "rock", "brick", "pavement", "walkway", "sidewalk", "plaster", nullptr}},
    };
    for (const Row& r : kRows)
        for (const char* const* w = r.Words; *w; ++w)
            if (n.find(*w) != std::string::npos) return r.S;
    return FootSurface::Concrete;
}

namespace {
// An authored physical surface (Material::Surface) as the footsteps hear it.
FootSurface FootOf(PhysicalSurface s) {
    using P = PhysicalSurface;
    switch (s) {
    case P::Wood: case P::Plywood: case P::Bark: return FootSurface::Wood;
    case P::Metal: case P::SheetMetal: return FootSurface::Metal;
    case P::Fabric: return FootSurface::Carpet;
    case P::Grass: case P::Foliage: return FootSurface::Grass;
    case P::Dirt: case P::Mud: return FootSurface::Dirt;
    case P::Sand: return FootSurface::Sand;
    case P::Water: return FootSurface::Water;
    default: return FootSurface::Concrete;
    }
}
} // namespace

FootSurface FootSurfaceOf(const World& world, std::uint32_t entity) {
    const auto e = static_cast<entt::entity>(entity);
    if (entity == 0xFFFFFFFFu || !world.Registry.valid(e)) return FootSurface::Concrete;
    // What the material says it is, when authored (the impacts read the same); else the names.
    if (const auto* r = world.Registry.try_get<RenderableComponent>(e)) {
        for (const auto& m : world.MaterialsOf(*r))
            if (m && m->Mat.Surface != PhysicalSurface::Default) return FootOf(m->Mat.Surface);
        if (const Model* rm = world.ModelOf(*r))
            for (int i = 0; i < rm->MeshCount(); ++i)
                if (rm->MeshMaterial(i).Surface != PhysicalSurface::Default) return FootOf(rm->MeshMaterial(i).Surface);
    }
    std::string name;
    if (const auto* t = world.Registry.try_get<TagComponent>(e)) name += t->Tag + " ";
    if (const auto* n = world.Registry.try_get<NameComponent>(e)) name += n->Name + " ";
    if (const auto* r = world.Registry.try_get<RenderableComponent>(e)) {
        for (const auto& m : world.MaterialsOf(*r))
            if (m) name += m->Name + " ";
        if (const Model* rm = world.ModelOf(*r)) name += fs::u8path(rm->Path()).stem().u8string();
    }
    return FootSurfaceFromName(name);
}

float PlayerAudio::StepGainDb(float speed, bool crouched) {
    // A slow walk is softer, a sprint heavier; crouched, the foot is placed.
    const float walk = -3.0f + 3.0f * std::clamp((speed - 0.8f) / 1.0f, 0.0f, 1.0f);
    const float run = 1.5f * std::clamp((speed - kRunFrom) / 2.5f, 0.0f, 1.0f);
    return (GaitFor(speed) == Gait::Run ? run : walk) + (crouched ? -9.0f : 0.0f);
}

float PlayerAudio::ClothGainDb(float speed, bool crouched) {
    const float walk = -16.0f + 4.0f * std::clamp((speed - 0.8f) / 1.0f, 0.0f, 1.0f);
    const float run = -8.0f + 2.0f * std::clamp((speed - kRunFrom) / 2.5f, 0.0f, 1.0f);
    return (GaitFor(speed) == Gait::Run ? run : walk) + (crouched ? -4.0f : 0.0f);
}

float PlayerAudio::LandGainDb(float fallSpeed) {
    // From kHardLanding (-9 dB) to 9 m/s and above (+3): about a 3 m drop.
    return -9.0f + 12.0f * std::clamp((fallSpeed - kHardLanding) / (9.0f - kHardLanding), 0.0f, 1.0f);
}

std::string PlayerAudio::FootEvent(FootSurface s, const char* what) { return std::string("foot.") + FootSurfaceName(s) + "." + what; }

FootSurface PlayerAudio::SurfaceUnder(const World& world, const glm::vec3& at) {
    if (!PhysicsWorld::IsActive()) return m_Surface;
    const float origin[3] = {at.x, at.y + 0.4f, at.z};
    const float down[3] = {0.0f, -1.0f, 0.0f};
    QueryFilter f;
    f.HitTriggers = 0;
    RaycastHit hit;
    if (!PhysicsWorld::RaycastFiltered(origin, down, 1.2f, f, hit)) return m_Surface;
    m_Surface = FootSurfaceOf(world, hit.Entity);
    return m_Surface;
}

void PlayerAudio::PlayFoot(const char* what, const glm::vec3& at, float gainDb) {
    GameAudio* ga = GameAudio::Get();
    if (!ga) return;
    std::string id = FootEvent(m_Surface, what);
    if (!ga->Bank().Find(id)) id = FootEvent(FootSurface::Concrete, what);
    ga->Play(id, &at, ga->Now(), gainDb);
}

void PlayerAudio::OnFootstep(const World& world, const Player& player, const glm::vec3& at, bool armed) {
    GameAudio* ga = GameAudio::Get();
    if (!ga) return;
    const PlayerAnimParams& a = player.AnimParams();
    if (!a.Grounded) return;
    SurfaceUnder(world, at);
    const Gait gait = GaitFor(a.Speed);
    const bool crouched = a.Posture == PlayerPosture::Crouch;
    PlayFoot(gait == Gait::Run ? "run" : "walk", at, StepGainDb(a.Speed, crouched));
    // Under the steps, never over them: the clothes on every other step, and on a run with a gun out the gear's rattle
    // on the steps between (a rattle every step reads as a loose sling).
    const glm::vec3 chest = player.Feet + glm::vec3(0.0f, 1.2f, 0.0f);
    if ((m_Steps++ & 1u) == 0)
        ga->Play("foley.cloth.step", &chest, ga->Now(), ClothGainDb(a.Speed, crouched));
    else if (armed && gait == Gait::Run)
        ga->Play("foley.gear.run", &chest, ga->Now(), -8.0f);
}

void PlayerAudio::Update(const World& world, const Player& player, bool armed, float dt) {
    GameAudio* ga = GameAudio::Get();
    const PlayerAnimParams& a = player.AnimParams();
    const bool crouched = a.Posture == PlayerPosture::Crouch;
    const bool aiming = armed && a.Stance == PlayerStance::Aim;
    if (!m_Started) { // the first frame sets the state; nothing changed yet
        m_Started = true;
        m_WasCrouched = crouched;
        m_WasAiming = aiming;
        return;
    }
    m_SinceFast = a.Speed >= kSkidFrom ? 0.0f : m_SinceFast + dt;
    m_SinceSkid += dt;
    if (!ga) {
        m_WasCrouched = crouched;
        m_WasAiming = aiming;
        return;
    }
    const glm::vec3 feet = player.Feet, chest = player.Feet + glm::vec3(0.0f, 1.2f, 0.0f);
    if (a.Jumped) {
        SurfaceUnder(world, feet);
        PlayFoot("scuff", feet, -6.0f);
        ga->Play("foley.jump", &chest, ga->Now());
    }
    if (a.Landed && a.LandSpeed >= kHardLanding) {
        SurfaceUnder(world, feet);
        const float g = LandGainDb(a.LandSpeed);
        PlayFoot("land", feet, g);
        ga->Play("foley.land", &chest, ga->Now(), g);
    }
    // A sharp stop from a run: the soles skid.
    if (a.Grounded && a.Speed < kSkidTo && m_SinceFast <= kSkidWithin && m_SinceSkid > 0.8f) {
        m_SinceSkid = 0.0f;
        m_SinceFast = 1e9f;
        SurfaceUnder(world, feet);
        PlayFoot("scuff", feet, -3.0f);
    }
    if (crouched != m_WasCrouched) ga->Play(crouched ? "foley.cloth.crouch" : "foley.cloth.stand", &chest, ga->Now());
    if (aiming != m_WasAiming) ga->Play(aiming ? "foley.aim.in" : "foley.aim.out", &chest, ga->Now());
    m_WasCrouched = crouched;
    m_WasAiming = aiming;
}
