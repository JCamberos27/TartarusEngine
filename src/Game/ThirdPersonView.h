#pragma once

#include "Camera.h"

#include <glm/glm.hpp>

// The gameplay third-person view: an over-the-shoulder camera behind the player's eye, switched on and off with V
// (ToggleView) and glided between the eye and the shoulder, so the switch never cuts. X (SwapShoulder) moves it to the
// other shoulder. With the sights up it pushes in over the shoulder (the view's own ADS zoom narrows the FOV).
//
// The view turns with the player's camera (the same yaw and pitch): the camera orbits the eye at the shoulder offset, so
// the crosshair stays the centre of the screen. A wall behind or beside the player pulls the camera in along its cast;
// where that brings it within kInsideHead of the eye the frame is drawn as first person (the arms and the view model),
// the same as the start and end of a glide.
//
// Rounds aim at what the crosshair covers: AimTarget is the point a ray down the camera's centre hits, cast from the
// eye's depth on so nothing between the camera and the player counts.
class ThirdPersonView {
public:
    struct Settings {
        float Distance = 1.75f;       // m behind the eye
        float Shoulder = 0.5f;        // m to the side
        float Height = 0.12f;         // m over the eye
        float AdsDistance = 1.2f;     // ... with the sights up
        float AdsShoulder = 0.42f;
        float AdsHeight = 0.08f;
        float AdsFovScale = 0.85f;    // the sights' zoom over the shoulder: this much of the hip FOV (not the scope's)
        float GlideTime = 0.3f;       // s from the eye to the shoulder and back
        float ShoulderSwapTime = 0.2f; // s (an ease: ~95 % there)
        float Radius = 0.15f;         // m: the camera's collision sphere
        float ReturnTime = 0.18f;     // s: a pulled-in camera eases back out (pulling in is immediate)
    };
    static constexpr float kInsideHead = 0.7f; // m off the eye: closer than this the frame is first person (nearer, the
                                                // back of the head fills the screen for a frame of the glide)
    static constexpr float kAimRange = 300.0f;  // m

    // Where the camera wants to be with nothing in the way: off `eye` along the view, `side` +1 right / -1 left (or between,
    // mid-swap), `ads` 0..1 the sights' blend.
    static glm::vec3 ShoulderPoint(const Settings& s, const glm::vec3& eye, const glm::vec3& right, float side, float ads);
    static glm::vec3 Placement(const Settings& s, const glm::vec3& eye, const glm::vec3& front, const glm::vec3& right,
                               float side, float ads);
    // The glide's ease: 0..1 time in, 0..1 out, flat at both ends.
    static float Ease(float t);

    void Toggle() { m_Want = !m_Want; }
    void SetWanted(bool on) { m_Want = on; }
    void SwapShoulder() { m_Side = -m_Side; }
    void SetShoulder(float side) { m_Side = side < 0.0f ? -1.0f : 1.0f; }
    // Straight onto the wanted state (a new Play, a respawn): no glide.
    void Snap();

    // This frame's camera from the player's (`eye`: its final camera, in the head; `pivot`: the point the shoulder offset
    // hangs off - the capsule's eye, which stays put when the sights come up), `ads` the sights' blend. `collide`:
    // cast against the world. dt 0 (paused) keeps the glide where it is. `hipFov` > 0: the view's FOV with the sights
    // down - over the shoulder the sights zoom to AdsFovScale of it instead of the eye's (a scope's) zoom.
    void Update(const Camera& eye, const glm::vec3& pivot, float ads, float dt, bool collide = true, float hipFov = -1.0f);

    bool Wanted() const { return m_Want; }
    // Draw the frame from Cam() as a third-person view (the body, the world gun, no arms).
    bool Rendering() const { return m_Rendering; }
    const Camera& Cam() const { return m_Cam; }
    // Where rounds go while Rendering(): what the crosshair covers.
    bool HasAimTarget() const { return m_Rendering && m_HaveAim; }
    const glm::vec3& AimTarget() const { return m_Aim; }
    float Glide() const { return m_T; }        // 0 eye .. 1 shoulder (linear)
    float Side() const { return m_SideNow; }   // -1 left .. +1 right (eased)
    float Pull() const { return m_Pull; }      // 0..1 of the way out the walls allow (1: nothing in the way)

    Settings Config;

private:
    bool m_Want = false;
    float m_T = 0.0f;
    float m_Side = 1.0f, m_SideNow = 1.0f;
    float m_Pull = 1.0f; // the camera's distance out, as a fraction of the wanted offset (eased back out after a wall)
    bool m_Snap = true;
    bool m_Rendering = false;
    bool m_HaveAim = false;
    glm::vec3 m_Aim{0.0f};
    Camera m_Cam;
};
