#pragma once
// A scripted test NPC: what it does (the driver), how its capsule moves (the mover), and the parameters its body reads.
// The body is the player's: the same rig, graph, clips and parameter set (CharacterBody.h), so an NPC walks, jogs, runs,
// starts, stops, pivots and turns in place exactly as the player does; only the input differs.
//
// ScriptedNpcDriver follows a route of waypoints. Each leg has its gait (walk, jog or run: never faster), each point a
// wait (0 = a corner taken at speed, < 0 = stay for good) and what to face while waiting (a yaw, or another NPC: a
// conversation partner). Along a leg it steers for a point a little ahead on the leg's line (pure pursuit), so it holds
// the line and rounds a corner without cutting it. Into a corner sharp enough for the graph's pivot (75 degrees and up
// at a jog or run, 135 at a walk) it asks for the next leg's heading at the pivot clip's own lead distance, so the clip's
// curve lands on the next leg. A stopping point is let go of at the stop clip's distance for the speed (distance
// matching); the mover then stretches the stop's root motion (within 25%) so the capsule settles on the point.
// While it waits it faces its target (the graph's turn in place past 50 degrees, a slow turn on the spot under it) and,
// with idle variety on, plays a fidget now and then, never the same one twice running. A conversation pair takes turns:
// the speaker a talk clip, the other the listen clip, swapping when the line ends (NpcSystem runs the turns). Held up by
// another character it stands a moment, then steps round (to the right of its line) for a few metres.
//
// NpcMover is Player::Update without the input and the camera: the move eases toward the gait's measured speed
// (PlayerApproachVelocity), the facing turns toward the move (StepFacingYaw), an authored clip's root motion takes
// over while it plays, and the capsule sweeps through the physics world (PhysicsWorld::MoveNpcCharacter). Without a
// capsule (tests) it moves on the flat plane it stands on.
//
// The driver writes AnimParams only (WriteParams), from the mover's state, as PlayerBody does from the player's.
#include "Animation/AnimParams.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace Anim {
struct LocomotionGaits;
class ClipSource;
} // namespace Anim

namespace Npc {

enum class Gait : int { Still = 0, Walk = 1, Jog = 2, Run = 3 };
const char* GaitName(Gait g);
bool ParseGait(const std::string& s, Gait& out);

struct Waypoint {
    glm::vec3 At{0.0f};
    Gait LegGait = Gait::Walk; // the leg that arrives here
    float Wait = 0.0f;         // s standing here: 0 = pass through, < 0 = for good
    bool Face = false;         // while waiting, face FaceYaw (degrees, the camera's yaw convention)
    float FaceYaw = 0.0f;
};

// What the driver acts on, from the game.
struct Script {
    std::string Name;
    std::string Body;                 // project-relative model; empty = the rig's own (European)
    glm::vec3 Start{0.0f};
    float StartYaw = 0.0f;
    std::vector<Waypoint> Route;
    bool Loop = true;                 // back to the first waypoint after the last
    bool IdleVariety = false;         // fidgets while waiting
    std::string TalkWith;             // a conversation partner (another NPC's name)
    bool TalksFirst = false;
    Anim::AnimStance Stance = Anim::AnimStance::Relaxed;
    bool HasAimTarget = false;        // aim stance: the point it aims at (wired as data; no weapons on NPCs yet)
    glm::vec3 AimTarget{0.0f};
    std::uint32_t Seed = 1;           // its own random picks
};

// The clips' measures the driver plans with (from the rig: NpcSystem; synthetic in tests).
struct MotionData {
    float Speed[4] = {0.0f, 1.2f, 3.0f, 4.5f};        // m/s forward per gait (the gaits' measured speeds)
    float StopDistance[4] = {0.0f, 0.6f, 1.2f, 1.8f}; // m a stop from that gait's speed carries the body on
    float PivotLead[4] = {0.0f, 0.0f, 1.0f, 1.5f};    // m before a corner its pivot clip starts (0: no pivot that gait)
    float PivotMinAngle[4] = {0.0f, 135.0f, 75.0f, 75.0f}; // degrees of corner the graph pivots at
};

struct Act {
    int Id = 0;
    float Length = 0.0f; // s the clip plays
    std::string Name;    // its state's
};

// The driver's view of the body and capsule this frame.
struct Sense {
    glm::vec3 Feet{0.0f};
    float FacingYaw = 0.0f;
    glm::vec3 Velocity{0.0f};
    bool Grounded = true;
    bool InTransitionClip = false; // a start, stop or pivot playing
    bool Blocked = false;          // the last move ran into another character
};

// What it asks for this frame.
struct Intent {
    glm::vec3 WishDir{0.0f}; // world, horizontal, unit (zero: stand)
    Gait WishGait = Gait::Still;
    bool Face = false;       // standing: turn to FaceYaw
    float FaceYaw = 0.0f;
    bool Arriving = false;   // stopping on ArriveAt (the mover stretches the stop's root motion to land there)
    glm::vec3 ArriveAt{0.0f};
    int Act = 0;
};

// The capsule's state, moved by NpcMover.
struct MoverState {
    glm::vec3 Feet{0.0f};
    glm::vec3 Velocity{0.0f};
    float FacingYaw = 0.0f;
    bool Grounded = true;
    float AirTime = 0.0f;       // s the capsule has been off the ground
    float WishSpeed = 0.0f;     // m/s asked for this frame
    float WishDirection = 0.0f; // its heading relative to the facing (+ right)
    float FacingError = 0.0f;   // degrees still to turn to face where it should, standing (+ right)
    bool Blocked = false;       // the move ran into another character
};

// The authored clip moving the body this frame (CharacterBody::ClipMotion's, without the dependency).
struct ClipDrive {
    bool Active = false;
    glm::vec3 Velocity{0.0f};
    float YawRate = 0.0f;
    bool Transition = false;
    const Anim::ClipSource* Clip = nullptr;
    float ClipTime = 0.0f;
};

class ScriptedNpcDriver {
public:
    enum class Phase { Moving, Stopping, Waiting, Done };

    void Begin(const Script& s, const MotionData& m, const std::vector<Act>& idleActs);
    // One frame: where it means to go and what it does there.
    const Intent& Update(const Sense& s, float dt);
    // The parameters the body reads, from the mover's state this frame (as PlayerBody fills them from the player's).
    // A hit raised by Hit() goes out once, here.
    Anim::AnimParams WriteParams(const MoverState& m, const Anim::LocomotionGaits* gaits);

    // A conversation's turn (NpcSystem): play `act` for `seconds` (0 = stand and listen to nothing).
    void SetTalk(int act, float seconds);
    // A shot: the hit came from world direction `fromDir` (horizontal); raised as the hit event next WriteParams.
    void Hit(const glm::vec3& fromDir, float facingYaw);
    // A capsule bump from world direction `fromDir`: plays `act` (a bump react) for `seconds` if it isn't already.
    void Bump(int act, float seconds);
    // Faces another NPC while waiting (its feet, live): the conversation partner.
    void FaceToward(const glm::vec3& at) { m_FaceAt = at; m_HaveFaceAt = true; }

    Phase CurrentPhase() const { return m_Phase; }
    bool WaitingAtPoint() const { return m_Phase == Phase::Waiting; }
    int Target() const { return m_Target; }
    const Script& Data() const { return m_Script; }
    float WaitTime() const { return m_WaitTime; }
    // Every idle fidget picked so far (act ids, in order), and each arrival's error (m) at a stopping point.
    const std::vector<int>& IdlePicks() const { return m_IdlePicks; }
    struct Arrival {
        int Waypoint = 0;
        float Error = 0.0f;
        Gait LegGait = Gait::Walk;
    };
    const std::vector<Arrival>& Arrivals() const { return m_Arrivals; }
    int CurrentAct() const { return m_Intent.Act; }
    bool Talking() const { return m_TalkLeft > 0.0f; }

    // Picks the next fidget: never the one before; uniform over the rest (deterministic for a seed). Public for tests.
    static int PickIdle(const std::vector<Act>& acts, int last, std::uint32_t& rng);

private:
    void StartLeg(const glm::vec3& from, int target, bool pivot);
    float Rand01();

    Script m_Script;
    MotionData m_Motion;
    std::vector<Act> m_IdleActs;
    Phase m_Phase = Phase::Done;
    int m_Target = 0;          // the waypoint being walked to (or waited at)
    glm::vec3 m_LegFrom{0.0f}; // where the leg started
    bool m_Pivoting = false;   // into the next leg through a pivot clip: the leg's heading held until it has played
    float m_PivotTime = 0.0f;
    float m_WaitTime = 0.0f;   // s waited at the point
    float m_StopTime = 0.0f;   // s since letting go
    // Idle variety.
    float m_IdleTimer = 0.0f;  // s until the next fidget (or until the current one ends)
    int m_IdleAct = 0, m_LastIdle = 0;
    std::uint32_t m_Rng = 1;
    std::vector<int> m_IdlePicks;
    // Conversation and bumps.
    int m_TalkAct = 0;
    float m_TalkLeft = 0.0f;
    int m_BumpAct = 0;
    float m_BumpLeft = 0.0f;
    glm::vec3 m_FaceAt{0.0f};
    bool m_HaveFaceAt = false;
    // A hit waiting to be raised.
    bool m_HitPending = false;
    float m_HitDirection = 0.0f;
    // Blocked by another character: wait it out, then step round it.
    float m_BlockedFor = 0.0f, m_HoldFor = 0.0f, m_SinceHold = 10.0f, m_DetourFor = 0.0f;
    float m_DetourSide = 1.0f; // 1: round to the right of the line, -1: the left (flipped when one side is blocked too)
    std::vector<Arrival> m_Arrivals;
    Intent m_Intent;
    int m_Depth = 0;
};

class NpcMover {
public:
    // Player's defaults: the time constants of the move's ease (s) and the facing's turn toward it.
    float GroundAccelTime = 0.15f, GroundDecelTime = 0.25f;
    float FacingTurnTime = 0.12f, FacingTurnRate = 540.0f;
    // Standing: what's left of a turn under the graph's turn in place (50 degrees), taken on the spot this fast.
    float StandTurnRate = 45.0f;
    float Gravity = -18.0f;
    float AirGrace = 0.15f; // s off the ground still counted as on it (put down, a step's edge): no landing played
    int Capsule = -1; // PhysicsWorld::CharacterId; -1: no physics (the flat plane at the feet's height)

    MoverState State;
    // Stop distance matching: the most the stop's root motion is stretched or shrunk to land on the point.
    float ArriveStretch = 0.25f;

    void Place(const glm::vec3& feet, float yaw);
    void Step(const Intent& in, const ClipDrive& clip, const Anim::LocomotionGaits* gaits, const MotionData& motion, float dt);
};

} // namespace Npc
