#include "Openable.h"
#include "Interaction.h"
#include "SetupWatch.h"
#include "World.h"
#include "Components.h"
#include "Model.h"
#include "PhysicsWorld.h"
#include "PhysicsTypes.h" // RaycastHit

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <algorithm>
#include <atomic>
#include <cmath>

namespace Openable {

namespace {
using Kind = OpenableComponent::MotionKind;

constexpr float kBounceBack = 0.15f; // of the full travel: how far a part that meets somebody eases back

float Ease(float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

// Ease's inverse: the progress at which the part has moved `s` of the way.
float Uneased(float s) {
    s = std::clamp(s, 0.0f, 1.0f);
    return 0.5f - std::sin(std::asin(1.0f - 2.0f * s) / 3.0f);
}

// The depth (local Z, metres) of the model this entity hangs under, or 0 without one.
float ParentDepth(World& world, entt::entity e) {
    const auto* h = world.Registry.try_get<HierarchyComponent>(e);
    if (!h || h->Parent == entt::null || !world.Registry.valid(h->Parent)) return 0.0f;
    const auto* r = world.Registry.try_get<RenderableComponent>(h->Parent);
    const auto* t = world.Registry.try_get<TransformComponent>(h->Parent);
    const Model* rm = r ? world.ModelOf(*r) : nullptr;
    if (!rm) return 0.0f;
    return (rm->BoundsMax().z - rm->BoundsMin().z) * (t ? std::abs(t->Scale.z) : 1.0f);
}

// Where Play starts it: shut, open, or (Start Ajar) part of the way, with its full swing still Amount.
float StartProgress(const OpenableComponent& o) {
    return o.StartOpen ? (o.StartAjar > 0.0f ? Uneased(std::max(o.StartAjar, 0.01f)) : 1.0f) : 0.0f;
}

void Apply(World& world, entt::entity e, OpenableComponent& o, TransformComponent& t) {
    glm::vec3 pos;
    glm::quat rot;
    Pose(o.Motion, o.ResolvedAmount, o.PoseMin, o.PoseMax, t.Scale, o.BasePosition, o.BaseRotation, o.Progress, pos, rot, o.SwingBack);
    t.Position = pos;
    t.Rotation = rot;
    world.TransformChanged(e);
}

void Start(World& world, entt::entity e, OpenableComponent& o, TransformComponent& t, const Model& m) {
    o.Started = true;
    o.BasePosition = t.Position;
    o.BaseRotation = t.Rotation;
    // The part's own box collider, when it has one, is the solid panel; the model's bounds also take in the handles
    // sticking out either face, which would put a hinge out in the air beside the door.
    o.PoseMin = m.BoundsMin();
    o.PoseMax = m.BoundsMax();
    const auto* c = world.Registry.try_get<ColliderComponent>(e);
    if (c && c->Kind == ColliderComponent::Shape::Box && glm::all(glm::greaterThan(c->HalfExtents, glm::vec3(0.0f)))) {
        o.PoseMin = c->Center - c->HalfExtents;
        o.PoseMax = c->Center + c->HalfExtents;
    }
    o.ResolvedAmount = o.Amount > 0.0f ? o.Amount : DefaultAmount(o.Motion, m.BoundsMin(), m.BoundsMax(), ParentDepth(world, e));
    // Ajar: it starts part of the way, but its full swing is still Amount, so one Interact opens it the rest of the way.
    o.Progress = o.Target = StartProgress(o);
    if (o.Progress > 0.0f) Apply(world, e, o, t); // posed where it starts: a Start Open door is open when Play begins, not only flagged
}

// The part's box collider in the world with the part posed at `progress` (false: it has no box collider).
bool LeafBoxAt(World& world, entt::entity e, const OpenableComponent& o, const TransformComponent& t, float progress,
               glm::vec3& centre, glm::vec3& half, glm::quat& rot) {
    const auto* c = world.Registry.try_get<ColliderComponent>(e);
    if (!c || c->Kind != ColliderComponent::Shape::Box) return false;
    glm::vec3 pos;
    glm::quat q;
    Pose(o.Motion, o.ResolvedAmount, o.PoseMin, o.PoseMax, t.Scale, o.BasePosition, o.BaseRotation, progress, pos, q, o.SwingBack);
    glm::mat4 parent(1.0f);
    if (const auto* h = world.Registry.try_get<HierarchyComponent>(e); h && h->Parent != entt::null && world.Registry.valid(h->Parent))
        parent = world.GetCachedWorldTransform(h->Parent);
    const glm::mat4 m = parent * glm::translate(glm::mat4(1.0f), pos) * glm::mat4_cast(q) * glm::scale(glm::mat4(1.0f), t.Scale);
    centre = glm::vec3(m * glm::vec4(c->Center, 1.0f));
    glm::mat3 axes(1.0f);
    for (int i = 0; i < 3; ++i) {
        const float l = glm::length(glm::vec3(m[i]));
        if (l > 1e-6f) axes[i] = glm::vec3(m[i]) / l;
        half[i] = std::abs(c->HalfExtents[i]) * l;
    }
    rot = glm::quat_cast(axes);
    return true;
}

// Whether the part, posed at `progress`, would be in a character (a hair smaller: only a real overlap, not a graze).
bool InSomebody(World& world, entt::entity e, const OpenableComponent& o, const TransformComponent& t, float progress) {
    glm::vec3 centre, half;
    glm::quat rot;
    if (!LeafBoxAt(world, e, o, t, progress, centre, half, rot)) return false;
    half = glm::max(half - glm::vec3(0.005f), glm::vec3(0.001f));
    const float q[4] = {rot.x, rot.y, rot.z, rot.w};
    return PhysicsWorld::BoxOverlapsCharacters(&centre.x, &half.x, q) > 0;
}

// Whether moving the part from `from` to `to` would run it into a character on the way (a hinge checked every 10 degrees).
bool SwingsIntoSomebody(World& world, entt::entity e, const OpenableComponent& o, const TransformComponent& t, float from, float to) {
    const bool hinge = (Kind)o.Motion != Kind::SlideOut && (Kind)o.Motion != Kind::SlideLeft && (Kind)o.Motion != Kind::SlideRight;
    const float degrees = hinge ? o.ResolvedAmount * std::abs(Ease(to) - Ease(from)) : 0.0f;
    const int n = std::max(1, (int)std::ceil(degrees / 10.0f));
    for (int i = 1; i <= n; ++i)
        if (InSomebody(world, e, o, t, from + (to - from) * (float)i / (float)n)) return true;
    return false;
}

// The doors' Play-start setup (Start) is run by Update for whatever hasn't started; see SetupWatch.h.
using StartWatch = SetupWatch<struct OpenableStartTag, OpenableComponent, RenderableComponent>;
} // namespace

float DefaultAmount(int motion, const glm::vec3& lo, const glm::vec3& hi, float parentDepth) {
    switch ((Kind)motion) {
        case Kind::HingeLeft:
        case Kind::HingeRight: return 100.0f;
        case Kind::Lid: return 95.0f;
        case Kind::FlapDown: return 85.0f;
        case Kind::FlapUp: return 90.0f;
        case Kind::SlideOut: return parentDepth > 0.05f ? 0.7f * parentDepth : 0.3f;
        case Kind::SlideLeft:
        case Kind::SlideRight: return 0.9f * (hi.x - lo.x);
    }
    return 0.0f;
}

void Pose(int motion, float amount, const glm::vec3& lo, const glm::vec3& hi, const glm::vec3& scale,
          const glm::vec3& basePos, const glm::quat& baseRot, float t, glm::vec3& outPos, glm::quat& outRot, bool back) {
    outPos = basePos;
    outRot = baseRot;
    const float s = Ease(t);
    if (s <= 0.0f) return;
    switch ((Kind)motion) {
        case Kind::SlideOut: outPos = basePos + baseRot * glm::vec3(0.0f, 0.0f, amount * s); return;
        case Kind::SlideLeft: outPos = basePos + baseRot * glm::vec3(-amount * s, 0.0f, 0.0f); return;
        case Kind::SlideRight: outPos = basePos + baseRot * glm::vec3(amount * s, 0.0f, 0.0f); return;
        default: break;
    }
    // The hinge line and which way round it opens, so the free edge always comes out toward local +Z. A side hinge's
    // pin is on the front face, the side it swings to, so the open door stands in the doorway clear of the jamb.
    const glm::vec3 c = (lo + hi) * 0.5f;
    glm::vec3 pivot, axis;
    float sign;
    switch ((Kind)motion) {
        case Kind::HingeLeft: pivot = {lo.x, c.y, hi.z}; axis = {0.0f, 1.0f, 0.0f}; sign = -1.0f; break;
        case Kind::HingeRight: pivot = {hi.x, c.y, hi.z}; axis = {0.0f, 1.0f, 0.0f}; sign = 1.0f; break;
        case Kind::Lid: pivot = {c.x, lo.y, lo.z}; axis = {1.0f, 0.0f, 0.0f}; sign = -1.0f; break;
        case Kind::FlapDown: pivot = {c.x, lo.y, hi.z}; axis = {1.0f, 0.0f, 0.0f}; sign = 1.0f; break;
        case Kind::FlapUp: pivot = {c.x, hi.y, hi.z}; axis = {1.0f, 0.0f, 0.0f}; sign = -1.0f; break;
        default: return;
    }
    // Swing Back: the mirror image through the door's plane - the pin on the back face, the free edge out toward -Z.
    if (back && (Kind)motion != Kind::Lid) {
        pivot.z = lo.z;
        sign = -sign;
    }
    const glm::quat q = glm::angleAxis(glm::radians(sign * amount * s), axis);
    // Turned about the hinge in the entity's scaled space: the hinge line itself stays put.
    const glm::vec3 p = scale * pivot;
    outRot = baseRot * q;
    outPos = basePos + baseRot * (p - q * p);
}

float RayBox(const glm::mat4& xform, const glm::vec3& lo, const glm::vec3& hi, const glm::vec3& origin,
             const glm::vec3& dir) {
    const glm::mat4 inv = glm::inverse(xform);
    const glm::vec3 o = glm::vec3(inv * glm::vec4(origin, 1.0f));
    const glm::vec3 d = glm::vec3(inv * glm::vec4(dir, 0.0f));
    float t0 = -1e30f, t1 = 1e30f;
    for (int i = 0; i < 3; ++i) {
        if (std::abs(d[i]) < 1e-9f) {
            if (o[i] < lo[i] || o[i] > hi[i]) return -1.0f;
            continue;
        }
        float a = (lo[i] - o[i]) / d[i], b = (hi[i] - o[i]) / d[i];
        if (a > b) std::swap(a, b);
        t0 = std::max(t0, a);
        t1 = std::min(t1, b);
        if (t0 > t1) return -1.0f;
    }
    if (t1 < 0.0f) return -1.0f;
    return std::max(t0, 0.0f); // from inside the box: right here
}

bool Unblocked(World& world, const glm::vec3& eye, const glm::vec3& dir, entt::entity target, float dist) {
    // Whatever solid the ray meets first is the part, its body, or no nearer than it (a cabinet's collider is a box
    // around its doors). The ray is cast once a frame for every kind that asks (Interaction).
    return Interaction::Unblocked(world, eye, dir, target, dist);
}

entt::entity Pick(World& world, const glm::vec3& eye, const glm::vec3& forward, float* outDist) {
    auto view = world.Registry.view<OpenableComponent, TransformComponent, RenderableComponent>(entt::exclude<InactiveTag>);
    const glm::vec3 dir = glm::normalize(forward);
    entt::entity best = entt::null;
    float bestDist = kReach;
    for (auto e : view) {
        const auto& r = view.get<RenderableComponent>(e);
        const Model* rm = world.ModelOf(r);
        if (!rm || !view.get<OpenableComponent>(e).Started) continue;
        const glm::mat4& xform = world.GetCachedWorldTransform(e);
        if (!Interaction::MayReach(xform, rm->BoundsMin(), rm->BoundsMax(), eye, bestDist)) continue;
        const float d = RayBox(xform, rm->BoundsMin(), rm->BoundsMax(), eye, dir);
        if (d >= 0.0f && d < bestDist) {
            best = e;
            bestDist = d;
        }
    }
    if (best == entt::null || !Unblocked(world, eye, dir, best, bestDist)) return entt::null;
    if (outDist) *outDist = bestDist;
    return best;
}

void Update(World& world, const glm::vec3& eye, const glm::vec3& forward, bool interact, float dt) {
    auto view = world.Registry.view<OpenableComponent, TransformComponent, RenderableComponent>(entt::exclude<InactiveTag>);
    // Start what was added since (a model still loading is looked at again next frame).
    if (StartWatch& watch = StartWatch::Of(world.Registry); watch.Pending) {
        watch.Pending = false;
        for (auto e : view) {
            auto& o = view.get<OpenableComponent>(e);
            const auto& r = view.get<RenderableComponent>(e);
            if (o.Started) continue;
            if (Model* rm = world.ModelOf(r)) Start(world, e, o, view.get<TransformComponent>(e), *rm);
            else watch.Pending = true;
        }
    }
    if (interact) {
        float dist = 0.0f;
        const entt::entity best = Pick(world, eye, forward, &dist);
        if (best != entt::null) {
            auto& o = view.get<OpenableComponent>(best);
            if (o.Target > 0.5f) o.Target = 0.0f;
            else Open(world, best);
        }
    }
    for (auto e : view) {
        auto& o = view.get<OpenableComponent>(e);
        const auto& r = view.get<RenderableComponent>(e);
        if (!o.Started || !r.ModelId || o.Progress == o.Target) continue;
        const float step = dt / std::max(o.OpenTime, 0.01f);
        const float next = o.Target > o.Progress ? std::min(o.Target, o.Progress + step) : std::max(o.Target, o.Progress - step);
        auto& t = view.get<TransformComponent>(e);
        // Swinging into somebody (the player, either way it moves): it stops short, eases back a little the way it
        // came, and stays there until it's used again. (Already in someone - spawned there - it carries on, not to trap them.)
        if (SwingsIntoSomebody(world, e, o, t, o.Progress, next) && !InSomebody(world, e, o, t, o.Progress)) {
            const float back = std::clamp(o.Progress + (next > o.Progress ? -kBounceBack : kBounceBack), 0.0f, 1.0f);
            o.Target = SwingsIntoSomebody(world, e, o, t, o.Progress, back) ? o.Progress : back; // boxed in: just stops
            continue;
        }
        o.Progress = next;
        Apply(world, e, o, t);
    }
}

void SetAll(World& world, float t) {
    auto view = world.Registry.view<OpenableComponent, TransformComponent, RenderableComponent>();
    for (auto e : view) {
        auto& o = view.get<OpenableComponent>(e);
        const auto& r = view.get<RenderableComponent>(e);
        Model* rm = world.ModelOf(r);
        if (!rm) continue;
        if (!o.Started) Start(world, e, o, view.get<TransformComponent>(e), *rm);
        o.Progress = o.Target = std::clamp(t, 0.0f, 1.0f);
        Apply(world, e, o, view.get<TransformComponent>(e));
    }
}

std::vector<Saved> Save(World& world) {
    std::vector<Saved> out;
    auto view = world.Registry.view<OpenableComponent, TransformComponent>();
    for (auto e : view) {
        const auto& o = view.get<OpenableComponent>(e);
        const auto& t = view.get<TransformComponent>(e);
        out.push_back({e, t.Position, t.Rotation, o.Started, o.Progress, o.Target, world.Registry.all_of<DeactivatedTag>(e)});
    }
    return out;
}

void Restore(World& world, const std::vector<Saved>& saved) {
    for (const Saved& s : saved) {
        if (!world.Registry.valid(s.Entity)) continue;
        auto* o = world.Registry.try_get<OpenableComponent>(s.Entity);
        auto* t = world.Registry.try_get<TransformComponent>(s.Entity);
        if (!o || !t) continue;
        t->Position = s.Position;
        t->Rotation = s.Rotation;
        world.TransformChanged(s.Entity);
        o->Started = s.Started;
        if (!s.Started) StartWatch::Of(world.Registry).Pending = true;
        o->Progress = s.Progress;
        o->Target = s.Target;
        const bool tagged = world.Registry.all_of<DeactivatedTag>(s.Entity);
        if (s.Deactivated && !tagged) world.Registry.emplace<DeactivatedTag>(s.Entity);
        else if (!s.Deactivated && tagged) world.Registry.remove<DeactivatedTag>(s.Entity);
    }
}

Posed PoseStart(World& world) {
    Posed out;
    // The view Play's Update uses: an inactive openable isn't started by Play, so it isn't posed here either.
    auto view = world.Registry.view<OpenableComponent, TransformComponent, RenderableComponent>(entt::exclude<InactiveTag>);
    for (auto e : view) {
        auto& o = view.get<OpenableComponent>(e);
        const auto& r = view.get<RenderableComponent>(e);
        Model* rm = world.ModelOf(r);
        if (!rm) continue;
        if (!o.Started) {
            Start(world, e, o, view.get<TransformComponent>(e), *rm); // poses it only when it starts open
        } else {
            // Already started (an earlier Play or SetAll): back to its start pose, as a fresh Play would begin it.
            o.Progress = o.Target = StartProgress(o);
            Apply(world, e, o, view.get<TransformComponent>(e));
        }
        if (o.Progress > 0.0f) {
            const auto* nc = world.Registry.try_get<NameComponent>(e);
            out.Open.push_back(nc ? nc->Name : std::string("(unnamed)"));
        } else {
            ++out.Shut;
        }
    }
    return out;
}

Hidden HideDoorLeaves(World& world, const std::function<bool(const glm::vec3&)>& indoors) {
    Hidden out;
    world.RebuildWorldTransformCache(); // the leaves measured where they stand now
    std::vector<entt::entity> hide;
    auto view = world.Registry.view<OpenableComponent, TransformComponent>();
    for (auto e : view) {
        const auto& o = view.get<OpenableComponent>(e);
        const auto* r = world.Registry.try_get<RenderableComponent>(e);
        using M = OpenableComponent::MotionKind;
        const M m = (M)o.Motion;
        const bool leafMotion = m == M::HingeLeft || m == M::HingeRight || m == M::SlideLeft || m == M::SlideRight;
        const Model* rm = r ? world.ModelOf(*r) : nullptr;
        if (!leafMotion || !rm || world.Registry.any_of<InactiveTag, DeactivatedTag>(e)) {
            ++out.Other;
            continue;
        }
        // The model's box in the world: door-sized?
        const glm::mat4 x = world.GetCachedWorldTransform(e);
        const glm::vec3 lo = rm->BoundsMin(), hi = rm->BoundsMax();
        glm::vec3 wlo(1e30f), whi(-1e30f);
        for (int c = 0; c < 8; ++c) {
            const glm::vec3 q((c & 1) ? hi.x : lo.x, (c & 2) ? hi.y : lo.y, (c & 4) ? hi.z : lo.z);
            const glm::vec3 w = glm::vec3(x * glm::vec4(q, 1.0f));
            wlo = glm::min(wlo, w);
            whi = glm::max(whi, w);
        }
        const glm::vec3 size = whi - wlo;
        if (size.y < kDoorMinHeight || std::max(size.x, size.z) < kDoorMinWidth) {
            ++out.Other;
            continue;
        }
        const auto* nc = world.Registry.try_get<NameComponent>(e);
        const std::string name = nc ? nc->Name : std::string("(unnamed)");
        // Exterior: a side of the leaf is outside every baked room. Its sides are along its thinnest axis in the world
        // (local +Z for the usual model, front facing +Z), flattened: a door's two rooms are side by side.
        const glm::vec3 mid = glm::vec3(x * glm::vec4((lo + hi) * 0.5f, 1.0f));
        int thin = 2;
        float thinLen = 1e30f;
        for (int i = 0; i < 3; ++i) {
            const float len = glm::length(glm::vec3(x[i])) * (hi[i] - lo[i]);
            if (len < thinLen) { thinLen = len; thin = i; }
        }
        glm::vec3 front = glm::vec3(x[thin]);
        front.y = 0.0f;
        if (glm::length(front) < 1e-6f) front = glm::vec3(x[2].x, 0.0f, x[2].z);
        front = glm::length(front) > 1e-6f ? glm::normalize(front) : glm::vec3(0.0f, 0.0f, 1.0f);
        if (!indoors || !indoors(mid + front * kDoorSideProbe) || !indoors(mid - front * kDoorSideProbe)) {
            out.Exterior.push_back(name);
            continue;
        }
        hide.push_back(e);
        out.Leaves.push_back(name);
    }
    for (entt::entity e : hide) world.Registry.emplace<DeactivatedTag>(e); // after the walk: the view stays untouched
    return out;
}

namespace {
std::atomic<bool> g_BakePosed{false};
}
void SetBakePosed(bool posed) { g_BakePosed.store(posed); }
bool BakePosed() { return g_BakePosed.load(); }

bool Open(World& world, entt::entity e) {
    auto* o = world.Registry.valid(e) ? world.Registry.try_get<OpenableComponent>(e) : nullptr;
    if (!o || !o->Started || o->Target > 0.5f) return false;
    o->Target = 1.0f;
    return true;
}

} // namespace Openable
