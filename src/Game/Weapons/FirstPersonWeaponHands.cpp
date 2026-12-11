// FirstPersonWeapon: the hands on the gun (regrip): where each hand sits in the gun socket's frame, the two-bone IK
// that puts it back after the poses blend, and the grip measured for the third-person body.

#include "FirstPersonWeapon.h"
#include "FirstPersonWeaponInternal.h"

#include "Renderer/Resources/AssetLibrary.h"
#include "Components.h"
#include "Core/Paths.h"
#include "Log.h"
#include "PhysicsTypes.h"
#include "PhysicsWorld.h"
#include "Renderer/Model.h"
#include "Animation/AnimIK.h"
#include "World.h"
#include "RotationMath.h"

#include <glm/gtc/matrix_transform.hpp>

#include <chrono>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtx/quaternion.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>

using namespace FpwDetail;

glm::mat4 WeaponHandInSocket(const std::vector<LocalTRS>& pose, const std::vector<int>& parents, int socket, int hand) {
    return glm::inverse(ModelOf(pose, parents, socket)) * ModelOf(pose, parents, hand);
}

float WeaponLockHand(std::vector<LocalTRS>& pose, const std::vector<int>& parents, std::vector<glm::mat4>& globals, int socket,
                     int upper, int lower, int hand, const glm::mat4& handInSocket, float* after) {
    globals.resize(pose.size());
    Anim::IK::RefreshGlobals(pose, parents, globals, 0);
    const glm::mat4 target = globals[(size_t)socket] * handInSocket;
    const float off = glm::length(glm::vec3(globals[(size_t)hand][3]) - glm::vec3(target[3]));
    const glm::quat rot = RotationOf(target);
    Anim::IK::SolveTwoBone(pose, parents, globals, upper, lower, hand, glm::vec3(target[3]), &rot, 1.0f);
    if (after) *after = glm::length(glm::vec3(ModelOf(pose, parents, hand)[3]) - glm::vec3(target[3]));
    return off;
}

glm::mat4 FirstPersonWeapon::GunInView(const std::vector<LocalTRS>& pose) const {
    if (m_SocketNode < 0 || m_AnchorNode < 0 || pose.size() != m_ArmsParents.size()) return glm::mat4(1.0f);
    glm::mat4 gun = ModelOf(pose, m_ArmsParents, m_SocketNode);
    gun[3] -= glm::vec4(glm::vec3(ModelOf(pose, m_ArmsParents, m_AnchorNode)[3]), 0.0f);
    // The hold's turn, model -> camera: RigWorld's in the old framing (the default), without its moves. With OldFraming
    // off RigWorld also turns by the posed anchor bone; that turn isn't in here (the view would follow it only roughly).
    const WeaponFirstPersonView& v = m_Def.FirstPerson;
    glm::mat4 turn = v.View.Matrix();
    if (OldFraming && v.HasHipFraming) turn = turn * glm::mat4_cast(QuaternionFromEulerYXZ(v.HipFramingRotation));
    turn[3] = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
    return turn * gun;
}

FirstPersonWeapon::HandsOnGun FirstPersonWeapon::HandsInSocket(const std::vector<LocalTRS>& pose) const {
    HandsOnGun h;
    if (m_SocketNode < 0 || m_HandLNode < 0 || m_HandRNode < 0 || pose.size() != m_ArmsParents.size()) return h;
    h.L = WeaponHandInSocket(pose, m_ArmsParents, m_SocketNode, m_HandLNode);
    h.R = WeaponHandInSocket(pose, m_ArmsParents, m_SocketNode, m_HandRNode);
    return h;
}

void FirstPersonWeapon::LockHands(const HandsOnGun& want) {
    m_HandSlip = m_HandResidual = glm::vec2(0.0f);
    if (m_SocketNode < 0 || m_ArmsParents.size() != m_ArmsPose.size()) return;
    const int chains[2][3] = {{m_UpperLNode, m_LowerLNode, m_HandLNode}, {m_UpperRNode, m_LowerRNode, m_HandRNode}};
    const glm::mat4* rel[2] = {&want.L, &want.R};
    for (int s = 0; s < 2; ++s)
        if (chains[s][0] >= 0 && chains[s][1] >= 0 && chains[s][2] >= 0)
            m_HandSlip[s] = WeaponLockHand(m_ArmsPose, m_ArmsParents, m_ArmsGlobals, m_SocketNode, chains[s][0], chains[s][1],
                                           chains[s][2], *rel[s], &m_HandResidual[s]);
}

void FirstPersonWeapon::MeasureHandGrip() {
    // The arms as posed now (the idle's first frame), the gun at rest: each hand in the gun's frame, each finger in its hand's.
    m_HandGrip = WeaponHandGrip{};
    const int gripNode = m_Weapon->NodeIndex(m_Def.LeftHandGrip.Bone);
    if (m_HandLNode < 0 || m_HandRNode < 0 || gripNode < 0) return;
    m_Weapon->SetLocalPose(m_WeaponBind);
    glm::mat4 socket(1.0f), root(1.0f), grip(1.0f), handL(1.0f), handR(1.0f);
    m_Arms->NodeModelTransform(m_SocketNode, socket);
    m_Arms->NodeModelTransform(m_HandLNode, handL);
    m_Arms->NodeModelTransform(m_HandRNode, handR);
    m_Weapon->NodeModelTransform(m_WeaponRootNode, root);
    m_Weapon->NodeModelTransform(gripNode, grip);
    const glm::mat4 rootInArms = socket * m_Def.FirstPerson.Mount.Matrix(); // the gun's root node, as PresentPose hangs it
    const glm::mat4 gripInArms = rootInArms * glm::inverse(root) * grip;
    m_HandGrip.RightInRoot = glm::inverse(rootInArms) * handR;
    m_HandGrip.LeftInGrip = glm::inverse(gripInArms) * handL;
    const int hands[2] = {m_HandLNode, m_HandRNode};
    for (int s = 0; s < 2; ++s) {
        glm::mat4 hand(1.0f);
        m_Arms->NodeModelTransform(hands[s], hand);
        const glm::mat3 hr(hand);
        const glm::quat handRot = glm::normalize(glm::quat_cast(glm::mat3(glm::normalize(hr[0]), glm::normalize(hr[1]), glm::normalize(hr[2]))));
        for (int n = hands[s] + 1; n < m_Arms->NodeCount(); ++n) {
            int up = m_Arms->NodeParent(n);
            while (up > hands[s]) up = m_Arms->NodeParent(up);
            if (up != hands[s]) continue;
            glm::mat4 m(1.0f);
            m_Arms->NodeModelTransform(n, m);
            const glm::mat3 r(m);
            const glm::quat q = glm::normalize(glm::quat_cast(glm::mat3(glm::normalize(r[0]), glm::normalize(r[1]), glm::normalize(r[2]))));
            m_HandGrip.Fingers[s].push_back({m_Arms->NodeName(n), glm::normalize(glm::inverse(handRot) * q)});
        }
    }
    m_HandGrip.Valid = true;
}

float FirstPersonWeapon::RightGripError() const {
    if (!m_Spawned || !m_Arms || m_HandRNode < 0 || m_SocketNode < 0) return -1.0f;
    glm::mat4 socket(1.0f), hand(1.0f);
    if (!m_Arms->NodeModelTransform(m_SocketNode, socket) || !m_Arms->NodeModelTransform(m_HandRNode, hand)) return -1.0f;
    return glm::length(glm::vec3(glm::inverse(socket) * hand[3]) - m_GripRef);
}
