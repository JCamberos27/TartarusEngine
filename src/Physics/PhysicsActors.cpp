#include "PhysicsInternal.h"
#include "Core/Paths.h"

#include <cctype>

namespace {
// The legacy AABB collider size (App/DebugLineGather.cpp's AutoBoxWorld, kept in step): the entity's
// render bounds scaled by its transform, or a plain unit box for a mesh-less entity. Returned
// as centre + half-extents in world space, axis-aligned.
void AutoBoxWorld(const entt::registry& reg, entt::entity e, const TransformComponent& t,
                  glm::vec3& outCenter, glm::vec3& outHalf) {
    const auto* r = reg.try_get<RenderableComponent>(e);
    if (const Model* m = r ? RenderAssetsOf(reg).Get(r->ModelId) : nullptr) {
        glm::vec3 a = t.Position + m->BoundsMin() * t.Scale;
        glm::vec3 b = t.Position + m->BoundsMax() * t.Scale;
        outCenter = 0.5f * (a + b);
        outHalf   = 0.5f * glm::abs(b - a); // abs guards a negative Scale flipping the corners
    } else {
        outCenter = t.Position;
        outHalf   = 0.5f * glm::abs(t.Scale);
    }
}

// Cook a convex hull / triangle mesh straight into PxPhysics (immediate insertion — no
// serialize round-trip). Returns null on failure (empty geometry, cook rejected).
PxConvexMesh* CookConvex(PxPhysics& physics, const std::vector<glm::vec3>& verts) {
    if (verts.size() < 4) return nullptr;
    PxConvexMeshDesc d;
    d.points.count  = (PxU32)verts.size();
    d.points.stride = sizeof(glm::vec3);
    d.points.data   = verts.data();
    d.flags         = PxConvexFlag::eCOMPUTE_CONVEX;
    d.vertexLimit   = (PxU16)255; // PhysX hull cap; a denser source is decimated to fit
    PxCookingParams params(physics.getTolerancesScale());
    return PxCreateConvexMesh(params, d, physics.getPhysicsInsertionCallback());
}
PxTriangleMesh* CookTriangle(PxPhysics& physics, const std::vector<glm::vec3>& verts,
                             const std::vector<unsigned int>& indices) {
    if (verts.size() < 3 || indices.size() < 3) return nullptr;
    PxTriangleMeshDesc d;
    d.points.count     = (PxU32)verts.size();
    d.points.stride    = sizeof(glm::vec3);
    d.points.data      = verts.data();
    d.triangles.count  = (PxU32)(indices.size() / 3);
    d.triangles.stride = 3 * sizeof(unsigned int);
    d.triangles.data   = indices.data();
    PxCookingParams params(physics.getTolerancesScale());
    return PxCreateTriangleMesh(params, d, physics.getPhysicsInsertionCallback());
}

// One PxMaterial per distinct (friction, static friction, bounciness, combine modes), values
// rounded to 1/100 so a slider wobble doesn't spawn hundreds (#185 PR 7, #170 / #204).
PxMaterial* GetMaterial(PhysicsState& s, const ColliderComponent& c) {
    const float friction   = std::max(0.0f, c.Friction);
    const float staticFr   = std::max(0.0f, c.StaticFriction);
    const float bounciness = std::min(1.0f, std::max(0.0f, c.Bounciness));
    const int frictionCombine = std::clamp(c.FrictionCombine, 0, 3);
    const int bounceCombine   = std::clamp(c.BounceCombine, 0, 3);
    const long long key = (long long)std::lround(friction * 100.0f) |
                          ((long long)std::lround(staticFr * 100.0f) << 16) |
                          ((long long)std::lround(bounciness * 100.0f) << 32) |
                          ((long long)frictionCombine << 48) | ((long long)bounceCombine << 52);
    auto it = s.materialCache.find(key);
    if (it != s.materialCache.end()) return it->second;
    PxMaterial* m = s.physics->createMaterial(staticFr, friction, bounciness);
    if (!m) return s.defaultMaterial; // (PhysX out of memory: the default rather than a null to dereference)
    // PxCombineMode is eAVERAGE, eMIN, eMULTIPLY, eMAX - the order ColliderComponent stores.
    m->setFrictionCombineMode((PxCombineMode::Enum)frictionCombine);
    m->setRestitutionCombineMode((PxCombineMode::Enum)bounceCombine);
    s.materialCache.emplace(key, m);
    return m;
}
} // namespace

namespace {
struct BuildCounts { int statics = 0, dynamic = 0, kinematic = 0, skipped = 0; };

// One entity's actor: built (or skipped, with a count) and recorded as handled either way, so it isn't retried every frame.
void BuildOne(PhysicsState& s, const World& world, entt::entity e, PhysicMaterialReads& materialReads, BuildCounts& n) {
    s.handled.Insert(e);
    if (const auto* order = world.Registry.try_get<const OrderComponent>(e)) s.orderByEntity[entt::to_integral(e)] = order->Value;
    // #114 — world space: a collider on a child entity used to be built at its LOCAL
    // offset from the world origin.
    const TransformComponent t = world.WorldSpaceTransform(e);
    const auto& c  = world.Registry.get<const ColliderComponent>(e);
    const auto* rb = world.Registry.try_get<const RigidbodyComponent>(e); // null => static (PR 2)

    const PxShapeFlags flags = c.IsTrigger
        ? (PxShapeFlag::eTRIGGER_SHAPE | PxShapeFlag::eSCENE_QUERY_SHAPE)
        : (PxShapeFlag::eSIMULATION_SHAPE | PxShapeFlag::eSCENE_QUERY_SHAPE);

    PxTransform actorPose(PxIdentity);
    PxTransform shapeLocal(PxIdentity);
    PxShape* shape = nullptr;
    PxMaterial* mat = GetMaterial(s, ResolvePhysicMaterial(c, &materialReads)); // #185 PR 7, #170 combine modes + Physic Material asset
    if (!mat) { ++n.skipped; return; }
    auto make = [&](const PxGeometry& g) {
        shape = s.physics->createShape(g, *mat, /*isExclusive=*/true, flags);
    };

    const float sx = std::abs(t.Scale.x), sy = std::abs(t.Scale.y), sz = std::abs(t.Scale.z);
    const bool meshKind = (c.Kind == ColliderComponent::Shape::ConvexHull ||
                           c.Kind == ColliderComponent::Shape::Mesh);

    if (meshKind) {
        // Cook a hull / triangle mesh from the entity's render geometry (#185 PR 6).
        const auto* rc = world.Registry.try_get<const RenderableComponent>(e);
        std::vector<glm::vec3> verts;
        std::vector<unsigned int> idx;
        const Model* rcModel = rc ? world.ModelOf(*rc) : nullptr;
        if (rcModel) rcModel->CollisionGeometry(verts, idx);
        if (verts.size() < 4) {
            Log::Warn("PhysX: " + EntityLogRef(world.Registry, e) +
                      " has a mesh collider but no usable mesh — skipped.", EntityLogContext(world.Registry, e));
            ++n.skipped;
            return;
        }
        actorPose  = PxTransform(ToPx(t.Position), QuatToPx(t.Rotation));
        shapeLocal = PxTransform(ToPx(c.Center));
        const PxMeshScale meshScale(ToPx(glm::abs(t.Scale)));

        // A triangle mesh can't be on a non-kinematic dynamic body (PhysX restriction) —
        // fall back to a convex hull for that case.
        const bool dynamicNonKin = rb && !rb->IsKinematic;
        const bool useTriangle = (c.Kind == ColliderComponent::Shape::Mesh) && !dynamicNonKin;
        if (c.Kind == ColliderComponent::Shape::Mesh && dynamicNonKin)
            Log::Warn("PhysX: " + EntityLogRef(world.Registry, e) +
                      " — a triangle-mesh collider can't be dynamic; using a convex hull.", EntityLogContext(world.Registry, e));

        // Cook once per model for the editor session (#185 PR 12, #167). A cooked mesh is
        // scale-independent (scale rides on the geometry's PxMeshScale), so the key is the
        // model's identity: path, file timestamp and geometry size, which all change when
        // the model is reimported.
        std::string key = rcModel ? rcModel->Path() : std::string();
        {
            std::error_code ec;
            const auto stamp = std::filesystem::last_write_time(key, ec);
            key += "|" + std::to_string(ec ? 0 : (long long)stamp.time_since_epoch().count()) +
                   "|" + std::to_string(verts.size()) + "|" + std::to_string(idx.size());
        }
        if (useTriangle) {
            PxTriangleMesh*& tm = s.triangleCache[key];
            if (!tm) tm = CookTriangle(*s.physics, verts, idx);
            if (!tm) { s.triangleCache.erase(key); ++n.skipped; return; }
            make(PxTriangleMeshGeometry(tm, meshScale));
        } else {
            PxConvexMesh*& cm = s.convexCache[key];
            if (!cm) cm = CookConvex(*s.physics, verts);
            if (!cm) {
                s.convexCache.erase(key);
                // Better a rough box than no collider at all (#185 hardening).
                glm::vec3 center, half;
                AutoBoxWorld(world.Registry, e, t, center, half);
                if (half.x <= 0.0f || half.y <= 0.0f || half.z <= 0.0f) { ++n.skipped; return; }
                Log::Warn("PhysX: " + EntityLogRef(world.Registry, e) +
                          " — convex cook failed (mesh too dense) — using a bounds box.", EntityLogContext(world.Registry, e));
                actorPose  = PxTransform(ToPx(t.Position), QuatToPx(t.Rotation));
                shapeLocal = PxTransform(ToPx(center - t.Position));
                make(PxBoxGeometry(ToPx(half)));
            } else {
                make(PxConvexMeshGeometry(cm, meshScale));
            }
        }
    } else if (c.HalfExtents == glm::vec3(0.0f)) {
        // Auto: an axis-aligned box the size of the render bounds.
        glm::vec3 center, half;
        AutoBoxWorld(world.Registry, e, t, center, half);
        if (half.x <= 0.0f || half.y <= 0.0f || half.z <= 0.0f) { ++n.skipped; return; }
        make(PxBoxGeometry(ToPx(half)));
        // Pose at the entity origin (with its rotation) and the box's local offset as the
        // shape pose — for dynamic bodies so the simulated pose writes straight back to
        // TransformComponent, and (#115) for statics too: they used an unrotated box at the
        // AABB centre, so a box rotated into a ramp/wall collided as an axis-aligned block
        // that didn't match what was drawn.
        actorPose  = PxTransform(ToPx(t.Position), QuatToPx(t.Rotation));
        shapeLocal = PxTransform(ToPx(center - t.Position));
    } else {
        actorPose  = PxTransform(ToPx(t.Position), QuatToPx(t.Rotation));
        shapeLocal = PxTransform(ToPx(c.Center));
        switch (c.Kind) {
            case ColliderComponent::Shape::Box: {
                glm::vec3 h = c.HalfExtents * glm::abs(t.Scale);
                if (h.x <= 0.0f || h.y <= 0.0f || h.z <= 0.0f) { ++n.skipped; return; }
                make(PxBoxGeometry(ToPx(h)));
                break;
            }
            case ColliderComponent::Shape::Sphere: {
                float r = c.HalfExtents.x * std::max({sx, sy, sz});
                if (r <= 0.0f) { ++n.skipped; return; }
                make(PxSphereGeometry(r));
                break;
            }
            case ColliderComponent::Shape::Capsule: {
                // PhysX capsules run along local X; author them along Y by rotating the shape
                // 90 deg about Z. Radius = max horizontal scale, half-height = vertical.
                float r  = c.HalfExtents.x * std::max(sx, sz);
                float hh = c.HalfExtents.y * sy;
                if (r <= 0.0f || hh <= 0.0f) { ++n.skipped; return; }
                shapeLocal = shapeLocal * PxTransform(PxQuat(PxHalfPi, PxVec3(0, 0, 1)));
                make(PxCapsuleGeometry(r, hh));
                break;
            }
            default: break; // ConvexHull / Mesh handled above (meshKind)
        }
    }
    if (!shape) { ++n.skipped; return; }
    shape->setLocalPose(shapeLocal);

    // #185 PR 8 — stamp the layer (word1) so EngineFilterShader can apply the matrix.
    const auto* lc = world.Registry.try_get<const LayerComponent>(e);
    const PxU32 layer = (lc && lc->Layer >= 0 && lc->Layer < 32) ? (PxU32)lc->Layer : 0u;
    shape->setSimulationFilterData(PxFilterData(1u << layer, layer, 0u, 0u));

    if (!rb) {
        PxRigidStatic* a = s.physics->createRigidStatic(actorPose);
        if (!a) { shape->release(); ++n.skipped; return; }
        a->attachShape(*shape);
        a->userData = EntityToUserData(e);
        shape->release();
        s.scene->addActor(*a);
        s.staticByEntity[entt::to_integral(e)] = a; // #185 hardening — ActorFor finds statics
        ++n.statics;
        return;
    }

    PxRigidDynamic* b = s.physics->createRigidDynamic(actorPose);
    if (!b) { shape->release(); ++n.skipped; return; }
    b->attachShape(*shape);
    // #169 - ProjectSettings' Solver Iterations was stored and shown but never applied.
    b->setSolverIterationCounts((PxU32)std::clamp(ProjectSettings::Physics().SolverIterations, 1, 255));
    b->userData = EntityToUserData(e);
    shape->release();
    if (!c.IsTrigger) // setMassAndUpdateInertia needs a simulation shape
        PxRigidBodyExt::setMassAndUpdateInertia(*b, rb->Mass > 0.0f ? rb->Mass : 1.0f);
    b->setLinearDamping(std::max(0.0f, rb->LinearDamping));
    b->setAngularDamping(std::max(0.0f, rb->AngularDamping));
    b->setActorFlag(PxActorFlag::eDISABLE_GRAVITY, !rb->UseGravity);
    if (rb->ContinuousCollision && !rb->IsKinematic)
        b->setRigidBodyFlag(PxRigidBodyFlag::eENABLE_CCD, true); // #185 PR 9
    if (rb->IsKinematic) {
        b->setRigidBodyFlag(PxRigidBodyFlag::eKINEMATIC, true);
        s.kinematics.push_back({b, e});
        s.moved.Add(e); // its first target, at the next kinematic update
        ++n.kinematic;
    } else {
        b->setLinearVelocity(ToPx(rb->InitialVelocity));
        // #185 hardening — per-axis constraints.
        PxRigidDynamicLockFlags lock = PxRigidDynamicLockFlags(0);
        if (rb->FreezePositionX) lock |= PxRigidDynamicLockFlag::eLOCK_LINEAR_X;
        if (rb->FreezePositionY) lock |= PxRigidDynamicLockFlag::eLOCK_LINEAR_Y;
        if (rb->FreezePositionZ) lock |= PxRigidDynamicLockFlag::eLOCK_LINEAR_Z;
        if (rb->FreezeRotationX) lock |= PxRigidDynamicLockFlag::eLOCK_ANGULAR_X;
        if (rb->FreezeRotationY) lock |= PxRigidDynamicLockFlag::eLOCK_ANGULAR_Y;
        if (rb->FreezeRotationZ) lock |= PxRigidDynamicLockFlag::eLOCK_ANGULAR_Z;
        if (lock) b->setRigidDynamicLockFlags(lock);
        s.dynamics.push_back({b, e});
        ++n.dynamic;
    }
    s.bodyByEntity[entt::to_integral(e)] = b; // #185 PR 7 — force API + read-back lookup
    s.scene->addActor(*b);
}
} // namespace

namespace PhysicsWorld::detail {
// `only` / `count` (#166 / #201): build just these entities - ones spawned, re-activated or given a Collider while
// playing (see SyncEntities). Null = every active collider (Play-enter).
void BuildActors(PhysicsState& s, const World& world, const entt::entity* only, std::size_t count) {
    BuildCounts n;
    PhysicMaterialReads materialReads; // each Physic Material file read once, not once per collider using it
    if (only) {
        for (std::size_t i = 0; i < count; ++i) BuildOne(s, world, only[i], materialReads, n);
    } else {
        for (entt::entity e : world.Registry.view<const TransformComponent, const ColliderComponent>(entt::exclude<InactiveTag>))
            BuildOne(s, world, e, materialReads, n);
    }
    int statics = n.statics, dynamic = n.dynamic, kinematic = n.kinematic, skipped = n.skipped;

    std::string msg = "PhysX: " + std::string(only ? "added " : "") + std::to_string(statics) + " static, " +
                      std::to_string(dynamic) + " dynamic, " + std::to_string(kinematic) + " kinematic collider(s)";
    if (skipped) msg += "; " + std::to_string(skipped) + " skipped (degenerate size)";
    Log::Info(msg + (only ? " while playing." : "."));
}
} // namespace PhysicsWorld::detail

namespace {
// #166 / #201 - drops one entity's actor from the scene, with
// all the per-body bookkeeping that points at it.
void RemoveActor(PhysicsState& s, std::uint32_t id) {
    s.handled.Erase(static_cast<entt::entity>(id));
    PxRigidActor* actor = nullptr;
    if (auto it = s.bodyByEntity.find(id); it != s.bodyByEntity.end()) {
        PxRigidDynamic* b = it->second;
        actor = b;
        s.bodyByEntity.erase(it);
        auto drop = [b](std::vector<std::pair<PxRigidDynamic*, entt::entity>>& v) {
            v.erase(std::remove_if(v.begin(), v.end(), [b](const auto& p) { return p.first == b; }), v.end());
        };
        drop(s.dynamics);
        drop(s.kinematics);
        s.prevPose.Erase(b);
        s.settled.erase(b);
        s.kinematicFramePose.Erase(b);
        s.preStepVel.Erase(b);
        if (s.playerGround == b) s.playerGround = nullptr;
    } else if (auto st = s.staticByEntity.find(id); st != s.staticByEntity.end()) {
        actor = st->second;
        s.staticByEntity.erase(st);
    }
    if (!actor) return;
    // The game still hears about the pairs that end because an actor went away.
    for (auto it = s.triggerOverlaps.begin(); it != s.triggerOverlaps.end();) {
        if (it->first == id || it->second == id) {
            PushTriggerEvent(s, TriggerEvent::Exit, it->first, it->second);
            it = s.triggerOverlaps.erase(it);
        } else {
            ++it;
        }
    }
    if (const auto pt = std::find(s.playerTriggers.begin(), s.playerTriggers.end(), id); pt != s.playerTriggers.end()) {
        s.playerTriggers.erase(pt);
        PushTriggerEvent(s, TriggerEvent::Exit, id, kPlayerEntity);
    }
    s.scene->removeActor(*actor);
    actor->release();
}
} // namespace

namespace {
// Phase 5j: the registry's signals tell the sync which entities to look at. A handler only marks (the component is
// whatever it is by the time the sync runs), and ignores a registry that isn't the one the physics world was synced to.
// Connected once per registry (SyncMarker in its context says so: it goes when the registry is replaced, as the
// connections do); left connected after Destroy, where the handlers do nothing for want of a physics world.
struct SyncMarker {};

PhysicsState* SyncTarget(entt::registry& r) {
    PhysicsState* s = g_State;
    return s && s->registry == &r ? s : nullptr;
}
bool WantsActor(const entt::registry& r, entt::entity e) {
    return r.valid(e) && r.all_of<TransformComponent, ColliderComponent>(e) && !r.all_of<InactiveTag>(e);
}
void OnColliderAdded(entt::registry& r, entt::entity e) { if (PhysicsState* s = SyncTarget(r)) s->dirty.Add(e); }
// A collider, rigidbody or layer changed (or went): the actor, if there is one, is stale and is built again.
void OnActorInputChanged(entt::registry& r, entt::entity e) {
    PhysicsState* s = SyncTarget(r);
    if (s && s->handled.Has(e)) { s->dirty.Add(e); s->rebuild.Add(e); }
}
void OnColliderRemoved(entt::registry& r, entt::entity e) {
    PhysicsState* s = SyncTarget(r);
    if (s && s->handled.Has(e)) s->dirty.Add(e);
}
void OnInactiveAdded(entt::registry& r, entt::entity e) { OnColliderRemoved(r, e); }
void OnInactiveRemoved(entt::registry& r, entt::entity e) {
    PhysicsState* s = SyncTarget(r);
    if (s && r.all_of<ColliderComponent>(e)) s->dirty.Add(e); // active again: built if it was not
}
void OnTransformAdded(entt::registry& r, entt::entity e) { OnInactiveRemoved(r, e); }
void OnTransformRemoved(entt::registry& r, entt::entity e) { OnColliderRemoved(r, e); }
void OnTransformWritten(entt::registry& r, entt::entity e) {
    PhysicsState* s = SyncTarget(r);
    if (s && !s->kinematics.empty()) s->moved.Add(e);
}

void ConnectSignals(entt::registry& r) {
    r.on_construct<ColliderComponent>().connect<&OnColliderAdded>();
    r.on_update<ColliderComponent>().connect<&OnActorInputChanged>();
    r.on_destroy<ColliderComponent>().connect<&OnColliderRemoved>();
    r.on_construct<RigidbodyComponent>().connect<&OnActorInputChanged>();
    r.on_update<RigidbodyComponent>().connect<&OnActorInputChanged>();
    r.on_destroy<RigidbodyComponent>().connect<&OnActorInputChanged>();
    r.on_construct<LayerComponent>().connect<&OnActorInputChanged>();
    r.on_update<LayerComponent>().connect<&OnActorInputChanged>();
    r.on_destroy<LayerComponent>().connect<&OnActorInputChanged>();
    r.on_construct<InactiveTag>().connect<&OnInactiveAdded>();
    r.on_destroy<InactiveTag>().connect<&OnInactiveRemoved>();
    r.on_construct<TransformComponent>().connect<&OnTransformAdded>();
    r.on_destroy<TransformComponent>().connect<&OnTransformRemoved>();
    r.on_update<TransformComponent>().connect<&OnTransformWritten>();
    r.ctx().emplace<SyncMarker>();
}
} // namespace

namespace PhysicsWorld::detail {
// #166 / #201 - keeps the PhysX scene in step with the World while playing: actors go away for
// entities that were destroyed, deactivated or lost their Collider, and are built for ones that
// were spawned, re-activated or given a Collider. (Before, Play-enter was the only sync, so a
// deleted or deactivated object left an invisible collider behind and a duplicated one fell
// through nothing.)
//
// Phase 5j: event-driven. The registry's signals (above) mark the entities that changed; this looks at those only,
// removals first (an entity index recycled in the same frame must lose its old actor before the new one is built),
// then builds. The full pass, which walks every handled entity and every collider, runs on the first frame, after a scene
// load (World::SceneLoads) and when the registry has been replaced.
void SyncEntities(PhysicsState& s, World& world) {
    entt::registry& reg = world.Registry;
    bool full = s.fullSync;
    if (s.registry != &reg || !reg.ctx().contains<SyncMarker>()) {
        if (!reg.ctx().contains<SyncMarker>()) ConnectSignals(reg);
        s.registry = &reg;
        full = true;
    }
    if (world.SceneLoads != s.sceneLoads) {
        s.sceneLoads = world.SceneLoads;
        full = true;
    }
    if (full) {
        s.dirty.Clear();
        s.rebuild.Clear();
        for (entt::entity e : s.handled.Slots) // (RemoveActor clears the slot it is walking from: the entity is copied out)
            if (e != entt::null && !WantsActor(reg, e)) RemoveActor(s, entt::to_integral(e));
        s.syncScratch.clear();
        for (entt::entity e : reg.view<const TransformComponent, const ColliderComponent>(entt::exclude<InactiveTag>))
            if (!s.handled.Has(e)) s.syncScratch.push_back(e);
        if (!s.syncScratch.empty()) BuildActors(s, world, s.syncScratch.data(), s.syncScratch.size());
        s.fullSync = false;
        return;
    }
    std::vector<entt::entity>& dirty = s.dirty.List;
    if (dirty.empty()) return;
    std::sort(dirty.begin(), dirty.end()); // a batch builds in entity order, whatever order the events came in
    for (entt::entity e : dirty)
        if (s.handled.Has(e) && (s.rebuild.Has(e) || !WantsActor(reg, e))) RemoveActor(s, entt::to_integral(e));
    s.syncScratch.clear();
    for (entt::entity e : dirty)
        if (!s.handled.Has(e) && WantsActor(reg, e)) s.syncScratch.push_back(e);
    s.dirty.Clear();
    s.rebuild.Clear();
    if (!s.syncScratch.empty()) BuildActors(s, world, s.syncScratch.data(), s.syncScratch.size());
}
} // namespace PhysicsWorld::detail

namespace PhysicsWorld::detail {
PxRigidActor* ActorFor(const PhysicsState& s, std::uint32_t entity) {
    if (auto it = s.bodyByEntity.find(entity); it != s.bodyByEntity.end()) return it->second;
    if (auto st = s.staticByEntity.find(entity); st != s.staticByEntity.end()) return st->second;
    return nullptr;
}
} // namespace PhysicsWorld::detail

namespace PhysicsWorld {
void AddExplosionForce(const float center[3], float radius, float strength, float upwardBias) {
    detail::FinishStep(); // not while a step simulates (BeginStep)
    if (!g_State || radius <= 0.0f) return;
    const PxVec3 c(center[0], center[1], center[2]);
    for (auto& kv : g_State->bodyByEntity) {
        PxRigidDynamic* b = kv.second;
        if (b->getRigidBodyFlags() & PxRigidBodyFlag::eKINEMATIC) continue;
        PxVec3 d = b->getGlobalPose().p - c;
        const float dist = d.magnitude();
        if (dist > radius) continue;
        const float falloff = 1.0f - dist / radius;
        PxVec3 dir = (dist > 1e-4f) ? (d / dist) : PxVec3(0.0f, 1.0f, 0.0f);
        dir.y += upwardBias;
        dir.normalize();
        b->addForce(dir * (strength * falloff), PxForceMode::eIMPULSE, /*autowake=*/true);
    }
}
float AddImpulseAtPoint(unsigned entity, const float impulse[3], const float worldPos[3], float maxSpeed) {
    detail::FinishStep(); // not while a step simulates (BeginStep)
    if (!g_State) return 0.0f;
    auto it = g_State->bodyByEntity.find(entity);
    if (it == g_State->bodyByEntity.end()) return 0.0f;
    PxRigidDynamic* b = it->second;
    if (b->getRigidBodyFlags() & PxRigidBodyFlag::eKINEMATIC) return 0.0f;
    PxVec3 j(impulse[0], impulse[1], impulse[2]);
    float len = j.magnitude();
    if (!(len > 0.0f)) return 0.0f;
    if (maxSpeed > 0.0f) {
        const float cap = maxSpeed * std::max(b->getMass(), 0.01f);
        if (len > cap) { j *= cap / len; len = cap; }
    }
    PxRigidBodyExt::addForceAtPos(*b, j, PxVec3(worldPos[0], worldPos[1], worldPos[2]), PxForceMode::eIMPULSE, true);
    return len;
}
void SetActorPose(unsigned entity, const float posXYZ[3], const float rotationXYZW[4], bool zeroVelocity) {
    detail::FinishStep(); // not while a step simulates (BeginStep)
    if (!g_State) return;
    const glm::quat rotation(rotationXYZW[3], rotationXYZW[0], rotationXYZW[1], rotationXYZW[2]);
    const PxTransform pose(PxVec3(posXYZ[0], posXYZ[1], posXYZ[2]),
                           QuatToPx(rotation));
    if (auto it = g_State->bodyByEntity.find(entity); it != g_State->bodyByEntity.end()) {
        PxRigidDynamic* b = it->second;
        if (b->getRigidBodyFlags() & PxRigidBodyFlag::eKINEMATIC) {
            b->setKinematicTarget(pose);
        } else {
            b->setGlobalPose(pose, /*autowake=*/true);
            if (zeroVelocity) { b->setLinearVelocity(PxVec3(0.0f)); b->setAngularVelocity(PxVec3(0.0f)); }
        }
        return;
    }
    if (auto st = g_State->staticByEntity.find(entity); st != g_State->staticByEntity.end())
        st->second->setGlobalPose(pose);
}

int RefreshPhysicMaterial(const World& world, const std::string& absPath) {
    detail::FinishStep(); // not while a step simulates (BeginStep)
    if (!g_State || absPath.empty()) return 0;
    PhysicsState& s = *g_State;
    auto key = [](const std::string& p) {
        std::string k = std::filesystem::path(p).lexically_normal().generic_string();
        std::transform(k.begin(), k.end(), k.begin(), [](unsigned char ch) { return (char)std::tolower(ch); });
        return k;
    };
    const std::string changed = key(absPath);
    int n = 0;
    PhysicMaterialReads reads;
    std::vector<PxShape*> shapes;
    auto view = world.Registry.view<const ColliderComponent>(entt::exclude<InactiveTag>);
    for (entt::entity e : view) {
        const ColliderComponent& c = view.get<const ColliderComponent>(e);
        if (c.Material.empty() || key(ProjectPaths::Resolve(c.Material)) != changed) continue;
        PxRigidActor* a = detail::ActorFor(s, entt::to_integral(e));
        if (!a) continue;
        PxMaterial* mat = GetMaterial(s, ResolvePhysicMaterial(c, &reads)); // the file as it is now (read once)
        shapes.resize(a->getNbShapes());
        a->getShapes(shapes.data(), static_cast<PxU32>(shapes.size()));
        for (PxShape* sh : shapes) sh->setMaterials(&mat, 1);
        ++n;
    }
    if (n) Log::Info("Physic Material re-applied to " + std::to_string(n) + " collider(s) in the running world: " + absPath);
    return n;
}
} // namespace PhysicsWorld
