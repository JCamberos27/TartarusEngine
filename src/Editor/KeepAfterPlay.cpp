#include "KeepAfterPlay.h"

#include "SceneSerializer.h"
#include "World.h"

#include <unordered_map>

namespace KeepAfterPlay {

namespace {
std::unordered_map<int, entt::entity> EntitiesByOrder(const World& world) {
    std::unordered_map<int, entt::entity> m;
    for (auto [e, o] : world.Registry.view<const OrderComponent>().each()) m[o.Value] = e;
    return m;
}
} // namespace

std::vector<KeptValue> Capture(const World& playWorld, const std::vector<Request>& keeps) {
    std::vector<KeptValue> out;
    if (keeps.empty()) return out;
    const auto byOrder = EntitiesByOrder(playWorld);
    for (const Request& k : keeps) {
        const auto it = byOrder.find(k.Order);
        if (it == byOrder.end()) continue;
        KeptValue v;
        v.Order = k.Order;
        v.Component = k.Component;
        if (k.Component == kTransform) {
            const auto* t = playWorld.Registry.try_get<TransformComponent>(it->second);
            if (!t) continue;
            v.Transform = *t;
        } else {
            v.Preset = SceneSerializer::ComponentToPresetJson(playWorld, it->second, k.Component.c_str());
            if (v.Preset.empty()) continue;
        }
        out.push_back(std::move(v));
    }
    return out;
}

int Apply(World& world, const std::vector<KeptValue>& kept) {
    if (kept.empty()) return 0;
    const auto byOrder = EntitiesByOrder(world);
    int n = 0;
    for (const KeptValue& v : kept) {
        const auto it = byOrder.find(v.Order);
        if (it == byOrder.end()) continue;
        if (v.Component == kTransform) {
            auto* t = world.Registry.try_get<TransformComponent>(it->second);
            if (!t) continue;
            *t = v.Transform;
            ++n;
        } else if (SceneSerializer::ApplyComponentPresetJson(world, it->second, v.Preset)) {
            ++n;
        }
    }
    return n;
}

} // namespace KeepAfterPlay
