#include "FurnitureStorage.h"
#include "Components.h"
#include "Log.h"
#include "Model.h"
#include "Openable.h"
#include "World.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>

namespace FurnitureStorage {

namespace {

std::string Trim(const std::string& s) {
    std::size_t a = 0, b = s.size();
    while (a < b && std::isspace((unsigned char)s[a])) ++a;
    while (b > a && std::isspace((unsigned char)s[b - 1])) --b;
    return s.substr(a, b - a);
}

// One more of `item` in the stacks (its own stack, or a new one at the back).
void AddOne(std::vector<StorageItem>& items, const std::string& item) {
    for (StorageItem& s : items)
        if (s.Item == item) {
            ++s.Count;
            return;
        }
    items.push_back({item, 1});
}

// One unit off the first stack; its id in `out`. False when there is nothing to take.
bool TakeFirst(std::vector<StorageItem>& items, std::string& out) {
    if (items.empty()) return false;
    out = items.front().Item;
    if (--items.front().Count <= 0) items.erase(items.begin());
    return true;
}

// A container starts once per Play: its authored contents become its stacks.
void StartIfNeeded(StorageContainerComponent& c) {
    if (c.Started) return;
    c.Started = true;
    c.Items = ParseContents(c.Contents);
}

// The First Person Controller object (the first one found, as PlayFrame's own lookups take it), or null.
entt::entity Controller(World& world) {
    auto view = world.Registry.view<FirstPersonControllerComponent>();
    return view.begin() == view.end() ? entt::null : *view.begin();
}

// What the player carries, read-only (null when there is no controller or nothing carried yet).
const PlayerInventoryComponent* Carrying(World& world) {
    const entt::entity pc = Controller(world);
    return pc == entt::null ? nullptr : world.Registry.try_get<PlayerInventoryComponent>(pc);
}

// What the player carries, attached to the controller on first use.
PlayerInventoryComponent* CarryingForWrite(World& world) {
    const entt::entity pc = Controller(world);
    return pc == entt::null ? nullptr : &world.Registry.get_or_emplace<PlayerInventoryComponent>(pc);
}

std::string NameOf(World& world, entt::entity e) {
    const auto* nc = world.Registry.try_get<NameComponent>(e);
    return nc ? nc->Name : std::string("(unnamed)");
}

} // namespace

std::vector<StorageItem> ParseContents(const std::string& contents) {
    std::vector<StorageItem> out;
    std::size_t at = 0;
    while (at <= contents.size()) {
        const std::size_t semi = contents.find(';', at);
        const std::string stack = Trim(contents.substr(at, semi == std::string::npos ? std::string::npos : semi - at));
        at = semi == std::string::npos ? contents.size() + 1 : semi + 1;
        if (stack.empty()) continue;
        std::string id = stack;
        int count = 1;
        if (const std::size_t eq = stack.rfind('='); eq != std::string::npos) {
            id = Trim(stack.substr(0, eq));
            const std::string n = Trim(stack.substr(eq + 1));
            char* end = nullptr;
            const long v = std::strtol(n.c_str(), &end, 10);
            if (end == n.c_str() || *end != '\0') continue; // a count that isn't a number: not a stack at all
            count = (int)v;
        }
        if (id.empty() || count < 1) continue;
        bool merged = false;
        for (StorageItem& s : out)
            if (s.Item == id) {
                s.Count += count;
                merged = true;
                break;
            }
        if (!merged) out.push_back({id, count});
    }
    return out;
}

std::string Describe(const std::vector<StorageItem>& items) {
    if (items.empty()) return "empty";
    std::string out;
    for (const StorageItem& s : items) {
        if (!out.empty()) out += ", ";
        out += s.Item + " x" + std::to_string(s.Count);
    }
    return out;
}

int TotalCount(const std::vector<StorageItem>& items) {
    int n = 0;
    for (const StorageItem& s : items) n += s.Count;
    return n;
}

entt::entity Pick(World& world, const glm::vec3& eye, const glm::vec3& forward, float* outDist) {
    const PlayerInventoryComponent* inv = Carrying(world);
    const bool carrying = inv && TotalCount(inv->Items) > 0;
    auto view = world.Registry.view<StorageContainerComponent, OpenableComponent, TransformComponent, RenderableComponent>(
        entt::exclude<InactiveTag>);
    const glm::vec3 dir = glm::normalize(forward);
    entt::entity best = entt::null;
    float bestDist = Openable::kReach;
    for (auto e : view) {
        const auto& c = view.get<StorageContainerComponent>(e);
        const auto& o = view.get<OpenableComponent>(e);
        const auto& r = view.get<RenderableComponent>(e);
        // Only a part that has started and stands open can be reached into, and only when a transfer can
        // happen: it holds something to take, or the player carries something to put in.
        if (!c.Started || !o.Started || o.Progress <= 0.5f || !r.ModelRef) continue;
        if (TotalCount(c.Items) == 0 && !carrying) continue;
        const float d = Openable::RayBox(world.GetCachedWorldTransform(e), r.ModelRef->BoundsMin(), r.ModelRef->BoundsMax(), eye, dir);
        if (d >= 0.0f && d < bestDist) {
            best = e;
            bestDist = d;
        }
    }
    if (best == entt::null || !Openable::Unblocked(world, eye, dir, best, bestDist)) return entt::null;
    if (outDist) *outDist = bestDist;
    return best;
}

bool TakeOne(World& world, entt::entity container, std::string* outItem) {
    auto* c = world.Registry.valid(container) ? world.Registry.try_get<StorageContainerComponent>(container) : nullptr;
    if (!c) return false;
    StartIfNeeded(*c);
    PlayerInventoryComponent* inv = CarryingForWrite(world);
    if (!inv) return false;
    std::string item;
    if (!TakeFirst(c->Items, item)) return false;
    AddOne(inv->Items, item);
    if (outItem) *outItem = item;
    return true;
}

bool PutOne(World& world, entt::entity container, std::string* outItem) {
    auto* c = world.Registry.valid(container) ? world.Registry.try_get<StorageContainerComponent>(container) : nullptr;
    if (!c) return false;
    StartIfNeeded(*c);
    if (c->Capacity > 0 && TotalCount(c->Items) >= c->Capacity) return false;
    PlayerInventoryComponent* inv = CarryingForWrite(world);
    if (!inv) return false;
    std::string item;
    if (!TakeFirst(inv->Items, item)) return false;
    AddOne(c->Items, item);
    if (outItem) *outItem = item;
    return true;
}

std::string ContentsText(World& world, entt::entity container) {
    auto* c = world.Registry.valid(container) ? world.Registry.try_get<StorageContainerComponent>(container) : nullptr;
    if (!c) return "empty";
    StartIfNeeded(*c);
    return Describe(c->Items);
}

std::string CarryingText(World& world) {
    const PlayerInventoryComponent* inv = Carrying(world);
    return inv ? Describe(inv->Items) : "empty";
}

void Update(World& world, const glm::vec3& eye, const glm::vec3& forward, bool interact) {
    auto view = world.Registry.view<StorageContainerComponent>();
    for (auto e : view) StartIfNeeded(view.get<StorageContainerComponent>(e));
    if (!interact) return;
    const entt::entity best = Pick(world, eye, forward);
    if (best == entt::null) return;
    auto& c = world.Registry.get<StorageContainerComponent>(best);
    const glm::vec3 at(world.GetCachedWorldTransform(best)[3]);
    std::string item;
    if (TotalCount(c.Items) > 0) {
        if (!TakeOne(world, best, &item)) return;
        Openable::PlaySound(c.TakeSound, at);
        Log::Info("Storage: took " + item + " from " + NameOf(world, best) + " (it now holds: " + Describe(c.Items) +
                  "; carrying: " + CarryingText(world) + ")");
    } else {
        if (!PutOne(world, best, &item)) {
            Log::Info("Storage: " + NameOf(world, best) + " has no room for anything more");
            return;
        }
        Openable::PlaySound(c.PutSound, at);
        Log::Info("Storage: put " + item + " into " + NameOf(world, best) + " (it now holds: " + Describe(c.Items) +
                  "; carrying: " + CarryingText(world) + ")");
    }
}

} // namespace FurnitureStorage
