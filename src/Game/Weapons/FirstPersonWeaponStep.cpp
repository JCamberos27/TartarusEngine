// FirstPersonWeapon: the step (gameplay, recoil, sway, the aim point) and the first-person pose and placement.

#include "FirstPersonWeapon.h"
#include "FirstPersonWeaponInternal.h"

#include "Renderer/Resources/AssetLibrary.h"
#include "Components.h"
#include "Core/Env.h"
#include "Core/Paths.h"
#include "Log.h"
#include "PhysicsTypes.h"
#include "PhysicsWorld.h"
#include "Renderer/Model.h"
#include "Animation/AnimIK.h"
#include "World.h"
#include "RotationMath.h"

#include <glm/gtc/matrix_transform.hpp>

#include <chrono>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtx/quaternion.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>

using namespace FpwDetail;

void FirstPersonWeapon::Step(World& world, const Frame& f) {
    m_Stepped = false;
    if (!m_Spawned) return;
    if (world.SceneLoads != m_SceneLoads) { // the world was reloaded under us: the entities are gone
        Despawn(world);
        return;
    }
    const float dt = std::max(f.dt, 0.0f);
    for (WeaponShot& s : m_Shots) s.Age += dt;
    m_Shots.erase(std::remove_if(m_Shots.begin(), m_Shots.end(), [](const WeaponShot& s) { return s.Age > kShotLineSeconds; }),
                  m_Shots.end());

    // Gameplay.
    WeaponInput input = f.Input;
    if (m_ScriptFire) {
        input.FirePressed = input.FireHeld = true;
        m_ScriptFire = false;
    }
    input.FireHeld |= ScriptInput.FireHeld;
    input.FirePressed |= ScriptInput.FirePressed;
    input.ReloadPressed |= ScriptInput.ReloadPressed;
    input.ReloadHeld |= ScriptInput.ReloadHeld;
    input.MeleePressed |= ScriptInput.MeleePressed;
    input.HolsterPressed |= ScriptInput.HolsterPressed;
    input.InspectPressed |= ScriptInput.InspectPressed;
    input.ModePressed |= ScriptInput.ModePressed;
    input.AimHeld |= ScriptInput.AimHeld;
    ScriptInput = WeaponInput{};
    // The trigger held back while the body's gun comes onto the aim point (third person, Frame::HoldFire): the press
    // waits, at most kFireHoldSeconds, and goes as the hold ends (a tap let go meanwhile still fires its round). A pull
    // let go is never held again until the trigger is released, so a burst isn't cut by the gun drifting off.
    // (TARTARUS_ANIM_TUNE firehold=0: no hold, for a before capture.)
    static const bool noHold = Env::Str(Env::Var::AnimTune).find("firehold=0") != std::string::npos;
    const bool pulling = input.FirePressed || input.FireHeld;
    m_FireWanted = pulling || m_FirePending;
    if (!m_FireWanted) {
        m_FireHoldDone = false;
        m_FireHeldBack = 0.0f;
    } else if (!m_FireHoldDone) {
        if (f.HoldFire && !noHold && m_FireHeldBack < kFireHoldSeconds) {
            m_FireHeldBack += dt;
            if (input.FirePressed) m_FirePending = true;
            input.FirePressed = input.FireHeld = false;
        } else {
            m_FireHoldDone = true;
            if (m_FirePending) input.FirePressed = input.FireHeld = true;
            m_FirePending = false;
        }
    }
    m_Controller.Update(dt, input);
    for (const WeaponEventRecord& e : m_Controller.Events()) LogEvent(e);
    StepMechanics(input, dt);
    const WeaponFirstPersonView& v = m_Def.FirstPerson;
    m_WantAim = f.Input.AimHeld && m_Controller.AimAllowed() && f.FirstPersonView && !f.LeavingFirstPerson;
    const float rate = v.AimBlendTime > 0.0f ? dt / v.AimBlendTime : 1.0f;
    m_Aim = std::clamp(m_Aim + (m_WantAim ? rate : -rate), 0.0f, 1.0f);
    // The sights' zoom: a critically damped spring; a re-press mid-way turns round smoothly instead of restarting.
    WeaponZoomSpring(m_Zoom, m_ZoomRate, m_WantAim ? 1.0f : 0.0f, v.AimZoomTime, dt);
    if (m_Controller.ShotsThisStep() > 0) m_Kick += v.RecoilKickDegrees * (float)m_Controller.ShotsThisStep();
    m_SinceShot = m_Controller.ShotsThisStep() > 0 ? 0.0f : m_SinceShot + dt;
    // Put away: its recoil, kick and shake end here. A gun in the holster isn't stepped, so anything left running froze
    // and played out on its next draw (a burst's climb drifting the view down as it came up).
    if (m_Controller.Holstered() && !m_PutAway) {
        m_Recoil = RecoilAnimation{};
        m_SemiRelease = -1.0f;
        m_ViewKick = glm::vec2(0.0f);
        m_Kick = 0.0f;
        m_Shake.Reset();
        m_ShakePose = CameraEffectPose{};
    }
    m_PutAway = m_Controller.Holstered();
    // Whose kick the round is (the old rule): with a recoil file the solver's alone, the arms staying in their idle, walk
    // or sights; with HipFireClip a hip round is the Fire clip's instead.
    if (m_Controller.ShotsThisStep() > 0) m_FireArms = WeaponFireClipShown(m_Def, m_HasRecoil, m_WantAim);
    m_Kick *= std::exp(-12.0f * dt);
    // The recoil: each round plays a kick (the gun model, about the gun) and climbs the view; held auto loops, and the
    // trigger's release (a semi round: once its climb has peaked, SemiClimbHold) lets it settle. The player's pull-down counts against the climb.
    if (m_HasRecoil) {
        const bool aiming = m_WantAim;
        const bool automatic = m_Controller.Mode() == WeaponFireMode::Auto;
        m_Recoil.UpdateDeltaInput(glm::vec2(f.LookDelta.y, f.LookDelta.x)); // the solver's order: horizontal, vertical
        for (int i = 0; i < m_Controller.ShotsThisStep() && !m_FireArms; ++i) {
            m_Recoil.Play(m_RecoilData, aiming, m_Def.Fire.Rpm, automatic ? RecoilFireMode::Auto : RecoilFireMode::Semi, m_Rng,
                          -1.0, dt);
            m_SemiRelease = automatic ? -1.0f : SemiClimbHold(m_Def);
        }
        if (m_SemiRelease >= 0.0f) {
            m_SemiRelease -= dt;
            if (m_SemiRelease <= 0.0f) {
                m_Recoil.Stop();
                m_SemiRelease = -1.0f;
            }
        } else if (!input.FireHeld || m_SinceShot > m_Def.Fire.CycleSeconds() * 1.5f + 0.02f) {
            // Held auto loops only while rounds come out: the trigger let go, or none for a cycle and a half (the mag
            // empty, the gun cut off by a reload, a sprint or a switch) and it settles. Held on empty it used to go on
            // kicking and climbing the view with nothing firing. Not by the mode: switched to semi mid-burst, it stops too.
            m_Recoil.Stop();
        }
        m_Recoil.Update(m_RecoilData, aiming, std::min(dt, 0.1f), m_Rng); // a hitch must not fling the springs
        m_ViewKick += glm::vec2(m_Recoil.RecoilDelta.y, m_Recoil.RecoilDelta.x);
    }
    // The sway and breathing: the look and the movement keys, calmer with the sights up (a hitch must not fling the springs).
    if (m_HasSway) m_Sway.Update(m_SwayData, f.MoveInput, f.LookDelta, m_Aim, f.Sprinting, std::min(dt, 0.1f));
    // The camera shake: one per round, summed while they last.
    if (m_HasShake) {
        for (int i = 0; i < m_Controller.ShotsThisStep(); ++i)
            m_Shake.Trigger(m_ShakeData, m_WantAim, f.FirstPersonView ? 1.0f : ThirdPersonShakeScale);
        m_ShakePose = m_Shake.Update(dt);
    }

    // The crosshair's point: the camera's ray, to the range's end when it meets nothing. It starts level with the
    // player's eye: in third person the camera is behind them, and a tree between the camera and the player (backing
    // into it) is not something they aim at - the body turned round to aim at it.
    const float range = f.Range > 0.0f ? f.Range : m_Def.Fire.Range;
    const glm::vec3 look = -glm::normalize(glm::vec3(f.CameraWorld[2]));
    const glm::vec3 eye = glm::vec3(f.CameraWorld[3]) +
                          look * std::max(0.0f, glm::dot(glm::vec3(f.EyeWorld[3]) - glm::vec3(f.CameraWorld[3]), look));
    m_AimFrom = eye;
    m_AimDir = look;
    m_AimPoint = eye + look * range;
    QueryFilter filter;
    filter.HitTriggers = 0;
    RaycastHit hit;
    if (PhysicsWorld::IsActive() && PhysicsWorld::RaycastFiltered(&eye.x, &look.x, range, filter, hit) && hit.Hit)
        m_AimPoint = glm::vec3(hit.Point[0], hit.Point[1], hit.Point[2]);
    m_Stepped = true;
}

void FirstPersonWeapon::PresentPose(World& world, const Frame& f) {
    if (!m_Spawned || !m_Stepped) return;
    m_Stepped = false;
    m_PosedThisFrame = true;
    const float dt = std::max(f.dt, 0.0f);
    const WeaponActionTimeline& tl = m_Controller.Timeline();
    StringId action = tl.Playing() ? StringId{tl.Action()->Id} : StringId{};
    float time = tl.Time();
    float aim = m_Aim;
    if (m_Holding) {
        action = m_HoldAction;
        time = m_HoldTime;
        aim = m_HoldAim;
        m_Aim = aim;
    }
    // The arms follow the legs only while nothing else has them: no action, sights down, the gun out. A held pose
    // (tests, shots) shows no movement.
    if (m_Holding) {
        m_Move.Weight = 0.0f;
    } else {
        // Firing has them too, with a recoil file as with the fire clip: a round in the last 0.3 s (else a jog fired
        // full auto from the lowered sprint carry, the flash from that muzzle).
        const bool armsFree = (action.Empty() || (action == kFire && !m_FireArms)) && m_SinceShot > 0.3f;
        const bool free = armsFree && !m_WantAim && !(aim > 0.0f) && !m_Controller.Holstered();
        m_Move.Step(f.Move, free, dt, f.StridePhase, f.StrideRate);
        PoseMovement();
        // Moving in the sights (any pace: the faster gaits too, the sights slow nothing): the walk clip in step with the
        // legs (as the movement layer), or without a stride on its own clock, at its pace at a walk (kWalkPace) and up to
        // half again faster; in over the movement's blend time, out the same.
        constexpr float kWalkPace = 1.8f; // m/s: Player::MoveSpeed, the pace the walk clips were made at
        const bool adsWalk = aim > 0.0f && f.Move != Movement::None && !m_WalkMean.empty();
        const float step = m_Move.BlendTime > 0.0f ? dt / m_Move.BlendTime : 1.0f;
        const bool adsWalkWasOff = m_AdsWalk <= 0.0f;
        m_AdsWalk = adsWalk ? std::min(1.0f, m_AdsWalk + step) : std::max(0.0f, m_AdsWalk - step);
        if (const float len = m_Move.Length[(int)MovementLayer::Clip::Walk]; m_AdsWalk > 0.0f && len > 0.0f) {
            if (m_Move.StrideLock && f.StridePhase >= 0.0f && f.StrideRate > 0.0f)
                m_AdsWalkTime = WeaponStrideLockedTime(m_AdsWalkTime, len, m_Move.Dip[(int)MovementLayer::Clip::Walk],
                                                 f.StridePhase - m_Move.PhaseOffset, f.StrideRate, dt, adsWalkWasOff);
            else
                m_AdsWalkTime = std::fmod(m_AdsWalkTime + dt * std::clamp(f.GroundSpeed / kWalkPace, 0.6f, 1.5f), len);
        }
    }
    if (m_Holding) m_AdsWalk = 0.0f;
    PoseRig(action, time, aim, m_Holding ? 0.0f : dt);
    const bool holstered = m_Controller.Holstered() && action.Empty();
    // One body: the hip hold hangs from the body's eyes, so the arms stay in its hands when the camera can't be there;
    // reached from the camera by a spring, so a camera pulled in for a frame or two doesn't jump the gun on screen.
    const glm::mat4& view = f.FirstPersonView ? f.CameraWorld : f.EyeWorld;
    glm::mat4 hipFrom = view;
    if (BodyWearsArms && !(OldFraming && m_Def.FirstPerson.HasHipFraming)) { // the old hold hangs from the camera itself
        hipFrom = HeldUp(f.EyeWorld);
        const glm::vec3 cam(view[3]), lead = glm::vec3(f.EyeWorld[3]) - cam;
        if (!m_HaveEyeLead || EyeLeadFrequency <= 0.0f) {
            m_EyeLead = lead;
            m_EyeLeadVel = glm::vec3(0.0f);
            m_HaveEyeLead = true;
        } else if (dt > 0.0f) {
            // Critically damped, exact for the step: x(t) = (x0 + (v0 + w x0) t) e^-wt toward the target.
            const float w = EyeLeadFrequency, e = std::exp(-w * dt);
            const glm::vec3 x0 = m_EyeLead - lead, j = m_EyeLeadVel + w * x0;
            m_EyeLead = lead + (x0 + j * dt) * e;
            m_EyeLeadVel = (m_EyeLeadVel - w * j * dt) * e;
        }
        hipFrom[3] = glm::vec4(cam + m_EyeLead, 1.0f);
    }
    // The hand-over (one body; see HandoverWeight). Shown again after being away it starts over from 0: from the body's
    // hands when the view brings it in with the gun already out, from where the clip has it on a draw.
    const bool inHands = f.FirstPersonView && !holstered;
    if (inHands && !m_Visible) {
        m_HandoverFromBody = m_HaveHandover && f.BodyGunWorld && action != kDraw;
        m_HandoverDraw = action == kDraw;
        // (A view switch turned back mid-way: on from where it had eased out to, as the body's arms do; a draw starts over.)
        if (action == kDraw) m_Handover = 0.0f;
    }
    if (!m_HaveHandover) {
        if (action != kDraw) m_Handover = inHands ? 1.0f : 0.0f;
        m_HaveHandover = true;
    } else if (f.ViewCut && action != kDraw) {
        // A cut (the blink): the gun lands where this view has it while the eyes are shut, not flown there from the body's
        // hands after they open (the hand-over eases a dolly through the head).
        m_Handover = inHands ? 1.0f : 0.0f;
    } else if (dt > 0.0f) {
        m_Handover = inHands ? std::min(1.0f, m_Handover + dt / HandoverInSeconds()) : std::max(0.0f, m_Handover - dt / kHandoverOutSeconds);
    }
    if (!inHands || m_Handover >= 1.0f) m_HandoverFromBody = false;
    PlaceEntities(world, RigWorld(view, aim, hipFrom), inHands, m_HandoverFromBody ? f.BodyGunWorld : nullptr, HandoverWeight());
}
