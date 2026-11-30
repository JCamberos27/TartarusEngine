#pragma once

#include "AnimRecorder.h"
#include "Camera.h"
#include "FirstPersonJankMeter.h"
#include "IK.h"
#include "MotionMatching/MotionMatcher.h"
#include "PoseRing.h"

#include <imgui.h>

#include <algorithm>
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
// to watch the world body from outside. Paused, the recording rewinds: the arrows, Home / End or a drag on the timelines
// move a cursor through it and the body stands as it did at that frame (PoseRing), the readings with it; in third person a
// right drag orbits the camera round the body. Off by default: with the overlay off nothing is recorded or drawn (unless Always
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

    // This frame's camera. `collide`: cast against the world (Play); `player` gives the near / far planes. `snap`: straight
    // onto `feet` and `yawDeg` (a paused rewind jumps from frame to frame).
    void Update(CamMode mode, const glm::vec3& feet, float yawDeg, float dt, const Camera& player, bool collide, bool snap = false);
    void Reset() { m_Have = false; m_OrbitYaw = m_OrbitPitch = 0.0f; }
    // Turns the camera round the body by these degrees (a paused right drag): yaw about the vertical, pitch up and down.
    void Orbit(float yawDeg, float pitchDeg);
    void ResetOrbit() { m_OrbitYaw = m_OrbitPitch = 0.0f; }
    static constexpr float kMaxOrbitPitch = 60.0f;
    const Camera& Cam() const { return m_Cam; }

private:
    Camera m_Cam;
    bool m_Have = false;
    float m_Yaw = 0.0f;      // the eased heading the camera follows (deg)
    glm::vec3 m_Feet{0.0f};  // ... and the eased feet
    CamMode m_Mode = CamMode::FirstPerson;
    float m_OrbitYaw = 0.0f, m_OrbitPitch = 0.0f; // deg (Orbit)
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
    static constexpr float kWindow = 5.0f; // seconds the timelines show
    bool OverlayOn() const { return m_Overlay; }
    CamMode Mode() const { return m_Cam; }
    bool Recording() const { return m_Overlay || m_AlwaysRecord; }

    void BeginPlay();
    void EndPlay();
    // After the pose (PlayFrame, once the world gun is placed): records this frame. Nothing while not Recording() or
    // paused (`gameDt` 0).
    void Capture(const World& world, const FirstPersonBody& body, const FirstPersonPresentation& presentation,
                 const Player& player, float gameDt);
    // The camera the Game view renders through: the third-person one while it is on, the cursor frame's eye while a first-
    // person view is rewound (null: the player's own). ThirdPerson() says which kind of view it is.
    const Camera* View(const Camera& player, float dt);
    bool ThirdPerson() const { return m_Cam != CamMode::FirstPerson && m_HaveBody; }
    // The overlay over the Game view's image rect (ImGui foreground), while on.
    void Draw(ImVec2 min, ImVec2 max) const;
    // Ctrl+F10: the recording, the input with it, saved to MomentsDir() as MomentFileName(now) (AnimMoment.h) for a session
    // to replay (--npc-test animreplay). `path` gets the file; false with `error` set when nothing was recorded (the
    // overlay and Always Record off) or the file couldn't be written.
    bool SaveMoment(const std::string& scene, const std::string& build, std::string& path, std::string& error) const;

    // --- The playback (--npc-test animreplay, a saved moment with poses) ----------------------------------------------------
    // This frame, once captured, the body shows the saved pose `pose` (PoseRing::Save's bytes; null or empty: none) and the
    // cameras follow `recorded` - what was seen, not simulated. Both must outlive the frame (the replay's moment holds them).
    void SetPlayback(const std::vector<unsigned char>* pose, const Frame* recorded);
    // After Capture (PlayFrame): puts this frame's pose on the body (by place in the body's list of entities), then checks
    // it - the foot bones against the ones the recording read.
    void Playback(World& world, const FirstPersonBody& body);
    struct PlaybackStats {
        int Shown = 0, NoPose = 0, Failed = 0;
        int FeetChecked = 0;  // foot bones compared (two a shown frame)
        float FootErr = 0.0f; // m: the worst foot bone off the recording's
        std::string Error;    // the first frame that couldn't go on
    };
    const PlaybackStats& Played() const { return m_Played; }

    // --- The rewind (paused Play, the overlay on) -------------------------------------------------------------------------
    // What the keys and the mouse did this frame (App fills it before the frame's simulation).
    struct ScrubInput {
        bool Back = false, Forward = false, Back10 = false, Forward10 = false; // went down this frame
        bool BackHeld = false, ForwardHeld = false, Back10Held = false, Forward10Held = false;
        bool Oldest = false, Newest = false;
        bool Mouse = false;            // the mouse is over the Game view and free (no text input, the game doesn't own it)
        ImVec2 MousePos{0.0f, 0.0f}, MouseDelta{0.0f, 0.0f};
        bool LeftClicked = false, LeftDown = false, RightDown = false;
    };
    void SetPaused(bool paused);
    bool Scrubbing() const { return m_Paused && m_Overlay && !m_Rec.Empty(); }
    // A held key steps after kRepeatDelay s, then every kRepeatEvery s.
    static constexpr float kRepeatDelay = 0.35f, kRepeatEvery = 1.0f / 30.0f;
    void Scrub(const ScrubInput& in, float dt);
    // Before the frame's simulation: a frame that simulates (Play, or a Step) gets the live pose back first and the cursor
    // goes to the newest frame; paused, the cursor's frame is put on the body.
    void SyncPose(World& world, bool simulates);
    // The frame shown: an index into Rec() (the newest unless rewound).
    std::size_t Cursor() const { return m_Rec.Empty() ? 0 : m_Rec.Size() - 1 - std::min(m_Back, m_Rec.Size() - 1); }
    const PoseRing& Poses() const { return m_Poses; }
    // The cursor's frame has the body's pose (recorded while the overlay was on; Always Record alone keeps the readings).
    bool CursorHasPose() const;

    const Recorder& Rec() const { return m_Rec; }
    // The body's foot lock as it stood after recorded frame `i` (0 = oldest; a saved moment's replay starts from it).
    const IK::FootLock& LockAt(std::size_t i) const { return m_Locks[m_Rec.SlotOf(i)]; }
    // The take's name (empty: no database or out of range).
    std::string ClipName(int clip) const;
    // The motion database the recording's clip indices are into: its frames and takes (false: none seen yet).
    bool DbShape(std::uint32_t& frames, std::uint32_t& clips) const;

private:
    void CaptureFrame(const World& world, const FirstPersonBody& body, const FirstPersonPresentation& presentation,
                      const Player& player, float gameDt);
    void DrawOverlay(ImVec2 min, ImVec2 max) const;
    void StepCursor(long frames);
    Recorder m_Rec;
    std::vector<IK::FootLock> m_Locks; // the body's foot lock with each frame, in m_Rec's slots (LockAt)
    // The playback.
    const std::vector<unsigned char>* m_PlayPose = nullptr;
    const Frame* m_PlayFrame = nullptr;   // set for this frame (SetPlayback)
    const Frame* m_PlayedFrame = nullptr; // played this frame (View's first-person eye)
    PoseRing m_PlayRing;                  // (ApplySaved's scratch and caches)
    PlaybackStats m_Played;
    PoseRing m_Poses;                 // the body as drawn, in step with m_Rec (empty frames while the overlay was off)
    PoseRing m_Live;                   // the body as it stood when the rewind first put a recorded pose on (put back after)
    std::vector<entt::entity> m_Placed; // the entities the pose ring records (as of the last capture)
    const std::vector<entt::entity> m_NoEntities;
    // The rewind.
    static constexpr std::size_t kLive = (std::size_t)-1;
    bool m_Paused = false;
    std::size_t m_Back = 0;            // frames back from the newest the cursor is
    std::size_t m_Shown = kLive;       // frames back of the pose put on the body (kLive: the body's own)
    float m_HoldT = 0.0f, m_RepeatT = 0.0f;
    bool m_Dragging = false, m_Orbiting = false;
    float m_ViewEnd = 0.0f;            // the timelines' window end (s) while rewound
    // The timelines' span on screen as last drawn (x0..x1 over y0..y1) and their window's start time: a drag maps through it.
    mutable float m_TlX0 = 0.0f, m_TlX1 = 0.0f, m_TlY0 = 0.0f, m_TlY1 = 0.0f, m_TlT0 = 0.0f;
    bool m_Overlay = false, m_AlwaysRecord = false, m_Timings = false;
    // The timings (SetTimings): sums and worsts in microseconds since the last print.
    mutable double m_PushUs = 0.0, m_CaptureUs = 0.0, m_CaptureMaxUs = 0.0, m_DrawUs = 0.0, m_DrawMaxUs = 0.0;
    mutable int m_CaptureN = 0, m_DrawN = 0;
    CamMode m_Cam = CamMode::FirstPerson;
    ThirdPersonCam m_Tp;
    Camera m_FpCam; // first person, rewound: the cursor frame's eye
    bool m_HaveBody = false;           // the last capture had a body
    glm::vec3 m_LastFeet{0.0f};
    float m_LastYaw = 0.0f;
    // Capture's running state.
    float m_Time = 0.0f;
    FootContact m_Contact[2]; // each foot's contact with the ground (its sole: heel and toe tip)
    std::array<int, MotionMatcher::CauseCount> m_PrevSearchesBy{};
    int m_PrevSearches = -1;
    const MotionDatabase* m_Db = nullptr;
    FirstPersonJankMeter m_Jank;
    std::size_t m_JankSeen = 0;
    IK::FootSlideMeter m_Slide;
};

} // namespace AnimDebug
