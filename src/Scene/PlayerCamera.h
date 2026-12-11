#pragma once
// The player's camera rig: one boom hung off one pivot, for first and third person alike.
//
// Pivot: the capsule's feet + the stance's spring-eased eye height (Player::Update's Pivot). First person is the boom at
// length 0 with the controller's own FOV, the camera at the body's eyes: the pivot moved by HeadEye (the body's eyes
// from the pivot, PlayerBody, smoothed there), so the view is the body's own and never sees it from outside. HeadEye
// fades out along the dolly; third person hangs off the pivot alone (no walk bob reaches the boom). The way from the
// pivot to the eyes is swept like the boom, so leaning into a wall never puts the camera in it.
//
// Third person is a follow camera (open-world style): the shoulder point a little to the side of and above the pivot, then
// 2.5 m back along the view and BoomDrop down (to about shoulder height), so the character stands a touch left of centre
// with its feet in frame even looking level. It trails the
// pivot a little (FollowTime: a lag that eases out, cut short by walls, less while aiming) and, running with the mouse left
// alone, swings round behind the way the character runs (AutoFollow*; Player applies it). Aim (held) pulls in to a close
// over-the-shoulder view with a slight zoom. X swaps the shoulder. V dollies between first and third person in DollyTime: one
// eased push along the view into the eyes (out of them, the way back), coming in a little over the shoulder and lining up
// behind the eyes only at the last; the head stops drawing at the crossover, before the camera could reach it. The FOV
// eases with it.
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
// one of ShowFirstPersonRig() / ShowThirdPersonUpperBody() is true on every frame. At d_x the dolly path is still clear of
// the head (behind and a little beside the eyes), so the head goes before the camera could be inside it.
// -----------------------------------------------------------------------------------------------------------------------

#include <glm/glm.hpp>

struct PlayerCameraSettings {
    bool ThirdPersonAllowed = true;  // off: V does nothing (first person only)
    bool StartInThirdPerson = false; // Play starts over the shoulder
    // The third-person boom (metres): back from the shoulder point, the shoulder point's side offset from the pivot, and
    // its height over the pivot.
    float BoomLength = 2.50f;
    float ShoulderOffset = 0.35f;
    float ShoulderHeight = 0.30f;
    // How far the back leg also drops (m), so the camera ends lower than the shoulder point: the feet in frame. Faded out
    // with the aim (the aimed camera sits at AimShoulderHeight).
    float BoomDrop = 0.60f;
    // ... while aiming.
    float AimBoomLength = 1.10f;
    float AimShoulderOffset = 0.45f;
    float AimShoulderHeight = 0.05f;
    // The vertical FOV in third person as a fraction of the first-person one, and the aim's zoom on top of that.
    float ThirdPersonFovScale = 1.0f;
    float AimFovScale = 0.85f;
    float DollyTime = 0.6f;          // s, first <-> third person (the dolly: ToggleView)
    // V's switch in play (Player): a blink rather than the dolly. The eyes close (BlinkCloseTime), the view cuts to the
    // other at black and holds a moment (BlinkHoldTime), and they open on it (BlinkOpenTime).
    bool BlinkSwitch = true;
    float BlinkCloseTime = 0.09f;
    float BlinkHoldTime = 0.05f;
    float BlinkOpenTime = 0.18f;
    float AimBlendTime = 0.2f;       // s, into and out of the aim pull-in
    float ShoulderSwapTime = 0.25f;  // s, one shoulder to the other
    float ProbeRadius = 0.12f;       // m, the collision sphere (small, so interiors stay usable)
    float BoomReturnTime = 0.35f;    // s, the time constant a pulled-in boom eases back out with
    float CrossoverDistance = 0.30f; // m, d_x of the crossover rule above
    // Third person, the camera trails the pivot: time constants (s) across and up and down, and the most it falls behind
    // (m). Aiming takes it out (the sights stay steady on the move). 0: no lag.
    float FollowTime = 0.10f;
    float FollowTimeVertical = 0.20f;
    float FollowMaxLag = 0.35f;
    // Third person, not aiming: running (over AutoFollowMinSpeed m/s) with the mouse left alone for AutoFollowDelay s, the
    // view's yaw swings toward the way the character moves, at up to AutoFollowRate (1/s, the rate the gap closes at full
    // speed, AutoFollowFullSpeed m/s; slower walking) and never faster than AutoFollowMaxTurnRate deg/s. The move is
    // camera-relative, so a held sideways key would chase the camera round in circles: the swing fades out from
    // AutoFollowFadeAngle off the view to nothing at AutoFollowMaxAngle (running at the camera), and a sideways run only
    // bends into a wide curve.
    bool AutoFollow = true;
    float AutoFollowDelay = 1.0f;
    float AutoFollowRate = 1.5f;
    float AutoFollowMaxTurnRate = 40.0f;
    float AutoFollowFadeAngle = 60.0f;
    float AutoFollowMinSpeed = 0.5f;
    float AutoFollowFullSpeed = 3.5f;
    float AutoFollowMaxAngle = 120.0f;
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
    // The blink's switch: the eyes close, the view cuts to the other while they are shut, they open. Pressed again while
    // they close (or are shut) it does nothing more; while they open, it closes them again for the next switch.
    void BlinkToggle() {
        if (m_BlinkPhase == 0 || m_BlinkPhase == 3) m_BlinkPhase = 1;
    }
    // How shut the eyes are (0 open .. 1 shut, eased) and whether the view cut this Update (it was shut).
    float Blink() const { return m_Lid * m_Lid * (3.0f - 2.0f * m_Lid); }
    bool BlinkCut() const { return m_BlinkCut; }
    void SetThirdPerson(bool on) { m_WantThird = on; }
    void SwapShoulder() { m_SideTarget = -m_SideTarget; }
    void SetShoulder(float side) { m_SideTarget = side < 0.0f ? -1.0f : 1.0f; }
    // V again mid-way: the dolly turns round over this long (s) rather than at once (its speed carried, not reversed).
    static constexpr float kDollyTurnSeconds = 0.2f;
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
    // How first person the view is: 1 at the eyes, easing to 0 as d reaches the crossover (0 past it). What first
    // person alone has (the sights' zoom, the view model's FOV, the view's own motion) fades by it, so the crossover
    // drops nothing that still shows.
    float FirstPersonWeight() const {
        if (m_Distance <= 0.0f) return 1.0f;
        if (!(Config.CrossoverDistance > 0.0f) || m_Distance >= Config.CrossoverDistance) return 0.0f;
        const float x = m_Distance / Config.CrossoverDistance;
        return 1.0f - x * x * (3.0f - 2.0f * x);
    }

    bool WantsThirdPerson() const { return m_WantThird; }
    float Dolly() const { return m_T; }               // 0 first person .. 1 third person (linear in time)
    float Side() const { return m_Side; }             // -1 left shoulder .. +1 right (eased)
    float AimBlend() const { return m_Aim; }          // 0 .. 1 (eased)
    float SideReach() const { return m_SideReach; }   // 0..1 of the shoulder leg the walls allow (eased back out)
    float BackReach() const { return m_BackReach; }   // 0..1 of the back leg

    // Auto-follow's step: the view's yaw after `dt` (degrees), for a move of `speed` m/s heading `moveYaw`, the mouse left
    // alone `sinceLook` s, the view `viewYaw`. Unchanged when it doesn't apply (see AutoFollow*).
    static float AutoFollowYaw(const PlayerCameraSettings& s, float viewYaw, float moveYaw, float speed, float sinceLook, float dt);
    glm::vec3 FollowLag() const { return m_Lag; } // how far the trailing pivot is from the pivot (world, m)

    // The dolly's path: how far along the sideways (and up) offset and the back one the camera is at dolly t (0..1): one
    // ease in and out, the sideways part leading a little (over the shoulder); both flat at their ends.
    static float SideEase(float t);
    static float BackEase(float t);
    // The camera's offset from the pivot in the view's frame for dolly `t`, with no walls: x right, y up, z back.
    glm::vec3 PathOffset(float t, float side, float aim) const;
    // The back leg's drop at dolly t and aim blend (part of PathOffset's y).
    float BackDrop(float t, float aim) const;

private:
    bool m_WantThird = false;
    bool m_Snap = true;
    int m_BlinkPhase = 0;     // 0 open, 1 closing, 2 shut (the cut made), 3 opening
    float m_Lid = 0.0f;       // 0 open .. 1 shut (linear in time)
    float m_BlinkHeld = 0.0f; // s shut so far
    bool m_BlinkCut = false;
    float m_T = 0.0f;
    float m_TRate = 0.0f; // the dolly's rate now (t/s, signed): turned round mid-way, eased over kDollyTurnSeconds
    float m_SideTarget = 1.0f, m_SideLinear = 1.0f, m_Side = 1.0f;
    float m_AimLinear = 0.0f, m_Aim = 0.0f;
    float m_SideReach = 1.0f, m_BackReach = 1.0f;
    glm::vec3 m_Position{0.0f};
    glm::vec3 m_Lag{0.0f}; // the trailing pivot, from the pivot
    glm::vec3 m_LastPivot{0.0f};
    bool m_HaveLastPivot = false;
    float m_Fov = 60.0f;
    float m_Distance = 0.0f;
};
