#pragma once
// What every Quantum-rigged character's body shares, the player's (PlayerBody) and the NPCs' (Game/Npc):
//
//   CharacterGround  the ground under a foot: the terrain grid where there is one, else a physics ray down; never a
//                    character's capsule (another body's, or its own around its feet)
//   CharacterRig     what all the bodies of one kind share, loaded once: the skeleton, the locomotion graph
//                    (project/animations/graphs/quantum_unarmed.graph.json), the clip library, the helper-bone rules and
//                    the gaits measured from the clips
//   CharacterBody    one body: its skinned model in the world and its animation pipeline (Anim::AnimCharacter)
//
// Per frame its driver writes AnimParams and says where the capsule is (CharacterBody::Frame); Update runs
//   AnimParams -> the graph -> foot grounding with foot locks in contact windows -> helper bones -> the skinned body
// standing at the capsule's feet, facing its yaw, and hands back the root motion an authored clip (a start, stop, pivot
// or turn in place) asks of the capsule for the next frame, the way PlayerBody hands it to Player::BodyMotion.
//
// The plant-slide meters are PlayerBody's: a foot in its clip's contact window on the ground, this frame and the last,
// at the point bearing its weight (the lower of ankle and ball over their rest heights).
#include "Animation/AnimCharacter.h"
#include "Animation/LibraryClips.h"
#include "Animation/LocomotionGaits.h"

#include <entt/entt.hpp>
#include <glm/glm.hpp>

#include <functional>
#include <memory>
#include <string>
#include <vector>

class AssetLibrary;
class Model;
class World;
struct TerrainGrid;

// The ground under a world (x, z), for foot grounding and the slide meters' slope.
class CharacterGround final : public Anim::IK::GroundQuery {
public:
    Anim::IK::TerrainGround Terrain;
    bool HaveTerrain = false;
    // Finds the world's terrain (if any). The grid must outlive the probes (the world's own, held by its terrain).
    void Setup(World& world);
    bool Probe(float x, float z, float fromY, Anim::IK::GroundHit& out) const override;

private:
    std::shared_ptr<const TerrainGrid> m_Grid;
};

// The body's model space (+Z forward) placed at `feet` facing `facingYawDeg` (the camera's yaw convention: forward =
// (cos yaw, 0, sin yaw)).
glm::mat4 CharacterBodyToWorld(const glm::vec3& feet, float facingYawDeg);

struct CharacterRig {
    // Project-relative assets.
    static constexpr const char* kBody = "assets/Characters/Quantum/Models/European/Quantum_Body_Full.fbx";
    static constexpr const char* kHelpers = "assets/Characters/Quantum/Rig/Quantum_Body.helpers.json";
    static constexpr const char* kManifest = "animations/library.manifest.json";
    static constexpr const char* kGraph = "animations/graphs/quantum_unarmed.graph.json";

    Anim::Skeleton Skel;
    Anim::AnimGraphDef Graph;
    Anim::LibraryClipProvider Clips;
    Anim::HelperBoneSolver Helpers;
    Anim::LocomotionGaits Gaits;
    int FootBone[2] = {-1, -1}, BallBone[2] = {-1, -1};
    float AnkleRest[2] = {0.0f, 0.0f}, BallRest[2] = {0.0f, 0.0f}; // heights over the ground at bind
    std::vector<std::string> Problems; // helper bones that didn't bind, clips the graph names that aren't there

    // Loads the skeleton (from the body model), the graph, the library and the helper rules. False (with `why`) when an
    // asset is missing or doesn't bind; nothing is half loaded then.
    bool Load(AssetLibrary& assets, std::string* why = nullptr);
    bool Loaded() const { return m_Loaded; }
    // Whether `model` is skinned on this rig's skeleton: a variant body (Old, Afro, Young) that plays the same clips. Its
    // bones are found by name (the same parents, the same bind within a centimetre; extra bones of its own stay at bind,
    // a leaf it lacks is skipped). `map` gets the model's node for each rig bone, or is cleared when the model is the
    // rig's own bones in the rig's order. `why` says what differs.
    bool Fits(const Model& model, std::vector<int>* map = nullptr, std::string* why = nullptr) const;
    // A clip's library id ("-" for none).
    std::string IdOf(const Anim::ClipSource* c) const;

private:
    bool m_Loaded = false;
};

class CharacterBody {
public:
    // The capsule this frame and what the driver asks of the body.
    struct Frame {
        float Dt = 1.0f / 60.0f;
        Anim::AnimParams Params;
        glm::vec3 Feet{0.0f};     // the capsule's feet
        float FacingYaw = 0.0f;   // degrees, the camera's convention
        glm::vec3 Velocity{0.0f}; // the capsule's
        bool Grounded = true;
        bool FootIK = true;       // foot grounding and locks (off: the clips' feet as played)
        bool Helpers = true;      // helper bones (twists, correctives)
    };
    // What an authored clip asks of the capsule next frame: move at Velocity (world, horizontal) and turn at YawRate
    // (degrees/s, + right) instead of steering. Inactive while the loops play (the driver's speeds move the body).
    struct ClipMotion {
        bool Active = false;
        glm::vec3 Velocity{0.0f};
        float YawRate = 0.0f;
        bool Transition = false; // a transition clip (a start, stop or pivot), not a turning loop
        float ClipTime = 0.0f;   // its time (s)
        const Anim::ClipSource* Clip = nullptr;
    };

    // Instantiates `modelPath` (project-relative; empty: the rig's own body) in `world` at `feet` and binds the rig's
    // graph to it. False (nothing spawned) when the model doesn't load or isn't on the rig's skeleton.
    bool Spawn(World& world, AssetLibrary& assets, const CharacterRig& rig, const std::string& modelPath, const glm::vec3& feet,
               float facingYaw, const std::string& name, std::string* why = nullptr);
    // Removes the body's entity (when the world still has it) and forgets everything.
    void Despawn(World& world);
    // Forgets the body without touching the world (Play's snapshot restore already removed its entity).
    void Forget();
    bool Active() const { return m_Character != nullptr; }
    entt::entity Entity() const { return m_Entity; }

    // One frame. `ground` may be null (no grounding: the feet as animated).
    ClipMotion Update(World& world, const Anim::IK::GroundQuery* ground, const Frame& f);
    // A teleport: the feet start over where they are (no locks dragged across), the meters skip the jump.
    void Teleported();

    // Footsteps: every footstep event the graph fires, with the foot (0 left, 1 right) and where it is in the world.
    std::function<void(int foot, const glm::vec3& world)> OnFootstep;
    int FootstepCount = 0;

    // Plant slide (cm/s), as PlayerBody's: [0] flat ground (under 4 degrees), [1] slopes (over 8).
    struct SlideMeter {
        double Sum = 0.0;
        int Frames = 0;
        float Max = 0.0f;
        void Add(float v) { Sum += v; ++Frames; Max = v > Max ? v : Max; }
        float Mean() const { return Frames ? (float)(Sum / Frames) : 0.0f; }
    };
    SlideMeter Slide[2], RawSlide[2];
    void ResetMeters();
    // This frame's slide of a foot (as drawn), cm/s; -1 when the foot wasn't planted this frame and the last.
    float LastSlide(int foot) const { return m_Measured[foot] ? m_LastSlide[foot] : -1.0f; }
    float LastRawSlide(int foot) const { return m_Measured[foot] ? m_LastRawSlide[foot] : -1.0f; } // as animated
    bool FootLocked(int foot) const;
    float GroundSlopeDeg() const { return m_GroundSlopeDeg; }

    // Read-only views.
    Anim::AnimCharacter* Character() { return m_Character.get(); }
    const Anim::AnimCharacter* Character() const { return m_Character.get(); }
    const CharacterRig* Rig() const { return m_Rig; }
    std::string StateName(int layer = 0) const;
    std::string LeadClipName(int layer = 0) const;
    const Anim::AnimParams& LastParams() const { return m_LastParams; }

private:
    const CharacterRig* m_Rig = nullptr;
    std::shared_ptr<Model> m_Model;
    std::vector<int> m_Map;        // a variant body: its node for each rig bone (empty: the same order)
    Anim::Pose m_ModelPose;        // its pose, its own bones at bind
    entt::entity m_Entity = entt::null;
    std::unique_ptr<Anim::AnimCharacter> m_Character;
    std::vector<int> m_Steps;
    std::vector<glm::mat4> m_Scratch;
    Anim::AnimParams m_LastParams;
    glm::vec3 m_PrevFeet{0.0f};
    bool m_HavePrev = false;
    glm::vec3 m_LastFoot[2]{}, m_LastRaw[2]{}, m_LastAnkle[2]{}, m_LastBall[2]{};
    bool m_HaveLast = false;
    bool m_Measured[2] = {false, false};
    bool m_OnBall[2] = {false, false};
    bool m_WasContact[2] = {false, false};
    float m_LastSlide[2] = {0.0f, 0.0f}, m_LastRawSlide[2] = {0.0f, 0.0f};
    float m_GroundSlopeDeg = 0.0f;
};
