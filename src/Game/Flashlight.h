#pragma once
#include <algorithm>
#include <cmath>
#include <glm/glm.hpp>

#include "Camera.h"

// The player's flashlight (F). Not a scene entity: Play adds it to the frame's lights straight from the camera, as two cones of
// one cool-white LED - a tight hotspot that casts the shadows and a wide, faint spill ring around it, which is what reads as a
// real torch rather than a stage spot. It rides low and right of the eyes (a hand / chest-rig torch), aimed in at what the
// crosshair is on (so the hotspot is where the shots land, near or far), and trails the view a little, so fast turns
// sweep the beam instead of it being glued to the crosshair.
struct Flashlight {
    bool On = false;
    bool Placed = false;
    glm::vec3 Position{0.0f};
    glm::vec3 Aim{0.0f, 0.0f, -1.0f};

    // ~7500 K LED.
    glm::vec3 Color{0.74f, 0.85f, 1.0f};
    float HotIntensity = 16.0f, HotRange = 19.0f, HotOuterDeg = 18.0f, HotInnerDeg = 10.0f;
    float SpillIntensity = 1.8f, SpillRange = 10.5f, SpillOuterDeg = 32.0f, SpillInnerDeg = 13.0f;
    float ShadowNear = 0.25f;                          // (the player's own body and gun cast none in it: PlayerBodyTag)
    // The beam as measured (an .ies, LightProfiles): a single spot with the real hotspot, corona and spill replaces the
    // two cones above, at the profile's candela x the scene's Photometric Scale x ProfileDimmer. Empty = the two cones.
    const char* Profile = "assets/Lighting/IES/flashlight.ies";
    float ProfileDimmer = 1.0f;
    glm::vec3 Offset{0.17f, -0.14f, 0.12f};            // camera right / up / forward, metres
    float Follow = 20.0f;                              // per second: how fast the beam catches up with the view
    // Where the beam crosses the view's line: the crosshair's hit, between these (nearer would swing it across the
    // face; past the far end the offset is lost in the cone). Eased, so the beam doesn't jump as the crosshair runs
    // off an edge onto something far.
    float ConvergeMin = 0.6f, ConvergeMax = 40.0f;
    float ConvergeFollow = 12.0f;                      // per second
    float Converge = 0.0f;                             // the eased distance (0: not yet placed)

    // The LED comes up and dies over a few frames rather than popping (0..1, scales both cones).
    float Level = 0.0f;
    float RampOnS = 0.07f, RampOffS = 0.045f;
    bool Lit() const { return Level > 0.0f; }
    float Brightness() const { const float t = std::clamp(Level, 0.0f, 1.0f); return t * t * (3.0f - 2.0f * t); }

    void Toggle() { On = !On; }

    // `hitDist`: how far along the view the crosshair meets something (<= 0: nothing in range).
    void Update(const Camera& cam, float dt, float hitDist = -1.0f) {
        if (dt > 0.0f) Level = std::clamp(Level + (On ? dt / RampOnS : -dt / RampOffS), 0.0f, 1.0f);
        else if (!Placed) Level = On ? 1.0f : 0.0f;
        const glm::vec3 front = cam.Front();
        const glm::vec3 eye = cam.Position;
        Position = eye + cam.Right() * Offset.x + cam.Up() * Offset.y + front * Offset.z;
        const float want = std::clamp(hitDist > 0.0f ? hitDist : ConvergeMax, ConvergeMin, ConvergeMax);
        Converge = (!Placed || dt <= 0.0f || Converge <= 0.0f) ? want
                                                                 : Converge + (want - Converge) * (1.0f - std::exp(-ConvergeFollow * dt));
        const glm::vec3 to = eye + front * Converge - Position;
        const float toLen = glm::length(to);
        const glm::vec3 target = toLen > 1e-4f ? to / toLen : front;
        if (!Placed || dt <= 0.0f) {
            Aim = target;
            Placed = true;
            return;
        }
        // (A view flicked straight round in one step mixes to nothing: the beam then snaps to the view instead of NaN.)
        const glm::vec3 aim = glm::mix(Aim, target, 1.0f - std::exp(-Follow * dt));
        const float len = glm::length(aim);
        Aim = len > 1e-4f ? aim / len : target;
    }
};
