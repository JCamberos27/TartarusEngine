// --npc-test animreplay: a saved moment (the animation debug overlay's Ctrl+F10, AnimDebug::Moment) played again.
// TARTARUS_ANIM_REPLAY=<file.tanim> names it; the host loads the moment's scene (AnimReplayScene). The player stands at the
// moment's first place for kLead s (the body and the scene settle), then starts there at the recorded speed, and each
// frame after takes the next recorded frame's input - the move axes, the keys, the look - at that frame's own step
// (StepDt), so the capsule goes the recorded way. The body, by TARTARUS_ANIM_REPLAY_MODE:
//   playback  (the default when the moment has poses - F10 was on) each frame shows the recorded pose (PoseRing::ApplySaved)
//             and the cameras follow the recording: what was seen, bit for bit. The readings are the recording's.
//   resim     (the default without poses) the body is simulated again, started as the recording left it (its clip frame,
//             its foot lock); its takes can part from the recording's (the matcher's running state isn't saved), so the
//             report leads with how far apart they are.
//   fresh     resim from a fresh body (the comparison from kSettle s in).
// Not replayed: the trigger and the weapon's actions (reloads, inspects).
#include "NpcTest.h"

#include "AnimDebug/AnimDebugSession.h"
#include "AnimDebug/AnimMoment.h"
#include "Core/Env.h"
#include "Core/Paths.h"
#include "FirstPersonPresentation.h"
#include "IK.h"
#include "PhysicsWorld.h"
#include "Player.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>

namespace {
constexpr float kLeadStep = 1.0f / 60.0f; // the host's step before the moment starts
constexpr float kLead = 1.0f;             // s standing at the first place
constexpr float kSettle = 1.0f;           // s into the moment the comparison starts
// TARTARUS_NPC_STEP_JITTER=<seed>: the harness's game step varies frame to frame as a player's frames do, the same steps
// every run for one seed (splitmix64). The run is cut into stretches of 0.3-1.2 s of game time, each one of
//   steady     a rate drawn between 30 and 144 fps (log-uniform), each step +-10 % around it (60 % of stretches)
//   uneven     every step drawn anew between 1/144 and 1/30 s (25 %)
//   alternate  1/144 and 1/30 s by turns: the hardest case for anything that compares a frame with the last (15 %)
// and in any of them about one step in 90 is a spike of 50-100 ms (a hitch). The scenario still runs its own game seconds -
// its legs and its end are timed on the game clock - so only the number of frames changes (mmplayer, seeds 1-3: 0.95-1.01x
// the pinned count, mean step 16.5-17.5 ms).
struct StepJitter {
    std::uint64_t State = 0;
    enum class Kind { Steady, Uneven, Alternate } K = Kind::Steady;
    float Rate = 60.0f, Left = 0.0f;
    bool Odd = false;
    long long Steps = 0, Spikes = 0;
    double Sum = 0.0;
    float Min = 1.0f, Max = 0.0f;
    std::uint64_t Next() {
        std::uint64_t z = (State += 0x9E3779B97F4A7C15ull);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        return z ^ (z >> 31);
    }
    float Uniform() { return (float)((double)(Next() >> 40) * (1.0 / 16777216.0)); } // [0, 1)
    float Step() {
        constexpr float kMin = 1.0f / 144.0f, kMax = 1.0f / 30.0f;
        if (Left <= 0.0f) {
            const float u = Uniform();
            K = u < 0.6f ? Kind::Steady : u < 0.85f ? Kind::Uneven : Kind::Alternate;
            Rate = 30.0f * std::pow(144.0f / 30.0f, Uniform());
            Left = 0.3f + 0.9f * Uniform();
        }
        float dt;
        if (Uniform() < 1.0f / 90.0f) {
            dt = 0.05f + 0.05f * Uniform();
            ++Spikes;
        } else if (K == Kind::Steady) {
            dt = std::clamp((0.9f + 0.2f * Uniform()) / Rate, kMin, kMax);
        } else if (K == Kind::Uneven) {
            dt = kMin + (kMax - kMin) * Uniform();
        } else {
            Odd = !Odd;
            dt = Odd ? kMin : kMax;
        }
        Left -= dt;
        ++Steps;
        Sum += dt;
        Min = std::min(Min, dt);
        Max = std::max(Max, dt);
        return dt;
    }
};
StepJitter& Jitter() {
    static StepJitter j;
    return j;
}
} // namespace

struct NpcTest::AnimReplay {
    std::string Path, Error;
    bool Loaded = false;
    AnimDebug::Moment M;
    std::vector<AnimDebug::Frame> Got; // the replay's frames as the overlay recorded them, frame k with the moment's k + 1
    int Stale = 0;                     // frames fed that the overlay didn't record (Time < 0 in Got)
    float LastTime = -1.0f;
    std::size_t Next = 0; // the moment's frame fed next (0: still standing; the first frame places, the rest are fed)
    float Lead = 0.0f;
    bool Fed = false;        // a frame was fed and its capture not taken yet (After)
    bool FedThisFrame = false; // ... this frame (NPC_TEST_RECORD's images)
    bool Seeded = false;       // the body's matcher started on the recording's clip frame (SeedForReplay)
    bool DbDiffers = false;    // the motion database isn't the recording's (rebaked): takes not compared
    enum class Mode { Playback, Resim, Fresh } Mode = Mode::Resim;
    // The frame about to run places the player and feeds the moment's second frame (StepDt and Drive agree on it).
    bool StartsNow() const { return Next == 0 && Lead + kLeadStep >= kLead; }
};

std::string NpcTest::AnimReplayScene() {
    if (!Env::IsSet(Env::Var::AnimReplay)) return {};
    const std::string path = Env::Str(Env::Var::AnimReplay);
    AnimDebug::Moment m;
    std::string error;
    if (!AnimDebug::LoadMoment(path, m, &error, /*headerOnly=*/true)) {
        std::printf("[AnimReplay] ERROR: %s\n", error.c_str());
        return {};
    }
    std::error_code ec;
    const std::filesystem::path p = std::filesystem::u8path(m.Scene);
    if (p.is_absolute()) return std::filesystem::exists(p, ec) ? m.Scene : std::string();
    for (const std::string& at : {ProjectPaths::Resolve(m.Scene), EnginePaths::Resolve(m.Scene)})
        if (std::filesystem::exists(std::filesystem::u8path(at), ec)) return at;
    std::printf("[AnimReplay] ERROR: the moment's scene '%s' isn't here\n", m.Scene.c_str());
    return {};
}

bool NpcTest::RecordsThisFrame() const { return m_Scenario != "animreplay" || (m_Rp && m_Rp->FedThisFrame); }

bool NpcTest::StepJittered() {
    static const int seed = Env::Int(Env::Var::NpcStepJitter, 0);
    static const bool on = [] {
        if (seed == 0) return false;
        Jitter().State = (std::uint64_t)(std::int64_t)seed * 0x2545F4914F6CDD1Dull;
        std::printf("[NpcTest] jittered game step: seed %d (1/144 - 1/30 s, 50-100 ms spikes)\n", seed);
        return true;
    }();
    return on;
}

float NpcTest::StepsPerSecondMax() {
    if (StepJittered()) return 144.0f;
    const float hz = Env::Float(Env::Var::NpcStepHz, 60.0f);
    return hz >= 10.0f && hz <= 1000.0f ? std::max(hz, 60.0f) : 60.0f;
}

std::string NpcTest::StepSummary() {
    if (!StepJittered()) return {};
    const StepJitter& j = Jitter();
    char b[200];
    std::snprintf(b, sizeof b, "%lld steps over %.2f s: mean %.2f ms (%.1f fps), min %.2f, max %.2f ms, %lld spikes", j.Steps, j.Sum,
                  j.Steps ? 1000.0 * j.Sum / (double)j.Steps : 0.0, j.Sum > 0.0 ? (double)j.Steps / j.Sum : 0.0, 1000.0f * j.Min,
                  1000.0f * j.Max, j.Spikes);
    return b;
}

float NpcTest::StepDt() const {
    if (!m_Rp || !m_Rp->Loaded) { // (not a replay: the harness's step, TARTARUS_NPC_STEP_HZ - 60 unless set)
        if (StepJittered()) return Jitter().Step();
        static const float hz = Env::Float(Env::Var::NpcStepHz, 60.0f);
        static const float hitch = Env::Float(Env::Var::NpcStepHitch, 0.0f);
        const float step = hz >= 10.0f && hz <= 1000.0f ? 1.0f / hz : kLeadStep;
        if (hitch > 0.0f) { // (deterministic: every 0.25 s of steps, one long one)
            static float since = 0.0f;
            since += step;
            if (since >= 0.25f) { since = 0.0f; return std::min(hitch, 0.1f); }
        }
        return step;
    }
    const std::vector<AnimDebug::Frame>& F = m_Rp->M.Frames;
    const std::size_t next = m_Rp->Next > 0 ? m_Rp->Next : m_Rp->StartsNow() ? 1 : 0;
    if (next == 0 || next >= F.size()) return kLeadStep;
    return std::clamp(F[next].Dt, 1e-4f, 0.1f);
}

void NpcTest::AnimReplayStart() {
    m_Rp = std::make_shared<AnimReplay>();
    AnimReplay& R = *m_Rp;
    m_Duration = 5.0f;
    if (!Env::IsSet(Env::Var::AnimReplay)) {
        R.Error = "TARTARUS_ANIM_REPLAY names no moment";
        return;
    }
    R.Path = Env::Str(Env::Var::AnimReplay);
    if (!AnimDebug::LoadMoment(R.Path, R.M, &R.Error)) return;
    if (R.M.Frames.size() < 2) {
        R.Error = R.Path + " has fewer than 2 frames";
        return;
    }
    R.Loaded = true;
    R.Got.reserve(R.M.Frames.size());
    // The overlay records the replay (its readings are what's compared) unless the run says how.
    if (!Env::IsSet(Env::Var::AnimOverlay)) Env::Set(Env::Var::AnimOverlay, "rec");
    // The host's frame budget counts 60 Hz frames of this length: a 144 fps moment has more frames than its seconds say.
    m_Duration = kLead + (float)R.M.Frames.size() / 60.0f + 2.0f;
    const float span = R.M.Frames.back().Time - R.M.Frames.front().Time;
    std::printf("[AnimReplay] %s: scene '%s', saved %s by %s, %zu frames over %.2f s (step %.2f ms)\n", R.Path.c_str(), R.M.Scene.c_str(),
                R.M.Saved.c_str(), R.M.Build.c_str(), R.M.Frames.size(), span,
                1000.0f * span / (float)std::max<std::size_t>(1, R.M.Frames.size() - 1));
    const std::string mode = Env::IsSet(Env::Var::AnimReplayMode) ? Env::Str(Env::Var::AnimReplayMode) : std::string();
    const bool poses = R.M.HasPoses();
    R.Mode = mode == "resim" ? AnimReplay::Mode::Resim : mode == "fresh" ? AnimReplay::Mode::Fresh
           : mode == "playback" || (mode.empty() && poses) ? AnimReplay::Mode::Playback : AnimReplay::Mode::Resim;
    if (R.Mode == AnimReplay::Mode::Playback && !poses) {
        std::printf("[AnimReplay] WARNING: playback asked, but the moment has no poses (F10 was off when it was saved) - resim\n");
        R.Mode = AnimReplay::Mode::Resim;
    }
    if (!mode.empty() && mode != "playback" && mode != "resim" && mode != "fresh")
        std::printf("[AnimReplay] WARNING: TARTARUS_ANIM_REPLAY_MODE '%s' isn't playback, resim or fresh\n", mode.c_str());
    std::printf("[AnimReplay] mode %s\n", R.Mode == AnimReplay::Mode::Playback ? "PLAYBACK (the recorded poses: what was seen)"
                                          : R.Mode == AnimReplay::Mode::Resim  ? "RESIM (the body simulated again, seeded)"
                                                                               : "FRESH (the body simulated again from scratch)");
    if (!R.M.BodyLock.empty() && R.M.BodyLock.size() != sizeof(IK::FootLock))
        std::printf("[AnimReplay] WARNING: the moment's foot lock is %zu bytes, this build's %zu - not seeded\n", R.M.BodyLock.size(),
                    sizeof(IK::FootLock));
}

void NpcTest::AnimReplayDrive(Player& player, FirstPersonPresentation& weapon, float dt) {
    m_RpAim = false;
    if (!m_Rp || !m_Rp->Loaded) return;
    AnimReplay& R = *m_Rp;
    R.FedThisFrame = false;
    if (dt <= 0.0f) return;
    const std::vector<AnimDebug::Frame>& F = R.M.Frames;
    using namespace AnimDebug;
    auto look = [&](const Frame& f) {
        player.Cam.Yaw = f.InYaw;
        player.Cam.Pitch = f.InPitch;
    };
    auto place = [&](const Frame& f, bool moving) {
        PhysicsWorld::SetCharacterFootPosition(&f.Feet.x);
        player.Velocity = moving ? f.Velocity : glm::vec3(0.0f);
        player.Cam.Position = f.Feet + glm::vec3(0.0f, player.EyeHeight, 0.0f);
        look(f);
    };
    auto equip = [&](const Frame& f) {
        const bool armed = (f.InKeys & kKeyArmed) != 0;
        if (armed && f.WeaponSlot >= 0 && f.WeaponSlot < weapon.SlotCount() && weapon.Slot() != f.WeaponSlot) weapon.SelectSlot(f.WeaponSlot);
        if (armed != weapon.IsEquipped()) weapon.SetEquipped(armed);
    };
    player.JumpEnabled = true; // (a recorded jump press was one the game took)
    if (R.Next == 0) {
        if (!R.StartsNow()) { // standing at the first place, the first frame's crouch and look
            if (R.Lead == 0.0f) place(F[0], false);
            equip(F[0]);
            player.ScriptCrouch = (F[0].InKeys & kKeyCrouch) != 0;
            look(F[0]);
            R.Lead += dt;
            return;
        }
        // The moment starts: the first frame's place and speed, the body fresh there (the host restarts it this frame).
        place(F[0], true);
        equip(F[0]);
        m_BodyReset = true;
        // The body as the recording left it: the clip frame this frame shows (the matcher's first update after a seed holds
        // it), and the foot lock after the first frame.
        // A rebaked database (other frame or take counts) numbers its frames differently: no clip frame to seed, and no
        // takes to compare by index.
        std::uint32_t dbFrames = 0, dbClips = 0;
        if (AnimDebug::Session::Get().DbShape(dbFrames, dbClips) && (dbFrames != R.M.DbFrames || dbClips != R.M.DbClips)) {
            R.DbDiffers = true;
            std::printf("[AnimReplay] WARNING: the motion database differs from the recording's (%u frames, %u takes; recorded on %u, %u) - "
                        "the clip frame isn't seeded and takes aren't compared\n", dbFrames, dbClips, R.M.DbFrames, R.M.DbClips);
        }
        if (R.Mode != AnimReplay::Mode::Fresh) { // (playback seeds too: the body under the shown poses stays near them)
            m_FootLockSeed = R.M.BodyLock;
            if ((F[1].Flags & kMm) && !R.DbDiffers) {
                m_MotionSeed = F[1].MmFrame;
                R.Seeded = true;
            }
        }
        R.Next = 1;
        std::printf("[AnimReplay] replaying %zu frames\n", F.size() - 1);
    }
    if (R.Next >= F.size()) return;
    const std::size_t k = R.Next++;
    const Frame& f = F[k];
    // Playback: once this frame is captured, the body shows the frame's recorded pose and the cameras follow the recording.
    if (R.Mode == AnimReplay::Mode::Playback) AnimDebug::Session::Get().SetPlayback(k < R.M.Poses.size() ? &R.M.Poses[k] : nullptr, &f);
    player.ScriptMove = f.InMove;
    player.ScriptSprint = (f.InKeys & kKeySprint) != 0;
    player.ScriptRun = (f.InKeys & kKeyRun) != 0;
    player.ScriptCrouch = (f.InKeys & kKeyCrouch) != 0;
    player.ScriptWalk = (f.InKeys & kKeyWalk) != 0;
    player.ScriptJump = (f.InKeys & kKeyJump) != 0;
    m_RpAim = (f.InKeys & kKeyAim) != 0;
    look(f);
    equip(f);
    R.Fed = R.FedThisFrame = true;
}

void NpcTest::AnimReplayAfter() {
    if (m_Done) return;
    if (!m_Rp || !m_Rp->Loaded) {
        Check(false, "the moment loaded (" + (m_Rp ? m_Rp->Error : std::string("no replay")) + ")");
        m_Done = true;
        return;
    }
    AnimReplay& R = *m_Rp;
    if (R.Fed) { // this frame's capture (the overlay records after the pose, before After)
        R.Fed = false;
        const AnimDebug::Recorder& rec = AnimDebug::Session::Get().Rec();
        if (!rec.Empty() && rec.Latest().Time != R.LastTime) {
            R.Got.push_back(rec.Latest());
            R.LastTime = rec.Latest().Time;
        } else {
            AnimDebug::Frame missing;
            missing.Time = -1.0f;
            R.Got.push_back(missing);
            ++R.Stale;
        }
    }
    if (R.Next >= R.M.Frames.size()) {
        AnimReplayReport();
        m_Done = true;
    }
}

namespace {
// The readings the overlay shows, over the frames from `from` on (those recorded: Time >= 0).
void PrintReadings(const char* label, const std::vector<AnimDebug::Frame>& frames, std::size_t from) {
    using namespace AnimDebug;
    Recorder r;
    r.Reserve(frames.size());
    for (std::size_t i = from; i < frames.size(); ++i)
        if (frames[i].Time >= 0.0f) r.Push(frames[i]);
    if (r.Size() < 2) {
        std::printf("[AnimReplay] %-9s no frames\n", label);
        return;
    }
    const std::size_t last = r.Size() - 1;
    std::vector<Step> replants;
    const std::vector<Step> steps = Steps(r, 0, last, &replants);
    int left = 0;
    for (const Step& s : steps) left += s.Side == 0 ? 1 : 0;
    const Flights flights = WalkFlights(r, 0, last);
    const Rhythm rhythm = StepRhythm(steps);
    const ShortSteps shorts = FindShortSteps(StepGaps(steps, &r), r.At(0).Time);
    int side = -1;
    const float slide = WorstSlide(r, 0, last, &side);
    const Flicker flicker = FindFlicker(r, 0, last);
    std::printf("[AnimReplay] %-9s steps %zu (L %d R %d), re-plants %zu, walk flights %d (longest %.2f s), rhythm L>R %.3f R>L %.3f s "
                "(uneven %.2f), short steps %d, double steps %d, worst slide %.1f cm (%s), jumps %.2f/s, flicker %s\n",
                label, steps.size(), left, (int)steps.size() - left, replants.size(), flights.Count, flights.Longest,
                rhythm.LeftToRight, rhythm.RightToLeft, rhythm.Unevenness(), shorts.Count, shorts.Repeats, slide * 100.0f,
                side == 0 ? "L" : side == 1 ? "R" : "-", JumpsPerSecond(r, 0, last),
                flicker.Returns > 0 ? (std::to_string(flicker.A) + "<->" + std::to_string(flicker.B) + " x" + std::to_string(flicker.Returns)).c_str()
                                    : "none");
}
} // namespace

void NpcTest::AnimReplayReport() {
    AnimReplay& R = *m_Rp;
    const std::vector<AnimDebug::Frame> recorded(R.M.Frames.begin() + 1, R.M.Frames.end()); // in step with Got
    // Seeded (the body starts on the recording's clip frame): the whole moment. Fresh (TARTARUS_ANIM_REPLAY_MODE=fresh): from
    // kSettle s in, both the readings and the comparison.
    const float settle = R.Seeded ? 0.0f : kSettle;
    if (R.Mode == AnimReplay::Mode::Playback) {
        // What was seen: the recording's own poses and readings. (The body simulated under them is only the stage.)
        const AnimDebug::Session::PlaybackStats& p = AnimDebug::Session::Get().Played();
        std::printf("[AnimReplay] PLAYBACK: the body showed the recorded poses on %d of %zu frames (%d recorded with the overlay off: "
                    "the body as simulated there); foot bones off the recording: worst %.3f mm over %d\n",
                    p.Shown, recorded.size(), p.NoPose, p.FootErr * 1000.0f, p.FeetChecked);
        if (p.Failed > 0) std::printf("[AnimReplay] ERROR: %d frame(s) couldn't be shown: %s\n", p.Failed, p.Error.c_str());
        std::printf("[AnimReplay] readings (the recording's):\n");
        PrintReadings("recorded", recorded, 0);
        Check(p.Failed == 0, "every recorded pose went on this body (" + std::to_string(p.Failed) + " failed" +
                                 (p.Error.empty() ? std::string() : ": " + p.Error) + ")");
        Check(p.Shown == 0 || (p.FeetChecked == 2 * p.Shown && p.FootErr < 0.001f),
              "the shown feet are the recorded ones (" + std::to_string(p.FeetChecked) + " checked, worst " + std::to_string(p.FootErr * 1000.0f) + " mm)");
        Check(R.Got.size() == recorded.size(), "every recorded frame was played (" + std::to_string(R.Got.size()) + " of " +
                                                   std::to_string(recorded.size()) + ")");
        return;
    }
    std::size_t from = 0;
    while (from < recorded.size() && recorded[from].Time - recorded.front().Time < settle) ++from;
    std::printf("[AnimReplay] RESIM: the body was simulated again (%s) - its takes can part from what was seen; read 'apart' "
                "before taking a replayed take for the recording's. Readings from %.1f s:\n",
                R.Seeded ? "started on the recording's clip frame and foot lock" : "started fresh", settle);
    PrintReadings("recorded", recorded, from);
    PrintReadings("replayed", R.Got, from);
    const AnimDebug::Divergence d = AnimDebug::Compare(recorded, R.Got, settle);
    auto when = [](float t) { char s[32]; if (t < 0.0f) return std::string("never"); std::snprintf(s, sizeof s, "%.2f s", t); return std::string(s); };
    char sameTake[48];
    if (R.DbDiffers) std::snprintf(sameTake, sizeof sameTake, "n/a (another database)");
    else std::snprintf(sameTake, sizeof sameTake, "%.0f%%", d.SameClip * 100.0f);
    std::printf("[AnimReplay] apart (from %.1f s, %d frames): capsule feet mean %.1f cm, worst %.1f cm; foot bones mean %.1f cm, "
                "worst %.1f cm; same take %s; first %.0f cm apart: capsule %s, foot bones %s; first other take %s\n",
                settle, d.Frames, d.FeetMean * 100.0f, d.FeetMax * 100.0f, d.FootMean * 100.0f, d.FootMax * 100.0f, sameTake,
                AnimDebug::Divergence::kApart * 100.0f, when(d.FirstApartAt).c_str(), when(d.FirstFootApartAt).c_str(),
                R.DbDiffers ? "n/a" : when(d.FirstOtherTakeAt).c_str());
    if (!TraceDir().empty()) { // frame by frame, for a closer look
        std::error_code ec;
        std::filesystem::create_directories(std::filesystem::u8path(TraceDir()), ec);
        const std::filesystem::path at = std::filesystem::u8path(TraceDir()) / "replay.csv";
        if (std::ofstream csv(at); csv) {
            csv << "t,rec_x,rec_y,rec_z,rep_x,rep_y,rep_z,rec_clip,rep_clip,rec_mm_frame,rep_mm_frame,rec_plant_l,rec_plant_r,rep_plant_l,rep_plant_r,"
                   "foot_l_apart,foot_r_apart,rec_lock_l,rec_lock_r,rep_lock_l,rep_lock_r,rep_recorded\n";
            const float t0 = recorded.front().Time;
            for (std::size_t i = 0; i < recorded.size() && i < R.Got.size(); ++i) {
                const AnimDebug::Frame& a = recorded[i];
                const AnimDebug::Frame& b = R.Got[i];
                csv << (a.Time - t0) << ',' << a.Feet.x << ',' << a.Feet.y << ',' << a.Feet.z << ',' << b.Feet.x << ',' << b.Feet.y << ','
                    << b.Feet.z << ',' << a.Clip << ',' << b.Clip << ',' << a.MmFrame << ',' << b.MmFrame << ',' << a.Planted(0) << ','
                    << a.Planted(1) << ',' << b.Planted(0) << ',' << b.Planted(1) << ','
                    << glm::length((a.Foot[0] - a.Feet) - (b.Foot[0] - b.Feet)) << ',' << glm::length((a.Foot[1] - a.Feet) - (b.Foot[1] - b.Feet))
                    << ',' << a.Lock[0] << ',' << a.Lock[1] << ',' << b.Lock[0] << ',' << b.Lock[1] << ',' << (b.Time >= 0.0f) << '\n';
            }
            std::printf("[AnimReplay] frames: %s\n", at.u8string().c_str());
        }
    }
    Check(R.Got.size() == recorded.size(), "every recorded frame was replayed (" + std::to_string(R.Got.size()) + " of " +
                                               std::to_string(recorded.size()) + ")");
    Check(R.Stale == 0, "the overlay recorded every replayed frame (" + std::to_string(R.Stale) + " missed)");
}
