#pragma once
// Interactables and gameplay state: transform controllers, doors, lights.
// Part of the component set; Components.h includes every part.

#include <string>
#include <vector>
#include <glm/glm.hpp>
#include <entt/entt.hpp>
#include <glm/gtc/quaternion.hpp>
#include <memory>
#include "HashedName.h"
#include "RenderAssets.h"

struct MaterialAsset; // full definition in MaterialAsset.h; shared_ptr<MaterialAsset> is valid here

// A door, drawer or lid the player opens and closes with Interact (E) while playing (Game/Openable.h). The motion is
// worked out from the model's own bounds, with its front facing local +Z: a hinge runs along the matching edge, a
// drawer slides out along +Z by most of its parent's depth. Moves this entity's own transform, so a part sits as a
// child of its body. Play -> Stop reloads the authored scene, so everything comes back shut.
struct OpenableComponent {
    enum class MotionKind : int {
        HingeLeft = 0,  // a door hinged on its left edge (seen from the front), swinging out
        HingeRight = 1, // ... on its right edge
        Lid = 2,        // hinged along its back edge, lifting (a box or toilet lid, a washer's top)
        FlapDown = 3,   // hinged along its bottom edge, dropping forward (an oven door)
        FlapUp = 4,     // hinged along its top edge, lifting outward (a wall cabinet's flap)
        SlideOut = 5,   // a drawer
        SlideLeft = 6,  // a sliding door, toward local -X
        SlideRight = 7, // ... toward local +X
    };
    int Motion = 0;          // MotionKind
    // A door leaf (hinged or sliding), as opposed to a lid, flap or drawer. Leaves sit in a doorway between two rooms:
    // the renderer damps their GI's directional term (GIVolumes::SetMask flatL1) so the face toward the other room isn't black.
    bool IsLeaf() const {
        const MotionKind m = (MotionKind)Motion;
        return m == MotionKind::HingeLeft || m == MotionKind::HingeRight || m == MotionKind::SlideLeft || m == MotionKind::SlideRight;
    }
    float Amount = 0.0f;     // degrees for a hinge, metres for a slide; 0 = the motion's usual amount
    float OpenTime = 0.5f;   // seconds from shut to open
    bool StartOpen = false;
    float StartAjar = 0.0f;  // with StartOpen: how far it starts, 0..1 of Amount (0 = all the way); one Interact opens it fully
    bool SwingBack = false;  // a hinge or flap opens toward local -Z (its back face) instead: a front door whose inside is its back

    // Runtime, never serialized.
    bool Started = false;
    glm::vec3 BasePosition{0.0f};
    glm::quat BaseRotation{1.0f, 0.0f, 0.0f, 0.0f};
    float Progress = 0.0f; // 0 shut .. 1 open
    float Target = 0.0f;
    float ResolvedAmount = 0.0f; // Amount, or the motion's usual amount for this model
    glm::vec3 PoseMin{0.0f}, PoseMax{0.0f}; // the box it turns about: its box collider, else the model's bounds
};

// A gun lying in the world: Interact (E) while playing picks it up (Game/WeaponPickup.h). The player starts with none;
// this one goes to its slot and is drawn. The entity's model is what is seen (the gun's own model, as it lies).
struct WeaponPickupComponent {
    HashedName Weapon;      // the weapon file, project-relative ("weapons/aks74u.weapon.json")
    HashedName Attachment;  // set: not the gun but this attachment of it (its id: "pbs4"), which J then puts on and off

    // Runtime, never serialized: the model instance whose spare magazine is hidden (WeaponPickup::HideSpares).
    const void* SparesHiddenOn = nullptr;
};

// An ammo box the player opens and takes with Interact (E) while playing (Game/AmmoBox.h). Its model carries the
// opening as a clip ("Open"): the first Interact plays it, the next takes the box. A shut box (no clip: the game's) is
// taken with the first. Taken, it fills every gun of its caliber.
struct AmmoBoxComponent {
    HashedName Caliber;    // the cartridge, as the weapons' "caliber" names it ("5.45x39", "9x18")
    float OpenTime = 1.0f; // seconds the opening takes

    // Runtime, never serialized.
    bool Started = false;
    bool Opening = false;
    float Progress = 0.0f; // 0 shut .. 1 open
};

// A light, a fitting or a lamp on a circuit (Game/LightSwitch.h): every Light on the circuit goes dark and every model
// on it loses its glow (its materials' emission) when the circuit is off. Play only; Play -> Stop restores the scene.
struct LightCircuitComponent {
    HashedName Circuit;      // the circuit's name; a Light Switch with the same name works it
    float Glow = 1.0f;       // models: the emission kept when on, x their materials' own (0 = leave them alone)
    bool GlowWhenOff = false; // models: glow while the circuit is OFF instead (a lit switch's toggle, found in the dark)

    // Runtime, never serialized.
    bool Started = false;
    // Material slot lists in the World's RenderAssetTable (RenderAssets.h), which keeps them while a circuit names them.
    MaterialSlotsHandle OnMaterials, OffMaterials; // OnMaterials null: nothing on it glows (its materials are left alone)
    MaterialSlotsHandle AuthoredMaterials;         // the slots as they were at start (LightSwitch::Stop)
    bool AuthoredOff = false;                                     // its light was deactivated at start
};

// Works a circuit with Interact (E): a wall switch (its Rocker child flips) or a lamp's own body. Every switch on the same
// circuit flips together. Play only.
struct LightSwitchComponent {
    HashedName Circuit;       // the circuit it works
    bool StartOn = false;     // the circuit's state when Play starts (the first switch on it found decides)
    std::string Rocker;       // a child's name that tips over when it flips (empty = none)
    float RockerAngle = 14.0f; // degrees the rocker tips either way, about its local Z (across the plate)

    // Runtime, never serialized.
    bool Started = false;
    bool On = false;          // its circuit's state
    bool Up = false;          // where its rocker sits: a lone switch's follows the circuit; on a multi-way circuit (a
                              // stair's 3-way pair) only the switch you flip moves, as real 3-way switches do
    entt::entity RockerEntity = entt::null;
    glm::quat RockerBase{1.0f, 0.0f, 0.0f, 0.0f};
};

// Drives the Light on its entity: a fluorescent tube that stutters now and then, a TV screen's
// restless glow, or a candle's fast shimmer. Works around the light's authored intensity and colour
// while playing; Play -> Stop reloads the authored scene, so they come back untouched.
struct LightFlickerComponent {
    enum class FlickerMode : int { Fluorescent = 0, Tv = 1, Candle = 2 };
    int Mode = 0;              // FlickerMode
    float MinInterval = 4.0f;  // shortest wait between events, seconds
    float MaxInterval = 15.0f; // longest wait between events, seconds
    float Depth = 1.0f;        // how far the light dips: 1 = all the way off
    int Seed = 1;              // so lights with the same settings don't flicker in step

    // Runtime scratch, never serialized.
    bool Started = false;
    float BaseIntensity = 0.0f;
    glm::vec3 BaseColor{1.0f};
    float Wait = 0.0f, Level = 1.0f, Target = 1.0f, Time = 0.0f;
    glm::vec3 Tint{1.0f};
    int Pulses = 0;
    std::uint32_t Rng = 1;
};

