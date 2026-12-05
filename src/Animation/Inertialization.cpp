#include "Inertialization.h"

#include <algorithm>
#include <cmath>

namespace Anim {

namespace IM = InertializationMath;

glm::quat IM::FromScaledAngleAxis(const glm::vec3& v) {
    const float angle = glm::length(v);
    if (angle < 1e-8f) return glm::normalize(glm::quat(1.0f, 0.5f * v.x, 0.5f * v.y, 0.5f * v.z));
    const glm::vec3 axis = v / angle;
    const float s = std::sin(0.5f * angle);
    return glm::quat(std::cos(0.5f * angle), axis.x * s, axis.y * s, axis.z * s);
}

glm::vec3 IM::ToScaledAngleAxis(const glm::quat& qIn) {
    glm::quat q = glm::normalize(qIn);
    if (q.w < 0.0f) q = -q; // the shortest way round
    const glm::vec3 v(q.x, q.y, q.z);
    const float s = glm::length(v);
    if (s < 1e-8f) return 2.0f * v;
    return v * (2.0f * std::atan2(s, q.w) / s);
}

glm::vec3 IM::AngularVelocity(const glm::quat& a, const glm::quat& b, float dt) {
    if (dt <= 1e-6f) return glm::vec3(0.0f);
    return ToScaledAngleAxis(b * glm::conjugate(a)) / dt;
}

float IM::Smoothstep(float x) {
    x = std::clamp(x, 0.0f, 1.0f);
    return x * x * (3.0f - 2.0f * x);
}

glm::quat IM::SlerpAsSigned(const glm::quat& a, const glm::quat& bIn, float t) {
    glm::quat b = bIn;
    float c = glm::dot(a, b);
    if (c < -0.9999f) { // the same rotation a turn round: no spin through a full turn
        b = -b;
        c = -c;
    }
    if (c >= 0.0f) return glm::slerp(a, b, t);
    const float theta = std::acos(std::clamp(c, -1.0f, 1.0f));
    const float s = std::sin(theta);
    return glm::normalize(a * (std::sin((1.0f - t) * theta) / s) + b * (std::sin(t * theta) / s));
}

void Inertialization::Transition(const Pose& previous, const Pose& last, float dt, float blendTime) {
    const size_t n = last.size();
    m_Rot.resize(n);
    m_AngVel.resize(n);
    m_Pos.resize(n);
    m_LinVel.resize(n);
    m_Scale.resize(n);
    const bool haveVelocity = previous.size() == n && dt > 1e-6f;
    for (size_t i = 0; i < n; ++i) {
        m_Rot[i] = last[i].R;
        m_Pos[i] = last[i].T;
        m_Scale[i] = last[i].S;
        if (haveVelocity) {
            glm::vec3 w = IM::AngularVelocity(previous[i].R, last[i].R, dt);
            const float m = glm::length(w);
            if (m > Params.MaxAngularVelocity) w *= Params.MaxAngularVelocity / m;
            m_AngVel[i] = w;
            glm::vec3 v = (last[i].T - previous[i].T) / dt;
            const float lv = glm::length(v);
            if (lv > Params.MaxLinearVelocity) v *= Params.MaxLinearVelocity / lv;
            m_LinVel[i] = v;
        } else {
            m_AngVel[i] = glm::vec3(0.0f);
            m_LinVel[i] = glm::vec3(0.0f);
        }
    }
    m_GoalSet = false; // the hemisphere is chosen on the first Update, against the source
    m_Time = 0.0f;
    m_BlendTime = blendTime > 0.0f ? blendTime : Params.BlendTime;
    m_Active = m_BlendTime > 1e-4f && n > 0;
}

float Inertialization::BlendWeight() const { return m_Active ? IM::Smoothstep(m_Time / m_BlendTime) : 1.0f; }

void Inertialization::Update(float dt, const Pose& target, Pose& out) {
    const size_t n = target.size();
    if (!m_Active || m_Rot.size() != n) {
        m_Active = false;
        if (&out != &target) out = target;
        return;
    }
    // Extrapolate the source: velocity decays toward zero (exactly integrated: the travel over dt of a velocity decaying
    // as exp(-k t) is v (1 - exp(-k dt)) / k).
    const float k = 0.69314718f / std::max(1e-4f, Params.DecayHalflife);
    const float decay = std::exp(-k * std::max(0.0f, dt));
    const float travel = (1.0f - decay) / k;
    for (size_t i = 0; i < n; ++i) {
        m_Rot[i] = glm::normalize(IM::FromScaledAngleAxis(m_AngVel[i] * travel) * m_Rot[i]);
        m_AngVel[i] *= decay;
        m_Pos[i] += m_LinVel[i] * travel;
        m_LinVel[i] *= decay;
    }
    m_Time += std::max(0.0f, dt);
    const float a = BlendWeight();
    if (out.size() != n) out.resize(n);
    const bool first = !m_GoalSet;
    if (first) m_Goal.resize(n);
    for (size_t i = 0; i < n; ++i) {
        glm::quat t = target[i].R;
        const glm::vec3 tp = target[i].T, ts = target[i].S;
        // The hemisphere: the shorter way from the source at the start, then the target's sign kept continuous.
        if (glm::dot(first ? m_Rot[i] : m_Goal[i], t) < 0.0f) t = -t;
        m_Goal[i] = t;
        out[i].R = IM::SlerpAsSigned(m_Rot[i], t, a);
        out[i].T = glm::mix(m_Pos[i], tp, a);
        out[i].S = glm::mix(m_Scale[i], ts, a);
    }
    m_GoalSet = true;
    if (m_Time >= m_BlendTime) m_Active = false;
}

} // namespace Anim
