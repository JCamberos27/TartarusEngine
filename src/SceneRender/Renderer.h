#pragma once

#include "Core/CoreApi.h"
#include "FxSpriteRenderer.h"
#include "GpuScene.h"
#include "GrassRenderer.h"
#include "ImpostorRenderer.h"

#include <memory>

struct CandidateCache; // CandidateCache.h
struct InstanceRings;  // InstanceBatch.h
struct HiZResources;   // HiZCuller.h

// The renderer's context: every piece of renderer state that is one-per-run and holds GL objects or is shared by the
// passes - the persistent GPU scene, the grass, impostor and effect-sprite renderers, the candidate list the gathers
// read, the instance ring with the indirect and material-record stores, and the HiZ cull's programs and pyramids - as
// members, where each used to be a leaked file-level singleton. The Engine (App/Engine.h) owns the one a host runs on:
// built after the GL context and the shader library, destroyed before them, so the members free their GL objects with
// the context still current.
//
// Nothing here touches GL until a pass asks (the members create their buffers and programs on first use), so a
// Renderer is also cheap to make without a context: the unit tests make one, and a test that wants a clean slate makes
// its own (it takes over Get() until it goes out of scope).
class Renderer {
public:
    Renderer();
    ~Renderer();
    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    // The one accessor: the newest Renderer still alive. A host's Engine makes it before anything draws and keeps it to
    // the end, so there is no static-initialisation order to depend on; calling it with none alive is a bug.
    static Renderer& Get() { return *s_Current; }
    static bool Exists() { return s_Current != nullptr; }

    GpuScene& Scene() { return m_Scene; }
    GrassRenderer& Grass() { return m_Grass; }
    ImpostorRenderer& Impostors() { return m_Impostors; }
    FxSpriteRenderer& Fx() { return m_Fx; }
    CandidateCache& Candidates() { return *m_Candidates; }
    InstanceRings& Rings() { return *m_Rings; }
    HiZResources& HiZ() { return *m_HiZ; }

private:
    // In the order they are made; destroyed in reverse (the passes' state first, the buffers they read last).
    std::unique_ptr<CandidateCache> m_Candidates;
    std::unique_ptr<InstanceRings> m_Rings;
    std::unique_ptr<HiZResources> m_HiZ;
    GpuScene m_Scene;
    GrassRenderer m_Grass;
    ImpostorRenderer m_Impostors;
    FxSpriteRenderer m_Fx;

    Renderer* m_Previous = nullptr; // what Get() returned before this one: restored when it goes
    static TARTARUS_CORE_API Renderer* s_Current;
};
