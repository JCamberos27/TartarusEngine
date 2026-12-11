#pragma once
// "Something was added that needs its one-time setup", kept per registry and raised by EnTT's signals, so a system that
// used to scan every frame for components not yet started scans only after one was added (or changed, or its entity came
// back from inactive) and then goes quiet:
//
//     using LampSetup = SetupWatch<struct LampTag, LampComponent, RenderableComponent>;
//     auto& watch = LampSetup::Of(world.Registry);
//     if (watch.Pending) {
//         watch.Pending = false;            // lowered first: setup that adds components raises it again
//         for (...) if (!c.Started) { if (ready) Start(c); else watch.Pending = true; } // waiting on something: look again
//     }
//
// Raised by: a listed component constructed, or patched (registry.patch), and InactiveTag removed (an entity that
// wasn't set up while it was off). Whatever else clears a Started flag has to Raise (registry.patch does it too).
// The watch lives in the registry's context, so a new registry starts Pending and it goes with the registry.
#include "Components.h"

#include <entt/entt.hpp>

template <typename Tag, typename... Components>
struct SetupWatch {
    bool Pending = true;

    void OnChange(entt::registry&, entt::entity) { Pending = true; }

    static SetupWatch& Of(entt::registry& registry) {
        if (auto* w = registry.ctx().template find<SetupWatch>()) return *w;
        auto& w = registry.ctx().template emplace<SetupWatch>();
        (registry.template on_construct<Components>().template connect<&SetupWatch::OnChange>(w), ...);
        (registry.template on_update<Components>().template connect<&SetupWatch::OnChange>(w), ...);
        registry.template on_destroy<InactiveTag>().template connect<&SetupWatch::OnChange>(w);
        return w;
    }
};
