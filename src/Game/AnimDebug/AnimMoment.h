#pragma once

#include "AnimRecorder.h"

#include <cstdint>
#include <ctime>
#include <string>
#include <vector>

// A saved moment (the animation debug overlay's Ctrl+F10): the last Recorder::kSeconds of Play - every recorded Frame, the
// player's input with it - and where it happened, written to a file so a session can replay it (--npc-test animreplay)
// and read it again. The file is the Frames as they are in memory behind a small header: a build whose Frame differs
// (another layout or size) refuses it rather than misreading it.
namespace AnimDebug {

struct Moment {
    std::string Scene;      // the scene played (as the editor had it: absolute, or relative to the project)
    std::string Saved;      // when (local time, "2026-11-29 17:30:12")
    std::string Build;      // the build that saved it (free text: the commit when known)
    // The motion database the frames' Clip and MmFrame index (its frames and takes; 0: none): a replay on a rebaked
    // database (other counts) can't seed the clip frame or compare takes by index.
    std::uint32_t DbFrames = 0, DbClips = 0;
    std::vector<Frame> Frames; // oldest first
    // The body's foot lock (IK::FootLock, as its bytes) as the first frame left it: the replay starts the feet held as they
    // were (empty: none; a build whose FootLock differs in size ignores it).
    std::vector<unsigned char> BodyLock;
    // The body as drawn, frame by frame (PoseRing::Save's bytes; empty: that frame has none - the overlay was off). A
    // replay with them plays them back (what was seen) instead of simulating the body again.
    std::vector<std::vector<unsigned char>> Poses;
    bool HasPoses() const {
        for (const auto& p : Poses)
            if (!p.empty()) return true;
        return false;
    }
};

// The file's version: bumped with any change to the header, to Frame or to IK::FootLock. 2: the foot lock. 3: the
// database's counts. 4: the poses. 5: the foot lock's Stepping.
constexpr std::uint32_t kMomentVersion = 5;
// Where Ctrl+F10 saves (%LOCALAPPDATA%\TartarusEngine\AnimMoments, created on first use) and the name it gives a moment
// saved at `when`: moment_YYYYMMDD_HHMMSS.tanim.
std::string MomentsDir();
std::string MomentFileName(std::time_t when);
// The recorder's last Recorder::kSeconds of frames (oldest first) as a moment; `first` (optional) gets the recorder's
// index of the moment's first frame.
Moment MomentOf(const Recorder& r, const std::string& scene, const std::string& build, std::time_t when, std::size_t* first = nullptr);

// False with `error` set when the file can't be written (it is written whole or not at all) or read back.
bool SaveMoment(const std::string& path, const Moment& m, std::string* error = nullptr);
// `headerOnly`: the scene, the times and the build, no frames (the harness picks the scene before Play).
bool LoadMoment(const std::string& path, Moment& out, std::string* error = nullptr, bool headerOnly = false);

// The replay against the recording: frame i of each (both from their first frame), over the frames both have from
// `skip` s on (a replay's body starts fresh, so its first steps can't match). A replayed frame with Time < 0 is one that
// wasn't recorded: left out.
struct Divergence {
    int Frames = 0;              // compared
    float FeetMean = 0.0f, FeetMax = 0.0f; // m: the capsule's feet apart
    float FootMax = 0.0f;        // m: the worst foot bone apart (either side; relative to each one's capsule feet)
    float FootMean = 0.0f;       // m: the frames' worse foot, averaged
    float SameClip = 0.0f;       // 0..1 of the frames where both play the same take (both on motion matching)
    // s (the recording's clock from its first frame), -1 never: the first frame the capsules are kApart off, the first a
    // foot bone is, and the first the takes differ.
    float FirstApartAt = -1.0f, FirstFootApartAt = -1.0f, FirstOtherTakeAt = -1.0f;
    static constexpr float kApart = 0.05f;
};
Divergence Compare(const std::vector<Frame>& recorded, const std::vector<Frame>& replayed, float skip);

} // namespace AnimDebug
