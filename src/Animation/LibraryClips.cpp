#include "LibraryClips.h"

#include "AnimClipPack.h"

#include <json.hpp>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace Anim {

namespace {
using json = nlohmann::json;

// One baked clip on a skeleton: frames interpolated (nlerp / lerp), bones the clip doesn't name at their bind pose,
// the root held at bind.
class PackedClip : public ClipSource {
public:
    PackedClip(BakedClip data, const Skeleton& skel, const ClipMeta& meta) : m_Data(std::move(data)), m_Skel(&skel), m_Meta(meta) {
        m_Channel.assign((size_t)skel.Count(), -1);
        for (size_t c = 0; c < m_Data.Bones.size(); ++c) {
            const int b = skel.Find(m_Data.Bones[c]);
            if (b >= 0 && m_Data.Bones[c] != "root") m_Channel[(size_t)b] = (int)c; // the root stays at bind
        }
    }
    const ClipMeta& Meta() const override { return m_Meta; }
    void Sample(float seconds, Pose& out) const override {
        out = m_Skel->Bind;
        int a, b;
        float f;
        Locate(seconds, a, b, f);
        for (size_t i = 0; i < out.size(); ++i) SampleBone(i, a, b, f, out[i]);
    }
    void SampleBones(float seconds, Pose& out, const std::vector<int>& bones) const override {
        int a, b;
        float f;
        Locate(seconds, a, b, f);
        for (int i : bones) {
            out[(size_t)i] = m_Skel->Bind[(size_t)i];
            SampleBone((size_t)i, a, b, f, out[(size_t)i]);
        }
    }

private:
    void Locate(float seconds, int& a, int& b, float& f) const {
        const float t = m_Meta.Wrap(seconds) * m_Data.Fps;
        const int last = std::max(0, m_Data.Frames - 1);
        a = std::clamp((int)std::floor(t), 0, last);
        b = std::min(a + 1, last);
        f = std::clamp(t - (float)a, 0.0f, 1.0f);
    }
    void SampleBone(size_t i, int a, int b, float f, LocalTRS& out) const {
        const int c = m_Channel[i];
        if (c < 0) return;
        glm::quat qa = m_Data.Rot(a, c), qb = m_Data.Rot(b, c);
        if (glm::dot(qa, qb) < 0.0f) qb = -qb;
        out.R = glm::normalize(qa * (1.0f - f) + qb * f);
        if (m_Data.HasTranslation[(size_t)c]) out.T = m_Data.Pos(a, c) * (1.0f - f) + m_Data.Pos(b, c) * f;
    }

    BakedClip m_Data;
    const Skeleton* m_Skel;
    ClipMeta m_Meta;
    std::vector<int> m_Channel; // per skeleton bone: the clip's channel, -1 none
};

std::vector<ContactWindow> Windows(const json& list) {
    std::vector<ContactWindow> out;
    if (!list.is_array()) return out;
    for (const json& w : list)
        if (w.is_array() && w.size() >= 2) out.push_back({w[0].get<float>(), w[1].get<float>()});
    return out;
}

std::string Str(const json& j, const char* key) { return j.contains(key) && j[key].is_string() ? j[key].get<std::string>() : std::string(); }
} // namespace

std::vector<SyncMarker> MarkersFromContacts(const ClipMeta& meta) {
    std::vector<SyncMarker> out;
    for (int foot = 0; foot < 2; ++foot)
        for (const ContactWindow& w : meta.Contacts[foot]) {
            if (!meta.Loop && w.Start <= 1e-4f) continue; // planted from the start: not a landing
            // A loop's window starting at 0 that the previous cycle's end runs into is the same plant, not a landing.
            if (meta.Loop && w.Start <= 1e-4f) {
                bool continues = false;
                for (const ContactWindow& o : meta.Contacts[foot])
                    if (&o != &w && (o.End >= meta.Length - 1e-3f || o.Start > o.End)) continues = true;
                if (continues) continue;
            }
            out.push_back({w.Start, foot});
        }
    std::sort(out.begin(), out.end(), [](const SyncMarker& a, const SyncMarker& b) { return a.Time < b.Time; });
    return out;
}

bool ParseLibraryManifest(const std::string& text, std::vector<LibraryClipInfo>& out, std::string* error,
                          std::vector<std::string>* problems) {
    out.clear();
    json root;
    try {
        root = json::parse(text);
    } catch (const std::exception& e) {
        if (error) *error = e.what();
        return false;
    }
    if (!root.is_object() || !root.contains("clips") || !root["clips"].is_array()) {
        if (error) *error = "not a library manifest (no clips)";
        return false;
    }
    for (const json& c : root["clips"]) {
        LibraryClipInfo info;
        info.Id = Str(c, "id");
        info.File = Str(c, "file");
        if (info.Id.empty() || info.File.empty()) continue;
        info.Pack = Str(c, "pack");
        info.Stance = Str(c, "stance");
        info.Gait = Str(c, "gait");
        info.Dir = Str(c, "dir");
        info.Kind = Str(c, "kind");
        info.LoopSeamCm = c.value("loopSeamCm", 0.0f);
        if (c.contains("flags") && c["flags"].is_array())
            for (const json& f : c["flags"])
                if (f.is_string()) info.Flags.push_back(f.get<std::string>());
        ClipMeta& m = info.Meta;
        m.Length = std::max(0.0f, c.value("length", 0.0f));
        m.Loop = c.value("loop", false);
        m.Speed = c.value("speed", 0.0f);
        m.TurnDeg = -c.value("turnDeg", 0.0f);
        if (c.contains("contacts") && c["contacts"].is_object()) {
            m.Contacts[0] = Windows(c["contacts"].value("l", json::array()));
            m.Contacts[1] = Windows(c["contacts"].value("r", json::array()));
        }
        if (c.contains("footsteps") && c["footsteps"].is_array())
            for (const json& f : c["footsteps"]) {
                const std::string foot = Str(f, "foot");
                m.Events.push_back({f.value("t", 0.0f), foot == "l" ? "footstep_l" : "footstep_r", 0u});
            }
        // A loop with one foot's plants missing (the measure lost them): the other foot's, half a cycle on.
        if (m.Loop && m.Length > 0.0f && (m.Contacts[0].empty() != m.Contacts[1].empty())) {
            const int have = m.Contacts[0].empty() ? 1 : 0;
            const float h = 0.5f * m.Length;
            for (const ContactWindow& w : m.Contacts[have])
                m.Contacts[1 - have].push_back({std::fmod(w.Start + h, m.Length), std::fmod(w.End + h, m.Length)});
            std::vector<ClipEvent> extra;
            for (const ClipEvent& e : m.Events)
                if (e.Name == (have == 0 ? "footstep_l" : "footstep_r"))
                    extra.push_back({std::fmod(e.Time + h, m.Length), have == 0 ? "footstep_r" : "footstep_l", 0u});
            m.Events.insert(m.Events.end(), extra.begin(), extra.end());
            if (problems)
                problems->push_back(info.Id + ": no " + (have == 0 ? "right" : "left") +
                                    "-foot plants measured; mirrored from the other foot half a cycle on");
        }
        m.SyncMarkers = MarkersFromContacts(m);
        if (c.contains("leftHandIk") && c["leftHandIk"].is_array())
            for (const json& k : c["leftHandIk"])
                if (k.is_array() && k.size() >= 2) m.LeftHandIK.push_back({k[0].get<float>(), k[1].get<float>()});
        if (c.contains("rootVelocity") && c["rootVelocity"].is_object()) {
            const json& rv = c["rootVelocity"];
            const json fw = rv.value("forward", json::array()), lat = rv.value("lateral", json::array()),
                       yaw = rv.value("yawRate", json::array());
            m.RootMotionRate = std::max(1.0f, rv.value("rate", 30.0f));
            const size_t n = fw.is_array() ? fw.size() : 0;
            for (size_t i = 0; i < n; ++i) {
                RootMotionKey k;
                k.Forward = fw[i].get<float>();
                k.Right = lat.is_array() && i < lat.size() ? -lat[i].get<float>() : 0.0f;
                k.YawRate = yaw.is_array() && i < yaw.size() ? -glm::degrees(yaw[i].get<float>()) : 0.0f;
                m.RootMotion.push_back(k);
            }
        }
        m.Finalize();
        out.push_back(std::move(info));
    }
    return true;
}

bool LibraryClipProvider::Load(const std::string& manifestPath, const std::string& libraryDir, const Skeleton& skel,
                               std::string* error) {
    m_Skel = &skel;
    m_Dir = libraryDir;
    m_Infos.clear();
    m_Index.clear();
    m_Loaded.clear();
    m_Problems.clear();
    std::ifstream f(std::filesystem::u8path(manifestPath), std::ios::binary);
    if (!f) {
        if (error) *error = "cannot open " + manifestPath;
        return false;
    }
    std::stringstream ss;
    ss << f.rdbuf();
    if (!ParseLibraryManifest(ss.str(), m_Infos, error, &m_Problems)) return false;
    for (size_t i = 0; i < m_Infos.size(); ++i) m_Index[m_Infos[i].Id] = i;
    return true;
}

const LibraryClipInfo* LibraryClipProvider::Info(const std::string& id) const {
    const auto it = m_Index.find(id);
    return it == m_Index.end() ? nullptr : &m_Infos[it->second];
}

const ClipSource* LibraryClipProvider::FindClip(const std::string& id) const {
    if (const auto it = m_Loaded.find(id); it != m_Loaded.end()) return it->second.get();
    const LibraryClipInfo* info = Info(id);
    if (!info || !m_Skel) return nullptr;
    BakedClip data;
    std::string err;
    const std::string path = (std::filesystem::u8path(m_Dir) / std::filesystem::u8path(info->File)).u8string();
    if (!ReadBakedClip(path, data, err)) {
        m_Problems.push_back(id + ": " + err);
        m_Loaded[id] = nullptr;
        return nullptr;
    }
    ClipMeta meta = info->Meta;
    if (!(meta.Length > 0.0f)) meta.Length = data.LengthSeconds();
    auto clip = std::make_unique<PackedClip>(std::move(data), *m_Skel, meta);
    const ClipSource* p = clip.get();
    m_Loaded[id] = std::move(clip);
    return p;
}

bool MeasureTravelDirection(const ClipSource& clip, const Skeleton& skel, float& degrees, float* speed) {
    const ClipMeta& m = clip.Meta();
    const int feet[2] = {skel.Find("foot_l"), skel.Find("foot_r")};
    if (feet[0] < 0 || feet[1] < 0 || !(m.Length > 0.0f)) return false;
    const float dt = 1.0f / 60.0f;
    Pose pose;
    std::vector<glm::mat4> g;
    glm::vec3 sum(0.0f);
    int count = 0;
    glm::vec3 prev[2];
    bool havePrev = false;
    for (float t = 0.0f; t <= m.Length + 1e-4f; t += dt) {
        clip.Sample(t, pose);
        LocalToModel(skel, pose, g);
        const glm::vec3 p[2] = {Position(g[(size_t)feet[0]]), Position(g[(size_t)feet[1]])};
        if (havePrev)
            for (int f = 0; f < 2; ++f)
                if (m.InContact(f, t) && m.InContact(f, t - dt)) {
                    sum += (p[f] - prev[f]) / dt;
                    ++count;
                }
        prev[0] = p[0];
        prev[1] = p[1];
        havePrev = true;
    }
    if (count == 0) return false;
    const glm::vec3 v = -sum / (float)count; // the body's travel: against the planted feet
    const float s = std::hypot(v.x, v.z);
    if (speed) *speed = s;
    if (s < 0.05f) return false;
    degrees = glm::degrees(std::atan2(-v.x, v.z)); // + right: the model's right is -X
    return true;
}

} // namespace Anim
