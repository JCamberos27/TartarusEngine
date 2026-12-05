#include "Npc/ScriptedNpcDriver.h"

#include "Animation/AnimClip.h"
#include "Animation/LocomotionGaits.h"
#include "PhysicsWorld.h"
#include "Player.h" // PlayerApproachVelocity
#include "PlayerAnimParams.h"

#include <algorithm>
#include <cmath>

namespace Npc {

namespace {
glm::vec3 Flat(const glm::vec3& v) { return glm::vec3(v.x, 0.0f, v.z); }
float FlatLength(const glm::vec3& v) { return std::hypot(v.x, v.z); }
glm::vec3 FlatDir(const glm::vec3& v) {
    const float l = FlatLength(v);
    return l > 1e-5f ? glm::vec3(v.x / l, 0.0f, v.z / l) : glm::vec3(0.0f);
}
// The heading of a horizontal direction, degrees in the camera's yaw convention (forward = (cos, 0, sin)).
float Heading(const glm::vec3& d) { return glm::degrees(std::atan2(d.z, d.x)); }
glm::vec3 Forward(float yawDeg) { return glm::vec3(std::cos(glm::radians(yawDeg)), 0.0f, std::sin(glm::radians(yawDeg))); }
} // namespace

const char* GaitName(Gait g) {
    switch (g) {
    case Gait::Walk: return "walk";
    case Gait::Jog: return "jog";
    case Gait::Run: return "run";
    default: return "still";
    }
}

bool ParseGait(const std::string& s, Gait& out) {
    if (s == "walk") out = Gait::Walk;
    else if (s == "jog") out = Gait::Jog;
    else if (s == "run") out = Gait::Run;
    else return false; // (no sprint: run is the top)
    return true;
}

// ---- the driver ------------------------------------------------------------------------------------------------------

void ScriptedNpcDriver::Begin(const Script& s, const MotionData& m, const std::vector<Act>& idleActs) {
    m_Script = s;
    m_Motion = m;
    m_IdleActs = idleActs;
    m_Rng = s.Seed ? s.Seed : 1u;
    m_IdlePicks.clear();
    m_Arrivals.clear();
    m_IdleAct = m_LastIdle = 0;
    m_IdleTimer = 1.0f + 2.0f * Rand01();
    m_TalkAct = m_BumpAct = 0;
    m_TalkLeft = m_BumpLeft = 0.0f;
    m_HaveFaceAt = false;
    m_HitPending = false;
    m_BlockedFor = m_HoldFor = m_DetourFor = 0.0f;
    m_SinceHold = 10.0f;
    m_DetourSide = 1.0f;
    m_Intent = Intent{};
    m_WaitTime = 0.0f;
    if (s.Route.empty()) {
        m_Phase = Phase::Waiting;
        m_Target = -1;
    } else {
        StartLeg(s.Start, 0, false);
    }
}

float ScriptedNpcDriver::Rand01() {
    // xorshift32: small, seeded per NPC, the same picks every run.
    m_Rng ^= m_Rng << 13;
    m_Rng ^= m_Rng >> 17;
    m_Rng ^= m_Rng << 5;
    return (float)(m_Rng & 0xFFFFFFu) / (float)0x1000000;
}

int ScriptedNpcDriver::PickIdle(const std::vector<Act>& acts, int last, std::uint32_t& rng) {
    if (acts.empty()) return 0;
    if (acts.size() == 1) return acts[0].Id;
    int lastIndex = -1;
    for (size_t i = 0; i < acts.size(); ++i)
        if (acts[i].Id == last) lastIndex = (int)i;
    rng ^= rng << 13;
    rng ^= rng >> 17;
    rng ^= rng << 5;
    const int choices = (int)acts.size() - (lastIndex >= 0 ? 1 : 0);
    int k = (int)(rng % (std::uint32_t)choices);
    if (lastIndex >= 0 && k >= lastIndex) ++k; // skip the one before
    return acts[(size_t)k].Id;
}

void ScriptedNpcDriver::StartLeg(const glm::vec3& from, int target, bool pivot) {
    m_Phase = Phase::Moving;
    m_Target = target;
    m_LegFrom = from;
    m_Pivoting = pivot;
    m_PivotTime = 0.0f;
    m_WaitTime = 0.0f;
    m_IdleAct = 0;
}

void ScriptedNpcDriver::SetTalk(int act, float seconds) {
    m_TalkAct = act;
    m_TalkLeft = act ? std::max(0.0f, seconds) : 0.0f;
}

void ScriptedNpcDriver::Hit(const glm::vec3& fromDir, float facingYaw) {
    m_HitPending = true;
    m_HitDirection = FlatLength(fromDir) > 1e-4f ? WrapDegrees(Heading(fromDir) - facingYaw) : 0.0f;
}

void ScriptedNpcDriver::Bump(int act, float seconds) {
    if (m_BumpLeft > 0.0f || !act) return;
    m_BumpAct = act;
    m_BumpLeft = seconds;
}

const Intent& ScriptedNpcDriver::Update(const Sense& s, float dt) {
    // A leg that ends where it starts would hand straight on to the next: a few hand-overs a frame at most.
    struct Depth {
        int& D;
        explicit Depth(int& d) : D(d) { ++D; }
        ~Depth() { --D; }
    } depth(m_Depth);
    const bool mayRestart = m_Depth < 4;
    Intent& in = m_Intent;
    in = Intent{};
    dt = std::max(0.0f, dt);
    m_TalkLeft = std::max(0.0f, m_TalkLeft - dt);
    m_BumpLeft = std::max(0.0f, m_BumpLeft - dt);
    const float speedNow = FlatLength(s.Velocity);
    const int n = (int)m_Script.Route.size();

    if (m_Phase == Phase::Moving && n > 0) {
        const Waypoint& wp = m_Script.Route[(size_t)m_Target];
        const glm::vec3 a = m_LegFrom, b = wp.At, pos = s.Feet;
        const glm::vec3 legDir = FlatDir(b - a);
        const float legLen = FlatLength(b - a);
        const float remaining = FlatLength(b - pos);
        const int gi = (int)wp.LegGait;
        const bool last = m_Target == n - 1;
        const bool stopHere = wp.Wait != 0.0f || (last && !m_Script.Loop);
        // Something in the way (another character): stand a moment, then try again.
        m_BlockedFor = s.Blocked && !s.InTransitionClip ? m_BlockedFor + dt : 0.0f;
        if (m_BlockedFor > 0.3f) {
            // Held up: stand a moment, then step round it (to the right of the line) for a while; held up again soon after,
            // step round straight away. Held up on the way round too (a crowd): stand again, then try the other side -
            // never walking on the spot into someone for more than the moment it takes to notice.
            if (m_DetourFor > 0.0f) {
                m_HoldFor = 1.2f;
                m_DetourFor = 0.0f;
                m_DetourSide = -m_DetourSide;
            } else if (m_SinceHold < 5.0f) {
                m_DetourFor = 2.5f;
            } else {
                m_HoldFor = 1.2f;
            }
            m_BlockedFor = 0.0f;
            m_SinceHold = 0.0f;
        }
        m_SinceHold += dt;
        m_DetourFor = std::max(0.0f, m_DetourFor - dt);
        if (m_HoldFor > 0.0f) {
            m_HoldFor -= dt;
            if (m_HoldFor <= 0.0f) m_DetourFor = 2.5f; // what held it up is likely still there
        } else if (stopHere && remaining <= m_Motion.StopDistance[gi] + speedNow * dt) {
            m_Phase = Phase::Stopping; // let go: the stop clip carries it the rest of the way
            m_StopTime = 0.0f;
        } else {
            bool pivot = false;
            float lead = 0.6f;
            int next = m_Target + 1 < n ? m_Target + 1 : 0;
            if (!stopHere) {
                const glm::vec3 nextDir = FlatDir(m_Script.Route[(size_t)next].At - b);
                const float corner = glm::degrees(std::acos(std::clamp(glm::dot(legDir, nextDir), -1.0f, 1.0f)));
                pivot = m_Motion.PivotLead[gi] > 0.0f && corner >= m_Motion.PivotMinAngle[gi];
                if (pivot) lead = m_Motion.PivotLead[gi];
                if (remaining <= lead && mayRestart) {
                    // Into the next leg: from the corner itself, so the line it holds is the route's.
                    StartLeg(b, next, pivot);
                    return Update(s, 0.0f);
                }
            }
            if (m_Pivoting) {
                // The leg's own heading while the pivot clip plays (its curve lands it on the line), then the line.
                m_PivotTime += dt;
                in.WishDir = legDir;
                if ((m_PivotTime > 0.25f && !s.InTransitionClip) || m_PivotTime > 3.0f) m_Pivoting = false;
            } else {
                // Pure pursuit: a point a little ahead on the leg's line.
                const float along = std::clamp(glm::dot(Flat(pos - a), legDir), 0.0f, legLen);
                const float look = std::clamp(speedNow * 0.6f, 0.8f, 2.0f);
                const glm::vec3 aim = along + look >= legLen ? b : a + legDir * (along + look);
                const glm::vec3 side = m_DetourFor > 0.0f ? glm::vec3(-legDir.z, 0.0f, legDir.x) * (0.9f * m_DetourSide) : glm::vec3(0.0f);
                in.WishDir = FlatDir(aim + side - pos);
                if (FlatLength(aim + side - pos) < 1e-3f) in.WishDir = legDir;
            }
            in.WishGait = wp.LegGait;
        }
    }

    if (m_Phase == Phase::Stopping && n > 0) {
        const Waypoint& wp = m_Script.Route[(size_t)m_Target];
        in.Arriving = true;
        in.ArriveAt = wp.At;
        m_StopTime += dt;
        if ((m_StopTime > 0.2f && !s.InTransitionClip && speedNow < 0.05f) || m_StopTime > 4.0f) {
            Arrival arr;
            arr.Waypoint = m_Target;
            arr.Error = FlatLength(wp.At - s.Feet);
            arr.LegGait = wp.LegGait;
            m_Arrivals.push_back(arr);
            m_Phase = Phase::Waiting;
            m_WaitTime = 0.0f;
            m_IdleAct = 0;
            m_IdleTimer = 1.0f + 2.0f * Rand01();
        }
    }

    if (m_Phase == Phase::Waiting || m_Phase == Phase::Done) {
        m_WaitTime += dt;
        const Waypoint* wp = (m_Target >= 0 && m_Target < n) ? &m_Script.Route[(size_t)m_Target] : nullptr;
        if (m_HaveFaceAt && FlatLength(m_FaceAt - s.Feet) > 0.2f) {
            in.Face = true;
            in.FaceYaw = Heading(FlatDir(m_FaceAt - s.Feet));
        } else if (wp && wp->Face) {
            in.Face = true;
            in.FaceYaw = wp->FaceYaw;
        } else if (!wp) {
            in.Face = true;
            in.FaceYaw = m_Script.StartYaw;
        }
        const bool settled = !in.Face || std::fabs(WrapDegrees(in.FaceYaw - s.FacingYaw)) < 15.0f;
        // Idle variety: a fidget now and then (its clip's length), a rest between, never the same one twice running.
        if (m_Script.IdleVariety && m_TalkLeft <= 0.0f && m_Script.TalkWith.empty() && !m_IdleActs.empty()) {
            m_IdleTimer -= dt;
            if (m_IdleAct != 0) {
                if (m_IdleTimer <= 0.0f) {
                    m_IdleAct = 0;
                    m_IdleTimer = 2.0f + 3.0f * Rand01();
                }
            } else if (m_IdleTimer <= 0.0f && settled && !s.InTransitionClip) {
                m_IdleAct = PickIdle(m_IdleActs, m_LastIdle, m_Rng);
                m_LastIdle = m_IdleAct;
                m_IdlePicks.push_back(m_IdleAct);
                for (const Act& act : m_IdleActs)
                    if (act.Id == m_IdleAct) m_IdleTimer = act.Length;
            }
        }
        // On to the next point once the wait is over (a fidget plays out first).
        if (m_Phase == Phase::Waiting && wp && wp->Wait > 0.0f && m_WaitTime >= wp->Wait && m_IdleAct == 0 && m_TalkLeft <= 0.0f) {
            const bool last = m_Target == n - 1;
            if (last && !m_Script.Loop) m_Phase = Phase::Done;
            else if (mayRestart) {
                StartLeg(s.Feet, last ? 0 : m_Target + 1, false);
                return Update(s, 0.0f);
            }
        }
        if (wp && wp->Wait == 0.0f && m_Phase == Phase::Waiting) m_Phase = Phase::Done; // a route's last stop, for good
    }

    // What it plays standing: a bump first, then a conversation's line, then a fidget.
    const bool standing = in.WishGait == Gait::Still;
    if (m_BumpLeft > 0.0f) in.Act = m_BumpAct;
    else if (standing && m_TalkLeft > 0.0f) in.Act = m_TalkAct;
    else if (standing && (m_Phase == Phase::Waiting || m_Phase == Phase::Done)) in.Act = m_IdleAct;
    if (in.Act != 0 && m_BumpLeft > 0.0f) {
        in.WishDir = glm::vec3(0.0f); // a bump holds the move till it has played
        in.WishGait = Gait::Still;
        in.Face = false;
    }
    return in;
}

Anim::AnimParams ScriptedNpcDriver::WriteParams(const MoverState& m, const Anim::LocomotionGaits* gaits) {
    Anim::AnimParams a;
    const glm::vec2 v(m.Velocity.x, m.Velocity.z);
    a.Speed = glm::length(v);
    a.Direction = a.Speed > 0.05f ? WrapDegrees(glm::degrees(std::atan2(v.y, v.x)) - m.FacingYaw) : 0.0f;
    a.Stance = m_Script.Stance;
    a.Posture = Anim::AnimPosture::Stand;
    a.FacingYaw = m.FacingYaw;
    if (m_Script.HasAimTarget) {
        const glm::vec3 to = m_Script.AimTarget - (m.Feet + glm::vec3(0.0f, 1.5f, 0.0f));
        a.AimYaw = WrapDegrees(Heading(to) - m.FacingYaw);
        a.AimPitch = glm::degrees(std::atan2(to.y, std::max(1e-3f, FlatLength(to))));
    }
    a.Grounded = m.Grounded;
    a.WishSpeed = m.WishSpeed;
    a.WishDirection = m.WishDirection;
    a.Strafe = m_Script.Stance == Anim::AnimStance::Aim;
    a.FacingError = m.FacingError;
    if (gaits) {
        a.GaitSpeed = gaits->GaitCoordinate(a.Speed, a.Direction, false);
        a.WishGait = gaits->GaitCoordinate(m.WishSpeed, a.Strafe ? m.WishDirection : 0.0f, false);
    }
    a.Act = m_Intent.Act;
    if (m_HitPending) {
        a.Raise(Anim::AnimEvent_Hit);
        a.HitDirection = m_HitDirection;
        m_HitPending = false;
    }
    return a;
}

// ---- the mover -------------------------------------------------------------------------------------------------------

void NpcMover::Place(const glm::vec3& feet, float yaw) {
    State = MoverState{};
    State.Feet = feet;
    State.FacingYaw = WrapDegrees(yaw);
    if (Capsule >= 0) PhysicsWorld::SetNpcFootPosition(Capsule, &feet.x);
}

void NpcMover::Step(const Intent& in, const ClipDrive& clip, const Anim::LocomotionGaits* gaits, const MotionData& motion, float dt) {
    MoverState& st = State;
    dt = std::max(0.0f, dt);
    const float wishLen = FlatLength(in.WishDir);
    const int gi = std::clamp((int)in.WishGait, 0, 3);
    float speed = 0.0f;
    if (wishLen > 1e-3f && gi > 0) speed = gaits ? gaits->SpeedAtCoordinate((float)gi, 0.0f, false) : motion.Speed[gi];
    const glm::vec3 wish = wishLen > 1e-3f ? in.WishDir / wishLen : glm::vec3(0.0f);
    st.WishSpeed = speed;
    st.WishDirection = speed > 0.0f ? WrapDegrees(Heading(wish) - st.FacingYaw) : 0.0f;

    glm::vec3 horizontal = PlayerApproachVelocity(Flat(st.Velocity), wish * speed, dt, GroundAccelTime, GroundDecelTime);
    if (clip.Active && st.Grounded) {
        horizontal = Flat(clip.Velocity);
        // A stop onto a point: its root motion stretched (within ArriveStretch) to end there, the sideways error closed
        // over the time it has left.
        if (in.Arriving && clip.Transition && clip.Clip) {
            const Anim::ClipMeta& m = clip.Clip->Meta();
            const glm::vec3 rd = m.RootDelta(clip.ClipTime, m.Length); // x right, y forward, from here to the clip's end
            const glm::vec3 fwd = Forward(st.FacingYaw), right(-fwd.z, 0.0f, fwd.x);
            const glm::vec3 toGo = Flat(in.ArriveAt - st.Feet);
            const float along = glm::dot(toGo, fwd), side = glm::dot(toGo, right);
            const float scale = rd.y > 0.05f ? std::clamp(along / rd.y, 1.0f - ArriveStretch, 1.0f + ArriveStretch) : 1.0f;
            const float left = std::max(0.15f, m.Length - clip.ClipTime);
            const float lateral = std::clamp((side - rd.x) / left, -0.3f, 0.3f);
            horizontal = fwd * (glm::dot(horizontal, fwd) * scale) + right * (glm::dot(horizontal, right) + lateral);
        }
    }
    st.Velocity.x = horizontal.x;
    st.Velocity.z = horizontal.z;
    const float asked = FlatLength(horizontal);
    const glm::vec3 feetBefore = st.Feet;

    if (Capsule >= 0 && PhysicsWorld::IsActive()) {
        st.Velocity.y += Gravity * dt;
        const glm::vec3 d = st.Velocity * dt;
        PhysicsWorld::MoveNpcCharacter(Capsule, &d.x, dt, st.Grounded && st.Velocity.y <= 0.0f);
        float v[3];
        bool grounded = false;
        if (PhysicsWorld::NpcMoverResult(Capsule, v, &grounded)) {
            st.Velocity.x = v[0];
            st.Velocity.z = v[2];
        }
        // Off the ground for a moment (the frame it's put down, a step's edge) isn't a fall: NPCs never jump, and the graph
        // would play a landing for it.
        st.AirTime = grounded ? 0.0f : st.AirTime + dt;
        st.Grounded = grounded || st.AirTime < AirGrace;
        if (grounded && st.Velocity.y < 0.0f) st.Velocity.y = 0.0f;
        float feet[3], r = 0.0f, hh = 0.0f;
        if (PhysicsWorld::GetNpcCapsule(Capsule, feet, &r, &hh)) st.Feet = glm::vec3(feet[0], feet[1], feet[2]);
    } else {
        st.Feet += horizontal * dt;
        st.Velocity.y = 0.0f;
        st.Grounded = true;
    }
    // Held up: well under the speed asked for (another character, a wall in the way). Against the gait's speed, not this
    // frame's eased one: that eases from the speed the wall left it, so a body held still would ask for almost nothing.
    const float wanted = clip.Active && st.Grounded ? asked : speed;
    // By how far the capsule went (the mover's velocity keeps what slides along a contact, even when that goes nowhere).
    const float achieved = dt > 1e-5f ? FlatLength(st.Feet - feetBefore) / dt : FlatLength(st.Velocity);
    st.Blocked = wanted > 0.3f && achieved < 0.5f * wanted;

    // The facing: an authored clip turns it; moving, it turns toward the move; standing, toward what it faces (past 50
    // degrees the graph turns in place by root motion, under that a slow turn on the spot).
    if (clip.Active && st.Grounded) {
        st.FacingYaw = WrapDegrees(st.FacingYaw + clip.YawRate * dt);
    } else if (speed > 0.0f) {
        st.FacingYaw = StepFacingYaw(st.FacingYaw, Heading(wish), dt, FacingTurnTime, FacingTurnRate);
    } else if (in.Face) {
        const float err = WrapDegrees(in.FaceYaw - st.FacingYaw);
        if (std::fabs(err) <= 50.0f && std::fabs(err) > 2.0f) st.FacingYaw = StepFacingYaw(st.FacingYaw, in.FaceYaw, dt, 0.25f, StandTurnRate);
    }
    st.FacingError = (in.Face && speed <= 0.0f) ? WrapDegrees(in.FaceYaw - st.FacingYaw) : 0.0f;
}

} // namespace Npc
