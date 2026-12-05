#include "CharacterBody.h"

#include "AssetLibrary.h"
#include "Components.h"
#include "Core/Paths.h"
#include "Log.h"
#include "Model.h"
#include "PhysicsTypes.h"
#include "PhysicsWorld.h"
#include "TerrainGrid.h"
#include "TerrainSystem.h"
#include "World.h"

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <filesystem>

void CharacterGround::Setup(World& world) {
    glm::vec3 origin(0.0f);
    m_Grid = TerrainSystem::Find(world, origin);
    HaveTerrain = m_Grid != nullptr;
    Terrain.Grid = m_Grid.get();
    Terrain.TerrainToWorld = glm::translate(glm::mat4(1.0f), origin);
}

bool CharacterGround::Probe(float x, float z, float fromY, Anim::IK::GroundHit& out) const {
    Anim::IK::GroundHit t;
    const bool onTerrain = HaveTerrain && Terrain.Probe(x, z, fromY, t) && t.Height <= fromY + 0.05f;
    bool onRay = false;
    Anim::IK::GroundHit r;
    if (PhysicsWorld::IsActive()) {
        QueryFilter f;
        f.HitTriggers = 0;
        f.HitCharacters = 0; // a capsule isn't ground: its own around the feet, or the one beside it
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

glm::mat4 CharacterBodyToWorld(const glm::vec3& feet, float facingYawDeg) {
    // The model faces +Z; the facing is (cos yaw, 0, sin yaw).
    const float yaw = glm::radians(facingYawDeg);
    return glm::translate(glm::mat4(1.0f), feet) *
           glm::mat4_cast(glm::angleAxis(std::atan2(std::cos(yaw), std::sin(yaw)), glm::vec3(0.0f, 1.0f, 0.0f)));
}

// ---- the rig ---------------------------------------------------------------------------------------------------------

bool CharacterRig::Load(AssetLibrary& assets, std::string* why) {
    auto fail = [&](const std::string& w) {
        if (why) *why = w;
        *this = CharacterRig{};
        return false;
    };
    m_Loaded = false;
    const std::string body = ProjectPaths::Resolve(kBody);
    const std::string manifest = ProjectPaths::Resolve(kManifest);
    const std::string graph = ProjectPaths::Resolve(kGraph);
    for (const std::string& p : {body, manifest, graph})
        if (!std::filesystem::exists(std::filesystem::u8path(p))) return fail("no " + p);
    const std::shared_ptr<Model> model = assets.InstantiateModel(body);
    if (!model || !model->IsSkinned()) return fail("the body didn't load as a skinned model");
    Skel = Anim::Skeleton::FromModel(*model);
    std::string err;
    if (!Graph.LoadFile(graph, &err)) return fail("graph: " + err);
    if (!Clips.Load(manifest, ProjectPaths::Resolve("assets/Animations/Library"), Skel, &err)) return fail("library: " + err);
    Gaits = Anim::LocomotionGaits::FromLibrary(Clips.Clips(), "MOB", "StandRelaxed", "CrouchRelaxed");
    if (!Gaits.Valid()) return fail("the library has no walk / jog / run / crouch-walk loops");
    Problems.clear();
    if (Helpers.LoadFile(ProjectPaths::Resolve(kHelpers), &err)) Helpers.Bind(Skel, &Problems);
    else Problems.push_back("helpers: " + err);
    for (int f = 0; f < 2; ++f) {
        FootBone[f] = Skel.Find(f ? "foot_r" : "foot_l");
        BallBone[f] = Skel.Find(f ? "ball_r" : "ball_l");
    }
    if (FootBone[0] < 0 || FootBone[1] < 0 || BallBone[0] < 0 || BallBone[1] < 0) return fail("the body has no foot / ball bones");
    std::vector<glm::mat4> m;
    Anim::LocalToModel(Skel, Skel.Bind, m);
    for (int f = 0; f < 2; ++f) {
        AnkleRest[f] = Anim::Position(m[(size_t)FootBone[f]]).y;
        BallRest[f] = Anim::Position(m[(size_t)BallBone[f]]).y;
    }
    m_Loaded = true;
    return true;
}

bool CharacterRig::Fits(const Model& model, std::vector<int>* map, std::string* why) const {
    auto no = [&](const std::string& w) {
        if (why) *why = w;
        return false;
    };
    if (!model.IsSkinned()) return no("not skinned");
    const Anim::Skeleton s = Anim::Skeleton::FromModel(model);
    // Each rig bone matched in the model under its parent's match: by name (the first unmatched child of that name, as
    // names repeat: the mesh's node is named for its file and sits under a node of the same name), else a child the rig
    // has no name for in the place of one the model has no name for (a variant's own mesh node). A leaf the model lacks
    // plays nothing; a bone with children it lacks and the clips can't drive the body.
    const int n = Skel.Count();
    std::vector<int> m((size_t)n, -1);
    std::vector<char> used((size_t)s.Count(), 0);
    bool identity = s.Count() == n;
    float worst = 0.0f;
    std::string worstBone;
    for (int i = 0; i < n; ++i) {
        const int p = Skel.Parents[(size_t)i];
        const int mp = p >= 0 ? m[(size_t)p] : -1;
        bool leaf = true;
        for (int k = i + 1; k < n && leaf; ++k) leaf = Skel.Parents[(size_t)k] != i;
        if (p >= 0 && mp < 0) {
            if (!leaf) return no("it has no " + Skel.Names[(size_t)p]);
            continue;
        }
        int j = -1;
        for (int k = 0; k < s.Count() && j < 0; ++k)
            if (!used[(size_t)k] && s.Parents[(size_t)k] == mp && s.Names[(size_t)k] == Skel.Names[(size_t)i]) j = k;
        if (j < 0 && s.Find(Skel.Names[(size_t)i]) < 0) {
            for (int k = 0; k < s.Count() && j < 0; ++k)
                if (!used[(size_t)k] && s.Parents[(size_t)k] == mp && Skel.Find(s.Names[(size_t)k]) < 0) j = k;
        }
        identity = identity && j == i;
        if (j < 0) {
            if (!leaf) return no("it has no " + Skel.Names[(size_t)i] + (mp >= 0 ? " under " + s.Names[(size_t)mp] : std::string()));
            continue;
        }
        used[(size_t)j] = 1;
        m[(size_t)i] = j;
        // The clips' bone lengths are the rig's: a body built to other proportions would be drawn stretched.
        const float d = glm::length(Skel.Bind[(size_t)i].T - s.Bind[(size_t)j].T);
        if (d > worst) {
            worst = d;
            worstBone = Skel.Names[(size_t)i];
        }
    }
    if (worst > 0.01f) return no(worstBone + " sits " + std::to_string((int)std::lround(worst * 1000.0f)) + " mm from the rig's at bind");
    for (int f = 0; f < 2; ++f)
        if (FootBone[f] >= 0 && m[(size_t)FootBone[f]] < 0) return no("it has no feet");
    if (map) {
        if (identity) map->clear(); // the rig's own bones in the rig's order: the pose as it is
        else *map = std::move(m);
    }
    return true;
}

std::string CharacterRig::IdOf(const Anim::ClipSource* c) const {
    if (!c) return "-";
    for (const Anim::LibraryClipInfo& i : Clips.Clips())
        if (Clips.Loaded(i.Id) && Clips.FindClip(i.Id) == c) return i.Id;
    return "?";
}

// ---- one body --------------------------------------------------------------------------------------------------------

bool CharacterBody::Spawn(World& world, AssetLibrary& assets, const CharacterRig& rig, const std::string& modelPath,
                          const glm::vec3& feet, float facingYaw, const std::string& name, std::string* why) {
    Forget();
    if (!rig.Loaded()) {
        if (why) *why = "the rig isn't loaded";
        return false;
    }
    const std::string path = ProjectPaths::Resolve(modelPath.empty() ? CharacterRig::kBody : modelPath);
    if (!std::filesystem::exists(std::filesystem::u8path(path))) {
        if (why) *why = "no " + path;
        return false;
    }
    std::shared_ptr<Model> model = assets.InstantiateModel(path);
    std::string differs;
    std::vector<int> map;
    if (!model || !rig.Fits(*model, &map, &differs)) {
        if (why) *why = path + " isn't on the rig's skeleton (" + (model ? differs : std::string("didn't load")) + ")";
        return false;
    }
    auto ch = std::make_unique<Anim::AnimCharacter>();
    std::vector<std::string> problems;
    if (!ch->Init(rig.Skel, rig.Graph, rig.Clips, &rig.Helpers, &problems)) {
        if (why) *why = "the graph didn't bind";
        return false;
    }
    m_Rig = &rig;
    m_Map = std::move(map);
    if (!m_Map.empty()) model->BindLocalPose(m_ModelPose); // a variant body: its own bones the rig lacks stay at bind
    m_Model = std::move(model);
    m_Character = std::move(ch);
    m_Character->Graph.OnEvent = [this](const Anim::AnimEventOut& e) {
        const std::string_view n = e.Name;
        if (n == "footstep_l") m_Steps.push_back(0);
        else if (n == "footstep_r") m_Steps.push_back(1);
    };
    m_Entity = world.CreateModelEntity(m_Model, feet, glm::vec3(0.0f), glm::vec3(1.0f), name);
    if (auto* rc = world.Registry.try_get<RenderableComponent>(m_Entity); rc && rc->ModelRef)
        assets.ApplyMaterialRemap(*rc->ModelRef, rc->Materials);
    world.SetWorldPose(m_Entity, feet, glm::quat_cast(glm::mat3(CharacterBodyToWorld(feet, facingYaw))));
    m_HavePrev = false;
    m_HaveLast = false;
    FootstepCount = 0;
    ResetMeters();
    return true;
}

void CharacterBody::Despawn(World& world) {
    if (m_Entity != entt::null && world.Registry.valid(m_Entity)) world.DestroyEntityAndChildren(m_Entity);
    Forget();
}

void CharacterBody::Forget() {
    m_Entity = entt::null;
    m_Map.clear();
    m_Character.reset();
    m_Model.reset();
    m_Rig = nullptr;
}

void CharacterBody::ResetMeters() {
    for (int i = 0; i < 2; ++i) Slide[i] = RawSlide[i] = SlideMeter{};
    m_HaveLast = false;
}

void CharacterBody::Teleported() {
    if (m_Character) m_Character->Feet.Reset();
    m_HaveLast = false;
    m_HavePrev = false;
}

bool CharacterBody::FootLocked(int foot) const { return m_Character && m_Character->Feet.Locked(foot); }

std::string CharacterBody::StateName(int layer) const {
    if (!m_Character || layer >= m_Character->Graph.LayerCount()) return "-";
    return m_Character->Graph.CurrentStateName(layer);
}

std::string CharacterBody::LeadClipName(int layer) const {
    if (!m_Character || !m_Rig || layer >= m_Character->Graph.LayerCount()) return "-";
    return m_Rig->IdOf(m_Character->Graph.LeadClip(layer));
}

CharacterBody::ClipMotion CharacterBody::Update(World& world, const Anim::IK::GroundQuery* ground, const Frame& f) {
    ClipMotion motion;
    if (!m_Character || !m_Rig || !world.Registry.valid(m_Entity)) return motion;
    Anim::AnimCharacter& ch = *m_Character;
    const CharacterRig& rig = *m_Rig;
    m_LastParams = f.Params;

    const glm::mat4 toWorld = CharacterBodyToWorld(f.Feet, f.FacingYaw);
    Anim::AnimFrameInput in;
    in.Dt = f.Dt;
    in.Params = f.Params;
    in.ModelToWorld = toWorld;
    in.Ground = ground;
    in.VelocityWorld = f.Velocity;
    in.FootIK = f.FootIK && f.Params.Grounded && ground != nullptr;
    in.LeftHandIK = false;
    in.Helpers = f.Helpers;
    // A teleport: the feet start over where they are (no locks dragged across).
    if (m_HavePrev && glm::length(f.Feet - m_PrevFeet) > 1.0f) {
        ch.Feet.Reset();
        m_HaveLast = false;
    }
    m_PrevFeet = f.Feet;
    m_HavePrev = true;
    m_Steps.clear();
    ch.Update(in);
    if (m_Map.empty()) {
        m_Model->SetLocalPose(ch.Output());
    } else {
        const Anim::Pose& out = ch.Output();
        for (size_t i = 0; i < m_Map.size() && i < out.size(); ++i)
            if (m_Map[i] >= 0) m_ModelPose[(size_t)m_Map[i]] = out[i];
        m_Model->SetLocalPose(m_ModelPose);
    }
    world.SetWorldPose(m_Entity, f.Feet, glm::quat_cast(glm::mat3(toWorld)));

    // Where the feet bear weight (the lower of ankle and ball over their rest heights), drawn and as animated.
    auto solePoints = [&](const Anim::Pose& pose, glm::vec3 out[2], glm::vec3* ankle, glm::vec3* ball) {
        Anim::LocalToModel(rig.Skel, pose, m_Scratch);
        for (int ft = 0; ft < 2; ++ft) {
            const glm::vec3 a = glm::vec3(toWorld * glm::vec4(Anim::Position(m_Scratch[(size_t)rig.FootBone[ft]]), 1.0f));
            const glm::vec3 b = glm::vec3(toWorld * glm::vec4(Anim::Position(m_Scratch[(size_t)rig.BallBone[ft]]), 1.0f));
            if (ankle) { // the drawn pose decides which point bears the weight (5 mm either way, like the foot lock)
                const float heelLift = a.y - rig.AnkleRest[ft], ballLift = b.y - rig.BallRest[ft];
                if (ballLift < heelLift - 0.005f) m_OnBall[ft] = true;
                else if (heelLift < ballLift - 0.005f) m_OnBall[ft] = false;
            }
            out[ft] = m_OnBall[ft] ? b : a;
            if (ankle) ankle[ft] = a;
            if (ball) ball[ft] = b;
        }
    };
    glm::vec3 feet[2], raw[2], ankle[2], ball[2];
    solePoints(ch.Output(), feet, ankle, ball);
    solePoints(ch.GraphPose(), raw, nullptr, nullptr);

    for (int foot : m_Steps) {
        ++FootstepCount;
        if (OnFootstep) OnFootstep(foot, feet[foot]);
    }

    // The slide meters: a foot in its contact window on the ground, this frame and the last.
    {
        Anim::IK::GroundHit g;
        m_GroundSlopeDeg = ground && ground->Probe(f.Feet.x, f.Feet.z, f.Feet.y + 0.5f, g)
                               ? glm::degrees(std::acos(std::clamp(g.Normal.y, -1.0f, 1.0f)))
                               : 0.0f;
    }
    const int bucket = m_GroundSlopeDeg < 4.0f ? 0 : (m_GroundSlopeDeg > 8.0f ? 1 : -1);
    for (int ft = 0; ft < 2; ++ft) {
        const bool contact = ch.Graph.FootContact(ft) > 0.5f && f.Params.Grounded && f.Grounded;
        m_Measured[ft] = false;
        if (m_HaveLast && contact && m_WasContact[ft] && f.Dt > 1e-5f) {
            m_Measured[ft] = true;
            const float ankleSlide = glm::length(glm::vec2(ankle[ft].x - m_LastAnkle[ft].x, ankle[ft].z - m_LastAnkle[ft].z)) / f.Dt * 100.0f;
            const float ballSlide = glm::length(glm::vec2(ball[ft].x - m_LastBall[ft].x, ball[ft].z - m_LastBall[ft].z)) / f.Dt * 100.0f;
            m_LastSlide[ft] = m_OnBall[ft] ? ballSlide : ankleSlide;
            const float rawSlide = glm::length(glm::vec2(raw[ft].x - m_LastRaw[ft].x, raw[ft].z - m_LastRaw[ft].z)) / f.Dt * 100.0f;
            m_LastRawSlide[ft] = rawSlide;
            if (bucket >= 0) {
                Slide[bucket].Add(m_LastSlide[ft]);
                RawSlide[bucket].Add(rawSlide);
            }
        }
        m_WasContact[ft] = contact;
        m_LastFoot[ft] = feet[ft];
        m_LastAnkle[ft] = ankle[ft];
        m_LastBall[ft] = ball[ft];
        m_LastRaw[ft] = raw[ft];
    }
    m_HaveLast = true;

    // An authored clip with root motion moves the capsule next frame: a transition clip's curve, or a turning loop's
    // even turn (turn in place). (PlayerBody's rule.)
    if (const Anim::ClipSource* lead = ch.Graph.LeadClip(0)) {
        const Anim::ClipMeta& m = lead->Meta();
        const bool transition = ch.Graph.PlayingTransitionClip(0);
        const bool use = transition ? !m.RootMotion.empty() : (m.Loop && m.RootMotion.empty() && std::fabs(m.TurnDeg) > 1.0f);
        if (use && f.Grounded) {
            const float rate = transition ? 1.0f : ch.Graph.PlayRate(0);
            const float t = ch.Graph.LeadClipTime(0);
            const Anim::RootMotionKey k = m.RootMotionAt(t);
            const float yaw = glm::radians(f.FacingYaw);
            const glm::vec3 fwd(std::cos(yaw), 0.0f, std::sin(yaw)), right(-std::sin(yaw), 0.0f, std::cos(yaw));
            motion.Active = true;
            motion.Velocity = (fwd * k.Forward + right * k.Right) * rate;
            motion.YawRate = k.YawRate * rate;
            motion.Transition = transition;
            motion.ClipTime = t;
            motion.Clip = lead;
        }
    }
    return motion;
}
