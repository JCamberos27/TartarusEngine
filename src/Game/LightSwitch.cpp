#include "LightSwitch.h"
#include "Components.h"
#include "Log.h"
#include "MaterialAsset.h"
#include "Model.h"
#include "Interaction.h"
#include "Openable.h"
#include "SetupWatch.h"
#include "ReflectionProbeCapture.h"
#include "World.h"

#include <glm/gtc/quaternion.hpp>
#include <algorithm>
#include <unordered_map>

namespace LightSwitch {
namespace {

// A switch plate is a few centimetres across: its box grows by this much each way, so a glance at it is enough.
constexpr float kGrab = 0.04f;
// One gang of a multi-gang plate (a switch with no model of its own, picked by its rocker): the rockers sit 45 mm
// apart, so across the plate (the rocker's local Z) its box grows only to half the gap between them; up, down and out
// of the wall as a single plate's.
constexpr glm::vec3 kGangGrab(0.03f, 0.03f, 0.0085f);

// How many started switches work `circuit`.
int SwitchCount(World& world, StringId circuit) {
    int n = 0;
    auto v = world.Registry.view<LightSwitchComponent>();
    for (auto e : v) {
        const auto& s = v.get<LightSwitchComponent>(e);
        if (s.Started && s.Circuit.Id() == circuit) ++n;
    }
    return n;
}

std::shared_ptr<MaterialAsset> WithGlow(const std::shared_ptr<MaterialAsset>& m, float glow) {
    if (!m || glow == 1.0f) return m;
    auto c = std::make_shared<MaterialAsset>(*m);
    c->Mat.EmissiveStrength *= glow;
    return c;
}

bool Glows(const std::shared_ptr<MaterialAsset>& m) {
    return m && !m->Missing && m->Mat.EmissiveStrength > 0.0f &&
           (m->Mat.EmissiveMap || glm::dot(m->Mat.EmissiveColor, m->Mat.EmissiveColor) > 0.0f);
}

void StartCircuitPiece(World& world, entt::entity e, LightCircuitComponent& c) {
    c.Started = true;
    c.AuthoredOff = world.Registry.all_of<DeactivatedTag>(e);
    auto* r = world.Registry.try_get<RenderableComponent>(e);
    c.AuthoredMaterials = r ? r->MaterialsId : MaterialSlotsHandle{};
    c.OnMaterials = c.OffMaterials = {};
    if (!r || c.Glow <= 0.0f) return;
    // Every submesh, not only the overridden ones: a fitting placed straight from its model has no override slots at
    // all (it draws the model's imported materials), so a glowing submesh gets one here, made from what it imported.
    const MaterialSlots& authored = world.MaterialsOf(*r);
    Model* model = world.ModelOf(*r);
    const int slots = std::max((int)authored.size(), model ? model->MeshCount() : 0);
    MaterialSlots onSlots, offSlots;
    bool any = false;
    for (int i = 0; i < slots; ++i) {
        std::shared_ptr<MaterialAsset> m = i < (int)authored.size() ? authored[i] : nullptr;
        if (!m && model && i < model->MeshCount()) {
            auto imported = std::make_shared<MaterialAsset>();
            imported->Mat = model->MeshMaterial(i);
            if (Glows(imported)) m = imported;
        }
        any = any || Glows(m);
        onSlots.push_back(WithGlow(m, c.Glow));
        if (Glows(m)) {
            auto off = std::make_shared<MaterialAsset>(*m);
            off->Mat.EmissiveStrength = 0.0f;
            offSlots.push_back(off);
        } else {
            offSlots.push_back(m);
        }
    }
    if (any) { // else nothing on it glows: leave its materials alone
        c.OnMaterials = world.Assets().AddSlots(std::move(onSlots));
        c.OffMaterials = world.Assets().AddSlots(std::move(offSlots));
    }
}

void StartSwitch(World& world, entt::entity e, LightSwitchComponent& s) {
    s.Started = true;
    s.On = s.StartOn;
    s.RockerEntity = entt::null;
    if (s.Rocker.empty()) return;
    // The rocker: the first descendant by that name.
    std::vector<entt::entity> todo{e};
    while (!todo.empty() && s.RockerEntity == entt::null) {
        const entt::entity cur = todo.back();
        todo.pop_back();
        const auto* h = world.Registry.try_get<HierarchyComponent>(cur);
        if (!h) continue;
        for (entt::entity c : h->Children) {
            const auto* n = world.Registry.try_get<NameComponent>(c);
            if (n && n->Name == s.Rocker) { s.RockerEntity = c; break; }
            todo.push_back(c);
        }
    }
    if (s.RockerEntity != entt::null)
        if (const auto* t = world.Registry.try_get<TransformComponent>(s.RockerEntity)) s.RockerBase = t->Rotation;
}

void PoseRocker(World& world, LightSwitchComponent& s) {
    if (s.RockerEntity == entt::null || !world.Registry.valid(s.RockerEntity)) return;
    auto* t = world.Registry.try_get<TransformComponent>(s.RockerEntity);
    if (!t) return;
    t->Rotation = s.RockerBase * glm::angleAxis(glm::radians(s.Up ? -s.RockerAngle : s.RockerAngle), glm::vec3(0, 0, 1));
    world.TransformChanged(s.RockerEntity);
}

// Starts whatever hasn't started; a circuit's first-found switch decides the state it starts in. True when it started
// something (the circuits took their start state this call).
// What is added (a switch or a circuit piece) is started on the next StartAll; the usual frame looks at nothing.
using StartWatch = SetupWatch<struct LightSwitchStartTag, LightSwitchComponent, LightCircuitComponent>;

bool StartAll(World& world) {
    StartWatch& watch = StartWatch::Of(world.Registry);
    if (!watch.Pending) return false;
    {   // everything started - nothing to build
        bool pending = false;
        for (auto e : world.Registry.view<LightSwitchComponent>())
            if (!world.Registry.get<LightSwitchComponent>(e).Started) { pending = true; break; }
        if (!pending)
            for (auto e : world.Registry.view<LightCircuitComponent>())
                if (!world.Registry.get<LightCircuitComponent>(e).Started) { pending = true; break; }
        if (!pending) {
            watch.Pending = false;
            return false;
        }
    }
    watch.Pending = false;
    std::unordered_map<StringId, bool> start;
    std::unordered_map<StringId, entt::entity> decider; // each circuit's first-found switch
    std::vector<StringId> disagree;
    bool any = false;
    {
        auto v = world.Registry.view<LightSwitchComponent>();
        for (auto e : v) {
            auto& s = v.get<LightSwitchComponent>(e);
            if (s.Started) continue;
            StartSwitch(world, e, s);
            const StringId id = s.Circuit.Id();
            const auto [it, fresh] = start.emplace(id, s.StartOn);
            if (fresh) decider.emplace(id, e);
            else if (it->second != s.StartOn && std::find(disagree.begin(), disagree.end(), id) == disagree.end())
                disagree.push_back(id);
            any = true;
        }
    }
    // Two switches on one circuit that disagree on Start On: only the first found counts, so the scene doesn't start
    // the way one of them says. Say so once per Play start (multi-way switches must agree).
    for (const StringId id : disagree) {
        const entt::entity first = decider.at(id);
        const std::string& circuit = world.Registry.get<LightSwitchComponent>(first).Circuit.Text();
        const auto* n = world.Registry.try_get<NameComponent>(first);
        const auto* order = world.Registry.try_get<OrderComponent>(first);
        Log::Warn("Light Switch: the switches on circuit '" + circuit + "' disagree on Start On; it starts " +
                      (start.at(id) ? "on" : "off") + ", as '" + (n ? n->Name : std::string("?")) +
                      "' says. Give every switch on it the same Start On.",
                  order ? LogContext::Entity(order->Value) : LogContext{});
    }
    {
        auto v = world.Registry.view<LightCircuitComponent>();
        for (auto e : v) {
            auto& c = v.get<LightCircuitComponent>(e);
            if (c.Started) continue;
            StartCircuitPiece(world, e, c);
            // a piece joining a running circuit takes its state; a circuit nobody switches stays as authored: on
            bool running = false;
            for (auto se : world.Registry.view<LightSwitchComponent>()) {
                const auto& s = world.Registry.get<LightSwitchComponent>(se);
                if (s.Started && s.Circuit.Id() == c.Circuit.Id()) { running = true; break; }
            }
            start.emplace(c.Circuit.Id(), running ? IsOn(world, c.Circuit.Id()) : true);
            any = true;
        }
    }
    if (!any) return false;
    for (const auto& [id, on] : start) Set(world, id, on);
    // Every switch takes its circuit's state (several switches on one circuit flip together).
    auto v = world.Registry.view<LightSwitchComponent>();
    for (auto e : v) {
        auto& s = v.get<LightSwitchComponent>(e);
        s.On = s.Up = IsOn(world, s.Circuit.Id());
        PoseRocker(world, s);
    }
    return true;
}

} // namespace

bool Set(World& world, StringId circuit, bool on) {
    bool found = false, changed = false;
    auto cv = world.Registry.view<LightCircuitComponent>();
    for (auto e : cv) {
        auto& c = cv.get<LightCircuitComponent>(e);
        if (!c.Started || c.Circuit.Id() != circuit) continue;
        found = true;
        if (auto* r = world.Registry.try_get<RenderableComponent>(e); r && c.OnMaterials)
            r->MaterialsId = on != c.GlowWhenOff ? c.OnMaterials : c.OffMaterials; // a lit toggle glows while it's off
        if (world.Registry.all_of<LightComponent>(e)) {
            const bool off = world.Registry.all_of<DeactivatedTag>(e);
            if (on && off) { world.Registry.remove<DeactivatedTag>(e); changed = true; }
            if (!on && !off) { world.Registry.emplace<DeactivatedTag>(e); changed = true; }
        }
    }
    // A lone switch's rocker follows; a multi-way circuit's rockers stay where they are (the flipped one is moved by
    // Update), since a 3-way's rocker shows no on or off.
    const bool lone = SwitchCount(world, circuit) == 1;
    auto sv = world.Registry.view<LightSwitchComponent>();
    for (auto e : sv) {
        auto& s = sv.get<LightSwitchComponent>(e);
        if (!s.Started || s.Circuit.Id() != circuit) continue;
        found = true;
        s.On = on;
        if (lone && s.Up != on) {
            s.Up = on;
            PoseRocker(world, s);
        }
    }
    if (changed) world.SyncActiveInHierarchy();
    return found;
}

bool IsOn(World& world, StringId circuit) {
    auto sv = world.Registry.view<LightSwitchComponent>();
    for (auto e : sv) {
        const auto& s = sv.get<LightSwitchComponent>(e);
        if (s.Started && s.Circuit.Id() == circuit) return s.On;
    }
    auto cv = world.Registry.view<LightCircuitComponent>();
    for (auto e : cv) {
        const auto& c = cv.get<LightCircuitComponent>(e);
        if (!c.Started || c.Circuit.Id() != circuit) continue;
        if (world.Registry.all_of<LightComponent>(e)) return !world.Registry.all_of<DeactivatedTag>(e);
    }
    return false;
}

entt::entity Pick(World& world, const glm::vec3& eye, const glm::vec3& forward, float* outDist) {
    auto view = world.Registry.view<LightSwitchComponent>(entt::exclude<InactiveTag>);
    const glm::vec3 dir = glm::normalize(forward);
    entt::entity best = entt::null;
    float bestDist = Openable::kReach;
    for (auto e : view) {
        const auto& s = view.get<LightSwitchComponent>(e);
        if (!s.Started) continue;
        // Its own model (a plate, a lamp); else, one gang of a multi-gang plate, its rocker's.
        entt::entity shape = e;
        glm::vec3 grab(kGrab);
        const auto* r = world.Registry.try_get<RenderableComponent>(e);
        const Model* rm = r ? world.ModelOf(*r) : nullptr;
        if (!rm && s.RockerEntity != entt::null && world.Registry.valid(s.RockerEntity))
            if (const auto* rr = world.Registry.try_get<RenderableComponent>(s.RockerEntity)) {
                rm = world.ModelOf(*rr);
                shape = s.RockerEntity;
                grab = kGangGrab;
            }
        if (!rm) continue;
        const glm::mat4& xform = world.GetCachedWorldTransform(shape);
        const glm::vec3 lo = rm->BoundsMin() - grab, hi = rm->BoundsMax() + grab;
        if (!Interaction::MayReach(xform, lo, hi, eye, bestDist)) continue;
        const float d = Openable::RayBox(xform, lo, hi, eye, dir);
        if (d >= 0.0f && d < bestDist) {
            best = e;
            bestDist = d;
        }
    }
    if (best == entt::null || !Interaction::Unblocked(world, eye, dir, best, bestDist)) return entt::null;
    if (outDist) *outDist = bestDist;
    return best;
}

void Update(World& world, const glm::vec3& eye, const glm::vec3& forward, bool interact) {
    // The circuits just took their Start On state: every room capture so far saw the authored lighting (fittings unlit,
    // the mirrors' cubes dark), so every probe is retaken now, not only the ones near a switch that gets flipped later.
    if (StartAll(world)) ReflectionProbeCapture::RequestRecapture();
    if (!interact) return;
    const entt::entity e = Pick(world, eye, forward);
    if (e == entt::null) return;
    const auto& s = world.Registry.get<LightSwitchComponent>(e);
    const bool on = !s.On;
    const StringId circuit = s.Circuit.Id();
    Set(world, circuit, on);
    // On a multi-way circuit only the switch you flipped moves (Set left them all where they were).
    if (SwitchCount(world, circuit) > 1) {
        auto& flipped = world.Registry.get<LightSwitchComponent>(e);
        flipped.Up = !flipped.Up;
        PoseRocker(world, flipped);
    }
    // The room's reflections were captured with the old lighting: retake the probes round the circuit's lights (spread
    // over a few frames, ~6 a probe), not every probe in the scene.
    bool any = false;
    for (auto le : world.Registry.view<LightCircuitComponent, LightComponent>()) {
        if (world.Registry.get<LightCircuitComponent>(le).Circuit.Id() != circuit) continue;
        ReflectionProbeCapture::RequestRecaptureAt(glm::vec3(world.GetCachedWorldTransform(le)[3]));
        any = true;
    }
    if (!any) ReflectionProbeCapture::RequestRecaptureAt(glm::vec3(world.GetCachedWorldTransform(e)[3]));
}

void Stop(World& world) {
    StartWatch::Of(world.Registry).Pending = true; // they start again on the next StartAll
    bool changed = false;
    for (auto e : world.Registry.view<LightCircuitComponent>()) {
        auto& c = world.Registry.get<LightCircuitComponent>(e);
        if (!c.Started) continue;
        if (auto* r = world.Registry.try_get<RenderableComponent>(e); r && c.OnMaterials) r->MaterialsId = c.AuthoredMaterials;
        if (world.Registry.all_of<LightComponent>(e) && world.Registry.all_of<DeactivatedTag>(e) != c.AuthoredOff) {
            if (c.AuthoredOff) world.Registry.emplace<DeactivatedTag>(e);
            else world.Registry.remove<DeactivatedTag>(e);
            changed = true;
        }
        c.Started = false;
        c.OnMaterials = {};
        c.OffMaterials = {};
        c.AuthoredMaterials = {};
        world.Assets().MarkCollectDue(); // the circuit's on/off lists are garbage now
    }
    for (auto e : world.Registry.view<LightSwitchComponent>()) {
        auto& s = world.Registry.get<LightSwitchComponent>(e);
        if (!s.Started) continue;
        if (s.RockerEntity != entt::null && world.Registry.valid(s.RockerEntity))
            if (auto* t = world.Registry.try_get<TransformComponent>(s.RockerEntity)) {
                t->Rotation = s.RockerBase;
                world.TransformChanged(s.RockerEntity);
            }
        s.Started = false;
        s.On = s.Up = false;
        s.RockerEntity = entt::null;
    }
    if (changed) world.SyncActiveInHierarchy();
}

void SetAll(World& world, bool on) {
    StartAll(world);
    std::unordered_map<StringId, bool> names;
    for (auto e : world.Registry.view<LightCircuitComponent>()) names[world.Registry.get<LightCircuitComponent>(e).Circuit.Id()] = true;
    for (auto e : world.Registry.view<LightSwitchComponent>()) names[world.Registry.get<LightSwitchComponent>(e).Circuit.Id()] = true;
    for (const auto& kv : names) Set(world, kv.first, on);
}

} // namespace LightSwitch
