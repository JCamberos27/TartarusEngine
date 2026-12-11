// FirstPersonWeapon: the gun's working parts worked in code over the clips (trigger, hammer, cylinder, the index
// finger on the trigger), the empty gun's lock, and the rig survey for tools.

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

std::string FirstPersonWeapon::DescribeRig() const {
    std::string out;
    char line[256];
    const auto moved = [&](const char* what, const WeaponClipBinding& b, const std::vector<LocalTRS>& bind, const Model& m) {
        if (!b.Valid()) return;
        const float len = b.Clip()->Length();
        std::vector<LocalTRS> first = bind, pose = bind;
        b.Apply(0.0f, first);
        std::vector<float> mm(first.size(), 0.0f), deg(first.size(), 0.0f);
        for (int k = 1; k <= 60; ++k) {
            pose = bind;
            b.Apply(len * (float)k / 60.0f, pose);
            for (size_t i = 0; i < pose.size(); ++i) {
                mm[i] = std::max(mm[i], 1000.0f * glm::length(pose[i].T - first[i].T));
                deg[i] = std::max(deg[i], glm::degrees(2.0f * std::acos(std::clamp(std::fabs(glm::dot(pose[i].R, first[i].R)), 0.0f, 1.0f))));
            }
        }
        std::snprintf(line, sizeof(line), "  %s (%.2f s):", what, len);
        out += line;
        for (size_t i = 0; i < mm.size(); ++i)
            if (mm[i] > 0.5f || deg[i] > 1.0f) {
                std::snprintf(line, sizeof(line), " %s %.0fmm/%.0fdeg;", m.NodeName((int)i).c_str(), mm[i], deg[i]);
                out += line;
            }
        out += '\n';
    };
    if (m_Weapon) {
        out += "weapon nodes:";
        for (int i = 0; i < m_Weapon->NodeCount(); ++i) out += " " + m_Weapon->NodeName(i);
        out += '\n';
    }
    if (m_Arms) {
        out += "arms finger nodes:";
        for (int i = 0; i < m_Arms->NodeCount(); ++i) {
            std::string n = m_Arms->NodeName(i), low = n;
            for (char& ch : low) ch = (char)std::tolower((unsigned char)ch);
            if (low.find("index") != std::string::npos || low.find("finger") != std::string::npos || low.find("thumb") != std::string::npos)
                out += " " + n + "(bone " + std::to_string(m_Arms->NodeBoneId(i)) + ", parent " +
                       (m_Arms->NodeParent(i) >= 0 ? m_Arms->NodeName(m_Arms->NodeParent(i)) : std::string("-")) + ")";
        }
        out += '\n';
    }
    // In the action ids' order, not their hashes'.
    std::vector<const ActionClips*> byId;
    for (const auto& [key, c] : m_Actions) byId.push_back(&c);
    std::sort(byId.begin(), byId.end(), [](const ActionClips* a, const ActionClips* b) { return a->Id < b->Id; });
    for (const ActionClips* cp : byId) {
        const ActionClips& c = *cp;
        const std::string& id = c.Id;
        if (m_Weapon) moved((id + " weapon").c_str(), c.Weapon, m_WeaponBind, *m_Weapon);
        if (m_Weapon) moved((id + " last shot").c_str(), c.LastShot, m_WeaponBind, *m_Weapon);
        if (m_Arms) moved((id + " arms").c_str(), c.Arms, m_ArmsBind, *m_Arms);
    }
    if (m_Arms && m_IdleClip.Valid()) moved("idle arms", m_IdleClip, m_ArmsBind, *m_Arms);
    // The working parts through each clip that moves them, against the gun's bind pose (the idle's gun): every 1/30 s,
    // mm along their travel and degrees turned.
    if (m_Weapon) {
        for (const ActionClips* cp : byId) {
            const ActionClips& c = *cp;
            const std::string& id = c.Id;
            for (const WeaponClipBinding* b : {&c.Weapon, &c.LastShot}) {
                if (!b->Valid()) continue;
                const float len = b->Clip()->Length();
                for (const char* part : {"Hammer", "Trigger", "Cylinder", "Slide"}) {
                    const int n = m_Weapon->NodeIndex(part);
                    if (n < 0) continue;
                    std::string row;
                    float most = 0.0f;
                    for (float t = 0.0f; t <= len + 1e-4f; t += 1.0f / 30.0f) {
                        std::vector<LocalTRS> pose = m_WeaponBind;
                        b->Apply(t, pose);
                        const LocalTRS& a = pose[(size_t)n];
                        const LocalTRS& r = m_WeaponBind[(size_t)n];
                        const float deg = glm::degrees(2.0f * std::acos(std::clamp(std::fabs(glm::dot(a.R, r.R)), 0.0f, 1.0f)));
                        const float mm = 1000.0f * glm::length(a.T - r.T);
                        most = std::max(most, std::max(deg, mm));
                        std::snprintf(line, sizeof(line), " %.0f", mm > 0.5f ? mm : deg);
                        row += line;
                    }
                    if (most < 0.5f) continue;
                    std::snprintf(line, sizeof(line), "  curve %s%s %s (%s):", id.c_str(), b == &c.LastShot ? " last shot" : "", part,
                                  std::string(part) == "Slide" ? "mm" : "deg");
                    out += line + row + '\n';
                }
            }
        }
    }
    return out;
}

namespace {
float AngleOf(const glm::quat& q) { return 2.0f * std::acos(std::clamp(std::fabs(q.w), 0.0f, 1.0f)); }
int NodeNamed(const Model& m, const char* want) { // case-insensitive
    for (int i = 0; i < m.NodeCount(); ++i) {
        const std::string& n = m.NodeName(i);
        if (n.size() == std::strlen(want) &&
            std::equal(n.begin(), n.end(), want, [](char a, char b) { return std::tolower((unsigned char)a) == std::tolower((unsigned char)b); }))
            return i;
    }
    return -1;
}
} // namespace

void FirstPersonWeapon::FindMechanics() {
    m_Mech.TriggerNode = m_Mech.HammerNode = m_Mech.CylinderNode = -1;
    m_Mech.TriggerFull = m_Mech.HammerCock = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
    m_Mech.CylinderStep = 0.0f;
    m_Mech.TriggerPull = 0.0f;
    m_Mech.HammerFall = m_Mech.CylinderIndex = 1.0f;
    m_Mech.CylinderTurns = 0;
    m_Mech.Action = nullptr;
    m_Mech.WasPulling = false;
    m_HaveHandover = m_HandoverFromBody = false;
    m_Handover = 0.0f;
    m_Mech.HammerBack = 0.0f;
    m_Mech.WeaponParents.assign((size_t)m_Weapon->NodeCount(), -1);
    for (int i = 0; i < m_Weapon->NodeCount(); ++i) m_Mech.WeaponParents[(size_t)i] = m_Weapon->NodeParent(i);
    const char* index[3] = {"index_01_r", "index_02_r", "index_03_r"};
    for (int k = 0; k < 3; ++k) m_Mech.IndexNodes[k] = m_Arms->NodeIndex(index[k]);
    if (m_Mech.IndexNodes[2] >= 0) { // the distal joint's length taken as the middle one's (no end bone); the pad 0.6 along it
        const LocalTRS& d = m_ArmsBind[(size_t)m_Mech.IndexNodes[2]];
        m_Mech.IndexPad = glm::inverse(d.R) * d.T * 0.6f;
    }
    const int trigger = NodeNamed(*m_Weapon, "trigger");
    const int hammer = m_Def.Fire.Cylinder ? NodeNamed(*m_Weapon, "hammer") : -1;
    const int cylinder = m_Def.Fire.Cylinder ? NodeNamed(*m_Weapon, "cylinder") : -1;
    const auto fit = m_Actions.find(kFire);
    const WeaponClipBinding* fire = fit != m_Actions.end() && fit->second.Weapon.Valid() ? &fit->second.Weapon : nullptr;
    // Each part's furthest turn from its rest over the fire clip (the full pull, the full cock); the cylinder's turn from
    // the clip's first frame to its last (a chamber).
    float most[2] = {0.0f, 0.0f};
    if (fire) {
        const float len = fire->Clip()->Length();
        std::vector<LocalTRS> pose;
        glm::quat cylFirst(1.0f, 0.0f, 0.0f, 0.0f);
        for (int k = 0; k <= 120; ++k) {
            pose = m_WeaponBind;
            fire->Apply(len * (float)k / 120.0f, pose);
            const int parts[2] = {trigger, hammer};
            glm::quat* full[2] = {&m_Mech.TriggerFull, &m_Mech.HammerCock};
            for (int p = 0; p < 2; ++p) {
                if (parts[p] < 0) continue;
                const glm::quat d = glm::normalize(glm::inverse(m_WeaponBind[(size_t)parts[p]].R) * pose[(size_t)parts[p]].R);
                if (AngleOf(d) > most[p]) {
                    most[p] = AngleOf(d);
                    *full[p] = d;
                }
            }
            if (cylinder >= 0 && k == 0) cylFirst = pose[(size_t)cylinder].R;
            if (cylinder >= 0 && k == 120) {
                glm::quat step = glm::normalize(glm::inverse(cylFirst) * pose[(size_t)cylinder].R);
                if (step.w < 0.0f) step = -step;
                const float a = AngleOf(step);
                if (a > glm::radians(10.0f)) {
                    m_Mech.CylinderStep = a;
                    m_Mech.CylinderAxis = glm::normalize(glm::vec3(step.x, step.y, step.z));
                }
            }
        }
    }
    if (trigger >= 0 && most[0] > glm::radians(2.0f)) m_Mech.TriggerNode = trigger;
    else if (trigger >= 0) {
        // The fire clip leaves the trigger alone (the 870): a pull about the gun's side axis, the blade's foot going back.
        m_Weapon->SetLocalPose(m_WeaponBind);
        glm::mat4 muzzle(1.0f), trig(1.0f);
        if (m_Weapon->NodeTransform(m_Def.Muzzle.Bone, muzzle) && m_Weapon->NodeModelTransform(trigger, trig)) {
            muzzle = muzzle * m_Def.Muzzle.Offset.Matrix();
            const glm::vec3 bore = -glm::normalize(glm::vec3(muzzle[2])), up = glm::normalize(glm::vec3(muzzle[1]));
            glm::vec3 side = glm::normalize(glm::cross(bore, up));
            // A point under the pivot must go rearward (against the bore) for a positive turn about `side`.
            if (glm::dot(glm::cross(side, -up), -bore) < 0.0f) side = -side;
            const glm::vec3 local = glm::normalize(glm::inverse(glm::mat3(trig)) * side);
            m_Mech.TriggerFull = glm::angleAxis(glm::radians(WeaponMechanics::kTriggerFallbackDegrees), local);
            m_Mech.TriggerNode = trigger;
        }
    }
    if (hammer >= 0 && most[1] > glm::radians(5.0f)) m_Mech.HammerNode = hammer;
    if (m_Mech.CylinderStep > 0.0f) m_Mech.CylinderNode = cylinder;
}

void FirstPersonWeapon::StepMechanics(const WeaponInput& input, float dt) {
    const WeaponActionTimeline& tl = m_Controller.Timeline();
    const int shots = m_Controller.ShotsThisStep();
    // The finger is on the trigger at the ready (or firing): held fire holds it back.
    const bool ready = !m_Controller.Holstered() && (!tl.Playing() || tl.Is("fire"));
    // A double action (WeaponFire::DoubleActionPull): the pull's own clock is the controller's; the trigger draws the
    // hammer back and turns the cylinder before the round goes.
    const bool doubleAction = m_Def.Fire.DoubleActionPull > 0.0f;
    // A pull on an empty gun: the trigger goes back all the same, and a double action works the hammer and cylinder.
    bool dry = false;
    if (doubleAction) {
        for (const WeaponEventRecord& e : m_Controller.Events()) dry = dry || e.Event == "dry_fire";
    } else {
        dry = shots == 0 && ready && input.FirePressed && m_Controller.Ammo().Total() == 0;
    }
    const float target = ready && input.FireHeld ? 1.0f : 0.0f;
    m_Mech.HammerBack = doubleAction ? m_Controller.Hammer() : 0.0f;
    // A reload that empties the cylinder starts it from its own pose again. Its rounds hang off the cylinder, and a
    // turn kept under the reload clip would swing the one in the hand round the cylinder's axis, away from the fingers
    // (a whole number of chambers: the closed cylinder looks the same either way).
    const WeaponAction* doing = tl.Action();
    if (m_Mech.CylinderNode >= 0 && doing && doing != m_Mech.Action &&
        std::any_of(doing->Events.begin(), doing->Events.end(), [](const WeaponEvent& e) { return e.Name == "mag_out"; })) {
        m_Mech.CylinderTurns = 0;
        m_Mech.CylinderIndex = 1.0f;
    }
    m_Mech.Action = doing;
    if (shots > 0 || dry) m_Mech.TriggerPull = 1.0f;
    else if (doubleAction && m_Controller.Pulling()) m_Mech.TriggerPull = std::max(m_Mech.TriggerPull, m_Mech.HammerBack);
    else if (m_Mech.TriggerPull < target) m_Mech.TriggerPull = std::min(target, m_Mech.TriggerPull + dt / WeaponMechanics::kTriggerPressSeconds);
    else m_Mech.TriggerPull = std::max(target, m_Mech.TriggerPull - dt / WeaponMechanics::kTriggerReleaseSeconds);
    if (doubleAction) {
        // The cylinder indexes as the pull starts and is locked by the let-off (WeaponMechanics::kCylinderLockShare of the pull).
        const bool started = m_Controller.Pulling() && !m_Mech.WasPulling;
        m_Mech.WasPulling = m_Controller.Pulling();
        if (started && m_Mech.CylinderNode >= 0) {
            const bool unfinished = m_Mech.CylinderIndex >= 0.0f && m_Mech.CylinderIndex < CylinderIndexSeconds();
            m_Mech.CylinderTurns = (m_Mech.CylinderTurns + (unfinished ? 1 : 0)) % 6 + 1;
            m_Mech.CylinderIndex = 0.0f;
        } else if (m_Mech.CylinderIndex >= 0.0f) {
            m_Mech.CylinderIndex = std::min(m_Mech.CylinderIndex + dt, 1.0f);
        }
        if (shots > 0 || dry) m_Mech.HammerFall = 0.0f;
        else m_Mech.HammerFall = std::min(1.0f, m_Mech.HammerFall + dt / WeaponMechanics::kHammerFallSeconds);
    } else if (shots > 0 || dry) {
        m_Mech.HammerFall = 0.0f;
        if (m_Mech.CylinderNode >= 0) {
            const bool unfinished = m_Mech.CylinderIndex < CylinderIndexSeconds(); // a turn cut short finishes
            m_Mech.CylinderTurns = (m_Mech.CylinderTurns + (unfinished ? 1 : 0)) % 6 + 1;
            m_Mech.CylinderIndex = -1.0f;
        }
    } else {
        m_Mech.HammerFall = std::min(1.0f, m_Mech.HammerFall + dt / WeaponMechanics::kHammerFallSeconds);
        // The cylinder turns as the trigger comes forward (the shot was on the press), and stays turned.
        if (m_Mech.CylinderIndex < 0.0f) {
            if (m_Mech.TriggerPull < WeaponMechanics::kCylinderIndexPull) m_Mech.CylinderIndex = 0.0f;
        } else {
            m_Mech.CylinderIndex = std::min(m_Mech.CylinderIndex + dt, 1.0f);
        }
    }
}

void FirstPersonWeapon::WorkMechanics(StringId action, const ActionClips* armsAc, float clipTime) {
    const bool ready = action.Empty() || action == kFire;
    const float pull = Smooth01(m_Mech.TriggerPull);
    // The cylinder: every chamber turned so far on top of whatever the clip does with it (a fire clip's own pull-turn
    // dropped: it starts on its hammer fall, the turn already made).
    m_Mech.CylinderShown = -1.0f;
    if (m_Mech.CylinderNode >= 0) {
        LocalTRS& c = m_WeaponPose[(size_t)m_Mech.CylinderNode];
        if (action == kFire) c.R = m_WeaponBind[(size_t)m_Mech.CylinderNode].R;
        const float index = m_Mech.CylinderIndex < 0.0f ? 0.0f
                                                    : RevolverCylinderIndex(m_Mech.CylinderIndex, CylinderIndexSeconds(),
                                                                            glm::radians(WeaponMechanics::kCylinderOvertravelDegrees) / m_Mech.CylinderStep);
        const float turned = ((float)m_Mech.CylinderTurns - 1.0f + index) * m_Mech.CylinderStep;
        const float a = m_Mech.CylinderTurns > 0 ? turned : 0.0f;
        c.R = glm::normalize(c.R * glm::angleAxis(a, m_Mech.CylinderAxis));
        m_Mech.CylinderShown = glm::degrees(a);
    }
    m_Mech.HammerShown = -1.0f;
    if (m_Mech.HammerNode >= 0) {
        LocalTRS& h = m_WeaponPose[(size_t)m_Mech.HammerNode];
        // Back as far as the trigger has drawn it (a double action's pull), or falling from full cock after the let-off.
        const float back = std::max(m_Mech.HammerBack, m_Mech.HammerFall < 1.0f ? 1.0f - Smooth01(m_Mech.HammerFall) : 0.0f);
        if (back > 0.0f && ready)
            h.R = glm::normalize(m_WeaponBind[(size_t)m_Mech.HammerNode].R * glm::slerp(glm::quat(1.0f, 0.0f, 0.0f, 0.0f), m_Mech.HammerCock, back));
        m_Mech.HammerShown = glm::degrees(AngleOf(glm::inverse(m_WeaponBind[(size_t)m_Mech.HammerNode].R) * h.R));
    }
    m_Mech.FingerCurl = m_Mech.FingerOff = 0.0f;
    if (m_Mech.TriggerNode < 0 || !ready) return;
    const size_t t = (size_t)m_Mech.TriggerNode;
    const LocalTRS trigRest = m_WeaponBind[t]; // forward: where the finger's own pose has it (a fire clip's pull is replaced)
    m_WeaponPose[t].R = glm::normalize(m_WeaponBind[t].R * glm::slerp(glm::quat(1.0f, 0.0f, 0.0f, 0.0f), m_Mech.TriggerFull, pull));
    if (m_Mech.IndexNodes[0] < 0 || m_Mech.IndexNodes[1] < 0 || m_Mech.IndexNodes[2] < 0 || m_SocketNode < 0) return;
    // The finger: the fire clip's own twitch taken out (each clip keyed its own, from none to a 24 degree flick a round),
    // so every gun's finger is the trigger's.
    if (action == kFire && armsAc && armsAc->Arms.Valid()) {
        m_Scratch = m_ArmsBind;
        armsAc->Arms.Apply(0.0f, m_Scratch);
        std::vector<glm::quat> first(3);
        for (int k = 0; k < 3; ++k) first[k] = m_Scratch[(size_t)m_Mech.IndexNodes[k]].R;
        m_Scratch = m_ArmsBind;
        armsAc->Arms.Apply(clipTime, m_Scratch);
        for (int k = 0; k < 3; ++k) {
            LocalTRS& j = m_ArmsPose[(size_t)m_Mech.IndexNodes[k]];
            j.R = glm::normalize(j.R * glm::inverse(m_Scratch[(size_t)m_Mech.IndexNodes[k]].R) * first[k]);
        }
    }
    if (pull <= 1e-4f) return;
    // Where the trigger carries the pad: the gun hung in the arms' frame as PoseRig hangs it, the trigger at the clips'
    // rest and as pulled.
    m_ArmsGlobals.resize(m_ArmsPose.size());
    Anim::IK::RefreshGlobals(m_ArmsPose, m_ArmsParents, m_ArmsGlobals, 0);
    const glm::mat4 toArms = m_ArmsGlobals[(size_t)m_SocketNode] * m_Def.FirstPerson.Mount.Matrix() *
                             glm::inverse(ModelOf(m_WeaponPose, m_Mech.WeaponParents, m_WeaponRootNode));
    const int tp = m_Mech.WeaponParents[t];
    const glm::mat4 parent = tp >= 0 ? ModelOf(m_WeaponPose, m_Mech.WeaponParents, tp) : glm::mat4(1.0f);
    const glm::mat4 carry = toArms * parent * m_WeaponPose[t].ToMatrix() * glm::inverse(parent * trigRest.ToMatrix()) * glm::inverse(toArms);
    const size_t d = (size_t)m_Mech.IndexNodes[2];
    const auto pad = [&] { return glm::vec3(m_ArmsGlobals[d] * glm::vec4(m_Mech.IndexPad, 1.0f)); };
    const glm::vec3 target = glm::vec3(carry * glm::vec4(pad(), 1.0f));
    std::vector<glm::quat> before(3);
    for (int k = 0; k < 3; ++k) before[k] = m_ArmsPose[(size_t)m_Mech.IndexNodes[k]].R;
    // Cyclic coordinate descent, the tip joint first; the knuckle takes a third of its share (it is the stiff one).
    for (int it = 0; it < 4; ++it) {
        for (int k = 2; k >= 0; --k) {
            const size_t j = (size_t)m_Mech.IndexNodes[k];
            const glm::vec3 at(m_ArmsGlobals[j][3]);
            const glm::vec3 a = pad() - at, b = target - at;
            if (glm::length(a) < 1e-5f || glm::length(b) < 1e-5f) continue;
            glm::quat turn = glm::rotation(glm::normalize(a), glm::normalize(b));
            if (k == 0) turn = glm::slerp(glm::quat(1.0f, 0.0f, 0.0f, 0.0f), turn, 0.35f);
            const int p = m_ArmsParents[j];
            const glm::quat parentR = p >= 0 ? RotationOf(m_ArmsGlobals[(size_t)p]) : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
            m_ArmsPose[j].R = glm::normalize(glm::inverse(parentR) * turn * parentR * m_ArmsPose[j].R);
            Anim::IK::RefreshGlobals(m_ArmsPose, m_ArmsParents, m_ArmsGlobals, (int)j);
        }
        if (glm::length(pad() - target) < 1e-4f) break;
    }
    m_Mech.FingerOff = 1000.0f * glm::length(pad() - target);
    for (int k = 0; k < 3; ++k) m_Mech.FingerCurl += glm::degrees(AngleOf(glm::inverse(before[k]) * m_ArmsPose[(size_t)m_Mech.IndexNodes[k]].R));
}

void FirstPersonWeapon::FindLockedNodes() {
    m_Mech.Locked.clear();
    const auto it = m_Actions.find(kFire);
    if (it == m_Actions.end() || !it->second.LastShot.Valid()) return;
    std::vector<LocalTRS> open = m_WeaponBind, home = m_WeaponBind;
    it->second.LastShot.Apply(it->second.LastShot.Clip()->Length(), open);
    if (it->second.Weapon.Valid()) it->second.Weapon.Apply(it->second.Weapon.Clip()->Length(), home);
    for (size_t i = 0; i < open.size() && i < home.size(); ++i) {
        WeaponLockedNode k;
        k.Node = (int)i;
        k.Rest = home[i];
        k.Open = open[i];
        const glm::vec3 d = open[i].T - home[i].T;
        k.Travel = glm::length(d);
        if (k.Travel > 1e-6f) k.Dir = d / k.Travel;
        k.Turn = 2.0f * std::acos(std::clamp(std::fabs(glm::dot(open[i].R, home[i].R)), 0.0f, 1.0f));
        // Moved more than a millimetre or a degree: a part the lock holds (the slide, the slide stop, the hammer).
        if (k.Travel < 0.001f) k.Travel = 0.0f;
        if (k.Turn < glm::radians(1.0f)) k.Turn = 0.0f;
        if (k.Travel > 0.0f || k.Turn > 0.0f) m_Mech.Locked.push_back(k);
    }
    // The one that travels furthest first (the slide: the SlideOpen meter).
    std::sort(m_Mech.Locked.begin(), m_Mech.Locked.end(), [](const WeaponLockedNode& a, const WeaponLockedNode& b) { return a.Travel > b.Travel; });
}

void FirstPersonWeapon::HoldOpen() {
    for (const WeaponLockedNode& k : m_Mech.Locked) {
        if (k.Node < 0 || (size_t)k.Node >= m_WeaponPose.size()) continue;
        LocalTRS& p = m_WeaponPose[(size_t)k.Node];
        if (k.Travel > 0.0f) {
            const float t = glm::dot(p.T - k.Rest.T, k.Dir);
            if (t < k.Travel) p.T += k.Dir * (k.Travel - t);
        }
        if (k.Turn > 0.0f) {
            const float a = 2.0f * std::acos(std::clamp(std::fabs(glm::dot(p.R, k.Rest.R)), 0.0f, 1.0f));
            if (a < k.Turn) p.R = k.Open.R;
        }
    }
}

float RevolverCylinderIndex(float t, float seconds, float overtravel) {
    if (!(t > 0.0f)) return 0.0f;
    if (!(seconds > 0.0f)) return 1.0f;
    const float p = t / seconds;
    if (p < 1.0f) {
        const float a = 0.3f, top = 1.0f / (1.0f - 0.5f * a); // speed ramps up over [0, a], then holds: 1 at p = 1
        return p < a ? top * p * p / (2.0f * a) : top * (p - 0.5f * a);
    }
    // At the stop: carried past it by the turn's own speed, back off the stop, and still.
    const float s = t - seconds;
    if (s > 0.12f) return 1.0f;
    return 1.0f + overtravel * std::exp(-s / 0.018f) * std::cos(2.0f * glm::pi<float>() * s / 0.05f);
}
