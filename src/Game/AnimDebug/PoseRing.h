#pragma once

#include "Animation.h"      // LocalTRS
#include "ComponentsCore.h" // TransformComponent

#include <entt/entt.hpp>

#include <cstddef>
#include <cstdint>
#include <vector>

// The animation debug overlay's rewind (AnimDebug::Session): the player's body as drawn, frame by frame, in step with the
// Recorder - each entity the body places (its root, its pieces, their world twins, the arms and the guns) with its
// transform, and the pose a posed model was left with. Paused, the overlay puts a recorded frame back (Apply) so the body
// stands as it did then; the next simulated frame gets the live one back first. Outside the body's code: it reads the
// entities after the pose and writes them only while the game is paused.
namespace AnimDebug {

class PoseRing {
public:
    // Allocated once: Push reuses each frame's storage once the ring has gone round.
    void Reserve(std::size_t frames);
    void Clear() { m_Head = m_Count = 0; }
    // Records `entities` (null and gone ones skipped): the local transform, and the model's applied pose when it has one.
    // A pose equal to one already recorded this frame (pieces posed alike) is stored once.
    void Push(const entt::registry& reg, const std::vector<entt::entity>& entities);
    // Puts frame `i` (0 = oldest) back: each entity still there takes its transform, each model with the same node count
    // its pose. False when `i` is out of range.
    bool Apply(entt::registry& reg, std::size_t i);

    std::size_t Size() const { return m_Count; }
    std::size_t Capacity() const { return m_Ring.size(); }
    // Bytes the ring holds now (its frames' storage, reserved).
    std::size_t Bytes() const;
    // Frame `i`'s entities and its stored poses' nodes (tests, the timings).
    std::size_t Entities(std::size_t i) const { return i < m_Count ? Slot(i).Items.size() : 0; }
    std::size_t PoseNodes(std::size_t i) const { return i < m_Count ? Slot(i).Poses.size() : 0; }

private:
    struct Item {
        entt::entity E = entt::null;
        TransformComponent T;
        std::uint32_t PoseAt = 0, PoseCount = 0; // into the frame's Poses (count 0: no pose)
    };
    struct Frame {
        std::vector<Item> Items;
        std::vector<LocalTRS> Poses;
    };
    const Frame& Slot(std::size_t i) const { return m_Ring[(m_Head + i) % m_Ring.size()]; }
    std::vector<Frame> m_Ring;
    std::size_t m_Head = 0, m_Count = 0;
    std::vector<LocalTRS> m_Scratch; // Apply's pose (ApplyLocalPose takes a vector)
};

} // namespace AnimDebug
