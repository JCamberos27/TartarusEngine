#include "PhysicsInternal.h"
#include "Jobs.h"

namespace PhysicsWorld {
namespace {
// Whether a query drops `actor`: the Player's own capsule never answers a scene query.
bool PolicyRejects(const PxRigidActor* actor) {
    return actor && g_State && actor == PlayerActor();
}

// Drop the Player capsule from scene queries — a "from the player" ray/sweep almost never
// wants to hit itself, and its shape sits right on the query origin (#185 hardening).
struct ExcludeActorFilter : PxQueryFilterCallback {
    PxQueryHitType::Enum preFilter(const PxFilterData&, const PxShape* shape, const PxRigidActor* actor,
                                   PxHitFlags&) override {
        if (shape && (shape->getFlags() & PxShapeFlag::eTRIGGER_SHAPE)) return PxQueryHitType::eNONE; // triggers aren't solid
        return PolicyRejects(actor) ? PxQueryHitType::eNONE : PxQueryHitType::eBLOCK;
    }
    PxQueryHitType::Enum postFilter(const PxFilterData&, const PxQueryHit&, const PxShape*,
                                    const PxRigidActor*) override {
        return PxQueryHitType::eBLOCK;
    }
};

// A block hit (ray or sweep) into the API's RaycastHit.
template <typename HitT>
void FillHit(const HitT& b, RaycastHit& outHit) {
    outHit.Hit = true;
    outHit.Distance = b.distance;
    outHit.Point[0]  = b.position.x; outHit.Point[1]  = b.position.y; outHit.Point[2]  = b.position.z;
    outHit.Normal[0] = b.normal.x;   outHit.Normal[1] = b.normal.y;   outHit.Normal[2] = b.normal.z;
    outHit.Entity = b.actor ? UserDataToEntity(b.actor->userData) : outHit.Entity;
}
} // namespace
} // namespace PhysicsWorld

namespace PhysicsWorld::detail {
const PxRigidActor* PlayerActor() {
    if (!g_State) return nullptr;
    return g_State->playerBody ? g_State->playerBody->Actor : nullptr;
}
} // namespace PhysicsWorld::detail

namespace PhysicsWorld {
bool Raycast(const float origin[3], const float dir[3], float maxDistance, RaycastHit& outHit) {
    outHit = RaycastHit{};
    if (!g_State || !g_State->scene) return false;

    PxVec3 d(dir[0], dir[1], dir[2]);
    const float len = d.magnitude();
    if (len < 1e-8f || maxDistance <= 0.0f) return false;
    d *= (1.0f / len);

    ExcludeActorFilter filter; // the Player is skipped through PolicyRejects
    PxQueryFilterData fd(PxQueryFlag::eSTATIC | PxQueryFlag::eDYNAMIC | PxQueryFlag::ePREFILTER);
    PxRaycastBuffer buf;

    QueryRecord qr; qr.kind = 0;
    qr.origin = PxVec3(origin[0], origin[1], origin[2]);
    qr.dir = d; qr.dist = maxDistance;

    if (!g_State->scene->raycast(PxVec3(origin[0], origin[1], origin[2]), d, maxDistance, buf,
                                 PxHitFlag::eDEFAULT, fd, &filter) || !buf.hasBlock) {
        RecordQuery(qr);
        return false;
    }

    const PxRaycastHit& b = buf.block;
    FillHit(b, outHit);
    qr.hit = true; qr.dist = b.distance;
    qr.hitPoint = b.position; qr.hitNormal = b.normal;
    RecordQuery(qr);
    return true;
}
} // namespace PhysicsWorld

namespace PhysicsWorld {
namespace {
// ==================================================================================
// #170 — filtered queries: layer mask + trigger interaction, RaycastAll, box / capsule shapes
// ==================================================================================

// Rejects the Player capsule, trigger shapes (unless asked for) and shapes whose layer bit
// (simulation filter word0, stamped at build time) isn't in the mask. `touchMode` turns every
// accepted hit into a touch, for the "all hits" queries.
struct LayerQueryFilter : PxQueryFilterCallback {
    PxU32 mask = 0xFFFFFFFFu;
    bool triggers = true;
    bool touchMode = false;
    PxQueryHitType::Enum preFilter(const PxFilterData&, const PxShape* shape, const PxRigidActor* actor,
                                   PxHitFlags&) override {
        if (PolicyRejects(actor)) return PxQueryHitType::eNONE;
        if (shape) {
            if (!triggers && (shape->getFlags() & PxShapeFlag::eTRIGGER_SHAPE)) return PxQueryHitType::eNONE;
            const PxU32 layerBit = shape->getSimulationFilterData().word0;
            if (layerBit && !(layerBit & mask)) return PxQueryHitType::eNONE;
        }
        return touchMode ? PxQueryHitType::eTOUCH : PxQueryHitType::eBLOCK;
    }
    PxQueryHitType::Enum postFilter(const PxFilterData&, const PxQueryHit&, const PxShape*,
                                    const PxRigidActor*) override {
        return touchMode ? PxQueryHitType::eTOUCH : PxQueryHitType::eBLOCK;
    }
};

LayerQueryFilter MakeFilter(const QueryFilter& f, bool touchMode = false) {
    LayerQueryFilter lf; // the Player is dropped by PolicyRejects
    lf.mask = f.LayerMask;
    lf.triggers = f.HitTriggers != 0;
    lf.touchMode = touchMode;
    return lf;
}
} // namespace
} // namespace PhysicsWorld

namespace PhysicsWorld::detail {
bool NormalizedDir(const float dir[3], PxVec3& out) {
    out = PxVec3(dir[0], dir[1], dir[2]);
    const float len = out.magnitude();
    if (len < 1e-8f) return false;
    out *= 1.0f / len;
    return true;
}

PxQuat ToQuat(const float rotation[4]) {
    if (!rotation) return PxQuat(PxIdentity);
    PxQuat q(rotation[0], rotation[1], rotation[2], rotation[3]);
    return q.magnitudeSquared() > 1e-12f ? q.getNormalized() : PxQuat(PxIdentity);
}
} // namespace PhysicsWorld::detail

namespace PhysicsWorld {
namespace {
bool SweepFiltered(const PxGeometry& geom, const PxTransform& pose, const float dir[3], float maxDistance,
                   const QueryFilter& f, RaycastHit& outHit) {
    outHit = RaycastHit{};
    PxVec3 d;
    if (!g_State || !g_State->scene || maxDistance <= 0.0f || !NormalizedDir(dir, d)) return false;
    LayerQueryFilter lf = MakeFilter(f);
    PxQueryFilterData fd(PxQueryFlag::eSTATIC | PxQueryFlag::eDYNAMIC | PxQueryFlag::ePREFILTER);
    PxSweepBuffer buf;
    if (!g_State->scene->sweep(geom, pose, d, maxDistance, buf, PxHitFlag::eDEFAULT, fd, &lf) || !buf.hasBlock)
        return false;
    FillHit(buf.block, outHit);
    return true;
}
} // namespace
} // namespace PhysicsWorld

namespace PhysicsWorld::detail {
int OverlapFiltered(const PxGeometry& geom, const PxTransform& pose, const QueryFilter& f,
                    unsigned* out, int maxEntities) {
    if (!g_State || !g_State->scene) return 0;
    static thread_local std::vector<PxOverlapHit> hits(256);
    PxOverlapBuffer buf;
    LayerQueryFilter lf = MakeFilter(f, /*touchMode=*/true);
    PxQueryFilterData fd(PxQueryFlag::eSTATIC | PxQueryFlag::eDYNAMIC | PxQueryFlag::ePREFILTER |
                         PxQueryFlag::eNO_BLOCK);
    for (;;) { // grow until PhysX reports every overlap
        buf = PxOverlapBuffer(hits.data(), (PxU32)hits.size());
        if (!g_State->scene->overlap(geom, pose, buf, fd, &lf)) return 0;
        if (buf.getNbTouches() >= (PxU32)hits.size() && hits.size() < 4096) { hits.resize(hits.size() * 2); continue; }
        break;
    }
    int count = 0;
    static thread_local std::vector<unsigned> seen; // (scratch kept between calls: no allocation per query)
    seen.clear();
    for (PxU32 i = 0; i < buf.getNbTouches(); ++i) {
        const PxOverlapHit& h = buf.getTouch(i);
        if (!h.actor) continue;
        const unsigned id = UserDataToEntity(h.actor->userData);
        if (std::find(seen.begin(), seen.end(), id) != seen.end()) continue; // one entry per entity
        seen.push_back(id);
        if (out && count < maxEntities) out[count] = id;
        ++count;
    }
    return count;
}
} // namespace PhysicsWorld::detail

namespace PhysicsWorld {
bool RaycastFiltered(const float origin[3], const float dir[3], float maxDistance, const QueryFilter& f,
                     RaycastHit& outHit) {
    outHit = RaycastHit{};
    PxVec3 d;
    if (!g_State || !g_State->scene || maxDistance <= 0.0f || !NormalizedDir(dir, d)) return false;
    LayerQueryFilter lf = MakeFilter(f);
    PxQueryFilterData fd(PxQueryFlag::eSTATIC | PxQueryFlag::eDYNAMIC | PxQueryFlag::ePREFILTER);
    PxRaycastBuffer buf;
    const PxVec3 o(origin[0], origin[1], origin[2]);
    QueryRecord qr; qr.kind = 0; qr.origin = o; qr.dir = d; qr.dist = maxDistance;
    if (!g_State->scene->raycast(o, d, maxDistance, buf, PxHitFlag::eDEFAULT, fd, &lf) || !buf.hasBlock) {
        RecordQuery(qr);
        return false;
    }
    FillHit(buf.block, outHit);
    qr.hit = true; qr.dist = buf.block.distance; qr.hitPoint = buf.block.position; qr.hitNormal = buf.block.normal;
    RecordQuery(qr);
    return true;
}

int RaycastAll(const float origin[3], const float dir[3], float maxDistance, const QueryFilter& f,
               RaycastHit* out, int maxHits) {
    PxVec3 d;
    if (!g_State || !g_State->scene || maxDistance <= 0.0f || !NormalizedDir(dir, d)) return 0;
    static thread_local std::vector<PxRaycastHit> hits(256);
    PxRaycastBuffer buf;
    LayerQueryFilter lf = MakeFilter(f, /*touchMode=*/true);
    PxQueryFilterData fd(PxQueryFlag::eSTATIC | PxQueryFlag::eDYNAMIC | PxQueryFlag::ePREFILTER |
                         PxQueryFlag::eNO_BLOCK);
    for (;;) { // grow until PhysX reports every hit
        buf = PxRaycastBuffer(hits.data(), (PxU32)hits.size());
        g_State->scene->raycast(PxVec3(origin[0], origin[1], origin[2]), d, maxDistance, buf,
                                PxHitFlag::eDEFAULT, fd, &lf);
        if (buf.getNbTouches() >= (PxU32)hits.size() && hits.size() < 4096) { hits.resize(hits.size() * 2); continue; }
        break;
    }
    const PxU32 n = buf.getNbTouches();
    static thread_local std::vector<const PxRaycastHit*> sorted; // (scratch kept between calls)
    sorted.clear();
    sorted.reserve(n);
    for (PxU32 i = 0; i < n; ++i) sorted.push_back(&buf.getTouch(i));
    std::sort(sorted.begin(), sorted.end(), [](const PxRaycastHit* a, const PxRaycastHit* b) { return a->distance < b->distance; });
    for (int i = 0; out && i < (int)sorted.size() && i < maxHits; ++i) {
        out[i] = RaycastHit{};
        FillHit(*sorted[(size_t)i], out[i]);
    }
    return (int)n;
}

bool BoxCast(const float center[3], const float halfExtents[3], const float rotation[4], const float dir[3],
             float maxDistance, const QueryFilter& f, RaycastHit& outHit) {
    outHit = RaycastHit{};
    const PxVec3 he(std::max(halfExtents[0], 1e-4f), std::max(halfExtents[1], 1e-4f), std::max(halfExtents[2], 1e-4f));
    return SweepFiltered(PxBoxGeometry(he), PxTransform(PxVec3(center[0], center[1], center[2]), ToQuat(rotation)),
                         dir, maxDistance, f, outHit);
}

bool CapsuleCast(const float point1[3], const float point2[3], float radius, const float dir[3],
                 float maxDistance, const QueryFilter& f, RaycastHit& outHit) {
    outHit = RaycastHit{};
    if (radius <= 0.0f) return false;
    const PxVec3 a(point1[0], point1[1], point1[2]), b(point2[0], point2[1], point2[2]);
    PxVec3 axis = b - a;
    const float len = axis.magnitude();
    if (len < 1e-5f) return SweepFiltered(PxSphereGeometry(radius), PxTransform(a), dir, maxDistance, f, outHit); // degenerate
    axis *= 1.0f / len;
    // PhysX capsules lie along local +X: rotate X onto the segment.
    const PxVec3 x(1.0f, 0.0f, 0.0f);
    const PxVec3 c = x.cross(axis);
    const float w = 1.0f + x.dot(axis);
    PxQuat q = w < 1e-6f ? PxQuat(PxPi, PxVec3(0.0f, 1.0f, 0.0f)) : PxQuat(c.x, c.y, c.z, w).getNormalized();
    return SweepFiltered(PxCapsuleGeometry(radius, len * 0.5f), PxTransform((a + b) * 0.5f, q),
                         dir, maxDistance, f, outHit);
}

bool SphereCast(const float center[3], float radius, const float dir[3], float maxDistance, const QueryFilter& f,
                RaycastHit& outHit) {
    outHit = RaycastHit{};
    if (radius <= 0.0f) return false;
    return SweepFiltered(PxSphereGeometry(radius), PxTransform(PxVec3(center[0], center[1], center[2])), dir, maxDistance,
                         f, outHit);
}

int OverlapBox(const float center[3], const float halfExtents[3], const float rotation[4], const QueryFilter& f,
               unsigned* out, int maxEntities) {
    const PxVec3 he(std::max(halfExtents[0], 1e-4f), std::max(halfExtents[1], 1e-4f), std::max(halfExtents[2], 1e-4f));
    return OverlapFiltered(PxBoxGeometry(he), PxTransform(PxVec3(center[0], center[1], center[2]), ToQuat(rotation)),
                           f, out, maxEntities);
}

} // namespace PhysicsWorld

// ==================================================================================
// Phase 5k - queued rays: filled by the systems that can wait a frame, answered in one pass (RunQueuedQueries)
// ==================================================================================
namespace PhysicsWorld {
namespace {
std::uint32_t g_QueryGenerations = 0; // across worlds: a ticket from a world that is gone never matches the next one's pass

// A ray's answer, from nothing but the scene: the passes run it on any thread, concurrently with each other (PhysX's
// scene queries read only) and with a simulate() in flight, never with fetchResults or a write to the scene.
void ExecuteQueuedRay(PhysicsState& s, QueuedRay& q) {
    q.hit = RaycastHit{};
    q.touches = 0;
    LayerQueryFilter lf;
    lf.mask = q.mask;
    lf.triggers = q.triggers;
    lf.touchMode = q.count;
    if (!q.count) {
        PxQueryFilterData fd(PxQueryFlag::eSTATIC | PxQueryFlag::eDYNAMIC | PxQueryFlag::ePREFILTER);
        PxRaycastBuffer buf;
        if (s.scene->raycast(q.origin, q.dir, q.dist, buf, PxHitFlag::eDEFAULT, fd, &lf) && buf.hasBlock) FillHit(buf.block, q.hit);
        return;
    }
    static thread_local std::vector<PxRaycastHit> hits(256);
    PxQueryFilterData fd(PxQueryFlag::eSTATIC | PxQueryFlag::eDYNAMIC | PxQueryFlag::ePREFILTER | PxQueryFlag::eNO_BLOCK);
    for (;;) { // grow until PhysX reports every hit
        PxRaycastBuffer buf(hits.data(), (PxU32)hits.size());
        s.scene->raycast(q.origin, q.dir, q.dist, buf, PxHitFlag::eDEFAULT, fd, &lf);
        if (buf.getNbTouches() >= (PxU32)hits.size() && hits.size() < 4096) { hits.resize(hits.size() * 2); continue; }
        q.touches = (int)buf.getNbTouches();
        return;
    }
}

QueryTicket QueueRay(const float origin[3], const float dir[3], float maxDistance, const QueryFilter& f, bool count) {
    PhysicsState* s = g_State;
    PxVec3 d;
    if (!s || !s->scene || maxDistance <= 0.0f || !NormalizedDir(dir, d)) return kNoQuery;
    QueryQueue& q = s->queries;
    if (q.FillGen == 0) { // the first ray of this world: its generations start past every earlier world's
        g_QueryGenerations += 2;
        q.DoneGen = g_QueryGenerations - 1;
        q.FillGen = g_QueryGenerations;
    }
    int& n = q.Count[q.Fill];
    if (n >= QueryQueue::kCap) return kNoQuery;
    QueuedRay& r = q.Batch[q.Fill][n];
    r.origin = PxVec3(origin[0], origin[1], origin[2]);
    r.dir = d;
    r.dist = maxDistance;
    r.mask = f.LayerMask;
    r.triggers = f.HitTriggers != 0;
    r.count = count;
    return (QueryTicket(q.FillGen) << 32) | QueryTicket(n++);
}

// The ray a ticket names, once a pass has run it; null with the status why not.
const QueuedRay* Answer(QueryTicket ticket, bool count, QueryStatus& status) {
    PhysicsState* s = g_State;
    status = QueryStatus::Lost;
    if (ticket == kNoQuery || !s || s->queries.FillGen == 0) return nullptr;
    const QueryQueue& q = s->queries;
    const std::uint32_t gen = (std::uint32_t)(ticket >> 32), idx = (std::uint32_t)ticket;
    if (gen == q.FillGen) { status = QueryStatus::Waiting; return nullptr; }
    const int done = q.Fill ^ 1;
    if (gen != q.DoneGen || idx >= (std::uint32_t)q.Count[done]) return nullptr;
    const QueuedRay& r = q.Batch[done][idx];
    if (r.count != count) return nullptr;
    status = QueryStatus::Done;
    return &r;
}
} // namespace

QueryTicket QueueRaycast(const float origin[3], const float dir[3], float maxDistance, const QueryFilter& f) {
    return QueueRay(origin, dir, maxDistance, f, false);
}
QueryTicket QueueRaycastCount(const float origin[3], const float dir[3], float maxDistance, const QueryFilter& f) {
    return QueueRay(origin, dir, maxDistance, f, true);
}

QueryStatus QueuedRaycast(QueryTicket ticket, RaycastHit& outHit) {
    QueryStatus st;
    const QueuedRay* r = Answer(ticket, false, st);
    outHit = r ? r->hit : RaycastHit{};
    return st;
}
QueryStatus QueuedRaycastCount(QueryTicket ticket, int& outCount) {
    QueryStatus st;
    const QueuedRay* r = Answer(ticket, true, st);
    outCount = r ? r->touches : 0;
    return st;
}

void RunQueuedQueries() {
    PhysicsState* s = g_State;
    if (!s || !s->scene || s->queries.FillGen == 0) return;
    QueryQueue& q = s->queries;
    const int n = q.Count[q.Fill];
    if (n == 0) return;
    QueuedRay* batch = q.Batch[q.Fill];
    // A handful of rays cost less than waking the workers for them: measured on 2,776 colliders (one ray ~1.5 us), the
    // parallel pass takes ~50 us whatever the count (4 workers + this thread), the serial one 1.5 us a ray: level at ~32.
    constexpr int kParallelFrom = 40;
    if (n >= kParallelFrom && Jobs::Running()) {
        // The query structure takes its pending updates (actors added since the last commit) under its own write lock at
        // the first query, which would stall the other threads' queries: done here, on this thread, before they start.
        s->scene->flushQueryUpdates();
        Jobs::ParallelForRange((std::size_t)n, 4, [&](std::size_t begin, std::size_t end) {
            for (std::size_t i = begin; i < end; ++i) ExecuteQueuedRay(*s, batch[i]);
        });
    } else {
        for (int i = 0; i < n; ++i) ExecuteQueuedRay(*s, batch[i]);
    }
    if (g_QueryRecording) { // the debug draw's ring is not thread safe: filled here, from the answers
        for (int i = 0; i < n; ++i) {
            const QueuedRay& r = batch[i];
            if (r.count) continue;
            QueryRecord qr;
            qr.kind = 0; qr.origin = r.origin; qr.dir = r.dir; qr.dist = r.dist;
            if (r.hit.Hit) {
                qr.hit = true; qr.dist = r.hit.Distance;
                qr.hitPoint = PxVec3(r.hit.Point[0], r.hit.Point[1], r.hit.Point[2]);
                qr.hitNormal = PxVec3(r.hit.Normal[0], r.hit.Normal[1], r.hit.Normal[2]);
            }
            RecordQuery(qr);
        }
    }
    q.DoneGen = q.FillGen; // this batch is now the answered one; the other, whose answers are a pass old, is filled next
    q.Fill ^= 1;
    q.FillGen = ++g_QueryGenerations;
    q.Count[q.Fill] = 0;
}
} // namespace PhysicsWorld
