#pragma once

#include <glm/glm.hpp>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// The animation debug overlay's data (F10, AnimDebugSession): the player's body frame by frame for the last kSeconds of
// Play - the feet (plants, lock, slide, stance), the clip motion matching plays (take, frame, each jump and why) and the
// body's bounce (pelvis, head, eye, chest, the hands off the grip). Plain data, no engine types: AnimCapture fills a Frame
// from BodyDebug::Info() and the matcher after the pose, the overlay draws the ring, the unit tests feed it scripts.
namespace AnimDebug {

enum FrameFlag : std::uint16_t {
    kMoving = 1 << 0,    // the move input is held
    kSprint = 1 << 1,
    kCrouch = 1 << 2,
    kArmed = 1 << 3,     // a gun in hand
    kGrounded = 1 << 4,
    kStill = 1 << 5,     // the body stands (BodyDebug Still)
    kTurning = 1 << 6,   // a turn-in-place clip carries it round
    kSearched = 1 << 7,  // motion matching searched this frame ...
    kJumped = 1 << 8,    // ... and jumped to another frame
    kMm = 1 << 9,        // motion matching poses the body (the clip fields are set)
    kPlantedL = 1 << 10, // each foot planted (the foot slide meter's contact rule)
    kPlantedR = 1 << 11,
    kSwingL = 1 << 12,   // each foot swinging: moving over the ground faster than kSwingSpeed
    kSwingR = 1 << 13,
};
constexpr float kSwingSpeed = 1.5f; // m/s: a step's swing (a walk's swing foot peaks ~3.7, a lifted-and-replanted one ~0.6)
constexpr std::uint8_t kGaitWalk = 1; // MotionLabel::Walk (the clip's gait)

struct Frame {
    float Time = 0.0f, Dt = 0.0f; // the game clock (s since the recording began) and this step
    std::uint16_t Flags = 0;
    glm::vec3 Feet{0.0f};        // the capsule's feet (world)
    float BodyYawDeg = 0.0f;     // the body's heading
    float Speed = 0.0f;          // the capsule's planar speed (m/s)
    glm::vec2 Move{0.0f};        // the move input (right, forward)
    // The feet, [0] left [1] right.
    glm::vec3 Foot[2] = {glm::vec3(0.0f), glm::vec3(0.0f)}; // as drawn after foot IK (world)
    float Lift[2] = {0.0f, 0.0f};  // m each animated foot stands over the body's base
    float Lock[2] = {0.0f, 0.0f};  // 1 while the foot lock holds the foot (BodyDebug FootLock)
    float Slide[2] = {0.0f, 0.0f}; // m a planted foot has moved over the ground since it settled (0 lifted)
    float StanceWidth = 0.0f;      // m left foot minus right along the body's left (< 0 crossed)
    float FootWeight = 0.0f;       // 0..1 foot IK
    float MeterDrift = -1.0f;      // m: a plant the foot slide meter judged this frame (IK::FootSlideMeter), < 0 none
    // The clip (kMm).
    std::uint32_t MmFrame = 0;
    int Clip = -1;                 // the take (MotionDatabase::ClipOf)
    std::uint8_t Style = 0, Gait = 0;
    std::int8_t Cause = -1;        // the search's cause (MotionMatcher::Cause) when kSearched
    float Cost = 0.0f, PlayingCost = -1.0f; // the search's winner and the playing frame's (-1: it didn't pass)
    float PlayRate = 1.0f;
    // The bounce.
    float PelvisHeight = 0.0f;   // m over the body's base, as drawn
    float HeadHeight = 0.0f;     // m the clip's head over the base
    float EyeHeight = 0.0f;      // m the body's eye over the capsule's feet
    float ChestPitchDeg = 0.0f, ChestRollDeg = 0.0f;
    float HandGap[2] = {0.0f, 0.0f};      // m each body hand off the rig's (armed)
    float TwinHandGap[2] = {-1.0f, -1.0f}; // m each world twin's hand off the world gun (-1: none)
    float ArmsWeight = 0.0f;
    std::uint8_t Jank = 0; // a bit (1 << FirstPersonJankEvent::Kind) per kind the first-person jank meter flagged this frame

    bool Planted(int side) const { return (Flags & (side == 0 ? kPlantedL : kPlantedR)) != 0; }
    bool Swinging(int side) const { return (Flags & (side == 0 ? kSwingL : kSwingR)) != 0; }
};

// The last frames, oldest first. Allocated once (Reserve); Push copies one Frame and never allocates.
class Recorder {
public:
    static constexpr float kSeconds = 10.0f;
    static constexpr std::size_t kDefaultCapacity = 1440; // 10 s at 144 fps

    void Reserve(std::size_t frames);
    void Clear() { m_Head = m_Count = 0; }
    void Push(const Frame& f);
    std::size_t Size() const { return m_Count; }
    std::size_t Capacity() const { return m_Ring.size(); }
    bool Empty() const { return m_Count == 0; }
    const Frame& At(std::size_t i) const { return m_Ring[(m_Head + i) % m_Ring.size()]; } // 0 = oldest
    const Frame& Latest() const { return At(m_Count - 1); }
    // The first frame within `seconds` of frame `last` (inclusive).
    std::size_t FirstWithin(std::size_t last, float seconds) const;

private:
    std::vector<Frame> m_Ring;
    std::size_t m_Head = 0, m_Count = 0;
};

// --- Readings over a stretch of the ring [from, to] (inclusive) ----------------------------------------------------------

// A step: a foot coming down after it swung (the plant's first frame; heel strike to the other foot's heel strike is one
// step). A plant counts from kMinPlant s, and a lift under kMinLift s doesn't end one. A foot that comes down again without
// having swung since its last plant - lifted and put back - is a re-plant, not a step (`replants`, optional, gets those).
constexpr float kMinPlant = 0.1f, kMinLift = 0.06f;
struct Step {
    int Side = 0;
    float Time = 0.0f;
    std::size_t Index = 0;
};
std::vector<Step> Steps(const Recorder& r, std::size_t from, std::size_t to, std::vector<Step>* replants = nullptr);

// Both feet off the ground while the clip walks (a walk always has a foot down; a jog's flight is its own): each stretch of
// at least two frames.
struct Flights { int Count = 0; float Longest = 0.0f; std::vector<std::pair<float, float>> Spans; };
Flights WalkFlights(const Recorder& r, std::size_t from, std::size_t to);

// The step rhythm: the time from a left plant to the next right one and from a right to the next left (each the median), over the last
// `count` alternating steps. Even walking has the two equal; a skip makes one short and the other long.
struct Rhythm {
    float LeftToRight = 0.0f, RightToLeft = 0.0f; // median seconds
    int Pairs = 0;                                // intervals averaged (both kinds)
    // The longer over the shorter (1 = even); 0 without both kinds.
    float Unevenness() const;
};
Rhythm StepRhythm(const std::vector<Step>& steps, int count = 6);

// The step intervals themselves, oldest first: each is the time from a plant to the next plant of the other foot, tagged
// by the foot that came down first (0: left to right).
struct Interval { int From = 0; float Seconds = 0.0f; };
std::vector<Interval> StepIntervals(const std::vector<Step>& steps);

// Motion matching's jumps a second over the stretch.
float JumpsPerSecond(const Recorder& r, std::size_t from, std::size_t to);

// A flicker: two takes jumped between back and forth (A -> B -> A ...) within `window` seconds of each other. The pair
// with the most such returns over the stretch; Returns 0 when none.
struct Flicker { int A = -1, B = -1, Returns = 0; };
Flicker FindFlicker(const Recorder& r, std::size_t from, std::size_t to, float window = 1.0f);

// The worst planted-foot slide over the stretch (m), and on which side (-1 none).
float WorstSlide(const Recorder& r, std::size_t from, std::size_t to, int* side = nullptr);

} // namespace AnimDebug
