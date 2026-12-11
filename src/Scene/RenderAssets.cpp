#include "RenderAssets.h"
#include "Components.h"
#include "MaterialAsset.h"
#include "Model.h"
#include <entt/entt.hpp>

namespace RenderAssetsDetail {
template <class T>
std::uint32_t SlotPool<T>::Alloc(T&& value) {
    std::uint32_t i;
    if (!m_Free.empty()) {
        i = m_Free.back();
        m_Free.pop_back();
    } else {
        i = m_Count;
        auto& chunk = m_Chunks[i >> kChunkBits];
        if (!chunk) chunk = std::make_unique<Slot[]>(kChunkSize);
        ++m_Count;
    }
    Slot& s = At(i);
    s.Value = std::move(value);
    s.Live = true;
    return i | (s.Gen << kIndexBits);
}

template <class T>
void SlotPool<T>::Free(std::uint32_t index) {
    Slot& s = At(index);
    s.Value = T{};
    s.Live = false;
    s.Gen = (s.Gen + 1u) & ((1u << (32u - kIndexBits)) - 1u);
    if (s.Gen == 0) s.Gen = 1;
    m_Free.push_back(index);
}

template <class T>
void SlotPool<T>::Clear() {
    for (auto& c : m_Chunks) c.reset();
    m_Count = 1;
    m_Free.clear();
}
} // namespace RenderAssetsDetail


RenderAssetTable::RenderAssetTable() = default;
RenderAssetTable::~RenderAssetTable() = default;

ModelHandle RenderAssetTable::AddModel(std::shared_ptr<Model> model) {
    if (!model) return {};
    const auto it = m_ModelIndex.find(model.get());
    if (it != m_ModelIndex.end()) return ModelHandle{it->second};
    const Model* key = model.get();
    const std::uint32_t h = m_Models.Alloc(std::move(model));
    m_ModelIndex.emplace(key, h);
    m_Due = true;
    return ModelHandle{h};
}

std::uint64_t RenderAssetTable::HashSlots(const MaterialSlots& slots) {
    std::uint64_t h = 1469598103934665603ull ^ slots.size();
    for (const auto& m : slots) {
        h ^= (std::uint64_t)(std::uintptr_t)m.get();
        h *= 1099511628211ull;
        h ^= h >> 29;
    }
    return h;
}

MaterialSlotsHandle RenderAssetTable::FindSlots(const MaterialSlots& slots, std::uint64_t hash) const {
    const auto [b, e] = m_SlotIndex.equal_range(hash);
    for (auto it = b; it != e; ++it) {
        const auto* s = m_Slots.Find(it->second);
        if (s && s->Value.Slots == slots) return MaterialSlotsHandle{it->second};
    }
    return {};
}

MaterialSlotsHandle RenderAssetTable::AddSlots(const MaterialSlots& slots) {
    if (slots.empty()) return {};
    const std::uint64_t hash = HashSlots(slots);
    if (const MaterialSlotsHandle found = FindSlots(slots, hash)) return found;
    const std::uint32_t h = m_Slots.Alloc(SlotList{slots, hash});
    m_SlotIndex.emplace(hash, h);
    m_Due = true;
    return MaterialSlotsHandle{h};
}

MaterialSlotsHandle RenderAssetTable::AddSlots(MaterialSlots&& slots) {
    if (slots.empty()) return {};
    const std::uint64_t hash = HashSlots(slots);
    if (const MaterialSlotsHandle found = FindSlots(slots, hash)) return found;
    const std::uint32_t h = m_Slots.Alloc(SlotList{std::move(slots), hash});
    m_SlotIndex.emplace(hash, h);
    m_Due = true;
    return MaterialSlotsHandle{h};
}

int RenderAssetTable::Collect(const entt::registry& reg) {
    m_Due = false;
    using ModelPool = RenderAssetsDetail::SlotPool<std::shared_ptr<Model>>;
    const std::uint32_t nModels = m_Models.Count(), nSlots = m_Slots.Count();
    // One mark array for both tables: bit 0 a model index is named, bit 1 a list index is.
    m_Mark.assign(std::max(nModels, nSlots), 0);
    auto markModel = [&](ModelHandle h) {
        if (m_Models.Find(h.Value)) m_Mark[ModelPool::IndexOf(h.Value)] |= 1;
    };
    auto markSlots = [&](MaterialSlotsHandle h) {
        if (m_Slots.Find(h.Value)) m_Mark[ModelPool::IndexOf(h.Value)] |= 2;
    };
    if (const auto* rs = reg.storage<RenderableComponent>()) {
        for (const RenderableComponent& r : *rs) {
            markModel(r.ModelId);
            markSlots(r.MaterialsId);
        }
    }
    if (const auto* ds = reg.storage<DetachedMeshComponent>())
        for (const DetachedMeshComponent& d : *ds) markModel(d.ModelId);
    if (const auto* cs = reg.storage<LightCircuitComponent>()) // a circuit's on / off / authored lists, while it runs
        for (const LightCircuitComponent& c : *cs) {
            markSlots(c.OnMaterials);
            markSlots(c.OffMaterials);
            markSlots(c.AuthoredMaterials);
        }

    int freed = 0;
    for (std::uint32_t i = 1; i < nModels; ++i) {
        auto& s = m_Models.At(i);
        if (!s.Live || (m_Mark[i] & 1)) continue;
        m_ModelIndex.erase(s.Value.get());
        m_Models.Free(i);
        ++freed;
    }
    for (std::uint32_t i = 1; i < nSlots; ++i) {
        auto& s = m_Slots.At(i);
        if (!s.Live || (m_Mark[i] & 2)) continue;
        const std::uint32_t handle = i | (s.Gen << ModelPool::kIndexBits);
        const auto [b, e] = m_SlotIndex.equal_range(s.Value.Hash);
        for (auto it = b; it != e; ++it)
            if (it->second == handle) { m_SlotIndex.erase(it); break; }
        m_Slots.Free(i);
        ++freed;
    }
    return freed;
}

void RenderAssetTable::Watch(entt::registry& reg) {
    reg.on_destroy<RenderableComponent>().connect<&RenderAssetTable::NoteDestroy>(*this);
    reg.on_destroy<DetachedMeshComponent>().connect<&RenderAssetTable::NoteDestroy>(*this);
}

namespace {
using TablePtr = std::shared_ptr<RenderAssetTable>;
} // namespace

RenderAssetTable& RenderAssetsOf(entt::registry& reg) {
    if (auto* t = reg.ctx().find<TablePtr>()) return **t;
    auto& t = reg.ctx().emplace<TablePtr>(std::make_shared<RenderAssetTable>());
    t->Watch(reg);
    return *t;
}

const RenderAssetTable& RenderAssetsOf(const entt::registry& reg) {
    if (const auto* t = reg.ctx().find<TablePtr>()) return **t;
    static const RenderAssetTable* const s_Empty = new RenderAssetTable(); // a registry no World owns, read before any add
    return *s_Empty;
}
