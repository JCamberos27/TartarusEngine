#pragma once
// The first-person gun's working parts worked in code over the clips, as the weapon keeps them (FirstPersonWeapon owns
// one; its FindMechanics / StepMechanics / WorkMechanics fill and read it).
//
// The trigger follows the trigger finger (held back as long as the fire is held: a held semi stays back, a burst doesn't
// flutter), the right index finger rides it (its pad carried as the trigger turns about its pivot, solved down the
// finger's three joints). A double-action revolver, whose round leaves on the press: its hammer falls on the shot (from
// full cock) and its cylinder turns a chamber as the trigger comes forward, and stays turned (each clip's own cylinder
// kept on top of it). Measured from the fire clips at spawn: the trigger's full pull, the hammer's full cock, the
// cylinder's chamber (its turn over the fire clip); a trigger the fire clip doesn't move pulls kTriggerFallbackDegrees
// about the gun's own side axis.
//
// The empty gun's lock (a pistol's slide held back): the weapon nodes the last-shot clip's end leaves away from the
// fire's end (the slide home), each with how far back (along Dir) and how far turned it sits. An action that doesn't
// work the action keeps them there; its clip can take them further (a slide pulled past the stop), never closer.
#include "Animation/Animation.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <vector>

struct WeaponAction;

struct WeaponLockedNode {
    int Node = -1;
    LocalTRS Rest, Open;
    glm::vec3 Dir{0.0f}; // unit, rest -> open
    float Travel = 0.0f; // m along Dir
    float Turn = 0.0f;   // rad, rest -> open
};

struct WeaponMechanics {
    static constexpr float kTriggerFallbackDegrees = 12.0f;
    static constexpr float kTriggerPressSeconds = 0.05f, kTriggerReleaseSeconds = 0.09f, kHammerFallSeconds = 0.035f;
    // The cylinder's index: it starts once the trigger is a fifth of the way back out, takes 65 ms to the stop and runs
    // 2 deg past it.
    static constexpr float kCylinderIndexPull = 0.8f, kCylinderIndexSeconds = 0.065f, kCylinderOvertravelDegrees = 2.0f;
    // A double action's cylinder is turned and locked in this share of the pull (before the hammer lets off).
    static constexpr float kCylinderLockShare = 0.7f;

    std::vector<WeaponLockedNode> Locked;
    float SlideOpen = -1.0f;
    std::vector<int> WeaponParents;
    int TriggerNode = -1, HammerNode = -1, CylinderNode = -1;
    int IndexNodes[3] = {-1, -1, -1}; // index_01_r .. index_03_r
    glm::vec3 IndexPad{0.0f};         // the pad in index_03_r's frame
    glm::quat TriggerFull{1.0f, 0.0f, 0.0f, 0.0f}, HammerCock{1.0f, 0.0f, 0.0f, 0.0f}; // local, right of the bind
    glm::vec3 CylinderAxis{0.0f};     // local; the chamber step about it
    float CylinderStep = 0.0f;        // rad
    float TriggerPull = 0.0f, HammerFall = 1.0f;
    float CylinderIndex = 1.0f; // s since the last chamber's index began; < 0 while it waits for the trigger to come out
    int CylinderTurns = 0;
    const WeaponAction* Action = nullptr; // the action StepMechanics last saw (a reload's start)
    float HammerBack = 0.0f; // a double action's hammer drawn back by the pull (the controller's)
    bool WasPulling = false;
    float FingerCurl = 0.0f, FingerOff = 0.0f, HammerShown = -1.0f, CylinderShown = -1.0f;
};
