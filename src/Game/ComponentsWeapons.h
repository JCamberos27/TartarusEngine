#pragma once
// Weapon definitions and their attachment points.
// Part of the component set; Components.h includes every part.

#include <string>
#include <glm/glm.hpp>
#include "MuzzleEffects.h"
#include "FirstPersonWeaponGameplay.h"

// A weapon prefab's root: what the weapon is and how it plays. The .fpsanim Animation Set owns the
// animator, rigs, recoil, shake and audio; the gameplay numbers and the muzzle effects live here.
struct WeaponDefinitionComponent {
    std::string Description;
    std::string AnimationSet;
    MuzzleEffectSettings Muzzle;
    FirstPersonWeaponGameplay Gameplay;
};

// Interchangeable children of a weapon prefab: one active per category (the first active one, or
// the player's pick). References are hierarchy paths relative to the attachment's own object.
// Every kind has Hide Weapon Nodes: the gun's own bones (comma separated) whose skin is hidden while the attachment is
// on - the stock part it replaces (Model::SetHiddenNodes; tools/weapons/add_hide_bones.py gives a part its bone).
struct MuzzleAttachmentComponent {
    bool Enabled = true;
    std::string MuzzleTransform = "Muzzle"; // its local -Z is the bore direction
    std::string MuzzleFlash = "Muzzle";     // the flash Particle System
    std::string FiringSounds;               // audio assets; empty uses the gun's layered audio
    std::string FiringSoundProfile;         // "", "ak", "870" or "revolver38": the layered profile when Firing Sounds is empty
    float FlashScale = 1.0f;                // the weapon's own flash, flame, sparks and light (a suppressor: well under 1)
    std::string HideWeaponNodes;
};

struct GripAttachmentComponent {
    bool Enabled = true;
    std::string HideWeaponNodes;
};

struct OpticAttachmentComponent {
    bool Enabled = true;
    std::string AimPoint = "Aim Point"; // its local -Z points along the sight line
    bool DefaultOptic = false;          // the iron-sight aim point the weapon's ADS animation was made for
    std::string HideWeaponNodes;
};

// A laser-light module on an attachment (the LLM-2 on a rail handguard): a visible laser and a white light, each from
// its own emitter below the attachment (local -Z = out of the aperture). Device Mode (T) steps off -> laser -> light
// -> both. The laser converges on the weapon's zero, so its dot sits on the round's impact there.
struct TacticalDeviceComponent {
    bool Enabled = true;
    std::string LaserEmitter = "Laser Emitter";
    std::string LightEmitter = "Light Emitter";
    int DefaultMode = 0;                                   // 0 off, 1 laser, 2 light, 3 both
    glm::vec3 LaserColor{1.0f, 0.0227f, 0.0136f};          // linear hue (a 635 nm red)
    float BeamBrightness = 1.1f;
    float SpotBrightness = 9.0f;
    glm::vec3 LightColor{0.80f, 0.88f, 1.0f};              // ~6500 K LED
    float LightIntensity = 16.0f, LightRange = 30.0f, LightOuterDeg = 14.0f, LightInnerDeg = 6.0f;
    float SpillIntensity = 1.6f, SpillRange = 12.0f, SpillOuterDeg = 34.0f, SpillInnerDeg = 14.0f;
};
