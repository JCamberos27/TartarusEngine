#pragma once
#include <array>
#include <string>
#include <vector>
#include <entt/entt.hpp>
#include <glm/glm.hpp>
class World;
namespace Gameplay {
enum class AttachmentKind { Muzzle, Grip, Optic };
struct WeaponAttachment {
    entt::entity Entity = entt::null;
    entt::entity Point = entt::null;
    entt::entity Flash = entt::null;
    std::string FiringSounds;
    std::string FiringSoundProfile;
    float FlashScale = 1.0f;
    bool DefaultOptic = false;
    std::vector<std::string> HideNodes;  // the gun's bones hidden while this is on (Hide Weapon Nodes)
    entt::entity Device = entt::null;    // the entity with its Tactical Device, if it has one
    entt::entity Laser = entt::null, Light = entt::null; // that device's emitters
};
enum class DeviceMode { Off = 0, Laser = 1, Light = 2, Both = 3 };
// Reads the public fields of the prefab's Attachment scripts. References are relative hierarchy paths.
class WeaponAttachments {
public:
    void Load(World& world, entt::entity root, std::array<int, 3> preferred = {{-1, -1, -1}});
    const WeaponAttachment* Selected(AttachmentKind kind) const;
    bool Pose(const World& world, entt::entity root, AttachmentKind kind, glm::mat4& out) const;
    bool ReferenceOpticPose(const World& world, entt::entity root, glm::mat4& out) const;
    bool OwnsEmitter(const World& world, entt::entity emitter) const;
    int Count(AttachmentKind kind) const { return (int)m_Items[(int)kind].size(); }
    const std::array<int, 3>& Indices() const { return m_Selected; }
    // Every selected attachment's Hide Weapon Nodes, once each.
    std::vector<std::string> HiddenWeaponNodes() const;
    // The first selected attachment that carries a Tactical Device (null: none on the gun).
    const WeaponAttachment* Device() const;
    // An emitter's pose relative to root (false: the device has no such emitter).
    bool EmitterPose(const World& world, entt::entity root, entt::entity emitter, glm::mat4& out) const;
private:
    std::array<std::vector<WeaponAttachment>, 3> m_Items;
    std::array<int, 3> m_Selected{{-1, -1, -1}};
};
}
