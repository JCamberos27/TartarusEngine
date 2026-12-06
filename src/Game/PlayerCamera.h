#pragma once
// The player's camera rig: one boom hung off one pivot, for first and third person alike.
//
// Pivot: the capsule's feet + the stance's spring-eased eye height (Player::Update's Pivot). First person is the boom at
// length 0 with the controller's own FOV, the camera at the body's eyes: the pivot moved by HeadEye (the body's eyes
// from the pivot, PlayerBody, smoothed there), so the view is the body's own and never sees it from outside. HeadEye
// fades out along the dolly; third person hangs off the pivot alone (no walk bob reaches the boom). The way from the
// pivot to the eyes is swept like the boom, so leaning into a wall never puts the camera in it.
//
// Third person is a tight over-the-shoulder view (Resident Evil 4 Remake style): out to the side and a touch up from the
// pivot (the shoulder point), then back along the view. Aim (held) pulls in tighter and closer, near first person, with a
// slight zoom. X swaps the shoulder. V dollies between first and third person in DollyTime: the path leaves the eye
// sideways and up first (over the shoulder) and only then goes back, so it never passes back through the head; the way
// back retraces it. The FOV eases with it.
//
// Collision: two sphere casts (ProbeRadius) along the boom's two legs, pivot -> shoulder, then shoulder -> back. A leg
// that meets something is cut to where the sphere stopped at once (the same frame); once clear it eases back out over
// BoomReturnTime. The camera only ever ends on a swept, clear point, so it is never inside geometry.
//
// ---- The crossover rule (first-person rig vs third-person body) -------------------------------------------------------
// d = the camera's distance from the pivot this frame (after collision); d_x = Config.CrossoverDistance (~0.30 m).
//     d <  d_x : ShowFirstPersonRig()            the first-person arms/rig draw; the camera is in or beside the head
//                HideThirdPersonHeadFromCamera() the third-person body's head (and neck) must not draw for this camera
//     d >= d_x : ShowThirdPersonUpperBody()      the third-person upper body draws (the lower body always does)
// One threshold, the same in both directions, decided from d alone: no hysteresis band, no per-frame heuristics. Exactly
// one of ShowFirstPersonRig() / ShowThirdPersonUpperBody() is true on every frame. The dolly path reaches its full
// sideways offset (> d_x) before it moves back at all, so the switch happens beside the head, never behind it.
// -----------------------------------------------------------------------------------------------------------------------

#include <glm/glm.hpp>

struct PlayerCameraSettings {
    bool ThirdPersonAllowed = true;  // off: V does nothing (first person only)
    bool StartInThirdPerson = false; // Play starts over the shoulder
    // The third-person boom (metres): back from the shoulder point, the shoulder point's side offset from the pivot, and
    // its height over the pivot.
    float BoomLength = 1.20f;
    float ShoulderOffset = 0.45f;
    float ShoulderHeight = 0.05f;
    // ... while aiming.
    float AimBoomLength = 0.60f;
    float AimShoulderOffset = 0.38f;
    float AimShoulderHeight = 0.0f;
    // The vertical FOV over the shoulder as a fraction of the first-person one, and the aim's zoom on top of that.
    float ThirdPersonFovScale = 0.95f;
    float AimFovScale = 0.85f;
    float DollyTime = 0.5f;          // s, first <-> third person
    float AimBlendTime = 0.15f;      // s, into and out of the aim pull-in
    float ShoulderSwapTime = 0.25f;  // s, one shoulder to the other
    float ProbeRadius = 0.12f;       // m, the collision sphere (small, so interiors stay usable)
    float BoomReturnTime = 0.35f;    // s, the time constant a pulled-in boom eases back out with
    float CrossoverDistance = 0.30f; // m, d_x of the crossover rule above
};

// What the rig casts against. Clearance: how far a sphere of `radius` centred at `from` travels along `dir` (unit length)
// before it touches anything solid, up to `maxDistance` (returned when nothing is in the way; 0 when the sphere starts
// inside something).
class ICameraProbe {
public:
    virtual ~ICameraProbe() = default;
    virtual float Clearance(const glm::vec3& from, const glm::vec3& dir, float radius, float maxDistance) = 0;
};

struct PlayerCameraFrame {
    glm::vec3 Pivot{0.0f};
    glm::vec3 HeadEye{0.0f}; // the body's eyes from the pivot (world); zero without a body
    float Yaw = -90.0f;   // the view (the player's mouse look), degrees, Camera's convention
    float Pitch = 0.0f;
    float BaseFov = 60.0f; // the first-person vertical FOV
    bool Aim = false;
    float Dt = 0.0f;       // 0 (paused) holds every blend where it is
    ICameraProbe* Probe = nullptr; // null: nothing to collide with
};

class PlayerCameraRig {
public:
    PlayerCameraSettings Config;

    void ToggleView() { m_WantThird = !m_WantThird; }
    void SetThirdPerson(bool on) { m_WantThird = on; }
    void SwapShoulder() { m_SideTarget = -m_SideTarget; }
    void SetShoulder(float side) { m_SideTarget = side < 0.0f ? -1.0f : 1.0f; }
    // The next Update lands straight on the wanted state (a new Play, a respawn, a capture): no dolly, no blends.
    void Snap() { m_Snap = true; }

    void Update(const PlayerCameraFrame& in);

    glm::vec3 Position() const { return m_Position; }
    float Fov() const { return m_Fov; }
    float Distance() const { return m_Distance; } // d: the camera's distance from the pivot

    // The crossover rule (see the top of this file).
    bool ShowFirstPersonRig() const { return m_Distance < Config.CrossoverDistance; }
    bool ShowThirdPersonUpperBody() const { return !ShowFirstPersonRig(); }
    bool HideThirdPersonHeadFromCamera() const { return ShowFirstPersonRig(); }

    bool WantsThirdPerson() const { return m_WantThird; }
    float Dolly() const { return m_T; }               // 0 first person .. 1 third person (linear in time)
    float Side() const { return m_Side; }             // -1 left shoulder .. +1 right (eased)
    float AimBlend() const { return m_Aim; }          // 0 .. 1 (eased)
    float SideReach() const { return m_SideReach; }   // 0..1 of the shoulder leg the walls allow (eased back out)
    float BackReach() const { return m_BackReach; }   // 0..1 of the back leg

    // The dolly's path: how far along the sideways (and up) leg and the back leg the camera is at dolly t (0..1). The
    // sideways leg runs over the first half and is done before the back leg starts (at 0.4 it is already ~90 % out);
    // both flat at their ends.
    static float SideEase(float t);
    static float BackEase(float t);
    // The camera's offset from the pivot in the view's frame for dolly `t`, with no walls: x right, y up, z back.
    glm::vec3 PathOffset(float t, float side, float aim) const;

private:
    bool m_WantThird = false;
    bool m_Snap = true;
    float m_T = 0.0f;
    float m_SideTarget = 1.0f, m_SideLinear = 1.0f, m_Side = 1.0f;
    float m_AimLinear = 0.0f, m_Aim = 0.0f;
    float m_SideReach = 1.0f, m_BackReach = 1.0f;
    glm::vec3 m_Position{0.0f};
    float m_Fov = 60.0f;
    float m_Distance = 0.0f;
};
