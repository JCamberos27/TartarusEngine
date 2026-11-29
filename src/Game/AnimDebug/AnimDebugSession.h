#pragma once

#include "AnimRecorder.h"
#include "Camera.h"
#include "FirstPersonJankMeter.h"
#include "IK.h"
#include "MotionMatching/MotionMatcher.h"

#include <imgui.h>

#include <array>
#include <cstdint>
#include <string>

class FirstPersonBody;
class FirstPersonPresentation;
class MotionDatabase;
class Player;
class World;

// The animation debug overlay (F10) over the Game view while playing: the player's body - its feet and step rhythm, the
// clip motion matching plays, its bounce - recorded for the last Recorder::kSeconds, and a third-person camera (Shift+F10)
// to watch the world body from outside. Off by default: with the overlay off nothing is recorded or drawn (unless Always
// Record is on), and the game view keeps the player's camera. Editor Play only (App wires it; a player build never does).
namespace AnimDebug {

enum class CamMode : int { FirstPerson = 0, Chase, Feet, Count };
const char* CamModeName(CamMode m);

// The third-person cameras. Chase: behind the view's heading and above, the whole body in frame (the world twins and the
// world gun - what every other view shows). Feet: low, front right of the body's heading, on the steps and plants. Both
// ease after the body (a turn swings them round smoothly) and never come inside the body: a wall between the body and the
// camera pulls it in, and where that would bring it within kClearance of the capsule's axis it rises over the body instead.
class ThirdPersonCam {
public:
    static constexpr float kClearance = 0.9f; // m from the capsule's axis, at any height up to kBodyTop
    static constexpr float kBodyTop = 2.0f;   // m over the feet the clearance holds to (a standing body's head is ~1.75)
    static constexpr float kFov = 60.0f;

    // Where `mode` puts the camera with nothing in the way, and where it looks: off the feet, `yawDeg` the heading it follows
    // (the body's: +Z at 0, as BodyDebug's BodyYawDeg).
    static void Placement(CamMode mode, const glm::vec3& feet, float yawDeg, glm::vec3& eye, glm::vec3& target);
    // The camera's distance off the capsule's axis where it is within the body's height (else how far over the body's top).
    static float Clearance(const glm::vec3& eye, const glm::vec3& feet);
    // Pulls `eye` toward `target` to `wallDistance` (a cast from the target; < 0: nothing in the way) and, where that is
    // within the clearance, puts it over the body looking down at the target.
    static glm::vec3 Resolve(const glm::vec3& eye, const glm::vec3& target, const glm::vec3& feet, float wallDistance);

    // This frame's camera. `collide`: cast against the world (Play); `player` gives the near / far planes.
    void Update(CamMode mode, const glm::vec3& feet, float yawDeg, float dt, const Camera& player, bool collide);
    void Reset() { m_Have = false; }
    const Camera& Cam() const { return m_Cam; }

private:
    Camera m_Cam;
    bool m_Have = false;
    float m_Yaw = 0.0f;      // the eased heading the camera follows (deg)
    glm::vec3 m_Feet{0.0f};  // ... and the eased feet
    CamMode m_Mode = CamMode::FirstPerson;
};

class Session {
public:
    static Session& Get();

    // App sets these from the editor settings each frame (F10 / Shift+F10 change them there).
    void SetOverlay(bool on);
    void SetCamMode(CamMode m);
    void SetAlwaysRecord(bool on) { m_AlwaysRecord = on; }
    // Print Capture's and Draw's cost (mean and worst, microseconds) every kTimingFrames captures (TARTARUS_ANIM_OVERLAY).
    void SetTimings(bool on) { m_Timings = on; }
    static constexpr int kTimingFrames = 1200;
    bool OverlayOn() const { return m_Overlay; }
    CamMode Mode() const { return m_Cam; }
    bool Recording() const { return m_Overlay || m_AlwaysRecord; }

    void BeginPlay();
    void EndPlay();
    // After the pose (PlayFrame, once the world gun is placed): records this frame. Nothing while not Recording() or
    // paused (`gameDt` 0).
    void Capture(const World& world, const FirstPersonBody& body, const FirstPersonPresentation& presentation,
                 const Player& player, float gameDt);
    // The camera the Game view renders through: the third-person one while it is on (null: the player's own).
    const Camera* View(const Camera& player, float dt);
    bool ThirdPerson() const { return m_Cam != CamMode::FirstPerson && m_HaveBody; }
    // The overlay over the Game view's image rect (ImGui foreground), while on.
    void Draw(ImVec2 min, ImVec2 max) const;

    const Recorder& Rec() const { return m_Rec; }
    // The take's name (empty: no database or out of range).
    std::string ClipName(int clip) const;

private:
    void CaptureFrame(const World& world, const FirstPersonBody& body, const FirstPersonPresentation& presentation,
                      const Player& player, float gameDt);
    void DrawOverlay(ImVec2 min, ImVec2 max) const;
    Recorder m_Rec;
    bool m_Overlay = false, m_AlwaysRecord = false, m_Timings = false;
    // The timings (SetTimings): sums and worsts in microseconds since the last print.
    mutable double m_CaptureUs = 0.0, m_CaptureMaxUs = 0.0, m_DrawUs = 0.0, m_DrawMaxUs = 0.0;
    mutable int m_CaptureN = 0, m_DrawN = 0;
    CamMode m_Cam = CamMode::FirstPerson;
    ThirdPersonCam m_Tp;
    bool m_HaveBody = false;           // the last capture had a body
    glm::vec3 m_LastFeet{0.0f};
    float m_LastYaw = 0.0f;
    // Capture's running state.
    float m_Time = 0.0f;
    // Each foot's contact (the foot slide meter's rule, followed frame by frame): its floor, frames down, and where it settled.
    struct Contact {
        bool Have = false;
        float Floor = 0.0f, BallFloor = 0.0f, Low = 9.0f;
        int Frames = 0;
        glm::vec2 At{0.0f}, Ball{0.0f};
        glm::vec2 Prev{0.0f}, PrevBall{0.0f}; // last frame's, for the speed
    };
    static constexpr float kStillHeight = 0.06f, kStillSpeed = 0.3f; // m, m/s: a foot this low and this still is down
    Contact m_Contact[2];
    std::array<int, MotionMatcher::CauseCount> m_PrevSearchesBy{};
    int m_PrevSearches = -1;
    const MotionDatabase* m_Db = nullptr;
    FirstPersonJankMeter m_Jank;
    std::size_t m_JankSeen = 0;
    IK::FootSlideMeter m_Slide;
};

} // namespace AnimDebug
