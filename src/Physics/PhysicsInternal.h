#pragma once

// Private to the src/Physics/Physics*.cpp files: the shared state and helpers that used to sit in PhysicsWorld.cpp
// behind one anonymous namespace. Not for use outside the physics module.

#include "PhysicMaterialAsset.h"
#include "PhysicsWorld.h"
#include "CharacterMover.h"

#include "Log.h"
#include "Profiler.h"
#include "ProjectSettings.h"
#include "TimeService.h"
#include "World.h"
#include "Components.h"
#include "Model.h"
#include "PhysicsTypes.h" // RaycastHit / QueryFilter / TriggerEvent / ContactEvent, kPlayerEntity

#include <PxPhysicsAPI.h>
#include <unordered_set>
#ifdef TARTARUS_PHYSX_OMNIPVD
#include <omnipvd/PxOmniPvd.h>
#include <OmniPvdWriter.h>            // from physx/pvdruntime/include — add that dir in CMakeLists
#include <OmniPvdFileWriteStream.h>
#include <OmniPvdWriteStream.h>
#endif

#include <glm/gtc/quaternion.hpp>
#include <glm/gtx/euler_angles.hpp> // eulerAngleYXZ / extractEulerAngleYXZ — matches ComposeTransform

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

using namespace physx;

namespace PhysicsWorld::detail {

struct PhysicsState;

// PhysX routes every internal warning/error through this. Map its severities onto the engine
// log so a misconfigured scene shows up in the Console panel like anything else, rather than
// only on stderr.
class EngineErrorCallback : public PxErrorCallback {
public:
    void reportError(PxErrorCode::Enum code, const char* message, const char* file, int line) override {
        std::string text = "PhysX: " + std::string(message ? message : "(null)");
        if (file) text += " (" + std::string(file) + ":" + std::to_string(line) + ")";
        switch (code) {
            case PxErrorCode::eDEBUG_INFO:
                Log::Info(text);
                break;
            case PxErrorCode::eDEBUG_WARNING:
            case PxErrorCode::ePERF_WARNING:
                Log::Warn(text);
                break;
            default:
                Log::Error(text);
                break;
        }
    }
};

using TriggerPair = std::pair<std::uint32_t, std::uint32_t>; // (trigger entity, other entity)

// A per-step table (a body's pose or velocity before the step) refilled every substep. Refilling an
// unordered_map after clear() freed and reallocated a node per awake body per substep; this keeps the
// nodes and marks which entries the current refill wrote, so a body skipped this time reads as absent.
template <class K, class V>
struct RefilledMap {
    std::unordered_map<K, std::pair<V, std::uint32_t>> Map;
    std::uint32_t Stamp = 1;
    void BeginRefill() { if (++Stamp == 0) { Map.clear(); Stamp = 1; } } // what clear() was
    void Set(K k, const V& v) { auto& e = Map[k]; e.first = v; e.second = Stamp; }
    const V* Find(K k) const {
        const auto it = Map.find(k);
        return it != Map.end() && it->second.second == Stamp ? &it->second.first : nullptr;
    }
    void Erase(K k) { Map.erase(k); }
};

// PhysX calls this back during fetchResults. onTrigger feeds trigger enter/exit; onContact
// feeds solid-contact enter/stay/exit (#185 PR 7). The other four events are unused (no joints).
// Phase 5j: a set of entities held as an array by entity index (the same trick as World's transform write log): Has,
// Insert and Erase are one load or store, with no hashing, and nothing allocates once it has grown to the registry's size.
// Holds one entity per index; Erase of a stale entity at that index is a no-op.
struct EntityIndexSet {
    std::vector<entt::entity> Slots; // entity index -> the entity held there (null: none)
    bool Has(entt::entity e) const {
        const std::size_t i = (std::size_t)entt::to_entity(e);
        return i < Slots.size() && Slots[i] == e;
    }
    bool Insert(entt::entity e) { // false when it was already held
        const std::size_t i = (std::size_t)entt::to_entity(e);
        if (i >= Slots.size()) Slots.resize(std::max(i + 1, Slots.size() * 2), entt::entity{entt::null});
        if (Slots[i] == e) return false;
        Slots[i] = e;
        return true;
    }
    void Erase(entt::entity e) {
        if (Has(e)) Slots[(std::size_t)entt::to_entity(e)] = entt::null;
    }
};
// An EntityIndexSet that also lists its members in the order they arrived: a pass over just them, then Clear().
struct EntityMarkList {
    EntityIndexSet Set;
    std::vector<entt::entity> List;
    bool Add(entt::entity e) {
        if (!Set.Insert(e)) return false;
        List.push_back(e);
        return true;
    }
    bool Has(entt::entity e) const { return Set.Has(e); }
    void Clear() { // (the slot is freed whichever entity holds it now: a recycled index must not stay marked)
        for (entt::entity e : List) Set.Slots[(std::size_t)entt::to_entity(e)] = entt::null;
        List.clear();
    }
};

struct SimEventCallback : PxSimulationEventCallback {
    PhysicsState* owner = nullptr;
    void onTrigger(PxTriggerPair* pairs, PxU32 count) override;
    void onContact(const PxContactPairHeader& header, const PxContactPair* pairs, PxU32 count) override;
    void onConstraintBreak(PxConstraintInfo*, PxU32) override {}
    void onWake(PxActor**, PxU32) override {}
    void onSleep(PxActor**, PxU32) override {}
    void onAdvance(const PxRigidBody* const*, const PxTransform*, PxU32) override {}
};

// Custom filter shader: PxDefaultSimulationFilterShader solves contacts but reports none.
// This keeps its trigger handling, adds the NOTIFY flags so onContact fires for solid pairs
// (#185 PR 7), kills pairs the layer matrix disables (#185 PR 8; word1 of each shape's filter
// data is its layer 0-31, constantBlock is ProjectSettings' 32-word mask, #150), and asks for CCD
// contact detection so a body with the eENABLE_CCD flag actually sweeps (#185 PR 9).

// #167 - everything that doesn't depend on the scene lives for the whole editor session: the
// foundation, PxPhysics, the CPU dispatcher, materials and the cooked-mesh cache. Before, all of
// it was torn down on every Stop and rebuilt on every Play, so each Play re-cooked every mesh
// collider. Created on the first Play, released by PhysicsWorld::Shutdown() at exit.
struct PhysicsCore {
    PxDefaultAllocator      allocator;
    EngineErrorCallback     errorCallback;
    PxFoundation*           foundation      = nullptr;
    PxPhysics*              physics         = nullptr;
    PxCpuDispatcher*        dispatcher      = nullptr; // JobDispatcher on the engine's job system, else PhysX's own
    PxMaterial*             defaultMaterial = nullptr;
    PxU32                   workers         = 1;
    bool                    jobDispatcher   = false; // dispatcher is a JobDispatcher (see ~PhysicsCore)
    std::map<long long, PxMaterial*>                 materialCache; // key: GetMaterial()
    // Keyed by CookKey (model path + file timestamp + geometry size), so a model reimported
    // mid-session gets a fresh collider instead of the stale cooked one.
    std::unordered_map<std::string, PxConvexMesh*>   convexCache;
    std::unordered_map<std::string, PxTriangleMesh*> triangleCache;
#ifdef TARTARUS_PHYSX_PVD
    PxPvd*               pvd            = nullptr;
    PxPvdTransport*      pvdTransport   = nullptr;
#endif
#ifdef TARTARUS_PHYSX_OMNIPVD
    PxOmniPvd*           omniPvd        = nullptr; // #185 G — .ovd capture for the Omniverse PhysX inspector
#endif
    ~PhysicsCore(); // releases everything above in order (see PhysicsWorld.cpp)
};

// Phase 5k: the rays systems queued for the next pass (PhysicsWorld::QueueRaycast). Two batches: the one being filled and
// the one the last pass answered. Fixed size: nothing allocates per frame.
struct QueuedRay {
    PxVec3      origin{0.0f}, dir{0.0f, 0.0f, 1.0f};
    float       dist = 0.0f;
    PxU32       mask = 0xFFFFFFFFu;
    bool        triggers = true;
    bool        count = false; // RaycastAll's count rather than the closest hit
    RaycastHit  hit;
    int         touches = 0;
};
struct QueryQueue {
    static constexpr int kCap = 64;
    QueuedRay     Batch[2][kCap];
    int           Count[2] = {0, 0};
    int           Fill = 0;            // the batch being filled
    std::uint32_t FillGen = 0, DoneGen = 0; // the generations of the batch being filled and of the last one a pass ran
};

struct PhysicsState {
    ~PhysicsState(); // releases the scene (see PhysicsWorld.cpp)
    explicit PhysicsState(PhysicsCore& core)
        : foundation(core.foundation), physics(core.physics), dispatcher(core.dispatcher),
          defaultMaterial(core.defaultMaterial), materialCache(core.materialCache),
          convexCache(core.convexCache), triangleCache(core.triangleCache) {}
    SimEventCallback       simCb;
    PxU32                  layerMask[32] = {}; // #185 PR 8 constant block; one row per layer (#150), filled at Create
    // Borrowed from PhysicsCore (#167) - never released here.
    PxFoundation*          foundation   = nullptr;
    PxPhysics*             physics      = nullptr;
    PxCpuDispatcher*        dispatcher  = nullptr;
    PxScene*              scene         = nullptr;
    PxMaterial*           defaultMaterial = nullptr;
    // The Play-mode Player's capsule (lazy): a kinematic capsule of our own, moved by CharacterMover's collide-and-slide.
    struct CharacterBody {
        PxRigidDynamic* Actor = nullptr;
        PxShape* Shape = nullptr;
        MoverCapsule Cap;
        glm::vec3 Feet{0.0f};
        bool Grounded = false;
        MoverResult Last;
        MoverDebug Debug;
    };
    std::unique_ptr<CharacterBody> playerBody;
    float playerDoorAssist = 0.0f, playerDoorAssistMaxAngle = 35.0f; // SetCharacterDoorwayAssist
    // #185 PR 4 — RigidbodyComponent entities. Force-driven bodies get their pose written back
    // to TransformComponent after each Step; kinematic bodies are driven the other way, from
    // TransformComponent, before it. Actors themselves are owned by the scene.
    std::vector<std::pair<PxRigidDynamic*, entt::entity>> dynamics;
    std::vector<std::pair<PxRigidDynamic*, entt::entity>> kinematics;
    // #168 - each dynamic body's pose before the most recent substep, so the rendered pose can
    // be interpolated between it and the current one. Rebuilt every substep (never stale).
    RefilledMap<PxRigidDynamic*, PxTransform> prevPose;
    // A sleeping body's pose as last written to its TransformComponent (local Position/Rotation): while it sleeps
    // and the component still holds it, the writeback skips it (pose conversion and Euler hint, every frame,
    // for every settled body in the scene).
    struct SettledWrite { glm::vec3 Position; glm::quat Rotation; };
    std::unordered_map<PxRigidDynamic*, SettledWrite> settled;
    // #185 PR 5 — trigger state. triggerOverlaps: rigidbody pairs currently inside a trigger
    // (maintained by onTrigger). playerTriggers: trigger entities the Player capsule is inside
    // (maintained by a per-frame overlap query). enteredThisFrame: dedup so a pair that
    // fired Enter this frame doesn't also get a synthetic Stay.
    std::set<TriggerPair>       triggerOverlaps;
    std::vector<std::uint32_t>  playerTriggers;     // sorted
    std::vector<std::uint32_t>  playerTriggersNow;  // UpdateTriggerEvents' scratch: this frame's, swapped in (no per-frame allocation)
    std::set<TriggerPair>       enteredThisFrame;
    // #185 PR 7 — one PxMaterial per distinct (friction, bounciness) rounded to 1/100; the
    // per-entity dynamic-body lookup for the force API; this frame's solid-contact events.
    std::map<long long, PxMaterial*>&                materialCache; // PhysicsCore's (#167)
    std::unordered_map<std::uint32_t, PxRigidDynamic*> bodyByEntity;
    std::vector<ContactEvent>                        contactEvents;
    // The static collider actor built for each entity (ActorFor, RemoveActor).
    std::unordered_map<std::uint32_t, PxRigidStatic*> staticByEntity;
    // #182 - raw entity id -> OrderComponent value, captured when actors are built, so trigger /
    // contact log lines (written from PhysX callbacks, no registry at hand) can name
    // entities by the stable id the Console links to.
    std::unordered_map<std::uint32_t, int> orderByEntity;
    // #166 / #201 - every entity BuildActors has handled (built or skipped): not retried every frame, and the ones a
    // sync has to take the actor away from. (Phase 5j: an array by entity index, was an unordered_set.)
    EntityIndexSet handled;
    // Phase 5j: SyncEntities is event-driven. The registry's signals (PhysicsActors.cpp) mark the entities whose
    // collider, rigidbody, layer, active state or transform changed; the sync looks at just those. A full pass
    // (fullSync) runs on the first frame, after a scene load and when the registry has been replaced.
    entt::registry*  registry = nullptr;  // the registry the signals are connected to (null until the first sync)
    EntityMarkList   dirty;               // entities to look at in the next sync
    EntityMarkList   rebuild;             // of those, the ones whose actor is stale (a component changed): rebuilt
    EntityMarkList   moved;               // transform writes since the last kinematic update
    QueryQueue       queries;             // Phase 5k
    std::vector<entt::entity> syncScratch; // the entities a sync builds (kept between frames)
    bool             fullSync = true;
    std::uint64_t    sceneLoads = 0;
    std::uint64_t    hierarchyVersion = ~std::uint64_t(0);
    // #185 PR 12 / #167 — cooked meshes, cached in PhysicsCore for the whole session.
    std::unordered_map<std::string, PxConvexMesh*>&   convexCache;
    std::unordered_map<std::string, PxTriangleMesh*>& triangleCache;
    // #185 PR 10 — Player's kinematic ground (moving platform) + its last pose, for carry.
    PxRigidDynamic* playerGround = nullptr;
    PxVec3          playerGroundLastPos{0.0f};
    PxQuat          playerGroundLastRot{PxIdentity};
    bool            playerGroundHitThisMove = false;
    float           playerMoveDt = 0.0f;  // the step of the move in progress (MoveCharacter), for the push
    float           platformYawDeltaDeg = 0.0f; // this frame's platform spin, for Player yaw
    // #168 - each kinematic's pose as authored (its kinematic target). The simulated
    // pose only advances on frames where a substep runs, so carrying the Player by it moved the
    // capsule 0 or 2 steps' worth per frame at high refresh rates (judder); the target moves
    // every frame, in step with what the renderer draws. Phase 5j: written when the kinematic moves and kept
    // (not refilled every frame): an entry is the pose it was last given.
    RefilledMap<const PxRigidDynamic*, PxTransform> kinematicFramePose;
    // #185 hardening — every dynamic body's linear velocity captured just before simulate(),
    // so onContact (post-solve) can report the real closing speed of an impact.
    RefilledMap<const PxActor*, PxVec3> preStepVel;
    // #185 debug tooling — per-session counters.
    int             lastSubsteps = 0;
    float           lastStepMillis = 0.0f;
    unsigned        frameIndex = 0;
    double          simClock = 0.0;
    float                stepAccumulator = 0.0f;
    // Phase 3c - BeginStep to EndStep: the last substep simulating on PhysX's workers while the frame goes on.
    bool                 stepPending = false; // BeginStep ran (with substeps or not); EndStep's write-back is owed
    bool                 simulating = false;  // simulate() called, fetchResults() not yet
    World*               stepWorld = nullptr;
    int                  stepSubsteps = 0;
    float                stepFixed = 0.0f;
    float                stepMillis = 0.0f;   // BeginStep's own time; EndStep adds its wait for the results
};

// Whole world lives or dies as one unit between Create()/Destroy(), so a single owning pointer
// (not a pile of file-scope globals) keeps the lifetime obvious and the teardown ordered.
extern PhysicsState* g_State;
constexpr int   kMaxSubSteps      = 4;

// --- #185 debug tooling: settings + history that OUTLIVE a Play session -----------------
// The editor sets these from the Physics panel; they must survive Play->Stop->Play, so they
// can't live in PhysicsState.
extern unsigned g_DebugDrawFlags;
extern bool g_QueryRecording;

// Recent contact points, for the fading impact sparks (PDD_Contacts). Appended in onContact,
// aged each Step, drawn + culled in CopyDebugLines.
struct ContactViz {
    PxVec3 p{0.0f}, n{0.0f, 1.0f, 0.0f};
    float  impulse = 0.0f;
    float  age = 0.0f;      // seconds since the touch; culled past kContactFade
    bool   impact = false;  // a real hit (bright burst) vs. a gentle new touch
};
constexpr int   kContactRing = 64;
extern ContactViz g_Contacts[kContactRing];
extern int g_ContactHead, g_ContactCount;

// Recent scene queries, for PDD_Raycasts.
struct QueryRecord {
    int    kind = 0;             // 0 ray, 1 sweep(sphere), 2 overlap(sphere)
    PxVec3 origin{0.0f}, dir{0.0f}, hitPoint{0.0f}, hitNormal{0.0f};
    float  dist = 0.0f, radius = 0.0f, age = 0.0f;
    bool   hit = false;
};
constexpr int   kQueryRing = 64;
extern QueryRecord g_Queries[kQueryRing];
extern int g_QueryHead, g_QueryCount;

void PushContactViz(const PxVec3& p, const PxVec3& n, float impulse, bool impact);

void RecordQuery(const QueryRecord& q);

// Sim step comes from the project setting (#236 A4 stored it; #185 is the first consumer).
// Guard against a zero/negative value in settings.json turning the loop below infinite.
float FixedStep();

// --- Actor build (#185 PR 2 statics, PR 4 dynamics) --------------------------------------

inline PxVec3 ToPx(const glm::vec3& v) { return PxVec3(v.x, v.y, v.z); }

inline PxQuat QuatToPx(const glm::quat& rotation) {
    const glm::quat q = NormalizeRotation(rotation);
    return PxQuat(q.x, q.y, q.z, q.w);
}

// entt::entity id <-> the void* PhysX stores per actor. A hit always comes back with an actor,
// and every actor in our scene is one of ours, so the round-trip needs no sentinel: entity 0
// stores as nullptr and reads back as 0, which is a valid entity the caller can compare.
inline void* EntityToUserData(entt::entity e) {
    return reinterpret_cast<void*>(static_cast<std::uintptr_t>(entt::to_integral(e)));
}
inline std::uint32_t UserDataToEntity(void* p) {
    return static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(p));
}

// `only` / `count` (#166 / #201): build just these entities - ones spawned, re-activated or given a
// Collider while playing (see SyncEntities). Null = every active collider (Play-enter).
void BuildActors(PhysicsState& s, const World& world, const entt::entity* only = nullptr, std::size_t count = 0);

// #166 / #201 - keeps the PhysX scene in step with the World while playing: actors go away for
// entities that were destroyed, deactivated or lost their Collider, and are built for ones that
// were spawned, re-activated or given a Collider. (Before, Play-enter was the only sync, so a
// deleted or deactivated object left an invisible collider behind and a duplicated one fell
// through nothing.)
void SyncEntities(PhysicsState& s, World& world);

// The static or dynamic/kinematic actor built for `entity` (dynamic first), or null.
PxRigidActor* ActorFor(const PhysicsState& s, std::uint32_t entity);

// --- Triggers (#185 PR 5) --------------------------------------------------------------

const char* EntityLabel(const PhysicsState& s, std::uint32_t e, char buf[24]);

extern bool g_LogEvents;

void PushTriggerEvent(PhysicsState& s, std::uint32_t kind, std::uint32_t trig, std::uint32_t other);

// Closing speed of the two actors along `n`, from the velocities captured just before the
// step (see PhysicsState::preStepVel) — so it reflects the actual impact, not the post-solve
// resting state.
float NormalClosingSpeed(PhysicsState& s, const PxActor* a0, const PxActor* a1, const PxVec3& n);

// #185 PR 10 — the Player capsule hit something while moving. Push a dynamic body out of the
// way (scaled so light things fly and heavy things barely budge), and if the thing is a
// kinematic body underfoot, remember it so MoveCharacter can carry the Player along with it.
// The pose a moving platform is carried by: this frame's authored target (#168), else the
// simulated pose (a kinematic with no Transform-driven target).
inline PxTransform PlatformPose(const PhysicsState& s, const PxRigidDynamic* body) {
    const PxTransform* p = s.kinematicFramePose.Find(body);
    return p ? *p : body->getGlobalPose();
}

void CollectPlayerTriggers(std::vector<std::uint32_t>& out); // sorted, each once

// #185 debug — reject a NaN/inf simulated pose instead of poisoning the TransformComponent
// (which then spreads through the world-transform cache and the renderer). Freezes the body.
bool PoseIsFinite(const PxTransform& p);
// Phase 3c: a step in flight (PhysicsWorld::BeginStep simulated, EndStep not called yet) ends here first. Every entry
// point that touches an actor, the character or the scene's settings calls it, so nothing does while PhysX simulates
// (a scene query may: it reads the query structures, which simulate() leaves alone).
void FinishStep();
// The same, without the write-back and the events (the world is going away): Create, Destroy.
void AbandonStep();
const PxRigidActor* PlayerActor();

// --- The custom character mover ------------------------------------------------------------
using CharacterBody = PhysicsState::CharacterBody;

bool FiniteVec3(const float v[3]);


bool NormalizedDir(const float dir[3], PxVec3& out);

PxQuat ToQuat(const float rotation[4]);

int OverlapFiltered(const PxGeometry& geom, const PxTransform& pose, const QueryFilter& f,
                    unsigned* out, int maxEntities);

} // namespace PhysicsWorld::detail

using namespace PhysicsWorld::detail;
