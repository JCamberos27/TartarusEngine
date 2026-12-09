// The player's camera rig and body facing (Game/PlayerCamera.h, Game/Player.h): the facing modes, the first <-> third
// person dolly's timing and path, the crossover rule, and the boom's collision (against a fake world, and once against
// a real PhysX wall), plus the animation parameters Player::Update hands out.
#include "UnitTestSupport.h"
#include "../Game/Components.h"
#include "../Game/Player.h"
#include "../Game/PlayerAnimParams.h"
#include "../Game/PlayerCamera.h"
#include "../Game/World.h"
#include "../Physics/PhysicsTypes.h"
#include "../Physics/PhysicsWorld.h"
#include <algorithm>
#include <cmath>
#include <functional>
#include <vector>

namespace {

constexpr float kDt = 1.0f / 60.0f;

bool Near(float a, float b, float eps) { return std::abs(a - b) <= eps; }
bool Near(const glm::vec3& a, const glm::vec3& b, float eps) { return glm::length(a - b) <= eps; }

// The view's frame for yaw / pitch, as the rig builds it.
struct ViewFrame {
    glm::vec3 Front, Right, Up{0.0f, 1.0f, 0.0f};
    ViewFrame(float yawDeg, float pitchDeg) {
        const float y = glm::radians(yawDeg), p = glm::radians(pitchDeg);
        Front = glm::vec3(std::cos(p) * std::cos(y), std::sin(p), std::cos(p) * std::sin(y));
        Right = glm::vec3(-std::sin(y), 0.0f, std::cos(y));
    }
    // The camera's offset from the pivot in this frame: x right, y up, z back.
    glm::vec3 Local(const glm::vec3& offset) const {
        return glm::vec3(glm::dot(offset, Right), glm::dot(offset, Up), -glm::dot(offset, Front));
    }
};

// A world of solid half-spaces: each plane's solid side is behind its normal (dot(x - point, normal) < 0).
struct FakeWorld final : ICameraProbe {
    struct Plane { glm::vec3 Point, Normal; };
    std::vector<Plane> Planes;
    int Casts = 0;
    float Clearance(const glm::vec3& from, const glm::vec3& dir, float radius, float maxDistance) override {
        ++Casts;
        float best = maxDistance;
        for (const Plane& p : Planes) {
            const float gap = glm::dot(from - p.Point, p.Normal) - radius; // from the sphere's surface to the plane
            if (gap <= 0.0f) return 0.0f;                                    // starts inside
            const float closing = -glm::dot(dir, p.Normal);
            if (closing > 1e-6f) best = std::min(best, gap / closing);
        }
        return std::max(0.0f, best);
    }
    // The sphere at `c` is clear of every plane (to `eps`).
    bool Clear(const glm::vec3& c, float radius, float eps = 1e-4f) const {
        for (const Plane& p : Planes)
            if (glm::dot(c - p.Point, p.Normal) < radius - eps) return false;
        return true;
    }
};

PlayerCameraFrame Frame(const glm::vec3& pivot, float yaw, float pitch, bool aim, float dt, ICameraProbe* probe = nullptr) {
    PlayerCameraFrame f;
    f.Pivot = pivot;
    f.Yaw = yaw;
    f.Pitch = pitch;
    f.BaseFov = 59.0f;
    f.Aim = aim;
    f.Dt = dt;
    f.Probe = probe;
    return f;
}

// --- Facing -------------------------------------------------------------------------------------------------------

void TestFacingStep() {
    CHECK(Near(WrapDegrees(190.0f), -170.0f, 1e-4f));
    CHECK(Near(WrapDegrees(-190.0f), 170.0f, 1e-4f));
    CHECK(Near(WrapDegrees(720.0f + 45.0f), 45.0f, 1e-3f));
    // The short way round: 170 -> -170 turns +20 (through 180), not -340.
    const float f = StepFacingYaw(170.0f, -170.0f, kDt, 0.0f, 0.0f);
    CHECK(Near(f, -170.0f, 1e-3f));
    const float g = StepFacingYaw(170.0f, -170.0f, kDt, 0.1f, 0.0f);
    CHECK(WrapDegrees(g - 170.0f) > 0.0f);
    // Rate-limited: 540 deg/s turns at most 9 degrees in a 60 Hz frame.
    CHECK(Near(StepFacingYaw(0.0f, 120.0f, kDt, 0.0f, 540.0f), 9.0f, 1e-3f));
    CHECK(Near(StepFacingYaw(0.0f, -120.0f, kDt, 0.0f, 540.0f), -9.0f, 1e-3f));
    // Paused (dt 0): no turn.
    CHECK(StepFacingYaw(10.0f, 90.0f, 0.0f, 0.1f, 540.0f) == 10.0f);
}

// A player on no physics world (it simply floats, gravity off), its move scripted.
Player FloatingPlayer(bool thirdPerson) {
    Player p;
    p.Gravity = 0.0f;
    p.ScriptedMove = true;
    p.Pivot = glm::vec3(0.0f, 1.6f, 0.0f);
    p.Cam.Yaw = 0.0f;
    p.FacingYaw = 0.0f;
    p.BaseFov = 59.0f;
    p.View.SetThirdPerson(thirdPerson);
    p.View.Snap();
    return p;
}
void Run(Player& p, float seconds) {
    for (int i = 0, n = (int)std::lround(seconds / kDt); i < n; ++i) p.Update(kDt, false);
}

// Relaxed (third person): the body turns toward the walk, smoothly and no faster than its rate; the camera stays free.
void TestFacingRelaxed() {
    if (PhysicsWorld::IsActive()) PhysicsWorld::Destroy();
    Player p = FloatingPlayer(true);
    p.View.Config.AutoFollow = false; // the body's turn alone (auto-follow has its own test)
    p.Update(kDt, false); // settles the rig over the shoulder
    CHECK(p.ShowThirdPersonUpperBody());
    p.ScriptMove = glm::vec2(1.0f, 0.0f); // walk right (camera-relative): heading yaw 90
    p.Update(kDt, false);
    CHECK(p.FacingYaw > 0.0f && p.FacingYaw <= p.FacingTurnRate * kDt + 1e-3f);
    float last = p.FacingYaw;
    bool monotonic = true;
    for (int i = 0; i < 60; ++i) {
        p.Update(kDt, false);
        if (p.FacingYaw < last - 1e-4f) monotonic = false;
        last = p.FacingYaw;
    }
    CHECK(monotonic);
    CHECK(Near(p.FacingYaw, 90.0f, 0.05f));
    CHECK(p.Cam.Yaw == 0.0f); // the camera never turned
    const PlayerAnimParams& a = p.AnimParams();
    CHECK(a.Stance == PlayerStance::Relaxed);
    CHECK(a.Posture == PlayerPosture::Stand);
    CHECK(a.Speed > 1.0f);
    CHECK(Near(a.MoveDirection, 0.0f, 2.0f)); // walking where it faces
    CHECK(Near(a.AimYaw, -90.0f, 0.1f));      // the camera looks 90 degrees left of the body
    CHECK(Near(a.FacingYaw, p.FacingYaw, 1e-5f));
    // Letting go: the facing stays where it is.
    p.ScriptMove = glm::vec2(0.0f);
    Run(p, 1.0f);
    CHECK(Near(p.FacingYaw, 90.0f, 0.05f));
    CHECK(p.AnimParams().Speed < 0.05f && p.AnimParams().MoveDirection == 0.0f);
    // Walking back toward the camera turns the body round to face it (yaw 180), the short way.
    p.ScriptMove = glm::vec2(0.0f, -1.0f);
    Run(p, 1.0f);
    CHECK(Near(std::abs(p.FacingYaw), 180.0f, 0.1f));
}

// Aim: the facing locks to the camera's yaw (quickly) and the move strafes; it follows the camera as it turns.
void TestFacingAim() {
    if (PhysicsWorld::IsActive()) PhysicsWorld::Destroy();
    Player p = FloatingPlayer(true);
    p.ScriptMove = glm::vec2(1.0f, 0.0f);
    Run(p, 1.0f);
    CHECK(Near(p.FacingYaw, 90.0f, 0.05f));
    p.ScriptAim = true;
    Run(p, 0.15f);
    CHECK(Near(p.FacingYaw, 0.0f, 0.05f));
    const PlayerAnimParams& a = p.AnimParams();
    CHECK(a.Stance == PlayerStance::Aim);
    CHECK(Near(a.MoveDirection, 90.0f, 2.0f)); // strafing right
    CHECK(Near(a.AimYaw, 0.0f, 0.05f));
    CHECK(p.Aiming);
    // The camera turns 1 degree a frame for half a second: the body keeps up within a degree or two.
    float worst = 0.0f;
    for (int i = 0; i < 30; ++i) {
        p.Cam.Yaw += 1.0f;
        p.Cam.Pitch = -10.0f;
        p.Update(kDt, false);
        worst = std::max(worst, std::abs(WrapDegrees(p.Cam.Yaw - p.FacingYaw)));
    }
    CHECK(worst < 0.01f); // locked
    CHECK(Near(p.AnimParams().AimPitch, -10.0f, 1e-4f));
    // Letting go of Aim with no input: relaxed again, the facing stays.
    p.ScriptAim = false;
    p.ScriptMove = glm::vec2(0.0f);
    const float held = p.FacingYaw;
    Run(p, 0.5f);
    CHECK(Near(p.FacingYaw, held, 0.01f));
    CHECK(p.AnimParams().Stance == PlayerStance::Relaxed);
}

// First person: the rig is the camera's, so the facing follows the camera even when relaxed; the camera sits on the
// pivot with the controller's FOV, exactly as before the rig.
void TestFirstPersonIdentity() {
    if (PhysicsWorld::IsActive()) PhysicsWorld::Destroy();
    Player p = FloatingPlayer(false);
    p.ScriptMove = glm::vec2(1.0f, 0.0f);
    for (int i = 0; i < 90; ++i) {
        p.Cam.Yaw = 0.5f * (float)i;
        p.ScriptAim = (i / 20) % 2 == 1;
        p.Update(kDt, false);
        CHECK(p.Cam.Position == p.Pivot);
        CHECK(p.Cam.Fov == p.BaseFov);
        CHECK(p.ShowFirstPersonRig() && p.HideThirdPersonHeadFromCamera() && !p.ShowThirdPersonUpperBody());
    }
    CHECK(Near(p.FacingYaw, p.Cam.Yaw, 1.0f));
    CHECK(p.EyeCamera().Position == p.Cam.Position);
}

// --- The dolly ----------------------------------------------------------------------------------------------------

// V's switch takes DollyTime each way and lands on the full over-the-shoulder offset; the FOV eases monotonically.
void TestDollyTiming() {
    PlayerCameraRig rig;
    const glm::vec3 pivot(2.0f, 1.6f, -3.0f);
    const float yaw = 30.0f, pitch = 0.0f;
    rig.Update(Frame(pivot, yaw, pitch, false, kDt));
    CHECK(rig.Position() == pivot && rig.Fov() == 59.0f);
    rig.ToggleView();
    const float dt = 1.0f / 120.0f;
    int frames = 0;
    float lastFov = rig.Fov();
    bool fovMonotonic = true;
    while (rig.Dolly() < 1.0f && frames < 1000) {
        rig.Update(Frame(pivot, yaw, pitch, false, dt));
        ++frames;
        if (rig.Fov() > lastFov + 1e-5f) fovMonotonic = false;
        lastFov = rig.Fov();
    }
    CHECK(Near(frames * dt, rig.Config.DollyTime, dt + 1e-4f));
    CHECK(fovMonotonic);
    CHECK(Near(rig.Fov(), 59.0f * rig.Config.ThirdPersonFovScale, 1e-3f));
    const ViewFrame vf(yaw, pitch);
    const glm::vec3 local = vf.Local(rig.Position() - pivot);
    CHECK(Near(local, glm::vec3(rig.Config.ShoulderOffset, rig.Config.ShoulderHeight - rig.Config.BoomDrop, rig.Config.BoomLength),
               1e-4f));
    // And back again, the same time.
    rig.ToggleView();
    frames = 0;
    while (rig.Dolly() > 0.0f && frames < 1000) { rig.Update(Frame(pivot, yaw, pitch, false, dt)); ++frames; }
    CHECK(Near(frames * dt, rig.Config.DollyTime, dt + 1e-4f));
    CHECK(rig.Position() == pivot && rig.Fov() == 59.0f);
    // Turned round mid-way, it heads back from where it was: no jump.
    rig.ToggleView();
    for (int i = 0; i < 20; ++i) rig.Update(Frame(pivot, yaw, pitch, false, dt));
    const glm::vec3 before = rig.Position();
    rig.ToggleView();
    rig.Update(Frame(pivot, yaw, pitch, false, dt));
    CHECK(glm::length(rig.Position() - before) < 0.05f);
    // Paused (dt 0): nothing moves.
    const glm::vec3 held = rig.Position();
    rig.Update(Frame(pivot, yaw, pitch, false, 0.0f));
    CHECK(rig.Position() == held);
}

// V again mid-way: the camera slows, stops and comes back (its speed eased over kDollyTurnSeconds), not bounced off;
// and how first person the view is (FirstPersonWeight) runs 1 at the eye down to 0 at the crossover, smoothly.
void TestDollyTurnAndFirstPersonWeight() {
    PlayerCameraRig rig;
    const glm::vec3 pivot(0.0f, 1.6f, 0.0f);
    const float yaw = 0.0f, pitch = 0.0f, dt = 1.0f / 120.0f;
    rig.Update(Frame(pivot, yaw, pitch, false, kDt));
    CHECK(rig.FirstPersonWeight() == 1.0f);
    rig.ToggleView();
    std::vector<glm::vec3> at{rig.Position()};
    float lastW = 1.0f;
    bool wSmooth = true, wDown = true, zeroAtCross = true;
    for (int i = 0; i < 36; ++i) { // out past the crossover (0.3 of 0.6 s)
        rig.Update(Frame(pivot, yaw, pitch, false, dt));
        at.push_back(rig.Position());
        const float w = rig.FirstPersonWeight();
        if (w > lastW + 1e-6f) wDown = false;
        // (Over the ~0.24 s the push takes from the eyes to the crossover: at most 0.121 a 120 Hz frame, where the
        // camera speeds up past ~0.15 m.)
        if (std::fabs(w - lastW) > 0.13f) wSmooth = false;
        if (!rig.ShowFirstPersonRig() && w != 0.0f) zeroAtCross = false;
        lastW = w;
    }
    CHECK(wDown);
    CHECK(wSmooth);
    CHECK(zeroAtCross);
    CHECK(lastW == 0.0f);
    rig.ToggleView(); // and back, mid-way
    for (int i = 0; i < 120; ++i) {
        rig.Update(Frame(pivot, yaw, pitch, false, dt));
        at.push_back(rig.Position());
    }
    CHECK(rig.Dolly() == 0.0f && rig.Position() == pivot && rig.FirstPersonWeight() == 1.0f);
    // The camera's speed changes by at most a little a frame around the turn (it stopped dead and reversed before: about
    // twice its speed in one frame).
    float worstKick = 0.0f, fastest = 0.0f;
    for (size_t i = 2; i < at.size(); ++i) {
        const glm::vec3 v1 = (at[i - 1] - at[i - 2]) / dt, v2 = (at[i] - at[i - 1]) / dt;
        worstKick = std::max(worstKick, glm::length(v2 - v1));
        fastest = std::max(fastest, glm::length(v2));
    }
    CHECK(fastest > 1.0f && worstKick < 0.25f * fastest);
}

// The path pushes along the view into the eyes: farther from them all the way out (one move, no leg turning a corner),
// near them coming from behind (lined up with the view), over the shoulder on the way (the sideways part leads), and
// clear of the head wherever the head still draws (d at or past the crossover) - out or back, either shoulder, aiming or
// not, at any pitch. (The head as a ball of kHeadRadius about kHeadBack behind the eyes, as the body's is.)
void TestDollyPathPushIn() {
    constexpr float kHeadBack = 0.09f, kHeadRadius = 0.11f, kClear = kHeadRadius + 0.06f;
    PlayerCameraRig rig;
    const float dx = rig.Config.CrossoverDistance;
    bool outward = true, lined = true, clear = true, over = true;
    for (float aim : {0.0f, 1.0f})
        for (float side : {-1.0f, 1.0f}) {
            float last = -1.0f;
            for (int i = 0; i <= 1000; ++i) {
                const float t = i / 1000.0f;
                const glm::vec3 o = rig.PathOffset(t, side, aim);
                const float d = glm::length(o);
                if (i > 0 && d <= last) outward = false;
                last = d;
                if (d > 1e-3f && d < 2.0f * dx && o.z < 0.7f * d) lined = false;
                if (d >= dx && glm::length(o - glm::vec3(0.0f, 0.0f, kHeadBack)) < kClear) clear = false;
                if (t > 0.0f && t < 1.0f && PlayerCameraRig::SideEase(t) < PlayerCameraRig::BackEase(t)) over = false;
            }
        }
    CHECK(outward);
    CHECK(lined);
    CHECK(clear);
    CHECK(over);
    CHECK(PlayerCameraRig::SideEase(0.0f) == 0.0f && PlayerCameraRig::BackEase(0.0f) == 0.0f);
    CHECK(PlayerCameraRig::SideEase(1.0f) == 1.0f && PlayerCameraRig::BackEase(1.0f) == 1.0f);
    // The rig, frame by frame, out and back.
    for (float pitch : {0.0f, 35.0f, -50.0f})
        for (bool left : {false, true})
            for (bool aim : {false, true}) {
                PlayerCameraRig r;
                if (left) r.SwapShoulder();
                const glm::vec3 pivot(0.0f, 1.6f, 0.0f);
                const float yaw = -90.0f;
                // Behind = back along the view's heading (level), so the shoulder point's small rise doesn't count as
                // "behind" when the view pitches down.
                const ViewFrame level(yaw, 0.0f);
                r.Update(Frame(pivot, yaw, pitch, aim, kDt));
                bool ok = true, crossedClear = true;
                bool wasRig = r.ShowFirstPersonRig();
                const ViewFrame view(yaw, pitch);
                auto check = [&]() {
                    const glm::vec3 o = view.Local(r.Position() - pivot);
                    const float headGap = glm::length(o - glm::vec3(0.0f, 0.0f, kHeadBack));
                    if (r.ShowThirdPersonUpperBody() && headGap < kClear) ok = false; // in the head while it draws
                    if (r.ShowFirstPersonRig() != wasRig && headGap < kClear) crossedClear = false;
                    wasRig = r.ShowFirstPersonRig();
                    (void)level;
                };
                r.ToggleView();
                for (int i = 0; i < 45; ++i) { r.Update(Frame(pivot, yaw, pitch, aim, kDt)); check(); }
                CHECK(r.ShowThirdPersonUpperBody());
                r.ToggleView();
                for (int i = 0; i < 45; ++i) { r.Update(Frame(pivot, yaw, pitch, aim, kDt)); check(); }
                CHECK(r.ShowFirstPersonRig());
                CHECK(ok);
                CHECK(crossedClear);
            }
}

// X swaps the shoulder in ShoulderSwapTime; Aim pulls the camera in tighter and zooms a little.
void TestShoulderSwapAndAim() {
    PlayerCameraRig rig;
    rig.SetThirdPerson(true);
    rig.Snap();
    const glm::vec3 pivot(0.0f, 1.6f, 0.0f);
    const ViewFrame vf(0.0f, 0.0f);
    rig.Update(Frame(pivot, 0.0f, 0.0f, false, kDt));
    CHECK(Near(vf.Local(rig.Position() - pivot).x, rig.Config.ShoulderOffset, 1e-4f)); // right shoulder
    rig.SwapShoulder();
    int frames = 0;
    while (rig.Side() > -1.0f && frames < 600) { rig.Update(Frame(pivot, 0.0f, 0.0f, false, kDt)); ++frames; }
    CHECK(Near(frames * kDt, rig.Config.ShoulderSwapTime, kDt + 1e-4f));
    CHECK(Near(vf.Local(rig.Position() - pivot).x, -rig.Config.ShoulderOffset, 1e-4f)); // left shoulder
    const float hipDistance = rig.Distance(), hipFov = rig.Fov();
    for (int i = 0; i < 30; ++i) rig.Update(Frame(pivot, 0.0f, 0.0f, true, kDt));
    CHECK(rig.AimBlend() == 1.0f);
    CHECK(rig.Distance() < hipDistance * 0.7f);
    CHECK(rig.Distance() >= rig.Config.CrossoverDistance); // near first person, still over the shoulder
    CHECK(Near(rig.Fov(), hipFov * rig.Config.AimFovScale, 1e-3f));
    const glm::vec3 local = vf.Local(rig.Position() - pivot);
    CHECK(Near(local, glm::vec3(-rig.Config.AimShoulderOffset, rig.Config.AimShoulderHeight, rig.Config.AimBoomLength), 1e-4f));
}

// --- The crossover rule ------------------------------------------------------------------------------------------

// One threshold d_x, the same both ways, decided from the camera's distance alone: walls drive d in and out across it.
void TestCrossoverOneThreshold() {
    PlayerCameraRig rig;
    rig.SetThirdPerson(true);
    const float dx = rig.Config.CrossoverDistance;
    const glm::vec3 pivot(0.0f, 1.6f, 0.0f);
    // Yaw 0: front +X, right +Z (and the sideways leg rises a little: ShoulderHeight). A wall right behind the pivot stops the back leg (d = the sideways leg); a wall on the
    // right shortens the sideways leg to put d where the test wants it.
    FakeWorld w;
    auto place = [&](float d) {
        w.Planes.clear();
        w.Planes.push_back({glm::vec3(-rig.Config.ProbeRadius - 1e-3f, 0.0f, 0.0f), glm::vec3(1.0f, 0.0f, 0.0f)}); // behind
        w.Planes.push_back({glm::vec3(0.0f, 0.0f, 0.0f), glm::vec3(0.0f, 0.0f, -1.0f)});                          // right
        const float sideLen = std::sqrt(rig.Config.ShoulderOffset * rig.Config.ShoulderOffset +
                                        rig.Config.ShoulderHeight * rig.Config.ShoulderHeight);
        // The sideways leg's z component per metre along it.
        const float zPer = rig.Config.ShoulderOffset / sideLen;
        w.Planes.back().Point.z = d * zPer + rig.Config.ProbeRadius; // the sphere stops d along the leg
    };
    const std::vector<float> path = {0.20f, 0.26f, 0.29f, 0.299f, 0.301f, 0.31f, 0.35f, 0.40f,
                                     0.35f, 0.31f, 0.301f, 0.299f, 0.29f, 0.26f, 0.20f};
    bool rule = true, exclusive = true;
    std::vector<bool> fp;
    for (float d : path) {
        place(d);
        rig.Snap(); // straight onto what the walls allow (pull-in is immediate anyway; the ease-out isn't under test here)
        rig.Update(Frame(pivot, 0.0f, 0.0f, false, kDt, &w));
        if (rig.ShowFirstPersonRig() != (rig.Distance() < dx)) rule = false;
        if (rig.ShowFirstPersonRig() == rig.ShowThirdPersonUpperBody()) exclusive = false;
        if (rig.HideThirdPersonHeadFromCamera() != rig.ShowFirstPersonRig()) exclusive = false;
        CHECK(Near(rig.Distance(), d, 0.01f));
        fp.push_back(rig.ShowFirstPersonRig());
    }
    CHECK(rule);
    CHECK(exclusive);
    // Out: first person until d reaches d_x; back: first person again as soon as it drops below. Mirror images.
    const std::vector<bool> want = {true, true, true, true, false, false, false, false,
                                    false, false, false, true, true, true, true};
    CHECK(fp == want);
}

// --- Boom collision ----------------------------------------------------------------------------------------------

// A wall behind: the boom shortens at once and the camera's sphere stays clear of it; once the wall goes it eases back
// out slowly; a wall right beside the shoulder pulls the camera into first person. Never inside, at any angle.
void TestBoomCollision() {
    PlayerCameraRig rig;
    rig.SetThirdPerson(true);
    rig.Snap();
    const float r = rig.Config.ProbeRadius;
    glm::vec3 pivot(0.0f, 1.6f, 0.0f);
    FakeWorld none, w;
    rig.Update(Frame(pivot, 0.0f, 0.0f, false, kDt, &none));
    const float full = rig.Distance();
    CHECK(rig.BackReach() == 1.0f && rig.SideReach() == 1.0f);
    // A wall 0.7 m behind the pivot (yaw 0: behind is -X): pulled in the same frame, clear of the wall.
    w.Planes.push_back({glm::vec3(-0.7f, 0.0f, 0.0f), glm::vec3(1.0f, 0.0f, 0.0f)});
    rig.Update(Frame(pivot, 0.0f, 0.0f, false, kDt, &w));
    CHECK(rig.Distance() < full);
    CHECK(w.Clear(rig.Position(), r));
    CHECK(Near(rig.Position().x, -0.7f + r, 1e-3f)); // as far back as the wall allows
    CHECK(rig.ShowThirdPersonUpperBody());           // still over the shoulder: the sideways leg is clear
    // Walking back into it: pulled in further each frame, never inside.
    bool clear = true;
    for (int i = 0; i < 20; ++i) {
        pivot.x -= 0.02f;
        rig.Update(Frame(pivot, 0.0f, 0.0f, false, kDt, &w));
        if (!w.Clear(rig.Position(), r)) clear = false;
    }
    CHECK(clear);
    // The wall goes: one frame later the camera has come back only a little of the way (slow ease-out)...
    const float pulled = rig.Distance();
    rig.Update(Frame(pivot, 0.0f, 0.0f, false, kDt, &none));
    const float step = rig.Distance() - pulled;
    CHECK(step > 0.0f && step < 0.1f * (full - pulled));
    // ... and is all the way out within about 2 s.
    for (int i = 0; i < 120; ++i) rig.Update(Frame(pivot, 0.0f, 0.0f, false, kDt, &none));
    CHECK(Near(rig.Distance(), full, 0.01f));
    // A wall right at the right shoulder (yaw 0: right is +Z): the sideways leg is cut short at once, the camera
    // still goes back over what's left of the shoulder.
    FakeWorld side;
    side.Planes.push_back({glm::vec3(0.0f, 0.0f, r + 0.3f * rig.Config.ShoulderOffset), glm::vec3(0.0f, 0.0f, -1.0f)});
    rig.Update(Frame(pivot, 0.0f, 0.0f, false, kDt, &side));
    CHECK(side.Clear(rig.Position(), r));
    CHECK(rig.SideReach() < 0.5f && rig.BackReach() > 0.99f && rig.ShowThirdPersonUpperBody());
    // Backed into that corner (a wall behind too): both legs cut short, the camera beside the head: first person.
    side.Planes.push_back({glm::vec3(pivot.x - r - 0.01f, 0.0f, 0.0f), glm::vec3(1.0f, 0.0f, 0.0f)});
    side.Planes[0].Point.z = r + 0.1f;
    rig.Update(Frame(pivot, 0.0f, 0.0f, false, kDt, &side));
    CHECK(side.Clear(rig.Position(), r));
    CHECK(rig.ShowFirstPersonRig() && rig.HideThirdPersonHeadFromCamera());
    // A box corner around the player (behind, right, above): the view sweeps round and up and down; the sphere never
    // enters any of it, dolly and aim changing on the way.
    FakeWorld corner;
    corner.Planes.push_back({glm::vec3(-0.6f, 0.0f, 0.0f), glm::vec3(1.0f, 0.0f, 0.0f)});
    corner.Planes.push_back({glm::vec3(0.0f, 0.0f, 0.5f), glm::vec3(0.0f, 0.0f, -1.0f)});
    corner.Planes.push_back({glm::vec3(0.0f, 2.1f, 0.0f), glm::vec3(0.0f, -1.0f, 0.0f)});
    PlayerCameraRig sweep;
    sweep.SetThirdPerson(true);
    sweep.Snap();
    bool never = true;
    for (int i = 0; i < 720; ++i) {
        if (i % 97 == 0) sweep.ToggleView();
        if (i % 61 == 0) sweep.SwapShoulder();
        const float yaw = 3.0f * i, pitch = 60.0f * std::sin(i * 0.05f);
        sweep.Update(Frame(glm::vec3(0.0f, 1.6f, 0.0f), yaw, pitch, (i / 40) % 2 == 1, kDt, &corner));
        if (!corner.Clear(sweep.Position(), r)) never = false;
    }
    CHECK(never);
    // First person casts nothing.
    PlayerCameraRig fp;
    FakeWorld counter;
    fp.Update(Frame(pivot, 0.0f, 0.0f, false, kDt, &counter));
    CHECK(counter.Casts == 0);
}

// --- Against PhysX ---------------------------------------------------------------------------------------------

struct BoxWorld {
    World world;
    bool Ok = false;
    void Box(const glm::vec3& centre, const glm::vec3& half) {
        const entt::entity e = world.CreateEmptyEntity(centre, glm::vec3(0.0f), glm::vec3(1.0f), "Box");
        ColliderComponent c;
        c.Kind = ColliderComponent::Shape::Box;
        c.HalfExtents = half;
        world.Registry.emplace<ColliderComponent>(e, c);
    }
    void Start() {
        world.SyncActiveInHierarchy();
        world.RebuildWorldTransformCache();
        PhysicsWorld::Create(world);
        Ok = PhysicsWorld::IsActive();
    }
    ~BoxWorld() { PhysicsWorld::Destroy(); }
};

// --- Following ---------------------------------------------------------------------------------------------------

// Auto-follow: nothing until the mouse has rested AutoFollowDelay, nothing while slow or walking at the camera; then the
// view swings toward the walk, eased in, never past it, the short way round, faster the faster the walk.
void TestAutoFollow() {
    PlayerCameraSettings s;
    using R = PlayerCameraRig;
    CHECK(R::AutoFollowYaw(s, 0.0f, 90.0f, 3.5f, s.AutoFollowDelay - 0.01f, kDt) == 0.0f); // the mouse moved lately
    CHECK(R::AutoFollowYaw(s, 0.0f, 90.0f, s.AutoFollowMinSpeed * 0.5f, 5.0f, kDt) == 0.0f); // standing about
    CHECK(R::AutoFollowYaw(s, 0.0f, 180.0f, 3.5f, 5.0f, kDt) == 0.0f);                    // walking at the camera
    CHECK(R::AutoFollowYaw(s, 0.0f, 90.0f, 3.5f, 5.0f, 0.0f) == 0.0f);                    // paused
    PlayerCameraSettings off = s;
    off.AutoFollow = false;
    CHECK(R::AutoFollowYaw(off, 0.0f, 90.0f, 3.5f, 5.0f, kDt) == 0.0f);
    // The swing, from the moment the delay runs out: starts gently, never overshoots or turns faster than its cap,
    // nearly there in 5 s.
    float yaw = 0.0f, since = s.AutoFollowDelay, firstStep = -1.0f, fastest = 0.0f;
    bool monotonic = true;
    for (int i = 0; i < 300; ++i) {
        const float next = R::AutoFollowYaw(s, yaw, 90.0f, s.AutoFollowFullSpeed, since, kDt);
        if (next < yaw - 1e-5f || next > 90.0f + 1e-4f) monotonic = false;
        fastest = std::max(fastest, (next - yaw) / kDt);
        if (firstStep < 0.0f) firstStep = next - yaw;
        yaw = next;
        since += kDt;
    }
    CHECK(monotonic);
    CHECK(firstStep < 0.01f);
    CHECK(yaw > 85.0f && yaw <= 90.0f);
    CHECK(fastest <= s.AutoFollowMaxTurnRate + 1e-2f);
    // Held sideways (the move stays 90 degrees off however the view turns): a slow bend, under half the cap.
    const float sideways = R::AutoFollowYaw(s, 0.0f, 90.0f, s.AutoFollowFullSpeed, 3.0f, kDt);
    CHECK(sideways > 0.0f && sideways / kDt < 0.5f * s.AutoFollowMaxTurnRate + 1e-3f);
    // A walk is slower to swing than a run.
    float walk = 0.0f, run = 0.0f;
    for (int i = 0; i < 60; ++i) {
        walk = R::AutoFollowYaw(s, walk, 90.0f, s.AutoFollowFullSpeed * 0.4f, 3.0f, kDt);
        run = R::AutoFollowYaw(s, run, 90.0f, s.AutoFollowFullSpeed, 3.0f, kDt);
    }
    CHECK(walk > 0.0f && walk < run);
    // Across +-180: the short way (170 -> -170 is +20, not -340).
    const float wrapped = R::AutoFollowYaw(s, 170.0f, -170.0f, 3.5f, 3.0f, kDt);
    CHECK(wrapped > 170.0f && wrapped < 190.0f);
}

// The trailing pivot: running, the camera falls a little behind (at most FollowMaxLag) and catches up once the body
// stops; a teleport and first person reset it; aiming holds the camera exactly on its offset.
void TestFollowLag() {
    PlayerCameraRig rig;
    rig.SetThirdPerson(true);
    rig.Snap();
    glm::vec3 pivot(0.0f, 1.6f, 0.0f);
    const ViewFrame vf(0.0f, 0.0f);
    rig.Update(Frame(pivot, 0.0f, 0.0f, false, kDt));
    const glm::vec3 rest = vf.Local(rig.Position() - pivot);
    CHECK(glm::length(rig.FollowLag()) == 0.0f);
    bool capped = true;
    for (int i = 0; i < 60; ++i) { // running forward (+X) at 5 m/s for a second
        pivot.x += 5.0f * kDt;
        rig.Update(Frame(pivot, 0.0f, 0.0f, false, kDt));
        if (glm::length(rig.FollowLag()) > rig.Config.FollowMaxLag + 1e-4f) capped = false;
    }
    CHECK(capped);
    CHECK(rig.FollowLag().x < -0.1f);                                      // behind the run
    CHECK(vf.Local(rig.Position() - pivot).z > rest.z + 0.1f);            // so the camera is that much further back
    for (int i = 0; i < 60; ++i) rig.Update(Frame(pivot, 0.0f, 0.0f, false, kDt)); // stopped
    CHECK(glm::length(rig.FollowLag()) < 0.01f);
    CHECK(Near(vf.Local(rig.Position() - pivot), rest, 0.01f));
    // A teleport starts it over.
    for (int i = 0; i < 10; ++i) { pivot.x += 5.0f * kDt; rig.Update(Frame(pivot, 0.0f, 0.0f, false, kDt)); }
    pivot.x += 30.0f;
    rig.Update(Frame(pivot, 0.0f, 0.0f, false, kDt));
    CHECK(glm::length(rig.FollowLag()) == 0.0f);
    // Aimed: on the aim offset exactly while running.
    for (int i = 0; i < 60; ++i) { pivot.x += 5.0f * kDt; rig.Update(Frame(pivot, 0.0f, 0.0f, true, kDt)); }
    CHECK(Near(vf.Local(rig.Position() - pivot),
               glm::vec3(rig.Config.AimShoulderOffset, rig.Config.AimShoulderHeight, rig.Config.AimBoomLength), 1e-4f));
    // First person: on the pivot, no lag.
    PlayerCameraRig fp;
    fp.Snap();
    glm::vec3 q(0.0f, 1.6f, 0.0f);
    for (int i = 0; i < 30; ++i) { q.x += 5.0f * kDt; fp.Update(Frame(q, 0.0f, 0.0f, false, kDt)); }
    CHECK(fp.Position() == q && glm::length(fp.FollowLag()) == 0.0f);
}

// PhysicsWorld::SphereCast, and the player over the shoulder with a real wall behind it: the boom pulls in clear of the
// wall; a jump reports Jumped then Landed.
void TestPlayerCameraPhysX() {
    BoxWorld b;
    b.Box(glm::vec3(0.0f, -0.5f, 0.0f), glm::vec3(20.0f, 0.5f, 20.0f));  // floor, top at y 0
    b.Box(glm::vec3(-1.1f, 1.5f, 0.0f), glm::vec3(0.1f, 1.5f, 5.0f));    // a wall, its face at x -1.0
    b.Start();
    CHECK(b.Ok);
    if (!b.Ok) return;
    // The wrapper: a sphere from x 0 toward -X stops with its centre a radius off the face.
    QueryFilter f;
    f.HitTriggers = 0;
    RaycastHit hit;
    const float from[3] = {0.0f, 1.5f, 0.0f}, dir[3] = {-1.0f, 0.0f, 0.0f};
    CHECK(PhysicsWorld::SphereCast(from, 0.2f, dir, 5.0f, f, hit) && hit.Hit);
    CHECK(Near(hit.Distance, 0.8f, 0.01f));
    const float away[3] = {1.0f, 0.0f, 0.0f};
    CHECK(!PhysicsWorld::SphereCast(from, 0.2f, away, 5.0f, f, hit));

    Player p;
    p.ScriptedMove = true;
    p.JumpEnabled = true;
    p.Pivot = glm::vec3(0.0f, 0.02f + p.EyeHeight, 0.0f);
    p.RespawnFeet = glm::vec3(0.0f, 0.02f, 0.0f);
    p.Cam.Yaw = 0.0f; // facing +X: the wall is behind
    p.FacingYaw = 0.0f;
    p.View.SetThirdPerson(true);
    p.View.Snap();
    for (int i = 0; i < 30; ++i) p.Update(kDt, false);
    CHECK(p.Grounded);
    const float r = p.View.Config.ProbeRadius;
    CHECK(p.Cam.Position.x >= -1.0f + r - 1e-3f);           // clear of the wall
    CHECK(p.View.Distance() < p.View.Config.BoomLength);     // pulled in
    CHECK(p.ShowThirdPersonUpperBody());                     // over the shoulder still
    CHECK(Near(p.Pivot.y, p.Feet.y + p.EyeHeight, 1e-3f));
    // Jump: Jumped on the take-off frame, Landed on touch-down, each once.
    int jumped = 0, landed = 0;
    p.ScriptJump = true;
    p.Update(kDt, false);
    p.ScriptJump = false;
    jumped += p.AnimParams().Jumped ? 1 : 0;
    CHECK(p.AnimParams().Jumped && !p.AnimParams().Grounded);
    for (int i = 0; i < 120; ++i) {
        p.Update(kDt, false);
        jumped += p.AnimParams().Jumped ? 1 : 0;
        landed += p.AnimParams().Landed ? 1 : 0;
    }
    CHECK(jumped == 1 && landed == 1);
    CHECK(p.Grounded);
}

} // namespace

void RegisterPlayerCameraTests(UnitTestSupport::TestList& tests) {
    tests.push_back({"PlayerFacingStep", TestFacingStep});
    tests.push_back({"PlayerCameraDollyTurnAndFirstPersonWeight", TestDollyTurnAndFirstPersonWeight});
    tests.push_back({"PlayerFacingRelaxed", TestFacingRelaxed});
    tests.push_back({"PlayerFacingAim", TestFacingAim});
    tests.push_back({"PlayerCameraFirstPersonIdentity", TestFirstPersonIdentity});
    tests.push_back({"PlayerCameraDollyTiming", TestDollyTiming});
    tests.push_back({"PlayerCameraDollyPathPushIn", TestDollyPathPushIn});
    tests.push_back({"PlayerCameraShoulderSwapAndAim", TestShoulderSwapAndAim});
    tests.push_back({"PlayerCameraCrossoverOneThreshold", TestCrossoverOneThreshold});
    tests.push_back({"PlayerCameraBoomCollision", TestBoomCollision});
    tests.push_back({"PlayerCameraAutoFollow", TestAutoFollow});
    tests.push_back({"PlayerCameraFollowLag", TestFollowLag});
    tests.push_back({"PlayerCameraPhysX", TestPlayerCameraPhysX});
}
