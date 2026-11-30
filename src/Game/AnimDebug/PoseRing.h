#pragma once

#include "Animation.h"      // LocalTRS
#include "ComponentsCore.h" // TransformComponent

#include <entt/entt.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

class Model;

// The animation debug overlay's rewind (AnimDebug::Session): the player's body as drawn, frame by frame, in step with the
// Recorder - each entity the body places (its root, its pieces, their world twins, the arms and the guns) with its
// transform, and the pose a posed model was left with. Paused, the overlay puts a recorded frame back (Apply) so the body
// stands as it did then; the next simulated frame gets the live one back first. Outside the body's code: it reads the
// entities after the pose and writes them only while the game is paused.
//
// A body is ~23 posed models of ~355 nodes, but only ~80 of a model's nodes move off its bind pose, and pieces on the same
// skeleton carry the same values (the pieces copy the body's pose; the twins differ in the arms). So each model's pose is
// stored as the nodes that differ from a reference: the earlier model in the list that shares most of its values by node
// name, or its own bind pose - chosen when the list's models change. A frame of ~7000 nodes stores ~750 (~33 KB).
namespace AnimDebug {

class PoseRing {
public:
    // Allocated once: Push reuses each frame's storage once the ring has gone round.
    void Reserve(std::size_t frames);
    void Clear();
    // Records `entities` (null and gone ones skipped): the local transform, and the model's applied pose when it has one.
    void Push(const entt::registry& reg, const std::vector<entt::entity>& entities);
    // Puts frame `i` (0 = oldest) back: each entity still there takes its transform and its model its pose. False when `i`
    // is out of range.
    bool Apply(entt::registry& reg, std::size_t i);

    // A saved moment's poses (AnimMoment, the playback of --npc-test animreplay). Save: frame `i` as bytes - each item by
    // its place in the list Push was given (a replay's body has other entity ids), its transform and parent's world, its
    // model's node count and its pose's stored nodes; false (nothing written) when the frame holds no body.
    bool Save(std::size_t i, std::vector<unsigned char>& out) const;
    // Puts a saved frame on `entities` - a body built the same way (item k goes on entities[its place]) - as Apply puts a
    // recorded one. False with `error` set, and nothing changed, when the bytes or the list don't fit (another outfit or gun:
    // an item's place out of range or gone, or its model with another node count).
    bool ApplySaved(entt::registry& reg, const std::vector<entt::entity>& entities, const std::vector<unsigned char>& bytes,
                    std::string* error = nullptr);

    std::size_t Size() const { return m_Count; }
    std::size_t Capacity() const { return m_Ring.size(); }
    // Bytes the ring holds now (its frames' storage, reserved).
    std::size_t Bytes() const;
    // Frame `i`'s entities and the pose nodes it stores (tests, the timings).
    std::size_t Entities(std::size_t i) const { return i < m_Count ? Slot(i).Items.size() : 0; }
    // Frame `i` holds a body (pushed with entities).
    bool Recorded(std::size_t i) const { return Entities(i) > 0; }
    std::size_t PoseNodes(std::size_t i) const { return i < m_Count ? Slot(i).Nodes.size() : 0; }
    // How often the references were worked out again (the list of models changed), since Reserve.
    std::size_t Refits() const { return m_Refits; }

private:
    struct Item {
        entt::entity E = entt::null;
        std::uint16_t Slot = 0; // its place in the list Push was given (a saved frame is put back by it)
        TransformComponent T;
        // Its parent's world matrix then (identity: none). The body's root hangs off the moving player: put back as a local
        // under today's parent it would stand where the player is now, so where the parent moved since, T goes back
        // through it (the same world place).
        glm::mat4 ParentWorld{1.0f};
        bool HasParent = false;
        std::shared_ptr<Model> M;                // the posed model (kept: a later item's pose is stored against it)
        int Ref = -1;                            // the item its pose is stored against (-1: its bind pose)
        std::uint32_t NodeAt = 0, NodeCount = 0; // its stored nodes in the frame's Nodes
    };
    struct Node {
        std::uint32_t Index = 0;
        LocalTRS Trs;
    };
    struct Frame {
        std::vector<Item> Items;
        std::vector<Node> Nodes;
    };
    const Frame& Slot(std::size_t i) const { return m_Ring[(m_Head + i) % m_Ring.size()]; }
    // Apply's work on one frame (a recorded one, or a saved one put on today's entities).
    void ApplyFrame(entt::registry& reg, const Frame& fr);
    Frame m_Saved; // ApplySaved's scratch
    // An entity's world matrix from the registry (its transforms up the hierarchy).
    static glm::mat4 WorldOf(const entt::registry& reg, entt::entity e);
    // For each node of `m`, the same-named node of `ref` (-1: none, or no ref). Built once per pair. `Identity`: every node
    // is the same index in both (a twin and its piece: one model asset), so a pose compares against the other's straight.
    struct NodeMap {
        std::vector<int> Idx;
        bool Identity = false;
    };
    const NodeMap& NameMap(const Model* m, const Model* ref);
    const std::vector<LocalTRS>& Bind(const Model* m);
    // What `m`'s node `n` is stored against: `ref`'s same-named node, else its bind value.
    static const LocalTRS& Expected(int n, const NodeMap& map, const std::vector<LocalTRS>* refPose,
                                    const std::vector<LocalTRS>& bind);
    // How many of `pose`'s nodes would be stored against `refPose` (by `map`; null: the bind pose).
    static int Differing(const std::vector<LocalTRS>& pose, const NodeMap& map, const std::vector<LocalTRS>* refPose,
                         const std::vector<LocalTRS>& bind);
    // Each item's reference (Item::Ref) for this list of models, worked out again when the list changes.
    void ChooseRefs(const std::vector<const Model*>& models);

    std::vector<Frame> m_Ring;
    std::size_t m_Head = 0, m_Count = 0;
    struct PairHash {
        std::size_t operator()(const std::pair<const Model*, const Model*>& p) const {
            return std::hash<const void*>()(p.first) * 31u ^ std::hash<const void*>()(p.second);
        }
    };
    std::unordered_map<std::pair<const Model*, const Model*>, NodeMap, PairHash> m_Maps;
    std::unordered_map<const Model*, std::vector<LocalTRS>> m_Binds;
    std::vector<const Model*> m_Models, m_RefModels; // Push's scratch: this frame's posed models; the list m_RefOf is for
    std::vector<int> m_RefOf, m_ItemOf;
    std::size_t m_Refits = 0;
    std::vector<const std::vector<LocalTRS>*> m_Live; // Push's scratch: each item's live pose
    std::vector<std::vector<LocalTRS>> m_Recon;       // Apply's scratch: each item's rebuilt pose
};

} // namespace AnimDebug
