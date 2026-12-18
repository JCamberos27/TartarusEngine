#include "ComponentRegistryInternal.h"

#include "Components.h"
#include "ReflectAttributes.h" // vInspector attributes (Attr)

#include <IconsFontAwesome6.h>

#include <algorithm>
#include <cstring>
#include <iterator>
#include <random>

namespace ComponentRegistry {

// Light flicker / circuits / switches, openables, the first-person controller.
void RegisterGameplayComponents() {
    using T = ReflectFieldType;

    {
        ReflectComponent m;
        m.Name = "Light Flicker"; m.Icon = ICON_FA_LIGHTBULB; m.Category = "Rendering";
        m.Tooltip = "Flickers the Light on this object while playing: a fluorescent tube's stutters, a TV's shifting glow, or a candle's shimmer.";
        m.Fields = {
            { "Mode", T::Enum, TARTARUS_REFLECT_FIELD(LightFlickerComponent, Mode), 0.0f,
              "Fluorescent: steady with bursts of off/on stutters. Tv: shifting brightness and tint. Candle: fast small noise." },
            { "Min Interval", T::Float, TARTARUS_REFLECT_FIELD(LightFlickerComponent, MinInterval), 0.05f,
              "Shortest wait between events, seconds (Fluorescent: between stutter bursts; Tv: between picture changes).", 0.05f, 60.0f },
            { "Max Interval", T::Float, TARTARUS_REFLECT_FIELD(LightFlickerComponent, MaxInterval), 0.05f,
              "Longest wait between events, seconds.", 0.05f, 60.0f },
            { "Depth", T::Float, TARTARUS_REFLECT_FIELD(LightFlickerComponent, Depth), 0.01f,
              "How far the light dips: 1 = all the way off.", 0.0f, 1.0f },
            { "Seed", T::Int, TARTARUS_REFLECT_FIELD(LightFlickerComponent, Seed), 1.0f,
              "Random seed, so lights with the same settings don't flicker in step." },
        };
        m.Fields[0].EnumLabels = "Fluorescent\0Tv\0Candle\0"; m.Fields[0].EnumCount = 3;
        Register<LightFlickerComponent>(std::move(m));
    }

    {
        ReflectComponent m;
        m.Name = "Light Circuit"; m.Icon = ICON_FA_LIGHTBULB; m.Category = "Rendering";
        m.Tooltip = "Puts this object on a light circuit that a Light Switch works while playing: a Light goes dark with "
                    "it, a fitting or lamp loses its glow (its materials' emission).";
        m.Fields = {
            { "Circuit", T::Name, TARTARUS_REFLECT_FIELD(LightCircuitComponent, Circuit), 0.0f,
              "The circuit's name. A Light Switch with the same name turns it on and off." },
            { "Glow", T::Float, TARTARUS_REFLECT_FIELD(LightCircuitComponent, Glow), 0.05f,
              "Models: their materials' emission when on, as a multiple of what the materials have (0 = leave the "
              "materials alone).", 0.0f, 20.0f },
            { "Glow When Off", T::Bool, TARTARUS_REFLECT_FIELD(LightCircuitComponent, GlowWhenOff), 0.0f,
              "Models: glow while the circuit is off and go dark when it's on - a lit switch's toggle, easy to find "
              "in a dark room." },
        };
        Register<LightCircuitComponent>(std::move(m));
    }

    {
        ReflectComponent m;
        m.Name = "Light Switch"; m.Icon = ICON_FA_LIGHTBULB; m.Category = "Gameplay";
        m.Tooltip = "Interact (E) on this object turns its light circuit on and off while playing: a wall switch, or a "
                    "lamp's own body. Every switch on the circuit flips together.";
        m.Fields = {
            { "Circuit", T::Name, TARTARUS_REFLECT_FIELD(LightSwitchComponent, Circuit), 0.0f,
              "The circuit it works (Light Circuit components with the same name)." },
            { "Start On", T::Bool, TARTARUS_REFLECT_FIELD(LightSwitchComponent, StartOn), 0.0f,
              "The circuit is on when Play starts." },
            { "Rocker", T::String, TARTARUS_REFLECT_FIELD(LightSwitchComponent, Rocker), 0.0f,
              "A child's name that tips over when the switch flips (empty = none)." },
            { "Rocker Angle", T::Float, TARTARUS_REFLECT_FIELD(LightSwitchComponent, RockerAngle), 0.5f,
              "Degrees the rocker tips either way, about its local Z (across the plate).", 0.0f, 45.0f },
        };
        Register<LightSwitchComponent>(std::move(m));
    }

    {
        ReflectComponent m;
        m.Name = "Openable"; m.Icon = ICON_FA_DOOR_OPEN; m.Category = "Gameplay";
        m.Tooltip = "A door, drawer or lid the player opens and shuts with Interact (E) while playing. The hinge or slide "
                    "comes from the model's bounds, front facing local +Z; put it on the part, as a child of its body.";
        m.Fields = {
            { "Motion", T::Enum, TARTARUS_REFLECT_FIELD(OpenableComponent, Motion), 0.0f,
              "Hinge Left / Right: a door hinged on that edge (seen from the front), swinging out. Lid: hinged along its "
              "back edge, lifting. Flap Down: hinged along its bottom edge, dropping forward (an oven door). Flap Up: "
              "hinged along its top edge. Slide Out: a drawer. Slide Left / Right: a sliding door." },
            { "Amount", T::Float, TARTARUS_REFLECT_FIELD(OpenableComponent, Amount), 1.0f,
              "How far it opens: degrees for a hinge, metres for a slide. 0 = the usual amount (100 degrees for a door, "
              "95 for a lid; a drawer most of its body's depth).", 0.0f, 360.0f },
            { "Open Time", T::Float, TARTARUS_REFLECT_FIELD(OpenableComponent, OpenTime), 0.05f,
              "Seconds from shut to open.", 0.05f, 10.0f },
            { "Start Open", T::Bool, TARTARUS_REFLECT_FIELD(OpenableComponent, StartOpen), 0.0f,
              "Open when Play starts." },
            { "Start Ajar", T::Float, TARTARUS_REFLECT_FIELD(OpenableComponent, StartAjar), 0.01f,
              "With Start Open: how far open it starts, as a fraction of Amount (0 = all the way). A door left ajar still "
              "swings its full Amount: one Interact opens it the rest of the way.", 0.0f, 1.0f },
            { "Swing Back", T::Bool, TARTARUS_REFLECT_FIELD(OpenableComponent, SwingBack), 0.0f,
              "A hinge or flap opens toward local -Z (the back face) instead of the front, its pin on the back face: an "
              "apartment door modelled with its chain and thumb-turn on the back, swinging into the room." },
        };
        m.Fields[0].EnumLabels = "Hinge Left\0Hinge Right\0Lid\0Flap Down\0Flap Up\0Slide Out\0Slide Left\0Slide Right\0";
        m.Fields[0].EnumCount = 8;
        Register<OpenableComponent>(std::move(m));
    }

    {
        ReflectComponent m;
        m.Name = "Ammo Box"; m.Icon = ICON_FA_BOX_OPEN; m.Category = "Gameplay";
        m.Tooltip = "A box of cartridges the player takes with Interact (E) while playing: every gun that fires its "
                    "caliber is filled. A model with an \"Open\" clip opens with the first Interact and is taken with the next.";
        m.Fields = {
            { "Caliber", T::Name, TARTARUS_REFLECT_FIELD(AmmoBoxComponent, Caliber), 0.0f,
              "The cartridge, as a weapon's caliber names it (5.45x39, 9x18, .38 Special, 12 Gauge)." },
            { "Open Time", T::Float, TARTARUS_REFLECT_FIELD(AmmoBoxComponent, OpenTime), 0.05f,
              "Seconds the opening takes.", 0.1f, 10.0f },
        };
        Register<AmmoBoxComponent>(std::move(m));
    }

    {
        ReflectComponent m;
        m.Name = "Weapon Pickup"; m.Icon = ICON_FA_GUN; m.Category = "Gameplay";
        m.Tooltip = "A gun the player picks up with Interact (E) while playing: it goes to its slot and is drawn. The "
                    "player starts unarmed. The entity's model is what is seen.";
        m.Fields = {
            { "Weapon", T::Name, TARTARUS_REFLECT_FIELD(WeaponPickupComponent, Weapon), 0.0f,
              "The weapon file, project-relative (weapons/aks74u.weapon.json)." },
            { "Attachment", T::Name, TARTARUS_REFLECT_FIELD(WeaponPickupComponent, Attachment), 0.0f,
              "Empty: the gun. Set: one of its attachments instead (its id in the weapon file: pbs4, pbs9), which "
              "Toggle Suppressor (J) then puts on and off; picked up with that gun in hand, it goes on at once." },
        };
        Register<WeaponPickupComponent>(std::move(m));
    }

    // The player in Play: a capsule that walks and looks (Player.h). No body.
    {
    ReflectComponent m{
        "First Person Controller", ICON_FA_PERSON_WALKING,
        "Play spawns the first-person player here (feet at this position, facing this object's "
        "forward) with the settings below. WASD to move, Shift to sprint. Jumping is off unless Jump Enabled is ticked,\n"
        "Left Ctrl crouches when Crouch Height is set. V switches first / third person, X swaps the shoulder, the right mouse\n"
        "button aims.",
        "Gameplay",
        {
            { "Move Speed", T::Float, TARTARUS_REFLECT_FIELD(FirstPersonControllerComponent, MoveSpeed), 0.05f,
              "Walking speed, metres per second.", 0.0f, 100.0f },
            { "Sprint Speed", T::Float, TARTARUS_REFLECT_FIELD(FirstPersonControllerComponent, SprintSpeed), 0.05f,
              "Speed while Shift is held, metres per second.", 0.0f, 100.0f },
            { "Jump Enabled", T::Bool, TARTARUS_REFLECT_FIELD(FirstPersonControllerComponent, JumpEnabled), 0.0f,
              "Off: the player cannot jump at all and the Jump key does nothing. On: Jump Speed and the times below apply." },
            { "Jump Speed", T::Float, TARTARUS_REFLECT_FIELD(FirstPersonControllerComponent, JumpSpeed), 0.05f,
              "Upward launch speed. Jump height is about Jump Speed^2 / (2 x Gravity).", 0.0f, 50.0f },
            { "Jump Buffer Time", T::Float, TARTARUS_REFLECT_FIELD(FirstPersonControllerComponent, JumpBufferTime), 0.005f,
              "A jump pressed this many seconds before landing still happens the moment you land.", 0.0f, 0.5f },
            { "Coyote Time", T::Float, TARTARUS_REFLECT_FIELD(FirstPersonControllerComponent, CoyoteTime), 0.005f,
              "A jump pressed this many seconds after stepping off an edge still counts.", 0.0f, 0.5f },
            { "Ground Accel Time", T::Float, TARTARUS_REFLECT_FIELD(FirstPersonControllerComponent, GroundAccelTime), 0.005f,
              "How quickly the player gets up to speed on the ground: the time constant, in seconds (about 2.3x\n"
              "this reaches 90% of full speed). 0 = instantly.", 0.0f, 1.0f },
            { "Ground Decel Time", T::Float, TARTARUS_REFLECT_FIELD(FirstPersonControllerComponent, GroundDecelTime), 0.005f,
              "... and slows down on letting go. 0 = stops dead.", 0.0f, 1.0f },
            { "Ground Max Accel", T::Float, TARTARUS_REFLECT_FIELD(FirstPersonControllerComponent, GroundMaxAccel), 0.1f,
              "The most the feet can speed the body up, m/s^2 (9.8 = 1 g, about a sprinter's first step). Caps the\n"
              "Accel Time's ease so starts move like a body and the start clips fit. 0 = no cap.", 0.0f, 100.0f },
            { "Ground Max Brake", T::Float, TARTARUS_REFLECT_FIELD(FirstPersonControllerComponent, GroundMaxBrake), 0.1f,
              "The most the feet can brake on letting go, m/s^2: a jog stops in about v^2 / (2 x this). The stop clips are\n"
              "fitted to it. 0 = no cap.", 0.0f, 100.0f },
            { "Ground Max Cut", T::Float, TARTARUS_REFLECT_FIELD(FirstPersonControllerComponent, GroundMaxCut), 0.1f,
              "The most the feet can turn the move (sideways, or planting to reverse it), m/s^2. 0 = no cap.", 0.0f, 100.0f },
            { "Air Accel Time", T::Float, TARTARUS_REFLECT_FIELD(FirstPersonControllerComponent, AirAccelTime), 0.005f,
              "How quickly the input steers the player in the air. Higher keeps more of the jump's momentum.\n"
              "0 = full air control.", 0.0f, 5.0f },
            { "Doorway Assist", T::Float, TARTARUS_REFLECT_FIELD(FirstPersonControllerComponent, DoorwayAssist), 0.01f,
              "Clipping a doorway's jamb while walking into it eases the player sideways past it, up to this much of the\n"
              "capsule's radius. 0 = off.", 0.0f, 1.0f },
            { "Doorway Assist Max Angle", T::Float, TARTARUS_REFLECT_FIELD(FirstPersonControllerComponent, DoorwayAssistMaxAngle), 0.5f,
              "... only when the jamb is met within this many degrees of head on (sliding along a wall never counts).", 0.0f, 80.0f },
            { "Eye Height", T::Float, TARTARUS_REFLECT_FIELD(FirstPersonControllerComponent, EyeHeight), 0.01f,
              "Camera height above the feet.", 0.1f, 10.0f },
            { "Capsule Radius", T::Float, TARTARUS_REFLECT_FIELD(FirstPersonControllerComponent, CapsuleRadius), 0.01f,
              "Collision capsule radius.", 0.05f, 5.0f },
            { "Capsule Height", T::Float, TARTARUS_REFLECT_FIELD(FirstPersonControllerComponent, CapsuleHeight), 0.01f,
              "Total collision capsule height, feet to head.", 0.2f, 10.0f },
            { "Mouse Sensitivity", T::Float, TARTARUS_REFLECT_FIELD(FirstPersonControllerComponent, MouseSensitivity), 0.005f,
              "Degrees of turn per pixel of mouse movement.", 0.01f, 1.0f },
            { "Invert Y", T::Bool, TARTARUS_REFLECT_FIELD(FirstPersonControllerComponent, InvertY), 0.0f,
              "Moving the mouse up looks down." },
            { "Field of View", T::Float, TARTARUS_REFLECT_FIELD(FirstPersonControllerComponent, FieldOfView), 0.25f,
              "Horizontal field of view in degrees, measured on a 16:9 screen (90 = the usual shooter FOV). "
              "Wider screens see more at the sides.", 30.0f, 150.0f },
            { "Kill Height", T::Float, TARTARUS_REFLECT_FIELD(FirstPersonControllerComponent, KillY), 0.5f,
              "Falling below this world height respawns the player at this object.", -100000.0f, 100000.0f },
            { "Gravity", T::Float, TARTARUS_REFLECT_FIELD(FirstPersonControllerComponent, Gravity), 0.1f,
              "How hard the player falls, m/s\xC2\xB2. Separate from the physics world's gravity (Project\n"
              "Settings > Physics, Earth's 9.81 by default): most games give the player a heavier,\n"
              "snappier fall than real life. Jump height is about Jump Speed\xC2\xB2 / (2 x Gravity).", 0.0f, 200.0f },
            { "Crouch Height", T::Float, TARTARUS_REFLECT_FIELD(FirstPersonControllerComponent, CrouchHeight), 0.01f,
              "The capsule's height while crouching (hold Crouch, Left Ctrl by default). 0 = no crouching.", 0.0f, 3.0f },
            { "Crouch Speed", T::Float, TARTARUS_REFLECT_FIELD(FirstPersonControllerComponent, CrouchSpeed), 0.01f,
              "The move speed while crouched, as a fraction of Move Speed.", 0.05f, 1.0f },
        },
    };
    using C = FirstPersonControllerComponent;
    const size_t thirdPersonFrom = m.Fields.size();
    const std::vector<ReflectField> thirdPerson = {
        { "Facing Turn Time", T::Float, TARTARUS_REFLECT_FIELD(C, FacingTurnTime), 0.005f,
          "Third person, not aiming: how quickly the body turns toward the way it walks (the time constant, seconds).\n"
          "Aiming (and first person) the body faces where the camera looks.", 0.0f, 1.0f },
        { "Facing Turn Rate", T::Float, TARTARUS_REFLECT_FIELD(C, FacingTurnRate), 1.0f,
          "... and its fastest turn, degrees a second. 0 = no limit.", 0.0f, 3600.0f },
        { "Third Person Allowed", T::Bool, TARTARUS_REFLECT_FIELD(C, Camera.ThirdPersonAllowed), 0.0f,
          "V switches between first and third person (over the shoulder). Off: first person only." },
        { "Start In Third Person", T::Bool, TARTARUS_REFLECT_FIELD(C, Camera.StartInThirdPerson), 0.0f,
          "Play starts over the shoulder." },
        { "Boom Length", T::Float, TARTARUS_REFLECT_FIELD(C, Camera.BoomLength), 0.01f,
          "Third person: metres the camera sits back from the shoulder point.", 0.0f, 5.0f },
        { "Shoulder Offset", T::Float, TARTARUS_REFLECT_FIELD(C, Camera.ShoulderOffset), 0.01f,
          "Third person: metres the shoulder point is to the side of the eye (X swaps the side). Keep it over the\n"
          "Crossover Distance.", 0.0f, 2.0f },
        { "Shoulder Height", T::Float, TARTARUS_REFLECT_FIELD(C, Camera.ShoulderHeight), 0.01f,
          "Third person: metres the shoulder point is above the eye.", -1.0f, 1.0f },
        { "Boom Drop", T::Float, TARTARUS_REFLECT_FIELD(C, Camera.BoomDrop), 0.01f,
          "Third person: metres the camera also drops on its way back (lower: more of the legs in frame; none while aiming).", 0.0f, 1.5f },
        { "Aim Boom Length", T::Float, TARTARUS_REFLECT_FIELD(C, Camera.AimBoomLength), 0.01f,
          "Aiming (hold the right mouse button) over the shoulder: the boom pulls in to this.", 0.0f, 5.0f },
        { "Aim Shoulder Offset", T::Float, TARTARUS_REFLECT_FIELD(C, Camera.AimShoulderOffset), 0.01f,
          "... and the shoulder point's side offset.", 0.0f, 2.0f },
        { "Aim Shoulder Height", T::Float, TARTARUS_REFLECT_FIELD(C, Camera.AimShoulderHeight), 0.01f,
          "... and its height above the eye.", -1.0f, 1.0f },
        { "Third Person FOV Scale", T::Float, TARTARUS_REFLECT_FIELD(C, Camera.ThirdPersonFovScale), 0.005f,
          "The field of view over the shoulder, as a fraction of Field of View (eased with the switch).", 0.3f, 1.5f },
        { "Aim FOV Scale", T::Float, TARTARUS_REFLECT_FIELD(C, Camera.AimFovScale), 0.005f,
          "Aiming over the shoulder zooms to this fraction of the third-person field of view.", 0.3f, 1.0f },
        { "Blink Switch", T::Bool, TARTARUS_REFLECT_FIELD(C, Camera.BlinkSwitch), 0.0f,
          "V's switch is a blink: the eyes close, the view cuts to the other while they are shut, and they open on it.\n"
          "Off: the camera dollies between the eyes and the shoulder (Dolly Time)." },
        { "Blink Close Time", T::Float, TARTARUS_REFLECT_FIELD(C, Camera.BlinkCloseTime), 0.005f,
          "Seconds the eyes take to close.", 0.02f, 1.0f },
        { "Blink Hold Time", T::Float, TARTARUS_REFLECT_FIELD(C, Camera.BlinkHoldTime), 0.005f,
          "Seconds they stay shut once the view has cut.", 0.0f, 1.0f },
        { "Blink Open Time", T::Float, TARTARUS_REFLECT_FIELD(C, Camera.BlinkOpenTime), 0.005f,
          "Seconds they take to open on the new view.", 0.02f, 1.0f },
        { "Dolly Time", T::Float, TARTARUS_REFLECT_FIELD(C, Camera.DollyTime), 0.01f,
          "Seconds V's switch takes with Blink Switch off. The camera leaves the eye sideways over the shoulder first,\n"
          "then moves back.", 0.05f, 3.0f },
        { "Aim Blend Time", T::Float, TARTARUS_REFLECT_FIELD(C, Camera.AimBlendTime), 0.005f,
          "Seconds into and out of the aim pull-in.", 0.01f, 1.0f },
        { "Shoulder Swap Time", T::Float, TARTARUS_REFLECT_FIELD(C, Camera.ShoulderSwapTime), 0.005f,
          "Seconds X takes to move the camera to the other shoulder.", 0.01f, 2.0f },
        { "Camera Probe Radius", T::Float, TARTARUS_REFLECT_FIELD(C, Camera.ProbeRadius), 0.005f,
          "The camera's collision sphere, metres. Walls and trees pull the camera in so this sphere never enters them;\n"
          "small keeps tight interiors usable.", 0.02f, 0.5f },
        { "Boom Return Time", T::Float, TARTARUS_REFLECT_FIELD(C, Camera.BoomReturnTime), 0.01f,
          "Pulled in by a wall, the camera snaps in at once and eases back out with this time constant (seconds).", 0.0f, 3.0f },
        { "Crossover Distance", T::Float, TARTARUS_REFLECT_FIELD(C, Camera.CrossoverDistance), 0.005f,
          "Closer to the eye than this (metres), the frame is first person: the first-person rig draws and the body's\n"
          "head is hidden. From here out the third-person upper body draws. One threshold both ways.", 0.0f, 1.0f },
        { "Follow Time", T::Float, TARTARUS_REFLECT_FIELD(C, Camera.FollowTime), 0.005f,
          "Third person: the camera trails the character, easing back in with this time constant (seconds). 0 = no lag.\n"
          "Aiming takes the lag out.", 0.0f, 1.0f },
        { "Follow Time Vertical", T::Float, TARTARUS_REFLECT_FIELD(C, Camera.FollowTimeVertical), 0.005f,
          "... up and down (steps, jumps, crouching).", 0.0f, 1.0f },
        { "Follow Max Lag", T::Float, TARTARUS_REFLECT_FIELD(C, Camera.FollowMaxLag), 0.01f,
          "... and the most it falls behind, metres.", 0.0f, 2.0f },
        { "Auto Follow", T::Bool, TARTARUS_REFLECT_FIELD(C, Camera.AutoFollow), 0.0f,
          "Third person, not aiming: running with the mouse left alone, the camera swings round behind the character." },
        { "Auto Follow Delay", T::Float, TARTARUS_REFLECT_FIELD(C, Camera.AutoFollowDelay), 0.05f,
          "Seconds after the mouse last moved before the camera starts to swing.", 0.0f, 10.0f },
        { "Auto Follow Rate", T::Float, TARTARUS_REFLECT_FIELD(C, Camera.AutoFollowRate), 0.05f,
          "How fast it swings at a run (1/s: the share of the gap closed each second; slower when walking).", 0.0f, 10.0f },
        { "Auto Follow Max Turn Rate", T::Float, TARTARUS_REFLECT_FIELD(C, Camera.AutoFollowMaxTurnRate), 1.0f,
          "... but never faster than this, degrees a second at a run.", 0.0f, 360.0f },
        { "Auto Follow Fade Angle", T::Float, TARTARUS_REFLECT_FIELD(C, Camera.AutoFollowFadeAngle), 1.0f,
          "Running more than this many degrees off the view, the swing fades out (gone at 120: a sideways run only curves).", 0.0f, 180.0f },
    };
    m.Fields.insert(m.Fields.end(), thirdPerson.begin(), thirdPerson.end());
    m.Fields[thirdPersonFrom].Group = "Facing";
    m.Fields[thirdPersonFrom + 1].Group = "Facing";
    for (size_t i = thirdPersonFrom + 2; i < m.Fields.size(); ++i) m.Fields[i].Group = "Camera";
    Register<FirstPersonControllerComponent>(std::move(m));
    }
}

} // namespace ComponentRegistry
