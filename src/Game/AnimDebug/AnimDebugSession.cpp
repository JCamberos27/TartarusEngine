#include "AnimDebugSession.h"
#include "AnimMoment.h"

#include "BodyDebugDraw.h"
#include "FirstPersonBodyContract.h" // FPBody::kBoneFoot / kBoneBall
#include "FirstPersonBody.h"
#include "FirstPersonPresentation.h"
#include "GameModuleAPI.h" // QueryFilter, RaycastHit
#include "MotionMatching/MotionDatabase.h"
#include "PhysicsWorld.h"
#include "Player.h"
#include "World.h"

#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <new>
#include <type_traits>

namespace AnimDebug {

const char* CamModeName(CamMode m) {
    switch (m) {
    case CamMode::Chase: return "Third person - chase";
    case CamMode::Feet: return "Third person - feet";
    default: return "First person";
    }
}

// --- The third-person camera ----------------------------------------------------------------------------------------------

namespace {
glm::vec3 Heading(float yawDeg) { return glm::vec3(std::sin(glm::radians(yawDeg)), 0.0f, std::cos(glm::radians(yawDeg))); }
float WrapDeg(float d) { return std::remainder(d, 360.0f); }
} // namespace

void ThirdPersonCam::Placement(CamMode mode, const glm::vec3& feet, float yawDeg, glm::vec3& eye, glm::vec3& target) {
    const glm::vec3 fwd = Heading(yawDeg), up(0.0f, 1.0f, 0.0f), right = glm::cross(fwd, up);
    if (mode == CamMode::Feet) {
        // Low, front and to the side: both feet and the ground between them, the steps read left against right.
        eye = feet + fwd * 1.2f + right * 1.15f + up * 0.45f;
        target = feet + fwd * 0.15f - up * 0.15f; // (below the feet: they sit in the frame's upper half, clear of the graphs)
    } else {
        // Behind and above, looking down past the hips: the whole body sits in the top of the frame, clear of the overlay's
        // graphs along the bottom.
        eye = feet - fwd * 2.8f + up * 1.7f;
        target = feet + up * 0.3f;
    }
}

float ThirdPersonCam::Clearance(const glm::vec3& eye, const glm::vec3& feet) {
    const float h = std::clamp(eye.y - feet.y, 0.0f, kBodyTop);
    return glm::length(eye - (feet + glm::vec3(0.0f, h, 0.0f))); // to the nearest point of the body's axis
}

glm::vec3 ThirdPersonCam::Resolve(const glm::vec3& eye, const glm::vec3& target, const glm::vec3& feet, float wallDistance) {
    glm::vec3 out = eye;
    const glm::vec3 d = eye - target;
    const float len = glm::length(d);
    if (wallDistance >= 0.0f && len > 1e-4f && wallDistance < len) out = target + d / len * std::max(wallDistance - 0.15f, 0.0f);
    if (Clearance(out, feet) >= kClearance) return out;
    // Too close to the body to look past it: over it, a little behind, looking down.
    glm::vec3 back(d.x, 0.0f, d.z);
    back = glm::length(back) > 1e-4f ? glm::normalize(back) : glm::vec3(0.0f, 0.0f, -1.0f);
    return feet + glm::vec3(0.0f, kBodyTop + kClearance, 0.0f) + back * 0.35f;
}

void ThirdPersonCam::Orbit(float yawDeg, float pitchDeg) {
    m_OrbitYaw = WrapDeg(m_OrbitYaw + yawDeg);
    m_OrbitPitch = std::clamp(m_OrbitPitch + pitchDeg, -kMaxOrbitPitch, kMaxOrbitPitch);
}

void ThirdPersonCam::Update(CamMode mode, const glm::vec3& feet, float yawDeg, float dt, const Camera& player, bool collide, bool snap) {
    if (!m_Have || mode != m_Mode || snap) {
        m_Yaw = yawDeg;
        m_Feet = feet;
        m_Have = true;
        m_Mode = mode;
    } else if (dt > 0.0f) {
        // A turn swings the camera round over ~0.25 s; the feet are followed closely (a step's sway is not the camera's).
        m_Yaw = WrapDeg(m_Yaw + WrapDeg(yawDeg - m_Yaw) * (1.0f - std::exp(-dt / 0.25f)));
        m_Feet += (feet - m_Feet) * (1.0f - std::exp(-dt / 0.06f));
    }
    glm::vec3 eye, target;
    Placement(mode, m_Feet, m_Yaw + m_OrbitYaw, eye, target);
    if (m_OrbitPitch != 0.0f) { // up or down round the target, keeping the distance (from just over the ground to steeply above)
        const glm::vec3 d = eye - target;
        const float len = glm::length(d), flat = glm::length(glm::vec2(d.x, d.z));
        if (len > 1e-4f && flat > 1e-4f) {
            const float el = std::clamp(std::atan2(d.y, flat) + glm::radians(m_OrbitPitch), glm::radians(-5.0f), glm::radians(80.0f));
            const glm::vec2 h = glm::vec2(d.x, d.z) / flat;
            eye = target + glm::vec3(h.x * std::cos(el), std::sin(el), h.y * std::cos(el)) * len;
        }
    }
    // The wall cast (and the pull-in along it) from over the ground under the target: the feet camera looks at a point
    // below the floor, and a cast from there would hit the floor at once.
    const glm::vec3 pivot(target.x, std::max(target.y, m_Feet.y + 0.3f), target.z);
    float wall = -1.0f;
    if (collide) {
        const glm::vec3 d = eye - pivot;
        const float len = glm::length(d);
        if (len > 1e-4f) {
            const glm::vec3 dir = d / len;
            QueryFilter f;
            f.HitTriggers = 0;
            RaycastHit hit;
            if (PhysicsWorld::SphereCastSolid(&pivot.x, &dir.x, 0.12f, len, f, hit) && hit.Hit) wall = hit.Distance;
        }
    }
    eye = Resolve(eye, pivot, feet, wall);
    m_Cam = player;
    m_Cam.Position = eye;
    const glm::vec3 look = glm::normalize(target - eye);
    m_Cam.Yaw = glm::degrees(std::atan2(look.z, look.x));
    m_Cam.Pitch = glm::degrees(std::asin(std::clamp(look.y, -1.0f, 1.0f)));
    m_Cam.Roll = 0.0f;
    m_Cam.Fov = kFov;
    m_Cam.Orthographic = false;
    m_Cam.NearPlane = std::max(player.NearPlane, 0.05f);
}

// --- The session ----------------------------------------------------------------------------------------------------------

Session& Session::Get() {
    static Session s;
    return s;
}

void Session::SetOverlay(bool on) { m_Overlay = on; }

void Session::SetCamMode(CamMode m) {
    if (m != m_Cam) m_Tp.Reset();
    m_Cam = m;
}

void Session::BeginPlay() {
    if (m_Rec.Capacity() == 0) m_Rec.Reserve(Recorder::kDefaultCapacity);
    if (m_Poses.Capacity() != m_Rec.Capacity()) m_Poses.Reserve(m_Rec.Capacity());
    if (m_Locks.size() != m_Rec.Capacity()) m_Locks.assign(m_Rec.Capacity(), IK::FootLock{});
    m_Rec.Clear();
    m_Poses.Clear();
    m_Live.Clear();
    m_PlayRing.Clear();
    m_Played = PlaybackStats{};
    m_PlayPose = nullptr;
    m_PlayFrame = m_PlayedFrame = nullptr;
    m_Paused = m_Dragging = m_Orbiting = false;
    m_Back = 0;
    m_Shown = kLive;
    m_Time = 0.0f;
    m_Contact[0].Reset();
    m_Contact[1].Reset();
    m_PrevSearchesBy.fill(0);
    m_PrevSearches = -1;
    m_Jank.Reset();
    m_JankSeen = 0;
    m_Slide.Reset();
    m_HaveBody = false;
    m_Tp.Reset();
    m_Db = nullptr;
}

void Session::EndPlay() {
    m_HaveBody = false;
    m_Paused = m_Dragging = m_Orbiting = false;
    m_Back = 0;
    m_Shown = kLive; // (Stop puts the scene back)
    m_Poses.Clear(); // (lets go of the body's models)
    m_Live.Clear();
    m_PlayRing.Clear();
    m_PlayPose = nullptr;
    m_PlayFrame = m_PlayedFrame = nullptr;
    m_Db = nullptr; // the shared database may go with Play
}

std::string Session::ClipName(int clip) const {
    if (!m_Db || clip < 0 || (std::size_t)clip >= m_Db->Stream().Clips().size()) return {};
    return m_Db->Clip(clip).Name;
}

void Session::Capture(const World& world, const FirstPersonBody& body, const FirstPersonPresentation& presentation,
                      const Player& player, float gameDt) {
    if (!m_Timings) { CaptureFrame(world, body, presentation, player, gameDt); return; }
    const auto t0 = std::chrono::steady_clock::now();
    const float last = m_Rec.Empty() ? -1.0f : m_Rec.Latest().Time;
    CaptureFrame(world, body, presentation, player, gameDt);
    if (m_Rec.Empty() || m_Rec.Latest().Time == last) return; // nothing recorded this frame
    const double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
    m_CaptureUs += us;
    m_CaptureMaxUs = std::max(m_CaptureMaxUs, us);
    if (++m_CaptureN < kTimingFrames) return;
    const std::size_t newest = m_Poses.Size() ? m_Poses.Size() - 1 : 0;
    std::printf("[AnimDebug] %d frames: capture mean %.1f us, worst %.1f us; draw mean %.1f us, worst %.1f us (%d draws); ring %zu frames, %zu KB; "
                "poses %zu KB (%zu entities, %zu nodes a frame, %zu refits) push %.1f us\n",
                m_CaptureN, m_CaptureUs / m_CaptureN, m_CaptureMaxUs, m_DrawN ? m_DrawUs / m_DrawN : 0.0, m_DrawMaxUs, m_DrawN,
                m_Rec.Capacity(), m_Rec.Capacity() * sizeof(Frame) / 1024, m_Poses.Bytes() / 1024, m_Poses.Entities(newest),
                m_Poses.PoseNodes(newest), m_Poses.Refits(), m_PushUs / m_CaptureN);
    m_PushUs = 0.0;
    std::fflush(stdout);
    m_CaptureUs = m_CaptureMaxUs = m_DrawUs = m_DrawMaxUs = 0.0;
    m_CaptureN = m_DrawN = 0;
}

bool Session::DbShape(std::uint32_t& frames, std::uint32_t& clips) const {
    frames = clips = 0;
    if (!m_Db) return false;
    frames = m_Db->FrameCount();
    clips = (std::uint32_t)m_Db->Stream().Clips().size();
    return true;
}

bool Session::SaveMoment(const std::string& scene, const std::string& build, std::string& path, std::string& error) const {
    path.clear();
    if (m_Rec.Empty()) {
        error = "nothing recorded (F10 on, or Always Record)";
        return false;
    }
    const std::time_t now = std::time(nullptr);
    const std::string at = (std::filesystem::u8path(MomentsDir()) / MomentFileName(now)).u8string();
    std::size_t first = 0;
    Moment m = MomentOf(m_Rec, scene, build, now, &first);
    DbShape(m.DbFrames, m.DbClips);
    // The body as drawn, where the overlay was on (the replay plays these back).
    m.Poses.resize(m.Frames.size());
    for (std::size_t i = first; i < m_Rec.Size(); ++i) m_Poses.Save(i, m.Poses[i - first]);
    if (!m.HasPoses()) m.Poses.clear();
    if (m_Locks.size() == m_Rec.Capacity()) { // the foot lock the first frame left (the replay starts from it)
        static_assert(std::is_trivially_copyable_v<IK::FootLock>, "the foot lock is saved as its bytes");
        // Its bytes go in the file: any change to IK::FootLock must bump AnimDebug::kMomentVersion (a same-size reorder too).
        static_assert(sizeof(IK::FootLock) == 352, "IK::FootLock changed: bump AnimDebug::kMomentVersion, then this size");
        const IK::FootLock& lock = LockAt(first);
        m.BodyLock.assign(reinterpret_cast<const unsigned char*>(&lock), reinterpret_cast<const unsigned char*>(&lock) + sizeof lock);
    }
    if (!AnimDebug::SaveMoment(at, m, &error)) return false;
    path = at;
    return true;
}

void Session::Draw(ImVec2 min, ImVec2 max) const {
    if (!m_Timings) { DrawOverlay(min, max); return; }
    const auto t0 = std::chrono::steady_clock::now();
    DrawOverlay(min, max);
    if (!m_Overlay) return;
    const double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
    m_DrawUs += us;
    m_DrawMaxUs = std::max(m_DrawMaxUs, us);
    ++m_DrawN;
}

void Session::CaptureFrame(const World& world, const FirstPersonBody& body, const FirstPersonPresentation& presentation,
                           const Player& player, float gameDt) {
    const bool record = Recording();
    if (!record && m_Cam == CamMode::FirstPerson) return;
    const BodyDebug::Snapshot& d = BodyDebug::Info();
    m_HaveBody = body.IsActive() && d.Valid;
    if (!m_HaveBody) return;
    glm::vec3 feet;
    PhysicsWorld::GetCharacterFootPosition(&feet.x);
    m_LastFeet = feet;
    m_LastYaw = d.BodyYawDeg;
    if (!record || gameDt <= 0.0f) return;

    m_Time += gameDt;
    // Zeroed first, padding too (a saved moment is the frames' bytes: no stack leftovers in the file), then the defaults.
    alignas(Frame) unsigned char storage[sizeof(Frame)];
    std::memset(storage, 0, sizeof storage);
    Frame& f = *new (storage) Frame;
    f.Time = m_Time;
    f.Dt = gameDt;
    f.Feet = feet;
    f.BodyYawDeg = d.BodyYawDeg;
    f.Speed = glm::length(glm::vec2(player.Velocity.x, player.Velocity.z));
    f.Move = player.MoveInput;
    f.EyePos = player.Cam.Position;
    f.EyeYaw = player.Cam.Yaw;
    f.EyePitch = player.Cam.Pitch;
    f.EyeRoll = player.Cam.Roll;
    f.EyeFov = player.Cam.Fov;
    const bool armed = presentation.IsActive() && presentation.IsEquipped();
    // The input (a saved moment replays it).
    const Player::InputRead& in = player.LastInput;
    f.InMove = in.Move;
    f.InYaw = in.Yaw;
    f.InPitch = in.Pitch;
    f.InKeys = (std::uint8_t)((in.Sprint ? kKeySprint : 0) | (player.SprintHeld ? kKeyRun : 0) | (in.Crouch ? kKeyCrouch : 0) |
                              (in.Walk ? kKeyWalk : 0) | (in.Jump ? kKeyJump : 0) | (player.AimHeld ? kKeyAim : 0) |
                              (armed ? kKeyArmed : 0));
    f.Velocity = player.Velocity;
    f.WeaponSlot = presentation.IsActive() ? (std::int8_t)std::clamp(presentation.Slot(), -1, 127) : (std::int8_t)-1;
    std::uint16_t flags = 0;
    if (glm::length(player.MoveInput) > 0.1f) flags |= kMoving;
    if (player.Sprinting) flags |= kSprint;
    if (player.Crouched) flags |= kCrouch;
    if (armed) flags |= kArmed;
    if (player.Grounded) flags |= kGrounded;
    if (d.Still) flags |= kStill;
    if (d.Turning) flags |= kTurning;

    // The feet as drawn (the bones, world: BodyDebug's DrawnFoot is only filled for the --npc-test slide meter), each down
    // when its sole is (FootContact: the heel and the toe tip on the ground under it - the capsule's feet plus foot IK's
    // ground offset). The foot lock's Locked is when it holds a foot, not when the foot is down.
    glm::vec3 foot[2], ball[2];
    bool haveFeet = true, haveBalls = true;
    for (int s = 0; s < 2; ++s) {
        haveFeet = haveFeet && body.BoneWorld(world, FPBody::kBoneFoot[s], foot[s]);
        haveBalls = haveBalls && body.BoneWorld(world, FPBody::kBoneBall[s], ball[s]);
    }
    if (!haveFeet) { foot[0] = d.DrawnFoot[0]; foot[1] = d.DrawnFoot[1]; }
    for (int s = 0; s < 2; ++s) {
        f.Foot[s] = foot[s];
        f.Lift[s] = d.AnimHeight[s];
        f.Lock[s] = d.FootLock[s];
        const glm::vec3 b = haveBalls ? ball[s] : foot[s] + glm::vec3(0.0f, -0.07f, 0.0f); // (no ball bone: a flat foot)
        const FootContact::Result c = m_Contact[s].Step(foot[s], b, feet.y + d.FootOffset[s], gameDt);
        if (c.Swinging) flags |= s == 0 ? kSwingL : kSwingR;
        if (c.Planted) flags |= s == 0 ? kPlantedL : kPlantedR;
        f.Slide[s] = c.Slide;
    }
    f.StanceWidth = d.FeetGap;
    f.FootWeight = d.FootWeight;
    // The foot slide meter's judgment of each finished plant (the --npc-test scenarios' number).
    m_Slide.Step(foot, feet.y, gameDt, haveBalls ? &ball : nullptr);
    if (const IK::FootSlideMeterTotals t = m_Slide.TakeTotals(); t.Plants > 0) f.MeterDrift = haveBalls ? t.MaxContactDrift : t.MaxDrift;

    // The clip.
    const FirstPersonBodyMotion& mm = body.Motion();
    m_Db = mm.Database();
    if (mm.Active() && m_Db) {
        const MotionMatcher& m = mm.Matcher();
        flags |= kMm;
        f.MmFrame = m.Frame();
        f.Clip = m_Db->ClipOf(m.Frame());
        f.Style = m_Db->Style(m.Frame());
        f.Gait = m_Db->Gait(m.Frame());
        f.PlayRate = m.PlayRate;
        if (m.Searches < m_PrevSearches) m_PrevSearchesBy.fill(0); // the matcher started again
        if (m.SearchedThisUpdate()) {
            flags |= kSearched;
            for (int c = 0; c < MotionMatcher::CauseCount; ++c)
                if (m.SearchesBy[(std::size_t)c] > m_PrevSearchesBy[(std::size_t)c]) { f.Cause = (std::int8_t)c; break; }
            f.Cost = m.LastResult().Cost;
            f.PlayingCost = m.LastResult().CurrentCost;
        }
        if (m.JumpedThisUpdate()) flags |= kJumped;
        m_PrevSearchesBy = m.SearchesBy;
        m_PrevSearches = m.Searches;
    }

    // The bounce.
    f.PelvisHeight = d.PelvisHeight;
    f.HeadHeight = d.HeadHeight;
    f.EyeHeight = d.BodyEye.y - feet.y;
    f.ChestPitchDeg = d.ChestPitchDeg;
    f.ChestRollDeg = d.ChestRollDeg;
    for (int s = 0; s < 2; ++s) {
        f.HandGap[s] = d.HandGap[s];
        f.TwinHandGap[s] = d.TwinHandGap[s];
    }
    f.ArmsWeight = d.ArmsWeight;

    // The first-person arms' jank meter, fed as the combo matrix feeds it: its flags land on this frame. Unarmed it is fed
    // nothing to measure, so the first armed frame starts a fresh path.
    {
        FirstPersonJankSample s;
        s.Dt = gameDt;
        s.Valid = false;
        if (armed) {
            s.State = presentation.CurrentState();
            glm::vec3 h[2];
            s.Valid = presentation.ArmsNodeInView("hand_l", h[0]) && presentation.ArmsNodeInView("hand_r", h[1]);
            s.Hidden = s.State == "Holstered";
            s.Recoil = presentation.SinceShot() < 0.35f || s.State == "Fire";
            s.Speed = presentation.PlanarSpeed();
            s.GaitPhase = presentation.HaveGaitPhase() ? presentation.GaitPhaseValue() : -1.0f;
            s.FastGait = player.Sprinting;
            for (int k = 0; k < 2; ++k) {
                s.Hand[k] = glm::vec3(h[k].x, h[k].y, -h[k].z); // (the view looks down -Z)
                s.HandGap[k] = d.HandGap[k];
                s.Reach[k] = d.Reach[k];
                s.EyeToArm[k] = d.EyeToUpperArmBody[k] > 0.0f ? d.EyeToUpperArmBody[k] : 1e3f;
            }
            s.InsideRays = d.ProbeRays >= 0 ? d.ProbeInsideRays : 0;
        }
        m_Jank.Push(s);
        const auto& ev = m_Jank.Events();
        for (std::size_t k = m_JankSeen; k < ev.size(); ++k) f.Jank |= (std::uint8_t)(1u << (int)ev[k].What);
        m_JankSeen = ev.size();
        if (m_JankSeen > 256) { m_Jank.Reset(); m_JankSeen = 0; } // (a long Play: the events are on the frames already)
    }
    f.Flags = flags;
    m_Rec.Push(f);
    // The foot lock as this frame left it (~0.4 KB, a copy): a saved moment's replay starts the feet held as they were.
    if (m_Locks.size() != m_Rec.Capacity()) m_Locks.assign(m_Rec.Capacity(), IK::FootLock{});
    m_Locks[m_Rec.SlotOf(m_Rec.Size() - 1)] = body.FootLockState();
    // The body as drawn, for the rewind: the entities the body places, the arms and both guns - while the overlay is on
    // (~50 us a frame against the recorder's ~10: Always Record alone keeps only the readings, an empty pose frame).
    m_Placed.clear();
    body.PlacedEntities(m_Placed);
    m_Placed.push_back(presentation.ArmsEntity());
    m_Placed.push_back(presentation.WeaponEntity());
    m_Placed.push_back(presentation.WorldWeaponEntity());
    const auto p0 = std::chrono::steady_clock::now();
    m_Poses.Push(world.Registry, m_Overlay ? m_Placed : m_NoEntities);
    if (m_Timings) m_PushUs += std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - p0).count();
}

const Camera* Session::View(const Camera& player, float dt) {
    // First person, rewound to a frame with its pose: through that frame's eye - the arms, the gun and the body were placed
    // against it (the live camera would leave them where the eye was then, off screen or floating).
    // ... and so does a played-back frame (--npc-test animreplay): the arms and the gun stand as placed against its eye.
    const bool playedEye = m_Cam == CamMode::FirstPerson && m_PlayedFrame;
    if (playedEye || (m_Cam == CamMode::FirstPerson && Scrubbing() && m_Back > 0 && CursorHasPose())) {
        const Frame& f = playedEye ? *m_PlayedFrame : m_Rec.At(Cursor());
        m_FpCam = player;
        m_FpCam.Position = f.EyePos;
        m_FpCam.Yaw = f.EyeYaw;
        m_FpCam.Pitch = f.EyePitch;
        m_FpCam.Roll = f.EyeRoll;
        if (f.EyeFov > 0.0f) m_FpCam.Fov = f.EyeFov;
        return &m_FpCam;
    }
    if (!ThirdPerson()) return nullptr;
    if (Scrubbing()) { // on the cursor's frame, straight there
        const Frame& f = m_Rec.At(Cursor());
        m_Tp.Update(m_Cam, f.Feet, f.BodyYawDeg, dt, player, true, true);
    } else {
        m_Tp.Update(m_Cam, m_LastFeet, m_LastYaw, dt, player, true);
    }
    return &m_Tp.Cam();
}

// --- The playback (--npc-test animreplay) ---------------------------------------------------------------------------------

void Session::SetPlayback(const std::vector<unsigned char>* pose, const Frame* recorded) {
    m_PlayPose = pose;
    m_PlayFrame = recorded;
}

void Session::Playback(World& world, const FirstPersonBody& body) {
    m_PlayedFrame = nullptr;
    if (!m_PlayFrame) return;
    const Frame& f = *m_PlayFrame;
    m_PlayFrame = nullptr;
    // The cameras follow the recording: the third-person one its feet and heading, the first-person one its eye (View).
    m_LastFeet = f.Feet;
    m_LastYaw = f.BodyYawDeg;
    m_PlayedFrame = &f;
    if (!m_PlayPose || m_PlayPose->empty()) { // (a frame recorded with the overlay off: no pose, the body as simulated)
        ++m_Played.NoPose;
        return;
    }
    std::string error;
    if (!m_PlayRing.ApplySaved(world.Registry, m_Placed, *m_PlayPose, &error)) {
        ++m_Played.Failed;
        if (m_Played.Error.empty()) m_Played.Error = error;
        return;
    }
    ++m_Played.Shown;
    // The check: the feet the body shows now against the feet the recording read off the same bones.
    for (int s = 0; s < 2; ++s) {
        glm::vec3 foot;
        if (!body.BoneWorld(world, FPBody::kBoneFoot[s], foot)) continue;
        m_Played.FootErr = std::max(m_Played.FootErr, glm::length(foot - f.Foot[s]));
        ++m_Played.FeetChecked;
    }
}

// --- The rewind -----------------------------------------------------------------------------------------------------------

void Session::SetPaused(bool paused) {
    if (paused && !m_Paused) {
        m_Back = 0;
        m_ViewEnd = m_Rec.Empty() ? 0.0f : m_Rec.Latest().Time;
    }
    if (!paused && m_Paused) {
        m_Tp.ResetOrbit();
        m_Dragging = m_Orbiting = false;
    }
    m_Paused = paused;
}

void Session::StepCursor(long frames) {
    if (m_Rec.Empty()) return;
    const long back = std::clamp((long)m_Back - frames, 0L, (long)m_Rec.Size() - 1);
    m_Back = (std::size_t)back;
}

void Session::Scrub(const ScrubInput& in, float dt) {
    if (!Scrubbing()) {
        m_Dragging = m_Orbiting = false;
        m_HoldT = m_RepeatT = 0.0f;
        return;
    }
    // The keys: a press steps at once; held, they repeat after kRepeatDelay.
    long step = (in.Back ? -1 : 0) + (in.Forward ? 1 : 0) + (in.Back10 ? -10 : 0) + (in.Forward10 ? 10 : 0);
    const long held = (in.BackHeld ? -1 : 0) + (in.ForwardHeld ? 1 : 0) + (in.Back10Held ? -10 : 0) + (in.Forward10Held ? 10 : 0);
    if (held == 0 || step != 0) {
        m_HoldT = m_RepeatT = 0.0f;
    } else if ((m_HoldT += dt) > kRepeatDelay) {
        for (m_RepeatT += dt; m_RepeatT >= kRepeatEvery; m_RepeatT -= kRepeatEvery) step += held;
    }
    if (step) StepCursor(step);
    if (in.Oldest) m_Back = m_Rec.Size() - 1;
    if (in.Newest) m_Back = 0;
    // A drag on the timelines: the cursor follows the mouse, the window holds still under it.
    if (in.Mouse && in.LeftClicked && in.MousePos.x >= m_TlX0 && in.MousePos.x <= m_TlX1 && in.MousePos.y >= m_TlY0 &&
        in.MousePos.y <= m_TlY1)
        m_Dragging = true;
    if (!in.LeftDown) m_Dragging = false;
    if (m_Dragging && m_TlX1 > m_TlX0) {
        const float t = m_TlT0 + std::clamp((in.MousePos.x - m_TlX0) / (m_TlX1 - m_TlX0), 0.0f, 1.0f) * kWindow;
        m_Back = m_Rec.Size() - 1 - FrameAt(m_Rec, t);
    }
    // A right drag over the view, in third person: the camera orbits the body (left and right round it, up and down).
    if (in.Mouse && in.RightDown && ThirdPerson()) m_Orbiting = true;
    if (!in.RightDown) m_Orbiting = false;
    if (m_Orbiting) m_Tp.Orbit(-in.MouseDelta.x * 0.3f, in.MouseDelta.y * 0.3f);
    if (!m_Dragging)
        m_ViewEnd = ScrubViewEnd(m_ViewEnd, m_Rec.At(Cursor()).Time, m_Rec.At(0).Time, m_Rec.Latest().Time, kWindow);
}

bool Session::CursorHasPose() const {
    return m_Poses.Size() == m_Rec.Size() && !m_Rec.Empty() && m_Poses.Recorded(Cursor());
}

void Session::SyncPose(World& world, bool simulates) {
    // The live pose comes back (the frame about to simulate carries on from it, or the rewind ended, or the cursor is on a
    // frame recorded without its pose) from the snapshot taken before the first rewound pose went on.
    const bool rewound = !simulates && Scrubbing() && m_Back > 0 && CursorHasPose();
    if (!rewound) {
        if (m_Shown != kLive) m_Live.Apply(world.Registry, 0);
        m_Shown = kLive;
        if (simulates) m_Back = 0;
        return;
    }
    if (m_Back == m_Shown) return;
    if (m_Shown == kLive) { // (the body as it stands now, to put back)
        if (m_Live.Capacity() != 1) m_Live.Reserve(1);
        m_Live.Clear();
        m_Live.Push(world.Registry, m_Placed);
    }
    m_Poses.Apply(world.Registry, Cursor());
    m_Shown = m_Back;
}

} // namespace AnimDebug
