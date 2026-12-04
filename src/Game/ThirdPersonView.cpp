#include "ThirdPersonView.h"

#include "GameModuleAPI.h" // QueryFilter, RaycastHit
#include "PhysicsWorld.h"

#include <algorithm>
#include <cmath>

glm::vec3 ThirdPersonView::ShoulderPoint(const Settings& s, const glm::vec3& eye, const glm::vec3& right, float side, float ads) {
    const float a = std::clamp(ads, 0.0f, 1.0f);
    const float shoulder = s.Shoulder + (s.AdsShoulder - s.Shoulder) * a;
    const float height = s.Height + (s.AdsHeight - s.Height) * a;
    return eye + right * (shoulder * side) + glm::vec3(0.0f, height, 0.0f);
}

glm::vec3 ThirdPersonView::Placement(const Settings& s, const glm::vec3& eye, const glm::vec3& front, const glm::vec3& right,
                                     float side, float ads) {
    const float a = std::clamp(ads, 0.0f, 1.0f);
    const float dist = s.Distance + (s.AdsDistance - s.Distance) * a;
    return ShoulderPoint(s, eye, right, side, ads) - front * dist;
}

float ThirdPersonView::Ease(float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

void ThirdPersonView::Snap() { m_Snap = true; }

namespace {
// How far a sphere gets from `from` toward `to` before the solid world stops it (the whole way: the length).
float Clear(const glm::vec3& from, const glm::vec3& to, float radius) {
    const glm::vec3 d = to - from;
    const float len = glm::length(d);
    if (len < 1e-4f) return len;
    const glm::vec3 dir = d / len;
    QueryFilter f;
    f.HitTriggers = 0;
    RaycastHit hit;
    const bool recording = PhysicsWorld::GetQueryRecording(); // plumbing, not a gameplay query (physics overlay)
    PhysicsWorld::SetQueryRecording(false);
    const bool struck = PhysicsWorld::SphereCastSolid(&from.x, &dir.x, radius, len, f, hit) && hit.Hit;
    PhysicsWorld::SetQueryRecording(recording);
    return struck ? std::max(0.0f, hit.Distance) : len;
}
} // namespace

void ThirdPersonView::Update(const Camera& eyeCam, const glm::vec3& pivot, float ads, float dt, bool collide, float hipFov) {
    const Settings& s = Config;
    if (m_Snap) {
        m_T = m_Want ? 1.0f : 0.0f;
        m_SideNow = m_Side;
        m_Pull = 1.0f;
        m_Snap = false;
    } else if (dt > 0.0f) {
        const float step = dt / std::max(s.GlideTime, 1e-3f);
        m_T = m_Want ? std::min(1.0f, m_T + step) : std::max(0.0f, m_T - step);
        m_SideNow += (m_Side - m_SideNow) * (1.0f - std::exp(-dt * 3.0f / std::max(s.ShoulderSwapTime, 1e-3f)));
    }
    const float glide = Ease(m_T);
    const glm::vec3 eye = eyeCam.Position;
    const glm::vec3 front = glm::normalize(eyeCam.Front());
    glm::vec3 right = glm::cross(front, glm::vec3(0.0f, 1.0f, 0.0f));
    right = glm::length(right) > 1e-4f ? glm::normalize(right) : glm::normalize(eyeCam.Right());

    m_Cam = eyeCam;
    m_Cam.Roll = 0.0f;
    m_Cam.Orthographic = false;
    m_Cam.NearPlane = std::max(eyeCam.NearPlane, 0.05f);
    m_Rendering = false;
    m_HaveAim = false;
    if (glide <= 0.0f) {
        m_Pull = 1.0f;
        return;
    }

    // The wanted point, then the walls: out to the shoulder first (a wall beside the player), then back from there.
    const glm::vec3 shoulder = ShoulderPoint(s, pivot, right, m_SideNow, ads);
    const glm::vec3 wanted = Placement(s, pivot, front, right, m_SideNow, ads);
    glm::vec3 pos = wanted;
    if (collide) {
        const float toShoulder = glm::length(shoulder - pivot);
        const float side = Clear(pivot, shoulder, s.Radius);
        const glm::vec3 reached = toShoulder > 1e-4f ? pivot + (shoulder - pivot) * (side / toShoulder) : pivot;
        const float back = glm::length(wanted - shoulder);
        const float out = back > 1e-4f ? Clear(reached, reached + (wanted - shoulder), s.Radius) / back : 1.0f;
        const float lateral = toShoulder > 1e-4f ? side / toShoulder : 1.0f;
        // One fraction for both legs (the tighter), so the camera slides in along a straight line toward the eye.
        const float allowed = std::clamp(std::min(out, lateral), 0.0f, 1.0f);
        if (allowed < m_Pull || dt <= 0.0f) m_Pull = allowed;
        else m_Pull += (allowed - m_Pull) * (1.0f - std::exp(-dt / std::max(s.ReturnTime, 1e-3f)));
        pos = pivot + (wanted - pivot) * m_Pull;
    } else {
        m_Pull = 1.0f;
    }
    // The glide: along the line from the eye (and from the eye's FOV to the shoulder's).
    m_Cam.Position = eye + (pos - eye) * glide;
    if (hipFov > 0.0f) {
        const float a = std::clamp(ads, 0.0f, 1.0f);
        const float shoulderFov = hipFov * (1.0f + (s.AdsFovScale - 1.0f) * a);
        m_Cam.Fov = eyeCam.Fov + (shoulderFov - eyeCam.Fov) * glide;
    }
    m_Rendering = glm::length(m_Cam.Position - eye) >= kInsideHead;
    if (!m_Rendering) {
        m_Cam.Position = eye; // inside the head: the first-person frame, from the eye itself
        m_Cam.Fov = eyeCam.Fov;
        return;
    }

    // What the crosshair covers: down the camera's centre, from the eye's depth on.
    const float start = std::max(0.0f, glm::dot(pivot - m_Cam.Position, front));
    const glm::vec3 origin = m_Cam.Position + front * start;
    bool struck = false;
    RaycastHit hit;
    if (collide) { // (no world to cast against: the far point)
        QueryFilter f;
        f.HitTriggers = 0;
        const bool recording = PhysicsWorld::GetQueryRecording();
        PhysicsWorld::SetQueryRecording(false);
        struck = PhysicsWorld::RaycastFiltered(&origin.x, &front.x, kAimRange, f, hit) && hit.Hit;
        PhysicsWorld::SetQueryRecording(recording);
    }
    m_Aim = origin + front * (struck ? hit.Distance : kAimRange);
    m_HaveAim = true;
}
