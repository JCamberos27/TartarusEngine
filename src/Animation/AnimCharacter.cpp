#include "AnimCharacter.h"

#include "Jobs.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <tuple>

namespace Anim {

void TorsoPoints::BuildClusters(const std::vector<glm::mat4>& bindGlobals, float cell, float slack) {
    Clusters.clear();
    // Each point's strongest joint and its cell there (at bind, in that joint's frame).
    std::map<std::tuple<int, int, int, int>, std::vector<size_t>> cells;
    for (size_t i = 0; i < Points.size(); ++i) {
        const Point& p = Points[i];
        const int b = p.Bone[0];
        if (b < 0 || (size_t)b >= bindGlobals.size()) continue;
        const glm::vec3 at = p.Local[0] / std::max(cell, 1e-3f);
        cells[{b, (int)std::floor(at.x), (int)std::floor(at.y), (int)std::floor(at.z)}].push_back(i);
    }
    std::vector<Point> sorted;
    sorted.reserve(Points.size());
    for (const auto& [key, idx] : cells) {
        Cluster c;
        c.Bone = std::get<0>(key);
        c.First = (std::uint32_t)sorted.size();
        c.Count = (std::uint32_t)idx.size();
        glm::vec3 mid(0.0f);
        for (size_t i : idx) mid += Points[i].Local[0];
        mid /= (float)idx.size();
        float r = 0.0f;
        for (size_t i : idx) r = std::max(r, glm::distance(Points[i].Local[0], mid));
        c.Centre = mid;
        c.Radius = r + slack;
        for (size_t i : idx) sorted.push_back(Points[i]);
        Clusters.push_back(c);
    }
    Points = std::move(sorted);
}

namespace {
// An empty grid round `corners` (bone frame) in the unit `axes`.
GunShape EmptyShape(const std::vector<glm::vec3>& corners, const glm::mat3& axes, float cell) {
    GunShape s;
    if (corners.empty()) return s;
    for (int a = 0; a < 3; ++a)
        s.Axes[a] = glm::length(axes[a]) > 1e-6f ? glm::normalize(axes[a]) : glm::vec3(a == 0, a == 1, a == 2);
    s.Cell = std::max(cell, 0.001f);
    const glm::mat3 to = glm::transpose(s.Axes);
    glm::vec3 lo(1e9f), hi(-1e9f);
    for (const glm::vec3& p : corners) {
        const glm::vec3 q = to * p;
        lo = glm::min(lo, q), hi = glm::max(hi, q);
    }
    s.Lo = lo, s.Hi = hi;
    s.NY = std::max(1, (int)std::ceil((hi.y - lo.y) / s.Cell) + 1);
    s.NZ = std::max(1, (int)std::ceil((hi.z - lo.z) / s.Cell) + 1);
    s.Span.assign((size_t)s.NY * (size_t)s.NZ, glm::vec2(1e9f, -1e9f));
    return s;
}
// One surface point (the shape's own coordinates) into its cell's span.
void AddToShape(GunShape& s, const glm::vec3& q) {
    const int y = std::clamp((int)((q.y - s.Lo.y) / s.Cell), 0, s.NY - 1), z = std::clamp((int)((q.z - s.Lo.z) / s.Cell), 0, s.NZ - 1);
    glm::vec2& c = s.Span[(size_t)z * (size_t)s.NY + (size_t)y];
    c.x = std::min(c.x, q.x), c.y = std::max(c.y, q.x);
}
} // namespace

GunShape GunShape::FromPoints(const std::vector<glm::vec3>& points, const glm::mat3& axes, float cell) {
    GunShape s = EmptyShape(points, axes, cell);
    const glm::mat3 to = glm::transpose(s.Axes);
    for (const glm::vec3& p : points) AddToShape(s, to * p);
    return s;
}

GunShape GunShape::FromTriangles(const std::vector<glm::vec3>& corners, const std::vector<std::uint32_t>& tris, const glm::mat3& axes, float cell) {
    GunShape s = EmptyShape(corners, axes, cell);
    if (s.Empty()) return s;
    const glm::mat3 to = glm::transpose(s.Axes);
    const float step = s.Cell * (2.0f / 3.0f);
    for (size_t t = 0; t + 2 < tris.size(); t += 3) {
        if (tris[t] >= corners.size() || tris[t + 1] >= corners.size() || tris[t + 2] >= corners.size()) continue;
        const glm::vec3 a = to * corners[tris[t]], b = to * corners[tris[t + 1]], c = to * corners[tris[t + 2]];
        const float edge = std::max({glm::distance(a, b), glm::distance(b, c), glm::distance(c, a)});
        const int m = std::clamp((int)std::ceil(edge / step), 1, 2000);
        for (int i = 0; i <= m; ++i)
            for (int j = 0; i + j <= m; ++j) {
                const float u = (float)i / (float)m, w = (float)j / (float)m;
                AddToShape(s, a * (1.0f - u - w) + b * u + c * w);
            }
    }
    return s;
}

bool GunShape::Inside(const glm::vec3& p, float margin) const {
    if (Span.empty()) return false;
    const glm::vec3 q = glm::transpose(Axes) * p;
    // Grown by the margin across the bore and up too: the cells a margin off it, each way.
    for (int dz = -1; dz <= 1; ++dz)
        for (int dy = -1; dy <= 1; ++dy) {
            const float fy = (q.y + (float)dy * margin - Lo.y) / Cell, fz = (q.z + (float)dz * margin - Lo.z) / Cell;
            if (fy < 0.0f || fz < 0.0f) continue;
            const int y = (int)fy, z = (int)fz;
            if (y >= NY || z >= NZ) continue;
            const glm::vec2& c = Span[(size_t)z * (size_t)NY + (size_t)y];
            if (q.x >= c.x - margin && q.x <= c.y + margin) return true;
            if (margin <= 0.0f) return false;
        }
    return false;
}

bool GunShape::InsideBy(const glm::vec3& p, float depth) const {
    if (Span.empty()) return false;
    const glm::vec3 q = glm::transpose(Axes) * p;
    for (int k = 0; k < 5; ++k) { // the point's cell and the cells `depth` up, down, ahead and behind
        const float y = q.y + (k == 1 ? depth : k == 2 ? -depth : 0.0f), z = q.z + (k == 3 ? depth : k == 4 ? -depth : 0.0f);
        const float fy = (y - Lo.y) / Cell, fz = (z - Lo.z) / Cell;
        if (fy < 0.0f || fz < 0.0f) return false;
        const int iy = (int)fy, iz = (int)fz;
        if (iy >= NY || iz >= NZ) return false;
        const glm::vec2& c = Span[(size_t)iz * (size_t)NY + (size_t)iy];
        if (q.x < c.x + depth || q.x > c.y - depth) return false;
    }
    return true;
}

float GunShape::BoxDistance(const glm::vec3& p) const {
    const glm::vec3 q = glm::transpose(Axes) * p;
    return glm::length(glm::max(glm::max(Lo - q, q - Hi), glm::vec3(0.0f)));
}

float GunShape::ExitAlong(const glm::vec3& p, const glm::vec3& dir, float margin, float most) const {
    if (!Inside(p, margin)) return 0.0f;
    // Out in steps a fifth of a cell, then the edge found between the last step in and the first out.
    const float step = Cell * 0.2f;
    float in = 0.0f;
    for (float t = step;; t += step) {
        if (t >= most) return most;
        if (!Inside(p + dir * t, margin)) {
            float a = in, b = t;
            for (int i = 0; i < 6; ++i) {
                const float m = 0.5f * (a + b);
                (Inside(p + dir * m, margin) ? a : b) = m;
            }
            return b;
        }
        in = t;
    }
}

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
    ApplyLean(in);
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
    StockToShoulderHeld(in); // the butt into the shoulder pocket, then the cheek down onto the stock
    m_GuardInfo = GuardInfo();
    m_GuardTurnQ = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
    if (in.GuardWeight <= 0.0f) m_GuardHeld[0] = m_GuardHeld[1] = m_GuardHeldTurn = m_GuardHeldElbow = 0.0f;
    m_GuardSecond = false;
    // (The pushes, like the turn, let go at most kGuardPushRelease a second.)
    const float release = kGuardPushRelease * std::max(in.Dt, 0.0f);
    m_GuardPush = m_GuardInfo.Pass[0] = GuardGun(in, 0.0f, m_GuardHeld[0] - release);
    m_GuardHeld[0] = m_GuardPush;
    m_GuardSecond = true; // the gun out of the torso: the weld then finds it where it stays
    CheekWeld(in); // after the gun is placed and before the hands: the upper chest may bend, the hands then go to the gun
    m_GuardInfo.Pass[1] = GuardGun(in, m_GuardPush);
    m_GuardPush += m_GuardInfo.Pass[1]; // (the weld bent the upper chest, and may have moved the gun to the eye)
    {
        const bool pocket = in.PocketBone >= 0 && in.PocketBone < m_Skel->Count();
        const glm::vec3 base = pocket ? PocketAt(in) : (RightArm.Valid() ? Position(m_Globals[(size_t)RightArm.Upper]) : glm::vec3(0.0f));
        m_ButtGap = in.ButtMeasure && (pocket || RightArm.Valid()) && in.CheekBone >= 0 && in.CheekBone < m_Skel->Count()
                        ? glm::vec3(m_Globals[(size_t)in.CheekBone] * glm::vec4(in.ButtOnBone, 1.0f)) - base
                        : glm::vec3(0.0f);
    }
    HandsToGun(in, true);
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
    // The guard once more on the finished pose: the hands' reach moved the arm, and the chest's skin carries the arm's
    // helpers (the pec, the upper arm's front), so where the stock lies on the pec it moved after the guard looked. What
    // that left is pushed off, the hands go back to the gun and the helpers follow (twice at most: each round is smaller).
    float after = 0.0f;
    for (int round = 0; round < 2 && in.GuardWeight > 0.0f && in.GuardTorso && in.GuardGun; ++round) {
        LocalToModel(*m_Skel, m_Pose, m_Globals);
        const float more = GuardGun(in, m_GuardPush, round == 0 ? m_GuardHeld[1] - release : 0.0f);
        after += more;
        if (more <= 0.0f) break;
        m_GuardPush += more;
        m_GuardInfo.Pass[1] += more;
        HandsToGun(in, false);
        if (in.Helpers && m_Helpers) m_Helpers->Apply(*m_Skel, m_Pose);
    }
    m_GuardHeld[1] = after;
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

void AnimCharacter::ApplyLean(const AnimFrameInput& in) {
    const float angle = glm::length(in.Lean);
    if (!(angle > 1e-4f) || !m_HaveFeet || Feet.Pelvis < 0 || Feet.Pelvis >= m_Skel->Count()) return;
    const std::vector<int>& parents = m_Skel->Parents;
    // The top toward Lean's way: about the horizontal axis square to it (up x way turns up toward the way).
    const glm::vec3 way(in.Lean.x / angle, 0.0f, in.Lean.y / angle);
    const glm::vec3 axis = glm::normalize(glm::cross(glm::vec3(0.0f, 1.0f, 0.0f), way));
    const float share = std::clamp(in.LeanPelvisShare, 0.0f, 1.0f);
    // The feet as the clips put them (model space), for the legs to reach back to.
    glm::vec3 footPos[2];
    glm::quat footRot[2];
    bool haveLeg[2];
    for (int f = 0; f < 2; ++f) {
        const IK::LegChain& leg = Feet.Legs[f];
        haveLeg[f] = leg.Valid();
        if (!haveLeg[f]) continue;
        const glm::mat4& m = m_Globals[(size_t)leg.Foot];
        footPos[f] = Position(m);
        footRot[f] = Rotation(m);
    }
    // The pelvis about the ground under it: the whole body above the feet goes over (its height drops by the cosine).
    if (share > 0.0f) {
        const glm::quat q = glm::angleAxis(angle * share, axis);
        const glm::mat4& pm = m_Globals[(size_t)Feet.Pelvis];
        const glm::vec3 p = Position(pm);
        const glm::vec3 pivot(p.x, 0.0f, p.z);
        const glm::quat r = Rotation(pm);
        IK::SetGlobal(m_Pose, parents, m_Globals, Feet.Pelvis, pivot + q * (p - pivot), glm::normalize(q * r));
    }
    // The spine bends the rest of the way (spread over its bones, each about its own joint).
    if (share < 1.0f && !m_Spine.empty()) IK::TurnChain(m_Pose, parents, m_Globals, m_Spine, glm::angleAxis(angle * (1.0f - share), axis));
    // The legs back onto the feet (drawn in short of straight: a lean away from a foot lengthens the reach to it).
    for (int f = 0; f < 2; ++f) {
        if (!haveLeg[f]) continue;
        const IK::LegChain& leg = Feet.Legs[f];
        const glm::vec3 hip = Position(m_Globals[(size_t)leg.Thigh]);
        const float len = glm::length(Position(m_Globals[(size_t)leg.Calf]) - hip) +
                          glm::length(Position(m_Globals[(size_t)leg.Foot]) - Position(m_Globals[(size_t)leg.Calf]));
        const glm::vec3 goal = IK::ClampReach(hip, footPos[f], len);
        IK::SolveTwoBone(m_Pose, parents, m_Globals, leg.Thigh, leg.Calf, leg.Foot, goal, &footRot[f], 1.0f);
    }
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
    // A few passes: the clavicle swings the shoulder on an arc, so one turn aimed along the miss comes up short of it (the
    // 870's support hand was 8 mm off the pump for two frames as the gun rose back to aim, the turn far under its limit).
    float left = glm::radians(maxDegrees);
    for (int pass = 0; pass < 4 && left > 1e-5f; ++pass) {
        const glm::vec3 clav = Position(m_Globals[(size_t)clavicle]), shoulder = Position(m_Globals[(size_t)arm.Upper]);
        const float reach = glm::length(Position(m_Globals[(size_t)arm.Lower]) - shoulder) +
                            glm::length(Position(m_Globals[(size_t)arm.End]) - Position(m_Globals[(size_t)arm.Lower]));
        const glm::vec3 d = target - shoulder;
        const float len = glm::length(d);
        const float miss = len - reach * 0.97f; // an arm just short of straight
        if (miss <= 1e-4f || len < 1e-6f) return;
        const glm::vec3 from = shoulder - clav, to = shoulder + d / len * miss - clav;
        if (glm::length(from) < 1e-4f || glm::length(to) < 1e-4f) return;
        glm::quat turn = IK::RotationBetween(glm::normalize(from), glm::normalize(to));
        if (turn.w < 0.0f) turn = -turn;
        const float angle = 2.0f * std::acos(std::clamp(turn.w, -1.0f, 1.0f));
        if (angle > left && angle > 1e-6f) turn = glm::slerp(glm::quat(1.0f, 0.0f, 0.0f, 0.0f), turn, left / angle);
        left -= std::min(angle, left);
        IK::TurnBone(m_Pose, parents, m_Globals, clavicle, glm::slerp(glm::quat(1.0f, 0.0f, 0.0f, 0.0f), turn, weight));
    }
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

glm::vec3 AnimCharacter::PocketAt(const AnimFrameInput& in) const {
    const glm::vec3 onClavicle(m_Globals[(size_t)in.PocketBone] * glm::vec4(in.PocketInBone, 1.0f));
    if (in.PocketArmBone < 0 || in.PocketArmBone >= m_Skel->Count() || in.PocketArmShare <= 0.0f) return onClavicle;
    const glm::vec3 onArm(m_Globals[(size_t)in.PocketArmBone] * glm::vec4(in.PocketInArm, 1.0f));
    return glm::mix(onClavicle, onArm, std::clamp(in.PocketArmShare, 0.0f, 1.0f));
}

void AnimCharacter::HandsToGun(const AnimFrameInput& in, bool first) {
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
        // The gun turned off the torso about the support hand: the elbow turned with it first (the forearm stays along
        // the stock, which would otherwise swing into its inside), the reach then keeps that bend.
        if (first && w > 0.0f && m_GuardTurnQ.w < 0.99999f) {
            const glm::vec3 shoulder = Position(m_Globals[(size_t)RightArm.Upper]), elbow = Position(m_Globals[(size_t)RightArm.Lower]);
            const glm::vec3 to = m_GuardTurnPivot + m_GuardTurnQ * (elbow - m_GuardTurnPivot);
            if (glm::length(elbow - shoulder) > 1e-3f && glm::length(to - shoulder) > 1e-3f)
                IK::TurnBone(m_Pose, m_Skel->Parents, m_Globals, RightArm.Upper,
                             glm::slerp(glm::quat(1.0f, 0.0f, 0.0f, 0.0f), IK::RotationBetween(glm::normalize(elbow - shoulder), glm::normalize(to - shoulder)), w));
        }
        if (w > 0.0f) IK::SolveLimbToTarget(*m_Skel, m_Pose, m_Globals, RightArm, target, w);
        if (first) SteadyElbow(w > 0.0f, in.Dt, std::clamp(in.ElbowFollowPose, 0.0f, 1.0f));
        if (first) {
            const float release = glm::radians(kGuardElbowReleaseDegrees) * std::max(in.Dt, 0.0f);
            m_GuardHeldElbow = w > 0.0f ? ElbowClear(in, m_GuardHeldElbow - release) : 0.0f;
            m_GuardInfo.ElbowDegrees = glm::degrees(m_GuardHeldElbow);
        } // (again after the last guard round, the reach keeps the elbow's swing: it is not looked for again)
    } else if (first) {
        m_GuardHeldElbow = 0.0f;
    }
    if (in.LeftHandIK && LeftArm.Valid()) {
        float w = std::clamp(in.LeftHandWeight, 0.0f, 1.0f);
        if (in.LeftHandClipCurve) w *= Graph.LeftHandIKWeight();
        const bool onBone = in.LeftHandTargetBone >= 0 && in.LeftHandTargetBone < m_Skel->Count();
        const glm::mat4 target = onBone ? m_Globals[(size_t)in.LeftHandTargetBone] * in.LeftHandTargetOffset : in.LeftHandTarget;
        if (first && w > 0.0f && in.LeftHandReachDegrees > 0.0f) ReachShoulder(LeftArm, Position(target), w, in.LeftHandReachDegrees);
        if (w > 0.0f) IK::SolveLimbToTarget(*m_Skel, m_Pose, m_Globals, LeftArm, target, w);
    }
}

void AnimCharacter::SteadyElbow(bool solved, float dt, float followPose) {
    // The right elbow's swing about the shoulder->wrist line, followed rather than taken: the reach keeps the bend plane
    // the pose gives it, and a pose that swings it fast (a reload's layer fading out over the hold: 40 degrees, 16 cm, in
    // one frame) swung the elbow as fast while the hand stayed on the grip. Up to kElbowFreeDegPerSec it is taken as it
    // is (no lag on an authored swing); past that the rest is followed over kElbowFollowSeconds. The whole arm turns about
    // the shoulder->wrist line, so the hand stays where the reach put it (its rotation is kept). By followPose (an
    // action's clip at full weight, AnimFrameInput::ElbowFollowPose) the swing is the pose's own, with no lag.
    if (!solved || !RightArm.Valid() || !(dt > 0.0f)) {
        m_ElbowLive = false;
        return;
    }
    const glm::vec3 a = Position(m_Globals[(size_t)RightArm.Upper]), b = Position(m_Globals[(size_t)RightArm.Lower]),
                    c = Position(m_Globals[(size_t)RightArm.End]);
    const glm::vec3 ac = c - a;
    if (glm::length(ac) < 1e-4f) {
        m_ElbowLive = false;
        return;
    }
    const glm::vec3 u = glm::normalize(ac);
    const glm::vec3 own = (b - a) - u * glm::dot(b - a, u);
    if (glm::length(own) < 1e-4f) { // straight: no swing to keep
        m_ElbowLive = false;
        return;
    }
    const glm::vec3 side = glm::normalize(own);
    const glm::vec3 was = m_ElbowSide - u * glm::dot(m_ElbowSide, u);
    if (!m_ElbowLive || glm::length(was) < 0.2f) {
        m_ElbowSide = side;
        m_ElbowLive = true;
        return;
    }
    const glm::vec3 prev = glm::normalize(was);
    const float e = std::atan2(glm::dot(glm::cross(prev, side), u), glm::dot(prev, side)); // prev -> side about u
    const float free = glm::radians(kElbowFreeDegPerSec) * dt;
    const float taken = std::clamp(e, -free, free);
    const float step = taken + (e - taken) * glm::mix(1.0f - std::exp(-dt / kElbowFollowSeconds), 1.0f, followPose);
    m_ElbowSide = glm::angleAxis(step, u) * prev;
    const float back = step - e; // from the pose's swing to the followed one
    if (std::abs(back) < 1e-5f) return;
    const glm::quat hand = Rotation(m_Globals[(size_t)RightArm.End]);
    IK::TurnBone(m_Pose, m_Skel->Parents, m_Globals, RightArm.Upper, glm::angleAxis(back, u));
    IK::SetGlobal(m_Pose, m_Skel->Parents, m_Globals, RightArm.End, Position(m_Globals[(size_t)RightArm.End]), hand);
}

float AnimCharacter::ElbowClear(const AnimFrameInput& in, float floor) {
    const int n = m_Skel->Count();
    const float w = std::clamp(in.GuardWeight, 0.0f, 1.0f);
    if (w <= 0.0f || !in.GuardArm || !in.GuardGun || in.GuardGun->Empty() || in.GuardBone < 0 || in.GuardBone >= n || !RightArm.Valid() ||
        in.GuardElbowMaxDegrees <= 0.0f)
        return 0.0f;
    const TorsoPoints& arm = *in.GuardArm;
    const GunShape& gun = *in.GuardGun;
    const glm::mat4 g = m_Globals[(size_t)in.GuardBone];
    const glm::vec3 shoulder = Position(m_Globals[(size_t)RightArm.Upper]), elbow = Position(m_Globals[(size_t)RightArm.Lower]),
                    wrist = Position(m_Globals[(size_t)RightArm.End]);
    glm::vec3 axis = wrist - shoulder;
    if (glm::length(axis) < 0.05f) return 0.0f;
    axis = glm::normalize(axis);
    // Which way the elbow swings: away from the gun's side it is on (the gun's lateral axis, square to the bore).
    glm::vec3 radial = elbow - shoulder;
    radial -= axis * glm::dot(radial, axis);
    if (glm::length(radial) < 1e-3f) return 0.0f;
    const glm::vec3 lateral = glm::normalize(Rotation(g) * gun.Axes[0]);
    const glm::vec3 awayFromGun = lateral * (glm::dot(elbow - Position(g), lateral) >= 0.0f ? 1.0f : -1.0f);
    // A swing still held keeps the side it took: the elbow crossing the gun's side plane under it (the AK reload's end)
    // turned the whole held swing across in one frame (+19 to -19 degrees, the elbow 15 cm). A side is picked anew only
    // once the swing has let go (it lets go at kGuardElbowReleaseDegrees a second, no faster, on the side it was).
    const float picked = glm::dot(glm::cross(axis, radial), awayFromGun) >= 0.0f ? 1.0f : -1.0f;
    const float sign = m_GuardHeldElbow > 0.0f && m_GuardElbowSign != 0.0f ? m_GuardElbowSign : picked;
    // The arm's points near the gun, skinned, with the part of each that rides the arm (the rest stays with the chest).
    std::vector<char> onArm((size_t)n, 0);
    for (int b = 0; b < n; ++b)
        for (int p = b; p >= 0; p = m_Skel->Parents[(size_t)p])
            if (p == RightArm.Upper) {
                onArm[(size_t)b] = 1;
                break;
            }
    const glm::mat4 toGun = AffineInverse(g);
    const float margin = std::max(in.GuardMargin, 0.0f);
    const float most = glm::radians(in.GuardElbowMaxDegrees);
    std::vector<std::pair<glm::vec3, float>> points; // (model position, the part on the arm)
    for (const TorsoPoints::Cluster& c : arm.Clusters) {
        if (c.Bone < 0 || c.Bone >= n) continue;
        const glm::vec3 at(toGun * (m_Globals[(size_t)c.Bone] * glm::vec4(c.Centre, 1.0f)));
        if (gun.BoxDistance(at) > c.Radius + margin + 0.02f) continue; // (the swing only takes points out)
        for (std::uint32_t i = c.First; i < c.First + c.Count && i < arm.Points.size(); ++i) {
            const TorsoPoints::Point& pt = arm.Points[i];
            glm::vec3 p(0.0f);
            float part = 0.0f;
            for (int k = 0; k < TorsoPoints::kInfluences; ++k)
                if (pt.Bone[k] >= 0 && pt.Bone[k] < n && pt.W[k] > 0.0f) {
                    p += pt.W[k] * glm::vec3(m_Globals[(size_t)pt.Bone[k]] * glm::vec4(pt.Local[k], 1.0f));
                    if (onArm[(size_t)pt.Bone[k]]) part += pt.W[k];
                }
            // (Not the cuff and the wrist: the hand is on the grip, and the swing barely moves what is near its line.)
            if (part > 0.0f && glm::distance(p, wrist) > kElbowWristClear) points.emplace_back(p, part);
        }
    }
    auto clear = [&](float a) {
        for (const auto& [p, part] : points) {
            const glm::quat q = glm::angleAxis(sign * a * part, axis);
            if (gun.Inside(glm::vec3(toGun * glm::vec4(shoulder + q * (p - shoulder), 1.0f)), margin)) return false;
        }
        return true;
    };
    // The least swing that clears; none when no swing up to the most does (the clip's own arm through the gun, as in
    // the draw, is not the guard's to rework).
    const float step = glm::radians(1.0f);
    float hi = 0.0f;
    if (!points.empty() && !clear(0.0f))
        for (float a = step; a < most + 0.5f * step; a += step)
            if (clear(std::min(a, most))) {
                hi = std::min(a, most);
                float lo = a - step;
                for (int i = 0; i < 4; ++i) {
                    const float mid = 0.5f * (lo + hi);
                    (clear(mid) ? hi : lo) = mid;
                }
                break;
            }
    // Into the swing at most kGuardElbowRiseDegrees a second, out of it no faster than the floor falls.
    const float rise = glm::radians(kGuardElbowRiseDegrees) * std::max(in.Dt, 0.0f);
    const float turn = std::min(std::max(std::min(hi * w, m_GuardHeldElbow + rise), floor), most);
    if (turn <= 0.0f) return 0.0f;
    // The arm turned about the shoulder-to-wrist line (the wrist on it stays), the hand put back as it was.
    const glm::mat4 hand = m_Globals[(size_t)RightArm.End];
    IK::TurnBone(m_Pose, m_Skel->Parents, m_Globals, RightArm.Upper, glm::angleAxis(sign * turn, axis));
    IK::SetGlobal(m_Pose, m_Skel->Parents, m_Globals, RightArm.End, Position(hand), Rotation(hand));
    m_GuardElbowSign = sign;
    return turn;
}

float AnimCharacter::GuardTurn(const AnimFrameInput& in, const std::vector<glm::vec3>& points, float floor) {
    const int n = m_Skel->Count();
    // Whole until half way to aimed (the stock comes up past the pec), then out to none as the butt reaches the pocket.
    const float wTurn = std::clamp(in.GuardWeight, 0.0f, 1.0f) * std::clamp(2.0f * (1.0f - std::clamp(in.GuardAlongBore, 0.0f, 1.0f)), 0.0f, 1.0f);
    if (in.GuardWeight <= 0.0f || in.GuardTurnMaxDegrees <= 0.0f || !in.LeftHandIK || in.LeftHandTargetBone != in.GuardBone ||
        in.ButtOnBone == glm::vec3(0.0f))
        return 0.0f;
    const TorsoPoints& torso = *in.GuardTorso;
    const GunShape& gun = *in.GuardGun;
    const glm::mat4 g = m_Globals[(size_t)in.GuardBone];
    const glm::vec3 pivotOnBone(in.LeftHandTargetOffset[3]);
    const glm::vec3 pivot(g * glm::vec4(pivotOnBone, 1.0f)), butt(g * glm::vec4(in.ButtOnBone, 1.0f));
    glm::vec3 arm = butt - pivot;
    if (glm::length(arm) < 0.05f) return 0.0f;
    arm = glm::normalize(arm);
    // The butt out to the chest's front and right (square to the gun's line from the grip).
    const glm::quat chestRot = Rotation(m_Globals[(size_t)torso.ChestBone]);
    glm::vec3 away = glm::normalize(chestRot * torso.OutInChest) + glm::normalize(chestRot * torso.ForwardInChest);
    away -= arm * glm::dot(away, arm);
    if (glm::length(away) < 1e-3f) return 0.0f;
    away = glm::normalize(away);
    const glm::vec3 axis = glm::normalize(glm::cross(arm, away)); // a turn by + about it moves the butt along `away`
    // In the gun's frame: the points turned the other way about the grip.
    const glm::mat4 toGun = AffineInverse(g);
    const glm::vec3 axisG = glm::normalize(glm::vec3(toGun * glm::vec4(axis, 0.0f)));
    std::vector<glm::vec3> local;
    local.reserve(points.size());
    for (const glm::vec3& p : points) local.emplace_back(toGun * glm::vec4(p, 1.0f));
    const float margin = std::max(in.GuardMargin, 0.0f);
    auto clear = [&](float a) {
        const glm::quat q = glm::angleAxis(-a, axisG);
        for (const glm::vec3& p : local)
            if (gun.Inside(pivotOnBone + q * (p - pivotOnBone), margin)) return false;
        return true;
    };
    // A degree at a time, then the edge found to a sixteenth of one.
    const float most = glm::radians(in.GuardTurnMaxDegrees), step = glm::radians(1.0f);
    float hi = wTurn <= 0.0f || local.empty() || clear(0.0f) ? 0.0f : most;
    for (float a = step; hi > 0.0f && a < most + 0.5f * step; a += step)
        if (clear(std::min(a, most))) {
            hi = std::min(a, most);
            float lo = a - step;
            for (int i = 0; i < 4; ++i) {
                const float mid = 0.5f * (lo + hi);
                (clear(mid) ? hi : lo) = mid;
            }
            break;
        }
    const float turn = std::min(std::max(hi * wTurn, floor), most); // (let go no faster than the floor falls)
    if (turn <= 0.0f) return 0.0f;
    const glm::quat q = glm::angleAxis(turn, axis);
    m_GuardTurnQ = q;
    m_GuardTurnPivot = pivot;
    IK::SetGlobal(m_Pose, m_Skel->Parents, m_Globals, in.GuardBone, pivot + q * (Position(g) - pivot), glm::normalize(q * Rotation(g)));
    (void)n;
    return turn;
}

float AnimCharacter::GuardGun(const AnimFrameInput& in, float before, float floor) {
    const float w = std::clamp(in.GuardWeight, 0.0f, 1.0f);
    const int n = m_Skel->Count();
    if (w <= 0.0f || !in.GuardTorso || !in.GuardGun || in.GuardGun->Empty() || in.GuardBone < 0 || in.GuardBone >= n) return 0.0f;
    const TorsoPoints& torso = *in.GuardTorso;
    const GunShape& gun = *in.GuardGun;
    if (torso.ChestBone < 0 || torso.ChestBone >= n) return 0.0f;
    const float margin = std::max(in.GuardMargin, 0.0f);
    const float most = std::max(in.GuardMaxPush, 0.0f) + 0.02f;
    // The torso's points near the gun (within the farthest the turn or the push takes any of it), skinned.
    m_GuardPoints.clear();
    {
        const glm::mat4 toGun0 = AffineInverse(m_Globals[(size_t)in.GuardBone]);
        const float reach = most + 0.12f;
        for (const TorsoPoints::Cluster& c : torso.Clusters) {
            if (c.Bone < 0 || c.Bone >= n) continue;
            const glm::vec3 at(toGun0 * (m_Globals[(size_t)c.Bone] * glm::vec4(c.Centre, 1.0f)));
            if (gun.BoxDistance(at) > c.Radius + margin + reach) continue;
            for (std::uint32_t i = c.First; i < c.First + c.Count && i < torso.Points.size(); ++i) {
                const TorsoPoints::Point& pt = torso.Points[i];
                glm::vec3 p(0.0f);
                for (int k = 0; k < TorsoPoints::kInfluences; ++k)
                    if (pt.Bone[k] >= 0 && pt.Bone[k] < n && pt.W[k] > 0.0f)
                        p += pt.W[k] * glm::vec3(m_Globals[(size_t)pt.Bone[k]] * glm::vec4(pt.Local[k], 1.0f));
                m_GuardPoints.push_back(p);
            }
        }
    }
    if (!m_GuardSecond) {
        // Let go of the last frame's turn at most kGuardTurnRelease a second: what clears the torso can fall away in
        // a frame (the stock past the pec's edge), and the gun would jump back by it.
        const float turn = GuardTurn(in, m_GuardPoints, m_GuardHeldTurn - glm::radians(kGuardTurnReleaseDegrees) * std::max(in.Dt, 0.0f));
        m_GuardHeldTurn = turn;
        m_GuardInfo.TurnDegrees = glm::degrees(turn);
    }
    const glm::mat4 g = m_Globals[(size_t)in.GuardBone];
    const glm::mat4 toGun = AffineInverse(g);
    // The push's line. Aimed, along the bore (the butt off the shoulder to the jacket's face; the sights slide along
    // their own line, the eye stays on them). At the hip, out to the side the gun is held on, square to the bore.
    const glm::quat chestRot = Rotation(m_Globals[(size_t)torso.ChestBone]);
    const glm::vec3 boreZ(glm::vec3((g * in.GuardBoreOffset)[2]));
    if (glm::length(boreZ) < 1e-6f) return 0.0f;
    const glm::vec3 bore = -glm::normalize(boreZ); // toward the muzzle
    glm::vec3 out = chestRot * torso.OutInChest;
    out -= bore * glm::dot(out, bore);
    if (glm::length(out) < 1e-4f) out = chestRot * torso.ForwardInChest, out -= bore * glm::dot(out, bore);
    if (glm::length(out) < 1e-4f) return 0.0f;
    out = glm::normalize(out);
    glm::vec3 fwd = out;
    if (const float along = std::clamp(in.GuardAlongBore, 0.0f, 1.0f); along > 0.0f) fwd = glm::normalize(glm::mix(out, bore, along));
    // In the gun's frame the torso's points go the other way.
    glm::vec3 back = -glm::vec3(toGun * glm::vec4(fwd, 0.0f));
    if (glm::length(back) < 1e-6f) return 0.0f;
    back = glm::normalize(back);
    std::vector<glm::vec3> local;
    local.reserve(m_GuardPoints.size());
    for (const glm::vec3& p : m_GuardPoints) local.emplace_back(toGun * glm::vec4(p, 1.0f));
    // The least push that leaves no point inside: each inside point's way out, and again from there (the gun may move
    // into points that were clear), until none is.
    float push = 0.0f;
    for (int round = 0; round < 8; ++round) {
        float more = 0.0f;
        for (const glm::vec3& q : local) {
            const glm::vec3 at = q + back * push;
            const float e = gun.ExitAlong(at, back, margin, most);
            if (e <= 0.0f) continue;
            if (round == 0 && !m_GuardSecond) ++m_GuardInfo.Inside;
            if (e > more) {
                more = e;
                if (round == 0 && !m_GuardSecond) m_GuardInfo.Worst = glm::transpose(gun.Axes) * at, m_GuardInfo.WorstBone = -1;
            }
        }
        if (more <= 0.0f) break;
        push = std::min(push + more, most);
        if (push >= most) break;
    }
    // After a first pass at part weight, what it left by its weight is not asked for again (only what is new since).
    push = std::min(std::max(std::max(push - (1.0f - w) * before, 0.0f), floor), std::max(in.GuardMaxPush - before, 0.0f));
    if (push > 0.0f) IK::SetGlobal(m_Pose, m_Skel->Parents, m_Globals, in.GuardBone, Position(g) + fwd * (push * w), Rotation(g));
    return push;
}

void AnimCharacter::StockToShoulderHeld(const AnimFrameInput& in) {
    const int n = m_Skel->Count();
    const float w = std::clamp(in.StockWeight, 0.0f, 1.0f);
    const bool gunOk = in.CheekBone >= 0 && in.CheekBone < n;
    if (in.StockHold && m_StockHeldW > 0.0f && w <= m_StockHeldW && gunOk) {
        // Held: the last solve's turns and the gun's move, by the weight now against the weight then (eased out with it;
        // coming back up past it, solved again).
        const float k = std::clamp(w / m_StockHeldW, 0.0f, 1.0f);
        if (k <= 0.0f) return;
        const glm::quat id(1.0f, 0.0f, 0.0f, 0.0f);
        int top = n;
        for (const auto& [b, q] : m_StockTurns) {
            m_Pose[(size_t)b].R = glm::normalize(m_Pose[(size_t)b].R * glm::slerp(id, q, k));
            top = std::min(top, b);
        }
        if (top < n) IK::RefreshGlobals(m_Pose, m_Skel->Parents, m_Globals, 0);
        const glm::mat4 g = m_Globals[(size_t)in.CheekBone];
        IK::SetGlobal(m_Pose, m_Skel->Parents, m_Globals, in.CheekBone, glm::vec3(g[3]) + m_StockGunMove * k,
                      glm::normalize(glm::slerp(id, m_StockGunTurn, k) * Rotation(g)));
        return;
    }
    m_StockHeldW = 0.0f;
    m_StockTurns.clear();
    if (w <= 0.0f || !gunOk) return;
    m_StockBefore.resize((size_t)n);
    for (int b = 0; b < n; ++b) m_StockBefore[(size_t)b] = m_Pose[(size_t)b].R;
    const glm::mat4 gun0 = m_Globals[(size_t)in.CheekBone];
    StockToShoulder(in);
    // What it did, to hold (a turn under 0.01 degrees is none).
    for (int b = 0; b < n; ++b) {
        if (b == in.CheekBone) continue;
        glm::quat q = glm::inverse(m_StockBefore[(size_t)b]) * m_Pose[(size_t)b].R;
        if (q.w < 0.0f) q = -q;
        if (q.w < 0.99999999f) m_StockTurns.emplace_back(b, glm::normalize(q));
    }
    const glm::mat4 gun1 = m_Globals[(size_t)in.CheekBone];
    m_StockGunMove = glm::vec3(gun1[3]) - glm::vec3(gun0[3]);
    m_StockGunTurn = glm::normalize(Rotation(gun1) * glm::inverse(Rotation(gun0)));
    m_StockHeldW = w;
}

void AnimCharacter::StockToShoulder(const AnimFrameInput& in) {
    const float w = std::clamp(in.StockWeight, 0.0f, 1.0f);
    const int n = m_Skel->Count();
    if (w <= 0.0f || in.CheekBone < 0 || in.CheekBone >= n || in.PocketBone < 0 || in.PocketBone >= n) return;
    auto pocketAt = [&] { return PocketAt(in); };
    const float lift = std::clamp(in.StockLiftWeight, 0.0f, 1.0f) * w;
    // The gun's line as the aim correction left it: the torso turns below carry the gun with the hand, and a turn about
    // a level axis tips a bore that points down (13 degrees off at 60 down); the gun keeps this line, only moving.
    const glm::quat aimed = Rotation(m_Globals[(size_t)in.CheekBone]);
    // Aimed, the upper body straightened: the aim clips crouch the chest well over the gun (a hunch, the head hung over
    // the stock); up to StockUprightDegrees of that forward lean taken out, never below StockMinLeanDegrees. Before the
    // gun goes to the pocket, so it rides up and back with the shoulder; the aim correction's line is kept.
    const float upright = in.StockUprightWeight >= 0.0f ? std::clamp(in.StockUprightWeight, 0.0f, 1.0f) * w : lift;
    if (upright > 0.0f && !m_Spine.empty() && !m_Neck.empty() && in.StockUprightDegrees > 0.0f) {
        const glm::mat4 sight = m_Globals[(size_t)in.CheekBone] * in.CheekSightOffset;
        glm::vec3 fwd = -glm::vec3(sight[2]);
        fwd.y = 0.0f;
        if (glm::length(fwd) > 1e-4f) {
            fwd = glm::normalize(fwd);
            const glm::vec3 up(0.0f, 1.0f, 0.0f);
            float goal = 0.0f;
            for (int pass = 0; pass < 3; ++pass) {
                const glm::vec3 d = Position(m_Globals[(size_t)m_Neck.back()]) - Position(m_Globals[(size_t)m_Spine.front()]);
                const float r = std::sqrt(glm::dot(d, fwd) * glm::dot(d, fwd) + d.y * d.y);
                if (r < 1e-4f) break;
                const float lean = std::atan2(glm::dot(d, fwd), d.y);
                if (pass == 0)
                    goal = lean - std::clamp(lean - glm::radians(in.StockMinLeanDegrees), 0.0f, glm::radians(in.StockUprightDegrees)) * upright;
                if (std::abs(lean - goal) < 1e-4f) break;
                const glm::vec3 side = d - fwd * glm::dot(d, fwd) - up * d.y; // kept
                const glm::vec3 to = side + fwd * (r * std::sin(goal)) + up * (r * std::cos(goal));
                const glm::quat q = IK::RotationBetween(glm::normalize(d), glm::normalize(to));
                IK::TurnChain(m_Pose, m_Skel->Parents, m_Globals, m_Spine, q);
                // The head stays down on the stock: the neck takes the turn back (the chest comes up, the face does
                // not), so the eye moves only as the base of the neck does, about as the shoulder pocket under it.
                IK::TurnChain(m_Pose, m_Skel->Parents, m_Globals, m_Neck, glm::inverse(q));
            }
        }
    }
    // Aimed, the upper body leans into the gun (StockLeanDegrees about the sights' line, the head toward the stock side):
    // the head travels farther than the shoulder, so the neck tilts less to bring the eye over the sights (35 degrees of
    // head roll with the neck doing it alone).
    if (lift > 0.0f && !m_Spine.empty() && in.StockLeanDegrees > 0.0f) {
        const glm::mat4 sight = m_Globals[(size_t)in.CheekBone] * in.CheekSightOffset;
        glm::vec3 fwd = -glm::vec3(sight[2]);
        fwd.y = 0.0f;
        const glm::vec3 base = Position(m_Globals[(size_t)m_Spine.front()]);
        glm::vec3 side = pocketAt() - base;
        if (glm::length(fwd) > 1e-4f) {
            fwd = glm::normalize(fwd);
            side -= fwd * glm::dot(side, fwd);
            side.y = 0.0f;
            if (glm::length(side) > 1e-3f) {
                const glm::vec3 lean = glm::cross(fwd, glm::vec3(0.0f, 1.0f, 0.0f)); // where +angle about fwd moves the top
                const float sign = glm::dot(lean, side) > 0.0f ? 1.0f : -1.0f;
                IK::TurnChain(m_Pose, m_Skel->Parents, m_Globals, m_Spine,
                              glm::angleAxis(sign * glm::radians(in.StockLeanDegrees) * lift, fwd));
            }
        }
    }
    if (in.StockKeepAimLine) {
        const glm::vec3 at(m_Globals[(size_t)in.CheekBone][3]);
        IK::SetGlobal(m_Pose, m_Skel->Parents, m_Globals, in.CheekBone, at, aimed);
    }
    const glm::vec3 butt(m_Globals[(size_t)in.CheekBone] * glm::vec4(in.ButtOnBone, 1.0f));
    // The shoulder into the stock (aimed): the clavicle turned toward the butt where the aim put it (up, forward and in
    // toward the chin, as a shooter shrugs and rolls the shoulder into it), by at most StockLiftMaxDegrees.
    if (lift > 0.0f) {
        const glm::vec3 pivot = Position(m_Globals[(size_t)in.PocketBone]);
        const glm::vec3 from = pocketAt() - pivot, to = butt - pivot;
        const glm::vec3 axis = glm::cross(from, to);
        if (glm::length(from) > 0.02f && glm::length(to) > 0.02f && glm::length(axis) > 1e-6f) {
            const float most = std::acos(std::clamp(glm::dot(glm::normalize(from), glm::normalize(to)), -1.0f, 1.0f));
            const float a = std::min(most, glm::radians(in.StockLiftMaxDegrees)) * lift;
            IK::TurnBone(m_Pose, m_Skel->Parents, m_Globals, in.PocketBone, glm::angleAxis(a, glm::normalize(axis)));
        }
    }
    glm::vec3 pocket = pocketAt();
    glm::mat4 g = m_Globals[(size_t)in.CheekBone];
    glm::vec3 pos = glm::vec3(g[3]) + (pocket - butt) * w;
    glm::quat rot = Rotation(g);
    // Aimed, the fore-end out of the support arm's reach (the butt brought back to the pocket): the torso bladed, the
    // support shoulder forward, the gun carried with the pocket and its line kept (the aim correction's), by the least
    // turn that brings the grip to StockReach of the arm (at most StockBladeMaxDegrees).
    // (Through the aim stance: a hip shot's too, which has the chest upright without the lift.)
    const float blade = std::max(lift, upright);
    const glm::mat4& reachGrip = in.StockReachGripSet ? in.StockReachGrip : in.LeftHandTargetOffset;
    if (blade > 0.0f && in.LeftHandIK && LeftArm.Valid() && in.LeftHandTargetBone == in.CheekBone && !m_Spine.empty()) {
        const glm::vec3 up(0.0f, 1.0f, 0.0f);
        const glm::vec3 o = Position(m_Globals[(size_t)m_Spine.front()]);
        const glm::vec3 s = Position(m_Globals[(size_t)LeftArm.Upper]);
        const float arm = glm::distance(s, Position(m_Globals[(size_t)LeftArm.Lower])) +
                          glm::distance(Position(m_Globals[(size_t)LeftArm.Lower]), Position(m_Globals[(size_t)LeftArm.End]));
        const float reach = std::clamp(in.StockAimReach > 0.0f ? in.StockAimReach : in.StockReach, 0.5f, 1.0f) * arm;
        glm::mat4 placed = glm::mat4_cast(rot);
        placed[3] = glm::vec4(pos, 1.0f);
        const glm::vec3 grip = Position(placed * reachGrip);
        auto gap = [&](float b) { // the torso turned rigidly about the spine's base by b, the gun riding the pocket
            const glm::quat q = glm::angleAxis(b, up);
            const glm::vec3 p2 = o + q * (pocket - o), s2 = o + q * (s - o);
            return glm::distance(grip + (p2 - pocket), s2);
        };
        if (gap(0.0f) > reach) {
            const float most = glm::radians(in.StockBladeMaxDegrees);
            const float dir = gap(0.1f) < gap(-0.1f) ? 1.0f : -1.0f;
            float lo = 0.0f, hi = most;
            if (gap(dir * most) <= reach)
                for (int i = 0; i < 20; ++i) {
                    const float mid = 0.5f * (lo + hi);
                    (gap(dir * mid) > reach ? lo : hi) = mid;
                }
            IK::TurnChain(m_Pose, m_Skel->Parents, m_Globals, m_Spine, glm::angleAxis(dir * hi * blade, up));
            pos += (pocketAt() - pocket) * w;
            pocket = pocketAt();
        }
        // Still past it (a long gun: the 870's pump, the arm locked straight): the support shoulder rolled forward toward
        // the grip, the clavicle turned by the least that brings it within reach, at most StockSupportMaxDegrees.
        const int clav = m_Skel->Parents[(size_t)LeftArm.Upper];
        if (in.StockSupportMaxDegrees > 0.0f && clav >= 0) {
            placed = glm::mat4_cast(rot);
            placed[3] = glm::vec4(pos, 1.0f);
            const glm::vec3 g2 = Position(placed * reachGrip);
            const glm::vec3 pivot = Position(m_Globals[(size_t)clav]), s0 = Position(m_Globals[(size_t)LeftArm.Upper]);
            const glm::vec3 axis = glm::cross(s0 - pivot, g2 - pivot);
            if (glm::distance(g2, s0) > reach && glm::length(axis) > 1e-6f) {
                const glm::vec3 ax = glm::normalize(axis);
                auto at = [&](float a) { return glm::distance(g2, pivot + glm::angleAxis(a, ax) * (s0 - pivot)); };
                float lo = 0.0f, hi = glm::radians(in.StockSupportMaxDegrees);
                if (at(hi) <= reach)
                    for (int i = 0; i < 20; ++i) {
                        const float mid = 0.5f * (lo + hi);
                        (at(mid) > reach ? lo : hi) = mid;
                    }
                IK::TurnBone(m_Pose, m_Skel->Parents, m_Globals, clav, glm::angleAxis(hi * blade, ax));
            }
        }
    }
    // The fore-end back within the support arm's reach (at the hip): the gun turned about the pocket toward the left
    // shoulder, the least turn that brings the grip to StockReach of the arm's length.
    const float swing = std::clamp(in.StockSwingWeight, 0.0f, 1.0f) * w;
    if (swing > 0.0f && in.LeftHandIK && LeftArm.Valid() && in.LeftHandTargetBone == in.CheekBone) {
        const glm::vec3 s = Position(m_Globals[(size_t)LeftArm.Upper]);
        const float arm = glm::distance(s, Position(m_Globals[(size_t)LeftArm.Lower])) +
                          glm::distance(Position(m_Globals[(size_t)LeftArm.Lower]), Position(m_Globals[(size_t)LeftArm.End]));
        const float reach = std::clamp(in.StockReach, 0.5f, 1.0f) * arm;
        glm::mat4 placed = glm::mat4_cast(rot);
        placed[3] = glm::vec4(pos, 1.0f);
        const glm::vec3 grip = Position(placed * reachGrip) - pocket, toS = s - pocket;
        const glm::vec3 axis = glm::cross(grip, toS);
        if (glm::distance(pocket + grip, s) > reach && glm::length(axis) > 1e-6f) {
            const glm::vec3 turnAxis = glm::normalize(axis);
            const float most = std::acos(std::clamp(glm::dot(glm::normalize(grip), glm::normalize(toS)), -1.0f, 1.0f));
            float lo = 0.0f, hi = most;
            for (int i = 0; i < 20; ++i) { // the distance falls as the turn grows (toward the shoulder's line)
                const float mid = 0.5f * (lo + hi);
                (glm::distance(pocket + glm::angleAxis(mid, turnAxis) * grip, s) > reach ? lo : hi) = mid;
            }
            // What is left after the aimed blade (none at full aim, all of it at the hip): by the whole weight, so a
            // stance part way between the two does not leave the grip short by both halves.
            const glm::quat q = glm::angleAxis(hi * w, turnAxis);
            pos = pocket + q * (pos - pocket);
            rot = glm::normalize(q * rot);
            // The torso bladed into it (the support shoulder forward), carrying the gun back toward straight ahead by
            // StockBlade of the turn's yaw: alone, the turn pointed it 40 degrees across the body.
            const glm::vec3 up(0.0f, 1.0f, 0.0f);
            glm::vec3 a = grip, b = q * grip;
            a.y = b.y = 0.0f;
            if (glm::length(a) > 1e-3f && glm::length(b) > 1e-3f && !m_Spine.empty()) {
                a = glm::normalize(a);
                b = glm::normalize(b);
                const float yaw = std::atan2(glm::dot(glm::cross(a, b), up), glm::dot(a, b));
                const glm::quat back = glm::angleAxis(-yaw * std::clamp(in.StockBlade, 0.0f, 1.0f), up);
                IK::TurnChain(m_Pose, m_Skel->Parents, m_Globals, m_Spine, back);
                rot = glm::normalize(back * rot);
                const glm::vec3 butt2 = pos + rot * in.ButtOnBone;
                pos += (pocketAt() - butt2) * w;
            }
        }
    }
    IK::SetGlobal(m_Pose, m_Skel->Parents, m_Globals, in.CheekBone, pos, rot);
}

void AnimCharacter::CheekWeld(const AnimFrameInput& in) {
    m_CheekGap[0] = m_CheekGap[1] = -1.0f;
    m_CheekRoll = m_CheekRoll0 = m_CheekNeckTurn = 0.0f;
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
    auto headRoll = [&] {
        const glm::vec3 up = Rotation(m_Globals[(size_t)head]) * glm::inverse(m_HeadBindRot) * glm::vec3(0.0f, 1.0f, 0.0f);
        const glm::vec3 a = up - f * glm::dot(up, f), b = glm::vec3(sight[1]) - f * glm::dot(glm::vec3(sight[1]), f);
        if (glm::length(a) < 1e-4f || glm::length(b) < 1e-4f) return 0.0f;
        return glm::degrees(std::atan2(glm::dot(glm::cross(glm::normalize(b), glm::normalize(a)), f), glm::dot(glm::normalize(b), glm::normalize(a))));
    };
    m_CheekRoll0 = headRoll();
    // The head nearer upright on the sights first (the aim clips tilt it ~27 degrees onto a canted gun; with the gun
    // levelled that read as a head lying on its side): the neck rolled about the sights' line to at most
    // CheekRollMaxDegrees, then the weld below brings the eye back onto the line (the lean into the gun did the travel).
    if (in.CheekRollMaxDegrees >= 0.0f) {
        const float over = std::fabs(m_CheekRoll0) - in.CheekRollMaxDegrees;
        if (over > 0.0f) {
            const float sign = m_CheekRoll0 > 0.0f ? -1.0f : 1.0f;
            IK::TurnChain(m_Pose, parents, m_Globals, m_NeckOnly, glm::angleAxis(sign * glm::radians(over) * w, f));
        }
    }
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
    // The head rolled back toward upright on the sights (to CheekHeadRollMaxDegrees): the neck's bend that carried the
    // eye across onto the line tips the head onto its side with it (28 degrees). The head alone rolls about the sights'
    // line; that moves the eye off it a little (it sits in front of and above the joint), and the gun comes across
    // to the face below for that.
    if (in.CheekHeadRollMaxDegrees >= 0.0f) {
        const float r = headRoll();
        const float over = std::fabs(r) - in.CheekHeadRollMaxDegrees;
        if (over > 0.0f)
            IK::TurnChain(m_Pose, parents, m_Globals, m_HeadOnly, glm::angleAxis((r > 0.0f ? -1.0f : 1.0f) * glm::radians(over) * w, f));
    }
    // What the neck couldn't take up, the gun comes the rest of the way to the face (at most CheekGunMaxMetres, across
    // the sights' line only): a shooter brings the gun to the cheek as much as the cheek to the gun.
    m_CheekGap[1] = gap(eye());
    if (in.CheekGunMaxMetres > 0.0f) {
        const glm::vec3 d = eye() - s;
        const glm::vec3 across = d - f * glm::dot(d, f);
        const float len = glm::length(across);
        if (len > 1e-4f) {
            const glm::vec3 move = across * (std::min(len, in.CheekGunMaxMetres) / len * w);
            const glm::mat4& g = m_Globals[(size_t)in.CheekBone];
            IK::SetGlobal(m_Pose, parents, m_Globals, in.CheekBone, glm::vec3(g[3]) + move, Rotation(g));
            m_CheekGap[1] = glm::length(across - move);
        }
    }
    m_CheekRoll = headRoll();
    m_CheekNeckTurn = glm::degrees(angleOf(neckTurn)) * w;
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
    glm::vec3 dir = in.HeadLookDir;
    if (in.HeadLookAtPoint) {
        dir = in.HeadLookPoint - Position(m_Globals[(size_t)head]);
        if (glm::length(dir) < 1e-3f) return;
    }
    glm::quat turn = IK::RotationBetween(glm::normalize(face), glm::normalize(dir));
    if (turn.w < 0.0f) turn = -turn;
    const float angle = 2.0f * std::acos(std::clamp(turn.w, -1.0f, 1.0f));
    const float most = glm::radians(std::max(in.HeadLookMaxDegrees, 0.0f));
    if (angle > most && angle > 1e-6f) turn = glm::slerp(glm::quat(1.0f, 0.0f, 0.0f, 0.0f), turn, most / angle);
    const float w = std::clamp(in.HeadLookWeight, 0.0f, 1.0f);
    if (w < 1.0f) turn = glm::slerp(glm::quat(1.0f, 0.0f, 0.0f, 0.0f), turn, w);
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
        m_AimRelease = 1.0f; // nothing held to ease out of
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
        // Just out of a hold: from the held turn into the solved one over kAimReleaseSeconds (the turn re-solved at
        // once jumped by however far the pose had moved under the hold: the gun 27-58 mm in one step 1 s after a shot).
        if (m_AimRelease < 1.0f) {
            m_AimRelease = std::min(1.0f, m_AimRelease + std::max(in.Dt, 0.0f) / kAimReleaseSeconds);
            const float s = m_AimRelease * m_AimRelease * (3.0f - 2.0f * m_AimRelease);
            const glm::quat held = glm::slerp(glm::quat(1.0f, 0.0f, 0.0f, 0.0f), m_AimFull, w);
            const glm::quat want = glm::normalize(glm::slerp(held, m_AimTurn, s));
            IK::TurnChain(m_Pose, m_Skel->Parents, m_Globals, m_Spine, glm::normalize(want * glm::inverse(m_AimTurn)));
            m_AimTurn = want;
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
        m_AimRelease = 0.0f;
    }
    m_AimDegrees = glm::degrees(2.0f * std::acos(std::clamp(std::fabs(m_AimTurn.w), 0.0f, 1.0f)));
    if (Graph.CarryCount() > 0) Graph.ApplyCarries(m_Pose, m_Globals); // the gun back onto the hand the spine moved
    RaiseGun(in); // ...and raised again (the carry put it back where the clip holds it)
}

void AnimCharacter::FollowGun(const AnimFrameInput& in) {
    const float over = in.FollowLayer >= 0 ? std::clamp(Graph.LayerWeight(in.FollowLayer), 0.0f, 1.0f) : 1.0f;
    const float wAction = std::clamp(in.FollowWeight, 0.0f, 1.0f) * over;
    float w = wAction;
    if (in.FollowHoldLayer >= 0 && in.FollowHoldWeight > 0.0f)
        w += (1.0f - (in.FollowLayer >= 0 ? over : 0.0f)) * std::clamp(in.FollowHoldWeight, 0.0f, 1.0f) *
             std::clamp(Graph.LayerWeight(in.FollowHoldLayer), 0.0f, 1.0f);
    w = std::min(w, 1.0f);
    const int n = m_Skel->Count();
    if (w <= 0.0f || in.FollowBone < 0 || in.FollowBone >= n || in.FollowTarget < 0 || in.FollowTarget >= n) return;
    const glm::mat4& g = m_Globals[(size_t)in.FollowBone];
    glm::mat4 to = m_Globals[(size_t)in.FollowTarget] * in.FollowOffset;
    if (!in.FollowFreeze && wAction > 0.0f) {
        m_FollowLast = to;
        m_HaveFollowLast = true;
    } else if (in.FollowFreeze && m_HaveFollowLast && wAction > 0.0f) {
        // The action's part of the follow toward where it left the gun, the hold's (if any) toward the hand.
        const float s = std::min(wAction / w, 1.0f);
        glm::mat4 held = glm::mat4_cast(glm::slerp(Rotation(to), Rotation(m_FollowLast), s));
        held[3] = glm::vec4(glm::mix(glm::vec3(to[3]), glm::vec3(m_FollowLast[3]), s), 1.0f);
        to = held;
    }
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
