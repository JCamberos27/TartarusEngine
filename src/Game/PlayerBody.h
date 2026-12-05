#pragma once
// The Play-mode player's body: Quantum, posed every frame by the animation runtime (AnimCharacter) from what the player
// does, standing at the capsule's feet facing Player::FacingYaw.
//
// Per frame, after Player::Update:
//   the player's move -> AnimParams (speed and the input as gait coordinates from the clips' measured speeds) ->
//   the locomotion graph (project/animations/graphs/quantum_unarmed.graph.json) -> foot grounding on the ground under
//   it (the terrain grid, else a physics ray) with foot locks in contact windows -> helper bones -> the skinned body.
// While an authored clip with root motion plays (a start, stop, pivot or turn in place) the body hands the player that
// clip's motion for the next frame (Player::BodyMotion), so the capsule goes where the clip goes; the loops move by the
// player's own speed, the gaits' measured ones (Player::Gaits).
//
// The camera never reads a bone (Player's pivot is the capsule's). First person hides the chest, arms, hands, head and
// hair from the camera (spine_04's subtree) and keeps them in the shadows; the legs and hips stay in view.
//
// Without the body's assets (CI) Start fails quietly and the player stays the bodiless walker.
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
class Player;
class World;

class PlayerBody {
public:
    // Project-relative assets.
    static constexpr const char* kBody = "assets/Characters/Quantum/Models/European/Quantum_Body_Full.fbx";
    static constexpr const char* kHelpers = "assets/Characters/Quantum/Rig/Quantum_Body.helpers.json";
    static constexpr const char* kManifest = "animations/library.manifest.json";
    static constexpr const char* kGraph = "animations/graphs/quantum_unarmed.graph.json";

    // Loads the body, the clip library and the graph, spawns the body in `world` and hands the player its gaits. False
    // (nothing changed) when an asset is missing or doesn't bind; `why` says which.
    bool Start(World& world, AssetLibrary& assets, Player& player, std::string* why = nullptr);
    // Forgets the body (Play's snapshot restore removes its entity) and gives the player back its own speeds.
    void Stop(Player& player);
    void Update(World& world, Player& player, float dt);
    bool Active() const { return m_Active; }

    // The debug panel (F7 in Play): state per layer, blend weights, clip vs capsule speed, foot contacts and locks, the
    // slide meters.
    bool DebugOpen = false;
    void DrawDebugPanel();

    // First person: how far (m) the body stands behind the eye, so looking down shows the legs (not the inside of the
    // waist); and how much more by the time the view looks (nearly) straight down.
    float FirstPersonSetBack = 0.2f;
    float FirstPersonLookDownSetBack = 0.2f;

    // Footsteps: every footstep event the graph fires, with the foot (0 left, 1 right) and where it is in the world.
    std::function<void(int foot, const glm::vec3& world)> OnFootstep;
    bool LogFootsteps = false;
    int FootstepCount = 0;

    // Plant slide, cm/s, over frames a foot is in its clip's contact window on the ground, at the point bearing its
    // weight (the lower of ankle and ball over their rest heights): the body as drawn (foot locks and IK on) and the
    // animation as played (before IK). Flat: ground under 4 degrees; slope: over 8.
    struct SlideMeter {
        double Sum = 0.0;
        int Frames = 0;
        float Max = 0.0f;
        void Add(float v) { Sum += v; ++Frames; Max = v > Max ? v : Max; }
        float Mean() const { return Frames ? (float)(Sum / Frames) : 0.0f; }
    };
    SlideMeter Slide[2], RawSlide[2]; // [0] flat, [1] slope
    void ResetMeters();
    // This frame's slide of a foot (as drawn), cm/s, at the point bearing its weight (the lower of ankle and ball); -1
    // when the foot wasn't planted this frame and the last. The ankle's and the ball's own, the same way.
    float LastSlide(int foot) const { return m_Measured[foot] ? m_LastSlide[foot] : -1.0f; }
    float LastAnkleSlide(int foot) const { return m_Measured[foot] ? m_LastAnkleSlide[foot] : -1.0f; }
    float LastBallSlide(int foot) const { return m_Measured[foot] ? m_LastBallSlide[foot] : -1.0f; }

    // Read-only views for tests and the harness.
    const Anim::AnimCharacter* Character() const { return m_Character.get(); }
    const Anim::LocomotionGaits& Gaits() const { return m_Gaits; }
    const Anim::LibraryClipProvider& Clips() const { return m_Clips; }
    std::string LeadClipName() const;
    std::string StateName() const;
    entt::entity Entity() const { return m_Entity; }
    // The in-place loops' travel measured from their feet, against the direction their blend-space sample says.
    struct TravelCheck {
        std::string Clip;
        float Labelled = 0.0f, Measured = 0.0f, Speed = 0.0f;
        bool Ok = true;
    };
    const std::vector<TravelCheck>& TravelChecks() const { return m_Travel; }

private:
    std::string IdOf(const Anim::ClipSource* c) const;

    bool m_Active = false;
    std::shared_ptr<Model> m_Body;
    entt::entity m_Entity = entt::null;
    Anim::Skeleton m_Skel;
    Anim::AnimGraphDef m_Graph;
    Anim::LibraryClipProvider m_Clips;
    Anim::HelperBoneSolver m_Helpers;
    Anim::LocomotionGaits m_Gaits;
    std::unique_ptr<Anim::AnimCharacter> m_Character;
    std::vector<TravelCheck> m_Travel;
    bool m_HidingUpper = false;
    float m_AirTime = 0.0f;
    bool m_Jumping = false; // from a jump's take-off until the feet are down
    float m_SetBack = 0.0f; // m the body stands behind the eye now (eased; 0 in third person)
    struct PendingStep {
        int Foot = 0;
    };
    std::vector<PendingStep> m_Steps;
    int m_FootBone[2] = {-1, -1}, m_BallBone[2] = {-1, -1};
    glm::vec3 m_LastFoot[2]{}, m_LastRaw[2]{};
    bool m_HaveLast = false;
    bool m_Measured[2] = {false, false};
    glm::vec3 m_LastCapsule{0.0f};
    glm::vec3 m_PrevCapsule{0.0f};
    bool m_HaveCapsule = false;
    glm::vec3 m_LastAnkle[2]{}, m_LastBall[2]{};
    float m_LastAnkleSlide[2] = {0.0f, 0.0f}, m_LastBallSlide[2] = {0.0f, 0.0f};
    float m_AnkleRest[2] = {0.0f, 0.0f}, m_BallRest[2] = {0.0f, 0.0f};
    bool m_OnBall[2] = {false, false}; // the drawn foot's weight is on its ball (the heel is up)
    bool m_WasContact[2] = {false, false};
    float m_GroundSlopeDeg = 0.0f;
    float m_LastSlide[2] = {0.0f, 0.0f}, m_LastRawSlide[2] = {0.0f, 0.0f};
    Anim::AnimParams m_LastParams;
    float m_CapsuleSpeed = 0.0f, m_ClipSpeed = 0.0f;
    bool m_RootMotion = false;
    std::vector<glm::mat4> m_Scratch;
    Anim::Pose m_RawPose;
};
