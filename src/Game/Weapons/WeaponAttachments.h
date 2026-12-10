#pragma once

#include "WeaponDefinition.h"

#include <glm/glm.hpp>
#include <memory>
#include <vector>
#include <entt/entt.hpp>

class AssetLibrary;
class Model;
class World;

// The parts fitted to one copy of a gun (the first-person rig's or the body's): an entity per model of each attachment,
// carried on its bone of the gun's rig, shown while it is the one on. Also what the part changes about the gun: the
// muzzle moved out to the part's exit, the gun's own parts it replaces hidden.
class WeaponAttachmentRig {
public:
    // `gun` is the copy's model, still at its bind pose. `viewModelDepth` > 0: drawn as a view model (first person).
    // Attachments whose models are not on disk are left out (a checkout without the Drive's payloads).
    void Spawn(World& world, AssetLibrary& assets, const WeaponDefinition& def, const Model& gun, float viewModelDepth);
    void Despawn(World& world);
    bool Spawned() const { return m_Spawned; }

    // Each frame: `on` (an index into def.Attachments, -1 none) placed on the gun drawn at `gunWorld` and posed as `gun`;
    // the rest hidden. `visible` false hides them all. `shadowsOnly`: in the shadows, off the camera (the body's copy in
    // first person).
    void Place(World& world, const glm::mat4& gunWorld, const Model& gun, int on, bool visible, bool shadowsOnly = false);
    void SetViewModelScale(float scale);

    // The muzzle socket's offset (def.Muzzle.Offset in its bone's frame) with attachment `on` fitted: moved along the
    // bore (the socket's -Z) to the part's exit. def.Muzzle.Offset itself with none on.
    glm::mat4 MuzzleOffset(int on) const;
    // The gun's nodes attachment `on` hides (its HideBones), empty for none.
    const std::vector<int>& HiddenNodes(int on) const;
    // The muzzle flash's scale with `on` fitted (1 for none).
    float FlashScale(int on) const;

    // How far the muzzle moves out along the bore with attachment `i` on (metres; 0 for a part without an exit).
    float MuzzleAdvance(int i) const { return i >= 0 && i < (int)m_Parts.size() ? m_Parts[(size_t)i].Advance : 0.0f; }

private:
    struct Part {
        const WeaponAttachment* Def = nullptr;
        int Bone = -1;
        glm::mat4 MountInBone{1.0f}; // the part's origin in its bone's frame
        float Advance = 0.0f;
        std::vector<int> Hidden;
        std::vector<entt::entity> Entities;
        std::vector<std::shared_ptr<Model>> Models;
        bool Shown = false, ShadowsOnly = false;
    };
    std::vector<Part> m_Parts;
    glm::mat4 m_MuzzleOffset{1.0f};
    std::vector<int> m_None;
    std::uint64_t m_SceneLoads = 0;
    bool m_Spawned = false;
};
