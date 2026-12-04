#include "FirstPersonBody.h"
#include "FirstPersonBodyInternal.h"
#include "Profiler.h"
#include "BodyDebugDraw.h"
#include "AnimatorController.h"
#include "FirstPersonBodyContract.h"
#include "FirstPersonAnimation.h" // FirstPersonAnimatorContract::kTagHidden: the arms rig hidden (unarmed)

#include "Camera.h"
#include "Components.h"
#include "GameModuleAPI.h"
#include "IK.h"
#include "Log.h"
#include "Model.h"
#include "OutfitCoverage.h"
#include "OutfitSystem.h"
#include "PhysicsWorld.h"
#include "Player.h"
#include "SkinHideBuffer.h"
#include "World.h"

#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <map>
#include <tuple>
#include <cstdio>
#include <sstream>

// FirstPersonBody's diagnostics: what the camera sees of the body (the probes the npc tests and the Inspector read) and
// the posture readings (BodyDebug::Info, the motion matching layer's per-bone offsets).

using namespace FirstPersonBodyDetail;

void FirstPersonBody::CaptureMmClip() {
    const Model* m = DriverModel();
    const MotionDatabase* db = m_Mm.Database();
    if (!m || !db) return;
    const auto& bones = db->Stream().Bones();
    if (m_MmLayerNodes.size() != bones.size()) {
        m_MmLayerNodes.assign(bones.size(), -1);
        for (size_t i = 0; i < bones.size(); ++i) m_MmLayerNodes[i] = m->NodeIndex(bones[i]);
    }
    const IK::Pose& pose = m->AppliedLocalPose();
    m_MmClipRot.resize(bones.size());
    for (size_t i = 0; i < bones.size(); ++i) {
        const int n = m_MmLayerNodes[i];
        m_MmClipRot[i] = n >= 0 && n < (int)pose.size() ? pose[(size_t)n].R : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
    }
}
bool FirstPersonBody::TrunkAngles(float (&out)[9]) const {
    const Model* m = DriverModel();
    glm::mat4 p(1.0f);
    glm::quat chest;
    if (!m || !m_HaveBindPosture || !ChestTurn(chest) || !m->NodeTransform(Bone(FPBody::kBonePelvis), p)) return false;
    const glm::quat pelvis = glm::normalize(IK::Rotation(p) * glm::inverse(m_BindPelvis));
    const auto angles = [](const glm::quat& q, float* o) { // yaw (+ toward the body's right), roll (+ toward its left), pitch (+ forward)
        const glm::vec3 f = q * kForward, u = q * glm::vec3(0.0f, 1.0f, 0.0f);
        o[0] = glm::degrees(std::atan2(glm::dot(f, kRight), glm::dot(f, kForward)));
        o[1] = glm::degrees(std::atan2(glm::dot(u, -kRight), u.y));
        o[2] = glm::degrees(std::atan2(glm::dot(u, kForward), u.y));
    };
    angles(pelvis, out);
    angles(chest, out + 3);
    angles(glm::normalize(glm::inverse(pelvis) * chest), out + 6);
    return true;
}
void FirstPersonBody::PostureMetrics(const World& world, const Camera& camera, float dt) {
    BodyDebug::Snapshot& d = BodyDebug::Info();
    if (dt > 0.0f && m_HaveMetricYaw) d.BodyYawRateDeg = glm::degrees(FirstPersonBodyWrapAngle(m_Yaw - m_MetricYaw)) / dt;
    m_MetricYaw = m_Yaw;
    m_HaveMetricYaw = true;
    const Model* m = DriverModel();
    if (!m || !world.Registry.valid(m_Body)) return;
    TrunkAngles(d.TrunkDeg);
    if (m_Mm.Active() && m_MmClipRot.size() == m_MmLayerNodes.size() && m_Mm.Database()) {
        const IK::Pose& pose = m->AppliedLocalPose();
        d.LayerDeg.resize(m_MmLayerNodes.size());
        for (size_t i = 0; i < m_MmLayerNodes.size(); ++i) {
            const int n = m_MmLayerNodes[i];
            d.LayerDeg[i] = n >= 0 && n < (int)pose.size() ? glm::degrees(MotionMath::QuatAngle(m_MmClipRot[i], pose[(size_t)n].R)) : 0.0f;
        }
        d.LayerBones = &m_Mm.Database()->Stream().Bones();
    }
    glm::quat chest;
    if (ChestTurn(chest)) {
        const glm::vec3 up = chest * glm::vec3(0.0f, 1.0f, 0.0f);
        d.ChestPitchDeg = glm::degrees(std::atan2(glm::dot(up, kForward), up.y));
        d.ChestRollDeg = glm::degrees(std::atan2(glm::dot(up, -kRight), up.y));
        glm::mat4 h(1.0f);
        if (m_HeadNode >= 0 && m->NodeTransform(m->NodeName(m_HeadNode), h)) {
            // The head's turn off the bind pose, in the chest's frame (the chest's own turn taken out).
            const glm::quat head = glm::normalize(IK::Rotation(h) * glm::inverse(m_BindHead));
            const glm::vec3 hu = glm::inverse(chest) * (head * glm::vec3(0.0f, 1.0f, 0.0f));
            d.HeadPitchDeg = glm::degrees(std::atan2(glm::dot(hu, kForward), hu.y));
            const glm::vec3 hw = head * glm::vec3(0.0f, 1.0f, 0.0f);
            d.HeadWorldPitchDeg = glm::degrees(std::atan2(glm::dot(hw, kForward), hw.y));
        }
    }
    const float scale = std::max(world.Registry.get<TransformComponent>(m_Body).Scale.y, 1e-3f);
    const glm::quat yaw = YawRotation(m_Yaw);
    for (int s = 0; s < 2; ++s) {
        glm::mat4 hand(1.0f), sh(1.0f);
        if (!m->NodeTransform(Bone(FPBody::kBoneHand[s]), hand) || !m->NodeTransform(Bone(FPBody::kBoneUpperArm[s]), sh)) continue;
        d.HandOverShoulder[s] = scale * (hand[3].y - sh[3].y);
        const glm::vec3 handWorld = m_Feet + yaw * (scale * glm::vec3(hand[3]));
        const glm::vec3 toHand = handWorld - camera.Position;
        d.HandToEye[s] = glm::length(toHand);
        d.HandInView[s] = d.HandToEye[s] < 0.8f && d.HandToEye[s] > 1e-4f &&
                          glm::dot(toHand / d.HandToEye[s], camera.Front()) > std::cos(glm::radians(35.0f));
    }
    if (glm::mat4 pv(1.0f); m->NodeTransform(Bone(FPBody::kBonePelvis), pv)) d.PelvisHeight = scale * pv[3].y;
    glm::mat4 fl(1.0f), fr(1.0f);
    if (m->NodeTransform(Bone(FPBody::kBoneFoot[0]), fl) && m->NodeTransform(Bone(FPBody::kBoneFoot[1]), fr))
        d.FeetGap = scale * glm::dot(glm::vec3(fl[3]) - glm::vec3(fr[3]), -kRight);
}
// Which of the body's pieces the camera actually sees nearest the eye, and the bone that moves it there. Every
// piece is skinned on the CPU with this frame's pose and put through the renderer's own hides (Camera Hidden
// Bones, Near Hide, clothing's head, sleeve and collar masks); what's left
// inside the view's frustum (the world's FOV, or the view-model pass's for the arms) is measured. Overlay
// only: the Inspector's readout, and a log line whenever something is within 12 cm of the eye.
void FirstPersonBody::CameraProbe(World& world, const Camera& camera, float viewModelFov, float dt) {
    auto& reg = world.Registry;
    const glm::vec3 eye = camera.Position, f = camera.Front(), r = camera.Right(), u = camera.Up();
    constexpr float kAspect = 16.0f / 9.0f, kClose = 0.12f;
    glm::vec3 flatRight(r.x, 0.0f, r.z);
    flatRight = glm::dot(flatRight, flatRight) > 1e-8f ? glm::normalize(flatRight) : glm::vec3(1.0f, 0.0f, 0.0f);
    auto bit = [](const std::uint32_t (&bits)[16], int b) { return b >= 0 && b < 16 * 32 && ((bits[b >> 5] >> (b & 31)) & 1u) != 0u; };

    float bestDepth = 1e9f, bestDist = 0.0f;
    int bestBone = -1, close = 0;
    size_t bestPiece = 0;
    bool bestViewModel = false;
    int cutNear = 0, cutCollar = 0, cutBones = 0, cutHead = 0;
    const auto inView = [&](const glm::vec3& d, bool viewModel) {
        const float z = glm::dot(d, f);
        if (z <= 0.01f) return false;
        const float tanHalf = std::tan(glm::radians(viewModel ? viewModelFov : camera.Fov) * 0.5f);
        return std::abs(glm::dot(d, u)) <= z * tanHalf && std::abs(glm::dot(d, r)) <= z * tanHalf * kAspect;
    };
    for (size_t k = 0; k < m_Pieces.size() && k < m_Models.size(); ++k) {
        const entt::entity e = m_Pieces[k];
        if (!m_Models[k] || !reg.valid(e) || reg.all_of<InactiveTag>(e)) continue;
        const auto* rc = reg.try_get<RenderableComponent>(e);
        const auto* tag = reg.try_get<PlayerBodyTag>(e);
        if (!rc || !tag || rc->CastShadows == RenderableComponent::ShadowCasting::ShadowsOnly) continue;
        if (tag->CameraHidden) { // a Hidden Part (the head): what of it is in the view is a cut you see into
            const Model& hm = *m_Models[k];
            const glm::mat4 hw = world.ComposeWorldTransform(e);
            for (int mi = 0; mi < hm.MeshCount(); ++mi)
                for (const ModelMesh::SkinVertex& v : hm.MeshSkinVertices(mi)) {
                    glm::mat4 skin(0.0f);
                    float total = 0.0f;
                    for (int i = 0; i < MAX_BONE_INFLUENCE; ++i)
                        if (v.BoneIDs[i] >= 0) { skin += hm.FinalBoneMatrix(v.BoneIDs[i]) * v.Weights[i]; total += v.Weights[i]; }
                    if (total > 1e-4f && inView(glm::vec3(hw * skin * glm::vec4(v.Position, 1.0f)) - eye, false)) ++cutHead;
                }
            continue;
        }
        const Model& m = *m_Models[k];
        const glm::mat4 pieceWorld = world.ComposeWorldTransform(e);
        const bool pieceViewModel = reg.all_of<ViewModelTag>(e) && viewModelFov > 0.0f;
        const std::vector<std::uint8_t>* collar = tag->CollarBits.get();
        size_t vertexIndex = 0; // across the sub-meshes, as the collar's bits count them
        for (int mi = 0; mi < m.MeshCount(); ++mi) {
            for (const ModelMesh::SkinVertex& v : m.MeshSkinVertices(mi)) {
                const bool inCollar = collar && vertexIndex < collar->size() && (*collar)[vertexIndex];
                ++vertexIndex;
                glm::mat4 skin(0.0f);
                float total = 0.0f, hideBones = 0.0f, head = 0.0f, sleeve = 0.0f, top = 0.0f;
                int bone = -1;
                for (int i = 0; i < MAX_BONE_INFLUENCE; ++i) {
                    const int b = v.BoneIDs[i];
                    if (b < 0) continue;
                    const float w = v.Weights[i];
                    skin += m.FinalBoneMatrix(b) * w;
                    total += w;
                    for (int h = 0; h < 8 && tag->CameraHideBones[h] >= 0; ++h)
                        if (tag->CameraHideBones[h] == b) hideBones += w;
                    if (bit(tag->HeadBones, b)) head += w;
                    if (bit(tag->SleeveBones, b)) sleeve += w;
                    if (w > top) { top = w; bone = b; }
                }
                if (total <= 1e-4f) continue;
                const glm::vec3 p = glm::vec3(pieceWorld * skin * glm::vec4(v.Position, 1.0f));
                const glm::vec3 d = p - eye;
                // Skin mostly on a Hidden Bone is collapsed to a point (Model::SetHiddenNodes): nothing is drawn there.
                if (glm::length(glm::vec3(skin[0])) < 0.5f * total) {
                    if (!pieceViewModel && inView(d, false)) ++cutBones;
                    continue;
                }
                // Which pass draws it, and so which hides and which FOV apply (SceneRenderer).
                const bool sleeveInViewModel = tag->SleevesInViewModel && sleeve > 0.5f;
                const bool viewModel = pieceViewModel || sleeveInViewModel;
                if (!viewModel) {
                    if (inCollar || hideBones > 0.5f) { if (inView(d, false)) ++cutCollar; continue; }
                    if (tag->HasHeadBones && head > 0.5f) { if (inView(d, false)) ++cutHead; continue; }
                    if (tag->SleevesHidden && sleeve > 0.5f) continue;
                }
                if (pieceViewModel) {
                    // The arms piece: drawn whole in the view-model pass.
                } else if (sleeveInViewModel) {
                    if (glm::dot(d, d) < tag->NearHide * tag->NearHide) { if (inView(d, true)) ++cutNear; continue; }
                } else if (FirstPersonBodyNearHidden(p, eye, flatRight, tag->NearHide, tag->NearHideWidth)) {
                    if (inView(d, false)) ++cutNear;
                    continue;
                }
                const float z = glm::dot(d, f);
                if (z <= 0.0f) continue;
                const float tanHalf = std::tan(glm::radians(viewModel ? viewModelFov : camera.Fov) * 0.5f);
                if (std::abs(glm::dot(d, u)) > z * tanHalf || std::abs(glm::dot(d, r)) > z * tanHalf * kAspect) continue;
                if (z < kClose) ++close;
                if (z < bestDepth) {
                    bestDepth = z; bestDist = glm::length(d); bestBone = bone; bestPiece = k; bestViewModel = viewModel;
                }
            }
        }
    }

    auto& info = BodyDebug::Info();
    info.ProbeCutNear = cutNear;
    info.ProbeCutCollar = cutCollar;
    info.ProbeCutBones = cutBones;
    info.ProbeCutHead = cutHead;
    info.ProbeDepth = bestDepth < 1e8f ? bestDepth : 0.0f;
    info.ProbePiece.clear();
    info.ProbeBone.clear();
    if (bestDepth >= 1e8f) return;
    const Model& m = *m_Models[bestPiece];
    for (int i = 0; i < m.NodeCount(); ++i)
        if (m.BoneId(m.NodeName(i)) == bestBone) { info.ProbeBone = m.NodeName(i); break; }
    if (reg.all_of<NameComponent>(m_Pieces[bestPiece])) info.ProbePiece = reg.get<NameComponent>(m_Pieces[bestPiece]).Name;
    info.ProbeViewModel = bestViewModel;
    // A line while something is close, at most five a second (and at once for anything nearer than the last).
    m_ProbeLogTimer -= dt;
    if (bestDepth < kClose && (m_ProbeLogTimer <= 0.0f || bestDepth < m_ProbeLogged - 0.01f)) {
        char line[320];
        std::snprintf(line, sizeof(line),
                      "Camera probe: '%s' in view %.1f cm ahead of the eye (%.1f cm away), mostly moved by '%s', %d vertices within %.0f cm - %s pass.",
                      info.ProbePiece.c_str(), bestDepth * 100.0f, bestDist * 100.0f, info.ProbeBone.c_str(), close, kClose * 100.0f,
                      bestViewModel ? "view-model" : "world");
        Log::Info(line);
        m_ProbeLogTimer = 0.2f;
        m_ProbeLogged = bestDepth;
    }
    if (m_ProbeLogTimer <= 0.0f) m_ProbeLogged = 1e9f;
}
