#include "SurfaceQuery.h"

#include "Components.h"
#include "Renderer/MaterialAsset.h"
#include "Renderer/Model.h"
#include "World.h"

#include <algorithm>
#include <cctype>
#include <filesystem>

namespace {
using S = PhysicalSurface;

bool NameHasLod0(const World& world, entt::entity e) {
    const auto* nc = world.Registry.try_get<NameComponent>(e);
    if (!nc) return false;
    std::string n = nc->Name;
    std::transform(n.begin(), n.end(), n.begin(), [](unsigned char c) { return (char)std::tolower(c); });
    return n.find("lod0") != std::string::npos;
}

const RenderableComponent* RenderableFor(const World& world, entt::entity& e) {
    // A collider without a model of its own (a prefab's collider child) is part of its parent's.
    for (int up = 0; up < 2 && world.Registry.valid(e); ++up) {
        if (const auto* r = world.Registry.try_get<RenderableComponent>(e)) return r;
        const auto* h = world.Registry.try_get<HierarchyComponent>(e);
        if (!h || h->Parent == entt::null) break;
        e = h->Parent;
        // A tree's capsules ("Tree_collider") sit beside its LOD meshes under an empty LOD Group: the struck
        // collider's parent has no model, its LOD0 sibling is the one to read (else the first child with one).
        if (world.Registry.all_of<RenderableComponent>(e)) continue;
        if (const auto* ph = world.Registry.try_get<HierarchyComponent>(e)) {
            entt::entity first = entt::null;
            for (entt::entity c : ph->Children) {
                if (!world.Registry.valid(c) || !world.Registry.all_of<RenderableComponent>(c)) continue;
                if (NameHasLod0(world, c)) {
                    e = c;
                    return &world.Registry.get<RenderableComponent>(c);
                }
                if (first == entt::null) first = c;
            }
            if (first != entt::null) {
                e = first;
                return &world.Registry.get<RenderableComponent>(first);
            }
        }
    }
    return nullptr;
}

// Slot i's surface: the scene's material on the slot, else the model's own for that mesh.
S SlotSurface(const MaterialSlots& slots, const Model* model, int i) {
    if (i < (int)slots.size() && slots[(size_t)i]) return slots[(size_t)i]->Mat.Surface;
    if (model && i < model->MeshCount()) return model->MeshMaterial(i).Surface;
    return S::Default;
}

int SlotCount(const MaterialSlots& slots, const Model* model) {
    return std::max((int)slots.size(), model ? model->MeshCount() : 0);
}
} // namespace

namespace SurfaceQuery {

S FromName(const std::string& name) {
    std::string n = name;
    std::transform(n.begin(), n.end(), n.begin(), [](unsigned char c) { return (char)std::tolower(c); });
    // First match wins: the specific before the general (sheet metal before metal, bark before wood, plywood before
    // wood, metal before rock: "iron" in a rock's name is rarer than "stone" in a metal one).
    struct Row {
        S Surface;
        const char* Words[14];
    };
    static const Row kRows[] = {
        {S::Water, {"water", "puddle", "pond", "stream", nullptr}},
        {S::Glass, {"glass", "window", "mirror", nullptr}},
        {S::SheetMetal, {"sheetmetal", "sheet_metal", "sheet metal", "corrugat", "roofing", "tin_roof", nullptr}},
        {S::Metal, {"metal", "steel", "iron", "grate", "pipe", "alumin", "rail", "chrome", "brass", "copper", nullptr}},
        {S::Flesh, {"skin", "flesh", nullptr}},
        {S::Fabric, {"fabric", "cloth", "curtain", "carpet", "rug", "mattress", "sofa", "couch", "pillow", "blanket",
                     "upholster", "textile", nullptr}},
        {S::Plastic, {"plastic", "rubber", "vinyl", nullptr}},
        {S::Foliage, {"leaf", "leaves", "foliage", "fern", "bush", "shrub", "ivy", "hedge", nullptr}},
        {S::Bark, {"bark", "trunk", "tree", "branch", "stump", nullptr}},
        {S::Plywood, {"plywood", "osb", "particleboard", "chipboard", "mdf", nullptr}},
        {S::Wood, {"wood", "plank", "timber", "log", "crate", "fence", "beam", "parquet", nullptr}},
        {S::Mud, {"mud", nullptr}},
        {S::Sand, {"sand", nullptr}},
        {S::Grass, {"grass", "lawn", "moss", "turf", nullptr}},
        {S::Dirt, {"dirt", "soil", "gravel", "terrain", "ground", "forest_floor", "debris", nullptr}},
        {S::Bricks, {"brick", nullptr}},
        {S::Asphalt, {"asphalt", "road", nullptr}},
        {S::Tiles, {"tile", "ceramic", "porcelain", nullptr}},
        {S::Plaster, {"plaster", "drywall", "stucco", "wallpaper", nullptr}},
        {S::Rock, {"rock", "stone", "cliff", "boulder", "pebble", nullptr}},
        {S::Concrete, {"concrete", "cement", "wall", nullptr}},
    };
    for (const Row& r : kRows)
        for (const char* const* w = r.Words; *w; ++w)
            if (n.find(*w) != std::string::npos) return r.Surface;
    return S::Default;
}

S OfEntity(const World& world, std::uint32_t entity, bool* mixed) {
    if (mixed) *mixed = false;
    auto e = static_cast<entt::entity>(entity);
    if (entity == 0xFFFFFFFFu || !world.Registry.valid(e)) return S::Default;
    const entt::entity struck = e;
    const RenderableComponent* r = RenderableFor(world, e);
    std::string names;
    if (r) {
        const MaterialSlots& slots = world.MaterialsOf(*r);
        const Model* model = world.ModelOf(*r);
        S authored = S::Default;
        const int n = SlotCount(slots, model);
        for (int i = 0; i < n; ++i) {
            const S s = SlotSurface(slots, model, i);
            if (s == S::Default) continue;
            if (authored == S::Default) authored = s;
            else if (s != authored) {
                if (mixed) *mixed = true;
                return S::Default;
            }
        }
        if (authored != S::Default) return authored;
        for (const auto& m : slots)
            if (m) names += m->Name + " ";
        if (model) names += std::filesystem::u8path(model->Path()).stem().u8string() + " ";
    }
    for (entt::entity x : {struck, e}) {
        if (const auto* t = world.Registry.try_get<TagComponent>(x)) names += t->Tag + " ";
        if (const auto* nc = world.Registry.try_get<NameComponent>(x)) names += nc->Name + " ";
        if (x == e) break;
    }
    return FromName(names);
}

S At(const World& world, std::uint32_t entity, const glm::vec3& point, const glm::vec3& dir) {
    bool mixed = false;
    const S whole = OfEntity(world, entity, &mixed);
    if (!mixed) return whole;
    auto e = static_cast<entt::entity>(entity);
    const RenderableComponent* r = RenderableFor(world, e);
    const Model* model = r ? world.ModelOf(*r) : nullptr;
    if (!model) return S::Default;
    // The triangle under the point: a short ray along the flight, from just before it.
    const glm::vec3 d = glm::length(dir) > 1e-4f ? glm::normalize(dir) : glm::vec3(0.0f, -1.0f, 0.0f);
    float t = 0.0f;
    int mesh = -1;
    if (!model->RaycastTriangles(world.GetCachedWorldTransform(e), point - d * 0.05f, d, t, nullptr, 0.0f, &mesh) || t > 0.1f ||
        mesh < 0)
        return S::Default;
    return SlotSurface(world.MaterialsOf(*r), model, mesh);
}

} // namespace SurfaceQuery

PhysicalSurface SurfaceCache::At(const World& world, std::uint32_t entity, const glm::vec3& point, const glm::vec3& dir) {
    for (const Memo& m : m_Memo)
        if (m.Entity == entity && entity != 0xFFFFFFFFu)
            return m.Mixed ? SurfaceQuery::At(world, entity, point, dir) : m.Surface;
    Memo m;
    m.Entity = entity;
    m.Surface = SurfaceQuery::OfEntity(world, entity, &m.Mixed);
    m_Memo[m_Next] = m;
    m_Next = (m_Next + 1) % m_Memo.size();
    return m.Mixed ? SurfaceQuery::At(world, entity, point, dir) : m.Surface;
}
