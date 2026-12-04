// The animation debug overlay (F10, Game/AnimDebug): the recorder's ring, its readings (steps, rhythm, jumps, flicker,
// slide) on scripted frames, and the third-person camera's placement - never inside the body, walls or not.
#include "UnitTestSupport.h"

#include "../Game/AnimDebug/AnimDebugSession.h"
#include "../Game/AnimDebug/AnimMoment.h"
#include "../Game/AnimDebug/AnimRecorder.h"
#include "../Game/ThirdPersonView.h"
#include "../Game/World.h" // ComposeTransform

#include <glm/gtc/quaternion.hpp>

#include <cmath>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace {

using namespace AnimDebug;

// A walk: each foot planted for `stance` s out of every `cycle` s, the right `offset` s after the left, swinging through
// the middle of the time between (0.1 s off either end); 60 fps, the clip's gait a walk, grounded.
Recorder Walk(float seconds, float cycle, float stance, float offset, std::size_t capacity = 2000) {
    Recorder r;
    r.Reserve(capacity);
    const float dt = 1.0f / 60.0f;
    for (int i = 0; i * dt < seconds; ++i) {
        Frame f;
        f.Time = (float)i * dt;
        f.Dt = dt;
        f.Flags = kMm | kGrounded;
        f.Gait = kGaitWalk;
        const float phase[2] = {std::fmod(f.Time, cycle), std::fmod(f.Time - offset + cycle * 10.0f, cycle)};
        for (int s = 0; s < 2; ++s) {
            if (phase[s] < stance) f.Flags |= s == 0 ? kPlantedL : kPlantedR;
            else if (phase[s] > stance + 0.1f && phase[s] < cycle - 0.1f) f.Flags |= s == 0 ? kSwingL : kSwingR;
        }
        r.Push(f);
    }
    return r;
}

void TestRingWraps() {
    Recorder r;
    r.Reserve(4);
    CHECK(r.Empty());
    for (int i = 0; i < 6; ++i) {
        Frame f;
        f.Time = (float)i;
        r.Push(f);
    }
    CHECK(r.Size() == 4);
    CHECK(r.Capacity() == 4);
    CHECK(r.At(0).Time == 2.0f); // the oldest kept
    CHECK(r.Latest().Time == 5.0f);
    CHECK(r.FirstWithin(3, 1.5f) == 2); // times 4, 5 are within 1.5 s of 5
    r.Clear();
    CHECK(r.Empty());
    Recorder lazy; // Push before Reserve takes the default capacity
    lazy.Push(Frame{});
    CHECK(lazy.Capacity() == Recorder::kDefaultCapacity);
}

void TestStepRhythm() {
    // Even: the right plants half a cycle after the left.
    const Recorder even = Walk(4.0f, 1.0f, 0.6f, 0.5f);
    const std::vector<Step> s = Steps(even, 0, even.Size() - 1);
    CHECK(s.size() >= 6);
    const Rhythm r = StepRhythm(s);
    CHECK(r.Pairs >= 4);
    CHECK(std::fabs(r.LeftToRight - 0.5f) < 0.03f);
    CHECK(std::fabs(r.RightToLeft - 0.5f) < 0.03f);
    CHECK(r.Unevenness() < 1.1f);
    // A skip: the right comes down 0.3 s after the left, the left 0.7 s after the right.
    const Recorder skip = Walk(4.0f, 1.0f, 0.6f, 0.3f);
    const Rhythm k = StepRhythm(Steps(skip, 0, skip.Size() - 1));
    CHECK(std::fabs(k.LeftToRight - 0.3f) < 0.03f);
    CHECK(std::fabs(k.RightToLeft - 0.7f) < 0.03f);
    CHECK(k.Unevenness() > 2.0f);
    // The lock's one-frame catches are not steps, and a two-frame let-go doesn't split a plant: the even walk with both added
    // reads the same.
    {
        Recorder noisy;
        noisy.Reserve(2000);
        for (std::size_t i = 0; i < even.Size(); ++i) {
            Frame f = even.At(i);
            const int fr = (int)i % 60; // the left plants on frames 0-35 of each second, the right on 30-59 and 0-5
            if (fr == 45) f.Flags |= kPlantedL;                      // a catch mid-swing
            if (fr == 15 || fr == 16) f.Flags &= ~(std::uint16_t)kPlantedL; // let go for two frames mid-plant
            noisy.Push(f);
        }
        const Rhythm n = StepRhythm(Steps(noisy, 0, noisy.Size() - 1));
        CHECK(std::fabs(n.LeftToRight - 0.5f) < 0.03f);
        CHECK(std::fabs(n.RightToLeft - 0.5f) < 0.03f);
        CHECK(Steps(noisy, 0, noisy.Size() - 1).size() == s.size());
    }
    // The first step off a stand (1.2 s) doesn't make an even walk uneven; a gait uneven step after step stays uneven.
    {
        std::vector<Step> start = {{1, 0.0f, 0}, {0, 1.2f, 1}, {1, 1.7f, 2}, {0, 2.2f, 3}, {1, 2.7f, 4}, {0, 3.2f, 5}, {1, 3.7f, 6}};
        CHECK(StepRhythm(start).Unevenness() < 1.05f);
        std::vector<Step> limp = {{0, 0.0f, 0}, {1, 0.3f, 1}, {0, 1.0f, 2}, {1, 1.3f, 3}, {0, 2.0f, 4}, {1, 2.3f, 5}, {0, 3.0f, 6}};
        CHECK(StepRhythm(limp).Unevenness() > 2.0f);
    }
    // The walk the testbed showed (11-29): the trailing foot let go, lifted a few cm without swinging and put back down as
    // the leading heel lands - both feet off the ground in between. The put-back is a re-plant, not a step (it read as
    // steps 0.05 s apart), and the gap is a walk flight.
    {
        Recorder hop;
        hop.Reserve(2000);
        for (std::size_t i = 0; i < even.Size(); ++i) {
            Frame f = even.At(i);
            const int fr = (int)i % 60; // the right is down on 30-59 and 0-5; the left on 0-35 and swings 42-53
            if (fr >= 56 || fr <= 5) f.Flags &= ~(std::uint16_t)kPlantedR; // the right lets go at 56 ...
            if (fr >= 56) f.Flags &= ~(std::uint16_t)kPlantedL;             // ... before the left lands (0): a flight 56-59
            if (fr >= 1 && fr <= 12) f.Flags |= kPlantedR;                  // and the right is put back down 1-12, no swing
            hop.Push(f);
        }
        std::vector<Step> rp;
        const std::vector<Step> hs = Steps(hop, 0, hop.Size() - 1, &rp);
        CHECK(rp.size() >= 2);
        for (const Step& p : rp) CHECK(p.Side == 1);
        const Rhythm h = StepRhythm(hs);
        CHECK(std::fabs(h.LeftToRight - 0.5f) < 0.03f);
        CHECK(std::fabs(h.RightToLeft - 0.5f) < 0.05f);
        const Flights fl = WalkFlights(hop, 0, hop.Size() - 1);
        CHECK(fl.Count >= 3);
        CHECK(fl.Longest > 0.05f && fl.Longest < 0.1f);
        CHECK(WalkFlights(even, 0, even.Size() - 1).Count == 0); // the even walk always has a foot down
        CHECK(Steps(even, 0, even.Size() - 1, &rp).size() == s.size() && rp.empty());
    }
    // A foot replanting itself (a shuffle) is not an interval.
    std::vector<Step> shuffle = {{0, 0.0f, 0}, {0, 0.2f, 1}, {1, 0.6f, 2}};
    const std::vector<Interval> iv = StepIntervals(shuffle);
    CHECK(iv.size() == 1);
    CHECK(iv.size() == 1 && iv[0].From == 0 && std::fabs(iv[0].Seconds - 0.4f) < 1e-5f);
    CHECK(StepRhythm({}).Unevenness() == 0.0f);
}

void TestJumpsFlickerSlide() {
    Recorder r;
    r.Reserve(600);
    // 4 s at 60 fps: takes 7 and 9 swapped every 0.25 s for the first 2 s (a flicker), then take 3 alone.
    for (int i = 0; i < 240; ++i) {
        Frame f;
        f.Time = (float)i / 60.0f;
        f.Dt = 1.0f / 60.0f;
        f.Flags = kMm;
        f.Clip = i < 120 ? ((i / 15) % 2 ? 9 : 7) : 3;
        if (i > 0 && i % 15 == 0 && i <= 120) f.Flags |= kJumped;
        if (i == 200) { f.Flags |= kPlantedR; f.Slide[1] = 0.034f; }
        r.Push(f);
    }
    // 8 jumps (15, 30, ..., 120) over 239 frames' time.
    CHECK(std::fabs(JumpsPerSecond(r, 0, r.Size() - 1) - 8.0f / (239.0f / 60.0f)) < 1e-3f);
    const Flicker fl = FindFlicker(r, 0, r.Size() - 1);
    CHECK(fl.A == 7 && fl.B == 9);
    CHECK(fl.Returns >= 5);
    // The last 1.5 s: take 3 alone, no flicker, no jumps.
    const std::size_t from = r.FirstWithin(r.Size() - 1, 1.5f);
    CHECK(FindFlicker(r, from, r.Size() - 1).Returns == 0);
    CHECK(JumpsPerSecond(r, from, r.Size() - 1) == 0.0f);
    int side = -1;
    CHECK(std::fabs(WorstSlide(r, 0, r.Size() - 1, &side) - 0.034f) < 1e-6f);
    CHECK(side == 1);
    // Slow alternation (2 s apart) is not a flicker.
    CHECK(FindFlicker(r, 0, r.Size() - 1, 0.1f).Returns == 0);
}

void TestThirdPersonCamClear() {
    const glm::vec3 feet(3.0f, 1.0f, -2.0f);
    for (CamMode m : {CamMode::Chase, CamMode::Feet})
        for (float yaw = -180.0f; yaw < 180.0f; yaw += 30.0f) {
            glm::vec3 eye, target;
            ThirdPersonCam::Placement(m, feet, yaw, eye, target);
            CHECK(ThirdPersonCam::Clearance(eye, feet) >= ThirdPersonCam::kClearance);
            // Nothing in the way: unchanged.
            CHECK(glm::length(ThirdPersonCam::Resolve(eye, target, feet, -1.0f) - eye) < 1e-5f);
            // A wall close behind the target: pulled in, and never inside the body's clearance.
            for (float wall : {0.0f, 0.2f, 0.5f, 1.0f, 2.0f}) {
                const glm::vec3 r = ThirdPersonCam::Resolve(eye, target, feet, wall);
                CHECK(ThirdPersonCam::Clearance(r, feet) >= ThirdPersonCam::kClearance - 1e-4f);
            }
        }
    // The chase camera is behind the heading: at yaw 0 the body faces +Z, so the camera is at -Z.
    glm::vec3 eye, target;
    ThirdPersonCam::Placement(CamMode::Chase, glm::vec3(0.0f), 0.0f, eye, target);
    CHECK(eye.z < -2.0f);
    CHECK(eye.y > target.y);
    // Clearance: off the axis horizontally within the body's height; over its top, the distance to the top.
    CHECK(std::fabs(ThirdPersonCam::Clearance(glm::vec3(1.0f, 1.0f, 0.0f), glm::vec3(0.0f)) - 1.0f) < 1e-5f);
    CHECK(std::fabs(ThirdPersonCam::Clearance(glm::vec3(0.0f, ThirdPersonCam::kBodyTop + 0.5f, 0.0f), glm::vec3(0.0f)) - 0.5f) < 1e-5f);
    CHECK(std::string(CamModeName(CamMode::Feet)).find("feet") != std::string::npos);
}

// A rigid foot rolled through a walk's stride, its ankle and ball bones (world, the ground at y 0, walking along +Z). Flat:
// the ankle 8 cm up, the ball 1.5 cm up and 13 cm ahead; the heel 3 cm behind the ankle and the toe tip 5 cm past the ball on
// the ground. The stance rolls onto the heel (toes 20 deg up, easing flat over 0.1 s), stays flat, then rolls over the toe
// tip (the heel up to 40 deg over 0.15 s); the swing carries it a stride on in an 8 cm arc.
struct RolledFoot { glm::vec3 Ankle, Ball; };
RolledFoot RollFoot(float t, float cycle, float stride) {
    const glm::vec2 ankle0(0.0f, 0.08f), ball0(0.13f, 0.015f), heel(-0.03f, 0.0f), toe(0.18f, 0.0f); // (z, y)
    auto rot = [](glm::vec2 v, glm::vec2 pivot, float a) {
        const glm::vec2 d = v - pivot;
        return pivot + glm::vec2(d.x * std::cos(a) - d.y * std::sin(a), d.x * std::sin(a) + d.y * std::cos(a));
    };
    const float strike = 0.1f, flat = 0.4f, push = 0.15f, stance = strike + flat + push;
    const int n = (int)std::floor(t / cycle);
    const float u = t - (float)n * cycle, base = (float)n * stride;
    glm::vec2 a, b;
    if (u < strike) {
        const float ang = glm::radians(20.0f) * (1.0f - u / strike);
        a = rot(ankle0, heel, ang); b = rot(ball0, heel, ang);
    } else if (u < strike + flat) {
        a = ankle0; b = ball0;
    } else if (u < stance) {
        const float ang = -glm::radians(40.0f) * (u - strike - flat) / push;
        a = rot(ankle0, toe, ang); b = rot(ball0, toe, ang);
    } else { // the swing: from the push-off's end to the next heel strike, a stride on, in an arc
        const float w = (u - stance) / (cycle - stance), lift = 0.08f * std::sin(w * 3.14159265f);
        const glm::vec2 a0 = rot(ankle0, toe, -glm::radians(40.0f)), b0 = rot(ball0, toe, -glm::radians(40.0f));
        const glm::vec2 a1 = rot(ankle0, heel, glm::radians(20.0f)) + glm::vec2(stride, 0.0f), b1 = rot(ball0, heel, glm::radians(20.0f)) + glm::vec2(stride, 0.0f);
        a = a0 + (a1 - a0) * w + glm::vec2(0.0f, lift); b = b0 + (b1 - b0) * w + glm::vec2(0.0f, lift);
    }
    return {glm::vec3(0.0f, a.y, a.x + base), glm::vec3(0.0f, b.y, b.x + base)};
}

void TestFootContactSole() {
    // One foot: down from the heel strike's third frame through the push-off over the toe tip, up through the swing. The
    // ankle and the ball alone said it was up through both rolls (the heel strike's ankle 2+ cm over flat, the push-off's
    // ball 4+ cm up).
    const float dt = 1.0f / 60.0f, cycle = 1.1f, stride = 1.4f;
    FootContact c;
    int rollFrames = 0, rollDown = 0, swingDown = 0, swingFrames = 0;
    float worstSole = 0.0f;
    for (int i = 0; i * dt < 4.0f; ++i) {
        const float t = (float)i * dt, u = std::fmod(t, cycle);
        const RolledFoot f = RollFoot(t, cycle, stride);
        const FootContact::Result r = c.Step(f.Ankle, f.Ball, 0.0f, dt);
        if (t < 1.1f) continue; // (the first stride learns the flat pose: the ankle's and the ball's lowest)
        if (u > 3.0f * dt && u < 0.65f) { ++rollFrames; rollDown += r.Planted ? 1 : 0; worstSole = std::max(worstSole, r.Sole); }
        if (u > 0.7f && u < 1.05f) { ++swingFrames; swingDown += r.Planted ? 1 : 0; }
    }
    CHECK(rollFrames > 0 && rollDown == rollFrames);
    CHECK(worstSole < 0.005f); // the heel or the toe tip on the ground all through the stance
    CHECK(swingFrames > 0 && swingDown == 0);

    // Two feet half a cycle apart (0.1 s of double support): a foot is always down, one step per foot per stride, the
    // steps even at half the cycle, no walk flights and no re-plants.
    // ... at 60 and at 144 fps alike (the thresholds are in seconds: the readings don't depend on the frame rate).
    for (const float step : {1.0f / 60.0f, 1.0f / 144.0f}) {
        const float fdt = step;
        Recorder rec;
        rec.Reserve(1000);
        FootContact feet[2];
        for (int i = 0; i * fdt < 6.0f; ++i) {
            const float t = (float)i * fdt;
            Frame fr;
            fr.Time = t;
            fr.Dt = fdt;
            fr.Flags = kMm | kGrounded;
            fr.Gait = kGaitWalk;
            fr.Speed = stride / cycle;
            for (int s = 0; s < 2; ++s) {
                const RolledFoot f = RollFoot(t + (s ? cycle * 0.5f : 0.0f), cycle, stride);
                const FootContact::Result r = feet[s].Step(f.Ankle, f.Ball, 0.0f, fdt);
                if (r.Planted) fr.Flags |= s == 0 ? kPlantedL : kPlantedR;
                if (r.Swinging) fr.Flags |= s == 0 ? kSwingL : kSwingR;
            }
            rec.Push(fr);
        }
        const std::size_t from = rec.FirstWithin(rec.Size() - 1, 4.0f), to = rec.Size() - 1;
        CHECK(WalkFlights(rec, from, to).Count == 0);
        std::vector<Step> replants;
        const std::vector<Step> st = Steps(rec, from, to, &replants);
        CHECK(replants.empty());
        CHECK(st.size() >= 6);
        const Rhythm rh = StepRhythm(st);
        CHECK(std::fabs(rh.LeftToRight - cycle * 0.5f) < 0.04f);
        CHECK(std::fabs(rh.RightToLeft - cycle * 0.5f) < 0.04f);
        // Each step is half a stride long (0.7 m): not short.
        const std::vector<Interval> iv = StepIntervals(st, &rec);
        CHECK(!iv.empty() && std::fabs(iv.back().Meters - stride * 0.5f) < 0.06f);
        CHECK(FindShortSteps(iv, 0.0f).Count == 0);
    }

    // A foot under the ground for a moment (a teleport's body catching up 40 cm below, a crouch's first frames) doesn't
    // teach the flat pose: standing flat again, it's down from the third frame. (It used to read up for 30-40 s.)
    FootContact still;
    const RolledFoot flat = RollFoot(0.3f, cycle, stride);
    for (int i = 0; i < 30; ++i) still.Step(flat.Ankle, flat.Ball, 0.0f, dt);
    for (int i = 0; i < 10; ++i) still.Step(flat.Ankle - glm::vec3(0.0f, 0.4f, 0.0f), flat.Ball - glm::vec3(0.0f, 0.4f, 0.0f), 0.0f, dt);
    FootContact::Result back;
    for (int i = 0; i < 3; ++i) back = still.Step(flat.Ankle, flat.Ball, 0.0f, dt);
    CHECK(back.Planted);
    CHECK(std::fabs(back.Sole) < 0.005f);
}

void TestShortSteps() {
    // The shuffle S2 found on a straight walk (strafe and transition takes): steps of 15-22 frames against the walk loop's
    // 34-36 at the same speed - each ~0.35 m against ~0.73. Read as short; the walk's own steps aren't; nor are slow ones.
    std::vector<Interval> iv;
    for (int k = 0; k < 6; ++k) iv.push_back({k % 2, 0.58f, 0.6f * (float)k, 1.26f, 0.73f});
    CHECK(FindShortSteps(iv, 0.0f).Count == 0);
    iv.push_back({0, 0.3f, 4.0f, 1.26f, 0.378f});
    iv.push_back({1, 0.28f, 4.3f, 1.26f, 0.353f});
    const ShortSteps s = FindShortSteps(iv, 0.0f);
    CHECK(s.Count == 2);
    CHECK(std::fabs(s.Shortest - 0.353f) < 1e-4f);
    CHECK(FindShortSteps(iv, 4.2f).Count == 1);                             // (from `since` on)
    CHECK(FindShortSteps({{0, 0.6f, 0.0f, 0.5f, 0.3f}}, 0.0f).Count == 0); // a slow stroll's short steps are its own

    // The gaps between every two steps in a row, whichever foot: the shuffle the testbed's SK_walk_870 showed on main
    // (11-29) - L 4.02, L 4.32, R 4.60, R 4.88, L 5.23 - is two double steps and three short gaps, where the alternating
    // intervals see one. At 1.26 m/s throughout.
    Recorder rec;
    rec.Reserve(600);
    for (int i = 0; i < 360; ++i) {
        Frame f;
        f.Time = (float)i / 60.0f;
        f.Dt = 1.0f / 60.0f;
        f.Speed = 1.26f;
        rec.Push(f);
    }
    auto at = [](int side, float t) { return Step{side, t, (std::size_t)std::lround(t * 60.0f)}; };
    const std::vector<Step> shuffle = {at(0, 1.0f), at(1, 1.58f), at(0, 2.16f), at(0, 2.46f), at(1, 2.74f), at(1, 3.02f), at(0, 3.37f)};
    const std::vector<Interval> gaps = StepGaps(shuffle, &rec);
    CHECK(gaps.size() == shuffle.size() - 1);
    CHECK(std::fabs(gaps[0].Meters - 0.58f * 1.26f) < 0.03f && !gaps[0].Repeat);
    const ShortSteps g = FindShortSteps(gaps, 0.0f);
    CHECK(g.Repeats == 2);
    CHECK(g.Count == 4); // 0.30, 0.28, 0.28 and 0.35 s: 0.38, 0.35, 0.35, 0.44 m
    CHECK(FindShortSteps(StepIntervals(shuffle, &rec), 0.0f).Count <= 2);
    // The walk loop's steps (34-38 frames) read even: no short gaps, no double steps.
    const std::vector<Step> loop = {at(0, 1.0f), at(1, 1.6f), at(0, 2.2f), at(1, 2.8f), at(0, 3.4f), at(1, 4.0f)};
    const ShortSteps l = FindShortSteps(StepGaps(loop, &rec), 0.0f);
    CHECK(l.Count == 0 && l.Repeats == 0);
}

void TestRewind() {
    // FrameAt: the nearest frame, the ends past either side.
    Recorder r;
    r.Reserve(8);
    for (int i = 0; i < 12; ++i) { // wraps: frames 4..11 kept, times 0.4..1.1
        Frame f;
        f.Time = 0.1f * (float)i;
        r.Push(f);
    }
    CHECK(FrameAt(r, 0.0f) == 0);
    CHECK(FrameAt(r, 0.64f) == 2);  // 0.6 nearer than 0.7
    CHECK(FrameAt(r, 0.66f) == 3);
    CHECK(FrameAt(r, 5.0f) == r.Size() - 1);
    CHECK(FrameAt(Recorder{}, 1.0f) == 0);

    // ScrubViewEnd: the cursor stays in the window's middle half; the window stays inside the recording.
    CHECK(std::fabs(ScrubViewEnd(10.0f, 9.0f, 0.0f, 10.0f, 5.0f) - 10.0f) < 1e-5f);   // 9 in [5, 10]'s middle half: held
    CHECK(std::fabs(ScrubViewEnd(10.0f, 6.0f, 0.0f, 10.0f, 5.0f) - 9.75f) < 1e-5f);   // back: the end moves the least
    CHECK(std::fabs(ScrubViewEnd(10.0f, 0.5f, 0.0f, 10.0f, 5.0f) - 5.0f) < 1e-5f);    // the oldest second: the first window
    CHECK(std::fabs(ScrubViewEnd(5.0f, 9.9f, 0.0f, 10.0f, 5.0f) - 10.0f) < 1e-5f);    // forward: never past the newest
    CHECK(std::fabs(ScrubViewEnd(3.0f, 1.0f, 0.0f, 3.0f, 5.0f) - 3.0f) < 1e-5f);      // shorter than a window: the newest

    // PoseRing: each frame's transforms come back; the ring wraps; a gone entity is skipped; out of range does nothing.
    entt::registry reg;
    const entt::entity a = reg.create(), b = reg.create(), noTransform = reg.create();
    reg.emplace<TransformComponent>(a);
    reg.emplace<TransformComponent>(b);
    PoseRing ring;
    ring.Reserve(4);
    const std::vector<entt::entity> list = {a, entt::null, b, noTransform};
    for (int i = 0; i < 6; ++i) {
        reg.get<TransformComponent>(a).Position = glm::vec3((float)i, 0.0f, 0.0f);
        reg.get<TransformComponent>(b).Rotation = glm::angleAxis(glm::radians(10.0f * (float)i), glm::vec3(0.0f, 1.0f, 0.0f));
        ring.Push(reg, list);
    }
    CHECK(ring.Size() == 4 && ring.Entities(0) == 2 && ring.PoseNodes(0) == 0);
    CHECK(ring.Apply(reg, 0)); // the oldest kept: i = 2
    CHECK(std::fabs(reg.get<TransformComponent>(a).Position.x - 2.0f) < 1e-6f);
    CHECK(std::fabs(glm::degrees(glm::angle(reg.get<TransformComponent>(b).Rotation)) - 20.0f) < 1e-3f);
    CHECK(ring.Apply(reg, 3)); // the newest: i = 5
    CHECK(std::fabs(reg.get<TransformComponent>(a).Position.x - 5.0f) < 1e-6f);
    reg.destroy(b);
    CHECK(ring.Apply(reg, 1)); // b gone: a still comes back
    CHECK(std::fabs(reg.get<TransformComponent>(a).Position.x - 3.0f) < 1e-6f);
    CHECK(!ring.Apply(reg, 4));
    const std::size_t bytes = ring.Bytes();
    for (int i = 0; i < 8; ++i) ring.Push(reg, list); // round again: the storage is reused
    CHECK(ring.Bytes() == bytes);
    // A frame pushed with no entities (the overlay off: Always Record keeps the readings only) holds no body.
    CHECK(ring.Recorded(ring.Size() - 1));
    ring.Push(reg, {});
    CHECK(ring.Size() == 4 && !ring.Recorded(ring.Size() - 1) && ring.Recorded(ring.Size() - 2));
    ring.Clear();
    CHECK(ring.Size() == 0 && !ring.Apply(reg, 0));

    // A body whose root hangs off the moving player (not recorded): put back, the root stands where it stood then - in the
    // world, not as its old local under the player as it is now - and its piece keeps its own local exactly.
    {
        entt::registry r2;
        const entt::entity player = r2.create(), root = r2.create(), piece = r2.create();
        r2.emplace<TransformComponent>(player).Position = glm::vec3(0.0f, 0.0f, 0.0f);
        r2.emplace<TransformComponent>(root).Position = glm::vec3(0.0f, -0.9f, 0.0f);
        r2.emplace<TransformComponent>(piece).Position = glm::vec3(0.1f, 0.0f, 0.0f);
        r2.emplace<HierarchyComponent>(root).Parent = player;
        r2.emplace<HierarchyComponent>(piece).Parent = root;
        PoseRing body;
        body.Reserve(4);
        body.Push(r2, {root, piece});
        r2.get<TransformComponent>(player).Position = glm::vec3(0.0f, 0.0f, 1.2f); // walked on 1.2 m
        r2.get<TransformComponent>(root).Rotation = glm::angleAxis(0.3f, glm::vec3(0.0f, 1.0f, 0.0f));
        CHECK(body.Apply(r2, 0));
        auto worldPos = [&](entt::entity e) {
            glm::mat4 w(1.0f);
            for (entt::entity x = e; x != entt::null; x = r2.all_of<HierarchyComponent>(x) ? r2.get<HierarchyComponent>(x).Parent : entt::null)
                w = ComposeTransform(r2.get<TransformComponent>(x)) * w;
            return glm::vec3(w[3]);
        };
        CHECK(glm::length(worldPos(root) - glm::vec3(0.0f, -0.9f, 0.0f)) < 1e-5f);
        CHECK(glm::length(worldPos(piece) - glm::vec3(0.1f, -0.9f, 0.0f)) < 1e-5f);
        CHECK(r2.get<TransformComponent>(piece).Position == glm::vec3(0.1f, 0.0f, 0.0f));
    }

    // The orbit: yaw turns the camera round the body; pitch is held to kMaxOrbitPitch and never takes it under the ground.
    ThirdPersonCam cam;
    const Camera player;
    cam.Update(CamMode::Chase, glm::vec3(0.0f), 0.0f, 0.0f, player, false, true);
    const glm::vec3 behind = cam.Cam().Position;
    cam.Orbit(180.0f, 0.0f);
    cam.Update(CamMode::Chase, glm::vec3(0.0f), 0.0f, 0.0f, player, false, true);
    CHECK(cam.Cam().Position.z > 1.0f && behind.z < -1.0f); // in front now
    cam.Orbit(0.0f, -500.0f);
    cam.Update(CamMode::Chase, glm::vec3(0.0f), 0.0f, 0.0f, player, false, true);
    CHECK(cam.Cam().Position.y > 0.0f);
    cam.ResetOrbit();
    cam.Update(CamMode::Chase, glm::vec3(0.0f), 0.0f, 0.0f, player, false, true);
    CHECK(glm::length(cam.Cam().Position - behind) < 1e-4f);
}

// A saved moment (Ctrl+F10): the file holds the frames bit for bit and the header; a damaged or foreign file is refused;
// the comparison a replay prints.
void TestMoment() {
    Recorder r = Walk(3.0f, 1.1f, 0.65f, 0.55f);
    CHECK(r.Size() == 180);
    // (Walk leaves the input empty: give the frames some, and a take.)
    std::vector<Frame> frames;
    for (std::size_t i = 0; i < r.Size(); ++i) {
        Frame f = r.At(i);
        f.InMove = glm::vec2(0.25f, 1.0f);
        f.InKeys = (std::uint8_t)(kKeySprint | (i % 2 ? kKeyAim : 0));
        f.InYaw = 10.0f + (float)i;
        f.InPitch = -3.0f;
        f.Velocity = glm::vec3(0.0f, 0.0f, 1.3f);
        f.Feet = glm::vec3(0.0f, 0.0f, 1.3f * f.Time);
        f.Clip = (int)(i / 60);
        f.WeaponSlot = 1;
        frames.push_back(f);
    }
    r.Clear();
    for (const Frame& f : frames) r.Push(f);

    std::tm tm{};
    tm.tm_year = 2026 - 1900;
    tm.tm_mon = 10;
    tm.tm_mday = 29;
    tm.tm_hour = 17;
    tm.tm_min = 30;
    tm.tm_sec = 12;
    tm.tm_isdst = -1;
    const std::time_t when = std::mktime(&tm);
    CHECK(MomentFileName(when) == "moment_20261129_173012.tanim");
    std::size_t first = 99;
    Moment m = MomentOf(r, "scenes/AnimTestbed.json", "v-test", when, &first);
    CHECK(first == 0);
    m.BodyLock = {1, 2, 3, 250, 0, 7}; // (opaque bytes: the body's foot lock)
    m.DbFrames = 512345;
    m.DbClips = 131;
    CHECK(m.Saved == "2026-11-29 17:30:12");
    CHECK(m.Frames.size() == r.Size());
    { // a longer recording keeps its last 10 s
        const Moment longer = MomentOf(Walk(12.5f, 1.1f, 0.65f, 0.55f), "", "", when);
        CHECK(longer.Frames.size() == 600 || longer.Frames.size() == 601); // (10 s at 60 fps, the end inclusive to float rounding)
        CHECK(!longer.Frames.empty() && longer.Frames.back().Time - longer.Frames.front().Time <= Recorder::kSeconds + 1e-3f);
    }

    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "tartarus_unit_moment";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    const std::string path = (dir / "m.tanim").u8string(); // (the save makes the folder)
    std::string error;
    CHECK(SaveMoment(path, m, &error));
    Moment back;
    CHECK(LoadMoment(path, back, &error));
    CHECK(back.Scene == m.Scene && back.Saved == m.Saved && back.Build == m.Build);
    CHECK(back.BodyLock == m.BodyLock);
    CHECK(back.DbFrames == 512345 && back.DbClips == 131);
    CHECK(back.Frames.size() == m.Frames.size());
    CHECK(back.Frames.size() == m.Frames.size() && std::memcmp(back.Frames.data(), m.Frames.data(), m.Frames.size() * sizeof(Frame)) == 0);
    Moment header;
    CHECK(LoadMoment(path, header, &error, true) && header.Scene == m.Scene && header.Frames.empty());

    // Damaged files are refused, the error saying why.
    std::string bytes;
    {
        std::ifstream f(std::filesystem::u8path(path), std::ios::binary);
        bytes.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    }
    auto refused = [&](const std::string& damaged, const char* why) {
        const std::string at = (dir / "bad.tanim").u8string();
        {
            std::ofstream f(std::filesystem::u8path(at), std::ios::binary | std::ios::trunc);
            f.write(damaged.data(), (std::streamsize)damaged.size());
        }
        Moment out;
        out.Scene = "kept";
        std::string e;
        const bool loaded = LoadMoment(at, out, &e);
        CHECK(!loaded);
        CHECK(e.find(why) != std::string::npos);
        CHECK(out.Scene == "kept"); // (left as it was)
    };
    std::string magic = bytes;
    magic[0] = 'X';
    refused(magic, "not a saved moment");
    std::string version = bytes;
    version[8] = (char)99;
    refused(version, "version");
    std::string size = bytes;
    size[12] = (char)(size[12] + 4); // a Frame 4 bytes bigger
    refused(size, "bytes, this build's are");
    refused(bytes.substr(0, bytes.size() - 10), "cut short");
    refused(bytes.substr(0, 20), "cut short");
    Moment none;
    CHECK(!LoadMoment((dir / "missing.tanim").u8string(), none, &error));

    // The comparison: a replay that matches; one that strays from 2 s; one with a frame it didn't record.
    std::vector<Frame> same = m.Frames;
    Divergence d = Compare(m.Frames, same, 1.0f);
    CHECK(d.Frames == 120);
    CHECK(d.FeetMax == 0.0f && d.FootMax == 0.0f && d.SameClip == 1.0f && d.FirstApartAt < 0.0f);
    std::vector<Frame> strays = m.Frames;
    for (Frame& f : strays)
        if (f.Time >= 2.0f) { // the whole body 10 cm over, on another take
            f.Feet.x += 0.1f;
            f.Foot[0].x += 0.1f;
            f.Foot[1].x += 0.1f;
            f.Clip += 7;
        }
    d = Compare(m.Frames, strays, 1.0f);
    CHECK(std::abs(d.FeetMax - 0.1f) < 1e-4f);
    CHECK(std::abs(d.FirstApartAt - 2.0f) < 0.02f);
    CHECK(std::abs(d.SameClip - 0.5f) < 0.02f);
    CHECK(d.FootMax < 1e-4f); // (the feet go with their capsule)
    std::vector<Frame> gap = m.Frames;
    gap[150].Time = -1.0f;
    gap[150].Feet = glm::vec3(100.0f);
    d = Compare(m.Frames, gap, 1.0f);
    CHECK(d.Frames == 119 && d.FeetMax == 0.0f);
    std::filesystem::remove_all(dir, ec);

    // The poses: a frame saved from one registry goes on another's entities by place in the list (a replay's body has
    // other ids), and is refused - nothing changed - where the list doesn't fit.
    {
        entt::registry was;
        const entt::entity a = was.create(), b = was.create();
        was.emplace<TransformComponent>(a).Position = glm::vec3(1.0f, 2.0f, 3.0f);
        was.emplace<TransformComponent>(b).Rotation = glm::angleAxis(0.5f, glm::vec3(0.0f, 1.0f, 0.0f));
        PoseRing ring;
        ring.Reserve(2);
        ring.Push(was, {a, entt::null, b});
        std::vector<unsigned char> saved;
        CHECK(ring.Save(0, saved) && !saved.empty());
        ring.Push(was, {});
        std::vector<unsigned char> empty{1};
        CHECK(!ring.Save(1, empty) && empty.empty()); // (no body that frame)

        entt::registry now;
        const entt::entity other = now.create(); // (other ids)
        const entt::entity x = now.create(), y = now.create();
        CHECK(other != x);
        now.emplace<TransformComponent>(x);
        now.emplace<TransformComponent>(y);
        PoseRing play;
        CHECK(play.ApplySaved(now, {x, entt::null, y}, saved, &error));
        CHECK(now.get<TransformComponent>(x).Position == glm::vec3(1.0f, 2.0f, 3.0f));
        CHECK(std::fabs(glm::angle(now.get<TransformComponent>(y).Rotation) - 0.5f) < 1e-5f);
        now.get<TransformComponent>(x).Position = glm::vec3(0.0f);
        CHECK(!play.ApplySaved(now, {x, entt::null}, saved, &error) && error.find("place 2") != std::string::npos);
        CHECK(now.get<TransformComponent>(x).Position == glm::vec3(0.0f)); // (nothing put on)
        std::vector<unsigned char> cut(saved.begin(), saved.end() - 5);
        CHECK(!play.ApplySaved(now, {x, entt::null, y}, cut, &error) && error.find("cut short") != std::string::npos);
    }
}

// The gameplay over-the-shoulder view (V / X): the glide out of the head and back, the shoulder swap, the sights' push-in,
// and the crosshair's line down the camera's centre. No world (collide off): the wanted placement.
void TestShoulderView() {
    Camera eye;
    eye.Position = glm::vec3(1.0f, 1.7f, -2.0f);
    eye.Yaw = 30.0f;
    eye.Pitch = -10.0f;
    eye.Fov = 70.0f;
    const glm::vec3 front = glm::normalize(eye.Front());
    const glm::vec3 right = glm::normalize(glm::cross(front, glm::vec3(0.0f, 1.0f, 0.0f)));
    const float dt = 1.0f / 60.0f;
    CHECK(ThirdPersonView::Ease(0.0f) == 0.0f && ThirdPersonView::Ease(1.0f) == 1.0f);
    CHECK(std::fabs(ThirdPersonView::Ease(0.5f) - 0.5f) < 1e-6f);

    ThirdPersonView tp;
    tp.Snap();
    tp.Update(eye, eye.Position, 0.0f, dt, false);
    CHECK(!tp.Wanted() && !tp.Rendering() && !tp.HasAimTarget());
    CHECK(glm::length(tp.Cam().Position - eye.Position) < 1e-6f); // first person: the eye itself

    // V: out over GlideTime, the distance off the eye only ever growing, the frame turning third person exactly once.
    tp.Toggle();
    float last = 0.0f;
    int flips = 0;
    bool was = false;
    for (int i = 0; i < 30; ++i) {
        tp.Update(eye, eye.Position, 0.0f, dt, false);
        const float d = glm::length(tp.Cam().Position - eye.Position);
        CHECK(d + 1e-5f >= last);
        last = d;
        if (tp.Rendering() != was) ++flips;
        was = tp.Rendering();
        if (tp.Rendering()) CHECK(d >= ThirdPersonView::kInsideHead);
        CHECK(std::fabs(tp.Cam().Yaw - eye.Yaw) < 1e-5f && std::fabs(tp.Cam().Pitch - eye.Pitch) < 1e-5f); // the same aim
    }
    CHECK(flips == 1 && tp.Rendering() && tp.Glide() == 1.0f);
    const glm::vec3 wanted = ThirdPersonView::Placement(tp.Config, eye.Position, front, right, 1.0f, 0.0f);
    CHECK(glm::length(tp.Cam().Position - wanted) < 1e-4f);
    CHECK(glm::dot(tp.Cam().Position - eye.Position, right) > 0.4f);  // the right shoulder
    CHECK(glm::dot(tp.Cam().Position - eye.Position, front) < -1.7f); // behind
    // The crosshair's point: on the camera's centre line, beyond the eye.
    CHECK(tp.HasAimTarget());
    const glm::vec3 toAim = tp.AimTarget() - tp.Cam().Position;
    CHECK(glm::length(glm::cross(glm::normalize(toAim), front)) < 1e-4f && glm::dot(toAim, front) > 100.0f);

    // X: the left shoulder, eased over the swap.
    tp.SwapShoulder();
    tp.Update(eye, eye.Position, 0.0f, dt, false);
    CHECK(tp.Side() < 1.0f && tp.Side() > 0.0f);
    for (int i = 0; i < 60; ++i) tp.Update(eye, eye.Position, 0.0f, dt, false);
    CHECK(tp.Side() < -0.99f && glm::dot(tp.Cam().Position - eye.Position, right) < -0.4f);

    // The sights up: in closer over the shoulder.
    const float hip = glm::length(tp.Cam().Position - eye.Position);
    tp.Update(eye, eye.Position, 1.0f, dt, false);
    const float ads = glm::length(tp.Cam().Position - eye.Position);
    CHECK(ads < hip - 0.4f && tp.Rendering());

    // Paused (dt 0): the glide holds.
    tp.Toggle();
    tp.Update(eye, eye.Position, 0.0f, 0.0f, false);
    CHECK(tp.Glide() == 1.0f);
    // V again: back into the head, first person at the end.
    for (int i = 0; i < 30; ++i) tp.Update(eye, eye.Position, 0.0f, dt, false);
    CHECK(!tp.Rendering() && tp.Glide() == 0.0f && glm::length(tp.Cam().Position - eye.Position) < 1e-6f);
    CHECK(!tp.HasAimTarget());

    // Snap: a new Play goes straight to the wanted state.
    tp.Toggle();
    tp.Snap();
    tp.Update(eye, eye.Position, 0.0f, dt, false);
    CHECK(tp.Rendering() && tp.Glide() == 1.0f);
}

} // namespace

void RegisterAnimDebugTests(UnitTestSupport::TestList& tests) {
    tests.push_back({"Anim debug: a saved moment (the file, damaged files, the replay's comparison)", TestMoment});
    tests.push_back({"Anim debug: a foot's sole is down through the heel strike and the push-off", TestFootContactSole});
    tests.push_back({"Anim debug: short steps (a shuffle) against a walk's", TestShortSteps});
    tests.push_back({"Anim debug: the recorder's ring", TestRingWraps});
    tests.push_back({"Anim debug: steps and the step rhythm (even, a skip, a shuffle)", TestStepRhythm});
    tests.push_back({"Anim debug: jumps a second, a flicker, the worst slide", TestJumpsFlickerSlide});
    tests.push_back({"Anim debug: the third-person camera never comes inside the body", TestThirdPersonCamClear});
    tests.push_back({"Anim debug: the rewind (the nearest frame, the window, the pose ring, the orbit)", TestRewind});
    tests.push_back({"Third-person view: the glide, the shoulder swap, the sights, the crosshair line", TestShoulderView});
}
