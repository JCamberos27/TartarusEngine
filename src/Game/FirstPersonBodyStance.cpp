#include "FirstPersonBody.h"
#include "FirstPersonBodyInternal.h"
#include "FirstPersonBodyContract.h"

#include "Components.h"
#include "IK.h"
#include "Model.h"
#include "World.h"

#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <vector>

using namespace FirstPersonBodyDetail;

// FirstPersonBody: the world twins' armed stance in third person - the shooter's stance the locomotion clips don't have.
// Standing with a gun up, the clips stand square, feet together and knees locked: seen from outside, stiff. Third person
// only (the glide), standing only (it fades out as the body moves), the world twins only (the player's own pieces keep the
// clips' legs).

void FirstPersonBody::ApplyThirdPersonStance(World& world, const FirstPersonBodyComponent& cfg, float dt) {
    // Wanted: armed in third person, and standing (a walk's legs are the clips': it fades out by a slow walk).
    const float speed = glm::length(m_Move);
    const float still = 1.0f - std::clamp((speed - 0.15f) / 0.45f, 0.0f, 1.0f);
    const float want = std::clamp(m_TpGlide, 0.0f, 1.0f) * std::clamp(m_ArmsDrawWeight, 0.0f, 1.0f) * still;
    m_StanceWeight += (want - m_StanceWeight) * std::clamp(dt / 0.2f, 0.0f, 1.0f);
    const float w = FirstPersonBodySmoothStep(std::clamp(m_StanceWeight, 0.0f, 1.0f));
    if (w < 1e-3f || m_Twins.empty()) return;
    auto& reg = world.Registry;
    size_t driver = m_TwinModels.size();
    for (size_t k = 0; k < m_TwinModels.size() && k < m_Pieces.size(); ++k)
        if (m_Pieces[k] == m_Driver && m_TwinModels[k] && k < m_Twins.size() && reg.valid(m_Twins[k])) driver = k;
    if (driver == m_TwinModels.size()) return;
    Model& m = *m_TwinModels[driver];
    thread_local IK::Pose pose;
    thread_local std::vector<int> parents;
    thread_local std::vector<glm::mat4> globals;
    pose = m.AppliedLocalPose();
    if (pose.empty() || (int)pose.size() != m.NodeCount()) return;
    parents.resize(pose.size());
    for (int i = 0; i < (int)pose.size(); ++i) parents[i] = m.NodeParent(i);
    const int pelvis = m.NodeIndex(Bone(FPBody::kBonePelvis)), spine = m.NodeIndex(Bone(FPBody::kBoneSpine[0]));
    int leg[2][3];
    for (int s = 0; s < 2; ++s) {
        leg[s][0] = m.NodeIndex(Bone(FPBody::kBoneThigh[s]));
        leg[s][1] = m.NodeIndex(Bone(FPBody::kBoneCalf[s]));
        leg[s][2] = m.NodeIndex(Bone(FPBody::kBoneFoot[s]));
        if (leg[s][0] < 0 || leg[s][1] < 0 || leg[s][2] < 0) return;
    }
    if (pelvis < 0 || spine < 0 || parents[(size_t)spine] < 0) return;
    const glm::mat4 twinWorld = world.ComposeWorldTransform(m_Twins[driver]);
    const float scale = std::max(glm::length(glm::vec3(twinWorld[0])), 1e-6f); // model units per metre: 1 / scale
    IK::ComputeGlobals(pose, parents, globals);
    glm::vec3 foot[2];
    glm::quat footRot[2];
    for (int s = 0; s < 2; ++s) {
        foot[s] = IK::Position(globals[(size_t)leg[s][2]]);
        footRot[s] = IK::Rotation(globals[(size_t)leg[s][2]]);
    }
    // The hips: down (soft knees) and turned toward the gun side (bladed: the support side's hip ahead), the spine turned
    // back by as much so the chest - and the arms' hold - stays where it was.
    const float blade = glm::radians(cfg.ThirdPersonStanceBlade) * w;
    const float drop = cfg.ThirdPersonStanceDrop * w / scale;
    const glm::vec3 left(1.0f, 0.0f, 0.0f), up(0.0f, 1.0f, 0.0f);
    const glm::quat turn = glm::angleAxis(-blade, up); // (+X is the body's left: a turn to the right)
    {
        const glm::mat4 old = globals[(size_t)pelvis];
        const glm::vec3 p = IK::Position(old) - up * drop;
        glm::mat4 now = glm::translate(glm::mat4(1.0f), p) * glm::mat4_cast(glm::normalize(turn * IK::Rotation(old)));
        for (int c = 0; c < 3; ++c) now[c] *= glm::length(glm::vec3(old[c]));
        const int parent = parents[(size_t)pelvis];
        const glm::mat4 local = parent >= 0 ? glm::inverse(globals[(size_t)parent]) * now : now;
        pose[(size_t)pelvis].T = glm::vec3(local[3]);
        pose[(size_t)pelvis].R = glm::normalize(IK::Rotation(local));
        IK::ComputeGlobals(pose, parents, globals);
        // The spine's first bone back to its old heading (its parent turned under it).
        const glm::quat parentRot = IK::Rotation(globals[(size_t)parents[(size_t)spine]]);
        const glm::quat heading = glm::inverse(turn) * IK::Rotation(globals[(size_t)spine]);
        pose[(size_t)spine].R = glm::normalize(glm::inverse(parentRot) * heading);
        IK::ComputeGlobals(pose, parents, globals);
    }
    // The feet: apart (shoulder width), the support foot ahead and the gun-side foot back, its toes out with the hips.
    const glm::vec3 spread[2] = {left * cfg.ThirdPersonStanceWidth + kForward * cfg.ThirdPersonStanceStagger,
                                 -left * cfg.ThirdPersonStanceWidth - kForward * cfg.ThirdPersonStanceStagger};
    for (int s = 0; s < 2; ++s) {
        const glm::vec3 hip = IK::Position(globals[(size_t)leg[s][0]]);
        const float len = glm::length(IK::Position(globals[(size_t)leg[s][1]]) - hip) +
                          glm::length(IK::Position(globals[(size_t)leg[s][2]]) - IK::Position(globals[(size_t)leg[s][1]]));
        const glm::vec3 target = IK::ClampReach(hip, foot[s] + spread[s] * (w / scale), len * 0.995f);
        const glm::quat rot = s == 1 ? glm::normalize(glm::slerp(glm::quat(1.0f, 0.0f, 0.0f, 0.0f), turn, 0.6f) * footRot[s]) : footRot[s];
        IK::SolveTwoBone(pose, parents, globals, leg[s][0], leg[s][1], leg[s][2], target, &rot, 1.0f);
    }
    m.ApplyLocalPose(pose);
    // Every other twin takes the driver's hips, spine root and legs (one skeleton).
    const IK::Pose& from = m.AppliedLocalPose();
    for (size_t k = 0; k < m_TwinModels.size(); ++k) {
        if (k == driver || !m_TwinModels[k]) continue;
        Model& o = *m_TwinModels[k];
        thread_local IK::Pose other;
        other = o.AppliedLocalPose();
        if (other.empty() || (int)other.size() != o.NodeCount()) continue;
        bool changed = false;
        auto copy = [&](const char* name) {
            if (const int i = m.NodeIndex(Bone(name)), j = o.NodeIndex(Bone(name)); i >= 0 && j >= 0) {
                other[(size_t)j] = from[(size_t)i];
                changed = true;
            }
        };
        copy(FPBody::kBonePelvis);
        copy(FPBody::kBoneSpine[0]);
        for (int s = 0; s < 2; ++s) {
            copy(FPBody::kBoneThigh[s]);
            copy(FPBody::kBoneCalf[s]);
            copy(FPBody::kBoneFoot[s]);
        }
        if (changed) o.ApplyLocalPose(other);
    }
}
