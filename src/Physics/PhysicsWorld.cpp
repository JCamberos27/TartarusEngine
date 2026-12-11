#include "PhysicsInternal.h"
#include "Jobs.h"

namespace {
PxFilterFlags EngineFilterShader(
    PxFilterObjectAttributes attributes0, PxFilterData filterData0,
    PxFilterObjectAttributes attributes1, PxFilterData filterData1,
    PxPairFlags& pairFlags, const void* constantBlock, PxU32 constantBlockSize) {
    if (constantBlock && constantBlockSize >= sizeof(PxU32) * 32) {
        const PxU32* mask = static_cast<const PxU32*>(constantBlock);
        const PxU32 la = filterData0.word1 & 31u, lb = filterData1.word1 & 31u;
        if (((mask[la] >> lb) & 1u) == 0u) return PxFilterFlag::eKILL;
    }
    if (PxFilterObjectIsTrigger(attributes0) || PxFilterObjectIsTrigger(attributes1)) {
        pairFlags = PxPairFlag::eTRIGGER_DEFAULT;
        return PxFilterFlag::eDEFAULT;
    }
    pairFlags = PxPairFlag::eCONTACT_DEFAULT
              | PxPairFlag::eDETECT_CCD_CONTACT
              | PxPairFlag::eNOTIFY_TOUCH_FOUND
              | PxPairFlag::eNOTIFY_TOUCH_PERSISTS
              | PxPairFlag::eNOTIFY_TOUCH_LOST
              | PxPairFlag::eNOTIFY_CONTACT_POINTS;
    return PxFilterFlag::eDEFAULT;
}
PhysicsCore* g_Core = nullptr;
} // namespace

namespace PhysicsWorld::detail {
// Whole world lives or dies as one unit between Create()/Destroy(), so a single owning pointer
// (not a pile of file-scope globals) keeps the lifetime obvious and the teardown ordered.
PhysicsState* g_State = nullptr;

// PhysX's CPU dispatcher on the engine's job system: each task PhysX submits (a step's islands, its broad phase, the
// continuations they release) is one job. PhysX submits from the thread that called simulate() and from inside its
// tasks, so always from the main thread or a worker.
class JobDispatcher final : public PxCpuDispatcher {
public:
    explicit JobDispatcher(PxU32 workers) : m_Workers(workers) {}
    void submitTask(PxBaseTask& task) override {
        Jobs::Submit([](void* t) {
            PxBaseTask& task = *static_cast<PxBaseTask*>(t);
            task.run();
            task.release(); // may submit the tasks waiting on this one
        }, &task);
    }
    PxU32 getWorkerCount() const override { return m_Workers; }

private:
    PxU32 m_Workers;
};

// Releases in the order Shutdown() used to by hand: cooked meshes and materials first, then the defaults, the dispatcher
// and PxPhysics, the PVD pieces after physics, and the foundation last.
PhysicsCore::~PhysicsCore() {
    for (auto& kv : materialCache)          if (kv.second) kv.second->release(); // #185 PR 7
    for (auto& kv : convexCache)            if (kv.second) kv.second->release(); // #185 PR 6/12
    for (auto& kv : triangleCache)          if (kv.second) kv.second->release();
    if (defaultMaterial) defaultMaterial->release();
    if (jobDispatcher)   delete dispatcher; // ours (new); PhysX's own comes from its allocator and goes back through release()
    else if (dispatcher) static_cast<PxDefaultCpuDispatcher*>(dispatcher)->release();
    if (physics)         physics->release();
#ifdef TARTARUS_PHYSX_PVD
    if (pvd) {
        pvd->disconnect();
        pvd->release();
    }
    if (pvdTransport) pvdTransport->release();
#endif
#ifdef TARTARUS_PHYSX_OMNIPVD
    if (omniPvd) omniPvd->release(); // after physics->release()
#endif
    if (foundation) foundation->release();
}

// The scene's release drops every actor/shape it owns. The borrowed PhysicsCore pieces are never
// released here.
PhysicsState::~PhysicsState() {
    if (scene)           scene->release();
}
} // namespace PhysicsWorld::detail

namespace {
constexpr float kDefaultFixedStep = 1.0f / 60.0f;
} // namespace

namespace PhysicsWorld::detail {
// Sim step comes from the project setting (#236 A4 stored it; #185 is the first consumer).
// Guard against a zero/negative value in settings.json turning the loop below infinite.
float FixedStep() {
    float t = ProjectSettings::Physics().FixedTimestep;
    return (t > 0.0f) ? t : kDefaultFixedStep;
}
} // namespace PhysicsWorld::detail

namespace {
// #167 - stand up the session-lifetime half once; later Plays reuse it.
bool EnsureCore() {
    if (g_Core) return true;
    auto* c = new PhysicsCore();

    c->foundation = PxCreateFoundation(PX_PHYSICS_VERSION, c->allocator, c->errorCallback);
    if (!c->foundation) {
        Log::Error("PhysX: PxCreateFoundation failed — physics disabled for this Play session.");
        delete c;
        return false;
    }

#ifdef TARTARUS_PHYSX_PVD
    // PhysX Visual Debugger: connect if a PVD instance is listening, otherwise carry on. Debug
    // builds only (see CMakeLists) — it makes the collider/character work in PR 2-3 far easier
    // to inspect, and costs nothing when nothing is listening.
    c->pvd = PxCreatePvd(*c->foundation);
    c->pvdTransport = PxDefaultPvdSocketTransportCreate("127.0.0.1", 5425, 10);
    if (c->pvd && c->pvdTransport) c->pvd->connect(*c->pvdTransport, PxPvdInstrumentationFlag::eALL);
#endif

    PxPvd* pvdArg = nullptr;
#ifdef TARTARUS_PHYSX_PVD
    pvdArg = c->pvd;
#endif
    PxOmniPvd* omniArg = nullptr;
#ifdef TARTARUS_PHYSX_OMNIPVD
    // #185 G — write an .ovd capture next to the exe for the Omniverse PhysX inspector (full
    // timeline scrubbing of every actor / shape / joint / contact / query). Opt-in at build
    // time: needs PX_BUILDPVDRUNTIME=ON so PVDRuntime_64.dll gets built + harvested (see
    // CMakeLists). A missing runtime DLL just means no capture — the sim runs regardless.
    c->omniPvd = PxCreateOmniPvd(*c->foundation);
    if (c->omniPvd && c->omniPvd->getWriter() && c->omniPvd->getFileWriteStream()) {
        OmniPvdFileWriteStream* fs = c->omniPvd->getFileWriteStream();
        fs->setFileName("physx_capture.ovd");
        c->omniPvd->getWriter()->setWriteStream(*static_cast<OmniPvdWriteStream*>(fs));
        omniArg = c->omniPvd;
    } else if (c->omniPvd) {
        c->omniPvd->release();
        c->omniPvd = nullptr;
        Log::Warn("PhysX: OmniPVD runtime unavailable (PVDRuntime_64.dll missing) — no .ovd capture.");
    }
#endif
    // Tracking every allocation is only for the visual debuggers' memory views; it costs a lookup per PhysX alloc/free.
#if defined(TARTARUS_PHYSX_PVD) || defined(TARTARUS_PHYSX_OMNIPVD)
    constexpr bool kTrackAllocations = true;
#else
    constexpr bool kTrackAllocations = false;
#endif
    c->physics = PxCreatePhysics(PX_PHYSICS_VERSION, *c->foundation, PxTolerancesScale(), kTrackAllocations, pvdArg, omniArg);
    if (!c->physics) {
        Log::Error("PhysX: PxCreatePhysics failed — physics disabled for this Play session.");
        delete c; // ~PhysicsCore releases the PVD pieces, then the foundation (physics is null)
        return false;
    }
#ifdef TARTARUS_PHYSX_OMNIPVD
    if (c->omniPvd && c->physics->getOmniPvd()) {
        c->physics->getOmniPvd()->startSampling();
        Log::Info("PhysX: OmniPVD capture -> physx_capture.ovd");
    }
#endif

    // PhysX's tasks run on the engine's job system (Core/Jobs), not on threads of its own competing for the same cores.
    // The worker count only says how many tasks PhysX splits a step into: kept at the old pool's modest 4. A tool that
    // never starts the job system (and anything before Jobs::Init) keeps PhysX's own dispatcher.
    if (Jobs::Running()) {
        c->workers = std::max<PxU32>(1, std::min<PxU32>(Jobs::ThreadCount() - 1, 4));
        c->dispatcher = new JobDispatcher(c->workers);
        c->jobDispatcher = true;
    } else {
        unsigned hw = std::thread::hardware_concurrency(); // can report 0: clamp to at least 1
        c->workers = std::max<PxU32>(1, std::min<PxU32>(hw ? hw - 1 : 1, 4));
        c->dispatcher = PxDefaultCpuDispatcherCreate(c->workers);
    }
    c->defaultMaterial = c->physics->createMaterial(0.6f, 0.6f, 0.0f);
    if (!c->dispatcher || !c->defaultMaterial) {
        Log::Error("PhysX: couldn't create the CPU dispatcher or the default material - physics disabled for this Play session.");
        delete c;
        return false;
    }

    g_Core = c;
    Log::Info("PhysX initialised (" + std::to_string(c->workers) + " worker threads).");
    return true;
}
} // namespace

namespace PhysicsWorld {
void Create(const World& world) {
    detail::AbandonStep(); // a step in flight ends with the world
    if (g_State) return; // idempotent — a stray second OnEnterPlayMode must not leak a scene
    if (!EnsureCore()) return;

    auto* s = new PhysicsState(*g_Core);
    s->simCb.owner = s;      // #185 PR 5
    // #185 PR 8 — snapshot the layer collision matrix; PhysX copies it as the filter constant block.
    static_assert(LayerRegistry::kCount == 32, "the filter shader's constant block is one PxU32 row per layer");
    for (int i = 0; i < 32; ++i) s->layerMask[i] = ProjectSettings::Physics().LayerCollisionMask[i];

    PxSceneDesc desc(s->physics->getTolerancesScale());
    const glm::vec3 g = ProjectSettings::Physics().Gravity;
    desc.gravity                 = PxVec3(g.x, g.y, g.z);
    desc.cpuDispatcher           = s->dispatcher;
    desc.filterShader            = EngineFilterShader; // triggers, contacts (#185 PR 7), layers (PR 8), CCD (PR 9)
    desc.filterShaderData        = s->layerMask;
    desc.filterShaderDataSize    = sizeof(s->layerMask);
    desc.simulationEventCallback = &s->simCb;
    desc.flags                  |= PxSceneFlag::eENABLE_CCD; // per-body, opt in via ContinuousCollision (#185 PR 9)
    // Same result every run regardless of how the solver threads carve up the work — cheap
    // insurance for a future that wants replays / deterministic netcode (#185 hardening).
    desc.flags                  |= PxSceneFlag::eENABLE_ENHANCED_DETERMINISM;
    // Resting contacts (a corpse's sixteen parts on the floor) hold still instead of creeping (bodies opt in by their stabilization
    // threshold; PhysX's own default is tiny).
    desc.flags                  |= PxSceneFlag::eENABLE_STABILIZATION;
    // TGS: the temporal Gauss-Seidel solver holds stacks and jointed chains far better than the default PGS at the same
    // iteration count.
    desc.solverType              = PxSolverType::eTGS;
    s->scene = s->physics->createScene(desc);
    if (!s->scene) {
        Log::Error("PhysX: createScene failed — physics disabled for this Play session.");
        delete s;
        return;
    }

    g_State = s;
    Log::Info("PhysX world created (" + std::to_string(g_Core->workers) + " worker threads).");

    BuildActors(*s, world);
}

void Destroy() {
    detail::AbandonStep(); // a step in flight ends with the world
    if (!g_State) return;
    PhysicsState* s = g_State;
    g_State = nullptr; // clear first so a re-entrant Step() during teardown is a no-op

    // ~PhysicsState releases the scene
    // (which drops every actor/shape it owns). The core (physics, dispatcher, materials, cooked meshes) stays up for the
    // next Play (#167).
    delete s;
    Log::Info("PhysX world destroyed.");
}

void Shutdown() {
    Destroy();
    if (!g_Core) return;
    PhysicsCore* c = g_Core;
    g_Core = nullptr;
    delete c; // ~PhysicsCore releases the cached materials and meshes, the defaults, the dispatcher, PxPhysics, the PVD pieces, then the foundation
}

bool IsActive() {
    return g_State != nullptr;
}

bool ApplySettings() {
    detail::FinishStep(); // not while a step simulates (BeginStep)
    PhysicsState* s = g_State;
    if (!s || !s->scene) return false;
    const ProjectSettings::PhysicsSettings& p = ProjectSettings::Physics();

    bool changed = false;
    const PxVec3 g(p.Gravity.x, p.Gravity.y, p.Gravity.z);
    const bool gravityChanged = !(s->scene->getGravity() == g);
    if (gravityChanged) { s->scene->setGravity(g); changed = true; }

    bool layersChanged = false;
    for (int i = 0; i < 32; ++i)
        if (s->layerMask[i] != p.LayerCollisionMask[i]) { s->layerMask[i] = p.LayerCollisionMask[i]; layersChanged = true; }
    if (layersChanged) {
        // PhysX copied the block at createScene: hand it the new one, then re-run the filter on the pairs it already made.
        s->scene->setFilterShaderData(s->layerMask, sizeof(s->layerMask));
        changed = true;
    }
    if (!changed) return false;

    const PxActorTypeFlags kinds = PxActorTypeFlag::eRIGID_STATIC | PxActorTypeFlag::eRIGID_DYNAMIC;
    std::vector<PxActor*> actors(s->scene->getNbActors(kinds));
    if (!actors.empty()) s->scene->getActors(kinds, actors.data(), static_cast<PxU32>(actors.size()));
    for (PxActor* a : actors) {
        if (layersChanged) s->scene->resetFiltering(*a);
        // A body asleep under the old gravity would hang in the air until something touched it.
        if (gravityChanged)
            if (auto* d = a->is<PxRigidDynamic>(); d && !(d->getRigidBodyFlags() & PxRigidBodyFlag::eKINEMATIC)) d->wakeUp();
    }
    Log::Info(std::string("Physics settings re-applied to the running world (") + (gravityChanged ? "gravity" : "") +
              (gravityChanged && layersChanged ? ", " : "") + (layersChanged ? "layer collision" : "") + ").");
    return true;
}

} // namespace PhysicsWorld
