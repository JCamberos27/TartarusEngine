#include "Tests/NpcShots.h"

#include "Components.h"
#include "Env.h"
#include "Npc/NpcSystem.h"
#include "PhysicsWorld.h"
#include "Player.h"
#include "PlayerAnimParams.h"
#include "PlayerBody.h"
#include "Weapons/FirstPersonWeapon.h"
#include "World.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>

struct NpcShots::Ctx {
    World& W;
    AssetLibrary* Assets;
    Player& P;
    PlayerBody* Body;
    FirstPersonWeapon* Weapon;
    Npc::NpcSystem& N;
    NpcShots& Self;
};

namespace {
using Agent = Npc::NpcSystem::Agent;

float Heading(const glm::vec3& d) { return glm::degrees(std::atan2(d.z, d.x)); }
glm::vec3 Forward(float yaw) { return glm::vec3(std::cos(glm::radians(yaw)), 0.0f, std::sin(glm::radians(yaw))); }
glm::vec3 Right(float yaw) { return glm::vec3(-std::sin(glm::radians(yaw)), 0.0f, std::cos(glm::radians(yaw))); }

void NoInput(Player& p) {
    p.ScriptedMove = true;
    p.ScriptMove = glm::vec2(0.0f);
    p.ScriptWalk = p.ScriptSprint = p.ScriptCrouch = p.ScriptJump = p.ScriptAim = false;
    p.ScriptToggleView = p.ScriptSwapShoulder = false;
}

int IndexOf(Npc::NpcSystem& n, const std::string& name) {
    for (int i = 0; i < (int)n.Agents().size(); ++i)
        if (n.Agents()[(size_t)i]->S.Name == name) return i;
    return -1;
}

Agent* Get(Npc::NpcSystem& n, const std::string& name) { return n.Find(name); }

void Teleport(Player& p, const glm::vec3& feet) {
    PhysicsWorld::SetCharacterFootPosition(&feet.x);
    p.Feet = feet;
    p.Pivot = feet + glm::vec3(0.0f, p.EyeHeight, 0.0f);
    p.Velocity = glm::vec3(0.0f);
}

// The view from the eye onto `target`.
void AimAt(Player& p, const glm::vec3& target) {
    const glm::vec3 d = target - p.Pivot;
    p.Cam.Yaw = Heading(d);
    p.Cam.Pitch = glm::degrees(std::atan2(d.y, std::max(0.1f, std::hypot(d.x, d.z))));
}

std::string Describe(const Agent& a) {
    char s[256];
    std::snprintf(s, sizeof(s), "%s: state=%s clip=%s speed=%.2f facing=%.1f", a.S.Name.c_str(), a.Body.StateName(0).c_str(),
                  a.Body.LeadClipName(0).c_str(), std::hypot(a.Mover.State.Velocity.x, a.Mover.State.Velocity.z), a.Mover.State.FacingYaw);
    return s;
}
} // namespace

NpcShots::NpcShots(std::string dir) : m_Dir(std::move(dir)) { Build(); }

int NpcShots::FramesNeeded() const {
    int n = 0;
    for (const Segment& s : m_Segs) n += s.Frames;
    return n + 60;
}

void NpcShots::Reset() {
    m_Seg = m_Frame = m_Failures = m_VideoFrames = m_TotalFrames = 0;
    m_Timed.clear();
    m_SeenClips.clear();
    m_PrevTransition.clear();
    m_Results.clear();
    m_PerfRows.clear();
    m_Log.clear();
    if (Enabled()) {
        std::ofstream csv(std::filesystem::u8path(m_Dir + "/npc_frames.csv"));
        csv << "step,segment,npc,state,clip,transition,hitState,grounded,speed,facing,x,y,z,slideL,slideR,rawL,rawR,lockL,lockR,act\n";
    }
    m_HaveLast = false;
    m_ShotTarget = -1;
    m_AbuseTrack.clear();
    m_AbuseSeed = 12345u;
    m_AbuseShots = m_AbuseHits = m_AbuseFindings = m_AbusePrinted = m_AbuseOverlapFrames = m_AbuseStuck = m_AbuseInPlace = 0;
    m_AbuseDeepest = 1e9f;
}

void NpcShots::Cameraman(Player& p, const glm::vec3& feet, float yaw, float pitch, float boom) {
    Teleport(p, feet);
    p.View.SetThirdPerson(true);
    p.View.Config.BoomLength = p.View.Config.AimBoomLength = boom;
    p.View.Config.ShoulderOffset = p.View.Config.AimShoulderOffset = 0.0f;
    p.View.Config.ShoulderHeight = p.View.Config.AimShoulderHeight = 0.0f;
    p.Cam.Yaw = yaw;
    p.Cam.Pitch = pitch;
    p.FacingYaw = yaw;
    p.View.Snap();
}

void NpcShots::ShowBody(bool show) {
    if (!m_World || !m_Body || !m_Body->Active()) return;
    const entt::entity e = m_Body->Entity();
    if (!m_World->Registry.valid(e)) return;
    const bool hidden = m_World->Registry.all_of<DeactivatedTag>(e);
    if (show == !hidden) return;
    if (show) m_World->Registry.remove<DeactivatedTag>(e);
    else m_World->Registry.emplace<DeactivatedTag>(e);
    m_World->SyncActiveInHierarchy();
}

void NpcShots::Still(const std::string& name, const std::string& info) { m_PendingStills.push_back({name, info}); }

// Hostile QA: no filming. Crowds spawned shoulder to shoulder and then all on one spot, shot from every side several
// times a second, the player dropped into the thick of them every 1.5 s and walking about; every NPC checked every frame
// (AbuseCheck): finite, on the ground, not flung, a sane pose, not stuck, capsules not sunk into each other.
void NpcShots::BuildAbuse() {
    struct Crowd {
        const char* Name;
        int Count;
        float Spacing;
    };
    static const Crowd crowds[] = {{"abuse shoulder to shoulder", 20, 0.5f}, {"abuse one spot", 8, 0.0f}, {"abuse spread", 20, 3.0f}};
    for (const Crowd& cr : crowds) {
        m_Segs.push_back({cr.Name, 3600, false, [cr](Ctx& c, int f) {
                              NpcShots& s = c.Self;
                              auto rnd = [&s]() {
                                  s.m_AbuseSeed ^= s.m_AbuseSeed << 13;
                                  s.m_AbuseSeed ^= s.m_AbuseSeed >> 17;
                                  s.m_AbuseSeed ^= s.m_AbuseSeed << 5;
                                  return s.m_AbuseSeed;
                              };
                              auto rnd01 = [&]() { return (float)(rnd() % 10000u) / 10000.0f; };
                              if (f == 0) {
                                  c.N.Clear(c.W);
                                  if (c.Assets) c.N.SpawnCrowd(c.W, *c.Assets, cr.Count, glm::vec3(-10.0f, 0.0f, -14.0f), cr.Spacing);
                                  s.ShowBody(true);
                                  c.P.View.SetThirdPerson(true);
                                  c.P.View.Snap();
                                  s.m_AbuseTrack.clear();
                              }
                              NoInput(c.P);
                              const auto& agents = c.N.Agents();
                              if (agents.empty()) return;
                              static glm::vec2 move(0.0f);
                              static bool sprint = false;
                              if (f % 30 == 0) {
                                  const float a = 6.2831853f * rnd01();
                                  move = rnd() % 4 == 0 ? glm::vec2(0.0f) : glm::vec2(std::cos(a), std::sin(a));
                                  sprint = rnd() % 2 == 0;
                              }
                              c.P.ScriptMove = move;
                              c.P.ScriptSprint = sprint;
                              if (f % 90 == 45) { // into someone
                                  const Agent& a = *agents[rnd() % agents.size()];
                                  Teleport(c.P, a.Mover.State.Feet + Forward(360.0f * rnd01()) * 0.3f + glm::vec3(0.0f, 0.05f, 0.0f));
                              }
                              if (f % 8 == 0) { // ~7 shots a second, at the chest from 2 - 8 m on any side
                                  const Agent& a = *agents[rnd() % agents.size()];
                                  const glm::vec3 chest = a.Mover.State.Feet + glm::vec3(0.0f, 1.3f, 0.0f);
                                  const glm::vec3 from = chest + Forward(360.0f * rnd01()) * (2.0f + 6.0f * rnd01()) +
                                                         glm::vec3(0.0f, 0.4f * rnd01(), 0.0f);
                                  ++s.m_AbuseShots;
                                  if (c.N.Shoot(from, chest) >= 0) ++s.m_AbuseHits;
                              }
                          }});
    }
}

void NpcShots::AbuseCheck(Npc::NpcSystem& n, const std::string& seg) {
    const auto& agents = n.Agents();
    if (m_AbuseTrack.size() != agents.size()) {
        m_AbuseTrack.assign(agents.size(), AbuseTrack{});
        for (size_t i = 0; i < agents.size(); ++i) m_AbuseTrack[i].Anchor = agents[i]->Mover.State.Feet;
    }
    auto finding = [&](const std::string& what) {
        ++m_AbuseFindings;
        if (m_AbusePrinted++ < 60) std::cout << "[NpcShots] abuse " << seg << " frame " << m_Frame << ": " << what << std::endl;
    };
    auto finite = [](const glm::vec3& v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); };
    for (size_t i = 0; i < agents.size(); ++i) {
        Agent& a = *agents[i];
        AbuseTrack& t = m_AbuseTrack[i];
        const glm::vec3 p = a.Mover.State.Feet, v = a.Mover.State.Velocity;
        if (!finite(p) || !finite(v)) {
            if (!t.BadPose) finding(a.S.Name + ": position or velocity not finite");
            t.BadPose = true;
            continue;
        }
        if (p.y < -1.0f && !t.Fell) {
            t.Fell = true;
            finding(a.S.Name + ": fell through the ground (y " + std::to_string(p.y) + ")");
        }
        const float speed = std::hypot(v.x, v.z);
        if (speed > 12.0f && !t.Fast) {
            t.Fast = true;
            finding(a.S.Name + ": flung at " + std::to_string(speed) + " m/s");
        }
        if (const Anim::AnimCharacter* ch = a.Body.Character(); ch && !t.BadPose) {
            for (const glm::mat4& g : ch->Globals())
                if (!finite(glm::vec3(g[3])) || std::fabs(g[3].y) > 10.0f) {
                    t.BadPose = true;
                    finding(a.S.Name + ": a bone not finite or 10 m off its body");
                    break;
                }
        }
        // Walking on the spot: a move state's loop playing while it goes nowhere, 2 s running.
        if (a.Body.StateName(0).find("Move") != std::string::npos && speed < 0.05f) {
            if (++t.InPlace == 120) {
                ++m_AbuseInPlace;
                finding(a.S.Name + ": walking on the spot 2 s, " + Describe(a));
            }
        } else {
            t.InPlace = 0;
        }
        // Stuck: meaning to move (its driver's moving phase) and not 0.3 m from where it was 10 s ago.
        if (a.Driver.CurrentPhase() == Npc::ScriptedNpcDriver::Phase::Moving) {
            if (glm::length(glm::vec2(p.x - t.Anchor.x, p.z - t.Anchor.z)) > 0.3f) {
                t.Anchor = p;
                t.Since = 0;
            } else if (++t.Since == 600) {
                ++m_AbuseStuck;
                finding(a.S.Name + ": no headway in 10 s (boxed in), " + Describe(a));
            }
        } else {
            t.Anchor = p;
            t.Since = 0;
        }
        // Capsules sunk into each other (after a second to push apart from the spawn): centre to centre under 0.3 m.
        if (m_Frame >= 60)
            for (size_t j = i + 1; j < agents.size(); ++j) {
                const glm::vec3 q = agents[j]->Mover.State.Feet;
                const float d = std::hypot(p.x - q.x, p.z - q.z);
                if (std::fabs(p.y - q.y) < 1.0f && d < 0.3f) {
                    if (m_AbuseOverlapFrames++ == 0)
                        finding(a.S.Name + " and " + agents[j]->S.Name + " sunk into each other (" + std::to_string(d) + " m apart)");
                    m_AbuseDeepest = std::min(m_AbuseDeepest, d);
                }
            }
    }
}

void NpcShots::AbuseReport(const std::string& seg) {
    char line[320];
    std::snprintf(line, sizeof(line), "abuse %s: %d NPCs, %d shots (%d struck someone), %d finding(s), %d walking on the spot, %d boxed in 10 s, %d frame-pairs sunk (closest %.3f m)",
                  seg.c_str(), m_Npcs ? (int)m_Npcs->Agents().size() : 0, m_AbuseShots, m_AbuseHits, m_AbuseFindings, m_AbuseInPlace, m_AbuseStuck,
                  m_AbuseOverlapFrames, m_AbuseOverlapFrames ? m_AbuseDeepest : 0.0f);
    std::cout << "[NpcShots] " << line << std::endl;
    m_Results.push_back(line);
    m_AbuseShots = m_AbuseHits = m_AbuseFindings = m_AbusePrinted = m_AbuseOverlapFrames = m_AbuseStuck = m_AbuseInPlace = 0;
    m_AbuseDeepest = 1e9f;
}

void NpcShots::Build() {
    if (Env::Int(Env::Var::NpcAbuse, 0) != 0) {
        BuildAbuse();
        return;
    }
    auto seg = [&](const char* name, int frames, bool video, std::function<void(Ctx&, int)> drive) {
        m_Segs.push_back({name, frames, video, std::move(drive)});
    };
    // The conversation: the second talker walks in, stops, turns to the first; they take turns.
    seg("conversation", 1500, true, [](Ctx& c, int f) {
        if (f == 0) {
            c.Self.ShowBody(false);
            c.Self.Cameraman(c.P, glm::vec3(-3.0f, 0.05f, -12.6f), 80.0f, -8.0f, 2.2f);
        }
        NoInput(c.P);
        if (f == 600) c.Self.Still("talk_1", "");
        if (f == 1000) c.Self.Still("talk_2", "");
        if (f == 1400) c.Self.Still("talk_3", "");
    });
    seg("overview", 240, true, [](Ctx& c, int f) {
        if (f == 0) c.Self.Cameraman(c.P, glm::vec3(0.0f, 0.05f, -16.0f), 95.0f, -32.0f, 9.0f);
        NoInput(c.P);
        if (f == 120) c.Self.Still("overview", "");
    });
    // The patrol: jog, a pivot into the run, a stop, the walk, a jog and a stop, round again.
    seg("patrol", 1800, true, [](Ctx& c, int f) {
        if (f == 0) c.Self.Cameraman(c.P, glm::vec3(9.0f, 0.05f, -7.0f), 90.0f, -14.0f, 5.5f);
        NoInput(c.P);
    });
    // Idle variety: the idler's fidgets, never one twice running.
    seg("idle variety", 1500, true, [](Ctx& c, int f) {
        if (f == 0) c.Self.Cameraman(c.P, glm::vec3(-2.6f, 0.05f, 0.4f), 97.0f, -6.0f, 1.4f);
        NoInput(c.P);
        if (f % 300 == 150) c.Self.Still("idle_" + std::to_string(f / 300), "");
    });
    // The slope: up the ramp and back, from the side, then close on the feet.
    seg("slope", 1260, true, [](Ctx& c, int f) {
        if (f == 0) c.Self.Cameraman(c.P, glm::vec3(-8.0f, 0.05f, 8.0f), 180.0f, -9.0f, 4.0f);
        NoInput(c.P);
    });
    seg("slope close", 900, true, [](Ctx& c, int f) {
        NoInput(c.P);
        if (Agent* a = Get(c.N, "Slope Walker")) {
            // Beside it on the flat ground off the ramp's edge, looking at its feet (kept alongside the ramp: past its top
            // the platform's side would be in the way), tilted up as it climbs.
            const glm::vec3 feet = a->Mover.State.Feet;
            const glm::vec3 at(-10.6f, 0.05f, std::clamp(feet.z, 2.0f, 12.5f));
            const float pitch = glm::degrees(std::atan2(feet.y + 0.2f - 1.6f, std::max(1.0f, at.x - feet.x)));
            if (f == 0) c.Self.Cameraman(c.P, at, 180.0f, pitch, 1.0f);
            else Teleport(c.P, at);
            c.P.Cam.Yaw = 180.0f;
            c.P.Cam.Pitch = pitch;
            if (f % 225 == 100) c.Self.Still("slope_feet_" + std::to_string(f / 225), Describe(*a));
        }
    });
    // Shots: first person, the gun; the idler from each side, then the walkers mid-stride.
    struct ShotPlan {
        const char* Name;
        const char* Npc;
        float Side;      // degrees from the NPC's facing the shooter stands at (0 front, 90 its right)
        float Distance;
        bool Moving;     // wait until it walks
    };
    static const ShotPlan plans[] = {{"shot_idle_front", "Idler", 0.0f, 4.0f, false}, {"shot_idle_left", "Idler", -90.0f, 4.0f, false},
                                     {"shot_idle_back", "Idler", 180.0f, 4.0f, false}, {"shot_idle_right", "Idler", 90.0f, 4.0f, false},
                                     {"shot_walk_side", "Crosser", -90.0f, 5.0f, true}, {"shot_walk_front", "Crosser", 0.0f, 6.0f, true},
                                     {"shot_walk_back", "Patrol", 180.0f, 5.0f, true}};
    for (const ShotPlan& sp : plans) {
        // A walker is shot once it walks (the patrol's walk leg starts late in its segment): longer, so its react is seen out.
        seg(sp.Name, sp.Moving ? 420 : 300, true, [sp](Ctx& c, int f) {
            NoInput(c.P);
            Agent* a = Get(c.N, sp.Npc);
            if (!a) return;
            NpcShots& s = c.Self;
            if (f == 0) {
                s.ShowBody(true);
                c.P.View.SetThirdPerson(false);
                c.P.View.Snap();
                s.m_ShotTarget = -1;
                s.m_ShotFrame = -1;
                s.m_ShotTries = 0;
                s.m_HitAt = -1;
            }
            const bool moving = std::hypot(a->Mover.State.Velocity.x, a->Mover.State.Velocity.z) > 0.8f &&
                                a->Driver.CurrentPhase() == Npc::ScriptedNpcDriver::Phase::Moving && !a->Clip.Transition;
            // Stand at the side asked, once (a walker: once it walks, ahead of where it goes for a front shot).
            if (s.m_ShotTarget < 0 && (!sp.Moving || moving)) {
                const float yaw = a->Mover.State.FacingYaw;
                const glm::vec3 dir = Forward(yaw + sp.Side);
                glm::vec3 at = a->Mover.State.Feet + dir * sp.Distance;
                at.y = a->Mover.State.Feet.y + 0.05f;
                Teleport(c.P, at);
                c.P.View.Snap();
                s.m_ShotTarget = IndexOf(c.N, sp.Npc);
                s.m_ShotHitsBefore = a->Hits;
                s.m_ShotFrame = f;
            }
            if (s.m_ShotTarget < 0) return;
            AimAt(c.P, a->Mover.State.Feet + glm::vec3(0.0f, 1.3f, 0.0f));
            c.P.FacingYaw = c.P.Cam.Yaw;
            // Fire until it's hit (the gun may still be busy).
            if (a->Hits == s.m_ShotHitsBefore && f >= s.m_ShotFrame + 30 && (f - s.m_ShotFrame - 30) % 15 == 0 && s.m_ShotTries < 8 && c.Weapon) {
                c.Weapon->ScriptTrigger();
                ++s.m_ShotTries;
            }
            if (a->Hits > s.m_ShotHitsBefore && s.m_ShotHitsBefore >= 0) {
                s.m_Timed.push_back({f + 14, sp.Name, s.m_ShotTarget});
                s.m_HitAt = f;
                s.m_ShotHitsBefore = -1000; // once
            }
            if (s.m_HitAt >= 0 && f == s.m_HitAt + 14) {
                char r[256];
                std::snprintf(r, sizeof(r), "%s: hit from %.0f deg (0 front, + its right) while %s -> %s, %.2f s in", sp.Name,
                              a->LastHitDirection, a->Body.StateName(0).c_str(), a->Body.StateName(1).c_str(),
                              a->Body.Character() ? a->Body.Character()->Graph.StateTime(1) : 0.0f);
                s.m_Results.push_back(r);
                s.m_HitAt = -1;
            }
        });
    }
    // Walking into the player's path: the crosser meets the player standing on its line.
    seg("walks into the player", 900, true, [](Ctx& c, int f) {
        NoInput(c.P);
        if (f == 0) {
            c.Self.ShowBody(true);
            Teleport(c.P, glm::vec3(0.0f, 0.05f, -3.0f));
            c.P.View.SetThirdPerson(true);
            c.P.View.Config.BoomLength = c.P.View.Config.AimBoomLength = 6.0f;
            c.P.View.Config.ShoulderOffset = c.P.View.Config.AimShoulderOffset = 0.0f;
            c.P.Cam.Yaw = 90.0f; // from the south: the crosser's line across the view
            c.P.Cam.Pitch = -12.0f;
            c.P.View.Snap();
        }
        if (f == 300 || f == 450 || f == 600) c.Self.Still("blocked_" + std::to_string(f / 150 - 1), Get(c.N, "Crosser") ? Describe(*Get(c.N, "Crosser")) : "");
    });
    // Bumps: the player walks into the idler, from its front and from its left.
    for (int k = 0; k < 2; ++k) {
        seg(k == 0 ? "bump front" : "bump left", 360, true, [k](Ctx& c, int f) {
            NoInput(c.P);
            Agent* a = Get(c.N, "Idler");
            if (!a) return;
            NpcShots& s = c.Self;
            if (f == 0) {
                const float yaw = a->Mover.State.FacingYaw;
                const glm::vec3 from = Forward(yaw + (k == 0 ? 0.0f : -90.0f)); // its front / its left
                s.m_Spot = a->Mover.State.Feet + from * 2.6f + glm::vec3(0.0f, 0.05f, 0.0f);
                s.m_Yaw = Heading(-from) - 90.0f; // the camera from the side: its right is the way in
                Teleport(c.P, s.m_Spot);
                c.P.View.SetThirdPerson(true);
                c.P.View.Config.BoomLength = c.P.View.Config.AimBoomLength = 4.0f;
                c.P.View.Config.ShoulderOffset = c.P.View.Config.AimShoulderOffset = 0.0f;
                c.P.Cam.Yaw = s.m_Yaw;
                c.P.Cam.Pitch = -10.0f;
                c.P.FacingYaw = Heading(-from);
                c.P.View.Snap();
                s.m_ShotHitsBefore = a->Driver.CurrentAct();
            }
            c.P.Cam.Yaw = s.m_Yaw;
            if (f >= 30 && f < 140) {
                c.P.ScriptMove = glm::vec2(1.0f, 0.0f);
                c.P.ScriptWalk = false;
            }
            const std::string st = a->Body.StateName(0);
            if (st.rfind("Bump", 0) == 0 && s.m_ShotFrame != -7) {
                s.m_ShotFrame = -7;
                s.m_Timed.push_back({f + 20, std::string(k == 0 ? "bump_front" : "bump_left") + "_a", IndexOf(c.N, "Idler")});
                s.m_Timed.push_back({f + 50, std::string(k == 0 ? "bump_front" : "bump_left") + "_b", IndexOf(c.N, "Idler")});
                s.m_Results.push_back(std::string(k == 0 ? "bump from the front" : "bump from its left") + " -> " + st);
            }
            if (f == 359) s.m_ShotFrame = -1;
        });
    }
    // Perf: the scene's NPCs give way to crowds; 4 s each after a second to settle, no captures while timed.
    const int counts[] = {0, 1, 5, 10, 20};
    for (int n : counts) {
        seg(("perf " + std::to_string(n)).c_str(), 300, false, [n](Ctx& c, int f) {
            NoInput(c.P);
            NpcShots& s = c.Self;
            if (f == 0) {
                if (n == 0) s.ReportScripted();
                c.N.Clear(c.W);
                if (n > 0 && c.Assets) c.N.SpawnCrowd(c.W, *c.Assets, n, glm::vec3(-10.0f, 0.0f, -14.0f));
                s.ShowBody(false);
                s.Cameraman(c.P, glm::vec3(8.0f, 0.05f, -23.0f), 90.0f, -30.0f, 12.0f);
                s.m_FrameMsSum = s.m_NpcMsSum = s.m_FrameMsMax = 0.0;
                s.m_PerfFrames = 0;
            }
        });
    }
    // The last crowd on film (after the timing: a captured frame costs far more than the NPCs).
    seg("crowd", 240, true, [](Ctx& c, int) { NoInput(c.P); });
}

void NpcShots::BeforeFrame(World& world, AssetLibrary* assets, Player& p, PlayerBody* body, FirstPersonWeapon* weapon, Npc::NpcSystem* npcs) {
    if (!Enabled() || Done() || !npcs) return;
    m_World = &world;
    m_Player = &p;
    m_Body = body;
    m_Weapon = weapon;
    m_Npcs = npcs;
    Segment& s = m_Segs[(size_t)m_Seg];
    if (m_Frame == 0) {
        std::cout << "[NpcShots] segment " << s.Name << " at video frame " << m_VideoFrames << std::endl;
        for (const auto& a : npcs->Agents()) a->Body.ResetMeters();
    }
    Ctx c{world, assets, p, body, weapon, *npcs, *this};
    s.Drive(c, m_Frame);
}

void NpcShots::SegmentReport(const std::string& seg) {
    if (!m_Npcs) return;
    for (const auto& a : m_Npcs->Agents()) {
        const CharacterBody& b = a->Body;
        if (b.Slide[0].Frames == 0 && b.Slide[1].Frames == 0) continue;
        char line[512];
        std::snprintf(line, sizeof(line),
                      "[NpcShots] slide %-22s %-14s flat %5.2f cm/s mean %5.1f max (%4d foot-frames, as animated %5.2f) | slope %5.2f mean %5.1f max (%4d, as animated %5.2f)",
                      seg.c_str(), a->S.Name.c_str(), b.Slide[0].Mean(), b.Slide[0].Max, b.Slide[0].Frames, b.RawSlide[0].Mean(),
                      b.Slide[1].Mean(), b.Slide[1].Max, b.Slide[1].Frames, b.RawSlide[1].Mean());
        std::cout << line << std::endl;
    }
}

void NpcShots::ReportScripted() {
    if (!m_Npcs) return;
    for (const auto& a : m_Npcs->Agents()) {
        for (const auto& arr : a->Driver.Arrivals())
            std::printf("[NpcShots] arrival %-14s waypoint %d after a %s: %.3f m from the point\n", a->S.Name.c_str(), arr.Waypoint,
                        Npc::GaitName(arr.LegGait), arr.Error);
        if (!a->Driver.IdlePicks().empty()) {
            std::printf("[NpcShots] idle picks %-14s", a->S.Name.c_str());
            for (int k : a->Driver.IdlePicks())
                for (const Npc::Act& act : m_Npcs->Acts().Fidgets)
                    if (act.Id == k) std::printf(" %s", act.Name.c_str());
            std::printf("\n");
        }
    }
    std::fflush(stdout);
}

void NpcShots::AfterFrame(Player& p, PlayerBody* body, Npc::NpcSystem* npcs, const Capture& capture) {
    (void)body;
    if (!Enabled() || Done() || !npcs) return;
    Segment& s = m_Segs[(size_t)m_Seg];
    const bool perf = s.Name.rfind("perf", 0) == 0;
    const bool abuse = s.Name.rfind("abuse", 0) == 0;
    if (abuse) AbuseCheck(*npcs, s.Name);
    // Frame time (wall clock between frames), for the perf table.
    const auto now = std::chrono::steady_clock::now();
    if (perf && m_HaveLast && m_Frame >= 60) {
        const double ms = std::chrono::duration<double, std::milli>(now - m_LastFrame).count();
        m_FrameMsSum += ms;
        m_FrameMsMax = std::max(m_FrameMsMax, ms);
        m_NpcMsSum += npcs->LastUpdateMs;
        ++m_PerfFrames;
    }
    m_LastFrame = now;
    m_HaveLast = true;

    // Each NPC's start, pivot and stop clips as they begin: a still a fifth of a second in (once per NPC and clip).
    if (m_PrevTransition.size() != npcs->Agents().size()) m_PrevTransition.assign(npcs->Agents().size(), 0);
    if (!perf)
        for (size_t i = 0; i < npcs->Agents().size(); ++i) {
            const Agent& a = *npcs->Agents()[i];
            const Anim::AnimCharacter* ch = a.Body.Character();
            const int on = ch && ch->Graph.PlayingTransitionClip(0) ? 1 : 0;
            const bool filmed = (s.Name == "patrol" && a.S.Name == "Patrol") || (s.Name == "conversation" && a.S.Name == "Talker B") ||
                                (s.Name == "slope" && a.S.Name == "Slope Walker");
            if (on && !m_PrevTransition[i] && filmed) {
                const std::string clip = a.Body.Rig() ? a.Body.Rig()->IdOf(ch->Graph.TransitionClip(0)) : "?";
                const std::string key = a.S.Name + "/" + clip;
                if (std::find(m_SeenClips.begin(), m_SeenClips.end(), key) == m_SeenClips.end()) {
                    m_SeenClips.push_back(key);
                    m_Timed.push_back({m_Frame + 12, s.Name + "_" + clip, (int)i});
                }
            }
            m_PrevTransition[i] = on;
        }
    for (auto it = m_Timed.begin(); it != m_Timed.end();) {
        if (it->AtFrame == m_Frame) {
            const std::string info = it->Npc >= 0 && it->Npc < (int)npcs->Agents().size() ? Describe(*npcs->Agents()[(size_t)it->Npc]) : "";
            Still(it->Name, info);
            it = m_Timed.erase(it);
        } else {
            ++it;
        }
    }
    for (const auto& [name, info] : m_PendingStills) {
        const bool ok = capture(m_Dir, name);
        std::cout << "[NpcShots] " << name << (ok ? "" : " FAILED to capture") << (info.empty() ? "" : ": ") << info << std::endl;
        if (!ok) ++m_Failures;
    }
    m_PendingStills.clear();

    if (s.Video && (m_TotalFrames % 2) == 0) {
        char name[64];
        std::snprintf(name, sizeof(name), "frame_%05d", m_VideoFrames);
        if (!capture(m_Dir + "/video", name)) ++m_Failures;
        ++m_VideoFrames;
    }
    for (const auto& ap : npcs->Agents()) {
        const Agent& a = *ap;
        char line[512];
        std::snprintf(line, sizeof(line), "%d,%s,%s,%s,%s,%d,%s,%d,%.2f,%.1f,%.3f,%.3f,%.3f,%.1f,%.1f,%.1f,%.1f,%d,%d,%d", m_TotalFrames, s.Name.c_str(),
                      a.S.Name.c_str(), a.Body.StateName(0).c_str(), a.Body.LeadClipName(0).c_str(), a.Clip.Transition ? 1 : 0,
                      a.Body.StateName(1).c_str(), a.Mover.State.Grounded ? 1 : 0, std::hypot(a.Mover.State.Velocity.x, a.Mover.State.Velocity.z),
                      a.Mover.State.FacingYaw, a.Mover.State.Feet.x, a.Mover.State.Feet.y, a.Mover.State.Feet.z, a.Body.LastSlide(0),
                      a.Body.LastSlide(1), a.Body.LastRawSlide(0), a.Body.LastRawSlide(1), a.Body.FootLocked(0) ? 1 : 0,
                      a.Body.FootLocked(1) ? 1 : 0, a.Driver.CurrentAct());
        m_Log.push_back(line);
    }
    ++m_TotalFrames;

    if (++m_Frame >= s.Frames) {
        if (perf) {
            char row[256];
            std::snprintf(row, sizeof(row), "| %2d | %6.3f | %6.3f | %6.2f | %6.2f |", (int)npcs->Agents().size(),
                          m_PerfFrames ? m_NpcMsSum / m_PerfFrames : 0.0, m_PerfFrames && npcs->Agents().size() ? m_NpcMsSum / m_PerfFrames / npcs->Agents().size() : 0.0,
                          m_PerfFrames ? m_FrameMsSum / m_PerfFrames : 0.0, m_FrameMsMax);
            m_PerfRows.push_back(row);
            std::cout << "[NpcShots] perf " << row << std::endl;
        } else if (abuse) {
            AbuseReport(s.Name);
        } else {
            SegmentReport(s.Name);
        }
        {
            // Appended a segment at a time, so a run cut short still leaves what it measured.
            std::ofstream csv(std::filesystem::u8path(m_Dir + "/npc_frames.csv"), std::ios::app);
            for (const std::string& l : m_Log) csv << l << "\n";
            m_Log.clear();
        }
        std::fflush(stdout);
        m_Frame = 0;
        ++m_Seg;
        if (Done()) {
            p.ScriptedMove = false;
            ShowBody(true);
            std::cout << "[NpcShots] ==== results ====" << std::endl;
            for (const std::string& r : m_Results) std::cout << "[NpcShots] " << r << std::endl;
            std::cout << "[NpcShots] perf: | NPCs | NPC update ms | per NPC ms | frame ms | worst frame ms |" << std::endl;
            for (const std::string& r : m_PerfRows) std::cout << "[NpcShots] perf: " << r << std::endl;
            std::cout << "[NpcShots] done: " << m_VideoFrames << " video frames" << std::endl;
        }
    }
}
