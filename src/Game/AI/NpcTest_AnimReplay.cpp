// --npc-test animreplay: a saved moment (the animation debug overlay's Ctrl+F10, AnimDebug::Moment) played again.
// TARTARUS_ANIM_REPLAY=<file.tanim> names it; the host loads the moment's scene (AnimReplayScene). The player stands at the
// moment's first place for kLead s (the body and the scene settle), then starts there at the recorded speed with the body
// fresh, and each frame after takes the next recorded frame's input - the move axes, the keys, the look - at that frame's
// own step (StepDt). The overlay records the replay as it records play; at the end the recording's readings print next
// to the replay's, with how far apart the two are (AnimDebug::Compare). What isn't replayed: the trigger and the weapon's
// actions (reloads, inspects), and the motion the body carried into the moment - the replay's body starts fresh, so its
// first steps differ (the comparison starts kSettle s in).
#include "NpcTest.h"

#include "AnimDebug/AnimDebugSession.h"
#include "AnimDebug/AnimMoment.h"
#include "Core/Env.h"
#include "Core/Paths.h"
#include "FirstPersonPresentation.h"
#include "PhysicsWorld.h"
#include "Player.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>

namespace {
constexpr float kLeadStep = 1.0f / 60.0f; // the host's step before the moment starts
constexpr float kLead = 1.0f;             // s standing at the first place
constexpr float kSettle = 1.0f;           // s into the moment the comparison starts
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

float NpcTest::StepDt() const {
    if (!m_Rp || !m_Rp->Loaded) return kLeadStep;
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
        if (!Env::IsSet(Env::Var::AnimReplayFresh)) {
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
    const Frame& f = F[R.Next++];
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
    // Seeded (the body starts on the recording's clip frame): the whole moment. Fresh (TARTARUS_ANIM_REPLAY_FRESH): from
    // kSettle s in, both the readings and the comparison.
    const float settle = R.Seeded ? 0.0f : kSettle;
    std::size_t from = 0;
    while (from < recorded.size() && recorded[from].Time - recorded.front().Time < settle) ++from;
    std::printf("[AnimReplay] the body %s; readings from %.1f s:\n", R.Seeded ? "started on the recording's clip frame" : "started fresh", settle);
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
