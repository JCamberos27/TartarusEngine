#include "AnimClipPack.h"

#include "MotionMath.h"

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <unordered_map>

namespace {

constexpr char kMagic[4] = {'T', 'A', 'N', 'M'};
constexpr std::uint32_t kVersion = 1;

template <class T>
void Put(std::string& out, const T& v) {
    out.append(reinterpret_cast<const char*>(&v), sizeof(T));
}

struct Reader {
    const std::string& Data;
    size_t At = 0;
    bool Ok = true;
    template <class T>
    T Get() {
        T v{};
        if (At + sizeof(T) > Data.size()) { Ok = false; return v; }
        std::memcpy(&v, Data.data() + At, sizeof(T));
        At += sizeof(T);
        return v;
    }
};

} // namespace

void BakedClip::Resize(int frames, const std::vector<std::string>& bones) {
    Frames = frames;
    Bones = bones;
    HasTranslation.assign(bones.size(), false);
    Rotations.assign((size_t)frames * bones.size(), glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
    Translations.assign((size_t)frames * bones.size(), glm::vec3(0.0f));
}

bool WriteBakedClip(const std::string& path, const BakedClip& c, std::string& error) {
    if (c.Frames <= 0 || c.Bones.empty() || c.Rotations.size() != (size_t)c.Frames * c.Bones.size() ||
        c.Translations.size() != c.Rotations.size() || c.HasTranslation.size() != c.Bones.size()) {
        error = "malformed clip";
        return false;
    }
    std::string out;
    out.append(kMagic, 4);
    Put(out, kVersion);
    Put(out, c.Fps);
    Put(out, (std::uint32_t)c.Frames);
    Put(out, (std::uint32_t)c.Bones.size());
    Put(out, (std::uint32_t)(c.Loop ? 1u : 0u));
    for (size_t b = 0; b < c.Bones.size(); ++b) {
        Put(out, (std::uint16_t)c.Bones[b].size());
        out += c.Bones[b];
        Put(out, (std::uint8_t)(c.HasTranslation[b] ? 1 : 0));
    }
    for (const glm::quat& q : c.Rotations) {
        const MotionMath::PackedQuat p = MotionMath::PackQuat(q);
        for (std::uint16_t w : p.W) Put(out, w);
    }
    for (int f = 0; f < c.Frames; ++f)
        for (size_t b = 0; b < c.Bones.size(); ++b)
            if (c.HasTranslation[b]) {
                const glm::vec3& t = c.Pos(f, (int)b);
                Put(out, t.x);
                Put(out, t.y);
                Put(out, t.z);
            }
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::u8path(path).parent_path(), ec);
    const std::string tmp = path + ".tmp";
    {
        std::ofstream f(std::filesystem::u8path(tmp), std::ios::binary | std::ios::trunc);
        if (!f.write(out.data(), (std::streamsize)out.size())) {
            error = "could not write " + tmp;
            return false;
        }
    }
    std::filesystem::rename(std::filesystem::u8path(tmp), std::filesystem::u8path(path), ec);
    if (ec) {
        error = "could not move " + tmp + " into place: " + ec.message();
        return false;
    }
    return true;
}

bool ReadBakedClip(const std::string& path, BakedClip& c, std::string& error) {
    std::ifstream f(std::filesystem::u8path(path), std::ios::binary);
    if (!f) {
        error = "cannot open " + path;
        return false;
    }
    const std::string data((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    Reader r{data};
    if (data.size() < 4 || std::memcmp(data.data(), kMagic, 4) != 0) {
        error = path + " is not a baked clip";
        return false;
    }
    r.At = 4;
    if (r.Get<std::uint32_t>() != kVersion) {
        error = path + ": unknown version";
        return false;
    }
    c = BakedClip();
    c.Name = std::filesystem::u8path(path).stem().u8string();
    c.Fps = r.Get<float>();
    const std::uint32_t frames = r.Get<std::uint32_t>(), bones = r.Get<std::uint32_t>();
    c.Loop = (r.Get<std::uint32_t>() & 1u) != 0;
    if (!r.Ok || frames == 0 || bones == 0 || frames > 1000000u || bones > 4096u || !(c.Fps > 0.0f)) {
        error = path + ": bad header";
        return false;
    }
    std::vector<std::string> names(bones);
    std::vector<bool> hasT(bones);
    for (std::uint32_t b = 0; b < bones && r.Ok; ++b) {
        const std::uint16_t len = r.Get<std::uint16_t>();
        if (r.At + len > data.size()) { r.Ok = false; break; }
        names[b] = data.substr(r.At, len);
        r.At += len;
        hasT[b] = r.Get<std::uint8_t>() != 0;
    }
    c.Resize((int)frames, names);
    c.HasTranslation = hasT;
    for (glm::quat& q : c.Rotations) {
        MotionMath::PackedQuat p;
        for (std::uint16_t& w : p.W) w = r.Get<std::uint16_t>();
        q = MotionMath::UnpackQuat(p);
    }
    for (std::uint32_t fr = 0; fr < frames; ++fr)
        for (std::uint32_t b = 0; b < bones; ++b)
            if (hasT[b]) {
                glm::vec3& t = c.Pos((int)fr, (int)b);
                t.x = r.Get<float>();
                t.y = r.Get<float>();
                t.z = r.Get<float>();
            }
    if (!r.Ok) {
        error = path + ": truncated";
        return false;
    }
    return true;
}

AnimationClip BakedClipToAnimation(const BakedClip& c) {
    AnimationClip a;
    a.Name = c.Name;
    a.TicksPerSecond = c.Fps;
    a.DurationTicks = (float)std::max(c.Frames - 1, 0);
    a.Channels.resize(c.Bones.size());
    for (size_t b = 0; b < c.Bones.size(); ++b) {
        BoneAnimChannel& ch = a.Channels[b];
        ch.BoneName = c.Bones[b];
        ch.Rotations.reserve((size_t)c.Frames);
        for (int f = 0; f < c.Frames; ++f) {
            glm::quat q = c.Rot(f, (int)b);
            if (!ch.Rotations.empty() && glm::dot(ch.Rotations.back().Value, q) < 0.0f) q = -q; // one hemisphere
            ch.Rotations.push_back({q, (float)f});
        }
        if (c.HasTranslation[b]) {
            ch.Positions.reserve((size_t)c.Frames);
            for (int f = 0; f < c.Frames; ++f) ch.Positions.push_back({c.Pos(f, (int)b), (float)f});
        }
        ch.Finalize();
    }
    return a;
}

std::vector<int> BindClipToNodes(const AnimationClip& clip, const std::vector<std::string>& nodeNames) {
    std::unordered_map<std::string, int> byName;
    for (int c = 0; c < (int)clip.Channels.size(); ++c) byName.emplace(clip.Channels[(size_t)c].BoneName, c);
    std::vector<int> out(nodeNames.size(), -1);
    std::vector<bool> taken(clip.Channels.size(), false);
    for (size_t n = 0; n < nodeNames.size(); ++n)
        if (const auto it = byName.find(nodeNames[n]); it != byName.end() && !taken[(size_t)it->second]) {
            out[n] = it->second; // a repeated node name binds its first node only
            taken[(size_t)it->second] = true;
        }
    return out;
}

void SampleClipPose(const AnimationClip& clip, const std::vector<int>& nodeChannel, float seconds, AnimationWrapMode wrap,
                    const std::vector<LocalTRS>& bind, std::vector<LocalTRS>& pose) {
    pose = bind;
    const float ticks = WrappedClipTicks(clip, seconds, wrap);
    for (size_t i = 0; i < pose.size() && i < nodeChannel.size(); ++i)
        if (const int ch = nodeChannel[i]; ch >= 0) pose[i] = clip.Channels[(size_t)ch].Sample(ticks, bind[i]);
}
