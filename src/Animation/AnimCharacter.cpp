#include "AnimCharacter.h"

#include "Jobs.h"

#include <algorithm>
#include <cmath>

namespace Anim {

// How straight a taken arm may get (IK::ClampReach's limit): past it the shoulder moves for the hand first.
constexpr float kReachMost = 0.995f;

bool AnimCharacter::Init(const Skeleton& skel, const AnimGraphDef& graph, const ClipProvider& clips,
                         const HelperBoneSolver* helpers, std::vector<std::string>* problems) {
    m_Skel = &skel;
    m_Helpers = helpers;
    m_Pose = skel.Bind;
    m_Globals.resize((size_t)skel.Count());
    LocalToModel(skel, m_Pose, m_Globals);
    m_GraphGlobals = m_OutGlobals = m_Globals; // the bind pose, until the first Update
    m_HaveFeet = Feet.Setup(skel);
    LeftArm = IK::LimbChain::Find(skel, "upperarm_l", "lowerarm_l", "hand_l");
    RightArm = IK::LimbChain::Find(skel, "upperarm_r", "lowerarm_r", "hand_r");
    m_Spine.clear();
    for (const char* name : {"spine_01", "spine_02", "spine_03", "spine_04", "spine_05"})
        if (const int b = skel.Find(name); b >= 0) m_Spine.push_back(b);
    m_Neck.clear();
    for (const char* name : {"neck_01", "neck_02", "head"})
        if (const int b = skel.Find(name); b >= 0) m_Neck.push_back(b);
    if (!m_Neck.empty()) m_HeadBindRot = Rotation(m_Globals[(size_t)m_Neck.back()]);
    // The weld's bend: the upper chest and the neck below the head (a bend from the chest up, not a kink at the neck).
    m_NeckOnly.clear();
    if (!m_Spine.empty() && !m_Neck.empty()) m_NeckOnly.push_back(m_Spine.back());
    m_NeckOnly.insert(m_NeckOnly.end(), m_Neck.begin(), m_Neck.end() - (m_Neck.empty() ? 0 : 1));
    m_HeadOnly.assign(m_Neck.empty() ? m_Neck.end() : m_Neck.end() - 1, m_Neck.end());
    m_NeckSaved.assign(m_NeckOnly.size() + m_HeadOnly.size(), glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
    return Graph.Bind(graph, skel, clips, problems);
}

void AnimCharacter::Update(const AnimFrameInput& in) {
    if (!m_Skel) return;
    m_Dt = in.Dt;
    Graph.Update(in.Dt, in.Params, m_Pose);
    m_GraphPose = m_Pose;
    LocalToModel(*m_Skel, m_Pose, m_Globals);
    m_GraphGlobals = m_Globals; // (assigned into the buffer Init sized: no allocation)
    // Foot IK eases out as the feet leave the ground and back in on landing: the pelvis drop held on a rock's rim or a
    // slope would otherwise vanish in one frame (the whole body and the gun jumping with it).
    constexpr float kFootFadeSeconds = 0.15f;
    const float footGoal = in.FootIK && m_HaveFeet && in.Ground ? 1.0f : 0.0f;
    if (m_FootWeight < 0.0f) m_FootWeight = footGoal; // the first frame: as it stands
    m_FootWeight += std::clamp(footGoal - m_FootWeight, -in.Dt / kFootFadeSeconds, in.Dt / kFootFadeSeconds);
    if (m_FootWeight <= 0.0f && footGoal <= 0.0f && m_HaveFeet) Feet.Reset(); // fully off: start over where it lands
    if (m_FootWeight > 0.0f && m_HaveFeet && in.Ground) {
        IK::FootGroundingInput g;
        g.Weight = m_FootWeight;
        g.Contact[0] = Graph.FootContact(0) > 0.5f;
        g.Contact[1] = Graph.FootContact(1) > 0.5f;
        g.StrideScale = Graph.StrideWarp();
        g.HeelPlant = in.HeelPlant;
        g.SoleContact = in.SoleContact;
        const glm::vec3 v(in.VelocityWorld.x, 0.0f, in.VelocityWorld.z);
        g.VelocityDirWorld = glm::length(v) > 1e-3f ? glm::normalize(v) : glm::vec3(0.0f);
        Feet.Solve(*m_Skel, m_Pose, m_Globals, in.ModelToWorld, in.Ground, g, in.Dt);
    }
    if (Graph.CarryCount() > 0) Graph.ApplyCarries(m_Pose, m_Globals);
    RaiseGun(in);
    AimCorrect(in);
    CheekWeld(in); // after the gun is placed and before the hands: the upper chest may bend, the hands then go to the gun
    m_ButtGap = in.ButtMeasure && RightArm.Valid() && in.CheekBone >= 0 && in.CheekBone < m_Skel->Count()
                    ? glm::vec3(m_Globals[(size_t)in.CheekBone] * glm::vec4(in.ButtOnBone, 1.0f)) - Position(m_Globals[(size_t)RightArm.Upper])
                    : glm::vec3(0.0f);
    if (in.RightHandIK && RightArm.Valid() && in.RightHandTargetBone >= 0 && in.RightHandTargetBone < m_Skel->Count()) {
        const float w = std::clamp(in.RightHandWeight, 0.0f, 1.0f);
        glm::mat4 target = m_Globals[(size_t)in.RightHandTargetBone] * in.RightHandTargetOffset;
        if (in.RightHandTargetMix > 0.0f && in.RightHandTargetBone2 >= 0 && in.RightHandTargetBone2 < m_Skel->Count()) {
            const float s = std::min(in.RightHandTargetMix, 1.0f);
            const glm::mat4 a = m_Globals[(size_t)in.RightHandTargetBone] * in.RightHandRoot1;
            const glm::mat4 b = m_Globals[(size_t)in.RightHandTargetBone2] * in.RightHandRoot2;
            glm::mat4 root = glm::mat4_cast(glm::slerp(Rotation(a), Rotation(b), s));
            root[3] = glm::vec4(glm::mix(Position(a), Position(b), s), 1.0f);
            target = root * in.RightHandGrip;
        }
        if (w > 0.0f) IK::SolveLimbToTarget(*m_Skel, m_Pose, m_Globals, RightArm, target, w);
    }
    if (in.LeftHandIK && LeftArm.Valid()) {
        float w = std::clamp(in.LeftHandWeight, 0.0f, 1.0f);
        if (in.LeftHandClipCurve) w *= Graph.LeftHandIKWeight();
        const bool onBone = in.LeftHandTargetBone >= 0 && in.LeftHandTargetBone < m_Skel->Count();
        const glm::mat4 target = onBone ? m_Globals[(size_t)in.LeftHandTargetBone] * in.LeftHandTargetOffset : in.LeftHandTarget;
        if (w > 0.0f && in.LeftHandReachDegrees > 0.0f) ReachShoulder(LeftArm, Position(target), w, in.LeftHandReachDegrees);
        if (w > 0.0f) IK::SolveLimbToTarget(*m_Skel, m_Pose, m_Globals, LeftArm, target, w);
    }
    for (const AnimFrameInput::Fingers& fg : in.HandFingers) SetFingers(fg);
    m_TakenHandError[0] = m_TakenHandError[1] = m_TakenElbowError[0] = m_TakenElbowError[1] = -1.0f;
    m_ShoulderShift[0] = m_ShoulderShift[1] = -1.0f;
    m_TakenReachShift[0] = m_TakenReachShift[1] = -1.0f; // (TakeArms sets them when the arms are taken)
    if (in.UprightWeight > 0.0f) Straighten(in);
    if (in.HeadLook) HeadLook(in);
    if (!m_Neck.empty()) m_HeadBeforeArms = m_Globals[(size_t)m_Neck.back()];
    if (in.Arms) {
        glm::vec3 mid(0.0f);
        int n = 0;
        for (const TakenArm& a : in.Arms->Side)
            if (a.Valid && a.Upper >= 0 && a.Upper < m_Skel->Count()) mid += Position(m_Globals[(size_t)a.Upper]), ++n;
        m_ShouldersBeforeArms = n ? mid / (float)n : glm::vec3(0.0f);
    }
    m_ReachLean = 0.0f;
    if (in.Arms && in.Arms->Weight > 0.0f) {
        const float before = SpineLean();
        TakeArms(*in.Arms);
        m_ReachLean = glm::degrees(SpineLean() - before);
    }
    if (in.Helpers && m_Helpers) m_Helpers->Apply(*m_Skel, m_Pose);
    // The final pose's forward kinematics, once: the skinning palette, the foot meters and the bone queries all read it.
    LocalToModel(*m_Skel, m_Pose, m_OutGlobals);
}

namespace {
bool OwnStateOnly(const CharacterUpdate& u) { return !u.Input->Ground || u.Input->Ground->ThreadSafe(); }
} // namespace

void UpdateCharacters(const CharacterUpdate* items, size_t count) {
    // Under this many, the jobs cost more than they save (a character is ~50 us; handing out work is a few).
    constexpr size_t kMinParallel = 4;
    size_t parallel = 0;
    for (size_t i = 0; i < count; ++i) parallel += OwnStateOnly(items[i]) ? 1 : 0;
    if (parallel < kMinParallel || Jobs::ThreadCount() <= 1) {
        for (size_t i = 0; i < count; ++i) items[i].Character->Update(*items[i].Input);
        return;
    }
    Jobs::ParallelForRange(count, 2, [&](size_t begin, size_t end) {
        for (size_t i = begin; i < end; ++i)
            if (OwnStateOnly(items[i])) items[i].Character->Update(*items[i].Input);
    });
    for (size_t i = 0; i < count; ++i)
        if (!OwnStateOnly(items[i])) items[i].Character->Update(*items[i].Input);
}

float AnimCharacter::SpineLean() const {
    if (m_Spine.empty() || m_Neck.empty()) return 0.0f;
    const glm::vec3 d = Position(m_Globals[(size_t)m_Neck.back()]) - Position(m_Globals[(size_t)m_Spine.front()]);
    return std::atan2(d.z, d.y);
}

void AnimCharacter::ReachShoulder(const IK::LimbChain& arm, const glm::vec3& target, float weight, float maxDegrees) {
    const std::vector<int>& parents = m_Skel->Parents;
    const int clavicle = parents[(size_t)arm.Upper];
    if (clavicle < 0) return;
    const glm::vec3 clav = Position(m_Globals[(size_t)clavicle]), shoulder = Position(m_Globals[(size_t)arm.Upper]);
    const float reach = glm::length(Position(m_Globals[(size_t)arm.Lower]) - shoulder) +
                        glm::length(Position(m_Globals[(size_t)arm.End]) - Position(m_Globals[(size_t)arm.Lower]));
    const glm::vec3 d = target - shoulder;
    const float len = glm::length(d);
    const float miss = len - reach * 0.97f; // an arm just short of straight
    if (miss <= 0.0f || len < 1e-6f) return;
    const glm::vec3 from = shoulder - clav, to = shoulder + d / len * miss - clav;
    if (glm::length(from) < 1e-4f || glm::length(to) < 1e-4f) return;
    glm::quat turn = IK::RotationBetween(glm::normalize(from), glm::normalize(to));
    if (turn.w < 0.0f) turn = -turn;
    const float angle = 2.0f * std::acos(std::clamp(turn.w, -1.0f, 1.0f)), most = glm::radians(maxDegrees);
    if (angle > most && angle > 1e-6f) turn = glm::slerp(glm::quat(1.0f, 0.0f, 0.0f, 0.0f), turn, most / angle);
    IK::TurnBone(m_Pose, parents, m_Globals, clavicle, glm::slerp(glm::quat(1.0f, 0.0f, 0.0f, 0.0f), turn, weight));
}

void AnimCharacter::SetFingers(const AnimFrameInput::Fingers& fg) {
    const float w = std::clamp(fg.Weight, 0.0f, 1.0f);
    if (w <= 0.0f || !fg.Nodes || !fg.InHand || fg.Nodes->size() != fg.InHand->size() || fg.Hand < 0 || fg.Hand >= m_Skel->Count())
        return;
    const std::vector<int>& parents = m_Skel->Parents;
    const glm::quat hand = Rotation(m_Globals[(size_t)fg.Hand]);
    for (size_t k = 0; k < fg.Nodes->size(); ++k) {
        const int n = (*fg.Nodes)[k];
        if (n < 0 || n >= m_Skel->Count() || parents[(size_t)n] < 0) continue;
        const glm::mat4& parent = m_Globals[(size_t)parents[(size_t)n]];
        const glm::quat local = glm::normalize(glm::inverse(Rotation(parent)) * hand * (*fg.InHand)[k]);
        LocalTRS& l = m_Pose[(size_t)n];
        l.R = glm::normalize(glm::slerp(l.R, local, w));
        m_Globals[(size_t)n] = parent * l.ToMatrix();
    }
}

void AnimCharacter::CheekWeld(const AnimFrameInput& in) {
    m_CheekGap[0] = m_CheekGap[1] = -1.0f;
    m_CheekRoll = 0.0f;
    const float w = std::clamp(in.CheekWeight, 0.0f, 1.0f);
    if (!in.CheekWeld || w <= 0.0f || m_NeckOnly.empty() || m_HeadOnly.empty() || in.CheekBone < 0 || in.CheekBone >= m_Skel->Count())
        return;
    const std::vector<int>& parents = m_Skel->Parents;
    const int head = m_HeadOnly.front();
    const glm::mat4 sight = m_Globals[(size_t)in.CheekBone] * in.CheekSightOffset;
    const glm::vec3 s = Position(sight);
    if (glm::length(glm::vec3(sight[2])) < 1e-6f) return;
    const glm::vec3 f = -glm::normalize(glm::vec3(sight[2])); // down the sights
    auto eye = [&] { return glm::vec3(m_Globals[(size_t)head] * glm::vec4(in.CheekEyeInHead, 1.0f)); };
    auto gap = [&](const glm::vec3& e) { glm::vec3 d = e - s; return glm::length(d - f * glm::dot(d, f)); };
    m_CheekGap[0] = gap(eye());
    {
        const glm::vec3 d = eye() - s;
        m_CheekVec = d - f * glm::dot(d, f);
    }
    auto chainBone = [&](size_t k) { return k < m_NeckOnly.size() ? m_NeckOnly[k] : m_HeadOnly[k - m_NeckOnly.size()]; };
    for (size_t k = 0; k < m_NeckSaved.size(); ++k) m_NeckSaved[k] = m_Pose[(size_t)chainBone(k)].R;
    auto angleOf = [](glm::quat q) { return 2.0f * std::acos(std::clamp(std::fabs(q.w), 0.0f, 1.0f)); };
    auto capped = [&](glm::quat q, float most) {
        if (q.w < 0.0f) q = -q;
        const float a = angleOf(q);
        return a > most && a > 1e-6f ? glm::slerp(glm::quat(1.0f, 0.0f, 0.0f, 0.0f), q, most / a) : q;
    };
    const float neckMost = glm::radians(std::max(in.CheekNeckMaxDegrees, 0.0f));
    const float faceMost = glm::radians(std::max(in.CheekFaceMaxDegrees, 0.0f));
    const float faceSlack = glm::radians(std::max(in.CheekFaceSlackDegrees, 0.0f));
    glm::quat neckTurn(1.0f, 0.0f, 0.0f, 0.0f), faceTurn(1.0f, 0.0f, 0.0f, 0.0f);
    // Passes of face then eye, and the face once more last (the bend turns it with the neck).
    for (int pass = 0; pass < 8; ++pass) {
        // The face along the sights (the head alone; the eyes are in front of its joint, so this moves them too).
        const glm::vec3 face = Rotation(m_Globals[(size_t)head]) * glm::inverse(m_HeadBindRot) * glm::vec3(0.0f, 0.0f, 1.0f);
        if (glm::length(face) > 1e-6f) {
            // Left within the slack of the sights (the eyes look up under the brow), turned the rest of the way.
            glm::quat toSights = IK::RotationBetween(glm::normalize(face), f);
            if (toSights.w < 0.0f) toSights = -toSights;
            const float off = angleOf(toSights);
            toSights = off > faceSlack ? glm::slerp(glm::quat(1.0f, 0.0f, 0.0f, 0.0f), toSights, (off - faceSlack) / off)
                                       : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
            const glm::quat want = toSights * faceTurn;
            const glm::quat q = capped(want, faceMost) * glm::inverse(faceTurn);
            IK::TurnChain(m_Pose, parents, m_Globals, m_HeadOnly, q);
            faceTurn = glm::normalize(q * faceTurn);
        }
        if (pass == 7) break;
        // The eye onto the line, the neck turning about its base: where the line crosses the sphere the eye moves on
        // (the crossing nearer the eye), or where it passes nearest that sphere when it misses it.
        const glm::vec3 base = Position(m_Globals[(size_t)m_NeckOnly.front()]), e = eye();
        const float r = glm::length(e - base);
        if (r < 1e-4f) break;
        const float tn = glm::dot(base - s, f);
        const float d2 = glm::dot(s + f * tn - base, s + f * tn - base);
        glm::vec3 goal = s + f * tn;
        if (r * r > d2) {
            const float hlf = std::sqrt(r * r - d2);
            const glm::vec3 a = s + f * (tn - hlf), b = s + f * (tn + hlf);
            goal = glm::length(a - e) < glm::length(b - e) ? a : b;
        }
        if (glm::length(goal - base) < 1e-4f) break;
        const glm::quat want = IK::RotationBetween(glm::normalize(e - base), glm::normalize(goal - base)) * neckTurn;
        const glm::quat q = capped(want, neckMost) * glm::inverse(neckTurn);
        // Shared up the chain (a bend, not a kink at its base); the passes take up what sharing it leaves.
        IK::TurnChain(m_Pose, parents, m_Globals, m_NeckOnly, q);
        neckTurn = glm::normalize(q * neckTurn);
    }
    if (w < 1.0f) {
        for (size_t k = 0; k < m_NeckSaved.size(); ++k) {
            LocalTRS& l = m_Pose[(size_t)chainBone(k)];
            l.R = glm::normalize(glm::slerp(m_NeckSaved[k], l.R, w));
        }
        IK::RefreshGlobals(m_Pose, parents, m_Globals, m_NeckOnly.front());
    }
    m_CheekGap[1] = gap(eye());
    {
        const glm::vec3 up = Rotation(m_Globals[(size_t)head]) * glm::inverse(m_HeadBindRot) * glm::vec3(0.0f, 1.0f, 0.0f);
        const glm::vec3 a = up - f * glm::dot(up, f), b = glm::vec3(sight[1]) - f * glm::dot(glm::vec3(sight[1]), f);
        if (glm::length(a) > 1e-4f && glm::length(b) > 1e-4f)
            m_CheekRoll = glm::degrees(std::atan2(glm::dot(glm::cross(glm::normalize(b), glm::normalize(a)), f), glm::dot(glm::normalize(b), glm::normalize(a))));
    }
}

void AnimCharacter::Straighten(const AnimFrameInput& in) {
    if (m_Spine.empty() || m_Neck.empty()) return;
    const float w = std::clamp(in.UprightWeight, 0.0f, 1.0f);
    const float most = glm::radians(std::clamp(in.UprightMaxLeanDegrees, -89.0f, 89.0f));
    auto lean = [&](glm::vec3& d, float& r) {
        d = Position(m_Globals[(size_t)m_Neck.back()]) - Position(m_Globals[(size_t)m_Spine.front()]);
        r = std::sqrt(d.y * d.y + d.z * d.z);
        return std::atan2(d.z, d.y);
    };
    glm::vec3 d;
    float r;
    const float before = lean(d, r);
    // Aimed for: no more than the stance's own lean or the most, less what the reach will add (it may lean the chest
    // back too: a rig whose shoulders are behind the body's), within 30 degrees of the pose; the weight blends it.
    const float reach = glm::radians(std::clamp(in.UprightReachLeanDegrees, -30.0f, 30.0f));
    const float want = std::clamp(std::min(before, most) - reach, before - glm::radians(60.0f), before + glm::radians(30.0f));
    if (r < 1e-4f || std::abs(want - before) < 1e-4f) return;
    const float goal = before + (want - before) * w;
    // The turn spreads over the spine's bones, each pivoting at its own height, so one pass falls short: a few converge.
    for (int pass = 0; pass < 3; ++pass) {
        if (pass > 0 && std::abs(lean(d, r) - goal) < 1e-4f) return;
        if (r < 1e-4f) return;
        const glm::vec3 to(d.x, r * std::cos(goal), r * std::sin(goal));
        IK::TurnChain(m_Pose, m_Skel->Parents, m_Globals, m_Spine, IK::RotationBetween(glm::normalize(d), glm::normalize(to)));
    }
}

void AnimCharacter::HeadLook(const AnimFrameInput& in) {
    if (m_Neck.empty() || glm::length(in.HeadLookDir) < 1e-6f) return;
    const int head = m_Neck.back();
    const glm::vec3 face = Rotation(m_Globals[(size_t)head]) * glm::inverse(m_HeadBindRot) * glm::vec3(0.0f, 0.0f, 1.0f);
    glm::quat turn = IK::RotationBetween(glm::normalize(face), glm::normalize(in.HeadLookDir));
    if (turn.w < 0.0f) turn = -turn;
    const float angle = 2.0f * std::acos(std::clamp(turn.w, -1.0f, 1.0f));
    const float most = glm::radians(std::max(in.HeadLookMaxDegrees, 0.0f));
    if (angle > most && angle > 1e-6f) turn = glm::slerp(glm::quat(1.0f, 0.0f, 0.0f, 0.0f), turn, most / angle);
    IK::TurnChain(m_Pose, m_Skel->Parents, m_Globals, m_Neck, turn);
}

void AnimCharacter::ReachFor(const TakenArms& arms) {
    const std::vector<int>& parents = m_Skel->Parents;
    const int count = m_Skel->Count();
    const float w = std::clamp(arms.Weight, 0.0f, 1.0f);
    auto valid = [&](const TakenArm& a) {
        return a.Valid && a.Upper >= 0 && a.Lower >= 0 && a.Hand >= 0 && a.Upper < count && a.Lower < count && a.Hand < count;
    };
    // How far the hand is past reach from the shoulder (m), and which way.
    auto shortBy = [&](const TakenArm& a, glm::vec3& dir) {
        const glm::vec3 shoulder = Position(m_Globals[(size_t)a.Upper]);
        const float reach = glm::length(Position(m_Globals[(size_t)a.Lower]) - shoulder) +
                            glm::length(Position(m_Globals[(size_t)a.Hand]) - Position(m_Globals[(size_t)a.Lower]));
        const glm::vec3 d = a.HandPos - shoulder;
        const float len = glm::length(d);
        dir = len > 1e-6f ? d / len : glm::vec3(0.0f);
        return std::max(len - reach * arms.ReachFraction, 0.0f);
    };
    auto capped = [](glm::quat q, float mostDegrees) {
        if (q.w < 0.0f) q = -q;
        const float angle = 2.0f * std::acos(std::clamp(q.w, -1.0f, 1.0f));
        const float most = glm::radians(std::max(mostDegrees, 0.0f));
        return angle > most && angle > 1e-6f ? glm::slerp(glm::quat(1.0f, 0.0f, 0.0f, 0.0f), q, most / angle) : q;
    };
    // The chest follows the other rig's shoulders first (both taken): the spine turns so the shoulders' midpoint lies the
    // way the rig's does from the spine's base, and the line across them turns to the rig's, capped. With the rig fixed to
    // the camera, the body twists and leans with the view and the arms keep the rig's shape.
    // (The turn spreads over the spine's bones, each pivoting at its own height, so one pass falls short: a few passes
    // converge, all within the one cap.)
    glm::quat followed(1.0f, 0.0f, 0.0f, 0.0f);
    for (int pass = 0; pass < 3 && arms.FollowShoulderDegrees > 0.0f && !m_Spine.empty() && valid(arms.Side[0]) && valid(arms.Side[1]);
         ++pass) {
        const glm::vec3 pivot = Position(m_Globals[(size_t)m_Spine.front()]);
        const glm::vec3 bl = Position(m_Globals[(size_t)arms.Side[0].Upper]), br = Position(m_Globals[(size_t)arms.Side[1].Upper]);
        const glm::vec3 from = (bl + br) * 0.5f - pivot;
        const glm::vec3 to = (arms.Side[0].ShoulderPos + arms.Side[1].ShoulderPos) * 0.5f - pivot;
        if (glm::length(from) > 1e-4f && glm::length(to) > 1e-4f) {
            const glm::vec3 t = glm::normalize(to);
            glm::quat q = IK::RotationBetween(glm::normalize(from), t);
            // The twist about the new direction: the body's line across the shoulders onto the rig's.
            glm::vec3 a = q * (br - bl), b = arms.Side[1].ShoulderPos - arms.Side[0].ShoulderPos;
            a -= t * glm::dot(a, t);
            b -= t * glm::dot(b, t);
            if (glm::length(a) > 1e-4f && glm::length(b) > 1e-4f) q = IK::RotationBetween(glm::normalize(a), glm::normalize(b)) * q;
            // Capped as a whole: the turn so far plus this one at most the cap.
            const glm::quat total = capped(q * followed, arms.FollowShoulderDegrees);
            const glm::quat turn = total * glm::inverse(followed);
            followed = total;
            IK::TurnChain(m_Pose, parents, m_Globals, m_Spine, glm::slerp(glm::quat(1.0f, 0.0f, 0.0f, 0.0f), turn, w));
        }
    }
    // The clavicle first: it turns so the shoulder moves toward the hand by what's missing.
    for (const TakenArm& a : arms.Side) {
        if (!valid(a) || a.Clavicle < 0 || a.Clavicle >= count) continue;
        glm::vec3 dir;
        const float miss = shortBy(a, dir);
        if (miss <= 0.0f) continue;
        const glm::vec3 clav = Position(m_Globals[(size_t)a.Clavicle]), shoulder = Position(m_Globals[(size_t)a.Upper]);
        const glm::vec3 from = shoulder - clav, to = shoulder + dir * miss - clav;
        if (glm::length(from) < 1e-4f || glm::length(to) < 1e-4f) continue;
        const glm::quat turn = capped(IK::RotationBetween(glm::normalize(from), glm::normalize(to)), arms.MaxClavicleDegrees);
        IK::TurnBone(m_Pose, parents, m_Globals, a.Clavicle, glm::slerp(glm::quat(1.0f, 0.0f, 0.0f, 0.0f), turn, w));
    }
    // Then the chest leans so the shoulders (their midpoint, when both are taken) move by what they still miss.
    if (m_Spine.empty()) return;
    glm::vec3 shift(0.0f), mid(0.0f);
    int taken = 0;
    for (const TakenArm& a : arms.Side) {
        if (!valid(a)) continue;
        glm::vec3 dir;
        shift += dir * shortBy(a, dir);
        mid += Position(m_Globals[(size_t)a.Upper]);
        ++taken;
    }
    if (taken == 0 || glm::length(shift) < 1e-4f) return;
    shift /= (float)taken;
    mid /= (float)taken;
    const glm::vec3 pivot = Position(m_Globals[(size_t)m_Spine.front()]);
    const glm::vec3 from = mid - pivot, to = mid + shift * 2.0f - pivot; // x2: the lean spread over the chain falls short
    if (glm::length(from) < 1e-4f || glm::length(to) < 1e-4f) return;
    const glm::quat turn = capped(IK::RotationBetween(glm::normalize(from), glm::normalize(to)), arms.MaxLeanDegrees);
    IK::TurnChain(m_Pose, parents, m_Globals, m_Spine, glm::slerp(glm::quat(1.0f, 0.0f, 0.0f, 0.0f), turn, w));
}

void AnimCharacter::TakeArms(const TakenArms& arms) {
    const std::vector<int>& parents = m_Skel->Parents;
    const float w = std::clamp(arms.Weight, 0.0f, 1.0f);
    const int count = m_Skel->Count();
    ReachFor(arms);
    HoldShoulders(arms);
    for (int s = 0; s < 2; ++s) {
        const TakenArm& a = arms.Side[s];
        if (!a.Valid || a.Upper < 0 || a.Lower < 0 || a.Hand < 0 || a.Upper >= count || a.Lower >= count || a.Hand >= count)
            continue;
        // The arm's shape: each bone turned to the other rig's (in the parent's frame as it now stands).
        const bool positions = a.Pos.size() == a.Nodes.size();
        const auto belowHand = [&](int n) {
            for (int up = parents[(size_t)n]; up >= 0; up = parents[(size_t)up])
                if (up == a.Hand) return true;
            return false;
        };
        for (size_t k = 0; k < a.Nodes.size() && k < a.Rot.size(); ++k) {
            const int n = a.Nodes[k];
            if (n < 0 || n >= count) continue;
            const int p = parents[(size_t)n];
            const glm::quat parentRot = p >= 0 ? Rotation(m_Globals[(size_t)p]) : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
            const glm::quat want = w >= 1.0f ? a.Rot[k] : glm::slerp(Rotation(m_Globals[(size_t)n]), a.Rot[k], w);
            m_Pose[(size_t)n].R = glm::normalize(glm::inverse(parentRot) * want);
            // Below the hand, the joint where the other rig has it from its parent (taken before it: parents come first).
            if (positions && p >= 0 && belowHand(n)) {
                for (size_t j = 0; j < k; ++j) {
                    if (a.Nodes[j] != p) continue;
                    const glm::vec3 t = glm::inverse(a.Rot[j]) * (a.Pos[k] - a.Pos[j]);
                    m_Pose[(size_t)n].T = glm::mix(m_Pose[(size_t)n].T, t, w);
                    break;
                }
            }
            IK::RefreshGlobals(m_Pose, parents, m_Globals, n);
        }
        // Then the hand onto the other rig's hand from this body's own shoulder (drawn in short of straight past reach);
        // the hand keeps the rotation it was just given, the fingers theirs. Still out of reach: the shoulder's joint moves
        // toward it first, as far as ReachShiftMax.
        m_TakenReachShift[s] = 0.0f;
        glm::vec3 shoulder = Position(m_Globals[(size_t)a.Upper]);
        const float reach = glm::length(Position(m_Globals[(size_t)a.Lower]) - shoulder) +
                            glm::length(Position(m_Globals[(size_t)a.Hand]) - Position(m_Globals[(size_t)a.Lower]));
        if (const float far = glm::length(a.HandPos - shoulder) - reach * kReachMost; far > 0.0f && arms.ReachShiftMax > 0.0f) {
            const float by = std::min(far, arms.ReachShiftMax) * w;
            const glm::vec3 to = shoulder + glm::normalize(a.HandPos - shoulder) * by;
            IK::SetGlobal(m_Pose, parents, m_Globals, a.Upper, to, Rotation(m_Globals[(size_t)a.Upper]));
            shoulder = Position(m_Globals[(size_t)a.Upper]);
            m_TakenReachShift[s] = by;
        }
        const glm::vec3 goal = IK::ClampReach(shoulder, a.HandPos, reach, 0.98f, kReachMost);
        IK::SolveTwoBone(m_Pose, parents, m_Globals, a.Upper, a.Lower, a.Hand, goal, nullptr, w);
        // And the elbow turned about the shoulder->hand line to point as the other rig's does about its own: about where
        // the hand now is (part of the way at a weight under 1, as the arms ease in or out: solved onto the goal itself,
        // this pulled the hand all the way there at any weight, and the arm snapped).
        const glm::vec3 reached = w >= 1.0f ? goal : Position(m_Globals[(size_t)a.Hand]);
        const glm::vec3 line = reached - shoulder, theirLine = a.HandPos - a.ShoulderPos;
        if (glm::length(line) > 1e-4f && glm::length(theirLine) > 1e-4f) {
            const glm::vec3 axis = glm::normalize(line), theirAxis = glm::normalize(theirLine);
            glm::vec3 have = Position(m_Globals[(size_t)a.Lower]) - shoulder;
            have -= axis * glm::dot(have, axis);
            glm::vec3 want = a.ElbowPos - a.ShoulderPos;
            want = IK::RotationBetween(theirAxis, axis) * (want - theirAxis * glm::dot(want, theirAxis));
            if (glm::length(have) > 1e-4f && glm::length(want) > 1e-4f) {
                have = glm::normalize(have);
                want = glm::normalize(want);
                const float swivel = std::atan2(glm::dot(glm::cross(have, want), axis), glm::dot(have, want));
                IK::SolveTwoBone(m_Pose, parents, m_Globals, a.Upper, a.Lower, a.Hand, reached, nullptr, 1.0f, swivel * w);
            }
        }
        m_TakenHandError[s] = glm::length(Position(m_Globals[(size_t)a.Hand]) - a.HandPos);
        // The arm's shape against the other rig's, each from its own shoulder.
        m_TakenElbowError[s] = glm::length((Position(m_Globals[(size_t)a.Lower]) - shoulder) - (a.ElbowPos - a.ShoulderPos));
    }
    const TakenArm& right = arms.Side[1];
    if (arms.KeepGrip && w < 1.0f && LeftArm.Valid() && right.Valid && right.Hand >= 0 && right.Hand < count)
        IK::SolveLimbToTarget(*m_Skel, m_Pose, m_Globals, LeftArm, m_Globals[(size_t)right.Hand] * arms.LeftInRight, 1.0f);
}

void AnimCharacter::HoldShoulders(const TakenArms& arms) {
    const std::vector<int>& parents = m_Skel->Parents;
    const int count = m_Skel->Count();
    const TakenArm& l = arms.Side[0];
    const TakenArm& r = arms.Side[1];
    if (!l.Valid || !r.Valid || l.Upper < 0 || r.Upper < 0 || l.Upper >= count || r.Upper >= count || m_Spine.empty()) return;
    const glm::quat toRig = glm::inverse(arms.RigInModel);
    const TakenArm* side[2] = {&l, &r};
    glm::vec3 gap[2];
    for (int s = 0; s < 2; ++s) {
        m_ShoulderMiss[s] = side[s]->ShoulderPos - Position(m_Globals[(size_t)side[s]->Upper]);
        gap[s] = toRig * m_ShoulderMiss[s];
        m_ShoulderShift[s] = 0.0f;
    }
    // The stance's gap: learned standing still, fully at the hip or fully in the sights, and with the arms fully taken
    // (easing in, the chest only part of the way to the rig's: a gap learned then is the ease's, and was relearnt slowly).
    if (arms.ShoulderRefOwner != m_ShoulderRefOwner) {
        for (auto& c : m_ShoulderRefValid) c[0] = c[1] = false;
        m_ShoulderRefOwner = arms.ShoulderRefOwner;
    }
    const int c = arms.ShoulderRefCrouched ? 1 : 0;
    const float aim = std::clamp(arms.ShoulderRefAim, 0.0f, 1.0f);
    const int full = aim >= 0.99f ? 1 : aim <= 0.01f ? 0 : -1;
    if (full >= 0 && arms.Weight >= 1.0f && (arms.ShoulderRefSettle || !m_ShoulderRefValid[c][full])) {
        const float keep = m_ShoulderRefValid[c][full] && m_Dt > 0.0f ? std::exp(-m_Dt / std::max(arms.ShoulderRefSettleTime, 1e-3f)) : 0.0f;
        for (int s = 0; s < 2; ++s) m_ShoulderRef[c][full][s] = gap[s] + (m_ShoulderRef[c][full][s] - gap[s]) * keep;
        m_ShoulderRefValid[c][full] = true;
    }
    glm::vec3 ref[2];
    const bool hip = m_ShoulderRefValid[c][0], sights = m_ShoulderRefValid[c][1];
    if (!hip && !sights) return;
    for (int s = 0; s < 2; ++s)
        ref[s] = hip && sights ? glm::mix(m_ShoulderRef[c][0][s], m_ShoulderRef[c][1][s], aim) : m_ShoulderRef[c][sights ? 1 : 0][s];
    const float hold = std::clamp(arms.ShoulderHold, 0.0f, 1.0f) * std::clamp(arms.Weight, 0.0f, 1.0f);
    if (hold <= 0.0f) return;
    // Where the shoulders go: the rig's, less the stance's gap.
    glm::vec3 want[2];
    for (int s = 0; s < 2; ++s) want[s] = side[s]->ShoulderPos - arms.RigInModel * ref[s];
    // The chest turned toward them (as the follow does: the midpoint's direction from the spine's base, then the twist
    // across the shoulders about it), capped as a whole; a few passes, the turn spread over the spine.
    glm::quat turned(1.0f, 0.0f, 0.0f, 0.0f);
    const float most = glm::radians(std::max(arms.ShoulderHoldMaxDegrees, 0.0f));
    for (int pass = 0; pass < 3; ++pass) {
        const glm::vec3 pivot = Position(m_Globals[(size_t)m_Spine.front()]);
        const glm::vec3 bl = Position(m_Globals[(size_t)l.Upper]), br = Position(m_Globals[(size_t)r.Upper]);
        const glm::vec3 from = (bl + br) * 0.5f - pivot, to = (want[0] + want[1]) * 0.5f - pivot;
        if (glm::length(from) < 1e-4f || glm::length(to) < 1e-4f) break;
        const glm::vec3 t = glm::normalize(to);
        glm::quat q = IK::RotationBetween(glm::normalize(from), t);
        glm::vec3 a = q * (br - bl), b = want[1] - want[0];
        a -= t * glm::dot(a, t);
        b -= t * glm::dot(b, t);
        if (glm::length(a) > 1e-4f && glm::length(b) > 1e-4f) q = IK::RotationBetween(glm::normalize(a), glm::normalize(b)) * q;
        glm::quat total = q * turned;
        if (total.w < 0.0f) total = -total;
        const float angle = 2.0f * std::acos(std::clamp(total.w, -1.0f, 1.0f));
        if (angle > most && angle > 1e-6f) total = glm::slerp(glm::quat(1.0f, 0.0f, 0.0f, 0.0f), total, most / angle);
        const glm::quat turn = total * glm::inverse(turned);
        turned = total;
        IK::TurnChain(m_Pose, parents, m_Globals, m_Spine, glm::slerp(glm::quat(1.0f, 0.0f, 0.0f, 0.0f), turn, hold));
    }
    // Then each shoulder toward it by its clavicle (a shrug, at most ShoulderHoldClavicleDegrees), and the upper arm's
    // joint the rest of the way.
    for (int s = 0; s < 2; ++s) {
        if (const int clav = side[s]->Clavicle; clav >= 0 && clav < count && arms.ShoulderHoldClavicleDegrees > 0.0f) {
            const glm::vec3 pc = Position(m_Globals[(size_t)clav]), ps = Position(m_Globals[(size_t)side[s]->Upper]);
            const glm::vec3 from = ps - pc, to = want[s] - pc;
            if (glm::length(from) > 1e-4f && glm::length(to) > 1e-4f) {
                glm::quat q = IK::RotationBetween(glm::normalize(from), glm::normalize(to));
                if (q.w < 0.0f) q = -q;
                const float angle = 2.0f * std::acos(std::clamp(q.w, -1.0f, 1.0f));
                const float cap = glm::radians(arms.ShoulderHoldClavicleDegrees);
                if (angle > cap && angle > 1e-6f) q = glm::slerp(glm::quat(1.0f, 0.0f, 0.0f, 0.0f), q, cap / angle);
                IK::TurnBone(m_Pose, parents, m_Globals, clav, glm::slerp(glm::quat(1.0f, 0.0f, 0.0f, 0.0f), q, hold));
            }
        }
        const glm::vec3 have = Position(m_Globals[(size_t)side[s]->Upper]);
        glm::vec3 d = (want[s] - have) * hold;
        if (const float len = glm::length(d); len > arms.ShoulderHoldMax && len > 1e-6f) d *= arms.ShoulderHoldMax / len;
        IK::SetGlobal(m_Pose, parents, m_Globals, side[s]->Upper, have + d, Rotation(m_Globals[(size_t)side[s]->Upper]));
        m_ShoulderShift[s] = glm::length(d);
    }
}

void AnimCharacter::AimCorrect(const AnimFrameInput& in) {
    m_AimDegrees = 0.0f;
    const int hand = RightArm.End;
    const float w = std::clamp(in.AimWeight, 0.0f, 1.0f);
    if (!in.AimCorrect || w <= 0.0f || m_Spine.empty() || hand < 0 || in.AimBone < 0 || in.AimBone >= m_Skel->Count()) {
        m_AimTurn = m_AimFull = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
        return;
    }
    if (!in.AimHold) {
        // The muzzle in the hand's frame (the gun bone is carried by it, so it turns with the spine); two passes, as
        // turning about the spine also moves the muzzle a little.
        const glm::mat4 muzzleInHand = AffineInverse(m_Globals[(size_t)hand]) * m_Globals[(size_t)in.AimBone] * in.AimMuzzleOffset;
        const float most = glm::radians(std::max(0.0f, in.AimMaxDegrees));
        m_AimTurn = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
        for (int pass = 0; pass < 2; ++pass) {
            const glm::mat4 muzzle = m_Globals[(size_t)hand] * muzzleInHand;
            const glm::vec3 to = in.AimTarget - glm::vec3(muzzle[3]);
            if (glm::length(to) < 0.3f) break; // too close to have a line
            const glm::vec3 bore = -glm::normalize(glm::vec3(muzzle[2]));
            glm::quat q = IK::RotationBetween(bore, glm::normalize(to));
            const glm::quat total = q * m_AimTurn;
            const float angle = 2.0f * std::acos(std::clamp(std::fabs(total.w), 0.0f, 1.0f));
            if (angle > most && angle > 1e-6f) // cap the whole turn, not each pass
                q = glm::slerp(glm::quat(1.0f, 0.0f, 0.0f, 0.0f), total, most / angle) * glm::inverse(m_AimTurn);
            q = glm::slerp(glm::quat(1.0f, 0.0f, 0.0f, 0.0f), q, w);
            IK::TurnChain(m_Pose, m_Skel->Parents, m_Globals, m_Spine, q);
            m_AimTurn = glm::normalize(q * m_AimTurn);
        }
        // The same turn at full weight (its angle / w about the same axis), for a hold to re-weight.
        const glm::quat t = m_AimTurn.w < 0.0f ? -m_AimTurn : m_AimTurn;
        const float angle = 2.0f * std::acos(std::clamp(t.w, -1.0f, 1.0f));
        const glm::vec3 axis(t.x, t.y, t.z);
        m_AimFull = angle > 1e-6f && glm::length(axis) > 1e-9f
                        ? glm::angleAxis(std::min(angle / w, most), glm::normalize(axis))
                        : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
    } else {
        // Held through a recoil (its kick stays): the turn as last solved, at this frame's weight, so a weight that
        // eases (the hands leaving the gun) eases the turn rather than dropping it on the frame it reaches 0.
        m_AimTurn = glm::slerp(glm::quat(1.0f, 0.0f, 0.0f, 0.0f), m_AimFull, w);
        IK::TurnChain(m_Pose, m_Skel->Parents, m_Globals, m_Spine, m_AimTurn);
    }
    m_AimDegrees = glm::degrees(2.0f * std::acos(std::clamp(std::fabs(m_AimTurn.w), 0.0f, 1.0f)));
    if (Graph.CarryCount() > 0) Graph.ApplyCarries(m_Pose, m_Globals); // the gun back onto the hand the spine moved
    RaiseGun(in); // ...and raised again (the carry put it back where the clip holds it)
}

void AnimCharacter::FollowGun(const AnimFrameInput& in) {
    float w = std::clamp(in.FollowWeight, 0.0f, 1.0f);
    if (in.FollowLayer >= 0) w *= std::clamp(Graph.LayerWeight(in.FollowLayer), 0.0f, 1.0f);
    const int n = m_Skel->Count();
    if (w <= 0.0f || in.FollowBone < 0 || in.FollowBone >= n || in.FollowTarget < 0 || in.FollowTarget >= n) return;
    const glm::mat4& g = m_Globals[(size_t)in.FollowBone];
    const glm::mat4 to = m_Globals[(size_t)in.FollowTarget] * in.FollowOffset;
    IK::SetGlobal(m_Pose, m_Skel->Parents, m_Globals, in.FollowBone, glm::mix(glm::vec3(g[3]), glm::vec3(to[3]), w),
                  glm::slerp(Rotation(g), Rotation(to), w));
}

void AnimCharacter::LevelGun(const AnimFrameInput& in) {
    const float w = std::clamp(in.LevelWeight, 0.0f, 1.0f);
    if (w <= 0.0f || in.CheekBone < 0 || in.CheekBone >= m_Skel->Count()) return;
    const glm::mat4& g = m_Globals[(size_t)in.CheekBone];
    const glm::mat4 s = g * in.CheekSightOffset;
    const glm::vec3 f = glm::normalize(-glm::vec3(s[2])), up = glm::normalize(glm::vec3(s[1]));
    const glm::vec3 ref = glm::vec3(0.0f, 1.0f, 0.0f) - f * f.y;
    if (glm::length(ref) < 0.2f) return; // the sights near vertical: no up to level to
    const glm::vec3 r = glm::normalize(ref);
    const float angle = std::atan2(glm::dot(glm::cross(up, r), f), glm::dot(up, r));
    const glm::quat q = glm::angleAxis(angle * w, f);
    const glm::vec3 pivot(s[3]);
    IK::SetGlobal(m_Pose, m_Skel->Parents, m_Globals, in.CheekBone, pivot + q * (glm::vec3(g[3]) - pivot), q * Rotation(g));
}

void AnimCharacter::RaiseGun(const AnimFrameInput& in) {
    FollowGun(in); // the gun onto the hand first (an on-hand clip), then raised
    const float w = std::clamp(in.RaiseWeight, 0.0f, 1.0f);
    if (w > 0.0f && in.RaiseBone >= 0 && in.RaiseBone < m_Skel->Count() && glm::length(in.RaiseOnBone) >= 1e-6f) {
        const glm::mat4& g = m_Globals[(size_t)in.RaiseBone];
        IK::SetGlobal(m_Pose, m_Skel->Parents, m_Globals, in.RaiseBone, glm::vec3(g * glm::vec4(in.RaiseOnBone * w, 1.0f)), Rotation(g));
    }
    LevelGun(in); // ...and its sights levelled about their line
}

} // namespace Anim
