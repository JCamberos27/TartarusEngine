#pragma once
// The first-person weapon player: the arms rig and its gun hung off the camera, posed from the weapon's authored clips
// (played straight: the action timeline's time, warped onto each clip's own event times), the sights-up pose blended in
// with Aim, and the shot leaving from the gun's muzzle toward what the crosshair is on.
//
// It owns the gameplay (WeaponController: ammo, fire cadence, reloads) and the presentation (two runtime-only entities
// in the Play world: "FP Arms" and "FP Weapon", hidden from the Scene view, casting no shadow, drawn in front of the
// world in the game view so the muzzle never vanishes into a wall: Model::SetViewModelDepth).
//
// Placement:
//   hip   - the eye, carried by the arms rig's anchor bone (head) as posed this frame, sits on the camera (View offset /
//           turn): the clips play as seen from the head they were authored around (its position; the camera keeps the
//           mouse's turn). The eye is the anchor plus where the aim pose lines the sights up (the authored camera: the
//           head bone itself sits ~5 cm low and off to the side of it)
//   sights- the sight socket (an eye point on the sight line, -Z along it) in the aim clip's first frame IS the camera,
//           so a fire clip's kick (added on the aim pose) moves the gun off it and back
//   The two are blended with the aim weight.
//
// The shot (plan B9): from the third-person body's muzzle when a body exists (ThirdPersonMuzzle); until then from this
// gun's muzzle, placed at the eye while the view is third person (its rig is hidden there but still posed). Never from
// the camera. It converges on the crosshair: the camera's ray finds the aim point, the shot flies muzzle -> that point.
#include "WeaponActionTimeline.h"
#include "WeaponClip.h"
#include "WeaponDefinition.h"
#include "WeaponHandGrip.h"
#include "WeaponCameraShake.h"
#include "MuzzleFx.h"
#include "Tracers.h"
#include "WeaponAttachments.h"
#include "WeaponRecoil.h"
#include "WeaponSway.h"
#include "ShellCasings.h"
#include "WeaponTimeWarp.h"

#include <entt/entt.hpp>
#include <glm/glm.hpp>

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

class AssetLibrary;
class Model;
class World;

// One round fired, for the debug line and the log.
struct WeaponShot {
    glm::vec3 Muzzle{0.0f};  // where it left from
    glm::vec3 AimPoint{0.0f}; // what the crosshair was on (or the range's end)
    glm::vec3 Impact{0.0f};  // where it struck (the aim point unless something was in between)
    bool Hit = false;        // it struck a collider
    float Age = 0.0f;        // s since it was fired
};

// A round (a pellet) striking a collider: what the impact effects and the hole are made from.
struct WeaponHit {
    glm::vec3 Point{0.0f}, Normal{0.0f, 1.0f, 0.0f};
    glm::vec3 Dir{0.0f, 0.0f, -1.0f}; // the way it was flying (unit)
    std::uint32_t Entity = 0xFFFFFFFFu; // what it struck (entt::null: nothing named)
    float HoleRadius = 0.004f;
    int Pellets = 1;                  // of its round (a shotgun's: fewer effects each)
};

// A direction inside the cone of `halfAngleDegrees` about `dir` (unit), uniform over the cone's solid angle; u1, u2
// uniform in 0..1.
glm::vec3 PelletDirection(const glm::vec3& dir, float halfAngleDegrees, float u1, float u2);
// The old sights' zoom: a vertical FOV narrowed by `zoom` (magnification) at `t` (0..1) of the way, in view width.
float WeaponZoomedFov(float fov, float zoom, float t);
// Its ease: a critically damped spring from `zoom` (and `rate`) toward `target`, about 98% there after `time` s.
void WeaponZoomSpring(float& zoom, float& rate, float target, float time, float dt);
// The hands on the gun (PoseRig): a hand's transform in the gun socket's frame in a local pose; and the two-bone IK that
// puts the hand (upper / lower / hand) back at `handInSocket` from the socket as posed. Returns how far the hand was
// off it (model units); `after`: how far it still is (an out-of-reach target).
// Whose kick a round is: true, the arms' Fire clip (no recoil file, or a hip round of a HipFireClip gun); false, the
// recoil solver's alone, the arms staying in their idle, walk or sights (the old rule).
bool WeaponFireClipShown(const WeaponDefinition& def, bool hasRecoil, bool aiming);
// How long a semi round's view climb is held before it settles: until it has peaked, not the gun's whole fire cycle (the
// 870 held the view up 0.75 s, then let it down: a lag, not a kick). Never longer than the cycle.
inline constexpr float kSemiClimbHoldSeconds = 0.07f;
float SemiClimbHold(const WeaponDefinition& def);
glm::mat4 WeaponHandInSocket(const std::vector<LocalTRS>& pose, const std::vector<int>& parents, int socket, int hand);
float WeaponLockHand(std::vector<LocalTRS>& pose, const std::vector<int>& parents, std::vector<glm::mat4>& globals, int socket,
                     int upper, int lower, int hand, const glm::mat4& handInSocket, float* after = nullptr);
// A revolver's cylinder indexing one chamber, as a fraction of the step, `t` s after the hand (pawl) takes it: it picks
// up speed over the first 30% of `seconds`, turns at a steady rate to the stop (its bolt drops into the notch at 1), runs
// on `overtravel` (fraction of a step) against the stop and settles there within about 0.1 s.
float RevolverCylinderIndex(float t, float seconds, float overtravel);

class FirstPersonWeapon {
public:
    // What the player's legs are doing, for the arms (PlayFrame: walking = Walk held or crouched; Sprint = the faster
    // gaits, jog and run).
    enum class Movement { None, Walk, Sprint };

    // The arms' movement layer (WeaponFirstPersonView::Movement) as a state machine, apart from the rig so it can be
    // tested alone. Each Step: Walk loops while walking; on Sprint, SprintIn plays once and then Sprint loops; leaving
    // Sprint (or SprintIn) plays SprintOut once, then whatever is wanted. Clips play at their own pace. When the arms
    // aren't `free` (an action is playing, the sights are up, the gun is away) Weight eases to 0 over BlendTime with
    // the clip still running, and back up once they are; standing still eases it out the same way after a walk
    // (after SprintOut, which ends on the idle).
    struct MovementLayer {
        enum class Clip { None, Walk, SprintIn, Sprint, SprintOut };
        Clip Current = Clip::None;
        float Time = 0.0f;    // s into Current
        float Weight = 0.0f;  // 0 the idle (or action) .. 1 the movement clip
        float Fade = 1.0f;    // 0..1: from the pose shown at the last switch to Current's own
        bool Switched = false;// out, per Step: Current changed (the caller keeps the pose it was showing, to fade from)
        float Length[5] = {}; // s, per Clip: 0 = not bound (that clip is skipped, or the movement shows the idle)
        float BlendTime = 0.2f;
        // In step with the legs: Walk and Sprint follow the body's stride (Frame::StridePhase) when there is one, each
        // loop's step dip (Dip: its share of the loop where the gun is lowest, 0..0.5; found at spawn) on a footfall,
        // PhaseOffset (of a stride) later. Without a stride they play on their own clock, as authored.
        bool StrideLock = true;
        float Dip[5] = {};
        float PhaseOffset = 0.0f;
        bool Has(Clip c) const { return Length[(int)c] > 0.0f; }
        void Step(Movement want, bool free, float dt, float stridePhase = -1.0f, float strideRate = 0.0f);
    };

    // The camera and the player's state this frame.
    struct Frame {
        float dt = 0.0f;
        WeaponInput Input;
        Movement Move = Movement::None;    // the player's legs (the arms' movement layer)
        bool FirstPersonView = true;       // the FP rig shows (Player::ShowFirstPersonRig)
        glm::mat4 CameraWorld{1.0f};       // the render camera, camera -> world (-Z forward)
        glm::mat4 EyeWorld{1.0f};          // the eye with the camera's turn (where the rig hangs in third person)
        float Range = 0.0f;                // 0 = the weapon's own range
        glm::vec2 LookDelta{0.0f};         // the player's own look this frame (degrees: pitch, yaw; Player::LookDelta)
        glm::vec2 MoveInput{0.0f};         // the player's movement in the view's frame (right, forward; walk pace = 1, up to 1)
        bool Sprinting = false;            // at a sprint's pace (winds the breathing)
        float GroundSpeed = 0.0f;          // m/s over the ground (paces the walk in the sights)
        float StridePhase = -1.0f;         // the body's stride, 0..1 (0 the right foot landing), -1 none: PlayerBody
        float StrideRate = 0.0f;           // strides per second (the phase as of the body's last update: this runs first)
        // The view between first and third person (PlayerCameraRig::FirstPersonWeight): 1 at the eyes .. 0 where the
        // camera crosses over. What only first person has (the sights' zoom, the view-model FOV, the view's motion) fades
        // with it instead of dropping at the crossover.
        float FirstPersonWeight = 1.0f;
        bool LeavingFirstPerson = false;   // the view is on its way out to third person: the sights come down now
        bool ViewCut = false;              // the view cut to the other this frame (the blink, the eyes shut): no hand-over
        // The third-person gun in the body's hands as the body last held it (world, this frame): a gun coming into view
        // from third person starts there and moves to the rig's hold over the hand-over. Null when it isn't in hand.
        const glm::mat4* BodyGunWorld = nullptr;
    };

    // Reads the weapon file (project-relative). False (and `error`) when it is missing or invalid.
    bool Load(const std::string& weaponFile, std::string& error);
    bool Loaded() const { return m_DefLoaded; }
    const WeaponDefinition& Definition() const { return m_Def; }
    // Every animation file Spawn reads (absolute paths, those on disk): read ahead on a thread, Spawn finds them cached.
    std::vector<std::string> ClipFiles() const;

    // Play started: makes the rig entities and binds the clips. False (logged once) when the models or clips are not
    // on disk (they are not in git): the weapon stays off, everything else plays on.
    bool Spawn(World& world, AssetLibrary& assets);
    bool Spawned() const { return m_Spawned; }
    bool Visible() const { return m_Visible; } // the rig shows (first person, the gun out or an action playing)
    // One body: the hand-over between the body's own arms and the rig's, 0..1 eased (1 the arms and gun the rig's). It
    // rises over kHandoverInSeconds as the rig shows (a draw, the view coming into first person) and falls over
    // kHandoverOutSeconds as it goes (a holster put away, the view out to third person), so neither snaps.
    float HandoverWeight() const { return m_Handover * m_Handover * (3.0f - 2.0f * m_Handover); }
    static constexpr float kHandoverInSeconds = 0.3f, kHandoverOutSeconds = 0.3f;
    // A draw's is quicker: its arms come up from the hip below the view, and the gun comes into view before 0.3 s.
    static constexpr float kHandoverDrawSeconds = 0.1f;
    float HandoverInSeconds() const { return m_HandoverDraw ? kHandoverDrawSeconds : kHandoverInSeconds; }
    // Play ended: the rig entities go (if the world still holds them).
    void Despawn(World& world);

    // The step: gameplay, then the pose and placement. Call after the player (and its camera) moved.
    void Update(World& world, const Frame& f) {
        Step(world, f);
        Present(world, f);
    }
    // Or in two, with the third-person body posed in between (it reads the step's action, rounds and aim point; the
    // shots then leave from its muzzle as placed this frame): the gameplay and the aim point ...
    void Step(World& world, const Frame& f);
    // ... then the first-person pose and placement, the muzzle check and the shots.
    void Present(World& world, const Frame& f) {
        PresentPose(world, f);
        PresentShots(f);
    }
    // Present in two, so the body can take the arms' pose in between: the pose and placement ...
    void PresentPose(World& world, const Frame& f);
    // ... then the muzzle check and the shots (from the body's muzzle as placed this frame).
    void PresentShots(const Frame& f);

    // One body: the third-person body wears these arms (its own arms posed onto this rig, PlayerBody), so the rig's arms
    // mesh is not drawn; the gun still is. Set before PresentPose.
    bool BodyWearsArms = false;
    // Draw the rig's own arms even so (TARTARUS_FP_ARMS_VIEW rig|both: the reference the body's arms are compared with).
    bool DrawRigArms = false;
    // The share of the depth range, at its front, the view model is squeezed into (Model::SetViewModelDepth): enough
    // that the world draws behind it from ~5 cm out with the 0.05 m near plane. The body's arms that hold this gun
    // share it (PlayerBody), so the gun and the hands keep their order.
    static constexpr float ViewModelDepth = 0.02f;
    // One body, held at the hip: how far (m; x right, y up, z forward in the view's yaw frame) the rig moves from where
    // the camera puts it so its shoulders hang where the body's chest carries them (PlayerBody::FirstPersonChestAnchor).
    // Set before PresentPose. AnchorApplied: the world move the last placement made (faded by the sights).
    glm::vec3 ChestAnchor{0.0f};
    // One body: see HeldUp (degrees; lag 0: off).
    float HoldPitchUpKnee = 60.0f;
    float HoldPitchUpLag = 12.0f;
    // One body: the hip hold hangs from the camera plus the way on to the body's eyes, followed by a critically damped
    // spring of this frequency (1/s; 0: the eyes at once). The camera is pulled in off the eyes when the way there meets
    // something (a post, a tree); followed at once, a two-frame pull jumped the gun 15-20 cm on screen.
    float EyeLeadFrequency = 12.0f;
    const glm::vec3& AnchorApplied() const { return m_AnchorApplied; }
    // The rig as posed and placed by the last PresentPose: its arms model (model-space node globals) and its world
    // transform; RigLive while it shows (first person, the gun out or an action playing).
    const Model* ArmsModel() const { return m_Arms.get(); }
    const glm::mat4& RigWorldNow() const { return m_RigWorld; }
    const glm::mat4& WeaponWorldNow() const { return m_WeaponWorld; } // the gun model's world transform as placed
    const glm::mat4& WeaponWorldRig() const { return m_WeaponWorldRig; } // ... where the rig's own hands hold it
    // The gun placed at `gunWorld` this frame instead (the body's hands have it as the view switches), the rig as it is.
    void PlaceGunAt(World& world, const glm::mat4& gunWorld) { PlaceEntities(world, m_RigWorld, m_Visible, &gunWorld, 0.0f); }
    // How far (m) the right hand is from where the clips hold the gun (its place in the gun socket's frame in the idle):
    // every authored clip keeps it there (0); more is the pose pipeline pulling the hand off the gun. -1: no rig.
    float RightGripError() const;
    // How far the hands had drifted off the gun in the blends this frame, before they were put back (mm; left, right).
    glm::vec2 HandSlipMm() const { return m_HandSlip * 1000.0f; }
    glm::vec2 HandResidualMm() const { return m_HandResidual * 1000.0f; }
    // Both hands on this gun as the first-person idle holds them (measured at spawn): the third-person body's grip.
    const WeaponHandGrip& HandGrip() const { return m_HandGrip; }
    bool RigLive() const { return m_RigLive; }
    // What the crosshair is on this step (the camera's ray against the world, or the range's end).
    const glm::vec3& AimPoint() const { return m_AimPoint; }
    const glm::vec3& AimFrom() const { return m_AimFrom; } // where that ray starts (level with the eye)
    const glm::vec3& AimDir() const { return m_AimDir; }   // and its direction (unit)
    // Something is between the muzzle and the aim point (a wall the barrel is against): the shot would strike it.
    // BlockedPoint is where. GatherShotLines marks it (a red ring where the crosshair's shot really lands, and a line
    // from the muzzle): a debug cue, off; F9 in Play shows it with the shot lines.
    bool MuzzleBlocked() const { return m_Blocked; }
    const glm::vec3& BlockedPoint() const { return m_BlockedPoint; }
    bool ShowBlockedCue = false;
    // The check itself: a collider on the line from `muzzle` to `aimPoint` short of it (by more than 10 cm, so the
    // aim point's own surface doesn't count). False without physics.
    static bool BlockedShot(const glm::vec3& muzzle, const glm::vec3& aimPoint, glm::vec3& at);

    // The FOV multiplier with the sights up (1 at the hip).
    float FovScale(float baseFov = 60.0f) const;
    // The mouse's share with the sights up: the view's width zoomed against the hip's (1 at the hip).
    float LookScale(float baseFov) const;
    float Zoom() const { return m_Zoom; } // 0 hip .. 1 the sights' full zoom (the spring)
    // The recoil's camera climb since the last call (degrees: pitch, yaw), for the player's view (Player::ViewKick).
    glm::vec2 TakeViewKick() { const glm::vec2 k = m_ViewKick; m_ViewKick = glm::vec2(0.0f); return k; }
    const RecoilAnimData& RecoilData() const { return m_RecoilData; }
    // The playing action's own gun motion, as posed this frame (for the view to follow, ViewMotion): the gun's socket
    // against the gun at rest (the idle's first frame), in the camera's frame (x right, y up, z back), how much of the
    // action shows (0: the idle, or a fire, which has its own recoil and shake), and how much of it the view follows.
    const glm::quat& ActionGunTurn() const { return m_ActionGunTurn; }
    const glm::vec3& ActionGunMove() const { return m_ActionGunMove; }
    float ActionGunWeight() const { return m_ActionGunWeight; }
    // How far open the empty gun's lock shows this frame: 1 held back, 0 home; -1 a gun without one (tests).
    float SlideOpen() const { return m_SlideOpen; }
    // The working parts as shown (tools and tests): the trigger's pull (0 forward .. 1 back), the right index finger's
    // curl from its pose (degrees, summed over its joints) and how far its pad sits off the trigger it rides (mm), a
    // revolver's hammer (degrees back from down) and cylinder (degrees turned, shot by shot; -1 for a gun without).
    float TriggerPull() const { return m_TriggerPull; }
    float FingerCurlDegrees() const { return m_FingerCurl; }
    float FingerOffTriggerMm() const { return m_FingerOff; }
    float HammerDegrees() const { return m_HammerShown; }
    float CylinderDegrees() const { return m_CylinderShown; }
    // A survey of the rigs for tools and tests: the weapon's nodes, the arms' finger nodes, and per action clip the nodes
    // it moves (largest offset from its first frame: mm and degrees), one line each.
    std::string DescribeRig() const;
    float ActionGunShare() const { return m_ActionGunShare; }
    bool HasRecoil() const { return m_HasRecoil; }
    // The gun's sway and breathing (feel.sway): its offset in the camera's frame this frame.
    bool HasSway() const { return m_HasSway; }
    const WeaponSway& Sway() const { return m_Sway; }
    // The per-shot camera shake this frame (feel.cameraShake), for the render camera only; third person takes
    // ThirdPersonShakeScale of it.
    const CameraEffectPose& Shake() const { return m_ShakePose; }
    bool HasShake() const { return m_HasShake; }
    float ThirdPersonShakeScale = 0.5f;
    // The muzzle flash, smoke and light (feel.muzzleFx), at the muzzle as drawn: this gun's in first person, the
    // body's in third. SubmitFx queues its sprites (after Present).
    bool HasMuzzleFx() const { return m_HasMuzzleFx; }
    const MuzzleFx& Muzzle() const { return m_MuzzleFx; }
    MuzzleFx& Muzzle() { return m_MuzzleFx; }
    void SubmitFx(FxSpriteRenderer& renderer, const glm::vec3* eye = nullptr) const {
        if (m_HasMuzzleFx) m_MuzzleFx.Submit(renderer);
        m_Tracers.Submit(renderer, eye);
    }
    const Tracers& RoundTracers() const { return m_Tracers; }
    float TracerMs = 0.0f; // the last Present's tracer flight and firing (its rays included), CPU ms
    const RecoilAnimation& Recoil() const { return m_Recoil; }
    float AimWeight() const { return m_Aim; }
    // The pre-overhaul framing (firstPerson.hipFraming, viewModelFov): the hip hold pinned to the camera by the arms'
    // head bone with the old offsets, and the arms and gun drawn at their own FOV. False: today's (the clips' camera,
    // the one-body chest anchor and eye spring, the world's FOV). Play's F10 flips it (A/B).
    bool OldFraming = true;
    bool HasOldFraming() const { return m_Def.FirstPerson.HasHipFraming || m_Def.FirstPerson.ViewModelFov > 0.0f; }
    // The view model's FOV stretch for a world camera of `worldFov` degrees (vertical): tan(world / 2) / tan(its / 2),
    // its FOV narrowed by aimViewModelZoom as the sights come up. 1 without a viewModelFov (or OldFraming off).
    float ViewModelScaleFor(float worldFov) const;
    // Applies it to the rig's arms and gun and the flash riding the muzzle (PlayFrame, once the camera's FOV is final).
    void SetViewModelScale(float scale);
    float ViewModelScale() const { return m_ViewModelScale; }
    const MovementLayer& MoveLayer() const { return m_Move; }
    void SetStrideLock(bool on) { m_Move.StrideLock = on; } // tests: the loops in step with the legs (default) or not
    float AdsWalkTime() const { return m_AdsWalkTime; }
    float AdsWalkWeight() const { return m_AdsWalk; }
    float AdsWalkGripShiftMm() const { return m_AdsWalkGripShift; }
    // The attachment on (an index into Definition().Attachments, -1 none) and putting one on or off. ToggleSlot: the
    // slot's first attachment on, or off if it is on; false when the gun has none for that slot.
    int Fitted() const { return m_Fitted; }
    void SetFitted(int index);
    bool ToggleSlot(const std::string& slot);
    // The shot's sound event while the attachment is on (after "weapon.<id>."; empty: the gun's own).
    std::string ShotSound() const;
    // The muzzle socket's offset in its bone's frame with what is fitted (the bore moved out to a suppressor's exit).
    glm::mat4 FittedMuzzleOffset() const { return m_Attach.MuzzleOffset(m_Fitted); }
    // An ammo box of `caliber` taken: a gun that fires it gets a full magazine (the chamber as it is). False otherwise.
    bool FillFromBox(const std::string& caliber);
    WeaponController& Controller() { return m_Controller; }
    const WeaponController& Controller() const { return m_Controller; }
    const std::vector<WeaponShot>& Shots() const { return m_Shots; }
    // The rounds that struck something since the last call (the impacts' input; at most 256 kept).
    std::vector<WeaponHit> TakeHits() { std::vector<WeaponHit> h; h.swap(m_Hits); return h; }
    // The spent cases thrown out since the last call (the weapon's eject block; velocity without the player's own).
    std::vector<CasingSpawn> TakeEjections() { std::vector<CasingSpawn> c; c.swap(m_Ejections); return c; }
    // Seeds the pellets' spread and the cases' throw (tests and captures repeat exactly).
    void SeedShots(unsigned seed) { m_ShotRng.seed(seed); m_EjectRng.seed(seed ^ 0xca5eu); }
    bool SwayOn = true;          // the sway and breathing on the gun (captures: A/B)
    bool DebugEjections = false; // captures: each case thrown is printed (port, throw and bore in the camera frame)
    bool ShowShotLines = false; // the debug lines (muzzle -> impact): off, F9 in Play toggles them
    // Line segments (x0 y0 z0 r g b  x1 y1 z1 r g b per segment, DebugLineRenderer's layout) for the recent shots.
    void GatherShotLines(std::vector<float>& out) const;

    // The third-person body's muzzle (world), when there is a body: the shot leaves from it. Null / false = no body.
    std::function<bool(glm::mat4& muzzleWorld)> ThirdPersonMuzzle;

    // Tests and the camera-shot harness: hold the presentation on `action` at `time` s of its timeline (an empty
    // action = idle) with the sights at `aim` (0..1). Gameplay is untouched. ClearHold returns to the live state.
    void Hold(const std::string& action, float time, float aim);
    void ClearHold() { m_Holding = false; }
    // Tests: pulls the trigger on the next Update (as a press).
    void ScriptTrigger() { m_ScriptFire = true; }
    // Tests and the shot harnesses: added to the next step's input (each flag OR'd), then cleared.
    WeaponInput ScriptInput;
    // The world muzzle of the FP gun as last posed.
    const glm::mat4& MuzzleWorld() const { return m_MuzzleWorld; }

private:
    struct ActionClips {
        WeaponClipBinding Arms, Weapon;
        WeaponClipBinding LastShot; // the fire's, for the round that empties the gun
        WeaponTimeWarp Warp;
        // Its right hand never leaves the grip (measured at spawn over the whole clip): the blends keep it there.
        bool HoldsGrip = true;
        bool KeepGrip = false; // the action's keepGrip (WeaponAction): the right hand held on the idle's grip
        bool Racks = false;    // it works the action (a chamber, bolt_release or round_in event): the empty gun's lock ends
    };
    // The empty gun's lock (a pistol's slide held back): the weapon nodes the last-shot clip's end leaves away from the
    // fire's end (the slide home), each with how far back (along Dir) and how far turned it sits. An action that doesn't
    // work the action keeps them there; its clip can take them further (a slide pulled past the stop), never closer.
    struct LockedNode {
        int Node = -1;
        LocalTRS Rest, Open;
        glm::vec3 Dir{0.0f}; // unit, rest -> open
        float Travel = 0.0f; // m along Dir
        float Turn = 0.0f;   // rad, rest -> open
    };
    std::vector<LockedNode> m_Locked;
    float m_SlideOpen = -1.0f;
    void FindLockedNodes();
    void HoldOpen();
    // The gun's working parts worked in code over the clips. The trigger follows the trigger finger (held back as long
    // as the fire is held: a held semi stays back, a burst doesn't flutter), the right index finger rides it (its pad
    // carried as the trigger turns about its pivot, solved down the finger's three joints). A double-action revolver,
    // whose round leaves on the press: its hammer falls on the shot (from full cock) and its cylinder turns a chamber
    // as the trigger comes forward, and stays turned (each clip's own cylinder kept on top of it). Measured from the
    // fire clips at spawn: the trigger's full pull, the hammer's full cock, the cylinder's chamber (its turn over the
    // fire clip); a trigger the fire clip doesn't move pulls kTriggerFallbackDegrees about the gun's own side axis.
    void FindMechanics();
    void StepMechanics(const WeaponInput& input, float dt);
    void WorkMechanics(const std::string& action, const ActionClips* armsAc, float clipTime);
    static constexpr float kTriggerFallbackDegrees = 12.0f;
    static constexpr float kTriggerPressSeconds = 0.05f, kTriggerReleaseSeconds = 0.09f, kHammerFallSeconds = 0.035f;
    // The cylinder's index: it starts once the trigger is a fifth of the way back out, takes 65 ms to the stop and runs
    // 2 deg past it.
    static constexpr float kCylinderIndexPull = 0.8f, kCylinderIndexSeconds = 0.065f, kCylinderOvertravelDegrees = 2.0f;
    // A double action's cylinder is turned and locked in this share of the pull (before the hammer lets off).
    static constexpr float kCylinderLockShare = 0.7f;
    float CylinderIndexSeconds() const {
        return m_Def.Fire.DoubleActionPull > 0.0f ? kCylinderLockShare * m_Def.Fire.DoubleActionPull : kCylinderIndexSeconds;
    }
    std::vector<int> m_WeaponParents;
    int m_TriggerNode = -1, m_HammerNode = -1, m_CylinderNode = -1;
    int m_IndexNodes[3] = {-1, -1, -1}; // index_01_r .. index_03_r
    glm::vec3 m_IndexPad{0.0f};         // the pad in index_03_r's frame
    glm::quat m_TriggerFull{1.0f, 0.0f, 0.0f, 0.0f}, m_HammerCock{1.0f, 0.0f, 0.0f, 0.0f}; // local, right of the bind
    glm::vec3 m_CylinderAxis{0.0f};     // local; the chamber step about it
    float m_CylinderStep = 0.0f;        // rad
    float m_TriggerPull = 0.0f, m_HammerFall = 1.0f;
    float m_CylinderIndex = 1.0f; // s since the last chamber's index began; < 0 while it waits for the trigger to come out
    int m_CylinderTurns = 0;
    const WeaponAction* m_MechanicsAction = nullptr; // the action StepMechanics last saw (a reload's start)
    float m_HammerBack = 0.0f; // a double action's hammer drawn back by the pull (the controller's)
    bool m_WasPulling = false;
    float m_Handover = 0.0f;         // HandoverWeight's linear progress
    bool m_HaveHandover = false;     // false: the first frame shown lands on it (a new Play)
    bool m_HandoverFromBody = false; // this hand-over brings the gun from the body's hands (the view coming in)
    bool m_HandoverDraw = false;     // this hand-over is a draw's (HandoverInSeconds)
    float m_FingerCurl = 0.0f, m_FingerOff = 0.0f, m_HammerShown = -1.0f, m_CylinderShown = -1.0f;
    bool BindClip(const std::string& rel, const Model& target, WeaponClipBinding& out, std::string& error) const;
    void PoseRig(const std::string& action, float time, float aimWeight, float dt);
    void PoseMovement(); // m_MovePose from m_Move (after its Step)
    // hipFrom: where the hip hold hangs (the camera, or with one body the body's eyes: where the camera is unless a tree
    // keeps it back or the view is mid-swap); the sights are always the camera's.
    glm::mat4 RigWorld(const glm::mat4& camera, float aimWeight, const glm::mat4& hipFrom) const;
    // One body, looking up: the eye frame the hip hold hangs from, pitched up only to HoldPitchUpKnee in full and then
    // easing toward HoldPitchUpLag degrees less than the view (a head tilting back on the neck while the arms stay with the
    // chest: locked to the view all the way, the rig's shoulders swing up in front of the face, out of the body's reach).
    glm::mat4 HeldUp(const glm::mat4& eye) const;
    // fromWorld: where the gun comes from over the hand-over (the body's gun), weight `held` of the way to the rig's.
    void PlaceEntities(World& world, const glm::mat4& rigWorld, bool visible, const glm::mat4* fromWorld = nullptr, float held = 1.0f);
    void FireShots(int count, const Frame& f);
    glm::mat4 ShotMuzzle() const; // the third-person body's muzzle when there is one, else this gun's
    glm::mat4 DrawnMuzzle(const Frame& f) const; // the muzzle the player sees: this gun's in first person, else ShotMuzzle
    void LogEvent(const WeaponEventRecord& e) const;

    WeaponDefinition m_Def;
    bool m_DefLoaded = false;
    std::string m_File;
    WeaponController m_Controller;
    WeaponAttachmentRig m_Attach;
    int m_Fitted = -1;
    void RefreshHiddenNodes();

    bool m_Spawned = false;
    bool m_SpawnFailed = false;
    std::uint64_t m_SceneLoads = 0; // the world's SceneLoads the entities were made in
    entt::entity m_ArmsEntity = entt::null, m_WeaponEntity = entt::null;
    std::shared_ptr<Model> m_Arms, m_Weapon;
    std::map<std::string, ActionClips> m_Actions;
    WeaponClipBinding m_IdleClip, m_AimClip;
    WeaponClipBinding m_MoveClips[5]; // per MovementLayer::Clip (None stays empty)
    MovementLayer m_Move;
    std::vector<LocalTRS> m_MovePose, m_MoveFrom; // the movement layer's pose shown, and the one it fades from
    std::vector<LocalTRS> m_WalkMean; // the walk clip's average pose (its motion in the sights is taken about it)
    float m_AdsWalk = 0.0f;           // 0..1: moving in the sights (the walk's motion over the aim pose)
    float m_AdsWalkTime = 0.0f;       // s into the walk clip, paced by the ground speed
    float m_AdsWalkGripShift = 0.0f;  // mm: how far the walk's share would have slid a hand on the gun (kept off)
    std::vector<LocalTRS> m_ArmsBind, m_WeaponBind, m_ArmsPose, m_WeaponPose, m_AdsPose, m_Scratch;
    glm::vec3 m_HipAnchor{0.0f};     // the anchor bone in the idle clip's first frame (a fallback; arms model space)
    glm::mat4 m_SightRef{1.0f};      // the sight socket in the aim clip's first frame (arms model space)
    glm::vec3 m_EyeFromAnchor{0.0f}; // the eye (the sight point in the aim pose) from the anchor bone, model space
    int m_SocketNode = -1, m_AnchorNode = -1, m_WeaponRootNode = -1, m_HandLNode = -1, m_HandRNode = -1;
    glm::vec3 m_GripRef{0.0f}; // the right hand in the gun socket's frame, idle (RightGripError)
    WeaponHandGrip m_HandGrip;
    // The hands on the gun: each hand in the gun socket's frame as the clips hold it, blended as the poses are (the
    // poses themselves blend joint by joint, the arms' chains and the socket's separately, so a hand drifts off the gun
    // mid-blend); LockHands puts both back there. Shown: this frame's; From: the one an action change fades from.
    struct HandsOnGun {
        glm::mat4 L{1.0f}, R{1.0f};
    };
    HandsOnGun m_HandsShown, m_HandsFrom;
    HandsOnGun m_IdleHands; // the hands on the gun in the idle's first frame: the grip a keepGrip action holds
    glm::quat m_ActionGunTurn{1.0f, 0.0f, 0.0f, 0.0f};
    glm::vec3 m_ActionGunMove{0.0f};
    float m_ActionGunWeight = 0.0f;
    float m_ActionGunShare = 1.0f;
    glm::mat4 m_RestGun{1.0f};  // the gun at rest, in the idle's first frame (GunInView): what an action's moves are from
    int m_RestGunFraming = -1;  // the OldFraming m_RestGun is for (-1: not yet)
    static constexpr float kSwapViewShare = 0.5f; // how much of a draw's or holster's gun motion the view follows
    glm::vec2 m_HandSlip{0.0f};     // how far each hand (left, right) had drifted off the gun before LockHands (m)
    glm::vec2 m_HandResidual{0.0f}; // and how far off it each still is after (m): an out-of-reach target
    int m_UpperLNode = -1, m_LowerLNode = -1, m_UpperRNode = -1, m_LowerRNode = -1;
    std::vector<int> m_ArmsParents;
    std::vector<glm::mat4> m_ArmsGlobals;
    HandsOnGun HandsInSocket(const std::vector<LocalTRS>& pose) const;
    // The gun's socket from the eye (the anchor bone's position), turned into the camera's frame as the hold turns it.
    glm::mat4 GunInView(const std::vector<LocalTRS>& pose) const;
    void LockHands(const HandsOnGun& want);
    void MeasureHandGrip(); // m_HandGrip, from the arms as posed (the idle's first frame)
    std::vector<int> m_SpareNodes;
    bool m_SpareHidden = false;
    bool m_Visible = false;
    bool m_ArmsShown = false; // the arms mesh as last shown (off while the body wears the arms)
    bool m_RigLive = false;
    mutable glm::vec3 m_AnchorApplied{0.0f};
    bool m_PosedThisFrame = false; // PresentPose ran since the last Step (PresentShots needs it)

    float m_IdleTime = 0.0f;
    // The base pose (the idle or an action, before the movement and the sights) eased from the last one shown when it
    // changes (PoseRig).
    static constexpr float kBaseBlendSeconds = 0.12f;
    static constexpr float kLookBackSeconds = 0.2f; // WeaponController::kRaiseAfterCut waits for it
    float m_BaseBlend = kBaseBlendSeconds;
    std::string m_BaseAction;
    float m_BaseFade = 1.0f;
    std::vector<LocalTRS> m_BaseShownArms, m_BaseShownWeapon, m_BaseFromArms, m_BaseFromWeapon;
    float m_Aim = 0.0f;   // 0 hip .. 1 sights
    float m_ViewModelScale = 1.0f;
    float m_Kick = 0.0f;  // deg, the recoil kick (RecoilKickDegrees), easing back
    bool m_FireArms = true; // the last shot plays the arms' Fire clip (no recoil file, or a hip shot with HipFireClip)
    glm::vec3 m_EyeLead{0.0f}, m_EyeLeadVel{0.0f}; // the camera to the hip hold's eye (world), see EyeLeadFrequency
    bool m_HaveEyeLead = false;
    // Gun feel: the recoil (feel.recoil): its tuning, the solver, the semi shot's release timer and the climb not yet
    // taken by the view.
    RecoilAnimData m_RecoilData;
    bool m_HasRecoil = false;
    RecoilAnimation m_Recoil;
    std::mt19937 m_Rng{0x5eed};
    std::mt19937 m_ShotRng{0x5e11}; // the pellets' spread
    std::vector<WeaponHit> m_Hits;
    // Spent cases: thrown this step, the hulls still in the gun (an event-ejected gun's), the next chamber (Origins).
    void Eject(const Frame& f, bool live = false);
    std::vector<CasingSpawn> m_Ejections;
    int m_Spent = 0, m_EjectSlot = 0;
    bool m_EjectWarned = false;
    std::mt19937 m_EjectRng{0xca5e};
    float m_SemiRelease = -1.0f;
    float m_SinceShot = 1e9f; // s since a round last came out (held auto recoil stops when they stop)
    bool m_PutAway = false;   // holstered last step (its recoil and shake are cleared once, as it goes away)
    glm::vec2 m_ViewKick{0.0f};
    float m_Zoom = 0.0f, m_ZoomRate = 0.0f;
    WeaponSwayAsset m_SwayData;
    bool m_HasSway = false;
    WeaponSway m_Sway;
    CameraShakeAsset m_ShakeData;
    bool m_HasShake = false;
    CameraShakeState m_Shake;
    CameraEffectPose m_ShakePose;
    MuzzleFxAsset m_MuzzleData;
    bool m_HasMuzzleFx = false;
    MuzzleFx m_MuzzleFx;
    Tracers m_Tracers;
    glm::mat4 RecoilKick(const glm::mat4& rigInCamera) const; // the gun-model kick, in the camera's frame
    bool m_Holding = false;
    bool m_ScriptFire = false;
    std::string m_HoldAction;
    float m_HoldTime = 0.0f, m_HoldAim = 0.0f;

    bool m_Stepped = false; // Step ran and Present has not yet
    bool m_WantAim = false; // this step asked for the sights (Step decides, Present poses)
    glm::vec3 m_AimPoint{0.0f}, m_AimFrom{0.0f}, m_AimDir{0.0f, 0.0f, -1.0f};
    bool m_Blocked = false;
    glm::vec3 m_BlockedPoint{0.0f}, m_BlockedMuzzle{0.0f};
    glm::mat4 m_RigWorld{1.0f}, m_WeaponWorld{1.0f}, m_MuzzleWorld{1.0f}, m_WeaponWorldRig{1.0f};
    std::vector<WeaponShot> m_Shots;
};
