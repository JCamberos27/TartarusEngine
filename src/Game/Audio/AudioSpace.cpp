#include "AudioSpace.h"

#include "AudioEngine.h"
#include "Components.h"
#include "Core/Paths.h"
#include "PhysicsTypes.h"
#include "PhysicsWorld.h"
#include "World.h"

#include <json.hpp>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <sstream>

using json = nlohmann::json;

namespace {
std::string Lower(std::string s) {
    for (char& c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}
} // namespace

bool AudioSpace::ParseConfig(const std::string& text, std::string& error) {
    json root;
    try {
        root = json::parse(text, nullptr, true, true);
        std::map<std::string, Preset> presets;
        if (root.contains("presets"))
            for (auto it = root["presets"].begin(); it != root["presets"].end(); ++it) {
                Preset p;
                const json& j = it.value();
                p.Ir = j.value("ir", std::string());
                p.WetDb = j.value("wetDb", p.WetDb);
                p.PreDelayMs = j.value("preDelayMs", p.PreDelayMs);
                p.HfDampDb = j.value("hfDampDb", p.HfDampDb);
                p.LowCutHz = j.value("lowCutHz", p.LowCutHz);
                presets[it.key()] = p;
            }
        std::map<std::string, std::string> scenes;
        if (root.contains("scenes"))
            for (auto it = root["scenes"].begin(); it != root["scenes"].end(); ++it)
                scenes[Lower(it.key())] = it.value().value("outdoor", std::string());
        std::vector<RoomRule> rules;
        if (root.contains("rooms"))
            for (const json& r : root["rooms"]) rules.push_back({Lower(r.value("match", std::string())), r.value("preset", std::string())});
        m_Presets = std::move(presets);
        m_SceneOutdoor = std::move(scenes);
        m_Rules = std::move(rules);
        m_DefaultOutdoor = root.value("defaultOutdoor", std::string());
    } catch (const std::exception& ex) {
        error = std::string("reverb.json: ") + ex.what();
        return false;
    }
    m_Applied = "\x01"; // re-apply on the next Update
    return true;
}

bool AudioSpace::LoadConfig(const std::string& path, std::string& error) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        error = "missing " + path;
        return false;
    }
    std::stringstream ss;
    ss << in.rdbuf();
    return ParseConfig(ss.str(), error);
}

void AudioSpace::OnScene(World& world, const std::string& sceneStem) {
    m_Rooms.clear();
    const auto it = m_SceneOutdoor.find(Lower(sceneStem));
    m_Outdoor = it != m_SceneOutdoor.end() ? it->second : m_DefaultOutdoor;
    auto view = world.Registry.view<GIVolumeComponent>();
    for (entt::entity e : view) {
        const GIVolumeComponent& v = view.get<GIVolumeComponent>(e);
        Room r;
        if (const NameComponent* n = world.Registry.try_get<NameComponent>(e)) r.Name = n->Name;
        const glm::mat4 m = world.ComposeWorldTransform(e);
        r.WorldToLocal = glm::inverse(m);
        r.HalfSize = 0.5f * v.Size;
        const glm::vec3 scale(glm::length(glm::vec3(m[0])), glm::length(glm::vec3(m[1])), glm::length(glm::vec3(m[2])));
        r.Volume = v.Size.x * v.Size.y * v.Size.z * scale.x * scale.y * scale.z;
        m_Rooms.push_back(r);
    }
    for (Probe& p : m_Probes) p = Probe{};
    m_Applied = "\x01";
}

std::string AudioSpace::RoomAt(const glm::vec3& p) const {
    const Room* best = nullptr;
    for (const Room& r : m_Rooms) {
        const glm::vec3 l = glm::vec3(r.WorldToLocal * glm::vec4(p, 1.0f));
        if (std::abs(l.x) <= r.HalfSize.x && std::abs(l.y) <= r.HalfSize.y && std::abs(l.z) <= r.HalfSize.z)
            if (!best || r.Volume < best->Volume) best = &r;
    }
    return best ? (best->Name.empty() ? std::string("room") : best->Name) : std::string();
}

std::string AudioSpace::PresetFor(const std::string& room) const {
    if (room.empty()) return m_Outdoor;
    const std::string name = Lower(room);
    for (const RoomRule& r : m_Rules)
        if (r.Match.empty() || name.find(r.Match) != std::string::npos) return r.Preset;
    return m_Outdoor;
}

std::vector<std::string> AudioSpace::PresetNames() const {
    std::vector<std::string> out;
    for (const auto& [name, p] : m_Presets) out.push_back(name);
    return out;
}

void AudioSpace::ApplyPreset(const std::string& name) {
    if (name == m_Applied) return;
    m_Applied = name;
    AudioEngine::ReverbSpec spec;
    const auto it = m_Presets.find(name);
    if (it != m_Presets.end() && !it->second.Ir.empty()) {
        const Preset& p = it->second;
        spec.Count = 1;
        // (an IR path may carry "#ms": the engine decodes the pair; the suffix is not part of the file name)
        const size_t hash = p.Ir.find('#');
        spec.Layers[0].Ir = ProjectPaths::Resolve(hash == std::string::npos ? p.Ir : p.Ir.substr(0, hash)) +
                            (hash == std::string::npos ? std::string() : p.Ir.substr(hash));
        spec.Layers[0].WetDb = p.WetDb;
        spec.Layers[0].PreDelayMs = p.PreDelayMs;
        spec.Layers[0].HfDampDb = p.HfDampDb;
        spec.Layers[0].LowCutHz = p.LowCutHz;
    }
    AudioEngine::SetReverb(spec); // (Count 0: the reverb fades out)
}

void AudioSpace::Update(const glm::vec3& listener, int probeRays) {
    m_CurrentRoom = RoomAt(listener);
    m_CurrentPreset = ForcedPreset.empty() ? PresetFor(m_CurrentRoom) : ForcedPreset;
    ApplyPreset(m_CurrentPreset);
    // The probe ring: kProbeDirs directions at ear height, fixed in the world, a few refreshed per frame. A probe is
    // queued for the physics step's pass and answered the frame after (the ring is a few frames old whichever way): the
    // ones queued last frame are read first. One whose pass hasn't run (the game is paused) keeps its slot and waits.
    for (int i = 0; i < kQueuedProbes; ++i) {
        if (m_ProbeTicket[i] == kNoTicket) continue;
        RaycastHit hit;
        const PhysicsWorld::QueryStatus st = PhysicsWorld::QueuedRaycast(m_ProbeTicket[i], hit);
        if (st == PhysicsWorld::QueryStatus::Waiting) continue;
        if (st == PhysicsWorld::QueryStatus::Done)
            SetProbeHit(m_ProbeDir[i], hit.Hit, hit.Hit ? glm::vec3(hit.Point[0], hit.Point[1], hit.Point[2]) : glm::vec3(0.0f));
        m_ProbeTicket[i] = kNoTicket;
    }
    for (int i = 0; i < probeRays; ++i) {
        if (i < kQueuedProbes && m_ProbeTicket[i] != kNoTicket) continue; // still waiting on its answer
        const int d = m_NextProbe;
        m_NextProbe = (m_NextProbe + 1) % kProbeDirs;
        const float a = 6.28318530718f * (float)d / kProbeDirs;
        const float origin[3] = {listener.x, listener.y, listener.z};
        const float dir[3] = {std::cos(a), 0.0f, std::sin(a)};
        QueryFilter f;
        f.HitTriggers = 0;
        if (i < kQueuedProbes) {
            const PhysicsWorld::QueryTicket t = PhysicsWorld::QueueRaycast(origin, dir, kProbeRange, f);
            if (t != PhysicsWorld::kNoQuery) {
                m_ProbeTicket[i] = t;
                m_ProbeDir[i] = d;
                continue;
            }
        }
        RaycastHit hit; // (no physics, a full queue, or more probes than slots: cast at once)
        const bool ok = PhysicsWorld::RaycastFiltered(origin, dir, kProbeRange, f, hit) && hit.Hit;
        SetProbeHit(d, ok, ok ? glm::vec3(hit.Point[0], hit.Point[1], hit.Point[2]) : glm::vec3(0.0f));
    }
}

void AudioSpace::SetProbeHit(int dir, bool hit, const glm::vec3& point) {
    if (dir < 0 || dir >= kProbeDirs) return;
    m_Probes[dir].Hit = hit;
    m_Probes[dir].Point = point;
}

int AudioSpace::Reflections(const glm::vec3& source, const glm::vec3& listener, Tap* out, int maxTaps) const {
    Tap taps[kProbeDirs];
    int n = 0;
    const float direct = glm::length(source - listener);
    for (const Probe& p : m_Probes) {
        if (!p.Hit) continue;
        const float path = glm::length(source - p.Point) + glm::length(p.Point - listener);
        const float delay = (path - direct) / kSpeedOfSound;
        if (delay < kMinEchoDelay) continue;
        taps[n++] = {p.Point, path, delay};
    }
    std::sort(taps, taps + n, [](const Tap& a, const Tap& b) { return a.Path < b.Path; });
    n = std::min(n, maxTaps);
    for (int i = 0; i < n; ++i) out[i] = taps[i];
    return n;
}

std::uint64_t AudioSpace::QueueWalls(const glm::vec3& from, const glm::vec3& to) {
    glm::vec3 d = to - from;
    const float len = glm::length(d);
    if (len < 0.5f) return kNoTicket;
    d /= len;
    const float origin[3] = {from.x, from.y, from.z};
    const float dir[3] = {d.x, d.y, d.z};
    QueryFilter f;
    f.HitTriggers = 0;
    const PhysicsWorld::QueryTicket t = PhysicsWorld::QueueRaycastCount(origin, dir, len - 0.4f, f); // (as WallsBetween's)
    return t == PhysicsWorld::kNoQuery ? kNoTicket : t;
}

int AudioSpace::TakeWalls(std::uint64_t ticket, int maxWalls) {
    int n = 0;
    switch (PhysicsWorld::QueuedRaycastCount(ticket, n)) {
    case PhysicsWorld::QueryStatus::Waiting: return kWaiting;
    case PhysicsWorld::QueryStatus::Lost: return kLost;
    case PhysicsWorld::QueryStatus::Done: break;
    }
    return std::clamp(n, 0, maxWalls);
}

int AudioSpace::WallsBetween(const glm::vec3& from, const glm::vec3& to, int maxWalls) {
    glm::vec3 d = to - from;
    const float len = glm::length(d);
    if (len < 0.5f) return 0;
    d /= len;
    const float origin[3] = {from.x, from.y, from.z};
    const float dir[3] = {d.x, d.y, d.z};
    QueryFilter f;
    f.HitTriggers = 0;
    RaycastHit hits[4];
    // Stop short of the source: a footstep's own floor, a gun's own muzzle geometry is not a wall.
    const int n = PhysicsWorld::RaycastAll(origin, dir, len - 0.4f, f, hits, std::min(maxWalls, 4));
    return std::clamp(n, 0, maxWalls);
}
