#pragma once
// Play's scripted test NPCs: every "Scripted NPCs" component in the scene names an NPC file (project/npcs/*.npcs.json);
// each NPC in it is spawned when Play starts, on the player's rig (CharacterBody.h: the same skeleton, graph, clips and
// parameters), with its own capsule in the physics world (PhysicsWorld::CreateNpcCharacter), driven by its script
// (ScriptedNpcDriver.h).
//
// Per frame, for each NPC: the driver picks what it wants (the route, a wait, a fidget, a conversation's line) -> the
// mover moves its capsule (the gait's measured speed, or an authored clip's root motion) -> the driver writes the
// AnimParams from the capsule's state -> the body runs the graph, foot grounding and locks, helper bones, and hands back
// the root motion of the clip it plays for the next frame. Around that:
//   conversations  a pair named for each other (talkWith) take turns once both stand at their spots: one plays a talk
//                  clip, the other the listen clip, facing each other; when the line ends the other speaks
//   shots          a shot of the player's gun that struck an NPC's capsule (Shoot) raises the hit: the graph's hit react
//                  layer plays the react for the side it came from, additive on the upper body over whatever the legs do
//   bumps          the player's capsule walking into a standing NPC's plays a bump react: the MCC clip whose own travel
//                  is nearest the push, the capsule carried by the travel its planted feet measure (the library holds
//                  the clips' root still, and these have no root curve)
//
// The act states (fidgets, talk, listen, bumps) are the locomotion layer's states named Fidget*, Talk*, Listen*, Bump*;
// each is entered on the "act" parameter's number, read here from the graph's transitions.
//
// The NPC file:
// { "npcs": [ { "name": "Patrol", "body": "assets/Characters/Quantum/Models/Old/Quantum_Old_Body_Full.fbx",
//               "start": [0, 0, 0], "yaw": 0, "loop": true, "idleVariety": false, "stance": "relaxed",
//               "talkWith": "", "talksFirst": false, "aimAt": [x, y, z], "seed": 3,
//               "route": [ { "at": [6, 0, 0], "gait": "walk", "wait": 2, "face": 90 }, ... ] } ] }
// Positions are relative to the component's object (its yaw turns them and the yaws); "body" empty = the rig's own;
// "wait" 0 = a corner taken at speed, < 0 = stay for good; "face" (degrees) what to face while waiting.
#include "CharacterBody.h"
#include "Npc/ScriptedNpcDriver.h"
#include "PhysicsWorld.h"

#include <glm/glm.hpp>

#include <memory>
#include <string>
#include <vector>

class AssetLibrary;
class Player;
class World;

namespace Npc {

// Reads an NPC file's text into scripts, placed by `place` (the component's world transform) turned `placeYaw` degrees.
// False (with `why`) when it isn't one; NPCs with a bad field are skipped and listed in `problems`.
bool ParseNpcFile(const std::string& json, const glm::mat4& place, float placeYaw, std::vector<Script>& out, std::string* why = nullptr,
                  std::vector<std::string>* problems = nullptr);

// A bump react: its act, and the travel its planted feet measure (model space: x right, y forward, m/s), sampled at 30 Hz.
struct BumpAct {
    Act A;
    std::vector<glm::vec2> Travel;
    glm::vec2 Mean{0.0f}; // its overall travel direction (unit), x right, y forward
    float Distance = 0.0f; // m over the clip
    glm::vec2 At(float t) const;
};

// What the graph's act states are, by kind.
struct ActSet {
    std::vector<Act> Fidgets, Talks;
    Act Listen;
    std::vector<BumpAct> Bumps;
    // Reads the act states of the graph's locomotion layer (the act number from the transitions into them, the length
    // from their clips); bumps measured from their clips' planted feet when `measure`.
    void FromGraph(const CharacterRig& rig, bool measure);
    const BumpAct* PickBump(float pushFromDeg) const; // the push's heading relative to the facing, degrees (0 = from the front)
};

// The travel an in-place clip's planted feet measure: a planted foot slides back under the body as it moves, so the
// body's velocity is against the planted feet's (model space: x right, y forward), every 1/30 s.
std::vector<glm::vec2> MeasureFootTravel(const Anim::ClipSource& clip, const Anim::Skeleton& skel, const int footBones[2], const int ballBones[2]);

class NpcSystem {
public:
    struct Agent {
        Script S;
        ScriptedNpcDriver Driver;
        NpcMover Mover;
        CharacterBody Body;
        CharacterBody::ClipMotion Clip; // what the body's clip asks of the capsule next frame
        PhysicsWorld::CharacterId Capsule = PhysicsWorld::kNoCharacter;
        bool Crowd = false;             // spawned by SpawnCrowd (perf runs)
        int Partner = -1;               // its conversation partner's index
        int LastTalk = 0;
        float BumpCooldown = 0.0f;
        int Hits = 0;
        std::string LastHitState;       // the hit react the last shot played
        float LastHitDirection = 0.0f;
    };

    // Spawns the NPCs of every Scripted NPCs component in `world`. False (with `why`, nothing spawned) without the rig's
    // assets (CI) or without any NPC to spawn.
    bool Start(World& world, AssetLibrary& assets, std::string* why = nullptr);
    // Forgets every NPC (Play's snapshot restore has removed their entities; the physics world went with Play).
    void Stop();
    bool Active() const { return m_Active; }
    // Despawns every NPC now (their entities and capsules), keeping the rig.
    void Clear(World& world);

    // One frame. `player` (may be null) bumps into them.
    void Update(World& world, const Player* player, float dt);

    // A shot from `from` that struck at `impact`: the NPC whose capsule it struck (index) reacts; -1 when none.
    int Shoot(const glm::vec3& from, const glm::vec3& impact);

    // Spawns `count` more NPCs on patrol loops (walk / jog / run), a grid of cells `spacing` apart from `corner`, for the
    // perf runs. How many spawned.
    int SpawnCrowd(World& world, AssetLibrary& assets, int count, const glm::vec3& corner, float spacing = 6.0f);
    // Removes the crowd SpawnCrowd made.
    void ClearCrowd(World& world);

    const std::vector<std::unique_ptr<Agent>>& Agents() const { return m_Agents; }
    Agent* Find(const std::string& name);
    const CharacterRig* Rig() const { return m_Rig.get(); }
    const ActSet& Acts() const { return m_Acts; }
    const MotionData& Motion() const { return m_Motion; }

    // The last Update's CPU time (ms) and NPC count, for the perf table.
    double LastUpdateMs = 0.0;
    int LastUpdateCount = 0;
    bool FootIK = true, Helpers = true;

private:
    bool LoadRig(AssetLibrary& assets, std::string* why);
    Agent* SpawnOne(World& world, AssetLibrary& assets, const Script& s, std::string* why);
    void PairUp();
    void Converse(float dt);
    void Bumps(const Player* player, float dt);
    void StepAgent(World& world, Agent& a, float dt);

    std::unique_ptr<CharacterRig> m_Rig; // loaded once: the clips hold its skeleton
    ActSet m_Acts;
    MotionData m_Motion;
    CharacterGround m_Ground;
    std::vector<std::unique_ptr<Agent>> m_Agents;
    struct Talk {
        int A = -1, B = -1;
        int Speaker = -1;
        float Gap = 0.0f; // s between lines
        std::uint32_t Rng = 7;
    };
    std::vector<Talk> m_Talks;
    bool m_Active = false;
    std::uint64_t m_SceneLoads = 0;
};

} // namespace Npc
