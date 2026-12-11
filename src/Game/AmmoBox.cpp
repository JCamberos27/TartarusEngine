#include "AmmoBox.h"
#include "Animation.h"
#include "Components.h"
#include "Log.h"
#include "Model.h"
#include "Interaction.h"
#include "Openable.h"
#include "SetupWatch.h"
#include "World.h"

#include <algorithm>
#include <vector>

namespace AmmoBox {
namespace {

// A carton is about 12 cm long: its box grows by this much each way, so a glance at it is enough.
constexpr float kGrab = 0.05f;

int OpenClip(const Model& m) {
    if (m.AnimationCount() == 0) return -1;
    const int c = m.FindAnimation("Open");
    return c >= 0 ? c : 0;
}

// What is added is started on the next Start; the usual frame looks at nothing (see SetupWatch.h).
using StartWatch = SetupWatch<struct AmmoBoxStartTag, AmmoBoxComponent, RenderableComponent>;

void Start(World& world) {
    StartWatch& watch = StartWatch::Of(world.Registry);
    if (!watch.Pending) return;
    watch.Pending = false;
    auto view = world.Registry.view<AmmoBoxComponent, RenderableComponent>();
    for (auto e : view) {
        auto& b = view.get<AmmoBoxComponent>(e);
        if (b.Started) continue;
        b.Started = true;
        b.Progress = 0.0f;
        b.Opening = false;
        Pose(world, e, 0.0f);
    }
}

} // namespace

bool Pose(World& world, entt::entity e, float t) {
    if (!world.Registry.all_of<AmmoBoxComponent>(e)) return false;
    auto* r = world.Registry.try_get<RenderableComponent>(e);
    Model* rm = r ? world.ModelOf(*r) : nullptr;
    if (!rm) return false;
    Model& m = *rm;
    const int clip = OpenClip(m);
    if (clip < 0) return false;
    static thread_local std::vector<LocalTRS> pose;
    t = std::clamp(t, 0.0f, 1.0f);
    m.SampleLocalPose(clip, t * m.AnimationLength(clip), AnimationWrapMode::ClampForever, pose);
    m.SetLocalPose(pose);
    return true;
}

entt::entity Pick(World& world, const glm::vec3& eye, const glm::vec3& forward, float* outDist) {
    auto view = world.Registry.view<AmmoBoxComponent, RenderableComponent>(entt::exclude<InactiveTag>);
    const glm::vec3 dir = glm::normalize(forward);
    entt::entity best = entt::null;
    float bestDist = Openable::kReach;
    for (auto e : view) {
        const auto& r = view.get<RenderableComponent>(e);
        Model* rm = world.ModelOf(r);
        if (!rm || !view.get<AmmoBoxComponent>(e).Started) continue;
        glm::vec3 lo, hi;
        rm->PosedBounds(lo, hi);
        const glm::mat4& xform = world.GetCachedWorldTransform(e);
        if (!Interaction::MayReach(xform, lo - glm::vec3(kGrab), hi + glm::vec3(kGrab), eye, bestDist)) continue;
        const float d = Openable::RayBox(xform, lo - glm::vec3(kGrab), hi + glm::vec3(kGrab), eye, dir);
        if (d >= 0.0f && d < bestDist) {
            best = e;
            bestDist = d;
        }
    }
    if (best == entt::null || !Interaction::Unblocked(world, eye, dir, best, bestDist)) return entt::null;
    if (outDist) *outDist = bestDist;
    return best;
}

std::string Update(World& world, const glm::vec3& eye, const glm::vec3& forward, bool interact, float dt) {
    Start(world);
    std::string taken;
    if (interact) {
        const entt::entity e = Pick(world, eye, forward);
        if (e != entt::null) {
            auto& b = world.Registry.get<AmmoBoxComponent>(e);
            // A shut box (no "Open" clip: the game's) is taken at once; one that opens is opened first, then taken.
            const auto* r = world.Registry.try_get<RenderableComponent>(e);
            Model* rm = r ? world.ModelOf(*r) : nullptr;
            const bool opens = rm && OpenClip(*rm) >= 0;
            if (opens && b.Progress <= 0.0f && !b.Opening) {
                b.Opening = true;
            } else if (!opens || b.Progress >= 1.0f) {
                taken = b.Caliber.Text();
                world.Registry.emplace_or_replace<DeactivatedTag>(e);
                world.SyncActiveInHierarchy();
                Interaction::Invalidate(world); // its collider is gone with it
                Log::Info("[AmmoBox] took a box of " + (taken.empty() ? std::string("(no caliber)") : taken));
            }
        }
    }
    auto view = world.Registry.view<AmmoBoxComponent>(entt::exclude<InactiveTag>);
    for (auto e : view) {
        auto& b = view.get<AmmoBoxComponent>(e);
        if (!b.Opening) continue;
        b.Progress = std::min(1.0f, b.Progress + dt / std::max(0.05f, b.OpenTime));
        if (b.Progress >= 1.0f) b.Opening = false;
        Pose(world, e, b.Progress);
    }
    return taken;
}

} // namespace AmmoBox
