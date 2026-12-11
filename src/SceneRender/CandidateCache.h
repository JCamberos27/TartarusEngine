#pragma once

#include "SceneRenderer.h"
#include "Frustum.h"
#include "RenderAssets.h"
#include <cstdint>
#include <entt/entity/entity.hpp>
#include <glm/glm.hpp>
#include <vector>

class Model;
struct RenderableComponent;
class World;
class RenderAssetTable;

// The candidate list GatherVisible, GpuScene and the shadow passes read. The renderer context owns the one instance
// (Renderer.h); SceneRenderer.cpp is its only writer.

// What GatherVisible needs of each renderable, read from the registry once per frame instead of once per view and
// per shadow light (each read is a sparse-set lookup, and with a few thousand props they were a fifth of the CPU
// frame). Good while the world's transform cache stamp and its renderables stay the same: tags, transforms and
// static bounds only change between frames. LodCulledTag (set per view) and posed bounds (a skinned model) are still
// read live.
struct Candidate {
    entt::entity Entity;
    RenderableComponent* Renderable;
    ModelHandle ModelAtBuild;  // a renderable whose model changes since gets its bounds read live
    std::uint16_t Flags;
    int Layer;
    std::uint32_t Cell;        // CandidateCache::Cells index
    VisibleRenderable V;       // transform, bounds and world bounds as of the build
};
// Candidates bucketed by where they stand (a square of the ground plan), so a camera's frustum rejects a whole bucket
// at once: a 150k-object forest is mostly behind or beside the camera. Anything animated or without bounds sits in
// the one Always cell (index 0 when present) and is tested on its own.
struct CandidateCell {
    glm::vec3 Min, Max;        // grows when a member moves (patched), never shrinks until the next full build
    std::uint32_t First, Count;
    bool Always;
};
struct CandidateCache {
    const World* Owner = nullptr;
    const RenderAssetTable* Assets = nullptr; // the world's, as of the last Candidates() call
    std::uint64_t Stamp = 0;
    size_t Renderables = 0;
    entt::entity First = entt::null, Last = entt::null;
    std::uint64_t Flags = 0;          // FlagSignature at the build
    std::vector<Candidate> List;      // grouped by cell
    // List's entity and flags, packed: most of a forest's candidates are rejected by these alone (an LOD level not in
    // use), and reading them from the ~200-byte Candidate cost more than the rest of the gather.
    struct HotCandidate { entt::entity Entity; std::uint16_t Flags; };
    std::vector<HotCandidate> Hot;
    std::vector<CandidateCell> Cells;
    std::vector<std::uint32_t> Index; // entity slot -> List index (kNoCandidate when none)
    std::vector<std::uint32_t> PoolModels; // each renderable's model handle, in pool order: a swapped model rebuilds
    // Patched since the build (RefreshCandidates): the renderables that were no candidate (no model, or no transform),
    // the trailing Always cell new renderables join, and how many candidates left (kept, flagged inactive, Renderable
    // null) - too many of either and the next change rebuilds in full.
    std::vector<entt::entity> Uncounted;
    std::uint32_t PatchCell = ~0u;
    size_t Dead = 0;
    std::uint64_t FullBuilds = 0;
    std::uint64_t Edits = 0; // GatherCandidateEdits
    // TakeStaticCandidateMoves' list: off (and All) until first asked.
    std::vector<AABB> StaticMoves;
    bool StaticMovesAll = true, StaticMovesOn = false;
    static constexpr size_t kMaxStaticMoves = 1u << 16;
    void NoteStaticMove(const VisibleRenderable& before, const VisibleRenderable& after) {
        if (!StaticMovesOn || StaticMovesAll) return;
        if (!before.Bounded || !after.Bounded || StaticMoves.size() >= kMaxStaticMoves) {
            StaticMovesAll = true;
            StaticMoves.clear();
            return;
        }
        StaticMoves.push_back(AABB{glm::min(before.WorldMin, after.WorldMin), glm::max(before.WorldMax, after.WorldMax)});
    }
    bool Forget = false; // tests: the next call rebuilds in full
    // G-1 (GpuScene): the List indices patched since the last TakeSceneSlotChanges, each once (DirtyMark), and whether
    // the list was rebuilt in full since (every index then means another renderable). Kept only once someone asks.
    bool TrackSlots = false;
    bool SlotsRebuilt = true;
    std::vector<std::uint32_t> DirtySlots;
    std::vector<std::uint8_t> DirtyMark;
    // What each slot's renderable held when the slots were last handed out, for the fields ReadSceneSlot reads live
    // (Cast Shadows, the first material's queue, the model): plain field writes from the Inspector and
    // loads. TakeSceneSlotChanges compares them all when RenderSettingsEpoch moved, else a
    // slice per call (SweepAt) for writers that didn't report.
    struct LiveKey {
        std::uint32_t Mesh = 0; // the model handle
        std::uint16_t Bits = 0; // the kSlotFlag* bits
        bool operator!=(const LiveKey& o) const { return Mesh != o.Mesh || Bits != o.Bits; }
    };
    std::vector<LiveKey> Live; // by List index; empty until a full hand-out fills it
    std::uint32_t SeenEpoch = 0;
    size_t SweepAt = 0;
    void MarkSlot(std::uint32_t i) {
        if (!TrackSlots || SlotsRebuilt) return;
        if (DirtyMark.size() <= i) DirtyMark.resize((size_t)i + 1, 0);
        if (DirtyMark[i]) return;
        DirtyMark[i] = 1;
        DirtySlots.push_back(i);
    }
};
inline constexpr std::uint32_t kNoCandidate = ~0u;
