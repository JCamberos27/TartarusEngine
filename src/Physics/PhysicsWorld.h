#pragma once
#include <cstdint>
#include <string>
#include <vector>

// PhysX 5 simulation world — created when Play mode starts, destroyed when it ends (#185).
//
// PR 1 stood up an empty PxScene. PR 2 populated it with a static actor per ColliderComponent
// and added Raycast() scene queries. PR 3 added the kinematic capsule (moved by CharacterMover) the
// Play-mode Player sweeps through it. PR 4 added dynamic bodies (RigidbodyComponent -> PxRigidDynamic, with
// pose write-back). PR 5 adds trigger dispatch: a collider with Is Trigger set reports
// enter/stay/exit for anything overlapping it (Step() collects them from PhysX's onTrigger
// plus a capsule overlap for the Player). Edit mode is
// still untouched; Play -> Stop restores the authored scene from its JSON snapshot as always.
//
// This header deliberately pulls in NO PhysX headers. Every PhysX type lives behind the pimpl
// (PhysicsInternal.h and the Physics*.cpp files that include it) so the SDK's include surface (and its /MD,
// exception, and alignment requirements) stays confined to those translation units. All PhysX-touching code is
// host-only (TartarusEngine.exe), never the reloadable TartarusEditor DLL.

class World;
struct RaycastHit;   // PhysicsTypes.h
struct QueryFilter;  // PhysicsTypes.h (#170)

namespace PhysicsWorld {

// Stand up PxFoundation / PxPhysics / one PxScene / a CPU dispatcher / a shared material, then
// build a static actor for every collider in `world`. Idempotent: a second Create() without an
// intervening Destroy() is a no-op. Called from EditorLayer::OnEnterPlayMode.
void Create(const World& world);

// Tear down the Play session's scene, actors and character. Idempotent — safe to call
// when nothing is active, which is why the exit-while-playing path (AppSession::Finish) can call it
// unconditionally via OnExitPlayMode. Called from EditorLayer::OnExitPlayMode. PxPhysics, the
// dispatcher, materials and cooked meshes stay up for the next Play (#167).
void Destroy();

// Releases everything, including what Destroy() keeps for the next Play. Call once at exit.
void Shutdown();

// True between a successful Create() and the next Destroy().
bool IsActive();

// Re-applies the project's physics settings that Create() snapshots (gravity, the layer collision matrix) to the
// running world: wakes sleeping bodies on a gravity change, re-filters existing pairs on a matrix change. Returns
// true when something changed; false when nothing is active or nothing differs. The rest of the physics settings
// are read live where they're used.
bool ApplySettings();

// A .physicmaterial file (absolute path) changed: every active collider in the running world that uses it gets the
// material as the file now reads. Returns how many colliders changed; 0 when nothing is active.
int RefreshPhysicMaterial(const World& world, const std::string& absPath);

// Advance the simulation by `dt` game seconds (already time-scaled, see Core/Time.h),
// accumulated into fixed Time::FixedDeltaTime() sub-steps (at most 4 per call, so a long hitch
// doesn't spiral). Before stepping, kinematic bodies are pushed from `world`'s
// TransformComponents; after, dynamic bodies' simulated poses are written back into them.
void Step(float dt, World& world);

// Closest hit of the ray `origin` + t*`dir` (dir need not be normalised) within `maxDistance`.
// Returns true and fills `outHit` on a hit; false (with `outHit` left at defaults) on a miss
// or when no world is active.
bool Raycast(const float origin[3], const float dir[3], float maxDistance, RaycastHit& outHit);

// --- Player character (#185 PR 3) ---------------------------------------------------
// One kinematic capsule for the Play-mode Player. The Player owns its dimensions and spawn,
// so the capsule is created lazily on the first CreateCharacter() call and released with
// the world. All positions are FOOT positions (the bottom of the capsule), world space.

// Bit flags returned by MoveCharacter — which side(s) the capsule touched something this move.
enum CharacterCollision { CC_SIDES = 1, CC_UP = 2, CC_DOWN = 4 };

bool HasCharacter();

// radius + cylinderHalfHeight define the capsule (total height = 2*(radius+cylinderHalfHeight));
// footPos places its bottom. No-op if a character already exists or no world is active.
void CreateCharacter(float radius, float cylinderHalfHeight, const float footPos[3]);

// Teleport (no sweep) — used for the spawn drop and the void-fall reset.
void SetCharacterFootPosition(const float footPos[3]);
void GetCharacterFootPosition(float outFootPos[3]);

// The Player capsule in world space while playing, for the collider overlay (the Player isn't
// an ECS entity with a ColliderComponent, so nothing else draws it). Foot position, capsule
// radius, and the half-height of the cylindrical section. False when there's no character.
bool GetCharacterCapsule(float outFootPos[3], float* outRadius, float* outCylHalfHeight);

// Sweep-move the capsule by `disp` (world units, already scaled by dt at the call site).
// Returns a mask of CharacterCollision bits; 0 when there is no character or world.
// `snapToGround`: walking, so the feet follow the floor down a step or a slope.
unsigned MoveCharacter(const float disp[3], float dt, bool snapToGround = false);
// The last MoveCharacter's velocity less the part of it
// into anything hit, whether it ended on the floor, and how far a step up or down moved the feet (the eye eases over it).
// False when there is no character.
bool LastMoverResult(float outVelocity[3], bool* outGrounded, float* outStepDelta);
// The Player's doorway assist (FirstPersonControllerComponent): 0..1 of the radius, and the widest
// angle off head on it helps at. Kept until changed.
void SetCharacterDoorwayAssist(float strength, float maxAngleDeg);

// Change the capsule's cylinder half-height (crouching), keeping the feet where they are.
// False when there is no character.
bool ResizeCharacter(float cylinderHalfHeight);
// Whether the capsule, at that cylinder half-height and the current foot position, is clear of
// solid geometry (triggers and the character itself ignored): standing up from a crouch.
bool CharacterFitsAt(float cylinderHalfHeight);

// How many character capsules (the Player's, the NPCs') a box at `centre` (half extents, rotation x,y,z,w) overlaps:
// a closing door's leaf about to swing into somebody.
int BoxOverlapsCharacters(const float centre[3], const float halfExtents[3], const float rotation[4]);

// --- NPC characters --------------------------------------------------------------------
// More kinematic capsules beside the Player's, one per NPC, moved by the same CharacterMover (collide and slide, steps,
// slopes) on the Player's collision layer: they block each other and the Player both ways, and never count as ground
// or a step. Each answers scene queries as its `entity` (a shot that hits one reports it; QueryFilter::HitCharacters
// = 0 leaves them out). They don't ride platforms or set off triggers. All positions are FOOT positions (the capsule's
// bottom), world space. Ids are generational: a destroyed one's slot is reused under a new id, so a stale id finds
// nothing. Everything is released with the world.
using CharacterId = int;
constexpr CharacterId kNoCharacter = -1;
CharacterId CreateNpcCharacter(unsigned entity, float radius, float cylinderHalfHeight, const float footPos[3]);
void DestroyNpcCharacter(CharacterId id);
// As MoveCharacter, for an NPC's capsule. 0 for a stale id, a non-positive dt or a non-finite move (the feet stay).
unsigned MoveNpcCharacter(CharacterId id, const float disp[3], float dt, bool snapToGround);
// As LastMoverResult: the last move's velocity less what ran into something, and whether it ended on the floor.
bool NpcMoverResult(CharacterId id, float outVelocity[3], bool* outGrounded);
void SetNpcFootPosition(CharacterId id, const float footPos[3]); // a teleport (no sweep)
bool GetNpcCapsule(CharacterId id, float outFootPos[3], float* outRadius, float* outCylHalfHeight);
int NpcCharacterCount();
// The NPC capsule owned by `entity`, or kNoCharacter.
CharacterId NpcCharacterOf(unsigned entity);

// --- Triggers (#185 PR 5) --------------------------------------------------------------
// True while something is inside the given trigger entity's volume — for the editor gizmo.
bool IsTriggerOccupied(unsigned triggerEntity);

// --- Forces (#185 PR 7) ----------------------------------------------------------------
// An impulse to every dynamic body within `radius` of `center`, scaled by distance (Play's G key).
void AddExplosionForce(const float center[3], float radius, float strength, float upwardBias);

// --- Shape queries (#170) ------------------------------------------------------------
// Layer-masked / trigger-aware (QueryFilter). Rotations are quaternions xyzw, null = identity.
bool RaycastFiltered(const float origin[3], const float dir[3], float maxDistance, const QueryFilter& f,
                     RaycastHit& outHit);
int  RaycastAll(const float origin[3], const float dir[3], float maxDistance, const QueryFilter& f,
                RaycastHit* out, int maxHits);
bool BoxCast(const float center[3], const float halfExtents[3], const float rotation[4], const float dir[3],
             float maxDistance, const QueryFilter& f, RaycastHit& outHit);
bool CapsuleCast(const float point1[3], const float point2[3], float radius, const float dir[3],
                 float maxDistance, const QueryFilter& f, RaycastHit& outHit);
// A sphere of `radius` swept from `center` along `dir` (need not be normalised): the first solid it meets within
// `maxDistance`, Distance being how far the centre got. Something the sphere already overlaps at the start is a hit at 0.
bool SphereCast(const float center[3], float radius, const float dir[3], float maxDistance, const QueryFilter& f,
                RaycastHit& outHit);
int  OverlapBox(const float center[3], const float halfExtents[3], const float rotation[4], const QueryFilter& f,
                unsigned* out, int maxEntities);

// (#185 PR 10: pushing dynamic bodies and riding moving platforms is handled inside
// MoveCharacter via the mover's hit handling.) Yaw the ground platform turned through this frame,
// in degrees — Player::Update adds it to the camera so a spinning platform carries the view.
// Zero when not standing on a rotating kinematic body.
float PlatformYawDelta();

// --- Debug tooling (#185) ==========================================================
// A small, general-use visual debugger: shape wireframes, contacts/impacts, raycasts, and
// velocity arrows in the Scene viewport, plus a slow-mo control. Everything here is a no-op /
// empty result when no world is active.

struct PhysicsDebugStats {
    bool  Active = false;
    int   Substeps = 0;              // fixed substeps run in the last Step()
    float StepMillis = 0.0f;         // wall time inside simulate()+fetchResults() last Step()
    float TimeScale = 1.0f;
    int   DynamicBodies = 0, KinematicBodies = 0, StaticActors = 0;
    int   AwakeBodies = 0, AsleepBodies = 0;
    int   ContactsThisFrame = 0;
    int   TriggerOverlaps = 0;
    float Gravity[3] = {0, 0, 0};
    float FixedStep = 1.0f / 60.0f;
    unsigned FrameIndex = 0;
};
PhysicsDebugStats GetDebugStats();

// The four engine-drawn overlay channels (collision-shape wireframes stay on their own
// EditorSettings::ShowColliders toggle). Bitmask persists across Play sessions.
enum PhysicsDebugDrawFlag : unsigned {
    PDD_Contacts = 1u << 0,   // impact / resting contact points: fading spark + impulse-scaled normal arrow
    PDD_Raycasts = 1u << 1,   // recent raycasts & sweeps: ray line, hit burst, hit normal — fading
    PDD_Velocity = 1u << 2,   // per-dynamic-body velocity arrow from the centre of mass
    PDD_Sleep    = 1u << 3,   // dim "z" marker above each sleeping body
    PDD_Movers   = 1u << 4,   // the custom character mover's last move: walls and creases, the floor, steps tried
};
void     SetDebugDrawFlags(unsigned flags);
unsigned GetDebugDrawFlags();

// #169 - whether trigger enter/exit, solid hits are written to the Console.
// Off by default: in physics-heavy Play they flooded the log and cost frame time.
void SetEventLogging(bool enabled);

// Fill outXYZRGBA (interleaved pos.xyz + colour.rgba — 7 floats/vertex, 2 vertices/line) with
// this frame's debug lines; returns the line count written (capped at maxLines). Additive-blend
// friendly: alpha carries the fade.
int CopyDebugLines(float* outXYZRGBA, int maxLines);

// --- Slow-mo / step ------------------------------------------------------------------
// (The slow-mo scale is Time::DebugTimeScale now and reaches Step() through its dt, #169.)
void  StepOneSubstep(World& world);     // run exactly one fixed substep regardless of accumulator

// --- Query recorder ---------------------------------------------------------------
// Enabled automatically whenever the Raycasts channel is on. Keeps the last 64 queries.
void SetQueryRecording(bool on);

// --- Live editing while playing ------------------------------------------------------
// Teleport a live actor to a world-space pose — lets the editor transform gizmo move a
// simulated body during Play instead of the sim immediately overwriting the drag. Dynamic:
// setGlobalPose + (optionally) zero velocities + wake. Kinematic: next kinematic target.
// Static: setGlobalPose. No-op outside Play or for an unknown entity.
// Rotation is a normalized quaternion in x,y,z,w order.
void SetActorPose(unsigned entity, const float posXYZ[3], const float rotationXYZW[4], bool zeroVelocity);

} // namespace PhysicsWorld
