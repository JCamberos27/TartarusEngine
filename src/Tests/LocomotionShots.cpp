#include "Tests/LocomotionShots.h"

#include "Env.h"
#include "Game/Weapons/FirstPersonWeapon.h"
#include "Game/Weapons/ThirdPersonWeapon.h"

#include "ComponentsRender.h"
#include "Log.h"
#include "PhysicsTypes.h"
#include "PhysicsWorld.h"
#include "Player.h"
#include "PlayerBody.h"
#include "World.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <vector>

namespace {
// The third-person boom for these shots (aiming too): further back than play's over-the-shoulder view, so the whole body
// is in frame.
void WideBoom(Player& p, float back, float pitch) {
    p.View.Config.BoomLength = p.View.Config.AimBoomLength = back;
    p.View.Config.ShoulderOffset = p.View.Config.AimShoulderOffset = 0.35f;
    p.View.Config.ShoulderHeight = p.View.Config.AimShoulderHeight = 0.0f;
    p.Cam.Pitch = pitch;
}

void Input(Player& p, glm::vec2 move, bool walk = false, bool sprint = false, bool crouch = false, bool jump = false, bool aim = false) {
    p.ScriptedMove = true;
    p.ScriptMove = move;
    p.ScriptWalk = walk;
    p.ScriptSprint = sprint;
    p.ScriptCrouch = crouch;
    p.ScriptJump = jump;
    p.ScriptAim = aim;
    p.ScriptToggleView = p.ScriptSwapShoulder = false;
}
} // namespace

LocomotionShots::LocomotionShots(std::string dir, bool rifle, bool shotgun)
    : m_Dir(std::move(dir)), m_Rifle(rifle || shotgun) {
    m_CloseUps = m_Rifle && Env::Flag(Env::Var::GripCloseups);
    if (shotgun) BuildShotgun();
    else if (m_Rifle) BuildRifle();
    else Build();
}

int LocomotionShots::FramesNeeded() const {
    int n = 0;
    for (const Segment& s : m_Segs) n += s.Frames;
    return n + 60;
}

void LocomotionShots::Reset() {
    m_Seg = m_Frame = m_Failures = m_VideoFrames = m_TotalFrames = 0;
    m_WasAirborne = false;
    m_SinceLanding = -1;
    m_LandingShot = false;
    m_HaveHome = false;
    m_Fill = entt::null;
    m_Log.clear();
    m_AllLog.clear();
    m_RifleLog.clear();
}

void LocomotionShots::PlaceFill(World& world, const Player& p) {
    if (m_Fill == entt::null || !world.Registry.valid(m_Fill)) {
        m_Fill = world.CreateEmptyEntity(p.Cam.Position, glm::vec3(0.0f), glm::vec3(1.0f), "Capture fill light");
        LightComponent& l = world.Registry.emplace<LightComponent>(m_Fill);
        l.Kind = LightComponent::Type::Point;
        l.Color = glm::vec3(0.85f, 0.9f, 1.0f);
        l.Intensity = 6.0f;
        l.Range = 9.0f;
        l.VolumetricIntensity = 0.0f;
    }
    // Beside and above the camera, a little toward the body.
    const float yaw = glm::radians(p.Cam.Yaw);
    const glm::vec3 fwd(std::cos(yaw), 0.0f, std::sin(yaw)), right(-std::sin(yaw), 0.0f, std::cos(yaw));
    const glm::vec3 at = p.Cam.Position + glm::vec3(0.0f, 1.2f, 0.0f) + fwd * 0.8f - right * 1.0f;
    world.SetWorldPose(m_Fill, at, glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
}

void LocomotionShots::ShortGrass(bool shorten) {
    if (!m_World) return;
    auto view = m_World->Registry.view<GrassAreaComponent>();
    if (shorten) {
        m_GrassHeights.clear();
        for (entt::entity e : view) {
            GrassAreaComponent& g = view.get<GrassAreaComponent>(e);
            m_GrassHeights.push_back({e, g.Height});
            g.Height *= 0.15f;
        }
    } else {
        for (const auto& [e, h] : m_GrassHeights)
            if (m_World->Registry.valid(e))
                if (auto* g = m_World->Registry.try_get<GrassAreaComponent>(e)) g->Height = h;
        m_GrassHeights.clear();
    }
}

void LocomotionShots::Build() {
    const glm::vec2 right(1.0f, 0.0f), left(-1.0f, 0.0f), none(0.0f);
    auto seg = [&](const char* name, int frames, bool video, std::function<void(Player&, PlayerBody*, int)> drive,
                   std::vector<Shot> shots = {}) { m_Segs.push_back({name, frames, video, std::move(drive), std::move(shots)}); };
    // The video run (the run goes to the camera's right: a side view).
    seg("idle", 60, true, [=](Player& p, PlayerBody* b, int f) {
        if (f == 0) {
            p.JumpEnabled = true;
            p.View.SetThirdPerson(true);
            p.View.SetShoulder(1.0f);
            WideBoom(p, 3.4f, -10.0f);
            FindRunway(p);
            if (b)
                for (const PlayerBody::TravelCheck& t : b->TravelChecks())
                    std::printf("[LocoShots] travel %s: placed at %.0f, its feet say %.0f (%.2f m/s)%s\n", t.Clip.c_str(), t.Labelled,
                                t.Measured, t.Speed, t.Ok ? "" : "  MISMATCH");
            p.View.Snap();
            if (b) b->ResetMeters();
        }
        Input(p, none);
    }, {{50, "tp_idle"}});
    seg("jog start", 180, true, [=](Player& p, PlayerBody*, int) { Input(p, right); }, {{14, "tp_start"}, {150, "tp_jog"}});
    seg("run", 180, true, [=](Player& p, PlayerBody*, int) { Input(p, right, false, true); }, {{150, "tp_run"}});
    seg("180 pivot", 150, true, [=](Player& p, PlayerBody*, int) { Input(p, left, false, true); }, {{22, "tp_pivot180"}, {40, "tp_pivot180_late"}});
    seg("stop", 120, true, [=](Player& p, PlayerBody*, int) { Input(p, none); }, {{20, "tp_stop"}});
    seg("walk", 210, true, [=](Player& p, PlayerBody*, int) { Input(p, right, true); }, {{190, "tp_walk"}}); // a turning start's 2.3 s, then the loop
    seg("crouch walk", 200, true, [=](Player& p, PlayerBody*, int f) { Input(p, f < 40 ? none : right, false, false, true); },
        {{30, "tp_crouch"}, {170, "tp_crouch_walk"}});
    seg("stand", 60, true, [=](Player& p, PlayerBody*, int) { Input(p, none); });
    seg("jump", 150, true, [=](Player& p, PlayerBody*, int f) { Input(p, left, false, false, false, f == 70); }, {{92, "tp_jump_air"}});
    seg("settle", 60, true, [=](Player& p, PlayerBody*, int) { Input(p, none); });
    // Stills.
    seg("turn in place", 150, false, [=](Player& p, PlayerBody*, int f) {
        if (f == 0) {
            GoHome(p);
            WideBoom(p, 3.0f, -12.0f);
            p.View.Snap();
        }
        // Aiming holds a still body's facing; the view swings 110 degrees right past it, the body turns in place after.
        if (f >= 20 && f < 40) p.Cam.Yaw += 110.0f / 20.0f;
        Input(p, none, false, false, false, false, true);
    }, {{60, "tp_turn_in_place"}, {90, "tp_turn_in_place_late"}});
    seg("slope", 240, false, [=](Player& p, PlayerBody* b, int f) {
        if (f == 0) {
            if (!PlaceOnSlope(p)) {
                Log::Error("[LocoShots] no slope near the spawn");
                ++m_Failures;
            }
            // Close, looking down from the side, the view's pivot at the hips (not the head) so the feet are in frame.
            WideBoom(p, 2.0f, -28.0f);
            p.View.Config.ShoulderHeight = p.View.Config.AimShoulderHeight = -0.85f;
            p.View.Snap();
            if (b) b->ResetMeters();
        }
        // The feet are the subject: the grass is cut short for this shot (put back after).
        if (f == 0) ShortGrass(true);
        if (f == 239) ShortGrass(false);
        // Stand on it, then walk across it and back.
        Input(p, f < 60 ? none : (f < 150 ? right : left), true);
    }, {{55, "tp_slope_feet"}, {120, "tp_slope_walk"}});
    seg("first person", 150, false, [=](Player& p, PlayerBody*, int f) {
        if (f == 0) {
            GoHome(p);
            p.View.SetThirdPerson(false);
            p.View.Snap();
            p.Cam.Pitch = -80.0f; // looking down at the feet
            ShortGrass(true);     // the legs are the subject (put back after)
        }
        if (f == 149) ShortGrass(false);
        Input(p, f < 70 ? none : glm::vec2(0.0f, 1.0f), true);
    }, {{60, "fp_legs"}, {130, "fp_legs_walk"}});
    // Responsiveness: from each change of the keys, how long until the player actually goes that way (90% of the
    // asked speed along it) and, third person relaxed, until the body faces it (within 20 degrees). Logged as
    // "[LocoShots] response ..." lines; no stills. Holstered (the unarmed set), the gun drawn (relaxed), first person.
    auto response = [this, &seg](const char* name, int mode) { // 0 holstered, 1 drawn, 2 first person (drawn)
        struct Step { int At; glm::vec2 Dir; bool Walk, Sprint; const char* What; };
        static const Step kSteps[] = {
            {40, {1.0f, 0.0f}, true, false, "walk: start to the side"},
            {130, {-1.0f, 0.0f}, true, false, "walk: reverse (D -> A)"},
            {220, {0.0f, 0.0f}, true, false, nullptr},
            {270, {1.0f, 0.0f}, false, true, "sprint: start to the side"},
            {360, {-1.0f, 0.0f}, false, true, "sprint: reverse (D -> A)"},
            {450, {0.0f, 0.0f}, false, false, nullptr},
            {500, {0.0f, 1.0f}, true, false, "walk: start forward"},
            {580, {1.0f, 0.0f}, true, false, "walk: forward -> right"},
            {660, {0.0f, 1.0f}, false, true, "sprint: right -> forward"},
            {740, {1.0f, 0.0f}, false, true, "sprint: forward -> right"},
            {820, {0.0f, 0.0f}, false, false, nullptr},
        };
        seg(name, 870, false, [this, name, mode](Player& p, PlayerBody* b, int f) {
            static int step = -1, since = 0, moved = -1, faced = -1;
            if (f == 0) {
                GoHome(p);
                p.View.SetThirdPerson(mode != 2);
                p.Cam.Pitch = mode == 2 ? -10.0f : p.Cam.Pitch;
                p.View.Snap();
                step = -1;
                if (m_Weapon) {
                    WeaponController& c = m_Weapon->Controller();
                    if (mode == 0 && !c.Holstered()) c.SetHolstered();
                    if (mode != 0 && c.Holstered()) c.TryStart("draw");
                }
            }
            const auto report = [&] {
                if (step < 0 || !kSteps[step].What) return;
                std::printf("[LocoShots] response %s, %s: moving %s, facing %s\n", name, kSteps[step].What,
                            moved >= 0 ? (std::to_string(moved * 1000 / 60) + " ms").c_str() : "NOT in time",
                            mode == 2 ? "-" : faced >= 0 ? (std::to_string(faced * 1000 / 60) + " ms").c_str() : "NOT in time");
            };
            for (int k = 0; k < (int)(sizeof(kSteps) / sizeof(kSteps[0])); ++k)
                if (kSteps[k].At == f) {
                    report();
                    step = k;
                    since = 0;
                    moved = faced = -1;
                }
            if (f == 869) report();
            const Step* cur = step >= 0 ? &kSteps[step] : nullptr;
            Input(p, cur ? cur->Dir : glm::vec2(0.0f), cur && cur->Walk, cur && cur->Sprint);
            if (cur && cur->What) {
                const float yaw = glm::radians(p.Cam.Yaw);
                const glm::vec3 fwd(std::cos(yaw), 0.0f, std::sin(yaw)), right(-std::sin(yaw), 0.0f, std::cos(yaw));
                const glm::vec3 want = glm::normalize(right * cur->Dir.x + fwd * cur->Dir.y);
                const float along = glm::dot(glm::vec3(p.Velocity.x, 0.0f, p.Velocity.z), want);
                if (moved < 0 && since > 0 && p.WishSpeed > 0.1f && along >= 0.9f * p.WishSpeed) moved = since;
                const float face = glm::degrees(std::atan2(want.z, want.x));
                float err = face - p.FacingYaw;
                err -= 360.0f * std::floor((err + 180.0f) / 360.0f);
                if (faced < 0 && since > 0 && std::fabs(err) < 20.0f) faced = since;
                (void)b;
            }
            ++since;
        }, mode == 0 ? std::vector<Shot>{{46, "resp_start_a"}, {52, "resp_start_b"}, {58, "resp_start_c"}, {64, "resp_start_d"},
                                        {136, "resp_rev_a"}, {142, "resp_rev_b"}, {148, "resp_rev_c"}, {154, "resp_rev_d"}}
                     : std::vector<Shot>{});
    };
    response("response holstered", 0);
    response("response drawn", 1);
    response("response first person", 2);
}

namespace {
// The ground under (x, z), from above: false when there's none within 30 m.
bool GroundAt(float x, float z, float aboveY, glm::vec3& point, glm::vec3& normal) {
    QueryFilter f;
    f.HitTriggers = 0;
    const glm::vec3 from(x, aboveY + 10.0f, z), down(0.0f, -1.0f, 0.0f);
    RaycastHit hit;
    if (!PhysicsWorld::RaycastFiltered(&from.x, &down.x, 30.0f, f, hit) || !hit.Hit) return false;
    point = glm::vec3(hit.Point[0], hit.Point[1], hit.Point[2]);
    normal = glm::normalize(glm::vec3(hit.Normal[0], hit.Normal[1], hit.Normal[2]));
    return true;
}

// How far a sphere gets from `from` along `dir` (up to `reach`).
float Clearance(const glm::vec3& from, const glm::vec3& dir, float radius, float reach) {
    QueryFilter f;
    f.HitTriggers = 0;
    RaycastHit hit;
    if (PhysicsWorld::SphereCast(&from.x, radius, &dir.x, reach, f, hit) && hit.Hit) return hit.Distance;
    return reach;
}
} // namespace

bool LocomotionShots::FindRunway(Player& p) {
    if (!PhysicsWorld::IsActive() || !PhysicsWorld::HasCharacter()) return false;
    // The route goes ~32 m to the camera's right and comes back; the camera rides ~3.4 m to the side of the body. A
    // start (the spawn, then rings around it) and a heading where the whole band between the body's path and the
    // camera's (and a little either side) is clear and the ground stays even: the first that passes, nearest the spawn,
    // or failing that the clearest found.
    const float reach = 36.0f;
    const float lateral[] = {-1.0f, 0.0f, 1.2f, 2.4f, 3.4f, 4.4f}; // toward the camera (heading + 90)
    const float heights[] = {0.5f, 1.4f, 2.4f};
    float bestScore = -1.0f, bestHeading = 0.0f;
    glm::vec3 bestStart(0.0f);
    for (int ring = 0; ring <= 6 && bestScore < reach; ++ring) {
        const int around = ring == 0 ? 1 : 16;
        for (int k = 0; k < around && bestScore < reach; ++k) {
            const float a = glm::radians(360.0f * k / around);
            glm::vec3 start, n;
            if (!GroundAt(p.Feet.x + std::cos(a) * 8.0f * ring, p.Feet.z + std::sin(a) * 8.0f * ring, p.Feet.y + 20.0f, start, n)) continue;
            if (n.y < std::cos(glm::radians(6.0f))) continue;
            for (int h = 0; h < 36 && bestScore < reach; ++h) {
                const float hd = glm::radians(10.0f * h);
                const glm::vec3 dir(std::cos(hd), 0.0f, std::sin(hd));
                const glm::vec3 camSide(-dir.z, 0.0f, dir.x); // the camera's back: heading + 90
                // Even ground first (cheap): no step over 0.5 m between samples 2 m apart, within 2.5 m of the start.
                bool even = true;
                glm::vec3 prev = start;
                for (int s = 1; even && s <= (int)(reach / 2.0f); ++s) {
                    glm::vec3 q, qn;
                    const glm::vec3 at = start + dir * (2.0f * s);
                    if (!GroundAt(at.x, at.z, start.y + 3.0f, q, qn) || std::fabs(q.y - prev.y) > 0.5f || std::fabs(q.y - start.y) > 2.5f)
                        even = false;
                    prev = q;
                }
                if (!even) continue;
                // The band: the start must be clear out to the camera's side, then every line clear along the way.
                float score = Clearance(start + glm::vec3(0, 1.5f, 0), camSide, 0.35f, 4.4f) >= 4.4f ? reach : 0.0f;
                score = std::min(score, Clearance(start + glm::vec3(0, 0.6f, 0), -dir, 0.4f, 4.0f) >= 4.0f ? reach : 0.0f);
                for (float l : lateral)
                    for (float y : heights) {
                        if (score <= bestScore) break;
                        score = std::min(score, Clearance(start + camSide * l + glm::vec3(0, y, 0), dir, 0.4f, reach));
                    }
                if (score > bestScore) {
                    bestScore = score;
                    bestHeading = 10.0f * h;
                    bestStart = start;
                }
            }
        }
    }
    if (bestScore <= 0.0f) {
        std::cout << "[LocoShots] no clear runway near the spawn; running from where the player stands" << std::endl;
        return false;
    }
    m_Home = bestStart + glm::vec3(0.0f, 0.05f, 0.0f);
    m_Heading = bestHeading - 90.0f; // the camera's right is the run's way: yaw = heading - 90
    std::cout << "[LocoShots] the run starts at (" << m_Home.x << ", " << m_Home.y << ", " << m_Home.z << ") heading "
              << bestHeading << " degrees, " << bestScore << " m clear" << std::endl;
    m_HaveHome = true;
    GoHome(p);
    return true;
}

void LocomotionShots::GoHome(Player& p) {
    if (!m_HaveHome) return;
    PhysicsWorld::SetCharacterFootPosition(&m_Home.x);
    p.Feet = m_Home;
    p.Pivot = m_Home + glm::vec3(0.0f, p.EyeHeight, 0.0f);
    p.Velocity = glm::vec3(0.0f);
    p.Cam.Yaw = m_Heading;
    p.FacingYaw = m_Heading;
}

bool LocomotionShots::PlaceOnSlope(Player& p) {
    if (!PhysicsWorld::IsActive() || !PhysicsWorld::HasCharacter()) return false;
    QueryFilter f;
    f.HitTriggers = 0;
    const glm::vec3 down(0.0f, -1.0f, 0.0f);
    float best = 0.0f;
    glm::vec3 bestPoint(0.0f), bestNormal(0.0f, 1.0f, 0.0f);
    for (int r = 3; r <= 30; r += 3)
        for (int k = 0; k < 36; ++k) {
            const float a = glm::radians(10.0f * k);
            const glm::vec3 from = p.Feet + glm::vec3(std::cos(a) * r, 8.0f, std::sin(a) * r);
            RaycastHit hit;
            if (!PhysicsWorld::RaycastFiltered(&from.x, &down.x, 20.0f, f, hit) || !hit.Hit) continue;
            const glm::vec3 n = glm::normalize(glm::vec3(hit.Normal[0], hit.Normal[1], hit.Normal[2]));
            const float deg = glm::degrees(std::acos(glm::clamp(n.y, -1.0f, 1.0f)));
            // Steep but walkable, and the same slope a step either side (not a rock's edge).
            if (deg < 10.0f || deg > 26.0f || deg <= best) continue;
            bool even = true;
            for (int s = -1; s <= 1 && even; s += 2) {
                const glm::vec3 side = from + glm::vec3(-std::sin(a), 0.0f, std::cos(a)) * (0.6f * s);
                RaycastHit h2;
                if (!PhysicsWorld::RaycastFiltered(&side.x, &down.x, 20.0f, f, h2) || !h2.Hit || h2.Normal[1] < std::cos(glm::radians(deg + 6.0f)))
                    even = false;
            }
            if (!even) continue;
            best = deg;
            bestPoint = glm::vec3(hit.Point[0], hit.Point[1], hit.Point[2]);
            bestNormal = n;
        }
    if (best <= 0.0f) return false;
    // Across the slope (the move goes to the camera's right): the camera looks up or down the fall line.
    const glm::vec2 fall = glm::normalize(glm::vec2(bestNormal.x, bestNormal.z));
    const glm::vec3 feet = bestPoint + glm::vec3(0.0f, 0.05f, 0.0f);
    PhysicsWorld::SetCharacterFootPosition(&feet.x);
    p.Feet = feet;
    p.Pivot = feet + glm::vec3(0.0f, p.EyeHeight, 0.0f);
    p.Velocity = glm::vec3(0.0f);
    p.Cam.Yaw = glm::degrees(std::atan2(-fall.y, -fall.x)); // looking up the slope
    p.FacingYaw = p.Cam.Yaw + 90.0f;
    std::cout << "[LocoShots] slope " << best << " degrees at (" << feet.x << ", " << feet.y << ", " << feet.z << ")" << std::endl;
    return true;
}

void LocomotionShots::BeforeFrame(World& world, Player& p, PlayerBody* body, FirstPersonWeapon* weapon) {
    if (!Enabled() || Done()) return;
    m_Weapon = weapon;
    Segment& s = m_Segs[(size_t)m_Seg];
    if (m_Frame == 0) std::cout << "[LocoShots] segment " << s.Name << " at video frame " << m_VideoFrames << std::endl;
    m_World = &world;
    // The camera's lag and auto-follow only in the segment that films them: everywhere else the camera holds where the
    // segment puts it (the runs go straight across the view, the meters compare run to run).
    {
        const bool follow = s.Name == "follow camera";
        const PlayerCameraSettings d;
        p.View.Config.AutoFollow = follow && d.AutoFollow;
        p.View.Config.FollowMaxLag = follow ? d.FollowMaxLag : 0.0f;
    }
    // The last frame was filmed from outside (Spectate): the player's own camera back before the segment drives, or a
    // yaw or pitch it sets would land on the filming camera and the frame's restore would throw it away.
    if (p.SpectateSwapped) {
        p.Cam = p.SpectateSaved;
        p.SpectateSwapped = false;
    }
    s.Drive(p, body, m_Frame);
    PlaceFill(world, p);
    // The close-ups: the four frames after a still, looking at the gun's root from its right, its left, in front and
    // from below (the fingers under the grip and the pump).
    p.Spectate = p.SpectateAtPoint = false;
    if (const int k = m_CloseUps && body && body->Gun().InHand() ? CloseUp(s, nullptr) : 0) {
        static const glm::vec3 kViews[4] = {{0.75f, 0.12f, 0.2f}, {-0.75f, 0.12f, 0.2f}, {0.2f, 0.3f, 0.75f}, {0.3f, -0.6f, 0.35f}};
        p.Spectate = p.SpectateAtPoint = true;
        p.SpectatePoint = glm::vec3(body->Gun().GunWorld()[3]);
        p.SpectateOffset = kViews[k - 1];
    }
    // A still named *_side is filmed from the body's right, level with the chest, a little in front (a profile).
    for (const Shot& shot : s.Shots)
        if (shot.Frame == m_Frame && shot.Name.size() > 5 && shot.Name.compare(shot.Name.size() - 5, 5, "_side") == 0) {
            p.Spectate = true;
            p.SpectateAtPoint = false;
            p.SpectateOffset = glm::vec3(2.4f, -0.25f, 0.6f);
        }
    // *_cs / *_q34: close on the chest (the whole body in frame), from the body's right in profile or its front right
    // three-quarters on.
    for (const Shot& shot : s.Shots)
        if (shot.Frame == m_Frame) {
            const auto ends = [&](const char* t) {
                const size_t n = std::strlen(t);
                return shot.Name.size() > n && shot.Name.compare(shot.Name.size() - n, n, t) == 0;
            };
            if (!ends("_cs") && !ends("_q34")) continue;
            p.Spectate = p.SpectateAtPoint = true;
            p.SpectatePoint = p.Feet + glm::vec3(0.0f, 0.95f, 0.0f);
            p.SpectateOffset = ends("_cs") ? glm::vec3(2.9f, 0.1f, 0.3f) : glm::vec3(2.05f, 0.15f, 2.05f);
        }
    // *_feetR / *_feetL: the feet close, from the body's right or left, just over the floor (heel and toes in profile).
    for (const Shot& shot : s.Shots)
        if (shot.Frame == m_Frame && shot.Name.size() > 6) {
            const std::string tail = shot.Name.substr(shot.Name.size() - 6);
            if (tail != "_feetR" && tail != "_feetL") continue;
            p.Spectate = p.SpectateAtPoint = true;
            p.SpectatePoint = p.Feet + glm::vec3(0.0f, 0.06f, 0.0f);
            p.SpectateOffset = glm::vec3(tail == "_feetR" ? 0.9f : -0.9f, 0.08f, 0.15f);
        }
    // TARTARUS_SHOTS_VIDEO_CAM: a fixed camera on the body for the video frames (the follow camera sees the back).
    static const std::string videoCam = Env::Str(Env::Var::ShotsVideoCam);
    if (!p.Spectate && !videoCam.empty()) {
        glm::vec3 o(1.4f, 0.0f, 1.4f);
        char* at = const_cast<char*>(videoCam.c_str());
        for (int k = 0; k < 3; ++k) o[k] = std::strtof(at, &at);
        // an optional fourth number, 1: the camera comes down with the body as it crouches (by the pelvis's drop below
        // its standing height), so a crouched segment stays framed; standing, the frame is the same as without it
        const bool followCrouch = std::strtof(at, &at) > 0.5f;
        float drop = 0.0f;
        if (followCrouch && body && body->Character()) {
            const int pelvis = body->BoneIndex("pelvis");
            const Anim::AnimCharacter* ch = body->Character();
            if (pelvis >= 0 && (size_t)pelvis < ch->Globals().size())
                drop = std::max(0.0f, 0.88f - (glm::vec3(body->ModelToWorld() * ch->Globals()[(size_t)pelvis][3]).y - p.Feet.y));
        }
        p.Spectate = p.SpectateAtPoint = true;
        p.SpectatePoint = p.Feet + glm::vec3(0.0f, 1.3f - drop, 0.0f); // the chest
        p.SpectateOffset = o;
    }
}

int LocomotionShots::CloseUp(const Segment& s, std::string* name) const {
    static const char* kNames[4] = {"_close_right", "_close_left", "_close_front", "_close_below"};
    // A still's four close-ups take the frames just after it. One that would land on another still's frame (stills four
    // frames apart, like the hip fire's before and kick) or on a frame an earlier close-up took goes to the free frame
    // just before its still instead, so every still keeps its own frame and all four of its views.
    const auto isShot = [&](int f) {
        for (const Shot& shot : s.Shots)
            if (shot.Frame == f) return true;
        return false;
    };
    std::vector<int> taken;
    const auto isTaken = [&](int f) { return std::find(taken.begin(), taken.end(), f) != taken.end(); };
    for (const Shot& shot : s.Shots)
        for (int k = 1; k <= 4; ++k) {
            int f = shot.Frame + k;
            if (isShot(f) || isTaken(f))
                for (f = shot.Frame - 1; f >= 0 && (isShot(f) || isTaken(f));) --f;
            if (f < 0 || f >= s.Frames) continue;
            taken.push_back(f);
            if (f == m_Frame) {
                if (name) *name = shot.Name + kNames[k - 1];
                return k;
            }
        }
    return 0;
}

void LocomotionShots::Still(Player& p, PlayerBody* body, const Capture& capture, const std::string& name) {
    const bool ok = capture(m_Dir, name);
    char info[512];
    std::snprintf(info, sizeof(info), "state=%s clip=%s speed=%.2f facing=%.1f grounded=%d crouched=%d hideUpper=%d",
                  body ? body->StateName().c_str() : "-", body ? body->LeadClipName().c_str() : "-",
                  std::hypot(p.Velocity.x, p.Velocity.z), p.FacingYaw, (int)p.Grounded, (int)p.Crouched,
                  (int)p.HideThirdPersonHeadFromCamera());
    std::cout << "[LocoShots] " << name << (ok ? "" : " FAILED to capture") << ": " << info << std::endl;
    if (!ok) ++m_Failures;
}

void LocomotionShots::AfterFrame(Player& p, PlayerBody* body, const Capture& capture) {
    if (!Enabled() || Done()) return;
    Segment& s = m_Segs[(size_t)m_Seg];
    if (s.Video && (m_TotalFrames % 2) == 0) {
        char name[64];
        std::snprintf(name, sizeof(name), "frame_%05d", m_VideoFrames);
        if (!capture(m_Dir + "/video", name)) ++m_Failures;
        char line[512];
        std::snprintf(line, sizeof(line), "%d,%.3f,%s,%s,%s,%.2f,%.1f,%d,%d,%.2f,%.2f,%.1f,%.1f,%d", m_VideoFrames, m_VideoFrames / 30.0,
                      s.Name.c_str(), body ? body->StateName().c_str() : "-", body ? body->LeadClipName().c_str() : "-",
                      std::hypot(p.Velocity.x, p.Velocity.z), p.FacingYaw, (int)p.Grounded, body ? body->FootstepCount : 0,
                      p.Velocity.y, p.Feet.y, body ? body->LastSlide(0) : -1.0f, body ? body->LastSlide(1) : -1.0f,
                      (int)p.HideThirdPersonHeadFromCamera());
        m_Log.push_back(line);
        ++m_VideoFrames;
    }
    {
        char line[512];
        std::snprintf(line, sizeof(line), "%d,%s,%d,%s,%s,%.2f,%.1f,%d,%.2f,%.1f,%.1f,%.1f,%.1f,%.1f,%.1f", m_TotalFrames, s.Name.c_str(), m_Frame,
                      body ? body->StateName().c_str() : "-", body ? body->LeadClipName().c_str() : "-",
                      std::hypot(p.Velocity.x, p.Velocity.z), p.FacingYaw, (int)p.Grounded, p.Feet.y,
                      body ? body->LastSlide(0) : -1.0f, body ? body->LastSlide(1) : -1.0f,
                      body ? body->LastAnkleSlide(0) : -1.0f, body ? body->LastAnkleSlide(1) : -1.0f,
                      body ? body->LastBallSlide(0) : -1.0f, body ? body->LastBallSlide(1) : -1.0f);
        m_AllLog.push_back(line);
    }
    if (m_Rifle) LogRifle(p, body);
    ++m_TotalFrames;
    for (const Shot& shot : s.Shots)
        if (shot.Frame == m_Frame) Still(p, body, capture, shot.Name);
    if (std::string close; p.SpectateAtPoint && CloseUp(s, &close)) Still(p, body, capture, close);
    // The landing: a few frames after the feet are down again.
    if (s.Name == "jump") {
        if (!p.Grounded) m_WasAirborne = true;
        else if (m_WasAirborne && m_SinceLanding < 0) m_SinceLanding = 0;
        if (m_SinceLanding >= 0 && m_SinceLanding++ == 5 && !m_LandingShot) {
            Still(p, body, capture, "tp_landing");
            m_LandingShot = true;
        }
    }
    if (++m_Frame >= s.Frames) {
        if (body && s.Name == "settle") {
            std::printf("[LocoShots] slide on flat ground (foot locks on): %.2f cm/s mean, %.1f max over %d foot-frames; "
                        "as animated %.2f mean\n", body->Slide[0].Mean(), body->Slide[0].Max, body->Slide[0].Frames, body->RawSlide[0].Mean());
            std::printf("[LocoShots] slide on slopes during the run: %.2f cm/s mean over %d; footsteps %d\n", body->Slide[1].Mean(),
                        body->Slide[1].Frames, body->FootstepCount);
        }
        if (body && s.Name == "slope")
            std::printf("[LocoShots] slide on the slope (foot locks on): %.2f cm/s mean, %.1f max over %d; as animated %.2f; "
                        "flat frames there %d (%.2f)\n", body->Slide[1].Mean(), body->Slide[1].Max, body->Slide[1].Frames,
                        body->RawSlide[1].Mean(), body->Slide[0].Frames, body->Slide[0].Mean());
        std::fflush(stdout);
        m_Frame = 0;
        ++m_Seg;
        if (const std::string until = Env::Str(Env::Var::ShotsUntil); !until.empty() && s.Name == until) m_Seg = (int)m_Segs.size();
        // Skip ahead after the first (setup) segment to the one named.
        if (const std::string from = Env::Str(Env::Var::ShotsFrom); !from.empty() && m_Seg == 1)
            for (size_t i = 1; i < m_Segs.size(); ++i)
                if (m_Segs[i].Name == from) m_Seg = (int)i;
        if (Done()) {
            p.ScriptedMove = false;
            std::ofstream csv(std::filesystem::u8path(m_Dir + "/video/frames.csv"));
            csv << "frame,t,segment,state,clip,speed,facing,grounded,footsteps,vy,feetY,slideL,slideR,firstPerson\n";
            for (const std::string& l : m_Log) csv << l << "\n";
            std::ofstream all(std::filesystem::u8path(m_Dir + "/frames_all.csv"));
            all << "step,segment,frame,state,clip,speed,facing,grounded,feetY,slideL,slideR,ankleL,ankleR,ballL,ballR\n";
            for (const std::string& l : m_AllLog) all << l << "\n";
            if (m_Rifle) {
                std::ofstream rifle(std::filesystem::u8path(m_Dir + "/rifle_frames.csv"));
                rifle << "step,segment,frame,state,action_state,aim_state,recoil_state,action_clip,clip_time,speed,facing,cam_yaw,"
                         "cam_pitch,aim_stance,aim_yaw,aim_pitch,aim_err,grip_r_mm,grip_l_mm,left_w,on_mag,part_on_hand,in_hand,"
                         "drawn,first_person,blocked,ammo,tl_action,tl_time,events,slideL,slideR,crouched,aim_fix,drift_r_mm,drift_l_mm,gun_x,gun_y,gun_z,cheek0_mm,cheek_mm,cheek_x_mm,cheek_y_mm,cheek_z_mm,bore_yaw,bore_vs_cam,cant,butt_x_mm,butt_y_mm,butt_z_mm,head_roll,rig_cam_x,rig_cam_y,rig_cam_z,rig_cam_yaw,rig_cam_pitch,anchor_mm,hand_l_mm,hand_r_mm,elbow_l_mm,elbow_r_mm,body_hl_x,body_hl_y,body_hl_z,rig_hl_x,rig_hl_y,rig_hl_z,kick_x_mm,kick_y_mm,kick_back_mm,kick_pitch,kick_yaw,kick_roll,shake_pitch,shake_yaw,shake_roll,shake_mm,fx_live,fx_queued,fx_light,muzzle_cam_x,muzzle_cam_y,muzzle_cam_z,fx_gpu_ms,fx_resolve_ms,frame_gpu_ms,fp_slip_l_mm,fp_slip_r_mm,fp_off_l_mm,fp_off_r_mm,reach_l,reach_r,lean,lean_before_reach,heel_l_mm,heel_r_mm,heel_l_clip_mm,heel_r_clip_mm,pelvis_drop_mm,plant_l,plant_r,sole_heel_l_mm,sole_toe_l_mm,sole_heel_r_mm,sole_toe_r_mm,aim_layer,relaxed_idle,eye_x_mm,eye_y_mm,eye_z_mm,elbow_l_cx,elbow_l_cy,elbow_l_cz,elbow_r_cx,elbow_r_cy,elbow_r_cz,hand_r_cx,hand_r_cy,hand_r_cz,sh_l_cx,sh_l_cy,sh_l_cz,sh_r_cx,sh_r_cy,sh_r_cz,rsh_l_cx,rsh_l_cy,rsh_l_cz,rsh_r_cx,rsh_r_cy,rsh_r_cz,sh_shift_l_mm,sh_shift_r_mm,sh_miss_l_cx,sh_miss_l_cy,sh_miss_l_cz,sh_miss_r_cx,sh_miss_r_cy,sh_miss_r_cz,ads_walk,ads_walk_grip_mm,fp_move_clip,fp_move_time,fp_move_weight,stride_phase,stride_rate,foot_contact_l,foot_contact_r,ads_walk_time,reach_shift_l_mm,reach_shift_r_mm,view_loco_pitch,view_loco_roll,view_land_mm,view_act_pitch,view_act_yaw,view_act_roll,act_gun_w,gun_in_hand_x,gun_in_hand_y,gun_in_hand_z,gun_in_hand_deg,gun_vs_rig_mm,slide_open,trigger_pull,finger_curl,finger_off_mm,hammer_deg,cylinder_deg,dolly,fp_weight,handover,arms_w,cam_fov,cam_d,shown_gun,shown_sx,shown_sy,shown_mm,cam_wx,cam_wy,cam_wz,hand_to_holster_mm,lhand_gun_x,lhand_gun_y,lhand_gun_z,rhand_gun_x,rhand_gun_y,rhand_gun_z,head_roll0,neck_turn,torso_push_mm,guard_p1_mm,guard_p2_mm,guard_in,guard_wx,guard_wy,guard_wz,guard_wbone,guard_turn_deg,guard_elbow_deg,transit_deg,grip_r_deg,wrist_r_deg\n";
                for (const std::string& l : m_RifleLog) rifle << l << "\n";
            }
            if (!m_HandLog.empty()) {
                // video_frame,segment,tl_action,tl_time, then 16 floats (column-major, metres) per matrix: the pump node, then
                // each bone of kHandDumpBones, all in the gun root's frame
                std::ofstream hands(std::filesystem::u8path(m_Dir + "/hand_dump.csv"));
                for (const std::string& l : m_HandLog) hands << l << "\n";
            }
            std::cout << "[LocoShots] done: " << m_VideoFrames << " video frames" << std::endl;
        }
    }
}
