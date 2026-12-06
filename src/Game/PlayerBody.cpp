#include "PlayerBody.h"

#include "AssetLibrary.h"
#include "Components.h"
#include "Log.h"
#include "Model.h"
#include "Core/Paths.h"
#include "PhysicsTypes.h"
#include "PhysicsWorld.h"
#include "Player.h"
#include "TerrainGrid.h"
#include "TerrainSystem.h"
#include "World.h"

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <iostream>

namespace {

// The ground under a foot: the terrain grid where there is one (smooth heights and normals), a physics ray down where
// there isn't or where something stands on it higher up (a rock, a log, a floor).
class PlayerGround final : public Anim::IK::GroundQuery {
public:
    Anim::IK::TerrainGround Terrain;
    bool HaveTerrain = false;
    bool Probe(float x, float z, float fromY, Anim::IK::GroundHit& out) const override {
        Anim::IK::GroundHit t;
        const bool onTerrain = HaveTerrain && Terrain.Probe(x, z, fromY, t) && t.Height <= fromY + 0.05f;
        bool onRay = false;
        Anim::IK::GroundHit r;
        if (PhysicsWorld::IsActive()) {
            QueryFilter f;
            f.HitTriggers = 0;
            const float from[3] = {x, fromY, z}, down[3] = {0.0f, -1.0f, 0.0f};
            RaycastHit hit;
            if (PhysicsWorld::RaycastFiltered(from, down, 2.5f, f, hit) && hit.Hit) {
                onRay = true;
                r.Height = hit.Point[1];
                r.Normal = glm::normalize(glm::vec3(hit.Normal[0], hit.Normal[1], hit.Normal[2]));
            }
        }
        if (onTerrain && (!onRay || r.Height <= t.Height + 0.03f)) {
            out = t;
            return true;
        }
        if (onRay) {
            out = r;
            return true;
        }
        return false;
    }
};

glm::mat4 BodyToWorld(const glm::vec3& feet, float facingYawDeg) {
    // The model faces +Z; the player's facing is (cos yaw, 0, sin yaw).
    const float yaw = glm::radians(facingYawDeg);
    return glm::translate(glm::mat4(1.0f), feet) *
           glm::mat4_cast(glm::angleAxis(std::atan2(std::cos(yaw), std::sin(yaw)), glm::vec3(0.0f, 1.0f, 0.0f)));
}

float WrapDeg(float d) {
    d = std::fmod(d + 180.0f, 360.0f);
    if (d < 0.0f) d += 360.0f;
    return d - 180.0f;
}

} // namespace

bool PlayerBody::Start(World& world, AssetLibrary& assets, Player& player, std::string* why) {
    auto fail = [&](const std::string& w) {
        if (why) *why = w;
        m_Active = false;
        m_Character.reset();
        m_Body.reset();
        return false;
    };
    m_Active = false;
    const std::string body = ProjectPaths::Resolve(kBody);
    const std::string manifest = ProjectPaths::Resolve(kManifest);
    const std::string graph = ProjectPaths::Resolve(kGraph);
    for (const std::string& p : {body, manifest, graph})
        if (!std::filesystem::exists(std::filesystem::u8path(p))) return fail("no " + p);
    m_Body = assets.InstantiateModel(body);
    if (!m_Body || !m_Body->IsSkinned()) return fail("the body didn't load as a skinned model");
    m_Skel = Anim::Skeleton::FromModel(*m_Body);
    std::string err;
    if (!m_Graph.LoadFile(graph, &err)) return fail("graph: " + err);
    // The library's clip files sit under the manifest's output folder (project-relative).
    std::string output = "assets/Animations/Library";
    if (!m_Clips.Load(manifest, ProjectPaths::Resolve(output), m_Skel, &err)) return fail("library: " + err);
    m_Gaits = Anim::LocomotionGaits::FromLibrary(m_Clips.Clips(), "MOB", "StandRelaxed", "CrouchRelaxed");
    if (!m_Gaits.Valid()) return fail("the library has no walk / jog / run / crouch-walk loops");
    m_RifleGaits = Anim::LocomotionGaits::FromLibrary(m_Clips.Clips(), "RFL", "StandRelaxed", "CrouchRelaxed");
    m_AimGaits = Anim::LocomotionGaits::FromLibrary(m_Clips.Clips(), "RFL", "StandAim", "CrouchAim");
    // Aiming tops out at the jog (the pack has no aim run).
    if (!m_RifleGaits.Valid() || !(m_AimGaits.Stand[0][0] > 0.0f && m_AimGaits.Stand[1][0] > 0.0f && m_AimGaits.Crouch[0] > 0.0f))
        return fail("the library has no Rifle relaxed / aim walk, jog and crouch-walk loops");
    std::vector<std::string> problems;
    if (m_Helpers.LoadFile(ProjectPaths::Resolve(kHelpers), &err)) m_Helpers.Bind(m_Skel, &problems);
    else problems.push_back("helpers: " + err);
    m_Character = std::make_unique<Anim::AnimCharacter>();
    if (!m_Character->Init(m_Skel, m_Graph, m_Clips, &m_Helpers, &problems)) return fail("the graph didn't bind");
    for (const std::string& p : problems) Log::Warn("[PlayerBody] " + p);
    for (const std::string& p : m_Clips.Problems()) // only the clips this graph plays
        if (m_Clips.Loaded(p.substr(0, p.find(':')))) Log::Info("[PlayerBody] " + p);

    // Which way each blend-space loop really goes (its feet), against the direction its sample is placed at.
    m_Travel.clear();
    for (const Anim::AnimBlendSpaceDef& bs : m_Graph.BlendSpaces)
        for (const Anim::BlendSample& s : bs.Space.Samples) {
            const Anim::ClipSource* c = m_Clips.FindClip(s.Clip);
            TravelCheck t;
            t.Clip = s.Clip;
            t.Labelled = s.X;
            if (!c || !Anim::MeasureTravelDirection(*c, m_Skel, t.Measured, &t.Speed)) continue;
            t.Ok = std::fabs(WrapDeg(t.Measured - t.Labelled)) < 35.0f;
            if (!t.Ok)
                Log::Warn("[PlayerBody] " + t.Clip + " travels at " + std::to_string((int)std::lround(t.Measured)) +
                          " degrees, placed at " + std::to_string((int)std::lround(t.Labelled)));
            m_Travel.push_back(t);
        }

    m_Character->Graph.OnEvent = [this](const Anim::AnimEventOut& e) {
        const std::string_view n = e.Name;
        if (n == "footstep_l") m_Steps.push_back({0});
        else if (n == "footstep_r") m_Steps.push_back({1});
    };
    for (int f = 0; f < 2; ++f) {
        m_FootBone[f] = m_Skel.Find(f ? "foot_r" : "foot_l");
        m_BallBone[f] = m_Skel.Find(f ? "ball_r" : "ball_l");
    }
    if (m_FootBone[0] < 0 || m_FootBone[1] < 0 || m_BallBone[0] < 0 || m_BallBone[1] < 0) return fail("the body has no foot / ball bones");
    Anim::LocalToModel(m_Skel, m_Skel.Bind, m_Scratch); // standing at bind: each ankle's and ball's height over the ground
    for (int f = 0; f < 2; ++f) {
        m_AnkleRest[f] = Anim::Position(m_Scratch[(size_t)m_FootBone[f]]).y;
        m_BallRest[f] = Anim::Position(m_Scratch[(size_t)m_BallBone[f]]).y;
    }

    const glm::vec3 zero(0.0f), one(1.0f);
    m_Entity = world.CreateModelEntity(m_Body, player.Feet, zero, one, "Quantum (player body)");
    if (auto* rc = world.Registry.try_get<RenderableComponent>(m_Entity); rc && rc->ModelRef)
        assets.ApplyMaterialRemap(*rc->ModelRef, rc->Materials);
    player.Gaits = &m_Gaits;
    player.HoldIdleFacing = true;
    m_ActionLayer = m_Graph.FindLayer("action");
    m_AimStance = false;
    m_HidingUpper = false;
    m_AirTime = 0.0f;
    m_Jumping = false;
    m_SetBack = 0.0f;
    m_HaveCapsule = false;
    m_HaveLast = false;
    FootstepCount = 0;
    ResetMeters();
    m_Active = true;
    std::cout << "[PlayerBody] Quantum on the player: " << m_Clips.LoadedCount() << " clips bound, " << problems.size()
              << " problem(s)" << std::endl;
    return true;
}

bool PlayerBody::Arm(World& world, AssetLibrary& assets, const WeaponDefinition& weapon, std::string* why, int slot) {
    if (!m_Active) {
        if (why) *why = "no body";
        return false;
    }
    if (slot < 0 || slot >= kGunSlots) {
        if (why) *why = "no such gun slot";
        return false;
    }
    if (!m_Guns[slot].Spawn(world, assets, weapon, m_Skel, m_Clips, why)) return false;
    if (slot != m_Hand) m_Guns[slot].Stow();
    std::cout << "[PlayerBody] " << weapon.DisplayName << " on the body" << std::endl;
    return true;
}

void PlayerBody::Stop(Player& player) {
    for (ThirdPersonWeapon& g : m_Guns) g.Despawn(nullptr); // the snapshot restore removes their entities with the body's
    m_Hand = 0;
    player.Gaits = nullptr;
    player.HoldAim = false;
    player.HoldIdleFacing = false;
    player.BodyMotion = Player::ClipMotion{};
    m_Active = false;
    m_Entity = entt::null;
    m_Character.reset();
    m_Body.reset();
}

void PlayerBody::SetGunInHand(int slot) {
    if (slot < 0 || slot >= kGunSlots || slot == m_Hand) return;
    m_Guns[m_Hand].Stow();
    m_Hand = slot;
    m_Guns[m_Hand].Stow(); // comes out of the holster by its draw
}

void PlayerBody::ResetMeters() {
    for (int i = 0; i < 2; ++i) Slide[i] = RawSlide[i] = SlideMeter{};
    m_HaveLast = false;
}

std::string PlayerBody::IdOf(const Anim::ClipSource* c) const {
    if (!c) return "-";
    for (const Anim::LibraryClipInfo& i : m_Clips.Clips())
        if (m_Clips.FindClip(i.Id) == c) return i.Id;
    return "?";
}

std::string PlayerBody::LeadClipName() const { return m_Character ? IdOf(m_Character->Graph.LeadClip(0)) : std::string("-"); }

std::string PlayerBody::StateName() const { return m_Character ? m_Character->Graph.CurrentStateName(0) : std::string("-"); }

void PlayerBody::Update(World& world, Player& player, float dt, const WeaponFrame* weapon) {
    if (!m_Active || !m_Character || !world.Registry.valid(m_Entity)) return;
    Anim::AnimCharacter& ch = *m_Character;
    const PlayerAnimParams& pa = player.AnimParams();
    const bool crouched = player.Crouched;

    // Airborne once off the ground a moment (not every lip the mover steps down), or at once on a jump (until the
    // feet are down again).
    m_AirTime = player.Grounded ? 0.0f : m_AirTime + dt;
    if (pa.Jumped) m_Jumping = true;
    else if (player.Grounded) m_Jumping = false;
    // The gun: holstered, the unarmed set; drawn, relaxed or aim (Aim held, just fired, or first person unless
    // sprinting: the first-person view looks down the gun). The player moves at the set's speeds from the next frame.
    const bool armed = HandGun().Spawned() && weapon && weapon->Controller;
    const bool drawn = armed && !weapon->Controller->Holstered();
    m_AimStance = drawn && (player.Aiming || HandGun().ReadyHold() || (player.ShowFirstPersonRig() && !player.Sprinting));
    const Anim::LocomotionGaits& gaits = !drawn ? m_Gaits : m_AimStance ? m_AimGaits : m_RifleGaits;
    player.Gaits = &gaits;
    player.HoldAim = drawn && HandGun().ReadyHold();
    Anim::AnimParams a = Anim::FromPlayerAnimParams(pa);
    // Stopped: the way it last moved, not straight ahead (stopped dead by a post mid-diagonal, the blend snapped to the
    // forward loop in one frame).
    if (pa.Speed > 0.05f) m_LastDirection = a.Direction;
    else a.Direction = m_LastDirection;
    a.Grounded = !m_Jumping && (player.Grounded || m_AirTime < 0.12f);
    a.Stance = m_AimStance ? Anim::AnimStance::Aim : Anim::AnimStance::Relaxed;
    a.WishSpeed = player.WishSpeed;
    a.WishDirection = player.WishDirection;
    a.Strafe = player.Strafing;
    a.FacingError = player.FacingError;
    a.GaitSpeed = gaits.GaitCoordinate(pa.Speed, pa.MoveDirection, crouched);
    a.WishGait = gaits.GaitCoordinate(player.WishSpeed, player.Strafing ? player.WishDirection : 0.0f, crouched);

    // First person the body stands a little behind the eye, so looking down shows the legs ahead rather than the hips
    // under the camera - further the steeper the look down; eased so the crossover doesn't jump it.
    {
        const float down = std::clamp((-player.Cam.Pitch - 50.0f) / 35.0f, 0.0f, 1.0f); // 50 to 85 degrees down
        const float goal = player.HideThirdPersonHeadFromCamera()
                               ? FirstPersonSetBack + FirstPersonLookDownSetBack * down * down * (3.0f - 2.0f * down)
                               : 0.0f;
        m_SetBack = goal + (m_SetBack - goal) * std::exp(-dt / 0.08f);
    }
    // Back along the view, not the facing: a body still waiting for its turn in place faces away from the view, and
    // set back along its facing it swung round the camera (looking down, the legs showed ahead and to the side).
    const float back = glm::radians(player.Cam.Yaw);
    const glm::vec3 bodyAt = player.Feet - glm::vec3(std::cos(back), 0.0f, std::sin(back)) * m_SetBack;
    const glm::mat4 toWorld = BodyToWorld(bodyAt, player.FacingYaw);
    m_ToWorld = toWorld;
    PlayerGround ground;
    glm::vec3 terrainOrigin(0.0f);
    const std::shared_ptr<const TerrainGrid> grid = TerrainSystem::Find(world, terrainOrigin);
    if (grid) {
        ground.Terrain.Grid = grid.get();
        ground.Terrain.TerrainToWorld = glm::translate(glm::mat4(1.0f), terrainOrigin);
        ground.HaveTerrain = true;
    }
    Anim::AnimFrameInput in;
    in.Dt = dt;
    in.Params = a;
    in.ModelToWorld = toWorld;
    in.Ground = &ground;
    in.VelocityWorld = player.Velocity;
    in.FootIK = a.Grounded;
    in.LeftHandIK = false;
    if (armed) {
        ThirdPersonWeapon::Input w;
        w.Dt = dt;
        w.Controller = weapon->Controller;
        w.Crouched = crouched;
        w.Aiming = m_AimStance;
        w.ActionLayerWeight = m_ActionLayer >= 0 ? ch.Graph.LayerWeight(m_ActionLayer) : 0.0f;
        w.BodyToWorld = toWorld;
        w.AimPoint = weapon->AimPoint;
        w.AimFrom = weapon->AimFrom;
        w.HaveAimFrom = true;
        HandGun().Drive(w, in.Params, in);
    }
    // First person: the body keeps its chest up whatever the view's pitch (the head looks down, the first-person arms
    // aim). Bent down with the aim, the chest swung forward under the camera and filled the bottom of the screen.
    if (player.HideThirdPersonHeadFromCamera()) in.Params.AimPitch = std::max(in.Params.AimPitch, FirstPersonMinAimPitch);
    m_LastParams = in.Params;
    // A teleport (a respawn, a test moving the player): the feet start over where they are (no locks dragged across).
    if (m_HaveCapsule && glm::length(player.Feet - m_PrevCapsule) > 1.0f) ch.Feet.Reset();
    m_PrevCapsule = player.Feet;
    m_HaveCapsule = true;
    m_Steps.clear();
    ch.Update(in);
    m_Body->SetLocalPose(ch.Output());
    world.SetWorldPose(m_Entity, bodyAt, glm::quat_cast(glm::mat3(toWorld)));
    // The gun in hand, and the others on their holster slots.
    for (int slot = 0; slot < kGunSlots; ++slot)
        if (m_Guns[slot].Spawned() && (slot != m_Hand || armed))
            m_Guns[slot].Place(world, toWorld, ch.Globals(), player.HideThirdPersonHeadFromCamera());

    // First person: only what the first-person view replaces is off the camera, the head (the camera is in it) and the
    // arms from the shoulder (the first-person arms hold the gun); the torso, hips and legs stay one body. Each part
    // collapses onto its own joint so the skin closes over there (cut away per pixel, the openings showed the inside of
    // the body; any cut across the torso showed its edge when looking down). Shadows keep the whole body.
    const bool hide = player.HideThirdPersonHeadFromCamera();
    if (hide != m_HidingUpper) {
        m_Body->SetCameraHiddenBones(hide ? std::vector<std::string>{"neck_01", "upperarm_l", "upperarm_r"} : std::vector<std::string>{},
                                     true, true);
        m_HidingUpper = hide;
    }

    // Where the feet bear weight (the lower of ankle and ball: the heel, then the toes as it rolls), drawn and as
    // animated; and the ankle and ball themselves.
    auto solePoints = [&](const Anim::Pose& pose, glm::vec3 out[2], glm::vec3* ankle, glm::vec3* ball) {
        Anim::LocalToModel(m_Skel, pose, m_Scratch);
        for (int f = 0; f < 2; ++f) {
            const glm::vec3 a = glm::vec3(toWorld * glm::vec4(Anim::Position(m_Scratch[(size_t)m_FootBone[f]]), 1.0f));
            const glm::vec3 b = glm::vec3(toWorld * glm::vec4(Anim::Position(m_Scratch[(size_t)m_BallBone[f]]), 1.0f));
            // The ankle sits above the heel by the rest height; the ball is near the ground: compare heights over rest.
            if (ankle) { // the drawn pose decides which point bears the weight (5 mm either way, like the foot lock)
                const float heelLift = a.y - m_AnkleRest[f], ballLift = b.y - m_BallRest[f];
                if (ballLift < heelLift - 0.005f) m_OnBall[f] = true;
                else if (heelLift < ballLift - 0.005f) m_OnBall[f] = false;
            }
            out[f] = m_OnBall[f] ? b : a;
            if (ankle) ankle[f] = a;
            if (ball) ball[f] = b;
        }
    };
    glm::vec3 feet[2], raw[2], ankle[2], ball[2];
    solePoints(ch.Output(), feet, ankle, ball);
    solePoints(ch.GraphPose(), raw, nullptr, nullptr);

    // Footsteps.
    for (const PendingStep& s : m_Steps) {
        ++FootstepCount;
        if (LogFootsteps)
            std::cout << "[Footstep] " << (s.Foot ? "right" : "left") << " at (" << feet[s.Foot].x << ", " << feet[s.Foot].y
                      << ", " << feet[s.Foot].z << ") in " << StateName() << std::endl;
        if (OnFootstep) OnFootstep(s.Foot, feet[s.Foot]);
    }

    // The slide meters: a foot in its contact window on the ground, this frame and the last.
    {
        Anim::IK::GroundHit g;
        m_GroundSlopeDeg = ground.Probe(player.Feet.x, player.Feet.z, player.Feet.y + 0.5f, g)
                               ? glm::degrees(std::acos(std::clamp(g.Normal.y, -1.0f, 1.0f)))
                               : 0.0f;
    }
    const int bucket = m_GroundSlopeDeg < 4.0f ? 0 : (m_GroundSlopeDeg > 8.0f ? 1 : -1);
    // A teleport (a respawn, a test moving the player) isn't a slide.
    if (m_HaveLast && glm::length(player.Feet - m_LastCapsule) > 1.0f) m_HaveLast = false;
    m_LastCapsule = player.Feet;
    for (int f = 0; f < 2; ++f) {
        const bool contact = ch.Graph.FootContact(f) > 0.5f && a.Grounded && player.Grounded;
        m_Measured[f] = false;
        if (m_HaveLast && contact && m_WasContact[f] && dt > 1e-5f) {
            m_Measured[f] = true;
            const glm::vec2 d(feet[f].x - m_LastFoot[f].x, feet[f].z - m_LastFoot[f].z);
            const glm::vec2 r(raw[f].x - m_LastRaw[f].x, raw[f].z - m_LastRaw[f].z);
            m_LastAnkleSlide[f] = glm::length(glm::vec2(ankle[f].x - m_LastAnkle[f].x, ankle[f].z - m_LastAnkle[f].z)) / dt * 100.0f;
            m_LastBallSlide[f] = glm::length(glm::vec2(ball[f].x - m_LastBall[f].x, ball[f].z - m_LastBall[f].z)) / dt * 100.0f;
            // The weight-bearing point, against where that same point was last frame (not the other one).
            m_LastSlide[f] = m_OnBall[f] ? m_LastBallSlide[f] : m_LastAnkleSlide[f];
            m_LastRawSlide[f] = glm::length(r) / dt * 100.0f;
            if (bucket >= 0) {
                Slide[bucket].Add(m_LastSlide[f]);
                RawSlide[bucket].Add(m_LastRawSlide[f]);
            }
        }
        m_WasContact[f] = contact;
        m_LastFoot[f] = feet[f];
        m_LastAnkle[f] = ankle[f];
        m_LastBall[f] = ball[f];
        m_LastRaw[f] = raw[f];
    }
    m_HaveLast = true;

    // Speeds: what the clips move at (blend-weighted, at the play rate) and the capsule.
    m_CapsuleSpeed = glm::length(glm::vec2(player.Velocity.x, player.Velocity.z));
    m_ClipSpeed = 0.0f;
    for (int k = 0; k < ch.Graph.PlayCount(0); ++k)
        if (const Anim::ClipSource* c = ch.Graph.PlayClip(0, k)) m_ClipSpeed += ch.Graph.PlayWeight(0, k) * c->Meta().Speed;
    m_ClipSpeed *= ch.Graph.PlayRate(0);

    // An authored clip with root motion moves the capsule next frame: a transition clip's curve, or a turning loop's
    // even turn (turn in place: a loop that turns without going anywhere; the Rifle pack's walk and jog loops drift a
    // few degrees a cycle and are not turns).
    m_RootMotion = false;
    if (const Anim::ClipSource* lead = ch.Graph.LeadClip(0)) {
        const Anim::ClipMeta& m = lead->Meta();
        const bool transition = ch.Graph.PlayingTransitionClip(0);
        const bool use = transition ? !m.RootMotion.empty() : (m.Loop && m.RootMotion.empty() && std::fabs(m.TurnDeg) > 1.0f && m.Speed < 0.5f);
        if (use && player.Grounded) {
            const float rate = transition ? 1.0f : ch.Graph.PlayRate(0);
            const Anim::RootMotionKey k = m.RootMotionAt(ch.Graph.LeadClipTime(0));
            const float yaw = glm::radians(player.FacingYaw);
            const glm::vec3 fwd(std::cos(yaw), 0.0f, std::sin(yaw)), right(-std::sin(yaw), 0.0f, std::cos(yaw));
            player.BodyMotion.Active = true;
            player.BodyMotion.Velocity = (fwd * k.Forward + right * k.Right) * rate;
            player.BodyMotion.YawRate = k.YawRate * rate;
            m_ClipSpeed = std::hypot(k.Forward, k.Right) * rate;
            m_RootMotion = true;
        }
    }
}

void PlayerBody::DrawDebugPanel() {
    if (!DebugOpen || !m_Character) return;
    Anim::AnimCharacter& ch = *m_Character;
    ImGui::SetNextWindowSize(ImVec2(430, 520), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("Locomotion (F7)", &DebugOpen)) {
        ImGui::End();
        return;
    }
    const Anim::AnimParams& a = m_LastParams;
    for (int l = 0; l < ch.Graph.LayerCount(); ++l) {
        ImGui::Text("%s: %s  (%.2f s)", m_Graph.Layers[(size_t)l].Name.c_str(), ch.Graph.CurrentStateName(l).c_str(), ch.Graph.StateTime(l));
        if (ch.Graph.PlayingTransitionClip(l))
            ImGui::Text("  transition clip %s at %.2f s", IdOf(ch.Graph.TransitionClip(l)).c_str(), ch.Graph.TransitionClipTime(l));
        for (int k = 0; k < ch.Graph.PlayCount(l); ++k)
            ImGui::Text("  %.2f  %s", ch.Graph.PlayWeight(l, k), IdOf(ch.Graph.PlayClip(l, k)).c_str());
        ImGui::Text("  rate %.2f  stride warp %.2f  %s", ch.Graph.PlayRate(l), ch.Graph.StrideWarp(),
                    ch.Graph.Inertializing(l) ? "blending" : "");
    }
    ImGui::Separator();
    if (Gun().Spawned()) {
        const ThirdPersonWeapon& g = Gun();
        ImGui::Text("gun: %s%s, %s stance; action %s at %.2f s", g.Drawn() ? "drawn" : "holstered", g.InHand() ? " in hand" : "",
                    m_AimStance ? "aim" : "relaxed", g.ActionClip.empty() ? "-" : g.ActionClip.c_str(), g.ActionClipTime);
        ImGui::Text("  grip error: right %.1f mm, left %.1f mm (weight %.2f%s%s); aim error %.2f deg", g.RightGripErrorMm,
                    g.LeftGripErrorMm, g.LeftHandWeight, g.LeftOnMagazine ? ", on the magazine" : "",
                    g.MagazineOnHand ? ", magazine in hand" : "", g.AimErrorDeg);
        ImGui::Text("  aim yaw %.1f pitch %.1f", a.AimYaw, a.AimPitch);
        ImGui::Separator();
    }
    ImGui::Text("speed: capsule %.2f m/s, clips %.2f m/s%s", m_CapsuleSpeed, m_ClipSpeed, m_RootMotion ? " (root motion)" : "");
    ImGui::Text("wish %.2f m/s at %.0f deg; gait %.2f (wish %.2f)", a.WishSpeed, a.WishDirection, a.GaitSpeed, a.WishGait);
    ImGui::Text("direction %.0f  facing error %.0f  strafe %d  grounded %d", a.Direction, a.FacingError, (int)a.Strafe, (int)a.Grounded);
    ImGui::Separator();
    for (int f = 0; f < 2; ++f)
        ImGui::Text("%s foot: contact %.2f  lock %s  slide %.1f cm/s (anim %.1f)", f ? "right" : "left", ch.Graph.FootContact(f),
                    ch.Feet.Locked(f) ? "on " : "off", m_LastSlide[f], m_LastRawSlide[f]);
    ImGui::Text("ground slope %.1f deg; pelvis offset %.1f cm", m_GroundSlopeDeg, ch.Feet.PelvisOffset() * 100.0f);
    ImGui::Text("slide, flat:  %.2f cm/s mean, %.1f max (anim %.2f) over %d", Slide[0].Mean(), Slide[0].Max, RawSlide[0].Mean(), Slide[0].Frames);
    ImGui::Text("slide, slope: %.2f cm/s mean, %.1f max (anim %.2f) over %d", Slide[1].Mean(), Slide[1].Max, RawSlide[1].Mean(), Slide[1].Frames);
    if (ImGui::Button("Reset meters")) ResetMeters();
    ImGui::SameLine();
    ImGui::Checkbox("Log footsteps", &LogFootsteps);
    ImGui::Text("footsteps %d", FootstepCount);
    if (ImGui::CollapsingHeader("Gaits (measured, m/s)")) {
        for (int s = 0; s < 8; ++s)
            ImGui::Text("%-2s walk %.2f  jog %.2f  run %.2f  crouch %.2f", Anim::LocomotionGaits::SlotName(s), m_Gaits.Stand[0][s],
                        m_Gaits.Stand[1][s], m_Gaits.Stand[2][s], m_Gaits.Crouch[s]);
    }
    if (ImGui::CollapsingHeader("Loop travel check")) {
        for (const TravelCheck& t : m_Travel)
            ImGui::Text("%s %4.0f -> %4.0f deg %.2f m/s  %s", t.Ok ? "ok " : "BAD", t.Labelled, t.Measured, t.Speed, t.Clip.c_str());
    }
    ImGui::End();
}
