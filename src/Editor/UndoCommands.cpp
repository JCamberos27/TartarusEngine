#include "UndoCommands.h"

#include "ComponentRegistry.h"
#include "Log.h"
#include "PrefabMemberRef.h"
#include "SceneSerializer.h"

#include <algorithm>
#include <cstring>
#include <set>

namespace UndoCmd {

// --- Entities -----------------------------------------------------------------------------------------------

bool RefOf(const World& world, entt::entity e, EntityRef& out) {
    if (e == entt::null || !world.Registry.valid(e)) return false;
    int rootOrder = -1, local = -1;
    if (PrefabMemberRef(world, e, rootOrder, local)) {
        out = {rootOrder, local};
        return true;
    }
    const auto* order = world.Registry.try_get<OrderComponent>(e);
    if (!order) return false;
    out = {order->Value, -1};
    return true;
}

void Resolve(const World& world, const EntityRef* refs, size_t count, entt::entity* out) {
    for (size_t i = 0; i < count; ++i) out[i] = entt::null;
    if (count == 0) return;
    auto finish = [&](size_t i) {
        if (out[i] != entt::null && refs[i].Local >= 0) out[i] = PrefabMemberAt(world, out[i], refs[i].Local);
    };
    const auto view = world.Registry.view<const OrderComponent>();
    if (count <= 4) { // a pass per ref beats building a map for the usual one-object edit
        for (size_t i = 0; i < count; ++i) {
            for (auto [e, o] : view.each())
                if (o.Value == refs[i].Order) { out[i] = e; break; }
            finish(i);
        }
        return;
    }
    std::unordered_map<int, size_t> wanted; // order -> first ref index
    wanted.reserve(count);
    for (size_t i = 0; i < count; ++i) wanted.emplace(refs[i].Order, i);
    std::unordered_map<int, entt::entity> found;
    found.reserve(count);
    for (auto [e, o] : view.each())
        if (wanted.count(o.Value)) found.emplace(o.Value, e);
    for (size_t i = 0; i < count; ++i) {
        const auto it = found.find(refs[i].Order);
        if (it != found.end()) out[i] = it->second;
        finish(i);
    }
}

entt::entity Resolve(const World& world, const EntityRef& ref) {
    entt::entity e = entt::null;
    Resolve(world, &ref, 1, &e);
    return e;
}

// --- Fields -------------------------------------------------------------------------------------------------

namespace {
const RegisteredComponent* ComponentAt(const FieldId& f) {
    const auto& all = ComponentRegistry::All();
    if (f.Component < 0 || (size_t)f.Component >= all.size()) return nullptr;
    const RegisteredComponent& rc = all[(size_t)f.Component];
    if (f.Field < 0 || (size_t)f.Field >= rc.Meta.Fields.size()) return nullptr;
    return &rc;
}

bool SameTransform(const TransformComponent& a, const TransformComponent& b) {
    return a.Position == b.Position && a.Rotation == b.Rotation && a.Scale == b.Scale && a.EulerHint == b.EulerHint;
}
} // namespace

FieldId ReflectedField(const char* component, const char* field, bool* ok) {
    const auto& all = ComponentRegistry::All();
    for (size_t c = 0; c < all.size(); ++c) {
        if (std::strcmp(all[c].Meta.Name, component) != 0) continue;
        const auto& fields = all[c].Meta.Fields;
        for (size_t f = 0; f < fields.size(); ++f) {
            if (std::strcmp(fields[f].Name, field) == 0 || ReflectFieldMatchesKey(fields[f], field)) {
                if (ok) *ok = true;
                return FieldId::Reflected((int)c, (int)f);
            }
        }
    }
    if (ok) *ok = false;
    return {};
}

bool SameValue(const Value& a, const Value& b) {
    if (a.index() != b.index()) return false;
    if (const auto* t = std::get_if<TransformComponent>(&a)) return SameTransform(*t, std::get<TransformComponent>(b));
    if (const auto* p = std::get_if<ParentLink>(&a)) {
        const ParentLink& q = std::get<ParentLink>(b);
        return p->Has == q.Has && (!p->Has || p->Parent == q.Parent) && SameTransform(p->Local, q.Local);
    }
    if (const auto* v = std::get_if<bool>(&a)) return *v == std::get<bool>(b);
    if (const auto* v = std::get_if<int>(&a)) return *v == std::get<int>(b);
    if (const auto* v = std::get_if<float>(&a)) return *v == std::get<float>(b);
    if (const auto* v = std::get_if<glm::vec3>(&a)) return *v == std::get<glm::vec3>(b);
    if (const auto* v = std::get_if<std::string>(&a)) return *v == std::get<std::string>(b);
    return true; // both empty
}

bool ReadField(const World& world, entt::entity e, const FieldId& field, Value& out) {
    if (e == entt::null || !world.Registry.valid(e)) return false;
    const auto& reg = world.Registry;
    switch (field.Kind) {
        case FieldKind::Transform: {
            const auto* t = reg.try_get<TransformComponent>(e);
            if (!t) return false;
            out = *t;
            return true;
        }
        case FieldKind::Name: {
            const auto* n = reg.try_get<NameComponent>(e);
            out = n ? n->Name : std::string();
            return true;
        }
        case FieldKind::Parent: {
            const auto* t = reg.try_get<TransformComponent>(e);
            if (!t) return false;
            ParentLink link;
            link.Local = *t;
            const auto* h = reg.try_get<HierarchyComponent>(e);
            if (h && h->Parent != entt::null) {
                if (!RefOf(world, h->Parent, link.Parent)) return false;
                link.Has = true;
            }
            out = link;
            return true;
        }
        case FieldKind::Reflected: {
            const RegisteredComponent* rc = ComponentAt(field);
            if (!rc) return false;
            const void* comp = rc->GetConst(reg, e);
            const ReflectField& f = rc->Meta.Fields[(size_t)field.Field];
            if (!comp || !f.Address) return false;
            const void* p = f.Address(const_cast<void*>(comp)); // only computes a member address
            switch (f.Type) {
                case ReflectFieldType::Bool: out = *static_cast<const bool*>(p); return true;
                case ReflectFieldType::Int:
                case ReflectFieldType::Enum: out = *static_cast<const int*>(p); return true;
                case ReflectFieldType::Float: out = *static_cast<const float*>(p); return true;
                case ReflectFieldType::Vec3:
                case ReflectFieldType::Color: out = *static_cast<const glm::vec3*>(p); return true;
                case ReflectFieldType::String:
                case ReflectFieldType::AssetRef: out = *static_cast<const std::string*>(p); return true;
                case ReflectFieldType::Name: out = ReflectText(f, p); return true;
            }
            return false;
        }
    }
    return false;
}

bool WriteField(World& world, entt::entity e, const FieldId& field, const Value& v) {
    if (e == entt::null || !world.Registry.valid(e)) return false;
    auto& reg = world.Registry;
    switch (field.Kind) {
        case FieldKind::Transform: {
            const auto* t = std::get_if<TransformComponent>(&v);
            auto* live = reg.try_get<TransformComponent>(e);
            if (!t || !live) return false;
            *live = *t;
            return true;
        }
        case FieldKind::Name: {
            const auto* s = std::get_if<std::string>(&v);
            if (!s) return false;
            reg.emplace_or_replace<NameComponent>(e, NameComponent{*s});
            return true;
        }
        case FieldKind::Parent: {
            const auto* link = std::get_if<ParentLink>(&v);
            if (!link || !reg.all_of<TransformComponent>(e)) return false;
            entt::entity parent = entt::null;
            if (link->Has && (parent = Resolve(world, link->Parent)) == entt::null) return false;
            const auto* h = reg.try_get<HierarchyComponent>(e);
            const entt::entity current = h ? h->Parent : entt::null;
            if (current != parent && !world.SetParent(e, parent)) return false;
            reg.get<TransformComponent>(e) = link->Local; // exactly as it was, not SetParent's recomputed one
            return true;
        }
        case FieldKind::Reflected: {
            const RegisteredComponent* rc = ComponentAt(field);
            if (!rc) return false;
            void* comp = rc->Get(reg, e);
            const ReflectField& f = rc->Meta.Fields[(size_t)field.Field];
            if (!comp || !f.Address) return false;
            void* p = f.Address(comp);
            bool changed = false;
            auto put = [&](auto* dst, const auto* src) {
                if (!src) return false;
                changed = !(*dst == *src);
                *dst = *src;
                return true;
            };
            bool ok = false;
            switch (f.Type) {
                case ReflectFieldType::Bool: ok = put(static_cast<bool*>(p), std::get_if<bool>(&v)); break;
                case ReflectFieldType::Int:
                case ReflectFieldType::Enum: ok = put(static_cast<int*>(p), std::get_if<int>(&v)); break;
                case ReflectFieldType::Float: ok = put(static_cast<float*>(p), std::get_if<float>(&v)); break;
                case ReflectFieldType::Vec3:
                case ReflectFieldType::Color: ok = put(static_cast<glm::vec3*>(p), std::get_if<glm::vec3>(&v)); break;
                case ReflectFieldType::String:
                case ReflectFieldType::AssetRef: ok = put(static_cast<std::string*>(p), std::get_if<std::string>(&v)); break;
                case ReflectFieldType::Name:
                    if (const auto* s = std::get_if<std::string>(&v)) {
                        changed = ReflectText(f, p) != *s;
                        SetReflectText(f, p, *s);
                        ok = true;
                    }
                    break;
            }
            if (ok && changed && f.OnChanged) f.OnChanged(world, e, comp);
            return ok;
        }
    }
    return false;
}

// --- ValueCommand -------------------------------------------------------------------------------------------

std::shared_ptr<ValueCommand> ValueCommand::Capture(const World& world, const std::vector<entt::entity>& entities,
                                                    const std::vector<FieldId>& fields) {
    auto cmd = std::make_shared<ValueCommand>();
    cmd->Slots.reserve(entities.size() * fields.size());
    for (entt::entity e : entities) {
        EntityRef ref;
        if (!RefOf(world, e, ref)) return nullptr;
        for (const FieldId& f : fields) {
            Slot s;
            s.Entity = ref;
            s.Field = f;
            if (!ReadField(world, e, f, s.Before)) return nullptr;
            s.After = s.Before;
            cmd->Slots.push_back(std::move(s));
        }
    }
    return cmd->Slots.empty() ? nullptr : cmd;
}

namespace {
std::vector<entt::entity> ResolveSlots(const World& world, const std::vector<ValueCommand::Slot>& slots) {
    std::vector<EntityRef> refs;
    refs.reserve(slots.size());
    for (const auto& s : slots) refs.push_back(s.Entity);
    std::vector<entt::entity> out(refs.size(), entt::entity{entt::null});
    Resolve(world, refs.data(), refs.size(), out.data());
    return out;
}
} // namespace

bool ValueCommand::CaptureAfter(const World& world) {
    const std::vector<entt::entity> live = ResolveSlots(world, Slots);
    for (size_t i = 0; i < Slots.size(); ++i)
        if (!ReadField(world, live[i], Slots[i].Field, Slots[i].After)) return false;
    return true;
}

bool ValueCommand::Apply(World& world, AssetLibrary* assets, bool after) const {
    (void)assets;
    const std::vector<entt::entity> live = ResolveSlots(world, Slots);
    // Everything found first, so a step that no longer fits the scene changes nothing.
    Value scratch;
    for (size_t i = 0; i < Slots.size(); ++i) {
        if (!ReadField(world, live[i], Slots[i].Field, scratch)) return false;
        const Value& v = after ? Slots[i].After : Slots[i].Before;
        if (const auto* link = std::get_if<ParentLink>(&v); link && link->Has && Resolve(world, link->Parent) == entt::null)
            return false;
    }
    bool all = true;
    for (size_t i = 0; i < Slots.size(); ++i)
        all = WriteField(world, live[i], Slots[i].Field, after ? Slots[i].After : Slots[i].Before) && all;
    return all;
}

bool ValueCommand::Merge(const Command& next) {
    const auto* other = dynamic_cast<const ValueCommand*>(&next);
    if (!other || other->Slots.size() != Slots.size()) return false;
    for (size_t i = 0; i < Slots.size(); ++i)
        if (Slots[i].Entity != other->Slots[i].Entity || !(Slots[i].Field == other->Slots[i].Field)) return false;
    for (size_t i = 0; i < Slots.size(); ++i) Slots[i].After = other->Slots[i].After;
    return true;
}

bool ValueCommand::Changes() const {
    for (const auto& s : Slots)
        if (!SameValue(s.Before, s.After)) return true;
    return false;
}

void ValueCommand::Touched(std::vector<int>& orders) const {
    for (const auto& s : Slots) orders.push_back(s.Entity.Order);
}

size_t ValueCommand::Bytes() const {
    size_t n = sizeof(*this) + Slots.capacity() * sizeof(Slot);
    for (const auto& s : Slots)
        for (const Value* v : {&s.Before, &s.After})
            if (const auto* str = std::get_if<std::string>(v)) n += str->capacity();
    return n;
}

// --- EntitiesCommand ----------------------------------------------------------------------------------------

namespace {
entt::entity ParentOf(const World& world, entt::entity e) {
    const auto* h = world.Registry.try_get<HierarchyComponent>(e);
    return h ? h->Parent : entt::null;
}
// The saved entities of `e`'s subtree: a prefab instance root is saved as a stub, its members are not.
void SavedOrders(const World& world, entt::entity e, std::vector<int>& out) {
    if (const auto* o = world.Registry.try_get<OrderComponent>(e)) out.push_back(o->Value);
    if (world.Registry.all_of<PrefabInstanceComponent>(e)) return;
    if (const auto* h = world.Registry.try_get<HierarchyComponent>(e))
        for (entt::entity c : h->Children)
            if (world.Registry.valid(c)) SavedOrders(world, c, out);
}
} // namespace

std::shared_ptr<EntitiesCommand> EntitiesCommand::Capture(const World& world, const std::vector<entt::entity>& roots,
                                                          bool presentAfter) {
    // Topmost only: a root under another root comes along in that one's subtree.
    std::set<entt::entity> all;
    for (entt::entity e : roots)
        if (e != entt::null && world.Registry.valid(e)) all.insert(e);
    std::vector<entt::entity> top;
    for (entt::entity e : roots) {
        if (!all.count(e) || std::find(top.begin(), top.end(), e) != top.end()) continue;
        bool nested = false;
        for (entt::entity a = ParentOf(world, e); a != entt::null; a = ParentOf(world, a))
            if (all.count(a)) { nested = true; break; }
        if (!nested) top.push_back(e);
    }
    if (top.empty()) return nullptr;
    auto cmd = std::make_shared<EntitiesCommand>();
    cmd->m_PresentAfter = presentAfter;
    for (entt::entity e : top) {
        Root r;
        int rootOrder = -1, local = -1;
        if (PrefabMemberRef(world, e, rootOrder, local)) return nullptr; // a member is rebuilt from its prefab
        if (!RefOf(world, e, r.Self)) return nullptr;
        Value link;
        if (!ReadField(world, e, FieldId::Parent(), link)) return nullptr;
        r.Parent = std::get<ParentLink>(link);
        cmd->m_Roots.push_back(r);
        SavedOrders(world, e, cmd->m_Orders);
    }
    cmd->m_Fragment = SceneSerializer::SaveEntitiesToString(world, top);
    if (cmd->m_Fragment.empty()) return nullptr;
    return cmd;
}

bool EntitiesCommand::Apply(World& world, AssetLibrary* assets, bool after) const {
    if (after == m_PresentAfter) return assets && Restore(world, *assets);
    return Remove(world);
}

bool EntitiesCommand::Remove(World& world) const {
    std::vector<EntityRef> refs;
    for (const Root& r : m_Roots) refs.push_back(r.Self);
    std::vector<entt::entity> live(refs.size(), entt::entity{entt::null});
    Resolve(world, refs.data(), refs.size(), live.data());
    for (entt::entity e : live)
        if (e == entt::null) return false;
    for (entt::entity e : live)
        if (world.Registry.valid(e)) world.DestroyEntityAndChildren(e);
    return true;
}

bool EntitiesCommand::Restore(World& world, AssetLibrary& assets) const {
    // Their orders must be free (two entities with one order would be one entity to every other step), and
    // every root's parent there.
    {
        const std::unordered_set<int> mine(m_Orders.begin(), m_Orders.end());
        for (auto [e, o] : world.Registry.view<const OrderComponent>().each())
            if (mine.count(o.Value)) return false;
        for (const Root& r : m_Roots)
            if (r.Parent.Has && Resolve(world, r.Parent.Parent) == entt::null) return false;
    }
    std::vector<entt::entity> created;
    std::unordered_map<int, entt::entity> bySavedOrder;
    if (!SceneSerializer::AppendEntitiesFromString(world, assets, m_Fragment, created, &bySavedOrder) || created.empty())
        return false;
    // The append gave them fresh orders: the ones they had come back, so every step naming them finds them.
    for (const auto& [order, e] : bySavedOrder) {
        if (!world.Registry.valid(e)) continue;
        world.Registry.emplace_or_replace<OrderComponent>(e, order);
        world.EnsureNextOrderAtLeast(order + 1);
    }
    for (entt::entity e : created)
        if (world.Registry.valid(e)) world.SortChildrenByOrder(e);
    for (const Root& r : m_Roots) {
        const auto it = bySavedOrder.find(r.Self.Order);
        if (it == bySavedOrder.end() || !world.Registry.valid(it->second)) continue;
        // The fragment stored a parented root in world space; SetParent keeps that pose, and the exact local
        // transform it had goes back on top.
        if (r.Parent.Has) world.SetParent(it->second, Resolve(world, r.Parent.Parent));
        if (auto* t = world.Registry.try_get<TransformComponent>(it->second)) *t = r.Parent.Local;
    }
    world.SyncActiveInHierarchy();
    return true;
}

void EntitiesCommand::Touched(std::vector<int>& orders) const {
    orders.insert(orders.end(), m_Orders.begin(), m_Orders.end());
}

size_t EntitiesCommand::Bytes() const {
    return sizeof(*this) + m_Fragment.capacity() + m_Roots.capacity() * sizeof(Root) + m_Orders.capacity() * sizeof(int);
}

// --- Replay -------------------------------------------------------------------------------------------------

void NoteReplay(std::vector<ReplayOp>& replay, const std::shared_ptr<Command>& cmd, bool after) {
    if (!replay.empty() && replay.back().Cmd == cmd && replay.back().After != after) {
        replay.pop_back();
        return;
    }
    replay.push_back({cmd, after});
}

int ApplyReplay(World& world, AssetLibrary* assets, const std::vector<ReplayOp>& replay) {
    int failed = 0;
    for (const ReplayOp& op : replay) {
        if (op.Cmd && op.Cmd->Apply(world, assets, op.After)) continue;
        ++failed;
    }
    if (failed) Log::Warn("Undo: " + std::to_string(failed) + " step(s) couldn't be re-applied over the restored scene.");
    return failed;
}

std::unordered_set<int> TouchedOrders(const std::vector<ReplayOp>& replay) {
    std::vector<int> orders;
    for (const ReplayOp& op : replay)
        if (op.Cmd) op.Cmd->Touched(orders);
    return std::unordered_set<int>(orders.begin(), orders.end());
}

// --- SceneIndex ---------------------------------------------------------------------------------------------

namespace {
// The keys SceneSerializer::SaveToString(world, assets) adds for the AssetLibrary (its kLibraryKeys).
constexpr const char* kLibraryKeys[] = {"hasAssetLibrarySnapshot", "libraryModels", "libraryTextures", "libraryMaterials",
                                        "libraryPrefabs", "assetFolders", "removedDiskFolders", "assetMeta"};
constexpr const char* kEntityArrays[] = {"boxes", "models", "empties", "prefabInstances"};

bool IsSpace(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

// Past one JSON value starting at s[i] (after any space); false on text that isn't one.
bool SkipValue(std::string_view s, size_t& i) {
    while (i < s.size() && IsSpace(s[i])) ++i;
    int depth = 0;
    while (i < s.size()) {
        const char c = s[i];
        if (c == '"') {
            for (++i; i < s.size() && s[i] != '"'; ++i)
                if (s[i] == '\\') ++i;
            if (i >= s.size()) return false;
            ++i;
            if (depth == 0) return true;
            continue;
        }
        if (c == '{' || c == '[') ++depth;
        else if (c == '}' || c == ']') {
            if (depth == 0) return true; // a primitive's end
            if (--depth == 0) { ++i; return true; }
        } else if (c == ',' && depth == 0) return true;
        ++i;
    }
    return depth == 0;
}

std::string_view Trim(std::string_view v) {
    while (!v.empty() && IsSpace(v.front())) v.remove_prefix(1);
    while (!v.empty() && IsSpace(v.back())) v.remove_suffix(1);
    return v;
}

// The members of the object `obj` as (key, value) text slices.
bool Members(std::string_view obj, std::vector<std::pair<std::string_view, std::string_view>>& out) {
    out.clear();
    obj = Trim(obj);
    if (obj.size() < 2 || obj.front() != '{' || obj.back() != '}') return false;
    size_t i = 1;
    for (;;) {
        while (i < obj.size() && IsSpace(obj[i])) ++i;
        if (i >= obj.size()) return false;
        if (obj[i] == '}') return true;
        if (obj[i] != '"') return false;
        const size_t keyStart = ++i;
        while (i < obj.size() && obj[i] != '"') i += obj[i] == '\\' ? 2 : 1;
        if (i >= obj.size()) return false;
        const std::string_view key = obj.substr(keyStart, i - keyStart);
        ++i;
        while (i < obj.size() && IsSpace(obj[i])) ++i;
        if (i >= obj.size() || obj[i] != ':') return false;
        ++i;
        const size_t valueStart = i;
        if (!SkipValue(obj, i)) return false;
        out.emplace_back(key, Trim(obj.substr(valueStart, i - valueStart)));
        while (i < obj.size() && IsSpace(obj[i])) ++i;
        if (i < obj.size() && obj[i] == ',') ++i;
    }
}

// The elements of the array `arr` as text slices.
bool Elements(std::string_view arr, std::vector<std::string_view>& out) {
    out.clear();
    arr = Trim(arr);
    if (arr.size() < 2 || arr.front() != '[' || arr.back() != ']') return false;
    size_t i = 1;
    for (;;) {
        while (i < arr.size() && IsSpace(arr[i])) ++i;
        if (i >= arr.size()) return false;
        if (arr[i] == ']') return true;
        const size_t start = i;
        if (!SkipValue(arr, i)) return false;
        out.push_back(Trim(arr.substr(start, i - start)));
        while (i < arr.size() && IsSpace(arr[i])) ++i;
        if (i < arr.size() && arr[i] == ',') ++i;
    }
}

std::uint64_t Fnv(std::uint64_t h, std::string_view s) {
    for (unsigned char c : s) {
        h ^= c;
        h *= 1099511628211ull;
    }
    return h;
}
constexpr std::uint64_t kFnvBasis = 1469598103934665603ull;

bool ParseInt(std::string_view v, int& out) {
    if (v.empty()) return false;
    long long x = 0;
    size_t i = 0;
    const bool neg = v[0] == '-';
    if (neg) i = 1;
    if (i >= v.size()) return false;
    for (; i < v.size(); ++i) {
        if (v[i] < '0' || v[i] > '9') return false;
        x = x * 10 + (v[i] - '0');
        if (x > 2147483647ll) return false;
    }
    out = static_cast<int>(neg ? -x : x);
    return true;
}
} // namespace

SceneIndex IndexScene(std::string_view text) {
    SceneIndex index;
    std::vector<std::pair<std::string_view, std::string_view>> top, members;
    std::vector<std::string_view> elements;
    if (!Members(text, top)) return index;
    struct Saved { int Order; bool HasOrder; int Id; int ParentId; std::uint64_t Hash; };
    std::vector<Saved> saved;
    for (const auto& [key, value] : top) {
        bool library = false, entities = false;
        for (const char* k : kLibraryKeys) library = library || key == k;
        for (const char* k : kEntityArrays) entities = entities || key == k;
        if (library) continue;
        if (!entities) {
            index.Settings.emplace_back(std::string(key), Fnv(kFnvBasis, value));
            continue;
        }
        if (!Elements(value, elements)) return index;
        for (std::string_view element : elements) {
            if (!Members(element, members)) return index;
            Saved s{0, false, -1, -1, Fnv(kFnvBasis, key)}; // its array is part of what it is
            for (const auto& [k, v] : members) {
                if (k == "id") { ParseInt(v, s.Id); continue; }
                if (k == "parentId") { ParseInt(v, s.ParentId); continue; }
                if (k == "order") s.HasOrder = ParseInt(v, s.Order);
                s.Hash = Fnv(Fnv(Fnv(s.Hash, k), "\x1f"), v);
                s.Hash = Fnv(s.Hash, "\x1e");
            }
            saved.push_back(s);
        }
    }
    std::unordered_map<int, int> orderOfId;
    for (const Saved& s : saved)
        if (s.Id >= 0) orderOfId[s.Id] = s.HasOrder ? s.Order : -2;
    index.Unordered = kFnvBasis;
    for (const Saved& s : saved) {
        const auto parent = orderOfId.find(s.ParentId);
        const int parentOrder = s.ParentId < 0 ? -1 : parent == orderOfId.end() ? -3 : parent->second;
        const std::string tail = "\x1dparent:" + std::to_string(parentOrder);
        const std::uint64_t h = Fnv(s.Hash, tail);
        if (s.HasOrder) index.Entities[s.Order] ^= h; // a repeated order makes both sides' hash of it differ
        else index.Unordered = Fnv(index.Unordered, std::string_view(reinterpret_cast<const char*>(&h), sizeof h));
    }
    index.Ok = true;
    return index;
}

bool SameOutside(const SceneIndex& a, const SceneIndex& b, const std::unordered_set<int>& ignore) {
    if (!a.Ok || !b.Ok) return false;
    if (a.Settings != b.Settings || a.Unordered != b.Unordered) return false;
    for (const auto& [order, hash] : a.Entities) {
        if (ignore.count(order)) continue;
        const auto it = b.Entities.find(order);
        if (it == b.Entities.end() || it->second != hash) return false;
    }
    for (const auto& [order, hash] : b.Entities)
        if (!ignore.count(order) && !a.Entities.count(order)) return false;
    return true;
}

} // namespace UndoCmd
