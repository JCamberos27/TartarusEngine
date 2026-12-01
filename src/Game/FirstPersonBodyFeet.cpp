#include "FirstPersonBody.h"
#include "FirstPersonBodyInternal.h"
#include "Profiler.h"
#include "BodyDebugDraw.h"
#include "AnimatorController.h"
#include "FirstPersonBodyContract.h"
#include "FirstPersonAnimation.h" // FirstPersonAnimatorContract::kTagHidden: the arms rig hidden (unarmed)

#include "Camera.h"
#include "Components.h"
#include "GameModuleAPI.h"
#include "IK.h"
#include "Log.h"
#include "Model.h"
#include "OutfitCoverage.h"
#include "OutfitSystem.h"
#include "PhysicsWorld.h"
#include "Player.h"
#include "SkinHideBuffer.h"
#include "World.h"

#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <map>
#include <tuple>
#include <cstdio>
#include <sstream>

// FirstPersonBody: the feet on the ground - the foot lock, the ground rays, the legs' reach and their two-bone IK.

using namespace FirstPersonBodyDetail;

void FirstPersonBody::ApplyFootIK(World& world, const FirstPersonBodyComponent& cfg, float dt) {
    auto& reg = world.Registry;
    const bool airborne = m_Mm.Airborne();
    const bool on = cfg.FootIK && m_Grounded && PhysicsWorld::HasCharacter() && reg.valid(m_Driver) && !airborne;
    m_FootWeight += ((on ? 1.0f : 0.0f) - m_FootWeight) * Follow(dt, cfg.FootIKFade);
    const FootLockPrev prevLock = m_LockPrev; // (kept again below once this frame's are known: a return before has none)
    m_LockPrev.Have = false;
    if (m_FootWeight < 1e-3f) {
        m_HaveFootGround = false;
        m_HaveFoot = false;
        m_Lock.Reset();
        return;
    }
    const auto* rc = reg.try_get<RenderableComponent>(m_Driver);
    if (!rc || !rc->ModelRef) return;
    const Model& drv = *rc->ModelRef;
    thread_local IK::Pose driverPose; // (a copy: the legs below re-pose the driver)
    driverPose = drv.AppliedLocalPose();
    if (driverPose.empty() || (int)driverPose.size() != drv.NodeCount()) return;
    const int footNode[2] = {drv.NodeIndex(Bone(FPBody::kBoneFoot[0])), drv.NodeIndex(Bone(FPBody::kBoneFoot[1]))};
    if (footNode[0] < 0 || footNode[1] < 0) return;

    const auto& t = reg.get<TransformComponent>(m_Body);
    const float scale = std::max(t.Scale.y, 1e-3f);
    const glm::quat yaw = YawRotation(m_Yaw);
    thread_local std::vector<int> parents; // (scratch kept between frames: no per-frame allocation)
    thread_local std::vector<glm::mat4> globals;
    parents.resize(driverPose.size());
    for (int i = 0; i < (int)driverPose.size(); ++i) parents[i] = drv.NodeParent(i);
    IK::ComputeGlobals(driverPose, parents, globals);

    const float maxDrop = std::max(cfg.FootIKMaxDrop, 0.0f);
    const float capsuleY = m_Feet.y - m_StepOffset;
    float animHeight[2];
    glm::vec3 lockShift[2] = {glm::vec3(0.0f), glm::vec3(0.0f)}; // world, horizontal: animated foot -> where it is drawn
    // Foot lock: a planted foot stays where it landed in the world - walking, turning on the spot, starting and stopping
    // alike - and catches up through its swing once it lifts, or steps once the leg can no longer reach it (IK::FootLock).
    // Motion matching: the lock holds the ball of the foot, not the ankle - the body turning over a planted foot (faster than
    // the clip turns: the facing's pull toward the view) swivels it on its ball, as a foot pivots, instead of sweeping its
    // toes over the floor; and a foot let go steps clear over the way the turn carries it (FootLockSettings::StepForTravel).
    IK::FootLockSettings lockSet = IK::FootLockFrom(cfg);
    // MmTune FootLock.Log=1: every lock and let-go, with why (a diagnosis aid).
    static const bool lockLog = MmTune("FootLock.Log", 0.0f) > 0.0f;
    static float lockClock = 0.0f;
    lockClock += dt;
    // Experiment knobs (MmTune: FootLock.<field>).
    lockSet.Height = MmTune("FootLock.Height", lockSet.Height);
    lockSet.Lift = MmTune("FootLock.Lift", lockSet.Lift);
    lockSet.Speed = MmTune("FootLock.Speed", lockSet.Speed);
    lockSet.Reach = MmTune("FootLock.Reach", lockSet.Reach);
    lockSet.MaxDrift = MmTune("FootLock.MaxDrift", lockSet.MaxDrift);
    lockSet.Release = MmTune("FootLock.Release", lockSet.Release);
    lockSet.StepHeight = MmTune("FootLock.StepHeight", lockSet.StepHeight);
    lockSet.StepMax = MmTune("FootLock.StepMax", lockSet.StepMax);
    lockSet.LiftFirst = MmTune("FootLock.LiftFirst", lockSet.LiftFirst);
    lockSet.SprintSpeed = MmTune("FootLock.SprintSpeed", lockSet.SprintSpeed);
    // A walk lands on its heel and rolls onto its sole (FootLockSettings::HeelRolls); a jog and a run land on the forefoot.
    // ... and only walking on: a body turning over a landing foot (a look-about, a flick) holds it from the strike, as before.
    static const float kWalkOnTurn = MmTune("FootLock.WalkOnTurn", 0.15f); // rad/s (~9 deg/s) the body may turn and still be walking on
    // (Eased: the turn rate is last step's yaw over its dt, and at a high frame rate a straight walk's own sway crossed the
    // line frame to frame.)
    m_WalkTurn += (std::fabs(m_Mm.YawRate()) - m_WalkTurn) * Follow(dt, 0.2f);
    const bool walkingOn = m_Mm.PlayingWalkGait() && !m_Mm.Turning() && m_WalkTurn < kWalkOnTurn;
    m_WalkingOn = walkingOn ? m_WalkingOn + dt : 0.0f;
    m_MovingFor = m_Mm.CapsuleSpeed() > 0.5f ? m_MovingFor + dt : 0.0f;
    static const float kWalkOnSteady = MmTune("FootLock.WalkOnSteady", 1.0f); // s of walkingOn before the heel rolls and a step at full stretch lets go flat (below): not a turn's lull
    lockSet.HeelRolls = MmTune("FootLock.HeelRolls", lockSet.HeelRolls ? 1.0f : 0.0f) > 0.0f && m_WalkingOn >= kWalkOnSteady;

    if (m_Mm.PlayingSprint()) lockSet.Speed = std::max(lockSet.Speed, lockSet.SprintSpeed); // (FootLockSettings::SprintSpeed)
    const bool pivot = true; // (motion matching: a planted foot pivots with the body's turn)
    lockSet.StepForTravel = pivot;
    // (A foot at rest near the ground is down: IK::FootLockSettings. Standing only, under kRestFloorSpeed: walking on, a
    // stance foot rolling onto its toe "rests" too, its floor rose with it, and the lock then took a foot passing low in its
    // swing as landed - held 25 cm off its animation, stepped with the arc as the other foot lifted: both feet up.)
    constexpr float kRestFloorSpeed = 0.3f; // m/s, the capsule's
    lockSet.RestFloor = MmTune("FootLock.RestFloor", 1.0f) > 0.0f && m_Mm.CapsuleSpeed() < kRestFloorSpeed;
    const int ballNode[2] = {drv.NodeIndex(Bone(FPBody::kBoneBall[0])), drv.NodeIndex(Bone(FPBody::kBoneBall[1]))};
    // Standing still with both feet held: a foot planted while the stance was narrow (an idle take's brief moment with the feet
    // together, a stop's settle) stays there, each only ~4 cm off its animation - far under Drift - while the take stands wider.
    // Held that much closer together than the animation's own feet (FootLockNarrowRelease), the foot farther off its animation
    // lets go and catches up (one at a time: both up at once would leave the body on neither). Only when the body really stands:
    // no move asked and no turn on the spot (pushing into a wall plays the walk in place; a turn loses width in the current yaw).
    int narrowRelease = -1; // the foot let go this frame
    if (const float tol = MmTune("FootLock.NarrowRelease", cfg.FootLockNarrowRelease);
        tol > 0.0f && m_Mm.CapsuleSpeed() < 0.1f && m_Mm.Still() && !m_Mm.Turning() && m_Lock.Locked(0) && m_Lock.Locked(1)) {
        float animX[2], drawnX[2];
        const glm::quat yawInv = glm::inverse(yaw);
        for (int s = 0; s < 2; ++s) {
            animX[s] = scale * IK::Position(globals[footNode[s]]).x;
            drawnX[s] = (yawInv * (m_Lock.Pinned(s) - m_Feet)).x;
        }
        if (std::abs(animX[0] - animX[1]) - std::abs(drawnX[0] - drawnX[1]) > tol)
            narrowRelease = std::abs(drawnX[0] - animX[0]) >= std::abs(drawnX[1] - animX[1]) ? 0 : 1;
    }
    // This frame's lock inputs: the clip's feet and balls in the body (the heel from the strike, then the ball once it is
    // down: IK::FootLock::Step's `ball`; the offset moves the whole foot, its rotation the clip's, so the held point stays
    // put either way).
    IK::FootLockPose lockPose;
    lockPose.Root = m_Feet;
    lockPose.Facing = yaw;
    IK::FootLockSettings footSets[2] = {lockSet, lockSet};
    for (int s = 0; s < 2; ++s) {
        lockPose.Local[s] = scale * IK::Position(globals[footNode[s]]);
        lockPose.HaveBall[s] = pivot && ballNode[s] >= 0;
        lockPose.Ball[s] = lockPose.HaveBall[s] ? scale * IK::Position(globals[ballNode[s]]) : glm::vec3(0.0f);
        if (s == narrowRelease) footSets[s].MaxDrift = 0.0f;
    }
    static const char* const kLegs[2][3] = {{FPBody::kBoneThigh[0], FPBody::kBoneCalf[0], FPBody::kBoneFoot[0]}, {FPBody::kBoneThigh[1], FPBody::kBoneCalf[1], FPBody::kBoneFoot[1]}};
    // Each leg off the driver (`globals` are still its): the hip, and the leg's length (0: no leg found).
    glm::vec3 legHip[2] = {glm::vec3(0.0f), glm::vec3(0.0f)};
    float legLength[2] = {0.0f, 0.0f};
    for (int s = 0; s < 2; ++s) {
        const int thigh = drv.NodeIndex(Bone(kLegs[s][0])), calf = drv.NodeIndex(Bone(kLegs[s][1]));
        if (thigh < 0 || calf < 0) continue;
        const glm::vec3 hip = IK::Position(globals[thigh]), knee = IK::Position(globals[calf]), foot = IK::Position(globals[footNode[s]]);
        legHip[s] = hip;
        legLength[s] = glm::length(knee - hip) + glm::length(foot - knee);
    }
    // A held foot the hips have walked or climbed on from lets go and steps once its leg would need more than the lock's
    // Reach (IK::FootLock::Overreach). `own`: the clip's foot on the ground, `shift` the lock's, both in the driver's space;
    // `lag`: the lock's shift (world), for the log. `stepDt`: the lock's step (a sub-step's, on a long frame).
    auto reachTest = [&](int s, const glm::vec3& own, const glm::vec3& shift, const glm::vec3& lag, float stepDt, float clock) {
        const float leg = legLength[s];
        if (leg <= 1e-5f || !m_Lock.Locked(s)) return;
        const glm::vec3 hip = legHip[s];
        const float reachNow = glm::length(own + shift - hip) / leg, ownNow = glm::length(own - hip) / leg;
        // The only foot down in a walk (the other in its swing; it counts as down once held kOtherSettled - the lock takes a
        // landing foot ~2-3 cm up): never lifted by the step's arc, which had both feet up a moment (a walk never has; the
        // owner's "skipping" walk, 2026-11-30 - walking on and looking about alike). Its leg may stretch kSingleSlack further
        // (the reach clamp takes it) while the other foot comes down, and the step goes then, both feet down; and walking on
        // steadily (kWalkOnSteady) a step at full stretch lets go flat, the clip's own toe-off lifting it as its lag eases out.
        // (Not while turning: let go flat, the foot can't plant again until its lag has eased out, and it skated.)
        IK::FootLockSettings reachSet = lockSet;
        constexpr float kOtherSettled = 0.15f;
        static const float kSingleSlack = MmTune("FootLock.SingleSlack", 0.03f);
        static const int kSingleFlat = (int)MmTune("FootLock.SingleFlat", 1.0f); // 0 never, 1 walking on steadily, 2 any walk
        const bool otherDown = m_Lock.Locked(1 - s) && m_Lock.LockedTime(1 - s) >= kOtherSettled;
        if (!otherDown && m_Mm.PlayingWalkGait()) {
            const bool steady = m_WalkingOn >= kWalkOnSteady;
            // (The slack once under way (kSlackAfter) and not walking on steadily - looking about as it walks: straight on, the
            // flat let-go does; and setting off it had the reach clamp drag a foot 1.2-2.8 cm on the straight, the stairs, the ramp.)
            constexpr float kSlackAfter = 1.0f; // s moving
            if (!steady && m_MovingFor >= kSlackAfter) reachSet.Reach = std::max(lockSet.Reach, std::min(ownNow + 0.01f, 1.0f)) + kSingleSlack;
            if (kSingleFlat == 2 || (kSingleFlat == 1 && steady)) reachSet.StepMax = 0.0f;
        }
        if (m_Lock.Overreach(s, reachSet, reachNow, ownNow, stepDt) && lockLog)
            std::printf("[FootLockLog] %7.3f %c let go: reach %.3f (own %.3f) lag %.1f cm, step lift %.1f cm, other %s, held %.2f s%s\n", clock,
                        s ? 'R' : 'L', reachNow, ownNow, glm::length(glm::vec2(lag.x, lag.z)) * 100.0f, m_Lock.StepLift(s) * 100.0f,
                        m_Lock.Locked(1 - s) ? "locked" : "free", m_Lock.LockedTime(s), clock < lockClock ? " (sub-step)" : "");
    };
    // A frame over 1/60 s: the lock and its reach test run in steps of at most 1/60 s, the inputs interpolated from last
    // frame's (IK::FootLockSubStep) - a held foot lets go within the frame, as the hips cross its reach, and starts its
    // release there, instead of at the frame's end with the reach clamp dragging it the whole frame's overshoot. The
    // ground's offset under each leg is last frame's until the last sub-step. Everything else - the ground rays, the eases,
    // the legs - runs once, on the last sub-step's offsets. (Not over a teleport: the lock starts over then.)
    float lockDt = dt;
    if (prevLock.Have && glm::length(glm::vec2(m_Feet.x - prevLock.Pose.Root.x, m_Feet.z - prevLock.Pose.Root.z)) < 1.0f) {
        bool wasHeld[2] = {m_Lock.Locked(0), m_Lock.Locked(1)}; // (the log: a sub-step's lock or let-go)
        lockDt = IK::FootLockSubStep(m_Lock, footSets, prevLock.Pose, lockPose, dt,
                                     [&](int s, const IK::FootLockPose& p, const glm::vec3& held, float h, int i, int) {
                                         const float clock = lockClock - dt + (float)(i + 1) * h;
                                         if (lockLog && wasHeld[s] != m_Lock.Locked(s))
                                             std::printf("[FootLockLog] %7.3f %c %s (sub-step), lag %.1f cm\n", clock, s ? 'R' : 'L',
                                                         wasHeld[s] ? "let go" : "lock", glm::length(glm::vec2(held.x, held.z)) * 100.0f);
                                         const glm::vec3 own = p.Local[s] / scale + glm::vec3(0.0f, prevLock.LegOffset[s] * m_FootWeight / scale, 0.0f);
                                         const glm::vec3 lag = held * m_FootWeight;
                                         reachTest(s, own, glm::inverse(p.Facing) * lag / scale, lag, h, clock);
                                         wasHeld[s] = m_Lock.Locked(s);
                                     });
    }
    for (int s = 0; s < 2; ++s) {
        const glm::vec3 footLocal = lockPose.Local[s];          // the clip's foot, in the body
        const glm::vec3 footWorld = m_Feet + yaw * footLocal;   // the animated foot
        animHeight[s] = footWorld.y - m_Feet.y;
        const bool ball = lockPose.HaveBall[s];
        const glm::vec3 ballLocal = lockPose.Ball[s];
        const float ballHeight = ball ? (m_Feet + yaw * ballLocal).y - m_Feet.y : 0.0f;
        const IK::FootLockSettings& footSet = footSets[s];
        const bool wasLocked = m_Lock.Locked(s);
        static glm::vec3 prevAnim[2];
        if (lockLog && MmTune("FootLock.Log", 0.0f) > 1.5f && wasLocked) { // (FootLock.Log=2: every held frame)
            const glm::vec2 v = glm::vec2(footWorld.x - prevAnim[s].x, footWorld.z - prevAnim[s].z) / std::max(dt, 1e-4f);
            const glm::vec3 fwd = yaw * glm::vec3(0.0f, 0.0f, 1.0f);
            std::printf("[FootLockFrame] %7.3f %c anim foot %+.2f fwd %+.2f side m/s, held %.2f s, capsule %.2f, clip root %.2f x rate %.2f = %.2f, h %.1f cm\n",
                        lockClock, s ? 'R' : 'L', glm::dot(v, glm::vec2(fwd.x, fwd.z)), glm::dot(v, glm::vec2(fwd.z, -fwd.x)), m_Lock.LockedTime(s),
                        m_Mm.CapsuleSpeed(), m_Mm.AnimSpeed(), m_Mm.PlayRate(), m_Mm.AnimSpeed() * m_Mm.PlayRate(), animHeight[s] * 100.0f);
        }
        prevAnim[s] = footWorld;
        const glm::vec3 held = m_Lock.Step(s, footSet, m_Feet, yaw, footLocal, animHeight[s], lockDt, ball ? &ballLocal : nullptr, ballHeight);
        if (lockLog && wasLocked != m_Lock.Locked(s))
            std::printf("[FootLockLog] %7.3f %c %s%s lag %.1f cm, anim h %.1f cm, other %s, capsule %.2f m/s, rate %.2f\n", lockClock, s ? 'R' : 'L',
                        wasLocked ? "let go: " : "lock", wasLocked ? (m_Lock.StepLift(s) > 0.0f ? "drift (step)" : "lift") : "",
                        glm::length(glm::vec2(held.x, held.z)) * 100.0f, animHeight[s] * 100.0f, m_Lock.Locked(1 - s) ? "locked" : "free",
                        m_Mm.CapsuleSpeed(), m_Mm.PlayRate());
        lockShift[s] = held * m_FootWeight;
        const glm::vec3 drawn = footWorld + held; // the ground is read under the foot as drawn
        float offset = 0.0f, ground = 0.0f; // the ground off the body's base, and off the capsule's
        glm::vec3 normal(0.0f, 1.0f, 0.0f);
        const float origin[3] = {drawn.x, drawn.y + cfg.FootRayUp, drawn.z};
        const float down[3] = {0.0f, -1.0f, 0.0f};
        QueryFilter filter;
        filter.HitTriggers = 0;
        RaycastHit hit;
        const bool rayHit = PhysicsWorld::RaycastSolid(origin, down, cfg.FootRayLength, filter, hit) && hit.Hit;
        if (rayHit) {
            offset = std::clamp(hit.Point[1] - m_Feet.y, -maxDrop, cfg.FootMaxRaise);
            ground = std::clamp(hit.Point[1] - capsuleY, -1.0f, 1.0f);
            normal = glm::normalize(glm::vec3(hit.Normal[0], hit.Normal[1], hit.Normal[2]));
            if (normal.y < 0.5f) normal = glm::vec3(0.0f, 1.0f, 0.0f); // a wall, not a floor
        }
        if (BodyDebug::Enabled()) {
            const glm::vec3 from(origin[0], origin[1], origin[2]);
            const glm::vec3 to = rayHit ? glm::vec3(hit.Point[0], hit.Point[1], hit.Point[2]) : from + glm::vec3(0.0f, -cfg.FootRayLength, 0.0f);
            BodyDebug::Line(from, to, rayHit ? glm::vec4(0.3f, 1.0f, 0.4f, 1.0f) : glm::vec4(1.0f, 0.3f, 0.3f, 1.0f)); // the ground ray
            if (rayHit) BodyDebug::Cross(to, 0.04f, glm::vec4(0.3f, 1.0f, 0.4f, 1.0f));
            BodyDebug::Cross(footWorld, 0.05f, m_Lock.Locked(s) ? glm::vec4(0.3f, 1.0f, 0.4f, 1.0f) : glm::vec4(1.0f, 0.4f, 0.3f, 1.0f)); // the animated foot: green planted
            if (m_Lock.Locked(s)) BodyDebug::Cross(m_Lock.Pinned(s), 0.03f, glm::vec4(0.3f, 0.9f, 1.0f, 1.0f));                         // where it is held
        }
        if (!m_HaveFoot) { m_FootOffset[s] = offset; m_FootNormal[s] = normal; m_FootGround[s] = ground; }
        m_FootOffset[s] += (offset - m_FootOffset[s]) * Follow(dt, cfg.FootOffsetEase);
        m_FootGround[s] += (ground - m_FootGround[s]) * Follow(dt, cfg.FootOffsetEase);
        m_FootNormal[s] = glm::normalize(m_FootNormal[s] + (normal - m_FootNormal[s]) * Follow(dt, cfg.FootNormalEase));
    }
    m_HaveFoot = true;
    {
        BodyDebug::Snapshot& d = BodyDebug::Info();
        d.FootWeight = m_FootWeight;
        for (int s = 0; s < 2; ++s) { d.FootOffset[s] = m_FootOffset[s]; d.FootPlanted[s] = m_Lock.Locked(s); d.FootLock[s] = m_Lock.Locked(s) ? 1.0f : 0.0f; }
    }

    // The hips over the lower foot: the body's height spring takes it (in Tick, next frame), so the whole body - and
    // the camera on it - drops smoothly. Each foot's ground is read off the capsule's, not the body's: off the body's,
    // it moved as the body (and the camera) moved toward it - a loop through the spring.
    m_HaveFootGround = true;
    const glm::quat yawInverse = glm::inverse(yaw);
    // How far each foot is lowered: to its ground, but never further than its leg reaches straight down over where it is
    // drawn (the lock's Reach of the leg, read off the driver). The body drops at most ~0.35 m under the capsule; a foot
    // over ground lower than that (the trailing foot down a stair, a swing over a ramp) stops where the leg ends - a hair
    // over the ground - instead of asking the reach clamp to drag it off its line. A foot let go and still catching up
    // with its clip (the lock's lag easing out, the clip's leg near straight) lifts that little more on its way; a held
    // foot is never lifted off its ground (Overreach lets it go instead), nor a free one off the clip's own.
    float legOffset[2] = {m_FootOffset[0], m_FootOffset[1]};
    for (int s = 0; s < 2; ++s) {
        const int thigh = drv.NodeIndex(Bone(kLegs[s][0])), calf = drv.NodeIndex(Bone(kLegs[s][1]));
        if (thigh < 0 || calf < 0) continue;
        const bool catchingUp = !m_Lock.Locked(s) && glm::dot(lockShift[s], lockShift[s]) > 1e-8f;
        if (legOffset[s] >= 0.0f && !catchingUp) continue;
        const glm::vec3 hip = IK::Position(globals[thigh]), knee = IK::Position(globals[calf]), foot = IK::Position(globals[footNode[s]]);
        const float reach = lockSet.Reach * (glm::length(knee - hip) + glm::length(foot - knee));
        const glm::vec3 drawn = foot + yawInverse * glm::vec3(lockShift[s].x, 0.0f, lockShift[s].z) / scale;
        const glm::vec2 across(drawn.x - hip.x, drawn.z - hip.z);
        const float down = std::sqrt(std::max(reach * reach - glm::dot(across, across), 0.0f)); // the leg's reach below the hip
        float lowest = (hip.y - down - foot.y) * scale;                                         // m the foot may go down
        if (!catchingUp) lowest = std::min(lowest, 0.0f);
        legOffset[s] = std::max(legOffset[s], lowest);
    }
    // The reach test (reachTest, above) on the goal the legs get below - the last sub-step's, on a long frame.
    for (int s = 0; s < 2; ++s) {
        const glm::vec3 own = IK::Position(globals[footNode[s]]) + glm::vec3(0.0f, legOffset[s] * m_FootWeight / scale, 0.0f); // the clip's foot on the ground
        reachTest(s, own, yawInverse * lockShift[s] / scale, lockShift[s], lockDt, lockClock);
    }
    m_LockPrev.Have = true;
    m_LockPrev.Pose = lockPose;
    for (int s = 0; s < 2; ++s) m_LockPrev.LegOffset[s] = legOffset[s];
    // The legs' solve on one piece; `solved[s]` says which legs it re-posed.
    auto solveLegs = [&](Model& m, bool (&solved)[2]) {
        solved[0] = solved[1] = false;
        thread_local IK::Pose pose;
        pose = m.AppliedLocalPose();
        if (pose.empty() || (int)pose.size() != m.NodeCount()) return;
        const int pelvis = m.NodeIndex(Bone(FPBody::kBonePelvis));
        if (pelvis < 0) return;
        parents.resize(pose.size());
        for (int i = 0; i < (int)pose.size(); ++i) parents[i] = m.NodeParent(i);
        IK::ComputeGlobals(pose, parents, globals);
        for (int s = 0; s < 2; ++s) {
            const int thigh = m.NodeIndex(Bone(kLegs[s][0])), calf = m.NodeIndex(Bone(kLegs[s][1])), foot = m.NodeIndex(Bone(kLegs[s][2]));
            if (thigh < 0 || calf < 0 || foot < 0) continue;
            const glm::vec3 hip = IK::Position(globals[thigh]);
            const float legLen = glm::length(IK::Position(globals[calf]) - hip) + glm::length(IK::Position(globals[foot]) - IK::Position(globals[calf]));
            // Never more than the leg has (IK::ClampReach): the frame a held foot lets go for reach, and any stair or slope
            // that asks for more, the foot gives a little toward the hip instead of the knee snapping straight.
            const glm::vec3 wanted = IK::Position(globals[foot]) + glm::vec3(0.0f, legOffset[s] * m_FootWeight / scale, 0.0f) +
                                     yawInverse * lockShift[s] / scale;
            const glm::vec3 target = IK::ClampReach(hip, wanted, legLen);
            // The foot lies on the ground while it is planted: its own rotation tilted to the normal.
            const float planted = 1.0f - std::clamp((animHeight[s] - 0.06f) / 0.09f, 0.0f, 1.0f);
            const glm::vec3 normal = yawInverse * m_FootNormal[s];
            const float angle = std::min(std::acos(std::clamp(normal.y, -1.0f, 1.0f)), glm::radians(cfg.FootTiltMax)) * planted * m_FootWeight;
            glm::quat footRot = IK::Rotation(globals[foot]);
            const glm::vec3 axis = glm::cross(glm::vec3(0.0f, 1.0f, 0.0f), normal);
            if (angle > 1e-4f && glm::dot(axis, axis) > 1e-8f) footRot = glm::angleAxis(angle, glm::normalize(axis)) * footRot;
            if (legLen > 1e-5f) BodyDebug::Info().LegReach[s] = glm::length(wanted - hip) / legLen; // asked, before the clamp
            BodyDebug::Info().ClampPull[s] = glm::length(wanted - target) * scale;                    // m the clamp moved the foot
            if (legLen > 1e-5f) BodyDebug::Info().ReachFree[s] = glm::length(wanted - yawInverse * lockShift[s] / scale - hip) / legLen;
            BodyDebug::Info().LockShift[s] = glm::length(glm::vec2(lockShift[s].x, lockShift[s].z));
            BodyDebug::Info().AnimHeight[s] = animHeight[s];
            // Flat ground and nothing pinned: leave the clip's own pose alone.
            if (glm::length(target - IK::Position(globals[foot])) < 5e-4f && angle < 1e-3f) continue;
            IK::SolveTwoBone(pose, parents, globals, thigh, calf, foot, target, &footRot, 1.0f);
            solved[s] = true;
        }
        m.ApplyLocalPose(pose);
    };
    // Solved once, on the driver, and its legs' bones copied to the other pieces: every piece carries the driver's pose
    // (they agree to ~0.08 degrees going in), so each re-solving it got the same legs again - and now they match it exactly.
    // Without a driver piece every piece solves its own.
    size_t driver = m_Models.size();
    for (size_t k = 0; k < m_Models.size() && k < m_Pieces.size(); ++k)
        if (m_Pieces[k] == m_Driver && m_Models[k]) driver = k;
    bool solved[2];
    if (driver == m_Models.size()) {
        for (const auto& mp : m_Models) solveLegs(*mp, solved);
        return;
    }
    const Model& src = *m_Models[driver];
    solveLegs(*m_Models[driver], solved);
    if (!solved[0] && !solved[1]) return; // the clip's own legs: nothing for the others either
    const IK::Pose& from = src.AppliedLocalPose();
    for (size_t k = 0; k < m_Models.size(); ++k) {
        if (k == driver || !m_Models[k]) continue;
        Model& m = *m_Models[k];
        thread_local IK::Pose pose;
        pose = m.AppliedLocalPose();
        if (pose.empty() || (int)pose.size() != m.NodeCount()) continue;
        bool changed = false;
        for (int s = 0; s < 2; ++s) {
            if (!solved[s]) continue;
            for (const char* b : kLegs[s])
                if (const int i = src.NodeIndex(Bone(b)), o = m.NodeIndex(Bone(b)); i >= 0 && o >= 0) {
                    pose[(size_t)o] = from[(size_t)i];
                    changed = true;
                }
        }
        if (changed) m.ApplyLocalPose(pose);
    }
}
