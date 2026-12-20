#pragma once

#include <entt/entt.hpp>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <cstdint>
#include <map>
#include <memory>
#include <random>
#include <string>
#include <string_view>
#include <vector>

class AssetLibrary;
class Camera;
class Model;
class World;
struct MaterialAsset;

// One spent case thrown out of an ejection port (FirstPersonWeapon::TakeEjections).
struct CasingSpawn {
    // Views into the weapon's definition (alive while it is loaded; the cases are spawned the step they are thrown).
    std::string_view Model;    // the casing mesh
    std::string_view Material; // .mat for every submesh; empty keeps the import
    glm::vec3 Position{0.0f};
    glm::vec3 Velocity{0.0f};
    glm::quat Rotation{1.0f, 0.0f, 0.0f, 0.0f};
    glm::vec3 AngularVelocity{0.0f}; // world space, rad/s
};

// The spent cases on the ground. Each is a model entity (lit and shadowed like any other) moved by a
// small integrator - gravity, tumble, a sphere sweep against the solid world, a few bounces - until it
// lies down on its side and sleeps, after which it costs nothing but its draw. (No sound: the old casing
// sounds are not part of this engine yet.)
//
// The cases are a pool: each is made when needed, up to SoftCap, and past it a new one is the oldest unseen case of its
// kind moved to the muzzle (no entity is created or destroyed per shot once the pile is full; the same lifetime rules
// pick who may go, so what the player can see never pops).
//
// Cases stay where they land. One is only ever removed while the camera can't see it (outside the
// view, or hidden behind something): once the player is DespawnDistance away from it, or - when more
// than SoftCap have piled up - oldest first. HardCap is a safety net for a pile that is all in view.
// Play-only state: the caller clears it when Play ends.
class ShellCasings {
public:
    struct Settings {
        float DespawnDistance = 25.0f; // metres from the player
        int SoftCap = 96;              // past this, the oldest unseen cases go
        int HardCap = 1024;            // past this, the oldest go even in view (never in practice)
        float Gravity = 9.81f;
        float Restitution = 0.3f;      // of the speed into a surface
        float Friction = 0.35f;        // of the speed along it, per bounce
        float ViewAspect = 2.4f;       // widest screen the view test allows for (wider = keeps more)
        int OcclusionRaysPerFrame = 8; // line-of-sight checks per frame; an unchecked case counts as seen
    };

    // One case for the lifetime rules (PickRemovals).
    struct LifeInput {
        glm::vec3 Position{0.0f};
        bool Seen = true;
        std::uint64_t Order = 0; // spawn order: lower is older
    };
    // Indices into `cases` to remove, by the rules above. Pure: no world, no physics, no GL.
    static std::vector<int> PickRemovals(const std::vector<LifeInput>& cases, const glm::vec3& player,
                                         const Settings& s);
    // Whether a sphere is inside the camera's view (generous: the far plane is ignored).
    static bool InView(const glm::vec3& camPos, const glm::vec3& front, const glm::vec3& right, const glm::vec3& up,
                       float fovDegrees, float aspect, const glm::vec3& point, float radius);

    void Spawn(World& world, AssetLibrary& assets, const CasingSpawn& spawn);
    // Loads a gun's case (its mesh and material) ahead of its first shot, which would otherwise read the mesh from disk
    // in the frame it fires. Returns the material (null: none named, or it didn't load) for the caller to warm its
    // shader programs. Clear() forgets it with the rest.
    std::shared_ptr<MaterialAsset> Preload(AssetLibrary& assets, std::string_view model, std::string_view material);
    // Makes `count` cases of that kind now (Play's start) and parks them out of sight: a shot then moves one to the
    // muzzle instead of creating an entity, which in a big scene costs a few ms in the frame it fires (the editor's
    // hierarchy, the renderer's candidate list and the transform cache each take the new entity in). Returns how many
    // were made (0: the case didn't load).
    int Reserve(World& world, AssetLibrary& assets, std::string_view model, std::string_view material, int count);
    int Parked() const;
    // The same for a mesh already loaded (spawn.Model is not read).
    void Spawn(World& world, const std::shared_ptr<Model>& mesh, const std::shared_ptr<MaterialAsset>& material, const CasingSpawn& spawn);
    // Moves the cases, then removes the ones the rules let go of.
    void Update(World& world, float dt, const Camera& camera, const glm::vec3& player);
    void Clear(World& world);

    Settings& Config() { return m_Settings; }
    int Count() const { return (int)m_Cases.size(); }
    int SleepingCount() const;
    std::uint64_t SpawnedTotal() const { return m_Order; }

private:
    struct Kind {
        std::shared_ptr<Model> Mesh;
        std::shared_ptr<MaterialAsset> Material;
    };
    struct Case {
        entt::entity Entity = entt::null;
        glm::vec3 Position{0.0f}, Velocity{0.0f}, AngularVelocity{0.0f};
        glm::quat Rotation{1.0f, 0.0f, 0.0f, 0.0f};
        glm::vec3 LongAxis{0.0f, 1.0f, 0.0f}; // model space
        float Radius = 0.005f;                // across the case (the sweep)
        float Length = 0.04f;
        float GroundTime = 0.0f;              // time spent slow on the ground
        float Age = 0.0f;
        bool Sleeping = false;
        bool Seen = true; // as of the last Update (a new or moved case is shown)
        std::uint64_t Order = 0;
        // Its line-of-sight ray, queued for the physics step's pass (PhysicsWorld::QueueRaycast; answered a frame later):
        // the ticket and what the answer is read against. ~0: none waiting.
        std::uint64_t OccTicket = ~std::uint64_t(0);
        float OccDist = 0.0f, OccReach = 0.0f;
        const Kind* From = nullptr;
    };
    void Step(Case& c, float dt);
    void Place(World& world, Kind& kind, const CasingSpawn& spawn);
    entt::entity Make(World& world, Kind& kind, const glm::vec3& position, const glm::quat& rotation);
    Kind* FindKind(AssetLibrary& assets, const CasingSpawn& spawn);

    Settings m_Settings;
    std::vector<Case> m_Cases;
    std::map<std::string, Kind> m_Kinds; // by model + material
    std::map<const Model*, Kind> m_Direct; // meshes handed in already loaded
    std::map<const Kind*, std::vector<entt::entity>> m_Spare; // Reserve's cases, parked until a shot takes one
    // The kind of the last case: a gun throws the same one every shot, so it is found without building its key.
    Kind* m_LastKind = nullptr;
    std::string m_LastModel, m_LastMaterial;
    std::uint64_t m_Order = 0;
    std::mt19937 m_Rng{0x5eed};
};
