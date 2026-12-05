#include "HelperBones.h"

#include "AnimIK.h"

#include <json.hpp>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <sstream>

namespace Anim {

namespace {
using json = nlohmann::json;

glm::vec3 ReadVec3(const json& j, const glm::vec3& fallback) {
    if (!j.is_array() || j.size() != 3) return fallback;
    return glm::vec3(j[0].get<float>(), j[1].get<float>(), j[2].get<float>());
}

glm::vec3 SegmentAxis(const Pose& bind, int end) {
    const glm::vec3 t = bind[(size_t)end].T;
    return glm::dot(t, t) > 1e-12f ? glm::normalize(t) : glm::vec3(1.0f, 0.0f, 0.0f);
}
} // namespace

float HelperBoneSolver::CurveAt(const std::vector<glm::vec2>& curve, float x) {
    if (curve.empty()) return 1.0f;
    if (x <= curve.front().x) return curve.front().y;
    for (size_t i = 1; i < curve.size(); ++i)
        if (x <= curve[i].x) {
            const glm::vec2 a = curve[i - 1], b = curve[i];
            const float span = b.x - a.x;
            return span > 1e-6f ? a.y + (b.y - a.y) * ((x - a.x) / span) : b.y;
        }
    return curve.back().y;
}

bool HelperBoneSolver::FromJson(const std::string& text, std::string* error) {
    Twist.clear();
    Correctives.clear();
    m_Covered.clear();
    m_Order.clear();
    try {
        const json root = json::parse(text, nullptr, true, true); // comments allowed
        if (root.contains("twist"))
            for (const json& r : root["twist"]) {
                HelperTwistRule t;
                t.Bone = r.value("bone", std::string());
                t.Segment = r.value("segment", std::string());
                t.End = r.value("end", std::string());
                t.Carry = r.value("mode", std::string("carry")) != "undo";
                t.Fraction = r.value("fraction", -1.0f);
                Twist.push_back(t);
            }
        if (root.contains("correctives"))
            for (const json& r : root["correctives"]) {
                HelperCorrectiveRule c;
                c.Bone = r.value("bone", std::string());
                c.Driver = r.value("driver", std::string());
                c.Follow = std::clamp(r.value("follow", 0.0f), 0.0f, 1.0f);
                if (r.contains("measure")) {
                    const json& m = r["measure"];
                    c.MeasureTwist = m.value("type", std::string("twist")) != "angle";
                    c.MeasureAxis = ReadVec3(m.value("axis", json()), c.MeasureAxis);
                }
                if (glm::length(c.MeasureAxis) > 1e-6f) c.MeasureAxis = glm::normalize(c.MeasureAxis);
                if (r.contains("curve"))
                    for (const json& k : r["curve"])
                        if (k.is_array() && k.size() == 2) c.Curve.emplace_back(k[0].get<float>(), k[1].get<float>());
                std::sort(c.Curve.begin(), c.Curve.end(), [](const glm::vec2& a, const glm::vec2& b) { return a.x < b.x; });
                if (r.contains("rotate")) {
                    const json& rot = r["rotate"];
                    c.RotateAxis = ReadVec3(rot.value("axis", json()), c.RotateAxis);
                    if (glm::length(c.RotateAxis) > 1e-6f) c.RotateAxis = glm::normalize(c.RotateAxis);
                    c.RotateDegrees = rot.value("degrees", 0.0f);
                }
                c.Translate = ReadVec3(r.value("translate", json()), glm::vec3(0.0f));
                c.Push = r.value("push", 0.0f);
                Correctives.push_back(c);
            }
    } catch (const std::exception& e) {
        if (error) *error = e.what();
        Twist.clear();
        Correctives.clear();
        return false;
    }
    return true;
}

bool HelperBoneSolver::LoadFile(const std::string& path, std::string* error) {
    std::ifstream f(path, std::ios::binary);
    if (!f) {
        if (error) *error = "cannot open " + path;
        return false;
    }
    std::stringstream ss;
    ss << f.rdbuf();
    return FromJson(ss.str(), error);
}

int HelperBoneSolver::Bind(const Skeleton& skel, std::vector<std::string>* problems) {
    m_Covered.clear();
    m_Order.clear();
    auto problem = [&](const std::string& s) { if (problems) problems->push_back(s); };
    std::vector<HelperTwistRule> twist;
    for (HelperTwistRule t : Twist) {
        t.BoneIndex = skel.Find(t.Bone);
        t.SegmentIndex = skel.Find(t.Segment);
        t.EndIndex = skel.Find(t.End);
        if (t.BoneIndex < 0 || t.SegmentIndex < 0 || t.EndIndex < 0) {
            problem("twist '" + t.Bone + "': bone, segment or end not in the skeleton");
            continue;
        }
        if (skel.Parents[(size_t)t.BoneIndex] != t.SegmentIndex) {
            problem("twist '" + t.Bone + "': not a child of '" + t.Segment + "'");
            continue;
        }
        if (t.Fraction < 0.0f) {
            const glm::vec3 axis = SegmentAxis(skel.Bind, t.EndIndex);
            const float length = glm::length(skel.Bind[(size_t)t.EndIndex].T);
            const float share = length > 1e-6f ? std::clamp(glm::dot(skel.Bind[(size_t)t.BoneIndex].T, axis) / length, 0.0f, 1.0f) : 0.5f;
            t.Fraction = t.Carry ? share : 1.0f - share;
        }
        twist.push_back(t);
    }
    Twist = std::move(twist);
    std::vector<HelperCorrectiveRule> correctives;
    for (HelperCorrectiveRule c : Correctives) {
        c.BoneIndex = skel.Find(c.Bone);
        c.DriverIndex = skel.Find(c.Driver);
        if (c.BoneIndex < 0 || c.DriverIndex < 0) {
            problem("corrective '" + c.Bone + "': bone or driver not in the skeleton");
            continue;
        }
        const int parent = skel.Parents[(size_t)c.BoneIndex];
        c.ParentIsDriver = parent == c.DriverIndex;
        // "follow" is defined for a child or a sibling of the driver; curve-driven offsets work under any parent.
        if (c.Follow > 0.0f && !c.ParentIsDriver && parent != skel.Parents[(size_t)c.DriverIndex]) {
            problem("corrective '" + c.Bone + "': follow needs a child or a sibling of '" + c.Driver + "'");
            continue;
        }
        const glm::vec3 offset = skel.Bind[(size_t)c.BoneIndex].T;
        if (c.Push != 0.0f && glm::length(offset) > 1e-6f) c.Translate += glm::normalize(offset) * c.Push;
        c.Push = 0.0f; // folded in (Bind may run again)
        correctives.push_back(c);
    }
    Correctives = std::move(correctives);
    for (size_t i = 0; i < Twist.size(); ++i) m_Order.emplace_back(0, (int)i);
    for (size_t i = 0; i < Correctives.size(); ++i) m_Order.emplace_back(1, (int)i);
    auto boneOf = [&](const std::pair<int, int>& o) { return o.first == 0 ? Twist[(size_t)o.second].BoneIndex : Correctives[(size_t)o.second].BoneIndex; };
    std::stable_sort(m_Order.begin(), m_Order.end(), [&](const auto& a, const auto& b) { return boneOf(a) < boneOf(b); });
    for (const auto& o : m_Order) m_Covered.push_back(boneOf(o));
    m_Covered.erase(std::unique(m_Covered.begin(), m_Covered.end()), m_Covered.end());
    return (int)(Twist.size() + Correctives.size());
}

void HelperBoneSolver::Apply(const Skeleton& skel, Pose& pose) const {
    const Pose& bind = skel.Bind;
    if (pose.size() != bind.size()) return;
    for (int b : m_Covered) pose[(size_t)b] = bind[(size_t)b];
    for (const auto& o : m_Order) {
        if (o.first == 0) {
            const HelperTwistRule& t = Twist[(size_t)o.second];
            const float roll = t.Carry ? IK::EndRoll(pose, bind, t.SegmentIndex, t.EndIndex)
                                       : IK::SegmentRoll(pose, bind, t.SegmentIndex, t.EndIndex);
            const float amount = t.Carry ? roll * t.Fraction : -roll * t.Fraction;
            const glm::vec3 axis = SegmentAxis(bind, t.EndIndex);
            pose[(size_t)t.BoneIndex].R = glm::normalize(glm::angleAxis(amount, axis) * bind[(size_t)t.BoneIndex].R);
            continue;
        }
        const HelperCorrectiveRule& c = Correctives[(size_t)o.second];
        const glm::quat rb = bind[(size_t)c.DriverIndex].R;
        glm::quat rd = pose[(size_t)c.DriverIndex].R;
        if (glm::dot(rb, rd) < 0.0f) rd = -rd;
        const glm::quat delta = glm::normalize(glm::inverse(rb) * rd); // the driver's turn off bind, in its bind frame
        const float angle = c.MeasureTwist ? glm::degrees(IK::TwistAngle(delta, c.MeasureAxis))
                                           : glm::degrees(2.0f * std::acos(std::clamp(std::fabs(delta.w), 0.0f, 1.0f)));
        const float w = CurveAt(c.Curve, angle);
        LocalTRS& out = pose[(size_t)c.BoneIndex];
        const LocalTRS& hb = bind[(size_t)c.BoneIndex];
        glm::quat r = hb.R;
        if (c.Follow > 0.0f) {
            const glm::quat part = glm::slerp(rb, rd, c.Follow); // between the parent and the driver, in the parent's frame
            r = c.ParentIsDriver ? glm::inverse(rd) * part * hb.R : part * glm::inverse(rb) * hb.R;
        }
        if (c.RotateDegrees != 0.0f) r = r * glm::angleAxis(glm::radians(c.RotateDegrees * w), c.RotateAxis);
        out.R = glm::normalize(r);
        out.T = hb.T + c.Translate * w;
    }
}

} // namespace Anim
