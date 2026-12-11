#pragma once
// What a RenderableComponent draws, held outside the registry (refactor Phase 3e). The component keeps two 32-bit
// handles; the World's RenderAssetTable owns the Model and the material slot list they name. So the registry owns
// nothing, a component copies as plain data, and destroying an entity frees no GPU resource in the middle of a view.
//
//   ModelHandle          one Model object. Interned by identity: the same shared_ptr gives the same handle, so two
//                        entities that share a Model (a pooled casing) share a handle, and handle equality is model
//                        equality.
//   MaterialSlotsHandle  one per-submesh override list (null or missing slot: the submesh's imported material; the
//                        empty list: all imported). Interned by content, and never changed once made: an edit makes a
//                        new list, so the same handle always means the same slots, and entities with equal overrides
//                        share one list (one address for the renderer's batching).
//
// Nothing counts references. What no RenderableComponent or DetachedMeshComponent of the registry names any more is
// freed by Collect, which the World runs once a frame (RebuildWorldTransformCache) when an entity lost its renderer or
// a new asset came in since the last one, and before a scene load releases the library's cache. A handle kept outside
// the registry across that point is not safe; keep the shared_ptr instead. A freed slot is reused with its generation
// bumped, so a stale handle resolves to null, never to another entity's model.
//
// Main thread only for Add* and Collect. Get from any thread while nothing adds: slots live in fixed chunks that never
// move, so the references Get returns stay valid until Collect frees their slot.

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>
#include <entt/entity/fwd.hpp>

class Model;
struct MaterialAsset;

using MaterialSlots = std::vector<std::shared_ptr<MaterialAsset>>;

struct ModelHandle {
    std::uint32_t Value = 0;
    constexpr explicit operator bool() const { return Value != 0; }
    friend constexpr bool operator==(ModelHandle a, ModelHandle b) { return a.Value == b.Value; }
    friend constexpr bool operator!=(ModelHandle a, ModelHandle b) { return a.Value != b.Value; }
};

struct MaterialSlotsHandle {
    std::uint32_t Value = 0; // 0: no overrides (the empty list)
    constexpr explicit operator bool() const { return Value != 0; }
    friend constexpr bool operator==(MaterialSlotsHandle a, MaterialSlotsHandle b) { return a.Value == b.Value; }
    friend constexpr bool operator!=(MaterialSlotsHandle a, MaterialSlotsHandle b) { return a.Value != b.Value; }
};

namespace RenderAssetsDetail {
// A slot table: index 0 is never used (the null handle), handle = index | generation << kIndexBits.
template <class T>
class SlotPool {
public:
    static constexpr std::uint32_t kIndexBits = 22; // 4M slots
    static constexpr std::uint32_t kIndexMask = (1u << kIndexBits) - 1u;
    static constexpr std::uint32_t kChunkBits = 11;
    static constexpr std::uint32_t kChunkSize = 1u << kChunkBits;
    static constexpr std::uint32_t kMaxChunks = (kIndexMask + 1u) >> kChunkBits;

    struct Slot {
        T Value{};
        std::uint32_t Gen = 1;
        bool Live = false;
    };

    // The slot a handle names, or null for the null handle, a freed slot or an old generation.
    const Slot* Find(std::uint32_t handle) const {
        const std::uint32_t i = handle & kIndexMask;
        if (i == 0 || i >= m_Count) return nullptr;
        const Slot& s = m_Chunks[i >> kChunkBits][i & (kChunkSize - 1u)];
        return s.Live && s.Gen == (handle >> kIndexBits) ? &s : nullptr;
    }
    Slot& At(std::uint32_t index) { return m_Chunks[index >> kChunkBits][index & (kChunkSize - 1u)]; }
    const Slot& At(std::uint32_t index) const { return m_Chunks[index >> kChunkBits][index & (kChunkSize - 1u)]; }
    static std::uint32_t IndexOf(std::uint32_t handle) { return handle & kIndexMask; }

    // A free slot (reused first), live, holding `value`; returns its handle.
    std::uint32_t Alloc(T&& value);
    // Frees the slot at `index`: its value reset, its generation bumped.
    void Free(std::uint32_t index);
    std::uint32_t Count() const { return m_Count; } // one past the highest index ever used
    std::size_t Live() const { return (std::size_t)(m_Count - 1u) - m_Free.size(); }
    void Clear();

private:
    std::array<std::unique_ptr<Slot[]>, kMaxChunks> m_Chunks;
    std::uint32_t m_Count = 1;
    std::vector<std::uint32_t> m_Free;
};
} // namespace RenderAssetsDetail

class RenderAssetTable {
public:
    RenderAssetTable();
    ~RenderAssetTable();
    RenderAssetTable(const RenderAssetTable&) = delete;
    RenderAssetTable& operator=(const RenderAssetTable&) = delete;

    // The handle of `model` (null for null): its existing one when it is in the table already.
    ModelHandle AddModel(std::shared_ptr<Model> model);
    // The handle of a list with this content (the null handle for an empty list).
    MaterialSlotsHandle AddSlots(const MaterialSlots& slots);
    MaterialSlotsHandle AddSlots(MaterialSlots&& slots);

    Model* Get(ModelHandle h) const {
        const auto* s = m_Models.Find(h.Value);
        return s ? s->Value.get() : nullptr;
    }
    const std::shared_ptr<Model>& Shared(ModelHandle h) const {
        const auto* s = m_Models.Find(h.Value);
        return s ? s->Value : s_NoModel;
    }
    const MaterialSlots& Get(MaterialSlotsHandle h) const {
        const auto* s = m_Slots.Find(h.Value);
        return s ? s->Value.Slots : s_NoSlots;
    }

    // Frees every model and list no RenderableComponent / DetachedMeshComponent of `reg` names. Returns how many.
    int Collect(const entt::registry& reg);
    // Something may be unreferenced since the last Collect: a renderer left, or something was added.
    bool CollectDue() const { return m_Due; }
    void MarkCollectDue() { m_Due = true; }
    // Connects the registry's signals that mark a collect due (a renderer or a detached mesh destroyed).
    void Watch(entt::registry& reg);

    std::size_t ModelCount() const { return m_Models.Live(); }
    std::size_t SlotListCount() const { return m_Slots.Live(); }

private:
    struct SlotList {
        MaterialSlots Slots;
        std::uint64_t Hash = 0;
    };
    static std::uint64_t HashSlots(const MaterialSlots& slots);
    MaterialSlotsHandle FindSlots(const MaterialSlots& slots, std::uint64_t hash) const;
    void NoteDestroy(entt::registry&, entt::entity) { m_Due = true; }

    RenderAssetsDetail::SlotPool<std::shared_ptr<Model>> m_Models;
    RenderAssetsDetail::SlotPool<SlotList> m_Slots;
    std::unordered_map<const Model*, std::uint32_t> m_ModelIndex;       // model -> handle
    std::unordered_multimap<std::uint64_t, std::uint32_t> m_SlotIndex;  // content hash -> handle
    std::vector<std::uint8_t> m_Mark;                                   // Collect's scratch
    bool m_Due = false;

    // Inline, not defined in the .cpp: the engine DLLs export functions only, so a data member would not link.
    static inline const std::shared_ptr<Model> s_NoModel{};
    static inline const MaterialSlots s_NoSlots{};
};

// The table of the World that owns `reg` (a bare registry gets one of its own, kept in its context).
RenderAssetTable& RenderAssetsOf(entt::registry& reg);
const RenderAssetTable& RenderAssetsOf(const entt::registry& reg);
