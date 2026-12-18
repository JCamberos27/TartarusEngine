#pragma once
// A weapon as data: one JSON file per weapon (project/weapons/<id>.weapon.json) holds everything the game needs to know
// about it - what it is, what it is made of, where it attaches, how it fires, and the timeline of every action it can
// play. Code never names a weapon; a new gun of an existing class (a pistol next to the rifle) is a new file plus its
// clips.
//
// ---- Action timelines (the FP/TP sync contract) ------------------------------------------------------------------------
// Each action (fire, tac_reload, empty_reload, draw, holster, inspect, ...) has a duration and named event times in
// seconds: the AUTHORITATIVE timeline. Gameplay happens on it (WeaponActionTimeline): the magazine refills at
// ammo_refill, a round is chambered at chamber, the shot leaves at shot. The clips that show the action - the first-
// person arms + weapon clips now, the third-person body clips later - each carry their own times for the same named
// events (measured from the clip: ClipEventExtraction.h), and are time-warped piecewise linearly so their events land
// exactly on the timeline's (WeaponTimeWarp.h). The two views can't drift: mag_in is the same instant in both.
//
// ---- Weapon classes -----------------------------------------------------------------------------------------------------
// The class picks the rules that differ between kinds of gun, never per-weapon code:
//   rifle, pistol  - magazine reload: tac_reload (rounds left) and empty_reload (dry), the mag refilled at ammo_refill,
//                    and an empty reload's chamber event loads the first round
//   shotgun        - per-round reload: reload_start, then reload_loop once per round (its round_in loads one), then
//                    reload_end. Optional: reload_start_empty (used when the chamber is empty: its round_in loads the
//                    chamber) and reload_loop_end (the last round in and back to ready in one: no reload_end after it).
//                    The trigger during the reload finishes the round in hand, then reload_end.
//
// ---- Cycling ------------------------------------------------------------------------------------------------------------
//   self (default) - the shot strips the next round into the chamber
//   pump           - the shot leaves the chamber empty; the pump action follows every fire (its chamber event loads the
//                    next round from the tube), and the trigger on an empty chamber pumps
// Rotations are Euler degrees applied Y, then X, then Z (the engine's TransformComponent convention).
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include "Tracers.h"

#include <string>
#include <vector>

enum class WeaponClass { Rifle, Shotgun, Pistol };
enum class WeaponFireMode { Semi, Auto };
enum class WeaponHolsterSlot { BackPrimary, BackSecondary, Hip };
enum class WeaponReloadKind { Magazine, PerRound };
enum class WeaponCycle { Self, Pump };

const char* WeaponClassName(WeaponClass c);
const char* WeaponFireModeName(WeaponFireMode m);
const char* WeaponHolsterSlotName(WeaponHolsterSlot s);
const char* WeaponCycleName(WeaponCycle c);
// The reload rule a class uses (see the top of this file).
WeaponReloadKind WeaponReloadKindFor(WeaponClass c);

// A transform as the data writes it: metres, Y-X-Z Euler degrees, scale.
struct WeaponTRS {
    glm::vec3 Position{0.0f};
    glm::vec3 Rotation{0.0f};
    glm::vec3 Scale{1.0f};
    glm::mat4 Matrix() const;
};

// A point on a rig: a bone (node) of it and an offset in that bone's frame.
struct WeaponSocket {
    std::string Bone;
    WeaponTRS Offset;
};

// A part fitted to the gun that the player puts on and takes off (a suppressor): its own models, carried on a bone of the
// weapon rig. Mount: where its origin sits in the weapon model's space at the rig's bind pose (the frame the part was
// fitted in); it then follows Bone as the clips move it.
struct WeaponAttachment {
    std::string Id;
    std::string Name;           // as the player sees it
    std::string Slot = "muzzle"; // one per slot is on at a time
    std::vector<std::string> Models;
    std::string Bone;           // the weapon rig's bone it rides
    WeaponTRS Mount;            // its origin in the weapon model's space (bind pose)
    // Muzzle slot: where the bore leaves the part, in its own frame (shots, the flash and tracers start there instead).
    glm::vec3 Exit{0.0f};
    std::vector<std::string> HideBones; // the gun's parts it replaces (their skin is hidden while it is on)
    float FlashScale = 1.0f;    // the muzzle flash's size while it is on (a part without MuzzleFx of its own)
    // A .muzzlefx: what leaves the bore while it is on, in place of the gun's own bore bursts and light (a suppressor's
    // smoke and no flash). The gun's chamber bursts still play. Empty: the gun's own, at FlashScale.
    std::string MuzzleFx;
    std::string ShotSound;      // the shot's sound event while it is on, after "weapon.<id>." (empty: the gun's own)
};

struct WeaponEvent {
    std::string Name;
    float Time = 0.0f; // seconds from the action's (or clip's) start
};

// A clip's own marks: the time each named event happens at in the clip itself (seconds of the clip).
struct WeaponClipTiming {
    float Length = 0.0f; // the clip's length (s); 0 = take it from the loaded clip
    std::vector<WeaponEvent> Events;
};

// What shows an action in first person: the arms clip and the weapon rig's clip (either may be empty; the two are one
// take, the same length), and the times of the timeline's events inside them.
struct WeaponFirstPersonClips {
    std::string Arms;
    std::string Weapon;
    // The fire only: the weapon clip of the round that leaves the gun empty (none in the magazine or the chamber), in
    // place of Weapon. Its last frame is the gun's pose while it stays empty (a pistol's slide locked back) until an
    // action's own weapon clip takes over (the empty reload's starts there).
    std::string LastShotWeapon;
    WeaponClipTiming Timing;
    // A per-round reload's part that loads a round: the round (sockets.shellBone) in the left hand's frame as the
    // first-person clip holds it at round_in (measured off that clip). Third person, the round rides the hand so.
    bool HasShellInHand = false;
    WeaponTRS ShellInHand;
};

// Third person: a clip id from the animation library and its event times, standing and (optionally) crouched. Two
// actions may name the same clip (the AK's tac and empty reloads share one third-person reload): each warps it onto
// its own timeline. ClipLength may stop short of the clip's end (a draw's settle, a holster's arm coming back): that
// much is warped onto the action and the body plays the rest at its own pace once the action is over. Clip events the
// timeline doesn't name are the body's own marks (grab: the hand takes the gun off the back; release: it lets go).
struct WeaponThirdPersonClips {
    std::string Body;
    WeaponClipTiming Timing;
    std::string CrouchBody; // empty: Body crouched too
    WeaponClipTiming CrouchTiming;
    // The clip carries the gun on thirdPerson.actionAttach (a hand), not on the attach bone: a set authored for this gun
    // on its own hand (the 870's reloads), played over clips that carry it on ik_hand_gun.
    bool OnHand = false;
    // The round in the body's left hand (a hand frame, m), where the body's own clip holds it otherwise than the
    // first-person clip does (firstPerson.shellInHand): the round rides the hand by it, and the hand isn't taken onto the
    // first-person round's path into the gun (the body's clip carries the round in itself).
    bool HasShellInHand = false;
    WeaponTRS ShellInHand;
    // The body's clip has the left hand where it belongs on the gun all through (authored on this gun: the 870's
    // reloads): the hand is held to the clip's own hand in the gun's frame, not let go to the body's clip where it nears
    // the grip (the body's gun is not where the clip's is: the clip's hand then cuts through it), and the clip's fingers.
    bool LeftHandOnGun = false;
    const std::string& BodyFor(bool crouched) const { return crouched && !CrouchBody.empty() ? CrouchBody : Body; }
    const WeaponClipTiming& TimingFor(bool crouched) const { return crouched && !CrouchBody.empty() ? CrouchTiming : Timing; }
};

struct WeaponAction {
    std::string Id;
    float Duration = 0.0f;
    std::vector<WeaponEvent> Events; // sorted by time
    // Its sound cues (action seconds, sorted): each plays "weapon.<gun id>.<name>" with its recording's sync point (the
    // click, the clack) on that instant, measured off the first-person clips' contacts. An action with cues is heard
    // through them alone: its events and its start play nothing of their own. Sound only; nothing in the game reads them.
    std::vector<WeaponEvent> Sounds;
    WeaponFirstPersonClips FirstPerson;
    WeaponThirdPersonClips ThirdPerson;
    // The sights may stay up through it; with them up the first-person arms show it as its motion (frames against its
    // first) on top of the aim pose. Default: fire only.
    bool Aimable = false;
    // A fidget (the regrip): the hands' own idle business. It plays by itself after a while standing idle
    // (WeaponController), and anything the player does (the trigger, the sights, a reload, moving) cuts it short.
    bool Fidget = false;
    // The first-person right hand stays on the grip through it (the clip's own hand is put back on the gun): for a clip
    // whose hand drifts off the gun it should hold (a melee swung by the grip).
    bool KeepGrip = false;
    // Only in first person (the inspect, the mag check): third person can't start it, and going to third person cuts
    // one short. It has no third-person clip.
    bool FirstPersonOnly = false;

    const WeaponEvent* FindEvent(const std::string& name) const;
};

struct WeaponFire {
    float Rpm = 600.0f;
    std::vector<WeaponFireMode> Modes{WeaponFireMode::Semi}; // the first is the default
    int Magazine = 30;     // rounds a full magazine (or tube) holds
    bool Chamber = true;   // a round can sit in the chamber on top of a full magazine (30 + 1)
    // A revolver: the rounds sit in a cylinder that stays on the gun, so its reload has no magazine bone to carry
    // (mag_out / mag_in are the crane swinging out and back; the weapon clip moves the cylinder and the rounds).
    bool Cylinder = false;
    float Range = 400.0f;  // m, the shot's ray
    WeaponCycle Cycle = WeaponCycle::Self; // how the next round gets into the chamber (see Cycling above)
    // A pump gun: the pump starts CycleDelay seconds after the shot, cutting the fire action short (0: once it ends).
    float CycleDelay = 0.0f;
    // A double-action revolver: s from the press to the round, the trigger drawing the hammer back and turning the
    // cylinder, the round leaving as the hammer falls (0: it leaves on the press). A press is a whole pull: it goes on to
    // the shot (a dry click with the cylinder empty) unless an action takes the gun first.
    float DoubleActionPull = 0.0f;
    // A round is Pellets rays (a shotgun's shot), each inside a cone of SpreadHip / SpreadAim degrees (its half angle;
    // the hip's whenever the sights aren't up) about the line to the crosshair. 1 with no spread: dead on.
    int Pellets = 1;
    float SpreadHip = 0.0f, SpreadAim = 0.0f;
    // The shove a round gives the dynamic body it strikes: Impulse N*s at the hit (so it spins as well as flies), its
    // velocity change capped at MaxPushSpeed m/s (a light prop doesn't rocket off). A shotgun's pellets share it.
    float Impulse = 0.0f, MaxPushSpeed = 8.0f;
    float HoleRadius = 0.004f; // m: the hole a round (a pellet) leaves; game-sized, so it reads past a few metres
    WeaponTracer Tracer;           // fire.tracer: every round's (pellet's) streak (Tracers.h)
    WeaponBallistics Ballistics;   // fire.ballistics: the round in flight (a pellet's own), as its tracer flies
    // What a hit on a character costs it: Damage per round (per pellet), x Head / Limb by where it lands, scaled from
    // 1 at FalloffStart metres to FalloffMin at FalloffEnd and beyond. Nothing takes damage yet: kept in the data.
    float Damage = 34.0f, HeadMultiplier = 3.0f, LimbMultiplier = 0.75f;
    float FalloffStart = 25.0f, FalloffEnd = 60.0f, FalloffMin = 0.6f;
    // The damage one pellet does at `distance` metres, before the head / limb multiplier.
    float DamageAt(float distance) const;
    float CycleSeconds() const { return Rpm > 0.0f ? 60.0f / Rpm : 0.0f; }
};

// Gun feel: the tuning files the shot's look and feel come from (project-relative; empty: none).
struct WeaponFeel {
    std::string Recoil;      // a .recoil file: the gun-model kick and the camera climb (WeaponRecoil.h)
    std::string CameraShake; // a .camerashake file: the per-shot camera shake
    std::string MuzzleFx;    // a .muzzlefx file: the flash, smoke and light per shot (MuzzleFx.h)
    std::string Sway;        // a .sway file: the gun's sway (look, movement) and breathing (WeaponSway.h)
};

// Spent cases: what comes out of the port and how (the old .fpsanim's eject block). Origin and Direction are in the
// weapon model's Bone frame as posed; On is "shot" (one a round, as it fires) or an action event's name (one each time
// it fires, when a spent case is in the chamber: the 870's pump_back). Origins, when given, are one per chamber,
// taken in turn (a revolver's cylinder).
struct WeaponEject {
    bool Enabled = false;
    std::string Model, Material;
    std::string LiveModel; // a revolver's unfired rounds, dumped with the hulls (empty: only the spent come out)
    std::string Bone = "root";
    std::string On = "shot";
    glm::vec3 Origin{0.0f};
    std::vector<glm::vec3> Origins;
    glm::vec3 Direction{1.0f, 0.0f, 0.0f};
    float Speed = 3.0f;       // m/s, on top of the player's own
    float SpeedJitter = 0.15f; // +- that fraction
    float Spread = 10.0f;     // degrees: the cone about Direction
    float Spin = 20.0f;       // rad/s end over end
};

// The first-person view: how the arms rig hangs off the camera, how the gun sits in the hands, and the sights.
struct WeaponFirstPersonView {
    // The rig is placed so its AnchorBone (posed this frame; plus the eye's offset from it, measured from the aim pose's
    // sight line when there is a Sight) sits on the camera, turned by View.Rotation (the arms
    // FBX's axes to the camera's: -Z forward) and moved by View.Position in the camera's frame (x right, y up, z back).
    std::string AnchorBone = "head";
    WeaponTRS View;
    // The camera the first-person clips were authored through, in AnchorBone's frame (-Z forward, +Y up): when set
    // the rig is placed so this camera, riding the posed anchor, is the game camera (the view is the clips' own, 1:1).
    // View and the sight-derived eye are then not used for the hip hold.
    bool HasCamera = false;
    WeaponTRS Camera;
    // One body: the body's shoulders against the rig's (as Camera puts them) at rest, hip, standing (m; x right, y up,
    // z forward, the view's yaw frame). The chest anchor carries only the difference from this, so at rest the view is
    // the authored one. Unset = PlayerBody::FirstPersonAnchorFraming.
    bool HasBodyFraming = false;
    glm::vec3 BodyFraming{0.0f};
    // The pre-overhaul hold (hipFraming): the arms' AnchorBone, as posed, pinned on the camera, turned by View.Rotation
    // then HipFramingRotation (degrees, Euler YXZ) and moved by HipFramingOffset in the camera's frame (x right, y up,
    // z back), from the camera itself (no eye spring, no chest anchor). Camera and BodyFraming are then not used at the
    // hip; the sights still come up to the camera. FirstPersonWeapon::OldFraming switches it off (A/B).
    bool HasHipFraming = false;
    glm::vec3 HipFramingOffset{0.0f}, HipFramingRotation{0.0f};
    // The arms and gun drawn at their own vertical FOV (degrees; 0 = the world's), narrowed by AimViewModelZoom with
    // the sights up (the old view-model pass: 50, x1.1).
    float ViewModelFov = 0.0f;
    float AimViewModelZoom = 1.0f;
    // The weapon model rides the arms rig: weapon bone `WeaponRoot` lands on arms bone `Socket` through `Mount`.
    std::string Socket = "ik_hand_gun";
    std::string WeaponRoot = "root";
    WeaponTRS Mount;
    std::string IdleClip;  // the arms' idle loop (the weapon rig keeps its bind pose)
    std::string AimClip;   // the sights-up pose (its first frame)
    // The eye point on the sight line, on a weapon bone: with the sights up this frame (in the aim pose) is the
    // camera, so its -Z runs down the sights and its +Y is up. No bone = the sights-up pose hangs off the anchor too.
    WeaponSocket Sight;
    float AimBlendTime = 0.18f;   // s into / out of the sights
    float AimFovScale = 0.9f;     // the camera's FOV times this with the sights up (when AimZoom is 0)
    // The old sights' zoom: the world magnified AimZoom times (in view width, so the mouse slows by as much), eased by a
    // critically damped spring settled in about AimZoomTime. 0: AimFovScale instead.
    float AimZoom = 0.0f;
    float AimZoomTime = 0.18f;
    glm::vec3 AimViewOffset{0.0f};// the rig's extra move in the camera's frame with the sights up (a fine trim)
    // Weapon bones that only show while the left hand is within GrabDistance of them (a spare magazine parked at the
    // pouch outside a reload).
    std::vector<std::string> SpareMagazineBones;
    float SpareMagazineGrabDistance = 0.21f;
    // A small, data-driven kick on top of the clips. Zero = off: the clips play exactly as authored.
    float RecoilKickDegrees = 0.0f; // each shot tips the view model up this much, easing back
    // With a recoil file the shot is the solver's alone: the Fire clip's arms are not shown (its weapon clip, the bolt or
    // slide, still plays). HipFireClip: hip shots play the arms' Fire clip instead, and the solver only kicks sights-up
    // shots (the old revolver's rule).
    bool HipFireClip = false;
    // The arms while the player moves (FirstPersonWeapon::Movement), over the idle, at the clips' own pace: Walk loops
    // while walking; on the faster gaits SprintIn plays once, then Sprint loops, and SprintOut plays once on the way
    // back. An action (fire, reload, ...) or the sights take the arms back over BlendTime. Every clip is optional:
    // without one, that movement shows the idle.
    struct Movement {
        std::string WalkClip;
        std::string SprintInClip, SprintClip, SprintOutClip;
        float BlendTime = 0.2f; // s, between the clips and in / out of the movement
        // Walking in the sights: this share of the walk clip's motion (about its own average pose, so the sights keep
        // their place on average) over the aim pose, so the gun and hands step with the walk (0: the sights hold still).
        float AdsWalkScale = 0.6f;
        // In step with the legs: each loop's step dip lands this share of a stride after a footfall (-0.5..0.5), so the
        // gun dips with the camera's own dip: the head is lowest a little after the foot lands and the eye follows it a
        // little behind (measured in the fp locomotion shots: 0.25 of a step at a walk, 0.33-0.36 at a jog and run).
        float PhaseOffset = 0.15f;
    } Move;
};

struct WeaponDefinition {
    int Version = 1;
    std::string Id;
    std::string DisplayName;
    // The cartridge it fires ("5.45x39", "9x18", ".38 Special", "12 Gauge"): an ammo box of the same caliber fills it.
    std::string Caliber;
    // Parts the player can fit (Toggle Suppressor): none is on when the gun is first drawn.
    std::vector<WeaponAttachment> Attachments;
    const WeaponAttachment* FindAttachmentInSlot(const std::string& slot) const {
        for (const WeaponAttachment& a : Attachments)
            if (a.Slot == slot) return &a;
        return nullptr;
    }
    WeaponClass Class = WeaponClass::Rifle;
    std::string WeaponModel;
    std::string ArmsModel;
    // Third person: the gun on the body's ik_hand_gun bone (Bone + Offset), on the back (or hip) while holstered.
    WeaponSocket ThirdPersonAttach;
    // Where the actions marked onHand carry the gun (a hand bone and the gun root's offset on it); empty bone: none.
    WeaponSocket ThirdPersonActionAttach;
    // Aimed, the gun rides this far (m) from where the clips carry it, in its sights' frame: x right, y up, z back.
    // The rifle clips hold the stock on the middle of the chest, under the face; moved up and out, it sits in the right
    // shoulder with the sights under the right eye, and the cheek weld tilts the head the rest of the way.
    glm::vec3 ThirdPersonAimOffset{0.0f};
    // Aimed, the cheek comes down onto the stock (the head and upper chest bend so the eye is on the sights). Only for
    // clips that shoulder the gun: a hold at the chest leaves the sights out of the neck's reach.
    bool ThirdPersonCheekWeld = false;
    // The welded eye held this far (m) over the sights' line (thirdPerson.cheekLift): the 870's line sits low over its comb,
    // and an eye pulled onto it took the jaw 10-25 mm into the stock.
    float ThirdPersonCheekLift = 0.0f;
    // Crouched and aimed, the chest straightened up to this many degrees (thirdPerson.crouchUpright; < 0: the standing
    // cap). The 870 crouched at the full cap pushed its butt 47 mm out of the pocket.
    float ThirdPersonCrouchUpright = -1.0f;
    // The third-person left hand moved on its grip, in the gun root's frame (m): the first-person grip holds a long fore-end
    // where the view wants it (the 870's pump at its front end), past where the body's arm reaches it bent.
    glm::vec3 ThirdPersonLeftHandShift{0.0f};
    // The body's left hand on its grip (thirdPerson.leftHand), fitted to the body's own hand mesh on this gun: the hand in
    // the grip bone's frame (m) and each finger's turn in the hand's frame. Replaces the first-person grip's hand and
    // fingers on the body (the arms rig's hand is another size: its grip closed the body's fingers 5 mm into the 870's
    // fore-end), and leftHandShift with it.
    struct ThirdPersonHand {
        bool Valid = false;
        bool HasPose = false; // position given (else the first-person grip's hand, the fingers only)
        glm::vec3 Position{0.0f};
        glm::quat Rotation{1.0f, 0.0f, 0.0f, 0.0f};
        std::vector<std::pair<std::string, glm::quat>> Fingers; // bone, turn in the hand's frame
        // Aimed (the gun shouldered), these fingers (of Fingers) blended to these turns instead: the index into the
        // trigger guard on a gun whose hip grip lays it along the receiver.
        std::vector<std::pair<std::string, glm::quat>> AimFingers;
    };
    ThirdPersonHand ThirdPersonLeftHand;
    // The body's right hand on this gun (thirdPerson.rightHand): its move off the first-person grip's place, in the hand's
    // own frame (m, and a turn), and its fingers' turns over that grip's (made on the arms rig's smaller hand, the grip
    // closed the body's palm and thumb 12-17 mm into the guns' grips).
    ThirdPersonHand ThirdPersonRightHand;
    // Aimed, the gun rolled about its sights' line so they are level (the clips hold it canted).
    bool ThirdPersonLevelSights = false;
    // The body's hold layer (the gun's own set's hip idle and sprint carry) carries the gun on actionAttach, as the
    // onHand actions do: that set's gun bone doesn't hold this gun (the 870's put it across the chest, the arms after it).
    bool ThirdPersonHoldOnHand = false;
    // The body's hold layer carries the gun on the right hand at the gun's own grip (thirdPerson.rightHand), for a hold
    // clip from a pack whose gun bone doesn't follow its hands (the AK's sprint carry: EPC's ik_hand_gun drifts 31 cm off
    // the hand). An action that carries the gun itself still wins.
    bool ThirdPersonHoldOnGrip = false;
    // thirdPerson.drawLeftEase: the draw's left hand eased onto the gun after its clip hands over, from wherever the clip
    // left it (false: onto the grip in the step the clip ends, unless an ease was already under way). The rifle's equip
    // take ends with the left hand free under the receiver: on the 870's pump it went 11 cm in one step.
    bool ThirdPersonDrawLeftEase = false;
    // The butt (thirdPerson.butt) kept in the body's shoulder pocket whenever the gun is in hand, at the hip and aimed
    // (eased out through an action with its own hold of the gun): the clips held it on the chest, under the face.
    bool ThirdPersonStockToShoulder = false;
    // thirdPerson.stockInCarry: the stock kept in the pocket through the relaxed carry too (false: only in the aim stance,
    // aimed or a hip shot; the carry is the clip's own, so the draw hands over to it with nothing moving after).
    bool ThirdPersonStockInCarry = true;
    // The gun kept out of the body's torso while in hand (thirdPerson.torsoGuard; on unless false): moved out along the
    // chest's forward by what its shape (from its mesh) overlaps the torso's skinned surface.
    bool ThirdPersonTorsoGuard = true;
    // The guard at the hip too (thirdPerson.torsoGuardHip; on unless false). Off, it comes in only as the gun is raised
    // (with the shoulder weight): a gun whose hip clip buries the stock in the body (the 870's) would have to be moved
    // so far (an 8 cm push, or a turn that bends the right wrist 25-30 degrees off its grip) that the hold reads wrong.
    bool ThirdPersonTorsoGuardHip = true;
    // The butt pad's middle in the sights' frame (m: right, up, back; 0 = not given). Measured against the shoulder only
    // (rifle_frames.csv), to place the gun with aimOffset.
    glm::vec3 ThirdPersonButt{0.0f};
    WeaponHolsterSlot HolsterSlot = WeaponHolsterSlot::BackPrimary;
    WeaponSocket Holster; // the body bone it rides holstered, and its offset there
    // thirdPerson.holster.sling: slung flat across the back instead (the offset is worked out at spawn, from the body's
    // bind pose): the gun on its side against the back, the muzzle down and toward the left at HolsterSlingTilt degrees
    // from straight down, the pistol grip toward the right hip, the right hand's grip at HolsterSlingGrip (m, the body's
    // right / up / forward from its origin at bind).
    bool HolsterSling = false;
    glm::vec3 HolsterSlingGrip{0.0f};
    float HolsterSlingTilt = 35.0f;
    // Slung, a folding stock folded (thirdPerson.holster.sling.fold): the node turned 180 degrees about the sights' up
    // around a hinge HolsterSlingFoldSide m to the gun's left of its origin, so it lies along the left of the receiver
    // (it stood up over the shoulder, unfolded). Eased over the holster and the draw.
    std::string HolsterSlingFoldNode;
    float HolsterSlingFoldSide = 0.025f;
    // Sockets on the weapon rig.
    WeaponSocket LeftHandGrip;
    WeaponSocket Muzzle;  // the muzzle point; the bore leaves along the socket frame's -Z axis
    std::string MagazineBone;
    // The round the left hand loads (a per-round reload's shell; optional): third person it rides the hand from when
    // the weapon rig's clip takes it out until round_in, and stays hidden in the gun otherwise.
    std::string ShellBone;
    WeaponFire Fire;
    WeaponFeel Feel;
    WeaponEject Eject;
    WeaponFirstPersonView FirstPerson;
    std::vector<WeaponAction> Actions;

    const WeaponAction* FindAction(const std::string& id) const;
    WeaponReloadKind ReloadKind() const { return WeaponReloadKindFor(Class); }

    // Parses and validates (Validate). On failure `out` is left unchanged and `error` says what is wrong, naming the
    // field.
    static bool FromJsonString(const std::string& text, WeaponDefinition& out, std::string& error);
    static bool LoadFile(const std::string& path, WeaponDefinition& out, std::string& error);
    std::string ToJsonString() const;

    // The rules every weapon file must meet: an id and both models, a positive rpm and magazine, the actions its class
    // needs with their required events in a sensible order, every event inside its action, clip event times inside the
    // clip, and the events a clip shares with the timeline in the same order (so the warp is monotonic).
    bool Validate(std::string& error) const;
};

// The actions and events each reload rule needs (Validate checks them).
struct WeaponActionRequirement {
    const char* Action;
    std::vector<const char*> Events;
};
std::vector<WeaponActionRequirement> WeaponRequiredActions(WeaponClass c);
