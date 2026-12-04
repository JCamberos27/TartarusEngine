#pragma once
// Colliders, rigidbodies and joints.
// Part of the component set; Components.h includes every part.

#include <string>
#include <vector>
#include <glm/glm.hpp>

// Presence of this component means the entity participates in collision/raycasting.
//
// PhysX path (#185, active only while playing): on Play-enter a static PhysX actor is built
// per collider. `Shape` picks box/sphere/capsule; `HalfExtents` gives its dimensions and
// `Center` its offset from the entity origin, both in the entity's local space. `HalfExtents
// == 0` (the default, and every collider World::CreateBox makes) means "derive an axis-aligned
// box from the mesh bounds", so existing scenes keep their shape without a migration.
struct ColliderComponent {
    // Values are fixed — serialized by index, and PhysicsWorld switches on them. Capsule's axis
    // is Y (its height runs along local up). ConvexHull / Mesh cook a shape from the entity's
    // RenderableComponent geometry (#185 PR 6): ConvexHull works on any body; Mesh is a
    // triangle mesh and PhysX only allows it on static/kinematic bodies (a Mesh collider with a
    // non-kinematic Rigidbody falls back to a convex hull).
    enum class Shape { Box = 0, Sphere = 1, Capsule = 2, ConvexHull = 3, Mesh = 4 };
    Shape Kind = Shape::Box;

    // Box/Sphere/Capsule only. Per-shape meaning when non-zero: Box -> the three half-extents;
    // Sphere -> .x is the radius; Capsule -> .x is the radius, .y is the half-height of the
    // cylindrical section. All-zero means auto-derive a box from the entity's render bounds
    // (see above). Ignored by ConvexHull / Mesh, which take their size from the mesh + scale.
    glm::vec3 HalfExtents{0.0f};

    // Shape centre offset from the entity origin, entity-local space.
    glm::vec3 Center{0.0f};

    // A trigger reports overlaps but doesn't block movement. Built as a PhysX trigger shape
    // (non-blocking); enter/stay/exit event dispatch is #185 PR 5.
    bool IsTrigger = false;

    // Surface response (#185 PR 7). Bounciness is restitution: 0 = dead stop, 1 = no energy
    // lost. Friction is the sliding (dynamic) coefficient, StaticFriction what it takes to
    // start sliding (0 = ice). PhysicsWorld shares one PxMaterial per distinct combination.
    float Bounciness = 0.0f;
    float Friction   = 0.6f;
    // #170 / #204 - Unity's Physic Material: separate static friction, and how two touching
    // colliders' values combine (PxCombineMode order: 0 Average, 1 Minimum, 2 Multiply,
    // 3 Maximum). When the two sides disagree, the higher mode wins (Maximum > Multiply > ...).
    float StaticFriction = 0.6f;
    int   FrictionCombine = 0;
    int   BounceCombine = 0;
    // #170 - a shared .physicmaterial asset (project-relative). When set and readable, its values
    // replace the five surface fields above for the PhysX shape.
    std::string Material;
};

// Makes a collider entity a *dynamic* PhysX body while playing (#185 PR 4) instead of the
// static actor a lone ColliderComponent gets: it falls, tumbles, and is pushed around, and its
// simulated pose is written back to the TransformComponent every frame (Play -> Stop restores
// the authored pose from the scene snapshot, like every other Play-mode change). Needs a
// ColliderComponent for its shape — a Rigidbody with no Collider does nothing. Registered
// through the reflection system (#184), so its Inspector section, serialization and Add
// Component entry are all generated.
struct RigidbodyComponent {
    float Mass = 1.0f;               // kg; ignored when kinematic
    bool  UseGravity = true;         // when false the body still collides but doesn't fall
    bool  IsKinematic = false;       // pose driven from TransformComponent each frame, not by forces
    glm::vec3 InitialVelocity{0.0f}; // linear velocity applied once, on Play-mode entry
    float LinearDamping = 0.05f;     // per-second velocity bleed (0 = frictionless drift)
    float AngularDamping = 0.05f;
    // #185 PR 9 — swept CCD for this body, so a fast small object can't tunnel a thin wall.
    // Costs a little; leave off for slow / large bodies.
    bool  ContinuousCollision = false;
    // #185 hardening — per-axis constraints (PxRigidDynamicLockFlag). Freeze linear motion or
    // rotation on any world axis: e.g. lock rotation X+Z to keep a barrel upright, or lock
    // position Y to pin a body to a horizontal plane. Ignored while Kinematic.
    bool  FreezePositionX = false, FreezePositionY = false, FreezePositionZ = false;
    bool  FreezeRotationX = false, FreezeRotationY = false, FreezeRotationZ = false;
    // #168 - how the rendered pose follows the fixed-rate simulation between physics steps:
    // 0 None (snaps to the last step - judders above the physics rate), 1 Interpolate (blends
    // the last two steps, one step behind, smooth), 2 Extrapolate (predicts from velocity, no
    // lag, can overshoot on impact).
    int   Interpolation = 1;
};

// A PhysX joint constraining this entity's body to another (or to a fixed world frame) while
// playing (#185 PR 11). Needs a RigidbodyComponent on this entity; the other end is the entity
// whose OrderComponent value is ConnectedOrder (also needs a Rigidbody), or the world when
// ConnectedOrder < 0. Hand-serialised like ColliderComponent (a joint's "other end" isn't a
// plain reflectable field). Play -> Stop restores the authored scene as usual.
struct JointComponent {
    enum class Type { Fixed = 0, Hinge = 1, Ball = 2, Slider = 3, Distance = 4 };
    Type Kind = Type::Fixed;
    int  ConnectedOrder = -1;        // OrderComponent.Value of the other body; <0 = world
    glm::vec3 Anchor{0.0f};          // joint point, this entity's local space
    glm::vec3 Axis{1.0f, 0.0f, 0.0f}; // hinge / slider axis, this entity's local space
    float BreakForce  = 0.0f;        // 0 = unbreakable
    float BreakTorque = 0.0f;
    // Optional motion limits. Hinge: LimitLower/Upper are degrees about Axis. Slider: units
    // along Axis. Distance: LimitLower = min separation, LimitUpper = max. Ignored by Fixed/Ball.
    bool  UseLimit   = false;
    float LimitLower = -45.0f;
    float LimitUpper =  45.0f;
};
