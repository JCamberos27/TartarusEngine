#include "AnimIK.h"

#include <glm/gtx/quaternion.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>

namespace Anim {
namespace IK {

namespace {

float SafeAngle(const glm::vec3& a, const glm::vec3& b) {
    const float la = glm::length(a), lb = glm::length(b);
    if (la < 1e-8f || lb < 1e-8f) return 0.0f;
    return std::acos(std::clamp(glm::dot(a, b) / (la * lb), -1.0f, 1.0f));
}

glm::quat ParentRotation(const std::vector<int>& parents, const std::vector<glm::mat4>& globals, int i) {
    const int p = parents[(size_t)i];
    return p >= 0 ? Rotation(globals[(size_t)p]) : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
}

// Any unit vector perpendicular to v.
glm::vec3 Perpendicular(const glm::vec3& v) {
    const glm::vec3 other = std::fabs(v.x) < 0.9f ? glm::vec3(1, 0, 0) : glm::vec3(0, 1, 0);
    return glm::normalize(glm::cross(v, other));
}

bool ValidNode(const Pose& pose, int i) { return i >= 0 && i < (int)pose.size(); }

glm::vec3 SegmentAxis(const Pose& bind, int end) {
    const glm::vec3 t = bind[(size_t)end].T;
    return glm::dot(t, t) > 1e-12f ? glm::normalize(t) : glm::vec3(1.0f, 0.0f, 0.0f);
}

// SetGlobal's pose write, without refreshing any global.
void SetLocalFromGlobal(Pose& pose, const std::vector<int>& parents, const std::vector<glm::mat4>& globals, int i,
                        const glm::vec3& pos, const glm::quat& rot) {
    const int p = parents[(size_t)i];
    if (p >= 0) {
        pose[(size_t)i].T = glm::vec3(AffineInverse(globals[(size_t)p]) * glm::vec4(pos, 1.0f));
        pose[(size_t)i].R = glm::normalize(glm::inverse(Rotation(globals[(size_t)p])) * rot);
    } else {
        pose[(size_t)i].T = pos;
        pose[(size_t)i].R = glm::normalize(rot);
    }
}

} // namespace

glm::quat RotationBetween(const glm::vec3& from, const glm::vec3& to) {
    const glm::dvec3 f(from), t(to);
    const double d = glm::dot(f, t);
    if (d < -1.0 + 1e-12) { // opposite: half a turn about any perpendicular
        const glm::vec3 axis = Perpendicular(from);
        return glm::quat(0.0f, axis.x, axis.y, axis.z);
    }
    const glm::dvec3 c = glm::cross(f, t);
    const glm::dquat q = glm::normalize(glm::dquat(1.0 + d, c.x, c.y, c.z));
    return glm::quat((float)q.w, (float)q.x, (float)q.y, (float)q.z);
}

void RefreshGlobals(const Pose& pose, const std::vector<int>& parents, std::vector<glm::mat4>& globals, int from) {
    if (!ValidNode(pose, from)) return;
    // Parents come first, so one forward pass from `from` reaches every descendant. The subtree is tracked by the
    // lowest index still open: a bone belongs when its parent was refreshed this pass.
    thread_local std::vector<unsigned char> dirty;
    dirty.assign(pose.size(), 0);
    dirty[(size_t)from] = 1;
    for (size_t i = (size_t)from; i < pose.size(); ++i) {
        const int p = parents[i];
        if (!dirty[i] && !(p >= 0 && dirty[(size_t)p])) continue;
        dirty[i] = 1;
        const glm::mat4 local = pose[i].ToMatrix();
        globals[i] = p >= 0 ? AffineMul(globals[(size_t)p], local) : local;
    }
}

void RefreshPath(const Pose& pose, const std::vector<int>& parents, std::vector<glm::mat4>& globals, int from, int node) {
    if (!ValidNode(pose, node)) return;
    int path[64];
    int count = 0;
    for (int n = node; n >= 0 && n != from && count < 64; n = parents[(size_t)n]) path[count++] = n;
    for (int k = count - 1; k >= 0; --k) {
        const int i = path[k];
        const int p = parents[(size_t)i];
        const glm::mat4 local = pose[(size_t)i].ToMatrix();
        globals[(size_t)i] = p >= 0 ? AffineMul(globals[(size_t)p], local) : local;
    }
}

void SetGlobal(Pose& pose, const std::vector<int>& parents, std::vector<glm::mat4>& globals, int i, const glm::vec3& pos,
               const glm::quat& rot) {
    if (!ValidNode(pose, i)) return;
    SetLocalFromGlobal(pose, parents, globals, i, pos, rot);
    RefreshGlobals(pose, parents, globals, i);
}

void TurnBone(Pose& pose, const std::vector<int>& parents, std::vector<glm::mat4>& globals, int bone, const glm::quat& turn) {
    if (!ValidNode(pose, bone)) return;
    SetGlobal(pose, parents, globals, bone, Position(globals[(size_t)bone]), glm::normalize(turn * Rotation(globals[(size_t)bone])));
}

void TurnChain(Pose& pose, const std::vector<int>& parents, std::vector<glm::mat4>& globals, const std::vector<int>& chain,
               const glm::quat& turn) {
    if (chain.empty()) return;
    // Each bone takes its share on top of what its parents' shares already turned it by. Only the chain is kept current
    // as it goes (each bone, then the bones down to the next one); everything below it is refreshed once at the end.
    // The same result as refreshing the whole subtree after every bone, without redoing the arms and hands each time.
    const glm::quat part = glm::slerp(glm::quat(1.0f, 0.0f, 0.0f, 0.0f), turn, 1.0f / (float)chain.size());
    const auto global = [&](int i) {
        const int p = parents[(size_t)i];
        const glm::mat4 local = pose[(size_t)i].ToMatrix();
        globals[(size_t)i] = p >= 0 ? AffineMul(globals[(size_t)p], local) : local;
    };
    int first = -1;
    for (size_t k = 0; k < chain.size(); ++k) {
        const int b = chain[k];
        if (!ValidNode(pose, b)) continue;
        SetLocalFromGlobal(pose, parents, globals, b, Position(globals[(size_t)b]), glm::normalize(part * Rotation(globals[(size_t)b])));
        global(b);
        if (first < 0) first = b;
        if (k + 1 >= chain.size() || !ValidNode(pose, chain[k + 1])) continue;
        // The path from b down to the next chain bone (usually its child); not below b: the whole subtree, as before.
        int path[64];
        int n = 0;
        int i = chain[k + 1];
        while (i >= 0 && i != b && n < 64) path[n++] = i, i = parents[(size_t)i];
        if (i == b) {
            while (n > 0) global(path[--n]);
        } else {
            RefreshGlobals(pose, parents, globals, b);
        }
    }
    if (first >= 0) RefreshGlobals(pose, parents, globals, first);
}

bool SolveTwoBone(Pose& pose, const std::vector<int>& parents, std::vector<glm::mat4>& globals, int upper, int lower,
                  int end, const glm::vec3& targetPos, const glm::quat* targetRot, float weight, float swivel,
                  const glm::vec3* pole) {
    if (!ValidNode(pose, upper) || !ValidNode(pose, lower) || !ValidNode(pose, end)) return false;
    weight = std::clamp(weight, 0.0f, 1.0f);
    if (weight <= 0.0f) return true;

    const glm::vec3 a = Position(globals[(size_t)upper]);
    const glm::vec3 b = Position(globals[(size_t)lower]);
    const glm::vec3 c = Position(globals[(size_t)end]);
    const glm::vec3 t = glm::mix(c, targetPos, weight);
    const float lab = glm::length(b - a);
    const float lcb = glm::length(c - b);
    if (lab < 1e-6f || lcb < 1e-6f) return false;
    const glm::vec3 ac = c - a;
    if (glm::length(ac) < 1e-6f) return false;

    // Triangle a-b-t with the bone lengths, a hair short of straight so the elbow never locks.
    const float lat = std::clamp(glm::length(t - a), 1e-4f, (lab + lcb) * 0.9999f);
    const float acAb0 = SafeAngle(ac, b - a);
    const float baBc0 = SafeAngle(a - b, c - b);
    const float acAb1 = std::acos(std::clamp((lcb * lcb - lab * lab - lat * lat) / (-2.0f * lab * lat), -1.0f, 1.0f));
    const float baBc1 = std::acos(std::clamp((lat * lat - lab * lab - lcb * lcb) / (-2.0f * lab * lcb), -1.0f, 1.0f));

    // The bend plane is the one the pose already has; a dead-straight limb picks any.
    const glm::vec3 acDir = glm::normalize(ac);
    glm::vec3 axis = glm::cross(ac, b - a);
    axis = glm::length(axis) > 1e-8f ? glm::normalize(axis) : Perpendicular(acDir);
    if (pole) {
        // Near straight, the bend toward the pole: the middle joint's side of the root->end line blended to the pole's
        // (its part across that line) as the bend's sine falls from 0.26 (15 degrees) to 0.09 (5).
        const glm::vec3 own = (b - a) - acDir * glm::dot(b - a, acDir);
        const glm::vec3 want = *pole - acDir * glm::dot(*pole, acDir);
        const float sine = glm::length(own) / lab;
        if (glm::length(want) > 1e-6f && sine < 0.26f) {
            const float s = std::clamp((sine - 0.09f) / (0.26f - 0.09f), 0.0f, 1.0f);
            const float k = s * s * (3.0f - 2.0f * s);
            const glm::vec3 side = glm::length(own) > 1e-8f ? glm::normalize(own) : glm::normalize(want);
            const glm::vec3 mixed = side * k + glm::normalize(want) * (1.0f - k);
            if (glm::length(mixed) > 1e-6f) axis = glm::normalize(glm::cross(acDir, glm::normalize(mixed)));
        }
    }
    const glm::quat ga = Rotation(globals[(size_t)upper]);
    const glm::quat gb = Rotation(globals[(size_t)lower]);

    // Both bends turn about the same axis, so they commute: the upper bone's bend leaves the direction a->c unchanged,
    // and one swing about a then carries c onto the target.
    const glm::quat q0 = glm::angleAxis(acAb1 - acAb0, axis);
    const glm::quat q1 = glm::angleAxis(baBc1 - baBc0, axis);
    const glm::vec3 at = t - a;
    glm::quat q2 = glm::length(at) > 1e-8f ? RotationBetween(acDir, glm::normalize(at)) : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
    // Swivel: the whole solved limb turns about the root->target line, so the end stays on it.
    if (swivel != 0.0f && glm::length(at) > 1e-8f) q2 = glm::angleAxis(swivel, glm::normalize(at)) * q2;

    const glm::quat endRot = Rotation(globals[(size_t)end]);
    const glm::quat newGa = glm::normalize(q2 * q0 * ga);
    pose[(size_t)upper].R = glm::normalize(glm::inverse(ParentRotation(parents, globals, upper)) * newGa);
    // Between the three bone writes only the chain down to the next bone's parent needs fresh globals; the whole limb
    // (twist bones, fingers) is refreshed once at the end.
    RefreshPath(pose, parents, globals, parents[(size_t)upper], parents[(size_t)lower]);
    // Set against the (moved) parent rather than assuming lower hangs straight off upper, so rigs with a twist or roll
    // bone in between solve the same.
    pose[(size_t)lower].R = glm::normalize(glm::inverse(ParentRotation(parents, globals, lower)) * (q2 * q1 * q0 * gb));
    RefreshPath(pose, parents, globals, parents[(size_t)lower], parents[(size_t)end]);

    // The end keeps its model-space rotation unless told otherwise: a hand the arm swings under still holds its grip.
    const glm::quat wantEnd = targetRot ? glm::slerp(endRot, *targetRot, weight) : endRot;
    pose[(size_t)end].R = glm::normalize(glm::inverse(ParentRotation(parents, globals, end)) * wantEnd);
    RefreshGlobals(pose, parents, globals, upper);
    return true;
}

glm::vec3 ClampReach(const glm::vec3& root, const glm::vec3& target, float length, float knee, float most) {
    const glm::vec3 d = target - root;
    const float len = glm::length(d);
    if (len < 1e-6f || length <= 0.0f) return target;
    const float soft = knee * length, hard = most * length;
    if (len <= soft || hard <= soft) return target;
    // Past `soft` the distance eases toward `hard` (an exponential: slope 1 at `soft`, so no corner).
    const float span = hard - soft;
    const float r = soft + span * (1.0f - std::exp(-(len - soft) / span));
    return root + d * (r / len);
}

// ---- twist ----

float TwistAngle(const glm::quat& q, const glm::vec3& axis) {
    const float along = glm::dot(glm::vec3(q.x, q.y, q.z), axis);
    float a = 2.0f * std::atan2(along, q.w);
    if (a > glm::pi<float>()) a -= glm::two_pi<float>();
    else if (a <= -glm::pi<float>()) a += glm::two_pi<float>();
    return a;
}

float EndRoll(const Pose& pose, const Pose& bind, int segment, int end) {
    if (segment < 0 || end < 0 || end >= (int)pose.size() || end >= (int)bind.size()) return 0.0f;
    // The end's turn off its bind, in the segment's frame.
    const glm::quat delta = glm::normalize(pose[(size_t)end].R * glm::inverse(bind[(size_t)end].R));
    return TwistAngle(delta, SegmentAxis(bind, end));
}

float SegmentRoll(const Pose& pose, const Pose& bind, int segment, int end) {
    if (segment < 0 || end < 0 || segment >= (int)pose.size() || end >= (int)bind.size()) return 0.0f;
    // The segment's turn off its bind, in its own bind frame.
    const glm::quat delta = glm::normalize(glm::inverse(bind[(size_t)segment].R) * pose[(size_t)segment].R);
    return TwistAngle(delta, SegmentAxis(bind, end));
}

void SpreadTwist(Pose& pose, const Pose& bind, int segment, int end, const std::vector<TwistBone>& twists, float roll, bool carry) {
    if (segment < 0 || end < 0 || end >= (int)bind.size()) return;
    const glm::vec3 axis = SegmentAxis(bind, end);
    for (const TwistBone& t : twists) {
        if (t.Node < 0 || t.Node >= (int)pose.size() || t.Node >= (int)bind.size()) continue;
        const float amount = carry ? roll * t.Share : -roll * (1.0f - t.Share);
        pose[(size_t)t.Node].R = glm::normalize(glm::angleAxis(amount, axis) * bind[(size_t)t.Node].R);
    }
}

std::vector<TwistBone> FindTwistBones(const Pose& bind, const std::vector<int>& parents, const std::vector<std::string>& names,
                                      int segment, int end) {
    std::vector<TwistBone> out;
    if (segment < 0 || end < 0 || end >= (int)bind.size()) return out;
    const glm::vec3 axis = SegmentAxis(bind, end);
    const float length = glm::length(bind[(size_t)end].T);
    for (int i = 0; i < (int)parents.size() && i < (int)names.size() && i < (int)bind.size(); ++i) {
        if (parents[(size_t)i] != segment) continue;
        std::string n = names[(size_t)i];
        for (char& ch : n) ch = (char)std::tolower((unsigned char)ch);
        if (n.find("twist") == std::string::npos || n.find("twistcor") != std::string::npos) continue;
        const float along = length > 1e-6f ? std::clamp(glm::dot(bind[(size_t)i].T, axis) / length, 0.0f, 1.0f) : 0.5f;
        out.push_back({i, along});
    }
    return out;
}

// ---- limbs ----

LimbChain LimbChain::Find(const Skeleton& skel, const char* upper, const char* lower, const char* end) {
    LimbChain c;
    c.Upper = skel.Find(upper);
    c.Lower = skel.Find(lower);
    c.End = skel.Find(end);
    return c;
}

bool SolveLimbToTarget(const Skeleton& skel, Pose& pose, std::vector<glm::mat4>& globals, const LimbChain& limb,
                       const glm::mat4& target, float weight) {
    if (!limb.Valid() || !(weight > 0.0f)) return false;
    const glm::quat rot = Rotation(target);
    // Arms: a near-straight elbow bends down (a gun held out at full reach), never up through the forearm.
    const glm::vec3 pole(0.0f, -1.0f, 0.0f);
    return SolveTwoBone(pose, skel.Parents, globals, limb.Upper, limb.Lower, limb.End, Position(target), &rot, weight, 0.0f, &pole);
}

// ---- ground ----

bool PlaneGround::Probe(float x, float z, float /*fromY*/, GroundHit& out) const {
    glm::vec3 n = glm::length(Normal) > 1e-6f ? glm::normalize(Normal) : glm::vec3(0, 1, 0);
    if (n.y < 0.0f) n = -n;
    if (n.y < 1e-4f) return false;
    out.Height = Point.y - (n.x * (x - Point.x) + n.z * (z - Point.z)) / n.y;
    out.Normal = n;
    return true;
}

// ---- foot / pelvis grounding ----

bool FootGrounding::SoleLows(int foot, const std::vector<glm::mat4>& globals, glm::vec3& heel, glm::vec3& toe) const {
    heel = toe = glm::vec3(0.0f, 1e9f, 0.0f);
    for (const SolePoint& p : m_Sole[foot]) {
        if (p.Joint < 0 || (size_t)p.Joint >= globals.size()) continue;
        const glm::vec3 at = glm::vec3(globals[(size_t)p.Joint] * glm::vec4(p.Local, 1.0f));
        glm::vec3& low = p.Heel ? heel : toe;
        if (at.y < low.y) low = at;
    }
    return heel.y < 1e8f && toe.y < 1e8f;
}

bool FootGrounding::Setup(const Skeleton& skel) {
    Pelvis = skel.Find("pelvis");
    const char* sides[2] = {"_l", "_r"};
    for (int s = 0; s < 2; ++s) {
        Legs[s].Thigh = skel.Find(std::string("thigh") + sides[s]);
        Legs[s].Calf = skel.Find(std::string("calf") + sides[s]);
        Legs[s].Foot = skel.Find(std::string("foot") + sides[s]);
        Legs[s].Ball = skel.Find(std::string("ball") + sides[s]);
    }
    std::vector<glm::mat4> bind;
    LocalToModel(skel, skel.Bind, bind);
    for (int s = 0; s < 2; ++s) {
        m_RestHeight[s] = Legs[s].Foot >= 0 ? Position(bind[(size_t)Legs[s].Foot]).y : 0.0f;
        m_BallRest[s] = Legs[s].Ball >= 0 ? Position(bind[(size_t)Legs[s].Ball]).y : 0.0f;
    }
    Reset();
    return Pelvis >= 0 && Legs[0].Valid() && Legs[1].Valid();
}

void FootGrounding::Reset() {
    m_Foot[0] = FootState{};
    m_Foot[1] = FootState{};
    m_PelvisOffset = 0.0f;
    m_Accum = 0.0f;
    m_HavePelvis = false;
}

void FootGrounding::Solve(const Skeleton& skel, Pose& pose, std::vector<glm::mat4>& globals, const glm::mat4& modelToWorld,
                          const GroundQuery* ground, const FootGroundingInput& in, float dt) {
    const float weight = std::clamp(in.Weight, 0.0f, 1.0f);
    if (Pelvis < 0 || !Legs[0].Valid() || !Legs[1].Valid() || weight <= 0.0f || globals.size() != pose.size()) return;
    const FootGroundingSettings& S = Settings;
    const glm::mat4 worldToModel = AffineInverse(modelToWorld);
    const glm::vec3 up(0.0f, 1.0f, 0.0f);
    const float groundY0 = (modelToWorld * glm::vec4(0.0f, 0.0f, 0.0f, 1.0f)).y; // the animation's ground

    // Fixed sub-steps for everything that has state (smoothing, lock release): the same result at any frame rate.
    const float h = std::max(1e-4f, S.SubStep);
    m_Accum += std::max(0.0f, dt);
    int steps = (int)std::floor(m_Accum / h);
    m_Accum -= (float)steps * h;
    steps = std::min(steps, 12);
    auto approach = [&](float value, float goal, float halflife) {
        if (steps <= 0) return value;
        const float keep = std::exp(-0.69314718f * h * (float)steps / std::max(1e-4f, halflife));
        return goal + (value - goal) * keep;
    };

    // The animated feet in the world, stride-warped along the velocity about the pelvis.
    glm::vec3 animFoot[2], foot[2];
    for (int f = 0; f < 2; ++f) animFoot[f] = glm::vec3(modelToWorld * glm::vec4(Position(globals[(size_t)Legs[f].Foot]), 1.0f));
    glm::vec3 vel(in.VelocityDirWorld.x, 0.0f, in.VelocityDirWorld.z);
    const bool warp = std::fabs(in.StrideScale - 1.0f) > 1e-4f && glm::length(vel) > 1e-4f;
    const glm::vec3 pelvisW = glm::vec3(modelToWorld * glm::vec4(Position(globals[(size_t)Pelvis]), 1.0f));
    for (int f = 0; f < 2; ++f) {
        foot[f] = animFoot[f];
        if (warp) {
            const glm::vec3 v = glm::normalize(vel);
            const float along = glm::dot(animFoot[f] - pelvisW, v);
            foot[f] += v * (along * (in.StrideScale - 1.0f));
        }
    }
    // Where each foot bears its weight: the heel (held at the ankle) until the ball is the lower of the two over their
    // rest heights, then the ball - a planted foot rolls onto its toes and the ankle rises and travels over them.
    // ballOffset: the ball from the ankle, horizontal (the foot's own turn, as animated).
    glm::vec3 ballOffset[2] = {glm::vec3(0.0f), glm::vec3(0.0f)};
    bool ballDown[2] = {false, false}, heelDown[2] = {true, true}; // which is clearly the lower (5 mm either way)
    float heelRise[2] = {0.0f, 0.0f}, ballLift[2] = {1.0f, 1.0f};  // world m: the heel over the ball (against bind), the ball
    const float worldScale = glm::length(glm::vec3(modelToWorld[1]));
    for (int f = 0; f < 2; ++f) {
        if (Legs[f].Ball < 0) continue;
        const glm::vec3 ballW = glm::vec3(modelToWorld * glm::vec4(Position(globals[(size_t)Legs[f].Ball]), 1.0f));
        ballOffset[f] = glm::vec3(ballW.x - animFoot[f].x, 0.0f, ballW.z - animFoot[f].z);
        ballLift[f] = ballW.y - groundY0 - m_BallRest[f] * worldScale;
        const float heelLift = animFoot[f].y - groundY0 - m_RestHeight[f] * worldScale;
        ballDown[f] = ballLift[f] < heelLift - 0.005f;
        heelDown[f] = heelLift < ballLift[f] - 0.005f;
        heelRise[f] = heelLift - ballLift[f];
    }

    // Heel plant: the foot turned about its ball until the heel is down (model space: the turn, and the ankle's move).
    const glm::vec3 upModel = glm::normalize(glm::mat3(worldToModel) * up);
    glm::quat plantRot[2] = {glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f)};
    glm::vec3 plantShift[2] = {glm::vec3(0.0f), glm::vec3(0.0f)}; // world
    // The turn about the ball that brings the point `fromBall` (model) down by `drop` (model units), its length kept.
    auto lowerAboutBall = [&](const glm::vec3& fromBall, float drop) {
        const glm::quat none(1.0f, 0.0f, 0.0f, 0.0f);
        const float vy = glm::dot(fromBall, upModel), len = glm::length(fromBall);
        const glm::vec3 across = fromBall - upModel * vy;
        if (len < 1e-5f || glm::length(across) < 1e-5f || drop <= 1e-7f) return none;
        const float vy2 = std::max(vy - drop, -0.9f * len);
        const glm::vec3 v2 = glm::normalize(across) * std::sqrt(std::max(0.0f, len * len - vy2 * vy2)) + upModel * vy2;
        return RotationBetween(fromBall / len, v2 / len);
    };
    const float invScale = 1.0f / std::max(1e-6f, worldScale);
    for (int f = 0; f < 2; ++f) {
        FootState& st = m_Foot[f];
        // With a sole: its lowest heel and toe points over the animation's ground (world m).
        glm::vec3 soleHeel(0.0f), soleToe(0.0f);
        const bool sole = Legs[f].Ball >= 0 && SoleLows(f, globals, soleHeel, soleToe);
        const float heelH = soleHeel.y * worldScale, toeH = soleToe.y * worldScale;
        const bool standing = Legs[f].Ball >= 0 && (sole ? std::min(heelH, toeH) : ballLift[f]) < S.HeelPlantBallHeight;
        st.Plant = approach(st.Plant, standing ? std::clamp(in.HeelPlant, 0.0f, 1.0f) : 0.0f, S.HeelPlantHalflife);
        st.Stance = approach(st.Stance, sole && in.Contact[f] ? std::clamp(in.SoleContact, 0.0f, 1.0f) : 0.0f, S.HeelPlantHalflife);
        const float guard = sole ? std::clamp(in.SoleContact, 0.0f, 1.0f) : 0.0f; // the sole never into the ground
        if (Legs[f].Ball < 0 || (st.Plant <= 1e-6f && st.Stance <= 1e-6f && guard <= 1e-6f)) continue;
        const glm::vec3 ball = Position(globals[(size_t)Legs[f].Ball]);
        const glm::vec3 v = Position(globals[(size_t)Legs[f].Foot]) - ball;
        glm::quat rot(1.0f, 0.0f, 0.0f, 0.0f);
        float contact = 0.0f; // world m: the whole foot up (+) or down (-) onto its ground
        if (sole) {
            // The heel's lowest point down to the toes' lowest, then the lower of the two onto the ground.
            // In a step only part of it (SoleStanceHeel), so the heel still rolls up to push off.
            const float rise = std::max(0.0f, heelH - toeH - S.HeelPlantTolerance);
            const float step = (1.0f - st.Plant) * st.Stance;
            const float lower = rise * st.Plant + std::min(rise, S.SoleStanceHeel) * step;
            rot = lowerAboutBall(soleHeel - ball, lower * invScale);
            const float low = std::min(toeH, heelH - lower);
            contact = std::clamp(-low, -S.SoleContactMax, S.SoleContactMax) * st.Plant +
                      std::clamp(-low, -S.SoleStanceDrop, S.SoleContactMax) * step;
            // Whatever is still under the ground raised out (in the air too: the clips land heel first into the floor).
            contact += std::clamp(-(low + contact), 0.0f, std::max(0.0f, S.SoleContactMax - contact)) * guard;
        } else {
            rot = lowerAboutBall(v, std::max(0.0f, heelRise[f] - S.HeelPlantTolerance) * st.Plant * invScale);
        }
        plantRot[f] = rot;
        plantShift[f] = glm::mat3(modelToWorld) * (rot * v - v) + up * contact;
    }

    float need[2] = {0.0f, 0.0f};
    for (int f = 0; f < 2; ++f) {
        FootState& st = m_Foot[f];
        // Foot lock: held where it planted while its clip says it is in contact.
        glm::vec3 target = foot[f];
        // A foot let go for falling too far behind finishes catching up before it plants again.
        if (st.Dragged && st.ReleaseAge >= S.LockReleaseTime) st.Dragged = false;
        if (in.Contact[f] && !st.Dragged) {
            if (!st.Locked) {
                st.Locked = true;
                st.OnBall = ballDown[f];
                // Plants where it is drawn now, not where the animation is.
                st.Pin = foot[f] + st.ReleaseOffset + (st.OnBall ? ballOffset[f] : glm::vec3(0.0f));
                st.ReleaseOffset = glm::vec3(0.0f);
            } else if (ballDown[f] && !st.OnBall) {
                st.Pin += ballOffset[f]; // the heel comes up: hold the ball where it is drawn
                st.OnBall = true;
            } else if (heelDown[f] && st.OnBall) {
                st.Pin -= ballOffset[f]; // the heel comes down: hold the ankle where it is drawn
                st.OnBall = false;
            }
            // The ankle that puts the held point where it's pinned.
            const glm::vec3 ankle = st.Pin - (st.OnBall ? ballOffset[f] : glm::vec3(0.0f));
            const glm::vec3 lag(ankle.x - foot[f].x, 0.0f, ankle.z - foot[f].z);
            // Out of the leg's reach (the body turned or leaned off it): the leg would stop short and the foot hang in
            // the air, toes down. Let go as well.
            const LegChain& leg = Legs[f];
            const glm::vec3 hipW = glm::vec3(modelToWorld * glm::vec4(Position(globals[(size_t)leg.Thigh]), 1.0f)) + up * m_PelvisOffset;
            const float legLen = worldScale * (glm::length(Position(globals[(size_t)leg.Calf]) - Position(globals[(size_t)leg.Thigh])) +
                                               glm::length(Position(globals[(size_t)leg.Foot]) - Position(globals[(size_t)leg.Calf])));
            const glm::vec3 held(ankle.x, st.Have ? st.GroundY + (foot[f].y - groundY0) : foot[f].y, ankle.z);
            const bool outOfReach = glm::length(held - hipW) > legLen * 0.995f + S.LockReachSlack;
            if (glm::length(lag) > S.MaxLockDistance || outOfReach) {
                st.Locked = false; // fell too far behind (the body ran off it): let go and catch up
                st.Dragged = true;
                st.ReleaseOffset = st.ReleaseFrom = lag;
                st.ReleaseAge = 0.0f;
            }
        } else if (st.Locked) {
            st.Locked = false;
            const glm::vec3 ankle = st.Pin - (st.OnBall ? ballOffset[f] : glm::vec3(0.0f));
            st.ReleaseOffset = st.ReleaseFrom = glm::vec3(ankle.x - foot[f].x, 0.0f, ankle.z - foot[f].z);
            st.ReleaseAge = 0.0f;
        }
        if (st.Locked) {
            const glm::vec3 ankle = st.Pin - (st.OnBall ? ballOffset[f] : glm::vec3(0.0f));
            target.x = ankle.x;
            target.z = ankle.z;
        } else {
            // The catch-up eases in and out over LockReleaseTime (smoothstep): no jump on the frame the lock lets go.
            st.ReleaseAge += h * (float)steps;
            const float u = std::clamp(st.ReleaseAge / std::max(1e-4f, S.LockReleaseTime), 0.0f, 1.0f);
            st.ReleaseOffset = st.ReleaseFrom * (1.0f - u * u * (3.0f - 2.0f * u));
            target += st.ReleaseOffset;
        }
        // Ground under the (held) foot: keep the animation's lift over its own ground.
        const float lift = foot[f].y - groundY0;
        GroundHit hit;
        float groundY = groundY0;
        glm::vec3 normal = up;
        if (ground && ground->Probe(target.x, target.z, foot[f].y + S.ProbeUp, hit)) {
            groundY = hit.Height;
            normal = hit.Normal;
        }
        if (!st.Have) {
            st.GroundY = groundY;
            st.Normal = normal;
            st.Have = true;
        } else {
            st.GroundY = approach(st.GroundY, groundY, S.FootHalflife);
            const float keep = steps > 0 ? std::exp(-0.69314718f * h * (float)steps / std::max(1e-4f, S.FootHalflife)) : 1.0f;
            st.Normal = glm::normalize(glm::mix(normal, st.Normal, keep));
        }
        target.y = std::min(st.GroundY + lift, foot[f].y + S.MaxFootRaise);
        need[f] = target.y - foot[f].y;
        // The planted heel: the ankle lower (and a touch back). The pelvis gives only the reach the plant itself adds (to
        // the animated foot, not to a lock trailing behind: that one the leg is drawn in for as before), never more than
        // the heel came down.
        if (glm::dot(plantShift[f], plantShift[f]) > 0.0f) {
            target += plantShift[f];
            const LegChain& leg = Legs[f];
            const glm::vec3 hipW = glm::vec3(modelToWorld * glm::vec4(Position(globals[(size_t)leg.Thigh]), 1.0f));
            const float legLen = worldScale * (glm::length(Position(globals[(size_t)leg.Calf]) - Position(globals[(size_t)leg.Thigh])) +
                                               glm::length(Position(globals[(size_t)leg.Foot]) - Position(globals[(size_t)leg.Calf])));
            // Within where the leg solve starts easing its reach in (below), or the foot stops short of its ground.
            const float animReach = worldScale * glm::length(Position(globals[(size_t)leg.Foot]) - Position(globals[(size_t)leg.Thigh])) /
                                    std::max(1e-6f, legLen);
            const float most = legLen * std::clamp(animReach, 0.98f, 0.994f);
            // How far the hip must come down for the leg to reach `toFoot` (from the hip): |toFoot + up*d| = most.
            auto hipDrop = [&](const glm::vec3& toFoot) {
                const float dist = glm::length(toFoot);
                if (dist <= most || toFoot.y >= 0.0f) return 0.0f;
                const float b = toFoot.y, c = dist * dist - most * most;
                return std::max(0.0f, -b - std::sqrt(std::max(0.0f, b * b - c)));
            };
            const glm::vec3 base = foot[f] + up * need[f] - hipW;
            const float extra = std::clamp(hipDrop(base + plantShift[f]) - hipDrop(base), 0.0f, std::max(0.0f, -plantShift[f].y));
            need[f] -= extra;
        }
        st.Target = target;
    }

    // The pelvis drops so the lower foot can reach its ground (the legs can't stretch); it never rises.
    const float goal = std::clamp(std::min({need[0], need[1], 0.0f}), -S.MaxPelvisDrop, 0.0f);
    if (!m_HavePelvis) {
        m_PelvisOffset = goal;
        m_HavePelvis = true;
    } else {
        m_PelvisOffset = approach(m_PelvisOffset, goal, S.PelvisHalflife);
    }
    const float drop = m_PelvisOffset * weight;
    if (std::fabs(drop) > 1e-6f) {
        const glm::vec3 deltaModel = glm::mat3(worldToModel) * glm::vec3(0.0f, drop, 0.0f);
        const int parent = skel.Parents[(size_t)Pelvis];
        const glm::vec3 deltaLocal = parent >= 0 ? glm::inverse(glm::mat3(globals[(size_t)parent])) * deltaModel : deltaModel;
        pose[(size_t)Pelvis].T += deltaLocal;
        RefreshGlobals(pose, skel.Parents, globals, Pelvis);
    }

    // Each leg to its target, the foot tilted to the ground (fading out as it lifts).
    for (int f = 0; f < 2; ++f) {
        const LegChain& leg = Legs[f];
        const FootState& st = m_Foot[f];
        const glm::vec3 goalWorld = glm::mix(animFoot[f] + glm::vec3(0.0f, drop, 0.0f), st.Target, weight);
        glm::vec3 goalModel = glm::vec3(worldToModel * glm::vec4(goalWorld, 1.0f));
        const glm::vec3 hip = Position(globals[(size_t)leg.Thigh]);
        const float length = glm::length(Position(globals[(size_t)leg.Calf]) - hip) +
                             glm::length(Position(globals[(size_t)leg.Foot]) - Position(globals[(size_t)leg.Calf]));
        // Never asked past the leg's reach (it would snap straight and flip the knee) - but a leg the animation already
        // holds near straight isn't drawn in below what it has.
        const float animReach = glm::length(Position(globals[(size_t)leg.Foot]) - hip) / std::max(1e-6f, length);
        const float knee = std::clamp(animReach, 0.98f, 0.994f);
        const float onSole = std::max(st.Plant, st.Stance);
        if (onSole > 0.0f) {
            // A foot on its sole out of reach comes in toward the hip along the ground, not up off it (the clamp below
            // would leave it hanging, toes down).
            const glm::vec3 d = goalModel - hip;
            const float vertical = glm::dot(d, upModel), soft = knee * length;
            const glm::vec3 across = d - upModel * vertical;
            const float have = glm::length(across);
            if (glm::length(d) > soft && std::fabs(vertical) < soft && have > 1e-6f) {
                const float fit = std::sqrt(soft * soft - vertical * vertical);
                if (have > fit) goalModel = hip + upModel * vertical + across * glm::mix(1.0f, fit / have, onSole * weight);
            }
        }
        goalModel = ClampReach(hip, goalModel, length, knee, 0.995f);

        const float lift = foot[f].y - groundY0 - m_RestHeight[f] * glm::length(glm::vec3(modelToWorld[1]));
        const float tilt = weight * (1.0f - std::clamp(lift / std::max(1e-3f, S.AlignFadeHeight), 0.0f, 1.0f));
        glm::quat align = RotationBetween(upModel, glm::normalize(glm::mat3(worldToModel) * st.Normal));
        const float angle = glm::angle(align);
        const float limit = glm::radians(S.AlignMaxDegrees);
        float frac = tilt;
        if (angle > limit && angle > 1e-6f) frac *= limit / angle;
        align = glm::slerp(glm::quat(1.0f, 0.0f, 0.0f, 0.0f), align, frac);
        const bool planted = plantRot[f].w < 1.0f - 1e-7f && leg.Ball >= 0;
        const glm::quat toes = planted ? align * Rotation(globals[(size_t)leg.Ball]) : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
        const glm::quat plant = glm::slerp(glm::quat(1.0f, 0.0f, 0.0f, 0.0f), plantRot[f], weight);
        const glm::quat footRot = glm::normalize(align * plant * Rotation(globals[(size_t)leg.Foot]));
        SolveTwoBone(pose, skel.Parents, globals, leg.Thigh, leg.Calf, leg.Foot, goalModel, &footRot, 1.0f);
        if (planted) { // the toes stay as they were on the ground; only the foot behind them turned
            pose[(size_t)leg.Ball].R = glm::normalize(glm::inverse(Rotation(globals[(size_t)leg.Foot])) * toes);
            RefreshGlobals(pose, skel.Parents, globals, leg.Ball);
        }
    }
}

} // namespace IK
} // namespace Anim
