#include "PoseRing.h"

#include "ComponentsRender.h" // RenderableComponent
#include "Model.h"

#include <cstring>

namespace AnimDebug {

void PoseRing::Reserve(std::size_t frames) {
    m_Ring.assign(frames, Frame{});
    m_Head = m_Count = 0;
}

void PoseRing::Push(const entt::registry& reg, const std::vector<entt::entity>& entities) {
    if (m_Ring.empty()) return;
    std::size_t slot;
    if (m_Count < m_Ring.size()) {
        slot = (m_Head + m_Count) % m_Ring.size();
        ++m_Count;
    } else {
        slot = m_Head;
        m_Head = (m_Head + 1) % m_Ring.size();
    }
    Frame& fr = m_Ring[slot];
    fr.Items.clear(); // (capacity kept: no allocation once the ring has gone round)
    fr.Poses.clear();
    for (const entt::entity e : entities) {
        if (e == entt::null || !reg.valid(e) || !reg.all_of<TransformComponent>(e)) continue;
        Item it;
        it.E = e;
        it.T = reg.get<TransformComponent>(e);
        if (const RenderableComponent* r = reg.try_get<RenderableComponent>(e); r && r->ModelRef && r->ModelRef->HasExternalPose()) {
            const std::vector<LocalTRS>& pose = r->ModelRef->AppliedLocalPose();
            if (!pose.empty() && (int)pose.size() == r->ModelRef->NodeCount()) {
                it.PoseCount = (std::uint32_t)pose.size();
                it.PoseAt = (std::uint32_t)fr.Poses.size();
                // The same pose as an earlier item's (the pieces share the body's): point at it. Different skeletons or
                // poses differ in the first bytes, so the compare stops early.
                for (const Item& prev : fr.Items)
                    if (prev.PoseCount == it.PoseCount &&
                        std::memcmp(&fr.Poses[prev.PoseAt], pose.data(), pose.size() * sizeof(LocalTRS)) == 0) {
                        it.PoseAt = prev.PoseAt;
                        break;
                    }
                if (it.PoseAt == fr.Poses.size()) fr.Poses.insert(fr.Poses.end(), pose.begin(), pose.end());
            }
        }
        fr.Items.push_back(it);
    }
}

bool PoseRing::Apply(entt::registry& reg, std::size_t i) {
    if (i >= m_Count) return false;
    const Frame& fr = Slot(i);
    for (const Item& it : fr.Items) {
        if (!reg.valid(it.E) || !reg.all_of<TransformComponent>(it.E)) continue;
        reg.get<TransformComponent>(it.E) = it.T;
        if (it.PoseCount == 0) continue;
        RenderableComponent* r = reg.try_get<RenderableComponent>(it.E);
        if (!r || !r->ModelRef || r->ModelRef->NodeCount() != (int)it.PoseCount) continue;
        m_Scratch.assign(fr.Poses.begin() + it.PoseAt, fr.Poses.begin() + it.PoseAt + it.PoseCount);
        r->ModelRef->ApplyLocalPose(m_Scratch);
    }
    return true;
}

std::size_t PoseRing::Bytes() const {
    std::size_t b = m_Ring.capacity() * sizeof(Frame) + m_Scratch.capacity() * sizeof(LocalTRS);
    for (const Frame& f : m_Ring) b += f.Items.capacity() * sizeof(Item) + f.Poses.capacity() * sizeof(LocalTRS);
    return b;
}

} // namespace AnimDebug
