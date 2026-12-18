#include "PlayerBody.h"

#include "AssetLibrary.h"
#include "Components.h"
#include "Log.h"
#include "Model.h"
#include "Animation.h"
#include "Game/Weapons/FirstPersonWeapon.h"
#include "Core/Env.h"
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
#include <set>
#include <tuple>


namespace {

// Between two rigid transforms: positions mixed, rotations slerped.
glm::mat4 MixRigid(const glm::mat4& a, const glm::mat4& b, float s) {
    glm::mat4 m = glm::mat4_cast(glm::slerp(Anim::Rotation(a), Anim::Rotation(b), std::clamp(s, 0.0f, 1.0f)));
    m[3] = glm::vec4(glm::mix(Anim::Position(a), Anim::Position(b), std::clamp(s, 0.0f, 1.0f)), 1.0f);
    return m;
}

// A TerrainGrid placed in the world by `TerrainToWorld` (translation, yaw and uniform scale). Outside the grid: no hit.
class TerrainGround final : public Anim::IK::GroundQuery {
public:
    const TerrainGrid* Grid = nullptr;
    glm::mat4 TerrainToWorld{1.0f};
    bool Probe(float x, float z, float /*fromY*/, Anim::IK::GroundHit& out) const override {
        if (!Grid || !Grid->Valid()) return false;
        const glm::vec4 local = glm::inverse(TerrainToWorld) * glm::vec4(x, 0.0f, z, 1.0f);
        if (std::fabs(local.x) > 0.5f * Grid->SizeX || std::fabs(local.z) > 0.5f * Grid->SizeZ) return false;
        const float h = Grid->Height(local.x, local.z);
        const glm::vec3 world = glm::vec3(TerrainToWorld * glm::vec4(local.x, h, local.z, 1.0f));
        out.Height = world.y;
        const glm::mat3 normalMat = glm::transpose(glm::inverse(glm::mat3(TerrainToWorld)));
        out.Normal = glm::normalize(normalMat * Grid->Normal(local.x, local.z));
        return true;
    }
};

// The ground under a foot: the terrain grid where there is one (smooth heights and normals), a physics ray down where
// there isn't or where something stands on it higher up (a rock, a log, a floor).
class PlayerGround final : public Anim::IK::GroundQuery {
public:
    TerrainGround Terrain;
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

glm::mat4 BodyToWorld(const glm::vec3& feet, float facingYawDeg);
} // namespace

bool PlayerBody::FireHold(const Player& player, const WeaponController* controller) {
    if (!m_Active || !controller || controller->Holstered() || !HandGun().Spawned() || !HandGun().InHand()) return false;
    if (player.ShowFirstPersonRig()) return false;
    const WeaponAction* act = controller->Timeline().Action();
    if (act && !act->Aimable) return false; // a reload's trigger is its own (a per-round reload stops for it)
    // On target and settled there: the aim correction's turn down to kFireSettledDegrees (it peaks as the gun swings up and
    // holds through the kick at what it was; frozen mid-swing it overshot the target 14 degrees once the pose caught up).
    const bool settled = !m_Character || m_Character->AimCorrectionDegrees() <= kFireSettledDegrees;
    return !(HandGun().OnTarget(kFireOnTargetDegrees) && settled);
}

bool PlayerBody::HandGunWorldNow(const Player& player, glm::mat4& out) const {
    if (!m_HandGunHeld || !Active()) return false;
    out = BodyToWorld(player.Feet, player.FacingYaw) * m_HandGunInBody; // the body stands at the feet (see Update)
    return true;
}

namespace {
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
    // TARTARUS_PLAYER_BODY swaps the model (project-relative) for reviews: the bare body shows the pose the clothes hide.
    const std::string bodyOverride = Env::Str(Env::Var::PlayerBody);
    const std::string body = ProjectPaths::Resolve(bodyOverride.empty() ? std::string(kBody) : bodyOverride);
    const std::string manifest = ProjectPaths::Resolve(kManifest);
    const std::string graph = ProjectPaths::Resolve(kGraph);
    for (const std::string& p : {body, manifest, graph})
        if (!std::filesystem::exists(std::filesystem::u8path(p))) return fail("no " + p);
    m_Body = assets.InstantiateModel(body);
    if (!m_Body || !m_Body->IsSkinned()) return fail("the body didn't load as a skinned model");
    m_Skel = m_Body->MakeSkeleton();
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
    // The feet's own vertices (mostly on foot_* / ball_*), with their four strongest influences, for the sole meter.
    for (int mi = 0; mi < m_Body->MeshCount(); ++mi) {
        const ModelMesh& mesh = m_Body->Mesh(mi);
        const auto& pos = mesh.LocalPositions();
        const auto& skin = mesh.Skin();
        if (skin.size() != pos.size()) continue;
        for (size_t v = 0; v < pos.size(); ++v) {
            const SkinInfluence& in = skin[v];
            int top = 0;
            for (int k = 1; k < MAX_BONE_INFLUENCE; ++k)
                if (in.Weights[k] > in.Weights[top]) top = k;
            const int topNode = m_Body->BoneNode((int)in.Bones[top]);
            const int f = (topNode == m_FootBone[0] || topNode == m_BallBone[0]) ? 0
                          : (topNode == m_FootBone[1] || topNode == m_BallBone[1]) ? 1 : -1;
            if (f < 0 || in.Weights[top] <= 0.0f) continue;
            SoleVertex sv;
            sv.P = pos[v];
            int order[MAX_BONE_INFLUENCE];
            for (int k = 0; k < MAX_BONE_INFLUENCE; ++k) order[k] = k;
            std::sort(order, order + MAX_BONE_INFLUENCE, [&](int a, int b) { return in.Weights[a] > in.Weights[b]; });
            float sum = 0.0f;
            for (int k = 0; k < 4; ++k) {
                const int i = order[k];
                if (in.Weights[i] <= 0.0f) break;
                sv.Node[k] = m_Body->BoneNode((int)in.Bones[i]);
                sv.InvBind[k] = m_Body->InverseBindMatrix((int)in.Bones[i]);
                sv.W[k] = in.Weights[i];
                sum += in.Weights[i];
            }
            for (float& w : sv.W) w /= std::max(sum, 1e-6f);
            m_Sole[f].push_back(sv);
        }
    }
    m_BindSole = SoleHeights(m_Scratch, glm::mat4(1.0f), 0.0f, nullptr);
    Log::Info("[PlayerBody] soles at bind (mm over the ground, heel / toes): left " + std::to_string(m_BindSole.x) + " / " +
              std::to_string(m_BindSole.y) + ", right " + std::to_string(m_BindSole.z) + " / " + std::to_string(m_BindSole.w) +
              " (" + std::to_string(m_Sole[0].size()) + " + " + std::to_string(m_Sole[1].size()) + " vertices)");
    // The foot IK's soles: the bottom 2 cm of each foot at bind, rigid on the vertex's strongest joint, in the heel (the
    // rear third along the foot) or the toes (the front third).
    for (int f = 0; f < 2; ++f) {
        const glm::vec3 ankle = Anim::Position(m_Scratch[(size_t)m_FootBone[f]]);
        const glm::vec3 ball = Anim::Position(m_Scratch[(size_t)m_BallBone[f]]);
        glm::vec3 fwd(ball.x - ankle.x, 0.0f, ball.z - ankle.z);
        fwd = glm::length(fwd) > 1e-5f ? glm::normalize(fwd) : glm::vec3(0.0f, 0.0f, 1.0f);
        float lo = 1e9f, hi = -1e9f, bottom = 1e9f;
        for (const SoleVertex& sv : m_Sole[f]) {
            const float t = glm::dot(sv.P - ankle, fwd);
            lo = std::min(lo, t);
            hi = std::max(hi, t);
            bottom = std::min(bottom, sv.P.y);
        }
        const float third = (hi - lo) / 3.0f;
        std::vector<Anim::IK::FootGrounding::SolePoint> pts;
        for (const SoleVertex& sv : m_Sole[f]) {
            const float t = glm::dot(sv.P - ankle, fwd);
            if (sv.P.y > bottom + 0.02f || sv.Node[0] < 0 || (t > lo + third && t < hi - third)) continue;
            Anim::IK::FootGrounding::SolePoint p;
            p.Joint = sv.Node[0];
            p.Local = glm::vec3(sv.InvBind[0] * glm::vec4(sv.P, 1.0f));
            p.Heel = t <= lo + third;
            pts.push_back(p);
        }
        // Every k-th, at most kMaxSolePoints a foot: the lowest of them is within a millimetre or two of the mesh's.
        constexpr size_t kMaxSolePoints = 256;
        if (pts.size() > kMaxSolePoints) {
            const size_t k = (pts.size() + kMaxSolePoints - 1) / kMaxSolePoints;
            size_t n = 0;
            for (size_t i = 0; i < pts.size(); i += k) pts[n++] = pts[i];
            pts.resize(n);
        }
        Log::Info(std::string("[PlayerBody] foot IK sole ") + (f ? "right" : "left") + ": " + std::to_string(pts.size()) + " points");
        m_Character->Feet.SetSole(f, std::move(pts));
    }

    const glm::vec3 zero(0.0f), one(1.0f);
    m_Entity = world.CreateModelEntity(m_Body, player.Feet, zero, one, "Quantum (player body)");
    world.Registry.emplace_or_replace<PlayerBodyTag>(m_Entity);
    if (auto* rc = world.Registry.try_get<RenderableComponent>(m_Entity); rc && world.ModelOf(*rc)) {
        MaterialSlots slots = world.MaterialsOf(*rc);
        assets.ApplyMaterialRemap(*world.ModelOf(*rc), slots);
        world.SetMaterials(*rc, std::move(slots));
    }
    player.Gaits = &m_Gaits;
    player.HoldIdleFacing = true;
    m_ActionLayer = m_Graph.FindLayer("action");
    m_RecoilLayer = m_Graph.FindLayer("recoil");
    m_HoldLayer = m_Graph.FindLayer("holdOnHand");
    m_AimStance = false;
    m_RelaxedIdle = false;
    m_HidingUpper = 0;
    m_ArmsViewModel = false;
    m_AirTime = 0.0f;
    m_Jumping = false;
    m_HeadBone = m_Skel.Find("head");
    {
        // The right shoulder pocket, on the clavicle (so it rises with the arm), from where it is at bind.
        m_PocketBone = m_Skel.Find("clavicle_r");
        const int ul = m_Skel.Find("upperarm_l"), ur = m_Skel.Find("upperarm_r");
        if (m_PocketBone >= 0 && ul >= 0 && ur >= 0) {
            glm::vec3 right = Anim::Position(m_Scratch[(size_t)ur]) - Anim::Position(m_Scratch[(size_t)ul]);
            right.y = 0.0f;
            right = glm::length(right) > 1e-4f ? glm::normalize(right) : glm::vec3(1.0f, 0.0f, 0.0f);
            glm::vec3 at = Anim::Position(m_Scratch[(size_t)ur]) - right * PocketFromShoulderAtBind.x +
                           glm::vec3(0.0f, PocketFromShoulderAtBind.y, PocketFromShoulderAtBind.z);
            // Brought out for clothes: no deeper than PocketClearance into the outermost surface in front of it, from the
            // model's own mesh at bind (the jacket's leather stands 6 cm off the shoulder; the bare pocket sits 1.6 cm
            // into the skin, as a stock presses into the muscle). The stock presses into the leather that far.
            if (m_Body) {
                std::vector<glm::vec3> verts;
                std::vector<unsigned int> tris;
                m_Body->CollisionGeometry(verts, tris);
                float front = -1e9f;
                int near = 0;
                for (const glm::vec3& v : verts) {
                    const glm::vec2 off(v.x - at.x, v.y - at.y);
                    if (glm::dot(off, off) < PocketProbeRadius * PocketProbeRadius && std::fabs(v.z - at.z) < 0.15f) {
                        front = std::max(front, v.z);
                        ++near;
                    }
                }
                float clearance = PocketClearance;
                {   // capture tuning: TARTARUS_ANIM_TUNE pocket=<m off the surface>
                    const std::string t = Env::Str(Env::Var::AnimTune);
                    if (const size_t k = t.find("pocket="); k != std::string::npos) clearance = std::strtof(t.c_str() + k + 7, nullptr);
                }
                const float fallback = at.z;
                // At the hip the stock sits PocketCarryClearance into the leather; aimed, PocketClearance (deeper, the
                // butt pressed in): HipPocketBlend eases between them by the aim stance.
                glm::vec3 carry = at;
                if (near > 0) carry.z = std::max(at.z, front + PocketCarryClearance);
                if (near > 0) at.z = std::max(at.z, front + clearance);
                m_PocketCarryInBone = glm::vec3(AffineInverse(m_Scratch[(size_t)m_PocketBone]) * glm::vec4(carry, 1.0f));
                m_PocketCarryInArm = glm::vec3(AffineInverse(m_Scratch[(size_t)ur]) * glm::vec4(carry, 1.0f));
                char b[240];
                std::snprintf(b, sizeof(b), "[PlayerBody] shoulder pocket at (%.3f, %.3f, %.3f) (by the bind offset alone z %.3f): %d surface points near it, %zu in the mesh",
                              at.x, at.y, at.z, fallback, near, verts.size());
                Log::Info(b);
            }
            m_PocketInBone = glm::vec3(AffineInverse(m_Scratch[(size_t)m_PocketBone]) * glm::vec4(at, 1.0f));
            m_PocketArmBone = ur;
            m_PocketInArm = glm::vec3(AffineInverse(m_Scratch[(size_t)ur]) * glm::vec4(at, 1.0f));
            if (!m_Body) { m_PocketCarryInBone = m_PocketInBone; m_PocketCarryInArm = m_PocketInArm; }
        } else {
            m_PocketBone = -1;
        }
    }
    {
        // The torso's surface (every vertex whose strongest joint is the pelvis, the spine or a clavicle: what the contact
        // check calls the torso), skinned on its four strongest joints, a few millimetres apart: a held gun is kept out of it.
        m_TorsoGuard = Anim::TorsoPoints();
        m_TorsoGuard.ChestBone = m_Skel.Find("spine_04");
        if (m_TorsoGuard.ChestBone < 0) m_TorsoGuard.ChestBone = m_Skel.Find("spine_03");
        if (m_TorsoGuard.ChestBone >= 0)
            m_TorsoGuard.ForwardInChest = glm::normalize(glm::inverse(Anim::Rotation(m_Scratch[(size_t)m_TorsoGuard.ChestBone])) * glm::vec3(0.0f, 0.0f, 1.0f));
        // The gun's side (the right): from the left clavicle to the right one at bind, level.
        if (const int cr = m_Skel.Find("clavicle_r"), cl = m_Skel.Find("clavicle_l"); m_TorsoGuard.ChestBone >= 0 && cr >= 0 && cl >= 0) {
            glm::vec3 side = glm::vec3(m_Scratch[(size_t)cr][3]) - glm::vec3(m_Scratch[(size_t)cl][3]);
            side.y = 0.0f;
            if (glm::length(side) > 1e-4f)
                m_TorsoGuard.OutInChest = glm::normalize(glm::inverse(Anim::Rotation(m_Scratch[(size_t)m_TorsoGuard.ChestBone])) * glm::normalize(side));
        }
        auto torso = [&](int node) {
            if (node < 0 || node >= m_Skel.Count()) return false;
            std::string n = m_Skel.Names[(size_t)node];
            std::transform(n.begin(), n.end(), n.begin(), [](unsigned char c) { return (char)std::tolower(c); });
            for (const char* k : {"spine", "pelvis", "clavicle", "root", "breast", "pec"})
                if (n.rfind(k, 0) == 0) return true;
            return false;
        };
        // And the right arm's (the upper arm, the forearm and their helpers; not the hand): the gun's arm kept off it.
        auto rightArm = [&](int node) {
            if (node < 0 || node >= m_Skel.Count()) return false;
            std::string n = m_Skel.Names[(size_t)node];
            std::transform(n.begin(), n.end(), n.begin(), [](unsigned char c) { return (char)std::tolower(c); });
            return (n.rfind("upperarm", 0) == 0 || n.rfind("lowerarm", 0) == 0) && n.size() > 2 && n.compare(n.size() - 2, 2, "_r") == 0;
        };
        m_ArmGuard = Anim::TorsoPoints();
        m_ArmGuard.ChestBone = m_TorsoGuard.ChestBone;
        constexpr float kCell = 0.004f; // one point to a 4 mm cell (the seams' doubled vertices, the dense jacket)
        std::set<std::tuple<int, int, int>> taken, takenArm;
        for (int mi = 0; m_Body && mi < m_Body->MeshCount() && m_TorsoGuard.ChestBone >= 0; ++mi) {
            const ModelMesh& mesh = m_Body->Mesh(mi);
            const auto& pos = mesh.LocalPositions();
            const auto& skin = mesh.Skin();
            if (skin.size() != pos.size()) continue;
            for (size_t v = 0; v < pos.size(); ++v) {
                const SkinInfluence& inf = skin[v];
                int order[MAX_BONE_INFLUENCE];
                for (int k = 0; k < MAX_BONE_INFLUENCE; ++k) order[k] = k;
                std::sort(order, order + MAX_BONE_INFLUENCE, [&](int a, int b) { return inf.Weights[a] > inf.Weights[b]; });
                if (inf.Weights[order[0]] <= 0.0f) continue;
                const int strongest = m_Body->BoneNode((int)inf.Bones[order[0]]);
                const bool isTorso = torso(strongest);
                if (!isTorso && !rightArm(strongest)) continue;
                const glm::vec3 c = pos[v] / kCell;
                if (!(isTorso ? taken : takenArm).insert({(int)std::floor(c.x), (int)std::floor(c.y), (int)std::floor(c.z)}).second) continue;
                Anim::TorsoPoints::Point pt;
                float sum = 0.0f;
                for (int k = 0; k < Anim::TorsoPoints::kInfluences && k < MAX_BONE_INFLUENCE; ++k) {
                    const int i = order[k];
                    const int node = m_Body->BoneNode((int)inf.Bones[i]);
                    if (inf.Weights[i] <= 0.0f || node < 0) break;
                    pt.Bone[k] = node;
                    pt.Local[k] = glm::vec3(m_Body->InverseBindMatrix((int)inf.Bones[i]) * glm::vec4(pos[v], 1.0f));
                    pt.W[k] = inf.Weights[i];
                    sum += inf.Weights[i];
                }
                for (float& w : pt.W) w /= std::max(sum, 1e-6f);
                (isTorso ? m_TorsoGuard : m_ArmGuard).Points.push_back(pt);
            }
        }
        m_TorsoGuard.BuildClusters(m_Scratch);
        m_ArmGuard.BuildClusters(m_Scratch);
        Log::Info("[PlayerBody] torso guard: " + std::to_string(m_TorsoGuard.Points.size()) + " points in " +
                  std::to_string(m_TorsoGuard.Clusters.size()) + " clusters, out (" + std::to_string(m_TorsoGuard.OutInChest.x) + ", " +
                  std::to_string(m_TorsoGuard.OutInChest.y) + ", " + std::to_string(m_TorsoGuard.OutInChest.z) + ") in the chest; right arm " + std::to_string(m_ArmGuard.Points.size()) + " points");
    }
    if (m_HeadBone >= 0) { // the eyes in the head's frame, from where they are at bind (m_Scratch: the bind globals)
        const glm::mat4& head = m_Scratch[(size_t)m_HeadBone];
        m_EyeInHead = glm::vec3(AffineInverse(head) * glm::vec4(Anim::Position(head) + EyeFromHeadAtBind, 1.0f));
        // The right eye: toward the right shoulder from the centre, level.
        const int ul = m_Skel.Find("upperarm_l"), ur = m_Skel.Find("upperarm_r");
        glm::vec3 right(0.0f);
        if (ul >= 0 && ur >= 0) right = Anim::Position(m_Scratch[(size_t)ur]) - Anim::Position(m_Scratch[(size_t)ul]);
        right.y = 0.0f;
        right = glm::length(right) > 1e-4f ? glm::normalize(right) : glm::vec3(0.0f);
        m_AimEyeInHead = glm::vec3(AffineInverse(head) *
                                   glm::vec4(Anim::Position(head) + EyeFromHeadAtBind + right * AimingEyeFromCentre, 1.0f));
    }
    m_HaveEye = false;
    m_EyeOffset = glm::vec3(0.0f);
    m_ArmMap = ArmMap{};
    m_HaveCapsule = false;
    m_HaveLast = false;
    FootstepCount = 0;
    ResetMeters();
    m_Active = true;
    std::cout << "[PlayerBody] Quantum on the player: " << m_Clips.LoadedCount() << " clips bound, " << problems.size()
              << " problem(s)" << std::endl;
    return true;
}

bool PlayerBody::Arm(World& world, AssetLibrary& assets, const WeaponDefinition& weapon, std::string* why, int slot,
                     const WeaponHandGrip* grip) {
    if (!m_Active) {
        if (why) *why = "no body";
        return false;
    }
    if (slot < 0 || slot >= kGunSlots) {
        if (why) *why = "no such gun slot";
        return false;
    }
    if (!m_Guns[slot].Spawn(world, assets, weapon, m_Skel, m_Clips, why, grip)) return false;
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
    player.HeadEyeOffset = glm::vec3(0.0f);
    m_ArmMap = ArmMap{};
    m_Active = false;
    m_Entity = entt::null;
    m_Character.reset();
    m_Body.reset();
}

void PlayerBody::MapArms(const Model& fp) {
    m_ArmMap = ArmMap{};
    m_ArmMap.Fp = &fp;
    const int n = m_Skel.Count();
    for (int s = 0; s < 2; ++s) {
        const char* side = s ? "_r" : "_l";
        const int upper = m_Skel.Find(std::string("upperarm") + side);
        m_ArmMap.Upper[s] = upper;
        m_ArmMap.Lower[s] = m_Skel.Find(std::string("lowerarm") + side);
        m_ArmMap.Hand[s] = m_Skel.Find(std::string("hand") + side);
        if (upper < 0) return;
        if (const int clav = m_Skel.Find(std::string("clavicle") + side); clav >= 0 && m_Skel.Parents[(size_t)upper] == clav)
            m_ArmMap.Clavicle[s] = clav; // the shoulder reaches forward from it
        // The upper arm and everything under it (parents come first), where both rigs have the bone and both skin with it.
        std::vector<char> in((size_t)n, 0);
        for (int i = upper; i < n; ++i) {
            const int p = m_Skel.Parents[(size_t)i];
            if (i != upper && !(p >= 0 && in[(size_t)p])) continue;
            in[(size_t)i] = 1;
            const std::string& name = m_Skel.Names[(size_t)i];
            ArmLink l;
            l.BodyNode = i;
            l.FpNode = fp.NodeIndex(name);
            l.FpBone = fp.BoneId(name);
            const int bodyBone = m_Body->BoneId(name);
            if (l.FpNode < 0 || l.FpBone < 0 || bodyBone < 0) continue;
            l.BodyBind = AffineInverse(m_Body->InverseBindMatrix(bodyBone));
            m_ArmMap.Side[s].push_back(l);
        }
        bool chain[3] = {false, false, false};
        for (const ArmLink& l : m_ArmMap.Side[s]) {
            chain[0] |= l.BodyNode == m_ArmMap.Upper[s];
            chain[1] |= l.BodyNode == m_ArmMap.Lower[s];
            chain[2] |= l.BodyNode == m_ArmMap.Hand[s];
        }
        if (!(chain[0] && chain[1] && chain[2])) {
            Log::Warn("[PlayerBody] the first-person arms don't share the body's arm bones: first person keeps its own arms");
            return;
        }
    }
    m_ArmMap.Valid = true;
    std::cout << "[PlayerBody] one body: " << m_ArmMap.Side[0].size() << " + " << m_ArmMap.Side[1].size()
              << " arm bones taken from the first-person rig" << std::endl;
}

void PlayerBody::SetViewModelScale(float scale) {
    if (m_Body) m_Body->SetViewModelScale(scale);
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

glm::vec4 PlayerBody::SoleHeights(const std::vector<glm::mat4>& globals, const glm::mat4& toWorld, float floorY,
                                  const Anim::IK::GroundQuery* ground) const {
    glm::vec4 out(0.0f);
    for (int f = 0; f < 2; ++f) {
        if (m_Sole[f].empty()) continue;
        const glm::vec3 ankle = glm::vec3(toWorld * glm::vec4(Anim::Position(globals[(size_t)m_FootBone[f]]), 1.0f));
        const glm::vec3 ball = glm::vec3(toWorld * glm::vec4(Anim::Position(globals[(size_t)m_BallBone[f]]), 1.0f));
        glm::vec3 fwd(ball.x - ankle.x, 0.0f, ball.z - ankle.z);
        fwd = glm::length(fwd) > 1e-5f ? glm::normalize(fwd) : glm::vec3(0.0f, 0.0f, 1.0f);
        std::vector<glm::vec3> w;
        w.reserve(m_Sole[f].size());
        float lo = 1e9f, hi = -1e9f;
        for (const SoleVertex& sv : m_Sole[f]) {
            glm::vec4 p(0.0f);
            for (int k = 0; k < 4 && sv.Node[k] >= 0; ++k)
                p += sv.W[k] * (globals[(size_t)sv.Node[k]] * (sv.InvBind[k] * glm::vec4(sv.P, 1.0f)));
            const glm::vec3 pw = glm::vec3(toWorld * glm::vec4(glm::vec3(p), 1.0f));
            const float t = glm::dot(pw - ankle, fwd);
            lo = std::min(lo, t);
            hi = std::max(hi, t);
            w.push_back(pw);
        }
        const float third = (hi - lo) / 3.0f;
        glm::vec3 heel(0.0f, 1e9f, 0.0f), toe(0.0f, 1e9f, 0.0f);
        for (const glm::vec3& pw : w) {
            const float t = glm::dot(pw - ankle, fwd);
            if (t <= lo + third && pw.y < heel.y) heel = pw;
            if (t >= hi - third && pw.y < toe.y) toe = pw;
        }
        auto floorAt = [&](const glm::vec3& at) {
            Anim::IK::GroundHit hit;
            return ground && ground->Probe(at.x, at.z, at.y + 0.5f, hit) ? hit.Height : floorY;
        };
        out[2 * f] = 1000.0f * (heel.y - floorAt(heel));
        out[2 * f + 1] = 1000.0f * (toe.y - floorAt(toe));
    }
    return out;
}

glm::vec4 PlayerBody::SoleHeightsMm() const {
    if (!m_Character) return glm::vec4(0.0f);
    const std::vector<glm::mat4>& g = m_Character->OutputGlobals();
    PlayerGround ground;
    if (m_SoleGrid) {
        ground.Terrain.Grid = m_SoleGrid.get();
        ground.Terrain.TerrainToWorld = glm::translate(glm::mat4(1.0f), m_SoleGridOrigin);
        ground.HaveTerrain = true;
    }
    return SoleHeights(g, m_ToWorld, m_ToWorld[3].y, &ground);
}

glm::vec2 PlayerBody::HeelLiftMm(bool asAnimated) const {
    if (!m_Character || m_FootBone[0] < 0 || m_BallBone[0] < 0 || m_FootBone[1] < 0 || m_BallBone[1] < 0) return glm::vec2(0.0f);
    const std::vector<glm::mat4>& g = asAnimated ? m_Character->GraphGlobals() : m_Character->OutputGlobals();
    glm::vec2 out(0.0f);
    for (int f = 0; f < 2; ++f)
        out[f] = 1000.0f * ((Anim::Position(g[(size_t)m_FootBone[f]]).y - m_AnkleRest[f]) -
                            (Anim::Position(g[(size_t)m_BallBone[f]]).y - m_BallRest[f]));
    return out;
}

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
    // First person ends as V is pressed, not at the crossover: the body relaxes while the camera is still in the head
    // (~0.23 s), so it comes into view in its relaxed stance (it used to blend out of the aim in view, the head and neck
    // swinging back from the cheek weld).
    const bool armed = HandGun().Spawned() && weapon && weapon->Controller;
    const bool drawn = armed && !weapon->Controller->Holstered();
    const bool firstPerson = player.ShowFirstPersonRig() && !player.View.WantsThirdPerson();
    // A pull of the trigger at the hip brings the gun up at once (the shot waits for it: FireHold), not after the shot.
    const bool ready = HandGun().ReadyHold() || weapon && weapon->FireWanted;
    m_AimStance = drawn && (player.Aiming || ready || (firstPerson && !player.Sprinting));
    const Anim::LocomotionGaits& gaits = !drawn ? m_Gaits : m_AimStance ? m_AimGaits : m_RifleGaits;
    player.Gaits = &gaits;
    player.HoldAim = drawn && ready;
    Anim::AnimParams a = Anim::FromPlayerAnimParams(pa);
    // Stopped: the way it last moved, not straight ahead (stopped dead by a post mid-diagonal, the blend snapped to the
    // forward loop in one frame).
    const bool movingNow = pa.Speed > 0.05f;
    if (movingNow) m_LastDirection = a.Direction;
    else a.Direction = m_LastDirection;
    // Armed, the move's heading is turned to, not snapped to: a reversal (strafing left, then right) flipped it 180
    // degrees in one frame while the speed was still above the idle's, and the blend jumped from one strafe loop to the
    // other (the whole body 28 cm). A critically damped follow the short way round (on through the back the way it
    // already turns), quicker at speed; set at once on a start from standing (the idle has no heading to leave).
    {
        const float want = a.Direction;
        if (!drawn || !m_DirLive || (movingNow && m_DirStill > kDirSnapStill)) {
            m_DirNow = want;
            m_DirRate = 0.0f;
        } else if (dt > 0.0f) {
            float err = WrapDegrees(want - m_DirNow);
            if (std::fabs(err) > 150.0f && err * m_DirRate < 0.0f) err += err < 0.0f ? 360.0f : -360.0f;
            const float smooth = glm::mix(kDirSmoothSlow, kDirSmoothFast, std::clamp(pa.Speed / kDirFastSpeed, 0.0f, 1.0f));
            const float omega = 2.0f / smooth, x = omega * dt;
            const float decay = 1.0f / (1.0f + x + 0.48f * x * x + 0.235f * x * x * x);
            const float change = -err; // (now - want)
            const float temp = (m_DirRate + omega * change) * dt;
            m_DirRate = (m_DirRate - omega * temp) * decay;
            m_DirNow = WrapDegrees(want + (change + temp) * decay);
        }
        m_DirLive = true;
        m_DirStill = movingNow ? 0.0f : m_DirStill + std::max(dt, 0.0f);
        a.Direction = m_DirNow;
    }
    a.Grounded = !m_Jumping && (player.Grounded || m_AirTime < 0.12f);
    // First person standing still: the legs and body in the relaxed idle, as the aimed idle is a crouched combat stance
    // (knees bent, chest over the front foot); the chest still turns to the view (the aim layer). Moving keeps the aimed
    // set (it strafes under the view) and its speeds. A shot or the sights keep it too: the camera is the body's eyes,
    // and the combat crouch sits them 13 cm back, 9 cm lower and 4.5 cm right, so each shot pushed the view back and
    // the ready hold's end (1 s later) put it back. Third person: the aimed idle while aiming or just fired, as before.
    const bool fpOnly = m_AimStance && (firstPerson || (!player.Aiming && !ready));
    // Letting go on the ground counts as standing: the stop is then the relaxed set's and ends in the idle it stands in
    // (the aimed stop ended in the combat crouch, and the swap to the relaxed idle after it put the eyes ~15 cm forward
    // with no input).
    const bool standingStill = !crouched && player.WishSpeed < 0.1f && (pa.Speed < 0.1f || player.Grounded);
    m_RelaxedIdle = FirstPersonRelaxedIdle && fpOnly && standingStill;
    a.Stance = m_AimStance && !m_RelaxedIdle ? Anim::AnimStance::Aim : Anim::AnimStance::Relaxed;
    a.UpperAim = m_AimStance;
    a.WishSpeed = player.WishSpeed;
    a.StopDistance = player.StopDistance();
    a.WishDirection = player.WishDirection;
    a.Strafe = player.Strafing;
    a.FacingError = player.FacingError;
    a.GaitSpeed = gaits.GaitCoordinate(pa.Speed, pa.MoveDirection, crouched);
    a.WishGait = gaits.GaitCoordinate(player.WishSpeed, player.Strafing ? player.WishDirection : 0.0f, crouched);

    // The body stands on the capsule in both views: in first person the camera is its eyes (below), never apart from it.
    const glm::vec3 bodyAt = player.Feet;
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
    m_SoleGrid = grid;
    m_SoleGridOrigin = terrainOrigin;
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
        w.Shouldered = player.Aiming; // a hip shot points the gun from the pocket, the head up: no raise to the eye
        w.FirstPerson = player.ShowFirstPersonRig(); // the shoulder raise and cheek weld eased out (a cut popped the gun 28 cm)
        w.ActionLayerWeight = m_ActionLayer >= 0 ? ch.Graph.LayerWeight(m_ActionLayer) : 0.0f;
        w.BodyToWorld = toWorld;
        w.AimPoint = weapon->AimPoint;
        w.AimFrom = weapon->AimFrom;
        w.AimDir = weapon->AimDir;
        w.HaveAimFrom = true;
        HandGun().Drive(w, in.Params, in);
        // A hip shot kicks less than the clips' shouldered one (the stock only in the pocket, no cheek on it: at full
        // weight the 870's muzzle flew up 29 degrees at 11 cm a step).
        static const float hipCut = [this] { // capture tuning: TARTARUS_ANIM_TUNE hiprecoil=<cut>
            const std::string t = Env::Str(Env::Var::AnimTune);
            const size_t k = t.find("hiprecoil=");
            return k != std::string::npos ? std::strtof(t.c_str() + k + 10, nullptr) : HipRecoilCut;
        }();
        if (m_RecoilLayer >= 0) ch.Graph.SetLayerScale(m_RecoilLayer, 1.0f - hipCut * HandGun().HipAimWeight());
        in.FollowLayer = m_ActionLayer; // an onHand clip's gun follows its hand by the action layer's weight
        in.FollowHoldLayer = m_HoldLayer; // and a holdOnHand gun's hold clip, under it
        in.CheekEyeInHead = m_AimEyeInHead;
        in.PocketBone = m_PocketBone;
        {   // the aimed pocket through the aim stance, the carry's at the hip (the hip carry's hands stay as they were)
            const float stance = HandGun().AimStanceWeight();
            in.PocketInBone = glm::mix(m_PocketCarryInBone, m_PocketInBone, stance);
            in.PocketInArm = glm::mix(m_PocketCarryInArm, m_PocketInArm, stance);
        }
        in.PocketArmBone = m_PocketArmBone;
        in.GuardTorso = m_TorsoGuard.Points.empty() ? nullptr : &m_TorsoGuard;
        in.GuardArm = m_ArmGuard.Points.empty() ? nullptr : &m_ArmGuard;
    }
    // One body in first person: the arms take the first-person rig's pose (its gun is the one in these hands). Eased in
    // and out (FirstPersonWeapon::HandoverWeight's times): as the rig goes, the arms keep its last pose in the body's
    // frame and ease from it into their own clips; as it shows, they ease from their own into it.
    in.Arms = nullptr;
    const bool takeLive = weapon && weapon->FirstPersonArms && player.ShowFirstPersonRig();
    if (takeLive) {
        const FirstPersonWeapon& fpw = *weapon->FirstPersonArms;
        const Model* fp = fpw.ArmsModel();
        if (fp && m_ArmMap.Fp != fp) MapArms(*fp);
        if (fp && m_ArmMap.Valid) {
            // The rig's bone b as the body's: where the body's bone must be for its skin to sit where the rig's skin does.
            const glm::mat4 rigToBody = AffineInverse(toWorld) * fpw.RigWorldNow();
            for (int s = 0; s < 2; ++s) {
                Anim::TakenArm& t = m_Taken.Side[s];
                t.Valid = true;
                t.Upper = m_ArmMap.Upper[s];
                t.Clavicle = m_ArmMap.Clavicle[s];
                t.Lower = m_ArmMap.Lower[s];
                t.Hand = m_ArmMap.Hand[s];
                t.Nodes.clear();
                t.Rot.clear();
                t.Pos.clear();
                for (const ArmLink& l : m_ArmMap.Side[s]) {
                    glm::mat4 g(1.0f);
                    if (!fp->NodeModelTransform(l.FpNode, g)) continue;
                    const glm::mat4 m = rigToBody * g * fp->InverseBindMatrix(l.FpBone) * l.BodyBind;
                    t.Nodes.push_back(l.BodyNode);
                    t.Rot.push_back(Anim::Rotation(m));
                    t.Pos.push_back(Anim::Position(m));
                    if (l.BodyNode == t.Hand) t.HandPos = Anim::Position(m);
                    if (l.BodyNode == t.Lower) t.ElbowPos = Anim::Position(m);
                    if (l.BodyNode == t.Upper) t.ShoulderPos = Anim::Position(m);
                }
            }
            m_TakenHeld = true;
            m_Taken.FollowShoulderDegrees = FirstPersonFollowShoulderDegrees;
            m_Taken.MaxLeanDegrees = 30.0f;
            m_Taken.MaxClavicleDegrees = 35.0f;
            {
                const float aim = std::clamp(fpw.AimWeight(), 0.0f, 1.0f);
                m_Taken.ShoulderHold = FirstPersonShoulderHoldHip + (FirstPersonShoulderHoldAim - FirstPersonShoulderHoldHip) * aim;
                m_Taken.ShoulderHoldMax = FirstPersonShoulderHoldMax;
                m_Taken.ReachShiftMax = FirstPersonReachShiftMax;
                m_Taken.RigInModel = Anim::Rotation(rigToBody);
                // The stance's shoulders learned standing still and not turning (the view's yaw rate under 20 deg/s).
                const float yawRate = dt > 0.0f ? std::fabs(WrapDegrees(player.Cam.Yaw - m_HoldLastYaw)) / dt : 0.0f;
                m_HoldLastYaw = player.Cam.Yaw;
                m_Taken.ShoulderRefSettle = player.WishSpeed < 0.1f && in.Params.Speed < 0.1f && yawRate < 20.0f;
                m_Taken.ShoulderRefAim = aim;
                m_Taken.ShoulderRefCrouched = crouched;
                m_Taken.ShoulderRefOwner = reinterpret_cast<std::uintptr_t>(fp);
            }
            // The third-person gun isn't in these hands: its aim correction is off.
            in.AimCorrect = false;
            // Nor do its actions or recoil play on the body: the first-person clip moves these arms, and the third-person
            // clip's upper body (a reload's hunch over the gun) bent the chest up into the camera.
            in.Params.Action = Anim::AnimAction::None;
            in.Params.ActionTime = 0.0f;
            in.Params.Fire = Anim::AnimFire::None;
        }
    }
    {
        const bool live = takeLive && m_TakenHeld;
        if (!(dt > 0.0f)) {
        } else if (live) {
            m_TakenWeight = std::min(1.0f, m_TakenWeight + dt / weapon->FirstPersonArms->HandoverInSeconds());
        } else {
            m_TakenWeight = std::max(0.0f, m_TakenWeight - dt / FirstPersonWeapon::kHandoverOutSeconds);
        }
        if (!m_TakenHeld) m_TakenWeight = 0.0f;
        if (m_TakenWeight <= 0.0f && !live) m_TakenHeld = false;
        if (m_TakenHeld && m_TakenWeight > 0.0f) {
            m_Taken.Weight = m_TakenWeight * m_TakenWeight * (3.0f - 2.0f * m_TakenWeight);
            in.Arms = &m_Taken;
        }
        // Both hands on the gun as the view switches (not a draw or a holster: the gun then goes to or from the hip).
        m_KeepGrip = false;
        m_Taken.KeepGrip = false;
        if (in.Arms && m_Taken.Weight < 1.0f && m_TpGripValid && armed && m_Guns[m_Hand].Spawned() && m_Guns[m_Hand].InHand()) {
            // (Easing out with the rig gone, the controller is the body's: weapon->Controller.)
            const WeaponController* ctl = weapon ? weapon->Controller : nullptr;
            const WeaponAction* act = ctl ? ctl->Timeline().Action() : nullptr;
            const bool stowing = !ctl || ctl->Holstered() || (act && (act->Id == "draw" || act->Id == "holster"));
            glm::mat4 rigHand[2];
            bool haveHands = true;
            for (int s = 0; s < 2 && haveHands; ++s) {
                const Anim::TakenArm& t = m_Taken.Side[s];
                haveHands = false;
                for (size_t k = 0; k < t.Nodes.size() && k < t.Rot.size(); ++k)
                    if (t.Nodes[k] == t.Hand) {
                        rigHand[s] = glm::mat4_cast(t.Rot[k]);
                        rigHand[s][3] = glm::vec4(t.HandPos, 1.0f);
                        haveHands = true;
                    }
            }
            if (takeLive) m_RigGunInBody = AffineInverse(toWorld) * weapon->FirstPersonArms->WeaponWorldRig();
            if (!stowing && haveHands) {
                const glm::mat4 toRight = AffineInverse(rigHand[1]);
                m_Taken.KeepGrip = m_KeepGrip = true;
                m_Taken.LeftInRight = MixRigid(m_TpLeftInRight, toRight * rigHand[0], m_Taken.Weight);
                m_GunInRight = MixRigid(m_TpGunInRight, toRight * m_RigGunInBody, m_Taken.Weight);
            }
        }
    }
    // First person, armed or not: the chest only leans with the view, and the head looks the rest of the way (the camera
    // is at its eyes). Bent to the view's pitch, as the third-person aim bends it, the body folded over at the waist
    // looking down and the camera looked at its own back; with the head level, it looked down onto the shoulders.
    // The aim is the view's own: the third-person gun's (from its muzzle to the aim point) isn't in these hands, and
    // looking straight up the point overhead swung round the muzzle as the chest turned, flipping the aim yaw +-50
    // degrees every frame (the chest and arms twitched).
    if (player.HideThirdPersonHeadFromCamera()) {
        in.Params.AimYaw = WrapDegrees(player.Cam.Yaw - player.FacingYaw);
        in.Params.AimPitch = std::clamp(player.Cam.Pitch, FirstPersonChestPitchDown, FirstPersonChestPitchUp);
        in.HeadLook = true;
        in.HeadLookDir = glm::inverse(glm::mat3(toWorld)) * player.Cam.Front();
    }
    // First person: the upper body upright (the stance's lean off; the chest's pitch down with the view kept).
    {
        const float goal = player.HideThirdPersonHeadFromCamera() && FirstPersonUprightLean >= 0.0f ? 1.0f : 0.0f;
        const float step = dt > 0.0f ? dt / std::max(UprightFadeTime, 1e-3f) : 1.0f;
        m_Upright += std::clamp(goal - m_Upright, -step, step);
        in.UprightWeight = m_Upright * m_Upright * (3.0f - 2.0f * m_Upright); // eased
        in.UprightMaxLeanDegrees = std::max(FirstPersonUprightLean, 0.0f) + std::max(-in.Params.AimPitch, 0.0f);
        // (No allowance for the reach: the upright's lean, and the eyes on it, are the same whatever the rig. Taking the
        // reach off ahead moved the head by it, and the camera with it: ~7.5 cm between a rifle's rig and a pistol's.)
        in.UprightReachLeanDegrees = 0.0f;
    }
    // Standing still: the heels down (the idles stand on their toes).
    {
        const bool still = PlantHeelsStanding && a.Grounded && !crouched && in.Params.Speed < HeelPlantMaxSpeed;
        const float step = dt > 0.0f ? dt / std::max(HeelPlantFadeTime, 1e-3f) : 1.0f;
        m_HeelPlant += std::clamp((still ? 1.0f : 0.0f) - m_HeelPlant, -step, step);
        in.HeelPlant = m_HeelPlant * m_HeelPlant * (3.0f - 2.0f * m_HeelPlant);
        // Moving: each foot's sole on the ground while its clip has it there (the clips sink the toes in a step).
        const bool onGround = SoleContactMoving && a.Grounded && !crouched;
        m_SoleContact += std::clamp((onGround ? 1.0f : 0.0f) - m_SoleContact, -step, step);
        in.SoleContact = m_SoleContact * m_SoleContact * (3.0f - 2.0f * m_SoleContact);
    }
    // The locomotion lean: the body into its acceleration (the speed's change and the turn's pull), in its own frame.
    {
        const glm::vec3 v(player.Velocity.x, 0.0f, player.Velocity.z);
        const bool teleported = m_HaveCapsule && glm::length(player.Feet - m_PrevCapsule) > 1.0f;
        glm::vec3 accel(0.0f);
        if (m_LeanHaveVel && dt > 0.0f && !teleported) accel = (v - m_LeanPrevVel) / dt;
        m_LeanPrevVel = v;
        m_LeanHaveVel = true;
        constexpr float kG = 9.81f;
        if (glm::length(accel) > 2.0f * kG) accel *= 2.0f * kG / glm::length(accel); // a wall met head on, not a body's push
        const glm::vec3 local = glm::transpose(glm::mat3(toWorld)) * accel; // model space (no scale in BodyToWorld)
        static const bool off = Env::Flag(Env::Var::NoLocoLean);
        float scale = off || firstPerson || !a.Grounded ? 0.0f : 1.0f;
        if (m_AimStance) scale *= LeanAimScale;
        if (crouched) scale *= LeanCrouchScale;
        const float fwdDeg = local.z >= 0.0f ? std::min(glm::degrees(std::atan(local.z / kG)) * LeanForwardGain, LeanForwardMaxDegrees)
                                             : std::max(glm::degrees(std::atan(local.z / kG)) * LeanBrakeGain, -LeanBrakeMaxDegrees);
        const float sideDeg = std::clamp(glm::degrees(std::atan(local.x / kG)) * LeanSideGain, -LeanSideMaxDegrees, LeanSideMaxDegrees);
        m_LeanGoal = glm::radians(glm::vec2(sideDeg, fwdDeg)) * scale;
        if (teleported) m_Lean = m_LeanRate = glm::vec2(0.0f);
        else if (dt > 0.0f) {
            // Critically damped toward the goal (its halflife -> the spring's rate).
            const float y = 2.0f * 0.6931472f / std::max(LeanHalflife, 1e-3f);
            const glm::vec2 j0 = m_Lean - m_LeanGoal, j1 = m_LeanRate + j0 * y;
            const float e = std::exp(-y * dt);
            m_Lean = e * (j0 + j1 * dt) + m_LeanGoal;
            m_LeanRate = e * (m_LeanRate - j1 * y * dt);
        }
        in.Lean = m_Lean;
        in.LeanPelvisShare = LeanPelvisShare;
    }
    m_LastParams = in.Params;
    // A teleport (a respawn, a test moving the player): the feet start over where they are (no locks dragged across).
    if (m_HaveCapsule && glm::length(player.Feet - m_PrevCapsule) > 1.0f) ch.Feet.Reset();
    m_PrevCapsule = player.Feet;
    m_HaveCapsule = true;
    m_Steps.clear();
    ch.Update(in);
    m_Body->SetLocalPose(ch.Output(), &ch.OutputGlobals()); // the character's FK, run once, feeds the palette too
    // The reach's lean, for the next frame's upright: followed over ~0.1 s (a step in it is the rig moving, not noise).
    {
        const float target = in.Arms ? ch.ReachLeanDegrees() : 0.0f;
        const float k = dt > 0.0f ? std::exp(-dt / 0.1f) : 0.0f;
        m_ReachLean = target + (m_ReachLean - target) * k;
    }
    // The rig's hip hold from the body's chest: where its shoulders (as the camera alone would put them) must go to hang
    // from the body's (before any reach), less the view model's own framing; in the view's yaw frame, smoothed.
    {
        glm::vec3 goal(0.0f);
        if (in.Arms && takeLive) { // (easing out of a rig no longer shown: no hold to move)
            const glm::vec3 body = glm::vec3(toWorld * glm::vec4(ch.ShouldersBeforeArms(), 1.0f));
            const glm::vec3 rig = glm::vec3(toWorld * glm::vec4((m_Taken.Side[0].ShoulderPos + m_Taken.Side[1].ShoulderPos) * 0.5f, 1.0f)) -
                                  weapon->FirstPersonArms->AnchorApplied();
            const float yaw = glm::radians(player.Cam.Yaw);
            const glm::vec3 forward(std::cos(yaw), 0.0f, std::sin(yaw)), right(-std::sin(yaw), 0.0f, std::cos(yaw));
            const glm::vec3 d = body - rig;
            const WeaponFirstPersonView& fv = weapon->FirstPersonArms->Definition().FirstPerson;
            goal = glm::vec3(glm::dot(d, right), d.y, glm::dot(d, forward)) - (fv.HasBodyFraming ? fv.BodyFraming : FirstPersonAnchorFraming);
        }
        const float k = dt > 0.0f ? std::exp(-dt / std::max(FirstPersonAnchorFollowTime, 1e-3f)) : 0.0f;
        goal *= std::clamp(FirstPersonAnchorWeight, 0.0f, 1.0f);
        m_ChestAnchor = goal + (m_ChestAnchor - goal) * k;
    }
    world.SetWorldPose(m_Entity, bodyAt, glm::quat_cast(glm::mat3(toWorld)));
    // The camera's eyes: the head's, from the capsule's pivot, smoothed (the mocap's jitter off, its bob and lean kept)
    // and kept within reach of the pivot. Player hands it to the camera rig next frame.
    if (m_HeadBone >= 0) {
        // (Arms taken: the head before the chest leaned to reach them; see HeadBeforeArms.)
        const glm::mat4& head = in.Arms ? ch.HeadBeforeArms() : ch.Globals()[(size_t)m_HeadBone];
        const glm::vec3 eye = glm::vec3(toWorld * (head * glm::vec4(m_EyeInHead, 1.0f)));
        glm::vec3 goal = eye - player.Pivot;
        if (const float len = glm::length(goal); len > EyeMaxOffset) goal *= EyeMaxOffset / len;
        if (!m_HaveEye || !(dt > 0.0f)) {
            m_EyeOffset = goal;
        } else { // across quickly (the eyes stay in the head), up and down softer (no step or lean bounces the view)
            const float across = std::exp(-dt / std::max(EyeFollowTime, 1e-3f));
            const float upDown = std::exp(-dt / std::max(EyeFollowTimeVertical, 1e-3f));
            m_EyeOffset = glm::vec3(goal.x + (m_EyeOffset.x - goal.x) * across, goal.y + (m_EyeOffset.y - goal.y) * upDown,
                                    goal.z + (m_EyeOffset.z - goal.z) * across);
        }
        m_HaveEye = true;
        player.HeadEyeOffset = m_EyeOffset;
    }
    // The gun in hand, and the others on their holster slots.
    // (Easing out of the rig's arms: from the rig's gun as last shown, by the arms' weight, so it stays in the hands.)
    if (in.Arms && takeLive) m_RigGunInBody = AffineInverse(toWorld) * weapon->FirstPersonArms->WeaponWorldRig();
    const glm::mat4 rigGunNow = toWorld * m_RigGunInBody;
    // Switching views with the gun in both hands: it rides the right hand as the arms ease (PlayFrame re-places the
    // first-person gun there too: GripGunWorld).
    m_GripGunLive = false;
    if (m_KeepGrip && in.Arms && m_Taken.Side[1].Hand >= 0) {
        m_GripGunWorld = toWorld * ch.Globals()[(size_t)m_Taken.Side[1].Hand] * m_GunInRight;
        m_GripGunLive = true;
    }
    const glm::mat4* heldGun = m_GripGunLive ? &m_GripGunWorld : takeLive ? &weapon->FirstPersonArms->WeaponWorldNow() : &rigGunNow;
    // A second slung gun lies over the first: out from the back only while a primary is slung under it (alone it lies on
    // the back, where the 870 floated 5 cm off it).
    bool primaryOnBack = false;
    for (int slot = 0; slot < kGunSlots; ++slot)
        if (m_Guns[slot].Spawned() && m_Guns[slot].Definition() && m_Guns[slot].Definition()->HolsterSlot == WeaponHolsterSlot::BackPrimary &&
            (slot != m_Hand || !m_Guns[slot].InHand()))
            primaryOnBack = true;
    for (int slot = 0; slot < kGunSlots; ++slot)
        if (m_Guns[slot].Spawned() && m_Guns[slot].Definition()) {
            m_Guns[slot].SetSlingLayer(m_Guns[slot].Definition()->HolsterSlot == WeaponHolsterSlot::BackSecondary && primaryOnBack ? kSlingLayer : 0.0f, dt);
            m_Guns[slot].SetGuardTorso(m_TorsoGuard.Points.empty() ? nullptr : &m_TorsoGuard);
        }
    for (int slot = 0; slot < kGunSlots; ++slot)
        if (m_Guns[slot].Spawned() && (slot != m_Hand || armed))
            m_Guns[slot].Place(world, toWorld, ch.Globals(), player.HideThirdPersonHeadFromCamera(),
                               slot == m_Hand && in.Arms ? heldGun : nullptr,
                               in.Arms && !takeLive && !m_GripGunLive ? in.Arms->Weight : 1.0f);
    // The body's own grip in third person (the hands on the gun, no rig's arms): kept for the next view switch.
    if (!in.Arms && armed && m_Guns[m_Hand].Spawned() && m_Guns[m_Hand].InHand()) {
        const int hl = BoneIndex("hand_l"), hr = BoneIndex("hand_r");
        if (hl >= 0 && hr >= 0) {
            const glm::mat4 toRight = AffineInverse(ch.Globals()[(size_t)hr]);
            m_TpLeftInRight = toRight * ch.Globals()[(size_t)hl];
            m_TpGunInRight = toRight * AffineInverse(toWorld) * m_Guns[m_Hand].GunWorld();
            m_TpGripValid = true;
        }
    } else if (!armed) {
        m_TpGripValid = false;
    }
    // Where the body itself holds the gun in hand (not the rig's place): kept while the rig has it.
    if (armed && m_Guns[m_Hand].Spawned() && !takeLive) {
        m_HandGunHeld = m_Guns[m_Hand].InHand();
        m_HandGunInBody = AffineInverse(toWorld) * m_Guns[m_Hand].GunWorld();
    } else if (!armed) {
        m_HandGunHeld = false;
    }

    // First person: only the head and neck are off the camera (the camera is in the head), collapsed onto the neck's
    // base so the skin closes over there, below and behind the eyes; the shadows keep them. (Collapsed onto the head's
    // own joint, the jaw and chin squeezed into a dome in front of the lens.)
    const bool hide = player.HideThirdPersonHeadFromCamera();
    // One body: the arms holding the first-person gun draw in its view-model depth (the gun is squeezed to the front of
    // the depth range so it never sinks into a wall; at their true depth the hands went behind it, the fingers that
    // wrap it hidden).
    // (Easing out of the rig's pose into third person they are the body's own again: at their true depth.)
    const bool armsViewModel = in.Arms != nullptr && hide;
    if (armsViewModel != m_ArmsViewModel) {
        m_Body->SetViewModelBones(armsViewModel ? std::vector<std::string>{"upperarm_l", "upperarm_r"} : std::vector<std::string>{});
        m_Body->SetViewModelDepth(armsViewModel ? FirstPersonWeapon::ViewModelDepth : 0.0f);
        m_ArmsViewModel = armsViewModel;
    }
    const int hideMode = !hide ? 0 : ArmsView == ArmsViewMode::Rig ? 2 : 1;
    if (hideMode != m_HidingUpper) {
        std::vector<std::string> bones;
        if (hideMode >= 1) bones.push_back("neck_01");
        if (hideMode == 2) bones.insert(bones.end(), {"upperarm_l", "upperarm_r"});
        m_Body->SetCameraHiddenBones(bones, true, true);
        m_HidingUpper = hideMode;
    }

    // Where the feet bear weight (the lower of ankle and ball: the heel, then the toes as it rolls), drawn and as
    // animated; and the ankle and ball themselves.
    auto solePoints = [&](const std::vector<glm::mat4>& globals, glm::vec3 out[2], glm::vec3* ankle, glm::vec3* ball) {
        for (int f = 0; f < 2; ++f) {
            const glm::vec3 a = glm::vec3(toWorld * glm::vec4(Anim::Position(globals[(size_t)m_FootBone[f]]), 1.0f));
            const glm::vec3 b = glm::vec3(toWorld * glm::vec4(Anim::Position(globals[(size_t)m_BallBone[f]]), 1.0f));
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
    solePoints(ch.OutputGlobals(), feet, ankle, ball);
    solePoints(ch.GraphGlobals(), raw, nullptr, nullptr);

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

    // The stride: where the leading clip is between its foot landings, and how fast that goes (from frame to frame: it
    // follows the play rate, the blend and the marker sync alike).
    {
        const float was = m_StridePhase;
        const Anim::ClipSource* lead = ch.Graph.PlayingTransitionClip(0) ? nullptr : ch.Graph.LeadClip(0);
        m_StridePhase = lead && player.Grounded ? lead->Meta().StridePhaseAt(ch.Graph.LeadClipTime(0)) : -1.0f;
        if (m_StridePhase < 0.0f) {
            m_StrideRate = 0.0f;
        } else if (was >= 0.0f && dt > 1e-5f) {
            float d = m_StridePhase - was;
            d -= std::floor(d + 0.5f);
            const float r = std::clamp(d / dt, 0.0f, 4.0f);
            m_StrideRate = m_StrideRate > 0.0f ? m_StrideRate + (r - m_StrideRate) * std::min(1.0f, dt / 0.1f) : r;
        }
    }

    // A turning loop's even turn moves the facing next frame (turn in place: a loop that turns without going anywhere;
    // the Rifle pack's walk and jog loops drift a few degrees a cycle and are not turns). Nothing else does: the input
    // alone moves the body and steers it, as it stops it. A start or a turn clip that carried the capsule along its
    // authored curve kept the keys waiting a second or more (a sideways walk start 2.3 s, a reversal its whole 180),
    // so they play on the spot and the input takes the body where it asks at once.
    m_RootMotion = false;
    if (const Anim::ClipSource* lead = ch.Graph.LeadClip(0)) {
        const Anim::ClipMeta& m = lead->Meta();
        const bool transition = ch.Graph.PlayingTransitionClip(0);
        const bool use = !transition && m.Loop && m.RootMotion.empty() && std::fabs(m.TurnDeg) > 1.0f && m.Speed < 0.5f;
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
                    m_AimStance ? (m_RelaxedIdle ? "aim (relaxed idle)" : "aim") : "relaxed", g.ActionClip.empty() ? "-" : g.ActionClip.c_str(), g.ActionClipTime);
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
    ImGui::Text("lean: forward %.1f deg, side %.1f deg (goal %.1f, %.1f)", glm::degrees(m_Lean.y), glm::degrees(m_Lean.x),
                glm::degrees(m_LeanGoal.y), glm::degrees(m_LeanGoal.x));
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
