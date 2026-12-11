#include "AnimRetarget.h"

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtx/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <unordered_map>

namespace {

int FindNode(const std::vector<AnimNode>& nodes, const std::string& name) {
    for (int i = 0; i < (int)nodes.size(); ++i)
        if (nodes[(size_t)i].Name == name) return i;
    return -1;
}

bool IsIkBone(const std::string& name) { return name.rfind("ik_", 0) == 0; }

glm::quat RotationOf(const glm::mat4& m) {
    glm::mat3 r(m);
    for (int c = 0; c < 3; ++c) {
        const float len = glm::length(r[c]);
        if (len > 1e-8f) r[c] /= len;
    }
    return glm::normalize(glm::quat_cast(r));
}

glm::vec3 ScaleOf(const glm::mat4& m) { return {glm::length(glm::vec3(m[0])), glm::length(glm::vec3(m[1])), glm::length(glm::vec3(m[2]))}; }

glm::vec3 PositionOf(const glm::mat4& m) { return glm::vec3(m[3]); }

glm::mat4 Compose(const glm::vec3& pos, const glm::quat& rot, const glm::vec3& scale) {
    glm::mat4 m = glm::mat4_cast(rot);
    m[0] *= scale.x;
    m[1] *= scale.y;
    m[2] *= scale.z;
    m[3] = glm::vec4(pos, 1.0f);
    return m;
}

// The turn taking unit `from` onto unit `to` (shortest arc).
glm::quat Arc(const glm::vec3& from, const glm::vec3& to) {
    const float d = glm::dot(from, to);
    if (d > 0.999999f) return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
    if (d < -0.999999f) {
        glm::vec3 axis = glm::cross(glm::vec3(1, 0, 0), from);
        if (glm::length(axis) < 1e-4f) axis = glm::cross(glm::vec3(0, 1, 0), from);
        return glm::angleAxis(glm::pi<float>(), glm::normalize(axis));
    }
    return glm::normalize(glm::rotation(from, to));
}

// right / up / front from a skeleton's rest: up = pelvis to head, right = left thigh to right thigh.
bool BodyBasis(const std::vector<glm::mat4>& g, int pelvis, int head, int thighL, int thighR, glm::mat3& out) {
    if (pelvis < 0 || head < 0 || thighL < 0 || thighR < 0) return false;
    glm::vec3 up = PositionOf(g[(size_t)head]) - PositionOf(g[(size_t)pelvis]);
    glm::vec3 right = PositionOf(g[(size_t)thighR]) - PositionOf(g[(size_t)thighL]);
    if (glm::length(up) < 1e-6f || glm::length(right) < 1e-6f) return false;
    up = glm::normalize(up);
    right = right - up * glm::dot(right, up);
    if (glm::length(right) < 1e-6f) return false;
    right = glm::normalize(right);
    out = glm::mat3(right, up, glm::cross(right, up));
    return true;
}

float LegLength(const std::vector<glm::mat4>& g, int thigh, int calf, int foot) {
    if (thigh < 0 || calf < 0 || foot < 0) return 0.0f;
    return glm::length(PositionOf(g[(size_t)calf]) - PositionOf(g[(size_t)thigh])) +
           glm::length(PositionOf(g[(size_t)foot]) - PositionOf(g[(size_t)calf]));
}

// Which matched child a bone points at, for its rest alignment: the spine chain first, then the middle finger (a hand
// points along it), then the child with the most matched bones under it. Twist bones never.
int ChildPriority(const std::string& name) {
    if (name.find("twist") != std::string::npos) return -1;
    if (name.rfind("spine", 0) == 0 || name.rfind("neck", 0) == 0 || name == "head") return 3;
    if (name.rfind("middle_", 0) == 0) return 2;
    return 0;
}

} // namespace

std::vector<glm::mat4> AnimRestGlobals(const std::vector<AnimNode>& nodes) {
    std::vector<glm::mat4> g(nodes.size());
    for (size_t i = 0; i < nodes.size(); ++i)
        g[i] = nodes[i].Parent >= 0 ? AffineMul(g[(size_t)nodes[i].Parent], nodes[i].BindLocal) : nodes[i].BindLocal;
    return g;
}

std::vector<int> RetargetMatchByMap(const std::vector<AnimNode>& source, const std::vector<AnimNode>& target,
                                    const std::vector<std::pair<std::string, std::string>>& targetFromSource,
                                    std::vector<std::string>* missing) {
    std::unordered_map<std::string, int> src, tgt;
    for (int i = (int)source.size() - 1; i >= 0; --i) src[source[(size_t)i].Name] = i; // the first of a name wins
    for (int i = (int)target.size() - 1; i >= 0; --i) tgt[target[(size_t)i].Name] = i;
    std::vector<int> match(target.size(), -1);
    for (const auto& [t, s] : targetFromSource) {
        const auto ti = tgt.find(t);
        const auto si = src.find(s);
        if (ti == tgt.end() || si == src.end()) {
            if (missing) missing->push_back(t + " <- " + s);
            continue;
        }
        if (IsIkBone(t)) continue; // ik bones ride on others (AttachedFrame), never retargeted by rotation alone
        match[(size_t)ti->second] = si->second;
    }
    return match;
}

bool AnimRetargeter::Init(const std::vector<AnimNode>& source, const std::vector<AnimNode>& target,
                          const std::vector<int>& match, std::string& error, const std::vector<std::string>& restRelative) {
    *this = AnimRetargeter();
    if (match.size() != target.size()) {
        error = "match list does not cover the target skeleton";
        return false;
    }
    for (const std::string& name : restRelative) {
        const auto named = [&](const AnimNode& node) { return node.Name == name; };
        const auto it = std::find_if(target.begin(), target.end(), named);
        if (it == target.end() || match[(size_t)(it - target.begin())] < 0) {
            error = "restRelative bone '" + name + "' is not a matched bone of the target skeleton";
            return false;
        }
    }
    m_Target = target;
    m_Match = match;
    for (int m : match) m_Matched += m >= 0 ? 1 : 0;
    if (m_Matched < 8) {
        error = "only " + std::to_string(m_Matched) + " bones matched";
        return false;
    }

    m_SrcRest = AnimRestGlobals(source);
    m_TgtRest = AnimRestGlobals(target);
    const int n = (int)target.size();
    auto tNode = [&](const char* name) { return FindNode(target, name); };
    auto sNode = [&](const char* name) { const int t = FindNode(target, name); return t >= 0 ? match[(size_t)t] : -1; };

    glm::mat3 bs, bt;
    if (!BodyBasis(m_SrcRest, sNode("pelvis"), sNode("head"), sNode("thigh_l"), sNode("thigh_r"), bs)) {
        error = "the source has no pelvis / head / thigh_l / thigh_r match";
        return false;
    }
    if (!BodyBasis(m_TgtRest, tNode("pelvis"), tNode("head"), tNode("thigh_l"), tNode("thigh_r"), bt)) {
        error = "the target has no pelvis / head / thigh_l / thigh_r";
        return false;
    }
    m_Fm = bt * glm::transpose(bs);
    m_F = glm::normalize(glm::quat_cast(m_Fm));
    m_SrcLeg = LegLength(m_SrcRest, sNode("thigh_l"), sNode("calf_l"), sNode("foot_l"));
    m_TgtLeg = LegLength(m_TgtRest, tNode("thigh_l"), tNode("calf_l"), tNode("foot_l"));
    m_K = m_SrcLeg > 1e-6f && m_TgtLeg > 1e-6f ? m_TgtLeg / m_SrcLeg : 1.0f;

    // The matched tree: per target node its nearest matched ancestor, and per matched node the matched nodes directly
    // under it (no matched node between).
    m_MatchedAncestor.assign((size_t)n, -1);
    std::vector<int> depth((size_t)n, 0), subtree((size_t)n, 0);
    std::vector<std::vector<int>> matchedChildren((size_t)n);
    for (int i = 0; i < n; ++i) {
        const int p = target[(size_t)i].Parent;
        depth[(size_t)i] = p >= 0 ? depth[(size_t)p] + 1 : 0;
        if (p >= 0) m_MatchedAncestor[(size_t)i] = match[(size_t)p] >= 0 ? p : m_MatchedAncestor[(size_t)p];
        if (match[(size_t)i] >= 0 && m_MatchedAncestor[(size_t)i] >= 0) matchedChildren[(size_t)m_MatchedAncestor[(size_t)i]].push_back(i);
    }
    for (int i = n - 1; i >= 0; --i)
        if (match[(size_t)i] >= 0 && m_MatchedAncestor[(size_t)i] >= 0)
            subtree[(size_t)m_MatchedAncestor[(size_t)i]] += subtree[(size_t)i] + 1;

    // Per matched node, the constant part of R(t) = F * source(t) * Off: Off = inv(F S) * A * T, where A swings the
    // target's rest bone onto the source's rest bone direction (toward the preferred matched child).
    m_Off.assign((size_t)n, glm::quat(1, 0, 0, 0));
    m_Align.assign((size_t)n, glm::quat(1, 0, 0, 0));
    m_TgtRot.resize((size_t)n);
    m_TgtScale.resize((size_t)n);
    for (int i = 0; i < n; ++i) {
        m_TgtRot[(size_t)i] = RotationOf(m_TgtRest[(size_t)i]);
        m_TgtScale[(size_t)i] = ScaleOf(m_TgtRest[(size_t)i]);
    }
    for (int i = 0; i < n; ++i) {
        const int a0 = m_MatchedAncestor[(size_t)i];
        glm::quat a = a0 >= 0 ? m_Align[(size_t)a0] : glm::quat(1, 0, 0, 0);
        if (match[(size_t)i] < 0) {
            m_Align[(size_t)i] = a; // an unmatched bone keeps its matched ancestor's alignment (AttachedFrame uses it)
            continue;
        }
        int best = -1;
        for (int c : matchedChildren[(size_t)i]) {
            if (best < 0) { best = c; continue; }
            const int pc = ChildPriority(target[(size_t)c].Name), pb = ChildPriority(target[(size_t)best].Name);
            if (pc > pb || (pc == pb && subtree[(size_t)c] > subtree[(size_t)best])) best = c;
        }
        if (best >= 0 && ChildPriority(target[(size_t)best].Name) < 0) best = -1;
        if (std::find(restRelative.begin(), restRelative.end(), target[(size_t)i].Name) != restRelative.end()) best = -1;
        if (best >= 0) {
            const glm::vec3 td = PositionOf(m_TgtRest[(size_t)best]) - PositionOf(m_TgtRest[(size_t)i]);
            const glm::vec3 sd = m_Fm * (PositionOf(m_SrcRest[(size_t)match[(size_t)best]]) - PositionOf(m_SrcRest[(size_t)match[(size_t)i]]));
            if (glm::length(td) > 1e-6f && glm::length(sd) > 1e-6f) a = Arc(glm::normalize(td), glm::normalize(sd));
        }
        m_Align[(size_t)i] = glm::normalize(a);
        m_Off[(size_t)i] = glm::normalize(glm::inverse(m_F * RotationOf(m_SrcRest[(size_t)match[(size_t)i]])) * m_Align[(size_t)i] * m_TgtRot[(size_t)i]);
    }

    // Unmatched bones between a matched bone and a matched one below it share their turns by depth.
    m_Lower.assign((size_t)n, -1);
    m_Frac.assign((size_t)n, 0.0f);
    std::vector<std::vector<int>> children((size_t)n); // each node's non-IK children, in node order
    for (int c = 0; c < n; ++c)
        if (target[(size_t)c].Parent >= 0 && !IsIkBone(target[(size_t)c].Name)) children[(size_t)target[(size_t)c].Parent].push_back(c);
    std::vector<int> queue;
    for (int i = 0; i < n; ++i) {
        if (match[(size_t)i] >= 0 || m_MatchedAncestor[(size_t)i] < 0 || IsIkBone(target[(size_t)i].Name)) continue;
        int found = -1; // the first matched node below i, breadth first
        queue.assign(1, i);
        for (size_t q = 0; q < queue.size() && found < 0; ++q)
            for (int c : children[(size_t)queue[q]]) {
                if (match[(size_t)c] >= 0) { found = c; break; }
                queue.push_back(c);
            }
        if (found < 0) continue;
        const int a = m_MatchedAncestor[(size_t)i];
        m_Lower[(size_t)i] = found;
        m_Frac[(size_t)i] = float(depth[(size_t)i] - depth[(size_t)a]) / float(std::max(1, depth[(size_t)found] - depth[(size_t)a]));
    }

    m_Driven.assign((size_t)n, false);
    m_Moves.assign((size_t)n, false);
    for (int i = 0; i < n; ++i) {
        m_Driven[(size_t)i] = match[(size_t)i] >= 0 || m_Lower[(size_t)i] >= 0;
        m_Moves[(size_t)i] = match[(size_t)i] >= 0 && (m_MatchedAncestor[(size_t)i] < 0 || target[(size_t)i].Name == "pelvis");
    }
    return true;
}

void AnimRetargeter::Apply(const std::vector<glm::mat4>& src, std::vector<glm::mat4>& out) const {
    const int n = (int)m_Target.size();
    out.resize((size_t)n);
    std::vector<glm::quat> rot((size_t)n), turn((size_t)n);
    for (int i = 0; i < n; ++i)
        if (const int s = m_Match[(size_t)i]; s >= 0) {
            rot[(size_t)i] = glm::normalize(m_F * RotationOf(src[(size_t)s]) * m_Off[(size_t)i]);
            turn[(size_t)i] = glm::normalize(rot[(size_t)i] * glm::inverse(m_TgtRot[(size_t)i]));
        }
    for (int i = 0; i < n; ++i)
        if (const int lo = m_Lower[(size_t)i]; lo >= 0) {
            const int a = m_MatchedAncestor[(size_t)i];
            turn[(size_t)i] = glm::normalize(glm::slerp(turn[(size_t)a], turn[(size_t)lo], m_Frac[(size_t)i]));
            rot[(size_t)i] = glm::normalize(turn[(size_t)i] * m_TgtRot[(size_t)i]);
        }
    for (int i = 0; i < n; ++i) {
        const AnimNode& node = m_Target[(size_t)i];
        const int p = node.Parent;
        if (!m_Driven[(size_t)i]) {
            out[(size_t)i] = p >= 0 ? AffineMul(out[(size_t)p], node.BindLocal) : node.BindLocal;
            continue;
        }
        glm::vec3 pos = p >= 0 ? glm::vec3(out[(size_t)p] * glm::vec4(node.BindTRS.T, 1.0f)) : node.BindTRS.T;
        if (m_Moves[(size_t)i]) {
            const int s = m_Match[(size_t)i];
            pos = PositionOf(m_TgtRest[(size_t)i]) + m_Fm * (PositionOf(src[(size_t)s]) - PositionOf(m_SrcRest[(size_t)s])) * m_K;
        }
        out[(size_t)i] = Compose(pos, rot[(size_t)i], m_TgtScale[(size_t)i]);
    }
}

glm::mat4 AnimRetargeter::AttachedFrame(int anchor, const glm::mat4& frame, const glm::mat4& frameRest, const glm::mat4& targetRest,
                                        const std::vector<glm::mat4>& src, const std::vector<glm::mat4>& tgt) const {
    if (anchor < 0 || anchor >= (int)m_Target.size() || m_Match[(size_t)anchor] < 0) return targetRest;
    const int s = m_Match[(size_t)anchor];
    const glm::quat off = glm::normalize(glm::inverse(m_F * RotationOf(frameRest)) * m_Align[(size_t)anchor] * RotationOf(targetRest));
    const glm::quat r = glm::normalize(m_F * RotationOf(frame) * off);
    const glm::vec3 pos = PositionOf(tgt[(size_t)anchor]) + m_Fm * (PositionOf(frame) - PositionOf(src[(size_t)s]));
    return Compose(pos, r, ScaleOf(targetRest));
}
