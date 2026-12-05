#pragma once
// Plain data the physics world's queries and events hand out. No glm, no PhysX.

#include <cstdint>

// One hit against the PhysX world. Position and normal are world space; Entity is the
// entt::entity id of the collider that was hit (static_cast to compare), valid only when Hit is true.
struct RaycastHit {
    bool          Hit = false;
    float         Distance = 0.0f;
    float         Point[3] = {0.0f, 0.0f, 0.0f};
    float         Normal[3] = {0.0f, 0.0f, 0.0f};
    std::uint32_t Entity = 0xFFFFFFFFu; // entt::null
};

// #170 - Unity's layerMask + QueryTriggerInteraction for the filtered queries. LayerMask bit N =
// hit colliders on layer N (Project Settings layers); HitTriggers 0 = ignore trigger colliders,
// 1 = hit them (Unity's default). The Play-mode Player capsule is never hit. HitCharacters 0 = the NPCs' capsules
// (PhysicsWorld::CreateNpcCharacter) aren't hit either: the ground under a foot, a camera's clearance.
struct QueryFilter {
    std::uint32_t LayerMask = 0xFFFFFFFFu;
    std::uint32_t HitTriggers = 1;
    std::uint32_t HitCharacters = 1;
};

// One trigger overlap transition this frame. `Trigger` is the entity whose collider has Is Trigger
// set; `Other` is what entered/stayed/left it: an entity id, or kPlayerEntity for the Play-mode
// Player capsule (which has no entity).
struct TriggerEvent {
    enum Phase : std::uint32_t { Enter = 0, Stay = 1, Exit = 2 };
    std::uint32_t Kind  = Enter;
    std::uint32_t Trigger = 0xFFFFFFFFu;
    std::uint32_t Other   = 0xFFFFFFFFu;
};

// Sentinel `Other` value meaning "the Play-mode Player", which isn't an entity.
constexpr std::uint32_t kPlayerEntity = 0xFFFFFFFEu;

// One real (solid, non-trigger) contact transition this frame. A/B are the two collider entities;
// Point/Normal are world space at the first contact point; Impulse is the summed |impulse| PhysX
// applied resolving the pair; NormalSpeed is the closing speed along the normal at Enter.
struct ContactEvent {
    enum Phase : std::uint32_t { Enter = 0, Stay = 1, Exit = 2 };
    std::uint32_t Kind = Enter;
    std::uint32_t A = 0xFFFFFFFFu;
    std::uint32_t B = 0xFFFFFFFFu;
    float Point[3]   = {0.0f, 0.0f, 0.0f};
    float Normal[3]  = {0.0f, 0.0f, 0.0f};
    float Impulse     = 0.0f;
    float NormalSpeed = 0.0f;
};
