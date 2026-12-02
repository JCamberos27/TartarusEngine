#include "HoloSight.h"

#include "Components.h"
#include "Log.h"
#include "SceneReferences.h"
#include "World.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

namespace HoloSight {

namespace {
int g_PlayerSetting = 0; // the step the player last chose; 0 = never (each sight keeps its own)

entt::entity Parent(const World& world, entt::entity e) {
    const auto* h = world.Registry.try_get<HierarchyComponent>(e);
    return h ? h->Parent : entt::null;
}
} // namespace

entt::entity AimPoint(const World& world, entt::entity e, const HoloSightComponent& c) {
    if (!c.AimPoint.empty()) return Gameplay::ResolveSceneReference(world, e, c.AimPoint);
    // The enclosing Optic Attachment (this object or above it), through its own Aim Point reference.
    for (entt::entity at = e; world.Registry.valid(at); at = Parent(world, at)) {
        if (const auto* o = world.Registry.try_get<OpticAttachmentComponent>(at))
            return Gameplay::ResolveSceneReference(world, at, o->AimPoint);
        if (at == Parent(world, at)) break;
    }
    return entt::null;
}

int ClampSetting(const HoloSightComponent& c, int setting) { return std::clamp(setting, 1, std::max(c.Steps, 1)); }

float SettingBrightness(const HoloSightComponent& c, int setting) {
    const int steps = std::max(c.Steps, 1);
    const float lo = std::max(c.MinBrightness, 1e-7f), hi = std::max(c.MaxBrightness, lo);
    if (steps == 1) return hi;
    const float t = (float)(ClampSetting(c, setting) - 1) / (float)(steps - 1);
    return lo * std::pow(hi / lo, t);
}

bool IsNightVisionSetting(const HoloSightComponent& c, int setting) {
    return ClampSetting(c, setting) <= std::clamp(c.NightVisionSteps, 0, std::max(c.Steps, 1));
}

bool ResolveAxis(const World& world, entt::entity e, const HoloSightComponent& c, glm::vec3& axisModel) {
    const entt::entity aim = AimPoint(world, e, c);
    if (!world.Registry.valid(aim)) return false;
    // Both are rigid parts of one weapon, so the line in this entity's own frame holds whatever pose the gun is in
    // (the shader applies the draw's own model matrix).
    const float facing = c.AimFacing == (int)HoloSightComponent::Facing::MinusZ ? -1.0f : 1.0f;
    const glm::vec3 forward = facing * glm::vec3(world.ComposeWorldTransform(aim)[2]);
    const glm::mat3 own(world.ComposeWorldTransform(e));
    if (glm::dot(forward, forward) < 1e-12f || std::abs(glm::determinant(own)) < 1e-12f) return false;
    const glm::vec3 local = glm::inverse(own) * forward;
    if (glm::dot(local, local) < 1e-12f) return false;
    axisModel = glm::normalize(local);
    return true;
}

bool PlayerOwned(const World& world, entt::entity e) {
    return world.Registry.any_of<ViewModelTag, OwnerViewOnlyTag, HiddenFromOwnerTag>(e);
}

void Update(World& world) {
    auto& reg = world.Registry;
    auto sights = reg.view<HoloSightComponent>();
    // Draw states whose sight went away (removed in the Inspector): the glass goes back to its material's values.
    if (!reg.storage<HoloSightDrawState>().empty()) {
        auto stale = reg.view<HoloSightDrawState>(entt::exclude<HoloSightComponent>);
        std::vector<entt::entity> gone(stale.begin(), stale.end());
        for (auto e : gone) reg.remove<HoloSightDrawState>(e);
    }
    if (sights.begin() == sights.end()) return;
    for (auto e : sights) {
        auto& c = sights.get<HoloSightComponent>(e);
        if (g_PlayerSetting > 0 && PlayerOwned(world, e)) c.Setting = ClampSetting(c, g_PlayerSetting);
        HoloSightDrawState s;
        s.HasAxis = ResolveAxis(world, e, c, s.Axis);
        s.Brightness = c.Enabled ? SettingBrightness(c, c.Setting) : 0.0f;
        reg.get_or_emplace<HoloSightDrawState>(e) = s;
    }
}

int StepPlayerSights(World& world, int delta) {
    auto sights = world.Registry.view<HoloSightComponent>();
    int current = g_PlayerSetting;
    const HoloSightComponent* first = nullptr;
    for (auto e : sights)
        if (PlayerOwned(world, e)) {
            first = &sights.get<HoloSightComponent>(e);
            break;
        }
    if (!first) return 0;
    if (current <= 0) current = first->Setting;
    const int next = ClampSetting(*first, current + delta);
    if (next == g_PlayerSetting && g_PlayerSetting > 0) return next; // at the end stop already
    g_PlayerSetting = next;
    for (auto e : sights)
        if (PlayerOwned(world, e)) {
            auto& c = sights.get<HoloSightComponent>(e);
            c.Setting = ClampSetting(c, next);
        }
    char msg[96];
    std::snprintf(msg, sizeof msg, "Reticle brightness %d/%d%s", next, std::max(first->Steps, 1),
                  IsNightVisionSetting(*first, next) ? " (night vision)" : "");
    Log::Info(msg);
    return next;
}

int PlayerSetting() { return g_PlayerSetting; }
void ResetPlayerSetting() { g_PlayerSetting = 0; }

} // namespace HoloSight
