#include "SoundBank.h"

#include <json.hpp>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>

using json = nlohmann::json;

namespace {

AudioEngine::Bus BusFrom(const std::string& s) {
    if (s == "footsteps" || s == "foley") return AudioEngine::Bus::Footsteps;
    if (s == "ambience") return AudioEngine::Bus::Ambience;
    return AudioEngine::Bus::Weapons;
}

AudioEngine::Rolloff RolloffFrom(const std::string& s) {
    if (s == "linear") return AudioEngine::Rolloff::Linear;
    if (s == "inverse" || s == "logarithmic") return AudioEngine::Rolloff::Logarithmic;
    return AudioEngine::Rolloff::Exponential;
}

template <class T> void Get(const json& j, const char* key, T& v) {
    const auto it = j.find(key);
    if (it != j.end() && !it->is_null()) v = it->get<T>();
}

} // namespace

NearFar NearFarWeights(const SoundEvent& e, float distance) {
    if (e.CrossfadeEnd <= e.CrossfadeStart) return {};
    const float t = std::clamp((distance - e.CrossfadeStart) / (e.CrossfadeEnd - e.CrossfadeStart), 0.0f, 1.0f);
    constexpr float kHalfPi = 1.57079632679f;
    return {std::cos(t * kHalfPi), std::sin(t * kHalfPi)};
}

bool SoundBank::ParseInto(const std::string& text, const std::string& sourceName, std::map<std::string, SoundEvent>& out,
                          std::string& error) {
    json root;
    try {
        root = json::parse(text, nullptr, true, true); // (comments allowed)
    } catch (const std::exception& ex) {
        error = sourceName + ": " + ex.what();
        return false;
    }
    if (!root.is_object() || !root.contains("events") || !root["events"].is_object()) {
        error = sourceName + ": no \"events\" object";
        return false;
    }
    std::map<std::string, SoundEvent> parsed;
    try {
        for (auto it = root["events"].begin(); it != root["events"].end(); ++it) {
            const json& j = it.value();
            SoundEvent e;
            e.Id = it.key();
            const size_t hash = e.Id.find('#');
            e.Base = hash == std::string::npos ? e.Id : e.Id.substr(0, hash);
            e.Variant = hash == std::string::npos ? "" : e.Id.substr(hash + 1);
            std::string bus = "weapons", rolloff = "exponential";
            Get(j, "bus", bus);
            Get(j, "rolloff", rolloff);
            e.Bus = BusFrom(bus);
            e.Rolloff = RolloffFrom(rolloff);
            Get(j, "notes", e.Notes);
            Get(j, "gainDb", e.GainDb);
            Get(j, "pitchSemitones", e.PitchSemitones);
            Get(j, "volumeDb", e.VolumeDb);
            Get(j, "maxInstances", e.MaxInstances);
            Get(j, "stealFadeMs", e.StealFadeMs);
            Get(j, "priority", e.Priority);
            Get(j, "loop", e.Loop);
            Get(j, "stream", e.Stream);
            Get(j, "spatial", e.Spatial);
            Get(j, "minDistance", e.MinDistance);
            Get(j, "maxDistance", e.MaxDistance);
            Get(j, "rolloffFactor", e.RolloffFactor);
            Get(j, "airAbsorption", e.AirAbsorption);
            Get(j, "occlusion", e.Occlusion);
            Get(j, "outdoor", e.Outdoor);
            Get(j, "reverbSend", e.ReverbSend);
            Get(j, "reflections", e.Reflections);
            Get(j, "reflectionGainDb", e.ReflectionGainDb);
            Get(j, "maxReflections", e.MaxReflections);
            Get(j, "maxEchoInstances", e.MaxEchoInstances);
            if (j.contains("crossfade") && j["crossfade"].is_array() && j["crossfade"].size() == 2) {
                e.CrossfadeStart = j["crossfade"][0].get<float>();
                e.CrossfadeEnd = j["crossfade"][1].get<float>();
            }
            if (!j.contains("layers") || !j["layers"].is_array() || j["layers"].empty()) {
                error = sourceName + ": event '" + e.Id + "' has no layers";
                return false;
            }
            for (const json& lj : j["layers"]) {
                SoundLayer l;
                std::string range = "all";
                Get(lj, "name", l.Name);
                Get(lj, "range", range);
                l.Range = range == "near" ? SoundRange::Near : range == "far" ? SoundRange::Far : SoundRange::All;
                Get(lj, "echo", l.Echo);
                Get(lj, "gainDb", l.GainDb);
                Get(lj, "delayMs", l.DelayMs);
                Get(lj, "fadeInMs", l.FadeInMs);
                Get(lj, "fadeOutMs", l.FadeOutMs);
                Get(lj, "noRepeat", l.NoRepeat);
                if (!lj.contains("takes") || !lj["takes"].is_array() || lj["takes"].empty()) {
                    error = sourceName + ": event '" + e.Id + "' has a layer without takes";
                    return false;
                }
                for (const json& tj : lj["takes"]) {
                    SoundTake t;
                    if (tj.is_string()) {
                        t.File = tj.get<std::string>();
                    } else {
                        Get(tj, "file", t.File);
                        Get(tj, "start", t.Start);
                        Get(tj, "end", t.End);
                        Get(tj, "gainDb", t.GainDb);
                        Get(tj, "sync", t.Sync);
                    }
                    if (t.File.empty() || (t.End > 0.0f && t.End <= t.Start)) {
                        error = sourceName + ": event '" + e.Id + "' has a take with no file or an empty region";
                        return false;
                    }
                    if (!(t.Sync >= 0.0f && t.Sync <= SoundTake::kMaxSync) || (t.End > 0.0f && t.Sync >= t.End - t.Start)) {
                        error = sourceName + ": event '" + e.Id + "' has a take whose sync is outside it (0 .. 0.5 s, before its end)";
                        return false;
                    }
                    l.Takes.push_back(std::move(t));
                }
                e.Layers.push_back(std::move(l));
            }
            parsed[e.Id] = std::move(e);
        }
    } catch (const std::exception& ex) {
        error = sourceName + ": " + ex.what();
        return false;
    }
    for (auto& [id, e] : parsed) out[id] = std::move(e);
    return true;
}

int SoundBank::LoadDirectory(const std::string& dir, std::vector<std::string>* errors) {
    namespace fs = std::filesystem;
    std::map<std::string, SoundEvent> events;
    std::error_code ec;
    std::vector<fs::path> files;
    for (const auto& entry : fs::directory_iterator(fs::u8path(dir), ec)) {
        const std::string name = entry.path().filename().u8string();
        if (entry.is_regular_file() && name.size() > 11 && name.compare(name.size() - 11, 11, ".sound.json") == 0)
            files.push_back(entry.path());
    }
    std::sort(files.begin(), files.end());
    for (const fs::path& f : files) {
        std::ifstream in(f, std::ios::binary);
        std::stringstream ss;
        ss << in.rdbuf();
        std::string error;
        if (!ParseInto(ss.str(), f.filename().u8string(), events, error) && errors) errors->push_back(error);
    }
    m_Events = std::move(events);
    m_History.clear();
    AssignSpans();
    return (int)m_Events.size();
}

const SoundEvent* SoundBank::FindExact(const std::string& id) const {
    const auto it = m_Events.find(id);
    return it == m_Events.end() ? nullptr : &it->second;
}

const SoundEvent* SoundBank::Find(const std::string& id) const {
    if (id.find('#') != std::string::npos) return FindExact(id);
    const auto sel = m_Selected.find(id);
    if (sel != m_Selected.end())
        if (const SoundEvent* e = FindExact(sel->second.empty() ? id : id + "#" + sel->second)) return e;
    if (const SoundEvent* e = FindExact(id)) return e;
    // The first variant in name order: "<id>#..." keys follow `id` itself, among the keys that start with it (no "id#" string
    // is built: this runs per play for an event that only exists as variants).
    for (auto it = m_Events.lower_bound(id); it != m_Events.end() && it->first.compare(0, id.size(), id) == 0; ++it)
        if (it->second.Base == id) return &it->second;
    return nullptr;
}

std::vector<std::string> SoundBank::Variants(const std::string& base) const {
    std::vector<std::string> out;
    for (const auto& [id, e] : m_Events)
        if (e.Base == base) out.push_back(e.Variant);
    return out;
}

int SoundBank::PickTake(const SoundEvent& e, int layer) {
    if (layer < 0 || layer >= (int)e.Layers.size()) return -1;
    const int n = (int)e.Layers[(size_t)layer].Takes.size();
    if (n <= 1) return n == 1 ? 0 : -1;
    std::deque<int>& hist = m_History[((std::uint64_t)StringId(e.Id).Value << 32) | (std::uint32_t)layer];
    const int keep = std::clamp(e.Layers[(size_t)layer].NoRepeat, 0, n - 1);
    while ((int)hist.size() > keep) hist.pop_front();
    int candidates[256];
    int count = 0;
    for (int i = 0; i < n && count < 256; ++i)
        if (std::find(hist.begin(), hist.end(), i) == hist.end()) candidates[count++] = i;
    const int pick = candidates[std::uniform_int_distribution<int>(0, count - 1)(m_Rng)];
    if (keep > 0) {
        hist.push_back(pick);
        while ((int)hist.size() > keep) hist.pop_front();
    }
    return pick;
}

float SoundBank::RandomUniform(float lo, float hi) {
    if (hi <= lo) return lo;
    return std::uniform_real_distribution<float>(lo, hi)(m_Rng);
}

std::string SoundTake::PlayPath(const std::string& resolvedFile) const {
    return Spanned() ? AudioEngine::SpanPath(resolvedFile, SpanStart, SpanEnd) : resolvedFile;
}

std::vector<std::string> SoundBank::AllFiles(bool streamed) const {
    std::set<std::string> files;
    for (const auto& [id, e] : m_Events)
        if (e.Stream == streamed)
            for (const SoundLayer& l : e.Layers)
                for (const SoundTake& t : l.Takes) files.insert(t.PlayPath(t.File));
    return {files.begin(), files.end()};
}

void SoundBank::AssignSpans() {
    std::map<std::string, std::vector<std::pair<float, float>>> regions;
    std::set<std::string> whole;
    for (auto& [id, e] : m_Events)
        for (SoundLayer& l : e.Layers)
            for (SoundTake& t : l.Takes) {
                t.SpanStart = t.SpanEnd = 0.0f;
                if (e.Stream) continue;
                if (t.End > t.Start) regions[t.File].emplace_back(t.Start, t.End);
                else whole.insert(t.File);
            }
    std::map<std::string, std::vector<std::pair<float, float>>> spans;
    for (auto& [file, rs] : regions) {
        if (whole.count(file)) continue;
        std::sort(rs.begin(), rs.end());
        std::vector<std::pair<float, float>>& out = spans[file];
        for (const auto& [a, b] : rs) {
            const float s0 = std::max(0.0f, a - kSpanPad), s1 = b + kSpanPad;
            if (!out.empty() && s0 <= out.back().second + kSpanMergeGap) out.back().second = std::max(out.back().second, s1);
            else out.emplace_back(s0, s1);
        }
    }
    for (auto& [id, e] : m_Events)
        for (SoundLayer& l : e.Layers)
            for (SoundTake& t : l.Takes) {
                const auto it = spans.find(t.File);
                if (it == spans.end() || e.Stream || !(t.End > t.Start)) continue;
                for (const auto& [a, b] : it->second)
                    if (t.Start >= a && t.End <= b) {
                        // The tag prints milliseconds: the span is rounded out to them so the region stays inside.
                        t.SpanStart = std::floor(a * 1000.0f) / 1000.0f;
                        t.SpanEnd = std::ceil(b * 1000.0f) / 1000.0f;
                        break;
                    }
            }
}
