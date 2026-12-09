#include "GameAudio.h"

#include "AudioEngine.h"
#include "Camera.h"
#include "Core/Paths.h"
#include "Core/Profiler.h"
#include "Log.h"
#include "World.h"

#include <json.hpp>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <sstream>

using json = nlohmann::json;
namespace fs = std::filesystem;

namespace {
GameAudio* g_Instance = nullptr;

std::string AudioDir() { return ProjectPaths::Resolve("audio"); }

AudioEngine::Bus BusNamed(const std::string& s) {
    if (s == "footsteps") return AudioEngine::Bus::Footsteps;
    if (s == "ambience") return AudioEngine::Bus::Ambience;
    return AudioEngine::Bus::Weapons;
}

float DbToLin(float db) { return std::pow(10.0f, db / 20.0f); }

bool ReadText(const std::string& path, std::string& out) {
    std::ifstream in(fs::u8path(path), std::ios::binary);
    if (!in) return false;
    std::stringstream ss;
    ss << in.rdbuf();
    out = ss.str();
    return true;
}
} // namespace

GameAudio::GameAudio() {
    g_Instance = this;
    ReloadAll();
}

GameAudio::~GameAudio() {
    m_CancelDecode = true;
    if (m_DecodeJob.valid()) m_DecodeJob.wait();
    m_Player.StopAll();
    if (g_Instance == this) g_Instance = nullptr;
}

GameAudio* GameAudio::Get() { return g_Instance; }

void GameAudio::ReloadAll() {
    m_Errors.clear();
    const int n = m_Bank.LoadDirectory((fs::u8path(AudioDir()) / "sounds").u8string(), &m_Errors);
    std::string err;
    if (!m_Space.LoadConfig((fs::u8path(AudioDir()) / "reverb.json").u8string(), err)) m_Errors.push_back(err);
    LoadMix();
    m_Ratings.clear();
    std::string text;
    if (ReadText((fs::u8path(AudioDir()) / "ratings.json").u8string(), text)) {
        try {
            const json j = json::parse(text, nullptr, true, true);
            for (auto it = j.begin(); it != j.end(); ++it)
                m_Ratings[it.key()] = {it.value().value("rating", 0), it.value().value("notes", std::string())};
        } catch (const std::exception& ex) {
            m_Errors.push_back(std::string("ratings.json: ") + ex.what());
        }
    }
    for (const std::string& e : m_Errors) Log::Warn("Audio: " + e);
    Log::Info("Audio: " + std::to_string(n) + " sound events loaded.");
    StartDecode();
    m_SceneLoads = ~0ull; // re-gather the rooms (the presets may have changed)
}

void GameAudio::LoadMix() {
    std::string text;
    if (!ReadText((fs::u8path(AudioDir()) / "mix.json").u8string(), text)) return;
    try {
        const json j = json::parse(text, nullptr, true, true);
        if (j.contains("busGainDb"))
            for (auto it = j["busGainDb"].begin(); it != j["busGainDb"].end(); ++it)
                AudioEngine::SetBusVolume(BusNamed(it.key()), std::min(DbToLin(it.value().get<float>()), 1.0f));
        AudioEngine::SetMasterVolume(std::min(DbToLin(j.value("masterDb", 0.0f)), 1.0f));
        AudioEngine::SetReverbReturn(DbToLin(j.value("reverbReturnDb", 0.0f)));
        if (j.contains("duck")) {
            const json& d = j["duck"];
            AudioEngine::DuckSettings s;
            s.Enabled = d.value("enabled", true);
            s.DepthDb = d.value("depthDb", s.DepthDb);
            s.ThresholdDb = d.value("thresholdDb", s.ThresholdDb);
            s.RangeDb = d.value("rangeDb", s.RangeDb);
            s.AttackMs = d.value("attackMs", s.AttackMs);
            s.ReleaseMs = d.value("releaseMs", s.ReleaseMs);
            AudioEngine::SetDucking(BusNamed(d.value("target", std::string("ambience"))), BusNamed(d.value("source", std::string("weapons"))), s);
        }
        if (j.contains("limiter")) {
            const json& l = j["limiter"];
            LimiterSettings s = AudioEngine::GetMasterLimiter();
            s.Enabled = l.value("enabled", true);
            s.CeilingDb = l.value("ceilingDb", s.CeilingDb);
            s.LookaheadMs = l.value("lookaheadMs", s.LookaheadMs);
            s.ReleaseMs = l.value("releaseMs", s.ReleaseMs);
            AudioEngine::SetMasterLimiter(s);
        }
        m_Player.MaxVoices = j.value("maxVoices", 48);
        if (j.contains("variants"))
            for (auto it = j["variants"].begin(); it != j["variants"].end(); ++it) m_Bank.SelectVariant(it.key(), it.value().get<std::string>());
    } catch (const std::exception& ex) {
        m_Errors.push_back(std::string("mix.json: ") + ex.what());
    }
}

void GameAudio::StartDecode() {
    if (!AudioEngine::IsInitialized()) return;
    if (m_DecodeJob.valid()) {
        m_CancelDecode = true;
        m_DecodeJob.wait();
        m_DecodeJob = {};
    }
    m_CancelDecode = false;
    std::vector<std::string> paths;
    for (const std::string& f : m_Bank.AllFiles(false)) {
        const std::string p = ProjectPaths::Resolve(f);
        if (!AudioEngine::IsPreloaded(p)) paths.push_back(p);
    }
    if (paths.empty()) return;
    const AudioEngine::PreloadFormat fmt = AudioEngine::PreloadDecodeFormat();
    m_Decoding = true;
    m_DecodeJob = std::async(std::launch::async, [paths, fmt, this] { return AudioEngine::DecodeForPreload(paths, fmt, &m_CancelDecode); });
}

// The scan of project/audio's timestamps runs on a worker (a directory walk is ~0.2 ms, too much for the frame twice a second); the
// frame only starts it and, once it is back, compares.
void GameAudio::PollHotReload(float dt) {
    if (m_StampJob.valid()) {
        if (m_StampJob.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
        std::map<std::string, fs::file_time_type> stamps = m_StampJob.get();
        if (m_Stamps.empty()) {
            m_Stamps = std::move(stamps);
        } else if (stamps != m_Stamps) {
            m_Stamps = std::move(stamps);
            Log::Info("Audio: project/audio changed; reloading.");
            ReloadAll();
        }
    }
    m_ReloadPoll -= dt;
    if (m_ReloadPoll > 0.0f) return;
    m_ReloadPoll = 0.5f;
    m_StampJob = std::async(std::launch::async, [dir = AudioDir()] {
        std::map<std::string, fs::file_time_type> stamps;
        std::error_code ec;
        for (const auto& entry : fs::recursive_directory_iterator(fs::u8path(dir), ec)) {
            if (!entry.is_regular_file(ec) || entry.path().extension() != ".json") continue;
            if (entry.path().filename() == "ratings.json") continue; // (written by the panel itself)
            stamps[entry.path().u8string()] = entry.last_write_time(ec);
        }
        return stamps;
    });
}

std::uint64_t GameAudio::FrameFor(double gameTime) const {
    if (m_ClockFrame < 0.0) return 0;
    const double f = m_ClockFrame + (gameTime - m_GameTime) * AudioEngine::SampleRate();
    return f <= 0.0 ? 0 : (std::uint64_t)std::llround(f);
}

SoundPlayer::InstanceId GameAudio::Play(const std::string& eventId, const glm::vec3* position, double at, float gainDb) {
    SoundPlayer::Params p;
    if (position) {
        p.Position = *position;
        p.Positioned = true;
    }
    p.StartFrame = at >= 0.0 ? FrameFor(at) : FrameFor(m_GameTime);
    p.GainDb = gainDb;
    return m_Player.Play(eventId, p);
}

void GameAudio::Update(const FrameIn& in) {
    if (!AudioEngine::IsInitialized()) return;
    // The clock: game time advances by the frame's dt; its engine frame runs on at the sample rate and leans toward the device's
    // own (plus the lookahead) by a twentieth per frame, snapping when it is out by more than the lookahead.
    m_GameTime += std::max(0.0, (double)in.Dt);
    const double rate = AudioEngine::SampleRate();
    const double device = (double)AudioEngine::EngineTimeFrames() + kLookaheadSeconds * rate;
    if (m_ClockFrame < 0.0) m_ClockFrame = device;
    else {
        m_ClockFrame += (double)in.Dt * rate;
        const double drift = device - m_ClockFrame;
        if (std::abs(drift) > kLookaheadSeconds * rate) m_ClockFrame = device;
        else m_ClockFrame += drift * 0.05;
    }

    if (m_Decoding && m_DecodeJob.valid() && m_DecodeJob.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        std::shared_ptr<AudioEngine::DecodedSounds> done = m_DecodeJob.get();
        m_Decoding = false;
        if (done) {
            const int adopted = AudioEngine::AdoptPreloaded(*done);
            Log::Info("Audio: " + std::to_string(adopted) + " sounds decoded.");
        }
    }
    PollHotReload(in.Dt);

    if (in.Listener) {
        PROFILE_SCOPE("Audio Listener");
        m_ListenerPos = in.Listener->Position;
        m_ListenerFwd = in.Listener->Front();
        AudioEngine::SetListener(in.Listener->Position, in.Listener->Front(), in.Listener->Up());
    }
    if (in.World && (in.World->SceneLoads != m_SceneLoads || in.ScenePath != m_ScenePath)) {
        m_SceneLoads = in.World->SceneLoads;
        m_ScenePath = in.ScenePath;
        m_Space.OnScene(*in.World, fs::u8path(in.ScenePath).stem().u8string());
    }
    if (m_WasPlaying && !in.Playing) m_Player.StopAll(30.0f); // Stop: the game's sounds end with it
    m_WasPlaying = in.Playing;

    m_Space.Update(m_ListenerPos, 2);
    m_Player.Update(m_ListenerPos, &m_Space, in.Dt, 8);
}

void GameAudio::SaveRatings() {
    json j = json::object();
    for (const auto& [id, r] : m_Ratings)
        if (r.Stars > 0 || !r.Notes.empty()) j[id] = {{"rating", r.Stars}, {"notes", r.Notes}};
    std::ofstream out(fs::u8path(AudioDir()) / "ratings.json", std::ios::binary);
    out << j.dump(2) << "\n";
}

void GameAudio::SaveVariantSelection() {
    const fs::path path = fs::u8path(AudioDir()) / "mix.json";
    std::string text;
    json j = json::object();
    if (ReadText(path.u8string(), text)) {
        try {
            j = json::parse(text, nullptr, true, true);
        } catch (...) {
            return; // (never overwrite a file we cannot read back)
        }
    }
    for (const auto& [base, v] : m_Bank.SelectedVariants()) j["variants"][base] = v;
    std::ofstream out(path, std::ios::binary);
    out << j.dump(2) << "\n";
}
