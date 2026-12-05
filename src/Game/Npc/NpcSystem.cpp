#include "Npc/NpcSystem.h"

#include "AssetLibrary.h"
#include "Animation/AnimPose.h"
#include "Components.h"
#include "Core/Paths.h"
#include "Log.h"
#include "PhysicsWorld.h"
#include "Player.h"
#include "PlayerAnimParams.h"
#include "World.h"

#include <json.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace Npc {

namespace {
using json = nlohmann::json;

constexpr float kRadius = 0.3f, kHeight = 1.8f; // the player's capsule

glm::vec3 Flat(const glm::vec3& v) { return glm::vec3(v.x, 0.0f, v.z); }
float FlatLength(const glm::vec3& v) { return std::hypot(v.x, v.z); }
float Heading(const glm::vec3& d) { return glm::degrees(std::atan2(d.z, d.x)); }
glm::vec3 Forward(float yawDeg) { return glm::vec3(std::cos(glm::radians(yawDeg)), 0.0f, std::sin(glm::radians(yawDeg))); }

bool StartsWith(const std::string& s, const char* p) { return s.rfind(p, 0) == 0; }

bool ReadVec3(const json& j, glm::vec3& out) {
    if (!j.is_array() || j.size() != 3) return false;
    for (int i = 0; i < 3; ++i) {
        if (!j[(size_t)i].is_number()) return false;
        out[i] = j[(size_t)i].get<float>();
    }
    return true;
}

std::uint32_t HashName(const std::string& s) {
    std::uint32_t h = 2166136261u;
    for (unsigned char c : s) h = (h ^ c) * 16777619u;
    return h ? h : 1u;
}

// The distance from `p` to the segment a-b.
float SegmentDistance(const glm::vec3& p, const glm::vec3& a, const glm::vec3& b) {
    const glm::vec3 ab = b - a;
    const float t = std::clamp(glm::dot(p - a, ab) / std::max(1e-6f, glm::dot(ab, ab)), 0.0f, 1.0f);
    return glm::length(p - (a + ab * t));
}
} // namespace

// ---- the NPC file ----------------------------------------------------------------------------------------------------

bool ParseNpcFile(const std::string& text, const glm::mat4& place, float placeYaw, std::vector<Script>& out, std::string* why,
                  std::vector<std::string>* problems) {
    json root = json::parse(text, nullptr, false, true);
    if (root.is_discarded() || !root.is_object() || !root.contains("npcs") || !root["npcs"].is_array()) {
        if (why) *why = "not an NPC file (no \"npcs\" list)";
        return false;
    }
    auto at = [&](const glm::vec3& local) { return glm::vec3(place * glm::vec4(local, 1.0f)); };
    auto problem = [&](const std::string& p) {
        if (problems) problems->push_back(p);
    };
    for (const json& n : root["npcs"]) {
        if (!n.is_object() || !n.contains("name") || !n["name"].is_string()) {
            problem("an NPC without a name: skipped");
            continue;
        }
        Script s;
        s.Name = n["name"].get<std::string>();
        s.Body = n.value("body", std::string());
        glm::vec3 start(0.0f);
        if (n.contains("start") && !ReadVec3(n["start"], start)) {
            problem(s.Name + ": \"start\" isn't [x, y, z]: skipped");
            continue;
        }
        s.Start = at(start);
        s.StartYaw = WrapDegrees(placeYaw + n.value("yaw", 0.0f));
        s.Loop = n.value("loop", true);
        s.IdleVariety = n.value("idleVariety", false);
        s.TalkWith = n.value("talkWith", std::string());
        s.TalksFirst = n.value("talksFirst", false);
        const std::string stance = n.value("stance", std::string("relaxed"));
        s.Stance = stance == "aim" ? Anim::AnimStance::Aim : Anim::AnimStance::Relaxed;
        glm::vec3 aim(0.0f);
        if (n.contains("aimAt") && ReadVec3(n["aimAt"], aim)) {
            s.HasAimTarget = true;
            s.AimTarget = at(aim);
        }
        s.Seed = n.contains("seed") && n["seed"].is_number_integer() ? (std::uint32_t)n["seed"].get<int>() : HashName(s.Name);
        if (s.Seed == 0) s.Seed = 1;
        bool ok = true;
        if (n.contains("route") && n["route"].is_array()) {
            for (const json& w : n["route"]) {
                Waypoint wp;
                glm::vec3 p(0.0f);
                if (!w.is_object() || !w.contains("at") || !ReadVec3(w["at"], p)) {
                    problem(s.Name + ": a waypoint without \"at\": skipped the NPC");
                    ok = false;
                    break;
                }
                wp.At = at(p);
                const std::string gait = w.value("gait", std::string("walk"));
                if (!ParseGait(gait, wp.LegGait)) {
                    problem(s.Name + ": gait \"" + gait + "\" (walk, jog or run): walking");
                    wp.LegGait = Gait::Walk;
                }
                wp.Wait = w.value("wait", 0.0f);
                if (w.contains("face") && w["face"].is_number()) {
                    wp.Face = true;
                    wp.FaceYaw = WrapDegrees(placeYaw + w["face"].get<float>());
                }
                s.Route.push_back(wp);
            }
        }
        if (ok) out.push_back(std::move(s));
    }
    return true;
}

// ---- the acts --------------------------------------------------------------------------------------------------------

glm::vec2 BumpAct::At(float t) const {
    if (Travel.empty()) return glm::vec2(0.0f);
    const float f = std::max(0.0f, t) * 30.0f;
    const size_t i = std::min((size_t)f, Travel.size() - 1), j = std::min(i + 1, Travel.size() - 1);
    const float u = std::clamp(f - (float)i, 0.0f, 1.0f);
    return Travel[i] * (1.0f - u) + Travel[j] * u;
}

std::vector<glm::vec2> MeasureFootTravel(const Anim::ClipSource& clip, const Anim::Skeleton& skel, const int footBones[2],
                                         const int ballBones[2]) {
    const Anim::ClipMeta& m = clip.Meta();
    const float h = 1.0f / 30.0f;
    const int n = std::max(1, (int)std::floor(m.Length / h));
    std::vector<glm::vec2> out((size_t)n + 1, glm::vec2(0.0f));
    Anim::Pose pose;
    std::vector<glm::mat4> mats;
    // The weight-bearing points (mid ankle-ball) of both feet, every frame.
    std::vector<glm::vec3> pts[2];
    for (int k = 0; k <= n; ++k) {
        clip.Sample(std::min(m.Length, k * h), pose);
        Anim::LocalToModel(skel, pose, mats);
        for (int f = 0; f < 2; ++f)
            pts[f].push_back(0.5f * (Anim::Position(mats[(size_t)footBones[f]]) + Anim::Position(mats[(size_t)ballBones[f]])));
    }
    glm::vec2 last(0.0f);
    for (int k = 0; k < n; ++k) {
        const float t0 = k * h, t1 = std::min(m.Length, (k + 1) * h);
        glm::vec3 v(0.0f);
        int planted = 0;
        for (int f = 0; f < 2; ++f)
            if (m.InContact(f, t0) && m.InContact(f, t1)) {
                v += (pts[f][(size_t)k + 1] - pts[f][(size_t)k]) / std::max(1e-4f, t1 - t0);
                ++planted;
            }
        if (planted) {
            const glm::vec3 body = -v / (float)planted; // model space: +Z forward, +X left
            last = glm::vec2(-body.x, body.z);
        }
        out[(size_t)k] = last; // no foot down (a hop): the travel goes on as it was
    }
    out[(size_t)n] = glm::vec2(0.0f);
    return out;
}

void ActSet::FromGraph(const CharacterRig& rig, bool measure) {
    *this = ActSet{};
    if (rig.Graph.Layers.empty()) return;
    const Anim::AnimLayerDef& layer = rig.Graph.Layers[0];
    for (size_t si = 0; si < layer.States.size(); ++si) {
        const Anim::AnimStateDef& st = layer.States[si];
        const bool fidget = StartsWith(st.Name, "Fidget"), talk = StartsWith(st.Name, "Talk"), listen = StartsWith(st.Name, "Listen"),
                   bump = StartsWith(st.Name, "Bump");
        if (!fidget && !talk && !listen && !bump) continue;
        int id = 0;
        for (const Anim::AnimTransitionDef& t : layer.Transitions) {
            if (t.To != (int)si) continue;
            for (const Anim::AnimCondition& c : t.When)
                if (!c.IsEvent && c.Param == Anim::AnimParamId::Act && c.Op == Anim::CondOp::Eq) id = (int)std::lround(c.Value);
            if (id) break;
        }
        const Anim::ClipSource* clip = rig.Clips.FindClip(st.Clip);
        if (!id || !clip) continue;
        Act a;
        a.Id = id;
        a.Length = clip->Meta().Length;
        a.Name = st.Name;
        if (fidget) Fidgets.push_back(a);
        else if (talk) Talks.push_back(a);
        else if (listen) Listen = a;
        else {
            BumpAct b;
            b.A = a;
            if (measure) {
                b.Travel = MeasureFootTravel(*clip, rig.Skel, rig.FootBone, rig.BallBone);
                glm::vec2 sum(0.0f);
                for (const glm::vec2& v : b.Travel) sum += v / 30.0f;
                b.Distance = glm::length(sum);
                b.Mean = b.Distance > 1e-3f ? sum / b.Distance : glm::vec2(0.0f, -1.0f);
            }
            Bumps.push_back(std::move(b));
        }
    }
}

const BumpAct* ActSet::PickBump(float pushFromDeg) const {
    // Pushed from `pushFromDeg`: the body goes the other way.
    const float away = glm::radians(pushFromDeg + 180.0f);
    const glm::vec2 want(std::sin(away), std::cos(away)); // x right, y forward
    const BumpAct* best = nullptr;
    float bestDot = -2.0f;
    for (const BumpAct& b : Bumps) {
        const float d = glm::dot(b.Mean, want);
        if (d > bestDot) {
            bestDot = d;
            best = &b;
        }
    }
    return best;
}

// ---- the system ------------------------------------------------------------------------------------------------------

bool NpcSystem::LoadRig(AssetLibrary& assets, std::string* why) {
    if (m_Rig && m_Rig->Loaded()) return true;
    auto rig = std::make_unique<CharacterRig>();
    if (!rig->Load(assets, why)) return false;
    m_Rig = std::move(rig);
    const CharacterRig& r = *m_Rig;
    m_Acts.FromGraph(r, true);

    // What the driver plans with, measured from the clips the graph plays.
    for (int g = 1; g <= 3; ++g) m_Motion.Speed[g] = r.Gaits.SpeedAtCoordinate((float)g, 0.0f, false);
    auto gaitOf = [](const std::string& id) { return id.find("_Walk_") != std::string::npos ? 1 : id.find("_Jog_") != std::string::npos ? 2 : id.find("_Run_") != std::string::npos ? 3 : 0; };
    float stop[4] = {}, lead[4] = {};
    int stops[4] = {}, leads[4] = {};
    const int idle = r.Graph.FindState(0, "Idle"), move = r.Graph.FindState(0, "Move");
    if (!r.Graph.Layers.empty())
        for (const Anim::AnimTransitionDef& t : r.Graph.Layers[0].Transitions) {
            if (t.Kind != Anim::TransitionKind::Clip || t.From != move) continue;
            for (const Anim::TransitionClipDef& c : t.Clips) {
                const int g = gaitOf(c.Clip);
                const Anim::ClipSource* clip = g ? r.Clips.FindClip(c.Clip) : nullptr;
                if (!clip) continue;
                const Anim::ClipMeta& m = clip->Meta();
                if (t.To == idle && c.Angle == 0.0f) { // a stop straight ahead
                    const float t0 = t.MatchSpeed ? m.SpeedMatchTime(m_Motion.Speed[g]) : 0.0f;
                    stop[g] += m.RootDelta(t0, m.Length).y;
                    ++stops[g];
                } else if (t.To == move && std::fabs(std::fabs(c.Angle) - (g == 1 ? 180.0f : 90.0f)) < 1.0f) { // the pivot a corner takes
                    lead[g] += m.RootDelta(c.Start, m.Length).y;
                    ++leads[g];
                }
            }
        }
    for (int g = 1; g <= 3; ++g) {
        if (stops[g]) m_Motion.StopDistance[g] = std::max(0.0f, stop[g] / (float)stops[g]);
        m_Motion.PivotLead[g] = leads[g] ? std::max(0.0f, lead[g] / (float)leads[g]) : 0.0f;
    }
    std::ostringstream o;
    o.setf(std::ios::fixed);
    o.precision(2);
    o << "NPCs: rig loaded; " << m_Acts.Fidgets.size() << " fidgets, " << m_Acts.Talks.size() << " talk lines, listen "
      << (m_Acts.Listen.Id ? "yes" : "no") << ", " << m_Acts.Bumps.size() << " bump reacts; speeds walk " << m_Motion.Speed[1]
      << " jog " << m_Motion.Speed[2] << " run " << m_Motion.Speed[3] << " m/s, stops " << m_Motion.StopDistance[1] << " / "
      << m_Motion.StopDistance[2] << " / " << m_Motion.StopDistance[3] << " m, pivot leads " << m_Motion.PivotLead[1] << " / "
      << m_Motion.PivotLead[2] << " / " << m_Motion.PivotLead[3] << " m";
    Log::Info(o.str());
    for (const BumpAct& b : m_Acts.Bumps) {
        std::ostringstream bo;
        bo.setf(std::ios::fixed);
        bo.precision(2);
        bo << "NPCs: " << b.A.Name << " travels " << b.Distance << " m toward (right " << b.Mean.x << ", forward " << b.Mean.y << ")";
        Log::Info(bo.str());
    }
    return true;
}

bool NpcSystem::Start(World& world, AssetLibrary& assets, std::string* why) {
    Stop();
    std::vector<Script> scripts;
    auto view = world.Registry.view<NpcScriptComponent>();
    for (entt::entity e : view) {
        const NpcScriptComponent& c = view.get<NpcScriptComponent>(e);
        if (!c.Enabled || c.File.empty()) continue;
        const std::string path = ProjectPaths::Resolve(c.File);
        std::ifstream f(std::filesystem::u8path(path), std::ios::binary);
        if (!f) {
            Log::Warn("NPCs: no " + path);
            continue;
        }
        std::stringstream text;
        text << f.rdbuf();
        const glm::mat4 place = world.ComposeWorldTransform(e);
        const glm::vec3 x = glm::vec3(place * glm::vec4(1.0f, 0.0f, 0.0f, 0.0f));
        std::string err;
        std::vector<std::string> problems;
        if (!ParseNpcFile(text.str(), place, Heading(x), scripts, &err, &problems)) Log::Warn("NPCs: " + c.File + ": " + err);
        for (const std::string& p : problems) Log::Warn("NPCs: " + c.File + ": " + p);
    }
    if (scripts.empty()) {
        if (why) *why = "no scripted NPCs in the scene";
        return false;
    }
    if (!LoadRig(assets, why)) return false;
    m_Ground.Setup(world);
    for (const Script& s : scripts) {
        std::string err;
        if (!SpawnOne(world, assets, s, &err)) Log::Warn("NPCs: " + s.Name + " not spawned (" + err + ")");
    }
    PairUp();
    m_SceneLoads = world.SceneLoads;
    m_Active = !m_Agents.empty();
    Log::Info("NPCs: " + std::to_string(m_Agents.size()) + " spawned");
    return m_Active;
}

NpcSystem::Agent* NpcSystem::SpawnOne(World& world, AssetLibrary& assets, const Script& s, std::string* why) {
    auto a = std::make_unique<Agent>();
    a->S = s;
    std::string err;
    if (!a->Body.Spawn(world, assets, *m_Rig, s.Body, s.Start, s.StartYaw, "NPC " + s.Name, &err)) {
        if (s.Body.empty()) {
            if (why) *why = err;
            return nullptr;
        }
        Log::Warn("NPCs: " + s.Name + ": " + err + "; the rig's own body instead");
        a->S.Body.clear();
        if (!a->Body.Spawn(world, assets, *m_Rig, "", s.Start, s.StartYaw, "NPC " + s.Name, why)) return nullptr;
    }
    if (PhysicsWorld::IsActive()) {
        const glm::vec3 feet = s.Start + glm::vec3(0.0f, 0.05f, 0.0f);
        a->Capsule = PhysicsWorld::CreateNpcCharacter((unsigned)a->Body.Entity(), kRadius, kHeight * 0.5f - kRadius, &feet.x);
    }
    a->Mover.Capsule = a->Capsule;
    a->Mover.Place(s.Start + glm::vec3(0.0f, a->Capsule >= 0 ? 0.05f : 0.0f, 0.0f), s.StartYaw);
    a->Driver.Begin(a->S, m_Motion, m_Acts.Fidgets);
    m_Agents.push_back(std::move(a));
    return m_Agents.back().get();
}

void NpcSystem::PairUp() {
    m_Talks.clear();
    for (auto& a : m_Agents) a->Partner = -1;
    for (int i = 0; i < (int)m_Agents.size(); ++i) {
        Agent& a = *m_Agents[(size_t)i];
        if (a.S.TalkWith.empty() || a.Partner >= 0) continue;
        for (int j = 0; j < (int)m_Agents.size(); ++j)
            if (j != i && m_Agents[(size_t)j]->S.Name == a.S.TalkWith && m_Agents[(size_t)j]->Partner < 0) {
                a.Partner = j;
                m_Agents[(size_t)j]->Partner = i;
                Talk t;
                t.A = a.S.TalksFirst || !m_Agents[(size_t)j]->S.TalksFirst ? i : j;
                t.B = t.A == i ? j : i;
                t.Rng = a.S.Seed ^ 0x9E3779B9u;
                if (!t.Rng) t.Rng = 7;
                m_Talks.push_back(t);
                break;
            }
    }
}

void NpcSystem::Stop() {
    for (auto& a : m_Agents) {
        if (a->Capsule >= 0 && PhysicsWorld::IsActive()) PhysicsWorld::DestroyNpcCharacter(a->Capsule);
        a->Body.Forget();
    }
    m_Agents.clear();
    m_Talks.clear();
    m_Active = false;
    LastUpdateMs = 0.0; // no update runs now: not the last crowd's time
    LastUpdateCount = 0;
}

void NpcSystem::Clear(World& world) {
    for (auto& a : m_Agents) {
        if (a->Capsule >= 0 && PhysicsWorld::IsActive()) PhysicsWorld::DestroyNpcCharacter(a->Capsule);
        a->Body.Despawn(world);
    }
    m_Agents.clear();
    m_Talks.clear();
    m_Active = false;
    LastUpdateMs = 0.0; // no update runs now: not the last crowd's time
    LastUpdateCount = 0;
}

NpcSystem::Agent* NpcSystem::Find(const std::string& name) {
    for (auto& a : m_Agents)
        if (a->S.Name == name) return a.get();
    return nullptr;
}

int NpcSystem::SpawnCrowd(World& world, AssetLibrary& assets, int count, const glm::vec3& centre, float spacing) {
    if (!m_Rig || !m_Rig->Loaded()) {
        std::string why;
        if (!LoadRig(assets, &why)) return 0;
        m_Ground.Setup(world);
    }
    const int cols = std::max(1, (int)std::ceil(std::sqrt((float)count)));
    int made = 0;
    for (int i = 0; i < count; ++i) {
        // A square loop in its own cell (sides two thirds of the spacing): the gaits in turn, one stop a lap.
        const glm::vec3 c = centre + glm::vec3((float)(i % cols) * spacing, 0.0f, (float)(i / cols) * spacing);
        const float half = spacing / 3.0f;
        Script s;
        s.Name = "Crowd " + std::to_string(i);
        s.Start = c + glm::vec3(-half, 0.0f, -half);
        s.StartYaw = 0.0f;
        s.Seed = 101u + (std::uint32_t)i;
        s.IdleVariety = true;
        const Gait g = (Gait)(1 + i % 3);
        const glm::vec3 corners[4] = {c + glm::vec3(half, 0, -half), c + glm::vec3(half, 0, half), c + glm::vec3(-half, 0, half),
                                      c + glm::vec3(-half, 0, -half)};
        for (int k = 0; k < 4; ++k) {
            Waypoint w;
            w.At = corners[k];
            w.LegGait = g;
            w.Wait = k == 3 ? 1.5f : 0.0f;
            s.Route.push_back(w);
        }
        std::string why;
        if (Agent* a = SpawnOne(world, assets, s, &why)) {
            a->Crowd = true;
            ++made;
        }
    }
    m_Active = !m_Agents.empty();
    m_SceneLoads = world.SceneLoads;
    return made;
}

void NpcSystem::ClearCrowd(World& world) {
    std::vector<std::unique_ptr<Agent>> keep;
    for (auto& a : m_Agents) {
        if (a->Crowd) {
            if (a->Capsule >= 0 && PhysicsWorld::IsActive()) PhysicsWorld::DestroyNpcCharacter(a->Capsule);
            a->Body.Despawn(world);
        } else {
            keep.push_back(std::move(a));
        }
    }
    m_Agents = std::move(keep);
    PairUp();
    m_Active = !m_Agents.empty();
}

int NpcSystem::Shoot(const glm::vec3& from, const glm::vec3& impact) {
    int best = -1;
    float bestDist = 1e9f;
    for (int i = 0; i < (int)m_Agents.size(); ++i) {
        const Agent& a = *m_Agents[(size_t)i];
        glm::vec3 feet = a.Mover.State.Feet;
        float r = kRadius, hh = kHeight * 0.5f - kRadius;
        if (a.Capsule >= 0) {
            float f[3];
            if (PhysicsWorld::GetNpcCapsule(a.Capsule, f, &r, &hh)) feet = glm::vec3(f[0], f[1], f[2]);
        }
        const float d = SegmentDistance(impact, feet + glm::vec3(0.0f, r, 0.0f), feet + glm::vec3(0.0f, r + 2.0f * hh, 0.0f)) - r;
        if (d < 0.06f && d < bestDist) {
            bestDist = d;
            best = i;
        }
    }
    if (best < 0) return -1;
    Agent& a = *m_Agents[(size_t)best];
    a.Driver.Hit(Flat(from - impact), a.Mover.State.FacingYaw);
    a.LastHitDirection = WrapDegrees(Heading(Flat(from - impact)) - a.Mover.State.FacingYaw);
    ++a.Hits;
    return best;
}

void NpcSystem::Converse(float dt) {
    for (Talk& t : m_Talks) {
        if (t.A < 0 || t.B < 0 || t.A >= (int)m_Agents.size() || t.B >= (int)m_Agents.size()) continue;
        Agent& a = *m_Agents[(size_t)t.A];
        Agent& b = *m_Agents[(size_t)t.B];
        const bool here = a.Driver.WaitingAtPoint() && b.Driver.WaitingAtPoint();
        if (!here) {
            if (t.Speaker >= 0) {
                a.Driver.SetTalk(0, 0.0f);
                b.Driver.SetTalk(0, 0.0f);
                t.Speaker = -1;
            }
            continue;
        }
        // Facing each other while they stand there.
        a.Driver.FaceToward(b.Mover.State.Feet);
        b.Driver.FaceToward(a.Mover.State.Feet);
        auto facing = [](const Agent& x, const Agent& y) {
            return std::fabs(WrapDegrees(Heading(Flat(y.Mover.State.Feet - x.Mover.State.Feet)) - x.Mover.State.FacingYaw)) < 20.0f;
        };
        if (m_Acts.Talks.empty()) continue;
        if (t.Speaker < 0) {
            if (!facing(a, b) || !facing(b, a)) continue;
            t.Speaker = t.A;
            t.Gap = 0.0f;
        } else {
            Agent& speaking = *m_Agents[(size_t)t.Speaker];
            if (speaking.Driver.Talking()) continue;
            // The line has ended: a breath, then the other speaks.
            t.Gap += dt;
            if (t.Gap < 0.5f) continue;
            t.Gap = 0.0f;
            t.Speaker = t.Speaker == t.A ? t.B : t.A;
        }
        Agent& speaker = *m_Agents[(size_t)t.Speaker];
        Agent& listener = *m_Agents[(size_t)(t.Speaker == t.A ? t.B : t.A)];
        const int line = ScriptedNpcDriver::PickIdle(m_Acts.Talks, speaker.LastTalk, t.Rng);
        float length = 0.0f;
        for (const Act& act : m_Acts.Talks)
            if (act.Id == line) length = act.Length;
        speaker.LastTalk = line;
        speaker.Driver.SetTalk(line, length);
        listener.Driver.SetTalk(m_Acts.Listen.Id, length + 0.6f);
    }
}

void NpcSystem::Bumps(const Player* player, float dt) {
    if (m_Acts.Bumps.empty()) return;
    struct Bumper {
        glm::vec3 Feet, Velocity;
        float Radius;
        const Agent* Self;
    };
    std::vector<Bumper> bumpers;
    if (player) bumpers.push_back({player->Feet, player->Velocity, player->Size.x * 0.5f, nullptr});
    for (const auto& a : m_Agents)
        if (FlatLength(a->Mover.State.Velocity) > 0.8f || a->Mover.State.Blocked)
            bumpers.push_back({a->Mover.State.Feet, a->Mover.State.Velocity + Forward(a->Mover.State.FacingYaw) * (a->Mover.State.Blocked ? a->Mover.State.WishSpeed : 0.0f), kRadius, a.get()});
    for (auto& ap : m_Agents) {
        Agent& a = *ap;
        a.BumpCooldown = std::max(0.0f, a.BumpCooldown - dt);
        const bool standing = a.Driver.WaitingAtPoint() || a.Driver.CurrentPhase() == ScriptedNpcDriver::Phase::Done;
        if (!standing || a.BumpCooldown > 0.0f || FlatLength(a.Mover.State.Velocity) > 0.3f) continue;
        for (const Bumper& b : bumpers) {
            if (b.Self == &a) continue;
            const glm::vec3 d = Flat(a.Mover.State.Feet - b.Feet);
            const float dist = FlatLength(d);
            if (dist < 1e-3f || dist > b.Radius + kRadius + 0.08f || std::fabs(a.Mover.State.Feet.y - b.Feet.y) > 1.0f) continue;
            const float closing = glm::dot(Flat(b.Velocity), d / dist);
            if (closing < 0.8f) continue;
            const float from = WrapDegrees(Heading(-d) - a.Mover.State.FacingYaw);
            if (const BumpAct* react = m_Acts.PickBump(from)) {
                a.Driver.Bump(react->A.Id, react->A.Length);
                a.BumpCooldown = react->A.Length + 1.0f;
            }
            break;
        }
    }
}

void NpcSystem::StepAgent(World& world, Agent& a, float dt) {
    Sense s;
    s.Feet = a.Mover.State.Feet;
    s.FacingYaw = a.Mover.State.FacingYaw;
    s.Velocity = a.Mover.State.Velocity;
    s.Grounded = a.Mover.State.Grounded;
    s.InTransitionClip = a.Clip.Active && a.Clip.Transition;
    s.Blocked = a.Mover.State.Blocked;
    const Intent& in = a.Driver.Update(s, dt);

    ClipDrive cd;
    cd.Active = a.Clip.Active;
    cd.Velocity = a.Clip.Velocity;
    cd.YawRate = a.Clip.YawRate;
    cd.Transition = a.Clip.Transition;
    cd.Clip = a.Clip.Clip;
    cd.ClipTime = a.Clip.ClipTime;
    // A bump react: the capsule goes where its planted feet carry the body. The other acts play in place (the library
    // holds their root still; a fidget's small turn isn't the capsule's to make).
    if (const Anim::AnimCharacter* ch = a.Body.Character()) {
        const std::string& state = ch->Graph.CurrentStateName(0);
        if (StartsWith(state, "Fidget") || StartsWith(state, "Talk") || StartsWith(state, "Listen")) cd.Active = false;
        if (StartsWith(state, "Bump"))
            for (const BumpAct& b : m_Acts.Bumps)
                if (b.A.Name == state) {
                    const glm::vec2 v = b.At(ch->Graph.StateTime(0));
                    const glm::vec3 fwd = Forward(a.Mover.State.FacingYaw), right(-fwd.z, 0.0f, fwd.x);
                    cd.Active = true;
                    cd.Velocity = right * v.x + fwd * v.y;
                    cd.YawRate = 0.0f;
                    cd.Transition = false;
                    cd.Clip = nullptr;
                }
    }
    a.Mover.Step(in, cd, &m_Rig->Gaits, m_Motion, dt);

    CharacterBody::Frame f;
    f.Dt = dt;
    f.Params = a.Driver.WriteParams(a.Mover.State, &m_Rig->Gaits);
    f.Feet = a.Mover.State.Feet;
    f.FacingYaw = a.Mover.State.FacingYaw;
    f.Velocity = a.Mover.State.Velocity;
    f.Grounded = a.Mover.State.Grounded;
    f.FootIK = FootIK;
    f.Helpers = Helpers;
    a.Clip = a.Body.Update(world, &m_Ground, f);
    if (f.Params.Has(Anim::AnimEvent_Hit)) a.LastHitState.clear();
    if (a.LastHitState.empty() && a.Hits > 0 && a.Body.Character() && a.Body.Character()->Graph.LayerCount() > 1) {
        const int layer = m_Rig->Graph.FindLayer("hitReact");
        if (layer >= 0) {
            const std::string& st = a.Body.Character()->Graph.CurrentStateName(layer);
            if (StartsWith(st, "Hit")) a.LastHitState = st;
        }
    }
}

void NpcSystem::Update(World& world, const Player* player, float dt) {
    if (!m_Active) return;
    if (world.SceneLoads != m_SceneLoads) { // the world was reloaded under us: the entities are gone
        Stop();
        return;
    }
    const auto t0 = std::chrono::steady_clock::now();
    Converse(dt);
    Bumps(player, dt);
    for (auto& a : m_Agents) StepAgent(world, *a, dt);
    LastUpdateMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    LastUpdateCount = (int)m_Agents.size();
}

} // namespace Npc
