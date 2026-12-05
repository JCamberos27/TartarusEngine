// Scripted NPCs (Game/Npc): their capsules beside the player's in a real PhysX world (blocking each other both ways,
// shots and queries, removal, the player's own path unchanged); the driver walking a route (gaits, pass-through corners,
// a stop let go of at the stop distance, waits, the loop) on the mover without physics; idle variety never playing a
// fidget twice running; the NPC file; and the unarmed graph's NPC parts with synthetic clips: the act states and their
// numbers, the hit react picked by the side a hit came from, played additive on the upper body over the locomotion.
// With the Quantum character and the library here, the hit reacts and bump reacts are measured from the real clips:
// each react throws the body away from the side the graph plays it for.

#include "UnitTestSupport.h"

#include "../Physics/PhysicsTypes.h"
#include "../Physics/PhysicsWorld.h"
#include "../Game/Components.h"
#include "../Game/World.h"
#include "../Renderer/Model.h"
#include "AnimClip.h"
#include "AnimGraph.h"
#include "AnimPose.h"
#include "Core/Paths.h"
#include "LibraryClips.h"
#include "Npc/NpcSystem.h"
#include "Npc/ScriptedNpcDriver.h"
#include "PlayerAnimParams.h"

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

using namespace Anim;

namespace {

constexpr float kDt = 1.0f / 60.0f;

bool Near(float a, float b, float eps) { return std::fabs(a - b) <= eps; }
float FlatDist(const glm::vec3& a, const glm::vec3& b) { return std::hypot(a.x - b.x, a.z - b.z); }

// ---- capsules ----------------------------------------------------------------------------------------------------------

struct CapsuleWorld {
    World world;
    bool Ok = false;
    explicit CapsuleWorld(bool player) {
        const entt::entity e = world.CreateEmptyEntity(glm::vec3(0.0f, -0.5f, 0.0f), glm::vec3(0.0f), glm::vec3(1.0f), "Floor");
        ColliderComponent c;
        c.Kind = ColliderComponent::Shape::Box;
        c.HalfExtents = glm::vec3(30.0f, 0.5f, 30.0f);
        world.Registry.emplace<ColliderComponent>(e, c);
        world.SyncActiveInHierarchy();
        world.RebuildWorldTransformCache();
        PhysicsWorld::Create(world);
        Ok = PhysicsWorld::IsActive();
        if (Ok && player) {
            const glm::vec3 feet(0.0f, 0.02f, 0.0f);
            PhysicsWorld::CreateCharacter(0.3f, 0.6f, &feet.x);
            Ok = PhysicsWorld::HasCharacter();
        }
    }
    ~CapsuleWorld() { PhysicsWorld::Destroy(); }
    static glm::vec3 NpcFeet(PhysicsWorld::CharacterId id) {
        float f[3] = {0, 0, 0}, r = 0, hh = 0;
        PhysicsWorld::GetNpcCapsule(id, f, &r, &hh);
        return glm::vec3(f[0], f[1], f[2]);
    }
    // Walks an NPC capsule at `speed` along `dir` for `seconds`, with gravity, as NpcMover does.
    static void Walk(PhysicsWorld::CharacterId id, const glm::vec3& dir, float speed, float seconds) {
        glm::vec3 v(0.0f);
        bool grounded = true;
        for (int i = 0, n = (int)std::lround(seconds / kDt); i < n; ++i) {
            v.x = dir.x * speed;
            v.z = dir.z * speed;
            v.y += -18.0f * kDt;
            const glm::vec3 d = v * kDt;
            PhysicsWorld::MoveNpcCharacter(id, &d.x, kDt, grounded && v.y <= 0.0f);
            float r[3];
            PhysicsWorld::NpcMoverResult(id, r, &grounded);
            if (grounded && v.y < 0.0f) v.y = 0.0f;
        }
    }
    static glm::vec3 WalkPlayer(const glm::vec3& dir, float speed, float seconds) {
        glm::vec3 v(0.0f);
        bool grounded = true;
        for (int i = 0, n = (int)std::lround(seconds / kDt); i < n; ++i) {
            v.x = dir.x * speed;
            v.z = dir.z * speed;
            v.y += -18.0f * kDt;
            const glm::vec3 d = v * kDt;
            PhysicsWorld::MoveCharacter(&d.x, kDt, grounded && v.y <= 0.0f);
            float r[3], step = 0.0f;
            PhysicsWorld::LastMoverResult(r, &grounded, &step);
            if (grounded && v.y < 0.0f) v.y = 0.0f;
        }
        glm::vec3 f;
        PhysicsWorld::GetCharacterFootPosition(&f.x);
        return f;
    }
};

void TestNpcCapsules() {
    // The player's walk with no NPCs, for the comparison below.
    glm::vec3 alone(0.0f);
    {
        CapsuleWorld w(true);
        CHECK(w.Ok);
        if (!w.Ok) return;
        alone = CapsuleWorld::WalkPlayer(glm::vec3(1, 0, 0), 4.0f, 1.0f);
    }
    CapsuleWorld w(true);
    CHECK(w.Ok);
    if (!w.Ok) return;
    const glm::vec3 a0(3.0f, 0.05f, 4.0f), b0(6.0f, 0.05f, 4.0f), far0(20.0f, 0.05f, -20.0f);
    const PhysicsWorld::CharacterId a = PhysicsWorld::CreateNpcCharacter(101u, 0.3f, 0.6f, &a0.x);
    const PhysicsWorld::CharacterId b = PhysicsWorld::CreateNpcCharacter(102u, 0.3f, 0.6f, &b0.x);
    const PhysicsWorld::CharacterId far = PhysicsWorld::CreateNpcCharacter(103u, 0.3f, 0.6f, &far0.x);
    CHECK(a >= 0 && b >= 0 && far >= 0 && a != b && b != far);
    CHECK(PhysicsWorld::NpcCharacterCount() == 3);
    CHECK(PhysicsWorld::NpcCharacterOf(102u) == b && PhysicsWorld::NpcCharacterOf(999u) == PhysicsWorld::kNoCharacter);

    // The player's own path: NPCs elsewhere change nothing.
    const glm::vec3 withNpcs = CapsuleWorld::WalkPlayer(glm::vec3(1, 0, 0), 4.0f, 1.0f);
    CHECK(glm::length(withNpcs - alone) < 1e-4f);

    // A walks into B: stopped at the two radii, B not pushed.
    CapsuleWorld::Walk(a, glm::vec3(1, 0, 0), 2.0f, 2.5f);
    const glm::vec3 af = CapsuleWorld::NpcFeet(a), bf = CapsuleWorld::NpcFeet(b);
    CHECK(af.x < bf.x - 0.55f && af.x > bf.x - 0.75f);
    CHECK(FlatDist(bf, b0) < 1e-3f);
    CHECK(std::fabs(af.y - 0.0f) < 0.05f); // on the floor, never on B's head
    // The player walks into B: blocked too.
    float pf[3];
    PhysicsWorld::GetCharacterFootPosition(pf);
    const glm::vec3 toB = glm::normalize(glm::vec3(bf.x - pf[0], 0.0f, bf.z - pf[2]));
    const glm::vec3 p = CapsuleWorld::WalkPlayer(toB, 3.0f, 4.0f);
    CHECK(FlatDist(p, bf) > 0.55f);
    CHECK(FlatDist(CapsuleWorld::NpcFeet(b), b0) < 1e-3f);
    // And B into the player (its capsule put where it walked to: a kinematic move reaches the scene's queries at the next
    // simulate, which the test doesn't run).
    PhysicsWorld::SetCharacterFootPosition(&p.x);
    const glm::vec3 toP = glm::normalize(glm::vec3(p.x - bf.x, 0.0f, p.z - bf.z));
    CapsuleWorld::Walk(b, toP, 2.0f, 2.0f);
    CHECK(FlatDist(CapsuleWorld::NpcFeet(b), p) > 0.55f && FlatDist(CapsuleWorld::NpcFeet(b), p) < 0.7f);
    // B's mover asking to walk on into the player: held up (judged against the walk's speed, not the eased speed it
    // stalls at), and on the ground throughout.
    {
        Npc::NpcMover m;
        m.Capsule = b;
        m.State.Feet = CapsuleWorld::NpcFeet(b);
        const glm::vec3 straight = glm::normalize(glm::vec3(p.x - m.State.Feet.x, 0.0f, p.z - m.State.Feet.z)); // dead on
        m.State.FacingYaw = glm::degrees(std::atan2(straight.z, straight.x));
        Npc::Intent in;
        in.WishDir = straight;
        in.WishGait = Npc::Gait::Walk;
        const Npc::MotionData md;
        bool grounded = true;
        for (int i = 0; i < 60; ++i) {
            m.Step(in, Npc::ClipDrive{}, nullptr, md, kDt);
            grounded = grounded && m.State.Grounded;
        }
        CHECK(m.State.Blocked && grounded);
        CHECK(FlatDist(CapsuleWorld::NpcFeet(b), p) > 0.55f);
    }

    // A shot's ray hits an NPC's capsule as its entity; the ground's ray (HitCharacters 0) passes through.
    const glm::vec3 farFeet = CapsuleWorld::NpcFeet(far);
    const glm::vec3 from = farFeet + glm::vec3(-5.0f, 1.2f, 0.0f), dir(1.0f, 0.0f, 0.0f);
    RaycastHit hit;
    CHECK(PhysicsWorld::RaycastFiltered(&from.x, &dir.x, 10.0f, QueryFilter{}, hit) && hit.Hit && hit.Entity == 103u);
    CHECK(Near(hit.Distance, 5.0f - 0.3f, 0.02f));
    QueryFilter ground;
    ground.HitCharacters = 0;
    const glm::vec3 above = farFeet + glm::vec3(0.0f, 3.0f, 0.0f), down(0.0f, -1.0f, 0.0f);
    CHECK(PhysicsWorld::RaycastFiltered(&above.x, &down.x, 10.0f, ground, hit) && hit.Hit && hit.Entity != 103u && Near(hit.Point[1], 0.0f, 0.01f));

    // Removal: the id goes stale, the slot is reused under a new id.
    PhysicsWorld::DestroyNpcCharacter(a);
    CHECK(PhysicsWorld::NpcCharacterCount() == 2);
    const glm::vec3 d(0.1f, 0.0f, 0.0f);
    CHECK(PhysicsWorld::MoveNpcCharacter(a, &d.x, kDt, true) == 0u);
    float r[3];
    CHECK(!PhysicsWorld::GetNpcCapsule(a, r, nullptr, nullptr));
    const PhysicsWorld::CharacterId c = PhysicsWorld::CreateNpcCharacter(104u, 0.3f, 0.6f, &a0.x);
    CHECK(c >= 0 && c != a && (c & 0xFFFF) == (a & 0xFFFF));
    CHECK(!PhysicsWorld::GetNpcCapsule(a, r, nullptr, nullptr) && PhysicsWorld::GetNpcCapsule(c, r, nullptr, nullptr));
    // A's old place is free again: the player walks through where it stood.
    PhysicsWorld::DestroyNpcCharacter(c);
    PhysicsWorld::DestroyNpcCharacter(b);
    PhysicsWorld::DestroyNpcCharacter(far);
    CHECK(PhysicsWorld::NpcCharacterCount() == 0);
}

// ---- the driver ------------------------------------------------------------------------------------------------------

Npc::MotionData TestMotion() {
    Npc::MotionData m;
    m.Speed[1] = 1.2f;
    m.Speed[2] = 3.0f;
    m.Speed[3] = 4.5f;
    // No stop clips here: the ease's own stop (NpcMover's decel time constant 0.25 s) is the stop distance.
    for (int g = 1; g <= 3; ++g) m.StopDistance[g] = m.Speed[g] * 0.25f;
    for (int g = 0; g < 4; ++g) m.PivotLead[g] = 0.0f;
    return m;
}

struct DriverRun {
    Npc::ScriptedNpcDriver Driver;
    Npc::NpcMover Mover;
    Npc::MotionData Motion = TestMotion();
    float Time = 0.0f;
    void Begin(const Npc::Script& s, const std::vector<Npc::Act>& idle = {}) {
        Mover.Place(s.Start, s.StartYaw);
        Driver.Begin(s, Motion, idle);
    }
    void Step() {
        Npc::Sense s;
        s.Feet = Mover.State.Feet;
        s.FacingYaw = Mover.State.FacingYaw;
        s.Velocity = Mover.State.Velocity;
        const Npc::Intent& in = Driver.Update(s, kDt);
        Mover.Step(in, Npc::ClipDrive{}, nullptr, Motion, kDt);
        Driver.WriteParams(Mover.State, nullptr);
        Time += kDt;
    }
    float Speed() const { return std::hypot(Mover.State.Velocity.x, Mover.State.Velocity.z); }
};

void TestDriverRoute() {
    // A, jog to B (corner at speed), walk to C and wait 2 s facing 90, run back to A and stop for good.
    Npc::Script s;
    s.Name = "t";
    s.Start = glm::vec3(0.0f);
    s.Loop = false;
    auto wp = [](glm::vec3 at, Npc::Gait g, float wait, bool face = false, float yaw = 0.0f) {
        Npc::Waypoint w;
        w.At = at;
        w.LegGait = g;
        w.Wait = wait;
        w.Face = face;
        w.FaceYaw = yaw;
        return w;
    };
    s.Route = {wp(glm::vec3(10, 0, 0), Npc::Gait::Jog, 0.0f), wp(glm::vec3(10, 0, 8), Npc::Gait::Walk, 2.0f, true, 90.0f),
               wp(glm::vec3(0, 0, 0), Npc::Gait::Run, -1.0f)};
    DriverRun r;
    r.Begin(s);
    float peakFirst = 0.0f, peakWalk = 0.0f, peakRun = 0.0f, minAtCorner = 1e9f;
    float waitedAtC = 0.0f, facingAtC = 0.0f;
    bool passedCorner = false;
    for (int i = 0; i < 60 * 40; ++i) {
        r.Step();
        const glm::vec3 p = r.Mover.State.Feet;
        if (r.Driver.Target() == 0) peakFirst = std::max(peakFirst, r.Speed());
        if (r.Driver.Target() == 1 && r.Driver.CurrentPhase() == Npc::ScriptedNpcDriver::Phase::Moving) {
            if (p.z > 3.0f) peakWalk = std::max(peakWalk, r.Speed()); // past the corner's ease from the jog
            if (!passedCorner && FlatDist(p, glm::vec3(10, 0, 0)) < 1.5f) minAtCorner = std::min(minAtCorner, r.Speed());
            if (p.z > 1.5f) passedCorner = true;
        }
        if (r.Driver.Target() == 1 && r.Driver.WaitingAtPoint()) {
            waitedAtC += kDt;
            facingAtC = r.Mover.State.FacingYaw;
        }
        if (r.Driver.Target() == 2) peakRun = std::max(peakRun, r.Speed());
    }
    // Each leg at its gait's speed, the corner at B taken without stopping.
    CHECK(Near(peakFirst, 3.0f, 0.05f));
    CHECK(Near(peakWalk, 1.2f, 0.05f) && peakWalk < 1.3f);
    CHECK(Near(peakRun, 4.5f, 0.05f));
    CHECK(passedCorner && minAtCorner > 1.0f);
    // At C: arrived, waited its 2 s, faced 90.
    CHECK(Near(waitedAtC, 2.0f, 0.1f));
    CHECK(std::fabs(WrapDegrees(facingAtC - 90.0f)) < 3.0f);
    // At the end: stopped on A for good.
    CHECK(r.Driver.WaitingAtPoint() && r.Driver.Target() == 2);
    CHECK(r.Speed() < 0.01f);
    const auto& arr = r.Driver.Arrivals();
    CHECK(arr.size() == 2 && arr[0].Waypoint == 1 && arr[1].Waypoint == 2);
    for (const auto& a : arr) {
        std::printf("[UnitTest]   arrival at %d (%s): %.3f m off\n", a.Waypoint, Npc::GaitName(a.LegGait), a.Error);
        CHECK(a.Error < 0.15f); // the ease stops a little past v times its time constant
    }
}

void TestDriverLoopAndBlock() {
    // A loop of three points, one stop a lap: it comes round again.
    Npc::Script s;
    s.Start = glm::vec3(0.0f);
    s.Loop = true;
    for (glm::vec3 p : {glm::vec3(6, 0, 0), glm::vec3(6, 0, 6), glm::vec3(0, 0, 0)}) {
        Npc::Waypoint w;
        w.At = p;
        w.LegGait = Npc::Gait::Jog;
        w.Wait = p == glm::vec3(0.0f) ? 1.0f : 0.0f;
        s.Route.push_back(w);
    }
    DriverRun r;
    r.Begin(s);
    for (int i = 0; i < 60 * 30; ++i) r.Step();
    CHECK(r.Driver.Arrivals().size() >= 3);
    for (const auto& a : r.Driver.Arrivals()) CHECK(a.Waypoint == 2 && a.Error < 0.12f);
    // Blocked (another character in the way): it stands a moment instead of pushing on.
    Npc::ScriptedNpcDriver d;
    Npc::Script line;
    line.Start = glm::vec3(0.0f);
    Npc::Waypoint w;
    w.At = glm::vec3(10, 0, 0);
    w.Wait = -1.0f;
    line.Route = {w};
    d.Begin(line, TestMotion(), {});
    Npc::Sense blocked;
    blocked.Blocked = true;
    for (int i = 0; i < 30; ++i) d.Update(blocked, kDt);
    CHECK(d.Update(blocked, kDt).WishGait == Npc::Gait::Still);
}

void TestIdleVariety() {
    std::vector<Npc::Act> acts;
    for (int i = 1; i <= 6; ++i) acts.push_back({i, 2.0f, "Fidget" + std::to_string(i)});
    std::uint32_t rng = 12345;
    int last = 0;
    std::map<int, int> seen;
    for (int i = 0; i < 2000; ++i) {
        const int k = Npc::ScriptedNpcDriver::PickIdle(acts, last, rng);
        CHECK(k != last);
        seen[k]++;
        last = k;
    }
    CHECK(seen.size() == 6);
    for (const auto& [k, n] : seen) CHECK(n > 2000 / 6 / 2); // roughly even
    // One act: it repeats (nothing else to play); none: 0.
    std::vector<Npc::Act> one = {acts[0]};
    CHECK(Npc::ScriptedNpcDriver::PickIdle(one, 1, rng) == 1);
    CHECK(Npc::ScriptedNpcDriver::PickIdle({}, 0, rng) == 0);
    // The same seed, the same picks.
    std::uint32_t r1 = 7, r2 = 7;
    for (int i = 0; i < 20; ++i) CHECK(Npc::ScriptedNpcDriver::PickIdle(acts, i % 6, r1) == Npc::ScriptedNpcDriver::PickIdle(acts, i % 6, r2));

    // A waiting NPC with idle variety: fidgets now and then, the act asked for while each plays, never one twice running.
    Npc::Script s;
    s.Start = glm::vec3(0.0f);
    s.IdleVariety = true;
    s.Seed = 99;
    DriverRun r;
    r.Begin(s, acts);
    int playing = 0, framesActing = 0;
    for (int i = 0; i < 60 * 120; ++i) {
        r.Step();
        if (r.Driver.CurrentAct()) ++framesActing;
        playing = r.Driver.CurrentAct();
    }
    (void)playing;
    const auto& picks = r.Driver.IdlePicks();
    std::printf("[UnitTest]   120 s of idle variety:");
    for (int k : picks) std::printf(" %d", k);
    std::printf("\n");
    CHECK(picks.size() >= 15);
    for (size_t i = 1; i < picks.size(); ++i) CHECK(picks[i] != picks[i - 1]);
    // Acting about 2 s of every ~5.5 (2 s fidget, 2-5 s rest).
    CHECK(framesActing > 60 * 30 && framesActing < 60 * 70);
}

void TestNpcFile() {
    const char* text = R"({ "npcs": [
        { "name": "A", "start": [1, 0, 2], "yaw": 10, "route": [ { "at": [3, 0, 0], "gait": "jog", "wait": 2, "face": 45 },
                                                                   { "at": [0, 0, 0], "gait": "sprint" } ] },
        { "name": "B", "talkWith": "A", "talksFirst": true, "stance": "aim", "aimAt": [0, 1.5, 5], "seed": 4 },
        { "start": [0, 0, 0] },
        { "name": "C", "route": [ { "gait": "walk" } ] } ] })";
    // Placed 10 m along x, turned 90 degrees (the yaw convention: local +x -> world -z).
    const glm::mat4 place = glm::translate(glm::mat4(1.0f), glm::vec3(10, 0, 0)) * glm::mat4_cast(glm::angleAxis(glm::radians(90.0f), glm::vec3(0, 1, 0)));
    std::vector<Npc::Script> out;
    std::vector<std::string> problems;
    std::string why;
    CHECK(Npc::ParseNpcFile(text, place, -90.0f, out, &why, &problems));
    CHECK(out.size() == 2);
    CHECK(problems.size() == 3); // the sprint, the nameless, C's waypoint without "at"
    if (out.size() != 2) return;
    const Npc::Script& a = out[0];
    CHECK(glm::length(a.Start - glm::vec3(12, 0, -1)) < 1e-4f);
    CHECK(Near(a.StartYaw, -80.0f, 1e-3f));
    CHECK(a.Route.size() == 2 && a.Route[0].LegGait == Npc::Gait::Jog && a.Route[1].LegGait == Npc::Gait::Walk);
    CHECK(glm::length(a.Route[0].At - glm::vec3(10, 0, -3)) < 1e-4f && a.Route[0].Face && Near(a.Route[0].FaceYaw, -45.0f, 1e-3f));
    const Npc::Script& b = out[1];
    CHECK(b.TalkWith == "A" && b.TalksFirst && b.Stance == AnimStance::Aim && b.HasAimTarget && b.Seed == 4u);
    CHECK(!Npc::ParseNpcFile("{\"x\": 1}", place, 0.0f, out, &why));
}

// ---- the graph -------------------------------------------------------------------------------------------------------

// A skeleton with the bones the unarmed graph's masks and IK name.
Skeleton TestSkeleton() {
    Skeleton s;
    auto at = [](glm::vec3 t) {
        LocalTRS x;
        x.T = t;
        return x;
    };
    const int root = s.AddBone("root", -1, at(glm::vec3(0.0f)));
    const int pelvis = s.AddBone("pelvis", root, at(glm::vec3(0, 0.95f, 0)));
    int spine = pelvis;
    for (int i = 1; i <= 5; ++i) spine = s.AddBone("spine_0" + std::to_string(i), spine, at(glm::vec3(0, 0.1f, 0)));
    const int neck = s.AddBone("neck_01", spine, at(glm::vec3(0, 0.08f, 0)));
    s.AddBone("head", neck, at(glm::vec3(0, 0.1f, 0)));
    for (int side = 0; side < 2; ++side) {
        const float x = side ? -1.0f : 1.0f;
        const std::string sfx = side ? "_r" : "_l";
        const int cl = s.AddBone("clavicle" + sfx, spine, at(glm::vec3(0.05f * x, 0.0f, 0)));
        const int ua = s.AddBone("upperarm" + sfx, cl, at(glm::vec3(0.15f * x, 0, 0)));
        const int la = s.AddBone("lowerarm" + sfx, ua, at(glm::vec3(0.28f * x, 0, 0)));
        s.AddBone("hand" + sfx, la, at(glm::vec3(0.25f * x, 0, 0)));
        const int th = s.AddBone("thigh" + sfx, pelvis, at(glm::vec3(0.1f * x, -0.05f, 0)));
        const int ca = s.AddBone("calf" + sfx, th, at(glm::vec3(0, -0.45f, 0)));
        const int ft = s.AddBone("foot" + sfx, ca, at(glm::vec3(0, -0.4f, 0)));
        s.AddBone("ball" + sfx, ft, at(glm::vec3(0, -0.05f, 0.12f)));
    }
    return s;
}

// Every clip id the graph names, made up on the spot: the bind pose (or `shape`'s), a second long, looping unless
// it's a transition, a react or an act.
class AnyClips : public ClipProvider {
public:
    const Skeleton* Skel = nullptr;
    std::function<void(const std::string& id, KeyedPoseClip& c)> Shape;
    const ClipSource* FindClip(const std::string& id) const override {
        auto it = m_Clips.find(id);
        if (it != m_Clips.end()) return it->second.get();
        auto c = std::make_unique<KeyedPoseClip>();
        c->M.Length = 1.0f;
        c->M.Loop = id.find("Loop") != std::string::npos || id.find("_Idle_N_Loop") != std::string::npos;
        c->Times = {0.0f, 1.0f};
        c->Keys = {Skel->Bind, Skel->Bind};
        if (Shape) Shape(id, *c);
        c->M.Finalize();
        const ClipSource* p = c.get();
        m_Clips[id] = std::move(c);
        return p;
    }

private:
    mutable std::map<std::string, std::unique_ptr<KeyedPoseClip>> m_Clips;
};

bool LoadUnarmedGraph(AnimGraphDef& g) {
    const std::string path = ProjectPaths::Resolve("animations/graphs/quantum_unarmed.graph.json");
    if (!std::filesystem::exists(std::filesystem::u8path(path))) {
        UnitTestSupport::Skip("the unarmed graph is not in this project");
        return false;
    }
    std::string err;
    CHECK(g.LoadFile(path, &err));
    return g.Layers.size() >= 2;
}

void TestGraphActs() {
    AnimGraphDef g;
    if (!LoadUnarmedGraph(g)) return;
    const AnimLayerDef& loco = g.Layers[0];
    // Every act state is entered on its own act number, and leaves on its clip's end.
    std::set<int> ids;
    int fidgets = 0, talks = 0, listens = 0, bumps = 0;
    for (size_t si = 0; si < loco.States.size(); ++si) {
        const std::string& n = loco.States[si].Name;
        const bool fidget = n.rfind("Fidget", 0) == 0, talk = n.rfind("Talk", 0) == 0, listen = n.rfind("Listen", 0) == 0, bump = n.rfind("Bump", 0) == 0;
        if (!fidget && !talk && !listen && !bump) continue;
        fidgets += fidget;
        talks += talk;
        listens += listen;
        bumps += bump;
        int id = 0, exits = 0;
        for (const AnimTransitionDef& t : loco.Transitions) {
            if (t.To == (int)si)
                for (const AnimCondition& c : t.When)
                    if (c.Param == AnimParamId::Act && c.Op == CondOp::Eq) id = (int)c.Value;
            if (t.From == (int)si && t.To == g.FindState(0, "Idle")) ++exits;
        }
        CHECK(id > 0 && ids.insert(id).second);
        CHECK(exits >= 1);
        CHECK(loco.States[si].Loop == (listen ? 1 : 0));
    }
    std::printf("[UnitTest]   act states: %d fidgets, %d talk, %d listen, %d bump\n", fidgets, talks, listens, bumps);
    CHECK(fidgets >= 6 && talks == 8 && listens == 1 && bumps == 6);
    // The hit react layer: additive, upper body.
    const int hl = g.FindLayer("hitReact");
    CHECK(hl > 0 && g.Layers[(size_t)hl].Blend == LayerBlend::Additive && g.Layers[(size_t)hl].Mask >= 0);
}

void TestHitReactPick() {
    AnimGraphDef g;
    if (!LoadUnarmedGraph(g)) return;
    const Skeleton skel = TestSkeleton();
    AnyClips clips;
    clips.Skel = &skel;
    AnimGraphInstance inst;
    CHECK(inst.Bind(g, skel, clips));
    const int hl = g.FindLayer("hitReact");
    if (hl < 0) return;
    Pose out;
    AnimParams p;
    p.Grounded = true;
    for (int i = 0; i < 10; ++i) inst.Update(kDt, p, out);
    CHECK(inst.CurrentStateName(hl) == "None");
    struct Case {
        float Dir;
        const char* State;
    };
    // From the front, the back, the left (-) and the right (+), and either side of each boundary.
    const Case cases[] = {{0, "HitFront"}, {44, "HitFront"}, {-44, "HitFront"}, {46, "HitRight"}, {90, "HitRight"},
                          {134, "HitRight"}, {136, "HitBack"}, {180, "HitBack"}, {-180, "HitBack"}, {-136, "HitBack"},
                          {-134, "HitLeft"}, {-90, "HitLeft"}, {-46, "HitLeft"}};
    for (const Case& c : cases) {
        AnimParams h = p;
        h.Raise(AnimEvent_Hit);
        h.HitDirection = c.Dir;
        inst.Update(kDt, h, out);
        CHECK(inst.CurrentStateName(hl) == c.State);
        if (inst.CurrentStateName(hl) != c.State) std::printf("[UnitTest]   hit from %.0f played %s, not %s\n", c.Dir, inst.CurrentStateName(hl).c_str(), c.State);
        for (int i = 0; i < 5; ++i) inst.Update(kDt, p, out);
    }
    // A second hit from the same side starts the react over; with none it plays out and the layer goes quiet.
    for (int i = 0; i < 20; ++i) inst.Update(kDt, p, out);
    const float before = inst.StateTime(hl);
    AnimParams again = p;
    again.Raise(AnimEvent_Hit);
    again.HitDirection = -46.0f;
    inst.Update(kDt, again, out);
    CHECK(inst.CurrentStateName(hl) == "HitLeft" && inst.StateTime(hl) < before);
    for (int i = 0; i < 120; ++i) inst.Update(kDt, p, out);
    CHECK(inst.CurrentStateName(hl) == "None");
    CHECK(inst.LayerWeight(hl) < 1e-3f);
}

void TestHitReactAdditive() {
    AnimGraphDef g;
    if (!LoadUnarmedGraph(g)) return;
    const Skeleton skel = TestSkeleton();
    const int spine3 = skel.Find("spine_03"), head = skel.Find("head"), thigh = skel.Find("thigh_l"), pelvis = skel.Find("pelvis");
    const glm::quat idleTwist = glm::angleAxis(glm::radians(12.0f), glm::vec3(0, 1, 0));
    const glm::quat react = glm::angleAxis(glm::radians(25.0f), glm::vec3(1, 0, 0));
    AnyClips clips;
    clips.Skel = &skel;
    clips.Shape = [&](const std::string& id, KeyedPoseClip& c) {
        if (id == "MOB_StandRelaxed_Idle_N_Loop") { // the locomotion's idle: the chest turned, held
            for (Pose& k : c.Keys) k[(size_t)spine3].R = idleTwist;
        } else if (id.find("HitReact") != std::string::npos) { // a react: the chest and a leg thrown at 0.5 s, back at 1 s
            c.Times = {0.0f, 0.5f, 1.0f};
            c.Keys = {skel.Bind, skel.Bind, skel.Bind};
            c.Keys[1][(size_t)spine3].R = react;
            c.Keys[1][(size_t)thigh].R = react;
            c.Keys[1][(size_t)pelvis].T += glm::vec3(0.0f, 0.0f, -0.1f);
        }
    };
    AnimGraphInstance inst;
    CHECK(inst.Bind(g, skel, clips));
    Pose out;
    AnimParams p;
    p.Grounded = true;
    for (int i = 0; i < 30; ++i) inst.Update(kDt, p, out);
    CHECK(glm::angle(out[(size_t)spine3].R * glm::inverse(idleTwist)) < 1e-3f);
    AnimParams h = p;
    h.Raise(AnimEvent_Hit);
    h.HitDirection = 0.0f;
    inst.Update(kDt, h, out);
    for (int i = 0; i < 29; ++i) inst.Update(kDt, p, out); // 0.5 s in: the react's peak, the layer faded in
    const int hl = g.FindLayer("hitReact");
    CHECK(Near(inst.LayerWeight(hl), 1.0f, 1e-3f));
    // On the chest: the idle's turn and the react's throw, both (additive, not instead).
    const glm::quat r = out[(size_t)spine3].R;
    const glm::quat lessIdle = glm::inverse(idleTwist) * r, lessReact = r * glm::inverse(react);
    std::printf("[UnitTest]   chest: %.1f deg from the idle's, %.1f from the react's alone\n", glm::degrees(glm::angle(lessIdle)),
                glm::degrees(glm::angle(r * glm::inverse(react))));
    CHECK(Near(glm::degrees(glm::angle(lessIdle)), 25.0f, 1.5f));
    CHECK(Near(glm::degrees(glm::angle(lessReact)), 12.0f, 1.5f));
    // The head (under the chest, weight 1) unchanged locally; the legs and pelvis untouched by the react (masked out).
    CHECK(glm::angle(out[(size_t)head].R * glm::inverse(skel.Bind[(size_t)head].R)) < 1e-3f);
    CHECK(glm::angle(out[(size_t)thigh].R * glm::inverse(skel.Bind[(size_t)thigh].R)) < 1e-3f);
    CHECK(glm::length(out[(size_t)pelvis].T - skel.Bind[(size_t)pelvis].T) < 1e-4f);
    // While walking too: the react rides on the move's pose (the Move state, its blend-space clips all bind here).
    AnimParams walk = p;
    walk.Speed = walk.WishSpeed = 1.2f;
    walk.GaitSpeed = walk.WishGait = 1.0f;
    for (int i = 0; i < 120; ++i) inst.Update(kDt, walk, out);
    CHECK(inst.CurrentStateName(0) == "Move");
    AnimParams wh = walk;
    wh.Raise(AnimEvent_Hit);
    wh.HitDirection = 90.0f;
    inst.Update(kDt, wh, out);
    for (int i = 0; i < 29; ++i) inst.Update(kDt, walk, out);
    CHECK(inst.CurrentStateName(hl) == "HitRight" && inst.CurrentStateName(0) == "Move");
    CHECK(Near(glm::degrees(glm::angle(out[(size_t)spine3].R)), 25.0f, 1.5f));
    CHECK(glm::angle(out[(size_t)thigh].R) < 1e-3f);
}

// ---- the real clips --------------------------------------------------------------------------------------------------

struct RealRig {
    std::shared_ptr<Model> M;
    Skeleton Skel;
    LibraryClipProvider Clips;
    bool Ok = false;
    RealRig() {
        const std::string fbx = ProjectPaths::Resolve("assets/Characters/Quantum/Models/European/Quantum_Body_Full.fbx");
        const std::string manifest = ProjectPaths::Resolve("animations/library.manifest.json");
        const std::string lib = ProjectPaths::Resolve("assets/Animations/Library");
        if (!std::filesystem::exists(std::filesystem::u8path(fbx)) || !std::filesystem::exists(std::filesystem::u8path(lib + "/EPC"))) {
            UnitTestSupport::Skip("the Quantum character or the clip library is not in this checkout");
            return;
        }
        M = Model::ImportDeferred(fbx, ModelImportSettings{});
        if (!M || !M->IsSkinned()) return;
        Skel = Skeleton::FromModel(*M);
        std::string err;
        Ok = Clips.Load(manifest, lib, Skel, &err);
    }
};

// Each hit react the graph plays for a side throws the chest away from that side: from the front it leans back, from
// behind it folds forward, from the left it leans right. Measured as the react layer plays it: the chest (spine_05) on
// the pelvis (the legs and pelvis are the locomotion's), against the clip's first frame, at its furthest lean. The EPC
// pack has four reacts, all authored as hits from the front quarter: none leans left, so a hit from the right plays the
// mildest (HitReact4, a short lean back) and is only checked not to lean into the hit.
void TestHitReactsFromClips() {
    AnimGraphDef g;
    if (!LoadUnarmedGraph(g)) return;
    RealRig rig;
    if (!rig.Ok) return;
    const int hl = g.FindLayer("hitReact");
    CHECK(hl > 0);
    if (hl <= 0) return;
    const int chest = rig.Skel.Find("spine_05"), pelvis = rig.Skel.Find("pelvis");
    CHECK(chest >= 0 && pelvis >= 0);
    if (chest < 0 || pelvis < 0) return;
    std::map<std::string, glm::vec2> leanOf; // degrees: x leaning right, y leaning back
    for (int k = 1; k <= 4; ++k) {
        const std::string id = "EPC_StandHip_Static_N_HitReact" + std::to_string(k);
        const ClipSource* c = rig.Clips.FindClip(id);
        CHECK(c != nullptr);
        if (!c) continue;
        Pose pose;
        std::vector<glm::mat4> m;
        c->Sample(0.0f, pose);
        LocalToModel(rig.Skel, pose, m);
        const glm::quat p0 = Rotation(m[(size_t)pelvis]), q0 = glm::inverse(p0) * Rotation(m[(size_t)chest]);
        glm::vec2 best(0.0f);
        float bestT = 0.0f, bestTurn = 0.0f;
        for (float t = 0.0f; t <= c->Meta().Length; t += 1.0f / 30.0f) {
            c->Sample(t, pose);
            LocalToModel(rig.Skel, pose, m);
            const glm::quat q1 = glm::inverse(Rotation(m[(size_t)pelvis])) * Rotation(m[(size_t)chest]);
            const glm::quat dq = p0 * (q1 * glm::inverse(q0)) * glm::inverse(p0); // in the model's axes: x left, y up, z forward
            const glm::vec3 rv = glm::angle(dq) > 1e-5f ? glm::axis(dq) * glm::degrees(glm::angle(dq)) : glm::vec3(0.0f);
            const glm::vec2 lean(rv.z, -rv.x);
            if (glm::length(lean) > glm::length(best)) {
                best = lean;
                bestT = t;
                bestTurn = -rv.y;
            }
        }
        leanOf[id] = best;
        std::printf("[UnitTest]   %s: at %.2f s the chest leans %.1f deg right, %.1f back (turned %.1f right)\n", id.c_str(), bestT,
                    best.x, best.y, bestTurn);
    }
    const std::map<std::string, glm::vec2> away = {{"HitFront", {0, 1}}, {"HitBack", {0, -1}}, {"HitLeft", {1, 0}}, {"HitRight", {-1, 0}}};
    for (const AnimStateDef& st : g.Layers[(size_t)hl].States) {
        if (st.Empty) continue;
        const glm::vec2 l = leanOf[st.Clip];
        const glm::vec2 want = away.at(st.Name);
        const float cosine = glm::length(l) > 1e-4f ? glm::dot(glm::normalize(l), want) : 0.0f;
        std::printf("[UnitTest]   %s plays %s: %.0f deg off leaning away from the hit\n", st.Name.c_str(), st.Clip.c_str(),
                    glm::degrees(std::acos(std::clamp(cosine, -1.0f, 1.0f))));
        if (st.Name == "HitRight") CHECK(l.x < 2.0f); // the gap: at least not toward the hit
        else CHECK(cosine > std::cos(glm::radians(45.0f)) && glm::length(l) > 5.0f);
    }
}

// The bump reacts' travel from their planted feet: each goes some way, and the N ones straight away from their side.
void TestBumpTravelFromClips() {
    RealRig rig;
    if (!rig.Ok) return;
    const int feet[2] = {rig.Skel.Find("foot_l"), rig.Skel.Find("foot_r")}, balls[2] = {rig.Skel.Find("ball_l"), rig.Skel.Find("ball_r")};
    CHECK(feet[0] >= 0 && feet[1] >= 0 && balls[0] >= 0 && balls[1] >= 0);
    for (const char* side : {"Front", "Back"})
        for (const char* d : {"N", "L", "R"}) {
            const std::string id = std::string("MCC_StandRelaxed_Static_") + d + "_ReactBumpLight" + side;
            const ClipSource* c = rig.Clips.FindClip(id);
            CHECK(c != nullptr);
            if (!c) continue;
            const std::vector<glm::vec2> v = Npc::MeasureFootTravel(*c, rig.Skel, feet, balls);
            glm::vec2 sum(0.0f);
            for (const glm::vec2& x : v) sum += x / 30.0f;
            const LibraryClipInfo* info = rig.Clips.Info(id);
            std::printf("[UnitTest]   %s: its feet carry it %.2f m (right %.2f, forward %.2f)%s\n", id.c_str(), glm::length(sum), sum.x, sum.y,
                        info ? "" : "");
            CHECK(glm::length(sum) > 0.2f);
            if (d[0] == 'N') CHECK(std::string(side) == "Front" ? sum.y < 0.0f : sum.y > 0.0f);
        }
}

} // namespace

// The variant bodies (Old, Afro, Young) play the rig's clips: each fits the European body's skeleton, every rig bone that
// drives skin found at a node of the same name under the same parent, the bind within a centimetre. Their mesh nodes are
// named for their files and Young has bones of its own; the rig's own body maps as it is.
void TestVariantBodiesFit() {
    const std::string euro = ProjectPaths::Resolve(CharacterRig::kBody);
    if (!std::filesystem::exists(std::filesystem::u8path(euro))) {
        UnitTestSupport::Skip("the Quantum character is not in this checkout");
        return;
    }
    std::shared_ptr<Model> base = Model::ImportDeferred(euro, ModelImportSettings{});
    CHECK(base && base->IsSkinned());
    if (!base || !base->IsSkinned()) return;
    CharacterRig rig;
    rig.Skel = Skeleton::FromModel(*base);
    rig.FootBone[0] = rig.Skel.Find("foot_l");
    rig.FootBone[1] = rig.Skel.Find("foot_r");
    std::vector<int> map{1, 2, 3};
    std::string why;
    CHECK(rig.Fits(*base, &map, &why) && map.empty());
    const char* variants[] = {"assets/Characters/Quantum/Models/Old/Quantum_Old_Body_Full.fbx",
                              "assets/Characters/Quantum/Models/Afro/Quantum_Body_Full_Afro.fbx",
                              "assets/Characters/Quantum/Models/Young/Quantum_Young_Body_Full.fbx"};
    for (const char* v : variants) {
        const std::string path = ProjectPaths::Resolve(v);
        if (!std::filesystem::exists(std::filesystem::u8path(path))) continue;
        std::shared_ptr<Model> m = Model::ImportDeferred(path, ModelImportSettings{});
        CHECK(m && m->IsSkinned());
        if (!m || !m->IsSkinned()) continue;
        why.clear();
        const bool fits = rig.Fits(*m, &map, &why);
        const Skeleton s = Skeleton::FromModel(*m);
        std::printf("[UnitTest]   %s: %d nodes, %s%s%c", v, s.Count(), fits ? (map.empty() ? "fits in the rig's order" : "fits by name") : "doesn't fit: ",
                    why.c_str(), 10);
        CHECK(fits);
        if (!fits) continue;
        // In the rig's order (only the mesh node's name differs) the pose goes over as it is.
        if (map.empty()) {
            CHECK(s.Count() == rig.Skel.Count());
            map.resize((size_t)rig.Skel.Count());
            for (int i = 0; i < rig.Skel.Count(); ++i) map[(size_t)i] = i;
        }
        int mapped = 0;
        bool sameNames = true, sameParents = true;
        for (int i = 0; i < rig.Skel.Count(); ++i) {
            const int j = map[(size_t)i];
            if (j < 0) continue;
            ++mapped;
            if (rig.Skel.Names[(size_t)i].rfind("SKM_", 0) != 0) sameNames = sameNames && s.Names[(size_t)j] == rig.Skel.Names[(size_t)i];
            const int p = rig.Skel.Parents[(size_t)i];
            sameParents = sameParents && (p < 0 ? s.Parents[(size_t)j] < 0 : s.Parents[(size_t)j] == map[(size_t)p]);
        }
        CHECK(sameNames && sameParents);
        CHECK(mapped >= rig.Skel.Count() - 2);
        CHECK(map[(size_t)rig.FootBone[0]] >= 0 && map[(size_t)rig.FootBone[1]] >= 0);
    }
}

void RegisterNpcTests(UnitTestSupport::TestList& tests) {
    tests.emplace_back("NPC: capsules beside the player's - block both ways, shots hit them, removal, player path unchanged", TestNpcCapsules);
    tests.emplace_back("NPC: driver walks a route - gaits, corners at speed, stop on the point, wait and face", TestDriverRoute);
    tests.emplace_back("NPC: driver loops its route, holds when blocked", TestDriverLoopAndBlock);
    tests.emplace_back("NPC: idle variety never plays a fidget twice running", TestIdleVariety);
    tests.emplace_back("NPC: the NPC file, placed by its object", TestNpcFile);
    tests.emplace_back("NPC: the unarmed graph's act states and hit react layer", TestGraphActs);
    tests.emplace_back("NPC: a hit's side picks the react", TestHitReactPick);
    tests.emplace_back("NPC: the react adds on the upper body over idle and walk", TestHitReactAdditive);
    tests.emplace_back("NPC: each hit react throws the body away from its side (real clips)", TestHitReactsFromClips);
    tests.emplace_back("NPC: bump reacts' travel from their planted feet (real clips)", TestBumpTravelFromClips);
    tests.emplace_back("NPC: the variant bodies fit the rig's skeleton (real models)", TestVariantBodiesFit);
}
