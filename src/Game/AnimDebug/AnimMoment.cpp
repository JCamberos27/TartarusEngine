#include "AnimMoment.h"

#include "AtomicFile.h"
#include "Core/Paths.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <type_traits>

namespace AnimDebug {

static_assert(std::is_trivially_copyable_v<Frame>, "a moment's frames are written as they are in memory");

namespace {
constexpr char kMagic[8] = {'T', 'A', 'N', 'I', 'M', 'S', 'V', '\0'};

void PutU32(std::string& out, std::uint32_t v) { out.append(reinterpret_cast<const char*>(&v), sizeof v); }
void PutString(std::string& out, const std::string& s) {
    PutU32(out, (std::uint32_t)s.size());
    out.append(s);
}

// Reads through `bytes` front to back; any read past the end fails the whole load.
struct Reader {
    const std::string& Bytes;
    std::size_t At = 0;
    bool Get(void* to, std::size_t n) {
        if (n > Bytes.size() - At) return false;
        std::memcpy(to, Bytes.data() + At, n);
        At += n;
        return true;
    }
    bool U32(std::uint32_t& v) { return Get(&v, sizeof v); }
    bool String(std::string& s) {
        std::uint32_t n = 0;
        if (!U32(n) || n > Bytes.size() - At) return false;
        s.assign(Bytes.data() + At, n);
        At += n;
        return true;
    }
};

bool Fail(std::string* error, const std::string& what) {
    if (error) *error = what;
    return false;
}
} // namespace

std::string MomentsDir() { return UserPaths::Resolve("AnimMoments"); }

std::string MomentFileName(std::time_t when) {
    std::tm tm{};
    localtime_s(&tm, &when);
    char name[64];
    std::strftime(name, sizeof name, "moment_%Y%m%d_%H%M%S.tanim", &tm);
    return name;
}

Moment MomentOf(const Recorder& r, const std::string& scene, const std::string& build, std::time_t when, std::size_t* first) {
    Moment m;
    m.Scene = scene;
    m.Build = build;
    std::tm tm{};
    localtime_s(&tm, &when);
    char saved[32];
    std::strftime(saved, sizeof saved, "%Y-%m-%d %H:%M:%S", &tm);
    m.Saved = saved;
    if (r.Empty()) return m;
    // The last kSeconds (the ring holds more frames than that at a low frame rate).
    const std::size_t from = r.FirstWithin(r.Size() - 1, Recorder::kSeconds);
    if (first) *first = from;
    // Byte copies: the frames' padding stays as recorded (zeroed by the capture), so the file has no leftovers in it.
    m.Frames.resize(r.Size() - from);
    for (std::size_t i = from; i < r.Size(); ++i) std::memcpy(&m.Frames[i - from], &r.At(i), sizeof(Frame));
    return m;
}

bool SaveMoment(const std::string& path, const Moment& m, std::string* error) {
    std::string out;
    out.reserve(64 + m.Scene.size() + m.Saved.size() + m.Build.size() + m.Frames.size() * sizeof(Frame));
    out.append(kMagic, sizeof kMagic);
    PutU32(out, kMomentVersion);
    PutU32(out, (std::uint32_t)sizeof(Frame));
    PutString(out, m.Scene);
    PutString(out, m.Saved);
    PutString(out, m.Build);
    PutU32(out, m.DbFrames);
    PutU32(out, m.DbClips);
    PutU32(out, (std::uint32_t)m.Frames.size());
    if (!m.Frames.empty()) out.append(reinterpret_cast<const char*>(m.Frames.data()), m.Frames.size() * sizeof(Frame));
    PutU32(out, (std::uint32_t)m.BodyLock.size());
    if (!m.BodyLock.empty()) out.append(reinterpret_cast<const char*>(m.BodyLock.data()), m.BodyLock.size());
    PutU32(out, (std::uint32_t)m.Poses.size());
    for (const auto& p : m.Poses) {
        PutU32(out, (std::uint32_t)p.size());
        if (!p.empty()) out.append(reinterpret_cast<const char*>(p.data()), p.size());
    }
    if (!AtomicFile::WriteBytes(std::filesystem::u8path(path), out, /*binary=*/true)) return Fail(error, "can't write " + path);
    return true;
}

bool LoadMoment(const std::string& path, Moment& out, std::string* error, bool headerOnly) {
    std::ifstream f(std::filesystem::u8path(path), std::ios::binary);
    if (!f) return Fail(error, "can't open " + path);
    const std::string bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    Reader r{bytes};
    char magic[sizeof kMagic];
    if (!r.Get(magic, sizeof magic) || std::memcmp(magic, kMagic, sizeof kMagic) != 0) return Fail(error, path + " is not a saved moment");
    std::uint32_t version = 0, frameSize = 0, count = 0;
    if (!r.U32(version) || version != kMomentVersion)
        return Fail(error, path + ": version " + std::to_string(version) + ", this build reads " + std::to_string(kMomentVersion));
    if (!r.U32(frameSize) || frameSize != sizeof(Frame))
        return Fail(error, path + ": frames of " + std::to_string(frameSize) + " bytes, this build's are " + std::to_string(sizeof(Frame)));
    Moment m;
    if (!r.String(m.Scene) || !r.String(m.Saved) || !r.String(m.Build) || !r.U32(m.DbFrames) || !r.U32(m.DbClips) || !r.U32(count))
        return Fail(error, path + ": the header is cut short");
    if (!headerOnly) {
        if ((std::size_t)count > (bytes.size() - r.At) / sizeof(Frame)) return Fail(error, path + ": the frames are cut short");
        m.Frames.resize(count);
        if (count > 0 && !r.Get(m.Frames.data(), (std::size_t)count * sizeof(Frame))) return Fail(error, path + ": the frames are cut short");
        std::uint32_t lockBytes = 0;
        if (!r.U32(lockBytes) || lockBytes > bytes.size() - r.At) return Fail(error, path + ": the foot lock is cut short");
        m.BodyLock.resize(lockBytes);
        if (lockBytes > 0) r.Get(m.BodyLock.data(), lockBytes);
        std::uint32_t poses = 0;
        if (!r.U32(poses) || poses > count) return Fail(error, path + ": the poses are cut short");
        m.Poses.resize(poses);
        for (auto& p : m.Poses) {
            std::uint32_t n = 0;
            if (!r.U32(n) || n > bytes.size() - r.At) return Fail(error, path + ": the poses are cut short");
            p.resize(n);
            if (n > 0) r.Get(p.data(), n);
        }
    }
    out = std::move(m);
    return true;
}

Divergence Compare(const std::vector<Frame>& recorded, const std::vector<Frame>& replayed, float skip) {
    Divergence d;
    const std::size_t n = std::min(recorded.size(), replayed.size());
    if (n == 0) return d;
    const float t0 = recorded.front().Time;
    double feetSum = 0.0, footSum = 0.0;
    int bothMm = 0, sameClip = 0;
    for (std::size_t i = 0; i < n; ++i) {
        const Frame& a = recorded[i];
        const Frame& b = replayed[i];
        const float t = a.Time - t0;
        if (t < skip || b.Time < 0.0f) continue; // (a replayed frame with no time: it wasn't recorded)
        const float feet = glm::length(a.Feet - b.Feet);
        if (feet >= Divergence::kApart && d.FirstApartAt < 0.0f) d.FirstApartAt = t;
        feetSum += feet;
        d.FeetMax = std::max(d.FeetMax, feet);
        float foot = 0.0f;
        for (int s = 0; s < 2; ++s) foot = std::max(foot, glm::length((a.Foot[s] - a.Feet) - (b.Foot[s] - b.Feet)));
        d.FootMax = std::max(d.FootMax, foot);
        footSum += foot;
        if (foot >= Divergence::kApart && d.FirstFootApartAt < 0.0f) d.FirstFootApartAt = t;
        if ((a.Flags & kMm) && (b.Flags & kMm)) {
            ++bothMm;
            if (a.Clip == b.Clip) ++sameClip;
            else if (d.FirstOtherTakeAt < 0.0f) d.FirstOtherTakeAt = t;
        }
        ++d.Frames;
    }
    if (d.Frames > 0) {
        d.FeetMean = (float)(feetSum / d.Frames);
        d.FootMean = (float)(footSum / d.Frames);
    }
    d.SameClip = bothMm > 0 ? (float)sameClip / (float)bothMm : 0.0f;
    return d;
}

} // namespace AnimDebug
