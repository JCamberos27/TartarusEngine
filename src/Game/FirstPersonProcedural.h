#pragma once

#include "Curve.h"
#include "RecoilAnimation.h"
#include "SwayModifier.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <json.hpp>

#include <random>
#include <string>
#include <vector>

struct AnimatorController;
struct AnimatorControllerComponent;

// Procedural first-person weapon animation, in the spirit of Kinemation's CAS: the animated
// pose plays as authored, and on top of it the GUN BONE is moved by a stack of procedural
// layers - recoil, sway, bob, breathing, an ADS aim offset, per-state pose offsets and lean -
// while two-bone IK keeps both hands on the gun (IK.h, IKRigComponent).
//
// Everything here is in CAMERA space: +X right, +Y up, +Z back toward the eye (the camera looks
// down -Z). Positions are metres, rotations are degrees as (pitch about X, yaw about Y, roll
// about Z); +pitch lifts the muzzle. FirstPersonPresentation converts the result to the arms
// rig's model space. Every number lives in the weapon definition (.fpsanim, "procedural").

// Default-shape builders, over 0..1 (also used to migrate pre-curve .fpsanim numbers).
// A recoil shot: a straight rise to `amplitude` at `peak`, then an exponential settle with time
// constant `tau`, ~0 by 1.
Curve FirstPersonKickCurve(float amplitude, float peak = 0.09f, float tau = 0.2f);
// amplitude * sin(2 pi cycles p + phase).
Curve FirstPersonSineCurve(float amplitude, float cycles = 1.0f, float phase = 0.0f);

struct FirstPersonCurve3 {
    Curve X, Y, Z;
    glm::vec3 Evaluate(float t) const { return {X.Evaluate(t), Y.Evaluate(t), Z.Evaluate(t)}; }
};

// Critically- (or under-) damped spring toward a moving target; the smoothing every layer uses.
struct FirstPersonSpring {
    float Frequency = 12.0f; // Hz: how fast it follows
    float Damping = 1.0f;    // 1 = no overshoot, < 1 = springy
};

// The pre-RecoilAnimData recoil tuning (.fpsanim "procedural.recoil" without "recoilAnimData", .recoil version 1). Read only
// on load, where RecoilAnimData::FromLegacy converts it: the solver it fed is retired.
struct LegacyRecoilSettings {
    // Seconds one shot's curves span; they are keyed over 0..1 of it.
    float Duration = 0.4f;
    // Per-shot shape. Rotation curves are degrees, position curves metres. Kickback is +Z (into
    // the shoulder).
    FirstPersonCurve3 Rotation; // pitch, yaw, roll
    FirstPersonCurve3 Position; // side, up, kickback
    // Each shot scales its curves by a random pick in [min, max] per channel, so no two shots
    // match. A negative min lets yaw/roll/side kick either way.
    glm::vec2 PitchRange{0.85f, 1.15f};
    glm::vec2 YawRange{-1.0f, 1.0f};
    glm::vec2 RollRange{-1.0f, 1.0f};
    glm::vec2 SideRange{-1.0f, 1.0f};
    glm::vec2 UpRange{0.9f, 1.1f};
    glm::vec2 KickRange{0.9f, 1.1f};
    // Runtime variety, so no two rounds - and no two bursts - leave the gun the same way:
    //  - KickSpread: each round's muzzle rise leaves at its own angle off straight up (degrees,
    //    normal sigma; KickBias shifts the mean, + = right), turning part of the pitch curve into
    //    yaw - and the camera punch with it - so the kick has a direction, not just a size.
    //  - TimeJitter: each round's curves play over Duration * [1 - j, 1 + j].
    //  - FirstShotScale: the first round of a burst kicks this much harder (the gun at rest).
    //  - Wander: full-auto aim drift sideways is a random walk (degrees sigma per round) that
    //    WanderReturn (0..1 per round) pulls back toward centre, so a burst meanders instead of
    //    climbing a straight line. BurstGrowth widens KickSpread and Wander per round of the
    //    burst (up to x BurstGrowthMax): the first rounds stay tight, a long burst gets away.
    float KickSpread = 0.0f;
    float KickBias = 0.0f;
    float TimeJitter = 0.0f;
    float FirstShotScale = 1.0f;
    float Wander = 0.0f;
    float WanderReturn = 0.3f;
    float BurstGrowth = 0.0f;
    float BurstGrowthMax = 1.0f;
    float HipScale = 0.6f;    // hip fire also plays the Fire clip, so the kick is smaller
    float AdsScale = 1.0f;
    glm::vec3 Pivot{0.0f, 0.0f, 0.0f}; // rotation centre, camera frame, relative to the gun bone
    glm::vec3 AdsPivot{0.0f};
    glm::vec3 AdsRotationScale{1.0f}, AdsPositionScale{1.0f};
    bool SustainedCurves = false;
    FirstPersonCurve3 SustainedRotation, SustainedPosition;
    float SustainedDuration = 0.4f;
    glm::vec2 NoiseSide{0.0f}, NoiseUp{0.0f};
    float NoiseAcceleration = 25.0f, NoiseDamping = 12.0f, NoiseAdsScale = 1.0f;
    float PushAmount = 0.0f, PushAcceleration = 20.0f, PushDamping = 10.0f;
    glm::vec2 SwayPitch{0.0f}, SwayYaw{0.0f};
    float SwayRoll = 0.0f, SwayAcceleration = 20.0f, SwayDamping = 10.0f, SwayAdsScale = 1.0f;
    glm::vec3 SwayPivot{0.0f};
    float PitchProgression = 0.0f, UpProgression = 0.0f;
    float ProgressionAcceleration = 20.0f, ProgressionDamping = 8.0f, ProgressionAdsScale = 1.0f;
    FirstPersonSpring Smoothing{22.0f, 0.7f};
    // Camera recoil: a view punch (degrees) that recovers on its own. Doesn't move where the
    // player aims, only what they see.
    Curve CameraPitch;
    Curve CameraYaw;
    glm::vec2 CameraYawRange{-1.0f, 1.0f};
    float CameraScale = 1.0f;
    // Smooths the punch (rounds' curves summed) so full auto reads as one rolling push instead
    // of a jolt per round. Frequency 0 = unsmoothed (the older behaviour).
    FirstPersonSpring CameraSmoothing{0.0f, 1.0f};
    // Aim climb: each round moves where the player actually aims (degrees, a random pick in
    // [min, max] scaled like the kick), unlike the camera punch above, which only moves what they
    // see. Once the trigger has rested AimRecoveryDelay seconds, AimRecovery (0..1) of the climb
    // eases back at AimRecoverySpeed degrees/second; the rest is the player's to pull down.
    glm::vec2 AimPitch{0.0f};
    glm::vec2 AimYaw{0.0f};
    float AimRecovery = 0.0f;
    float AimRecoveryDelay = 0.12f;
    float AimRecoverySpeed = 8.0f;
    // Attack rate per second, independently for pitch/yaw. Zero applies immediately.
    glm::vec2 AimSmoothing{40.0f};
    float AimAdsScale = 1.0f;
    // Camera shake: each round adds ShakeAmount of "trauma" (0..1, draining at ShakeDecay per
    // second); the view shakes by trauma^2 x ShakeMax degrees (pitch, yaw, roll) of smooth noise
    // at ShakeFrequency Hz. Squaring keeps a single round a tremor and lets full auto build into
    // a rattle. On top of the punch, and like it, never moves where the player aims.
    // ShakeAdsScale multiplies the visible shake with the sights up. ShakeAmount 0 = off.
    float ShakeAmount = 0.0f;
    glm::vec3 ShakeMax{0.4f, 0.4f, 1.0f};
    float ShakeFrequency = 20.0f;
    float ShakeDecay = 3.0f;
    float ShakeAdsScale = 0.6f;
    // Per-round camera extras, each a sprung impulse that snaps in and settles on its own: a
    // random roll either way (degrees) and an FOV pulse (degrees, + widens), both scaled by
    // ShakeAdsScale with the sights up. 0 = off.
    float CameraRoll = 0.3f;
    float FovPunch = 0.35f;
    FirstPersonSpring PunchSpring{9.0f, 0.55f};
    static LegacyRecoilSettings Defaults(); // the old defaults (kick curves), which a new weapon still starts from
    // Reads the old keys of a "recoil" object over `io` (unknown keys ignored) and checks them; false + error if invalid.
    static bool FromJson(const nlohmann::json& recoil, LegacyRecoilSettings& io, std::string* error = nullptr);
};

struct WeaponRecoilSettings {
    // The recoil: RecoilAnimation (RecoilAnimation.h) plays this. Old tuning arrives converted (LegacyRecoilSettings).
    RecoilAnimData Unity;
    bool Enabled = true;
    // Hip fire kicks procedurally, like ADS, instead of restarting the controller's Fire state
    // every round. Off plays the Fire clip (the older behaviour).
    bool HipProcedural = false;
    // Seconds the bolt takes to slam back and return each round (the weapon rig's BoltBone,
    // along the travel its Fire clip authors). 0 = no procedural bolt.
    float BoltCycle = 0.0f;
    std::string BoltBone = "bolt";
    // Explicit stroke in weapon model units. Zero retains optional clip measurement.
    glm::vec3 BoltTravel{0.0f};
};

// Shared, immutable tuning; all solver state belongs to WeaponProceduralState.
struct RecoilAsset {
    WeaponRecoilSettings Data = Defaults();
    static WeaponRecoilSettings Defaults();
    static bool FromJsonString(const std::string& text, RecoilAsset& out, std::string* error = nullptr);
    static bool LoadFile(const std::string& path, RecoilAsset& out, std::string* error = nullptr);
    std::string ToJsonString() const;
    bool SaveFile(const std::string& path) const;
};

// The weapon sway is the SwayModifier port (SwayModifier.h), applied by the presentation on the arms rig's IK pass.
struct WeaponSwaySettings {
    bool Enabled = true;
    SwayModifierSettings Unity;
};

// The camera bob's clock (WeaponCameraMotionSettings): one cycle = one stride (two steps). The gun bob itself is retired
// (weapon locomotion comes from the additive animation layer); old files' bob curves, scales and walkFullSpeed are ignored.
struct WeaponBobSettings {
    float WalkStride = 2.4f;       // metres per cycle
    float SprintStride = 3.4f;
    float Ease = 8.0f;             // 1/s fade in and out
};

struct WeaponBreathSettings {
    bool Enabled = true;
    float Period = 4.0f;           // seconds per breath
    FirstPersonCurve3 Position;    // metres, over 0..1 of a breath
    Curve Pitch;                   // degrees
    float HipScale = 1.0f;
    float AdsScale = 0.35f;
    // Organic drift on top of the breath: smooth noise per axis at DriftFrequency Hz, so the
    // idle never loops visibly. Metres (side, up, back) and degrees (pitch, yaw, roll).
    glm::vec3 DriftPosition{0.0004f, 0.0003f, 0.0f};
    glm::vec3 DriftRotation{0.10f, 0.14f, 0.18f};
    float DriftFrequency = 0.3f;
    // Exertion: sprinting winds the player. At full, the breath and drift are ExertionScale x
    // bigger and ExertionRate x faster; it builds over ExertionBuild seconds of sprint and fades
    // over ExertionRecover once they stop.
    float ExertionScale = 2.2f;
    float ExertionRate = 1.7f;
    float ExertionBuild = 4.0f;
    float ExertionRecover = 5.0f;
};

// Jumping and landing: in the air the gun lags against vertical speed (rising pulls it down,
// falling floats it up); landing kicks it down by the fall speed, and a spring brings it back.
struct WeaponJumpSettings {
    bool Enabled = true;
    float AirPosition = 0.003f;   // metres per m/s of vertical speed
    float AirPitch = 0.5f;        // degrees per m/s (rising dips the muzzle)
    float MaxPosition = 0.025f;
    float MaxPitch = 4.0f;
    float LandPosition = 0.005f;  // metres down per m/s of impact
    float LandPitch = 1.0f;       // degrees of muzzle dip per m/s
    float LandRoll = 0.5f;        // degrees per m/s, a random side each landing
    float MinImpact = 1.5f;       // m/s: softer touchdowns (steps, slopes) don't kick
    float MaxImpact = 12.0f;
    float AdsScale = 0.5f;
    FirstPersonSpring Spring{4.5f, 0.45f};
};

// The camera itself (what the whole view sees, never where the player aims): a head bob
// phase-locked to the gun bob's stride - down on each footfall (metres) and a roll once per
// stride (degrees) - a roll into strafes, and a dip on landing.
struct WeaponCameraMotionSettings {
    bool Enabled = true;
    glm::vec2 WalkBob{0.005f, 0.2f};   // height, roll at full walk
    glm::vec2 SprintBob{0.012f, 0.5f};
    float StrafeRoll = 0.3f;           // degrees per m/s of sideways speed, into the strafe
    float LandDip = 0.01f;             // metres per m/s of impact
    float LandPitch = 0.35f;           // degrees of nod per m/s
    float AdsScale = 0.4f;
    FirstPersonSpring Spring{5.0f, 0.55f};
};

// The body's own motion (FirstPersonBody: the eye against the feet - the gait's bob and sway, not the walk), on the gun and
// the view. The eye rides the body (Eye Ride), so the camera's bob alone is a pure shift, all but invisible against a far
// horizon. So the gun trails it like a carried weight - up as the body drops onto each foot, settling on a spring - and its
// muzzle tips with it; the view nods with the drop and takes a share of the shoulders' roll. Timed by the body, so the
// third-person arms (which hold the rig's gun) keep its steps.
struct WeaponBodyMotionSettings {
    bool Enabled = true;
    float Lag = 0.010f;        // metres the gun trails per m/s of the body's motion (up/down and sideways)
    float LagPitch = 2.0f;     // degrees of muzzle per m/s up/down (the body dropping tips the muzzle up)
    float LagRoll = 1.5f;      // degrees of gun roll per m/s sideways
    float MaxLag = 0.03f;      // metres
    float MaxAngle = 4.0f;     // degrees
    float CameraNod = 0.6f;    // degrees of view pitch per m/s up/down (dropping nods the view down)
    float CameraRoll = 0.08f;  // share of the shoulders' roll the view takes (0..1; the clips' shoulders roll ~10 deg a stride)
    float AdsScale = 0.03f;    // all of it, with the sights up (the aimed sight picture stays as steady as before)
    // First person's share of it (the gun and the view). The world body's gun takes all of it either way (the pose's
    // WorldBody*): its arms keep the body's steps. 0 = the first-person gun and view as before Body Motion (the owner,
    // 2026-11-28: moving armed in first person, "stiff as hell" with it).
    float ViewShare = 0.0f;
    FirstPersonSpring Spring{5.0f, 0.4f};
    // The view's nod follows on its own spring, critically damped: the body's motion is a frame difference, and a landing
    // or a crouch toggle jumps it in one frame - followed outright, the view stepped.
    FirstPersonSpring NodSpring{8.0f, 1.0f};
    float MaxNod = 1.5f;       // degrees: the nod's own cap (a gait's nod is under 1; a landing's frame jump is not a nod)
};

// Walls, in two stages. Something closer than Reach in front of the gun first slides it straight
// back, one for one, so the muzzle stops at the surface while the player can still aim (up to
// MaxRetract metres); past that, over TuckRange more metres, it tucks into a low ready (Position,
// Rotation: degrees, - pitch = muzzle down) - or a high ready (HighPosition, HighRotation) when
// what's in the way faces up (the top of a low wall, a table), or aside (SidePosition,
// SideRotation, for an obstruction on the right; mirrored for the left) when it's an edge beside
// the barrel (a corner, a door frame), so a peek keeps the gun up. Tucked past BlockAt (0..1), the
// gun won't fire and the sights drop. The driver probes from the eye and from ProbeOffset (the
// barrel: metres right, up of the eye) and takes the nearer hit.
struct WeaponObstructionSettings {
    bool Enabled = true;
    float Reach = 0.75f;               // metres from the eye to past the muzzle
    float MaxRetract = 0.12f;
    float TuckRange = 0.2f;
    glm::vec2 ProbeOffset{0.1f, -0.08f};
    glm::vec3 Position{0.015f, -0.015f, 0.05f};
    glm::vec3 Rotation{-12.0f, 14.0f, 16.0f};
    glm::vec3 HighPosition{0.0f, 0.02f, 0.04f};
    glm::vec3 HighRotation{20.0f, -6.0f, -10.0f};
    glm::vec3 SidePosition{-0.025f, -0.005f, 0.04f};
    glm::vec3 SideRotation{-3.0f, 16.0f, 8.0f};
    float BlockAt = 0.0f;              // 0 = never blocks (the default: tucked or peeking, it still fires)
    FirstPersonSpring Spring{8.0f, 1.0f};
};

struct WeaponAimSettings {
    // Added to the gun while sights are up (states tagged ADS), on top of the Aim clip. Zero
    // leaves the authored sight picture exactly as it is.
    glm::vec3 Position{0.0f};
    glm::vec3 Rotation{0.0f};
    // Added to the gun with the sights DOWN, faded out as they come up (by the ADS zoom, which
    // also counts a pump or reload carried on the sights): how the gun is carried
    // at the hip (a shotgun lower in the shoulder pocket, muzzle dipped, canted in). The arms
    // and gun move together (turned about the gun socket), so the hands stay on it in every clip,
    // and it's faded by the sights alone - never by the IK weight. The sight picture is untouched.
    glm::vec3 HipPosition{0.0f};
    glm::vec3 HipRotation{0.0f};
    float BlendTime = 0.18f;       // seconds in and out
    Curve Blend;                   // 0..1 easing over the blend
    // Absolute vs additive (per channel): 1 lays the offset on top of everything the stack has built (today's
    // behaviour); 0 places the gun at the offset outright, the other layers' motion fading out as the sights
    // come up. In between mixes the two.
    float PositionAdditive = 1.0f;
    float RotationAdditive = 1.0f;
    // Added to the offset while crouched (blended by the crouch input over CrouchBlendTime), sights up only.
    glm::vec3 CrouchPosition{0.0f};
    glm::vec3 CrouchRotation{0.0f};
    float CrouchBlendTime = 0.25f;
    // Camera vs weapon: the share (0..1) of the position offset applied by moving the view instead of the gun.
    // The sight picture on screen is the same; 0 = the gun moves alone (today).
    float CameraShare = 0.0f;
};

// The ADS offset's effect on one channel of the pose. `pose` is what the stack has built so far, `offset` the
// aim offset, `ads` 0..1, `additive` 0..1 (see WeaponAimSettings::PositionAdditive). Exposed for tests.
inline glm::vec3 BlendAdsChannel(const glm::vec3& pose, const glm::vec3& offset, float ads, float additive) {
    return pose * (1.0f - ads * (1.0f - additive)) + offset * ads;
}

// A pose tweak while a state (or any state with a tag) is playing - e.g. lower the gun and roll
// it in Sprint, or pull it in closer while walking.
struct WeaponStateOffset {
    std::string Match;             // state name or tag
    glm::vec3 Position{0.0f};
    glm::vec3 Rotation{0.0f};
    float BlendIn = 0.2f;
    float BlendOut = 0.25f;
};

// Locomotion clips play at a rate that follows the player's actual speed (the controller's Walk
// and Sprint states use the WalkRate / SprintRate parameters as their speed): rate 1 at the
// reference speed, slower below it.
struct WeaponLocomotionSettings {
    bool MatchSpeed = true;
    // m/s at which each clip plays at rate 1. 0 = the player's own full speed (the controller's
    // Move Speed, and Move Speed x Sprint Multiplier), so any scene's tuning plays at 1x.
    float WalkReference = 0.0f;
    float SprintReference = 0.0f;
    float MinRate = 0.6f;
    float MaxRate = 1.4f;
};

// Lean: the head swings over on an arc about a pivot at the waist - it rolls by Angle, moves
// Offset metres sideways and drops a little with it, the way a body leans - driven by a spring,
// so it eases out and settles. The gun rolls a little further into it on its own, slower spring,
// so it lags and settles after the head (less with the sights up).
struct WeaponLeanSettings {
    bool Enabled = true;
    float Angle = 14.0f;           // camera roll at full lean, degrees
    float Offset = 0.3f;           // camera side shift at full lean, metres
    float WeaponRoll = 4.0f;       // extra gun roll into the lean, degrees
    float WeaponRollAds = 0.5f;    // ... times this with the sights up
    FirstPersonSpring Spring{3.2f, 0.8f};
    FirstPersonSpring WeaponSpring{2.4f, 0.6f};
    bool WhileSprinting = false;   // off: sprinting straightens up
    // Corner peek (the only way the lean is driven): aiming with cover within PeekRange metres
    // straight ahead leans out around whichever side of it is open - only as far as it takes to
    // clear the edge (plus PeekMargin metres), up to Offset. The side is picked when the aim
    // starts and kept while it's held; releasing the aim comes back behind cover.
    bool CornerPeek = true;
    float PeekRange = 1.0f;
    float PeekMargin = 0.08f;
};

struct WeaponIKSettings {
    bool Enabled = true;
    std::string GunBone = "ik_hand_gun";
    std::string RightUpper = "upperarm_r", RightLower = "lowerarm_r", RightHand = "hand_r";
    std::string LeftUpper = "upperarm_l", LeftLower = "lowerarm_l", LeftHand = "hand_l";
    std::string OffTag = "IKOff";  // states with this tag play purely as authored
    // Off, or when the arms rig lacks any of the bones above: the procedural motion moves the
    // whole view model about the eye instead of the gun bone.
    float BlendTime = 0.12f;
    // Hand-vs-gun offsets: each hand's grip moved in the gun bone's frame, on top of the clip's grip.
    // Position in metres (x right, y up, z forward), rotation in degrees (pitch, yaw, roll). Zero = as authored.
    glm::vec3 RightHandPosition{0.0f}, RightHandRotation{0.0f};
    glm::vec3 LeftHandPosition{0.0f}, LeftHandRotation{0.0f};
    // Clip weight curves: float curves authored on the Animator Controller's states (AnimatorController::Curve)
    // scale the IK while that state plays, blended by the crossfade. A state with no such curve = 1, so
    // nothing changes until a curve is authored. The OffTag still works: it multiplies in.
    bool UseClipCurves = true;
    std::string CurveAll = "IK";               // the whole arm IK and the procedural motion it carries
    std::string CurveRightHand = "IK_RightHand";
    std::string CurveLeftHand = "IK_LeftHand";
    std::string CurveLook = "Look";            // the rig's look-at (when it has one)
};

// The clip weight curves' current values (each 0..1, 1 = no curve), read from `layer` of `ac`.
struct IKCurveWeights {
    float All = 1.0f, RightHand = 1.0f, LeftHand = 1.0f, Look = 1.0f;
};
IKCurveWeights SampleIKCurves(const WeaponIKSettings& ik, const AnimatorController& ctrl,
                              const AnimatorControllerComponent& ac, int layer = 0);

struct WeaponProceduralSettings {
    WeaponRecoilSettings Recoil;
    WeaponSwaySettings Sway;
    WeaponBobSettings Bob;
    WeaponBreathSettings Breath;
    WeaponJumpSettings Jump;
    WeaponCameraMotionSettings CameraMotion;
    WeaponBodyMotionSettings BodyMotion;
    WeaponObstructionSettings Obstruction;
    WeaponAimSettings Aim;
    std::vector<WeaponStateOffset> StateOffsets;
    WeaponLocomotionSettings Locomotion;
    WeaponLeanSettings Lean;
    WeaponIKSettings IK;

    // The AKS-74U tuning: every curve filled in.
    static WeaponProceduralSettings Defaults();
    nlohmann::json ToJson() const;
    // Reads over `out` (missing keys keep their current values). False + reason on bad data.
    static bool FromJson(const nlohmann::json& j, WeaponProceduralSettings& out, std::string* error);
};

// What the stack produces each frame.
struct WeaponProceduralPose {
    glm::vec3 Position{0.0f};      // gun bone, camera frame, metres
    glm::vec3 Rotation{0.0f};      // gun bone, degrees (pitch, yaw, roll)
    glm::vec3 Pivot{0.0f};         // rotation centre relative to the gun bone, camera frame
    glm::vec2 CameraKick{0.0f};    // view punch, degrees (pitch, yaw)
    glm::vec2 AimKick{0.0f};       // aim climb this frame, degrees (pitch, yaw) - apply once, keep
    float Bolt = 0.0f;             // 0..1 of the bolt's travel toward the rear
    float CameraRoll = 0.0f;       // lean + shake + head bob, degrees
    float AdsBlend = 0.0f;         // the sights' blend this frame: 0 at the hip, 1 aimed (Aim.Blend applied)
    float CameraSide = 0.0f;       // lean, metres along the camera's right
    glm::vec3 CameraOffset{0.0f};  // head bob + landing, camera frame, metres
    float FovKick = 0.0f;          // degrees added to the world FOV
    float Obstruction = 0.0f;      // 0..1, how far the gun is tucked off a wall (past the retract)
    // 0..1, eased toward 0 in states tagged OffTag: how much of the procedural motion (and the IK
    // carrying it) applies. IK.Enabled doesn't change it; that picks IK vs whole-view-model.
    float IKWeight = 1.0f;
    // The world body's gun only (FirstPersonPresentation::WorldRigCorrection): Body Motion's trail (as Position / Rotation,
    // all of it, whatever its View Share), and the camera bob's own dip (metres along the camera's up) and roll (degrees),
    // which the world gun leaves out (it rides the body's own motion instead: Eye Ride (world)).
    glm::vec3 WorldBodyPosition{0.0f}, WorldBodyRotation{0.0f};
    float CameraBobDip = 0.0f, CameraBobRoll = 0.0f;
    // ... and Body Motion's view nod and roll (degrees) that the first-person view left out (1 - View Share): the world body
    // takes them as the view did when it took all of them - its gun on the nodding view, its chest pitched with it.
    float WorldViewNod = 0.0f, WorldViewRoll = 0.0f;
    float WalkRate = 1.0f;         // for the controller's WalkRate / SprintRate parameters
    float SprintRate = 1.0f;

    glm::quat RotationQuat() const; // yaw * pitch * roll
};

struct WeaponProceduralInput {
    // The body's gait phase (0 = left foot down, 0.5 = right): the bob dips on the feet's own plants instead of a stride guess.
    bool HaveGaitPhase = false;
    float GaitPhase = 0.0f;
    // The camera bob's share: 0 while the camera rides a body's mocap head, which bobs as captured (FirstPersonBody::CameraRide).
    float CameraBobScale = 1.0f;
    // The body's own motion (FirstPersonBody::EyeMotion, in this frame: x right, y up, z back; m/s) and its shoulders' roll
    // about their slow average (radians, + = the left shoulder up), for Body Motion.
    glm::vec3 BodyVelocity{0.0f};
    float BodyRoll = 0.0f;
    float Dt = 0.0f;
    glm::vec3 Velocity{0.0f};      // camera frame, m/s (horizontal plane)
    float VerticalVelocity = 0.0f; // m/s, + up
    bool Grounded = true;
    float WallDistance = -1.0f;    // metres to whatever is in front of the gun (< 0 = nothing near)
    bool WallFacesUp = false;      // ... and its surface faces up (a table, a low wall's top)
    float WallSide = 0.0f;         // ... and its normal along the view's right: - = it's on the right
    bool Sprinting = false;
    bool Ads = false;              // the current state is tagged ADS
    bool IKOff = false;            // the current state is tagged IKOff (or hidden)
    float IKCurve = 1.0f;          // the clip's "IK" weight curve (IKCurveWeights::All); 1 = none
    float Lean = 0.0f;             // -1 left .. +1 right
    float Crouch = 0.0f;           // 0..1 crouched (for WeaponAimSettings::Crouch*)
    // The player's full walk and sprint speeds (m/s), for references left at 0.
    float WalkSpeed = 0.0f;
    float SprintSpeed = 0.0f;
    // The current state's name and tags, for StateOffsets.
    const std::string* StateName = nullptr;
    const std::vector<std::string>* StateTags = nullptr;
};

class WeaponProceduralState {
public:
    void Reset();
    // A round was fired: starts one recoil instance.
    // `cycleBolt` false when the weapon's Fire clip is already cycling the bolt itself.
    void OnShot(const WeaponProceduralSettings& s, bool ads, bool cycleBolt = true, float rpm = 600.0f,
                RecoilFireMode mode = RecoilFireMode::Semi, double unscaledTime = -1, float frameDt = -1);
    const WeaponProceduralPose& Update(const WeaponProceduralSettings& s, const WeaponProceduralInput& in);
    const WeaponProceduralPose& Pose() const { return m_Pose; }
    int ActiveShots() const { return m_Unity.IsPlaying() ? 1 : 0; }
    void Seed(unsigned seed) { m_Rng.seed(seed); }
    // The player's own aim input this frame, (pitch, yaw) degrees: pulling against the climb counts as compensation.
    void CompensateAim(glm::vec2 playerDelta) { m_Unity.UpdateDeltaInput({playerDelta.y, playerDelta.x}); }
    void EndBurst() { m_Unity.Stop(); }
    void SetFiring(bool firing) { if (!firing) m_Unity.Stop(); }
    glm::vec2 ConsumeAimKick() { const auto delta = m_Pose.AimKick; m_Pose.AimKick = glm::vec2(0.0f); return delta; }

private:
    RecoilAnimation m_Unity;
    float m_SemiRecoveryTime = -1.0f; // held semi trigger expires after the committed shot's cadence
    struct Spring3 {
        glm::vec3 X{0.0f}, V{0.0f};
        void Step(const glm::vec3& target, float dt, const FirstPersonSpring& sp);
    };

    float m_BoltTime = 1e9f;
    Spring3 m_JumpRot, m_JumpPos;      // air lag + landing kick
    Spring3 m_CamMotion;               // landing dip (y), nod (x), strafe roll (z)
    Spring3 m_BodyPos, m_BodyRot;      // Body Motion: the gun trailing the body
    Spring3 m_BodyNod;                 // ... and the view's nod (x)
    Spring3 m_Obstruct;                // retract (x), tuck (y), faces up (z)
    Spring3 m_ObstructSide;            // aside: -1 (on the left) .. 1 (on the right), in x
    double m_DriftTime = 0.0;          // drift noise clock (seconds x Hz)
    float m_Exertion = 0.0f;           // 0..1
    float m_CrouchAds = 0.0f;          // smoothed crouch input for the ADS pose
    bool m_WasGrounded = true;
    float m_AirVy = 0.0f;              // vertical speed last frame in the air
    // A landing's kick (the springs' velocity), fed in over kLandKickSpread seconds: the gun's, and the camera's dip and nod.
    // Fed as a raised cosine (eased in and out, LandKickShare): fed evenly over 0.15 s, the push switched on and off at its
    // ends and the gun's turn stepped there (0.55 degrees a frame at an ordinary jump's landing).
    static constexpr float kLandKickSpread = 0.2f;
    // The share of the kick fed this frame, with `left` seconds of the spread still to go.
    static float LandKickShare(float left, float dt);
    // The spread kick's scale for the one-frame kick's depth, on one axis of a spring at x0 moving at v0 (its in-air target
    // `air` let go from blend `airBlend`, as Update does).
    static float LandSpreadGain(const FirstPersonSpring& sp, float dt, float x0, float v0, float k, float air = 0.0f, float airBlend = 0.0f);
    glm::vec3 m_LandPosKick{0.0f}, m_LandRotKick{0.0f}, m_CamLandKick{0.0f};
    float m_LandLeft = 0.0f, m_CamLandLeft = 0.0f;
    // The in-air lag's target eased in at take-off and out at touchdown over kLandKickSpread (0 = on the ground, 1 = in the
    // air; smoothstepped), from the last in-air target.
    float m_AirBlend = 0.0f;
    glm::vec3 m_AirPos{0.0f}, m_AirRot{0.0f};
    float m_BobSprint = 0.0f, m_BobPhase = 0.0f;
    float m_CamBobWeight = 0.0f; // the camera bob's weight (Camera Motion)
    float m_BreathPhase = 0.0f;
    float m_Ads = 0.0f;            // 0..1 linear, eased by Aim.Blend
    Spring3 m_Lean;                // x: the head's lean (-1..1), y: the gun's roll lag (-1..1)
    float m_IK = 1.0f;
    std::vector<float> m_StateWeights;
    WeaponProceduralPose m_Pose;
    std::mt19937 m_Rng{0x5eedu};
};
