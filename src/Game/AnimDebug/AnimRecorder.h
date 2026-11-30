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
// Frame::InKeys: the keys the player held (Sprint, Crouch, Walk, Aim), pressed (Jump), and the sprint under way (Run:
// Player::SprintHeld - what a script asks for with ScriptRun).
enum InputKey : std::uint8_t {
    kKeySprint = 1 << 0,
    kKeyRun = 1 << 1,
    kKeyCrouch = 1 << 2,
    kKeyWalk = 1 << 3,
    kKeyJump = 1 << 4,
    kKeyAim = 1 << 5,
    kKeyArmed = 1 << 6, // the gun is in hand (the replay equips it)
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
    // The player's eye as the arms and the body were placed against it (the rewind views a first-person frame through it).
    glm::vec3 EyePos{0.0f};
    float EyeYaw = 0.0f, EyePitch = 0.0f, EyeRoll = 0.0f, EyeFov = 0.0f;
    // The player's input this frame (Player::LastInput), what a saved moment replays (AnimMoment, --npc-test animreplay): the
    // move axes, the keys (InputKey bits), and the look the player's own update ended with (before the weapon's kick).
    glm::vec2 InMove{0.0f};
    std::uint8_t InKeys = 0;
    float InYaw = 0.0f, InPitch = 0.0f;
    glm::vec3 Velocity{0.0f}; // the capsule's (world, m/s)
    std::int8_t WeaponSlot = -1; // the gun's slot (-1: none)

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
    // Where frame `i` (0 = oldest) sits in the ring's storage: a parallel array of Capacity() keeps its own data in step.
    std::size_t SlotOf(std::size_t i) const { return (m_Head + i) % m_Ring.size(); }
    // The first frame within `seconds` of frame `last` (inclusive).
    std::size_t FirstWithin(std::size_t last, float seconds) const;

private:
    std::vector<Frame> m_Ring;
    std::size_t m_Head = 0, m_Count = 0;
};

// The rewind (paused): the frame nearest time `t` (the oldest / newest past either end; 0 on an empty ring).
std::size_t FrameAt(const Recorder& r, float t);
// The timelines' window end (s) while rewound: from `prevEnd`, moved the least that keeps `cursor` in the window's middle
// half, then held within [oldest + window, newest] (the newest when the recording is shorter than the window).
float ScrubViewEnd(float prevEnd, float cursor, float oldest, float newest, float window);

// --- Readings over a stretch of the ring [from, to] (inclusive) ----------------------------------------------------------

// A step: a foot coming down after it swung (the plant's first frame; heel strike to the other foot's heel strike is one
// step). A plant counts from kMinPlant s (a shuffle's taps are down 0.07-0.08 s), and a lift under kMinLift s doesn't end one. A foot that comes down again without
// having swung since its last plant - lifted and put back - is a re-plant, not a step (`replants`, optional, gets those).
constexpr float kMinPlant = 0.05f, kMinLift = 0.06f;
struct Step {
    int Side = 0;
    float Time = 0.0f;
    std::size_t Index = 0;
};
std::vector<Step> Steps(const Recorder& r, std::size_t from, std::size_t to, std::vector<Step>* replants = nullptr);

// Both feet off the ground while the clip walks (a walk always has a foot down; a jog's flight is its own): each stretch of
// at least kMinFlight s (a jog start labelled walk can lift both feet for a frame or two; 3 frames at 60 fps).
constexpr float kMinFlight = 0.05f;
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
// by the foot that came down first (0: left to right). With the recorder: the capsule's mean speed over it and the step's
// length (that speed times the time).
// FromStand: the step before came within kFromStand s of a stand (the capsule under 0.3 m/s): a start's first steps are short.
constexpr float kFromStand = 0.5f;
struct Interval { int From = 0; float Seconds = 0.0f, Start = 0.0f, Speed = 0.0f, Meters = 0.0f; bool Repeat = false, FromStand = false; };
std::vector<Interval> StepIntervals(const std::vector<Step>& steps, const Recorder* r = nullptr);
// Every step's gap from the step before it, whichever foot that was (From: the foot that comes down; Repeat: the same
// foot as the step before - a double step, the other foot never stepped). A shuffle shows here, where the alternating
// intervals above skip it.
std::vector<Interval> StepGaps(const std::vector<Step>& steps, const Recorder* r = nullptr);

// Short steps: a walk or a jog's step is ~0.65-0.75 m long whatever its speed (the testbed: walk 0.58 s at 1.26 m/s, jog
// 0.4 s at 1.81); a shuffle's half-length steps (strafe and transition takes on a straight walk, 15-22 frames against the
// walk loop's 34-36) are under kShortStep. Counted from `since` (s), moving at kShortStepSpeed or more.
constexpr float kShortStep = 0.45f, kShortStepSpeed = 0.9f;
struct ShortSteps { int Count = 0, Repeats = 0; float Shortest = 0.0f; };
ShortSteps FindShortSteps(const std::vector<Interval>& gaps, float since); // (Repeats: double steps, moving, from `since`; not FromStand)

// One foot's contact with the ground, frame by frame, from its ankle and ball bones (world) and the ground's height under
// it. What touches is the sole: a heel strike stands the ankle ~2 cm over its flat height with the toes up, and a push-off
// rolls onto the toe tip with the ball joint ~4 cm up - an ankle-or-ball rule reads both as off the ground (a walk with
// both feet "up" 8-11 frames a step). The heel (kHeelBack behind the ankle) and the toe tip (kToeAhead past the ball) are
// placed on the ground as the foot stands flat - its ankle and ball at their lowest (each its own floor, creeping up
// 1 cm/s, learnt only while the foot is over the ground: kFloorAnkleMin, the ball above -kSoleContact) - and ride the ankle-ball line rigidly from there. Down: the lower of the two within kSoleContact of the ground
// for kSettle s, or low (kStillHeight) and nearly still (kStillSpeed: a jog's forefoot plant); never while the contact point
// (the lower of the two) moves faster than kPlantSpeed over the ground (a swing passing low). The foot's own speed (the
// slower of the ankle and the ball) over kSwingSpeed is a swing.
class FootContact {
public:
    static constexpr float kHeelBack = 0.03f, kToeAhead = 0.05f, kSoleContact = 0.02f;
    static constexpr float kStillHeight = 0.06f, kStillSpeed = 0.3f;
    static constexpr float kPlantSpeed = 0.8f; // m/s, the contact point (the lower of heel and toe tip): a planted one stays put
    static constexpr float kSettle = 0.05f;    // s down before it counts as planted (in seconds: any frame rate reads alike)
    static constexpr float kFloorAnkleMin = 0.04f; // m: an ankle lower than this is under the ground, not a flat foot (~7-9 cm)
    struct Result {
        bool Planted = false, Swinging = false;
        float Sole = 0.0f;  // m: the sole's lowest point (heel or toe tip) over the ground
        float Slide = 0.0f; // m a planted foot has moved over the ground since it settled (the lesser of ankle and ball)
    };
    Result Step(const glm::vec3& ankle, const glm::vec3& ball, float ground, float dt);
    void Reset() { *this = FootContact{}; }
    // The heel and the toe tip (world) as of the last Step.
    glm::vec3 Heel() const { return m_Heel; }
    glm::vec3 Toe() const { return m_Toe; }

private:
    bool m_Have = false, m_HaveFloor = false;
    float m_AnkleFloor = 0.0f, m_BallFloor = 0.0f; // the ankle's and the ball's lowest over the ground (creeping up)
    glm::vec2 m_Prev{0.0f}, m_PrevBall{0.0f};
    glm::vec2 m_PrevHeel{0.0f}, m_PrevToe{0.0f}; // last frame's sole points (the contact point's speed)
    bool m_HavePivot = false;
    float m_DownTime = 0.0f; // s down without a break
    bool m_Planted = false;
    float m_Low = 9.0f;
    glm::vec2 m_At{0.0f}, m_Ball{0.0f};
    glm::vec3 m_Heel{0.0f}, m_Toe{0.0f};
};

// Motion matching's jumps a second over the stretch.
float JumpsPerSecond(const Recorder& r, std::size_t from, std::size_t to);

// A flicker: two takes jumped between back and forth (A -> B -> A ...) within `window` seconds of each other. The pair
// with the most such returns over the stretch; Returns 0 when none.
struct Flicker { int A = -1, B = -1, Returns = 0; };
Flicker FindFlicker(const Recorder& r, std::size_t from, std::size_t to, float window = 1.0f);

// The worst planted-foot slide over the stretch (m), and on which side (-1 none).
float WorstSlide(const Recorder& r, std::size_t from, std::size_t to, int* side = nullptr);

} // namespace AnimDebug
