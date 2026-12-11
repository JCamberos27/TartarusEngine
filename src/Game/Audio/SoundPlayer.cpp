#include "SoundPlayer.h"

#include "AudioSpace.h"
#include "Core/Paths.h"

#include <algorithm>
#include <cmath>

namespace {
float DbToLin(float db) { return std::pow(10.0f, db / 20.0f); }
} // namespace

float SoundPlayer::AirCutoffHz(float distance, float airAbsorption) {
    if (airAbsorption <= 0.0f || distance <= 0.0f) return 20000.0f;
    const float halving = 60.0f / airAbsorption;
    return std::clamp(20000.0f * std::pow(0.5f, distance / halving), 1500.0f, 20000.0f);
}

bool SoundPlayer::MakeRoom(int voices, int priority) {
    for (int guard = 0; guard < 256 && AudioEngine::VoiceCount() + voices > MaxVoices; ++guard) {
        size_t victim = m_Instances.size();
        for (size_t i = 0; i < m_Instances.size(); ++i) {
            const Instance& in = m_Instances[i];
            if (in.Priority > priority) continue;
            if (victim == m_Instances.size() || in.Priority < m_Instances[victim].Priority ||
                (in.Priority == m_Instances[victim].Priority && in.Order < m_Instances[victim].Order))
                victim = i;
        }
        if (victim == m_Instances.size()) return false;
        StopInstance(victim, m_Instances[victim].StealFadeMs);
        ++m_Stolen;
    }
    return true;
}

void SoundPlayer::StopInstance(size_t index, float fadeMs) {
    for (Voice& v : m_Instances[index].Voices) AudioEngine::Stop(v.Handle, std::max(fadeMs, 0.0f));
    m_Instances.erase(m_Instances.begin() + (std::ptrdiff_t)index);
}

void SoundPlayer::CapInstances(std::uint64_t capKey, int maxInstances) {
    if (maxInstances <= 0) return;
    for (;;) {
        int count = 0;
        size_t oldest = m_Instances.size();
        for (size_t i = 0; i < m_Instances.size(); ++i)
            if (m_Instances[i].CapKey == capKey) {
                ++count;
                if (oldest == m_Instances.size() || m_Instances[i].Order < m_Instances[oldest].Order) oldest = i;
            }
        if (count < maxInstances) return;
        StopInstance(oldest, m_Instances[oldest].StealFadeMs);
        ++m_Stolen;
    }
}

SoundPlayer::InstanceId SoundPlayer::Play(const std::string& eventId, const Params& p) {
    const SoundEvent* e = m_Bank.Find(eventId);
    if (!e || !AudioEngine::IsInitialized()) return kNone;
    const bool spatial = e->Spatial && p.Positioned;
    const float distance = spatial ? glm::length(p.Position - m_Listener) : 0.0f;
    const NearFar nf = NearFarWeights(*e, distance);
    int wanted = 0;
    for (const SoundLayer& l : e->Layers)
        if (!l.Echo && !(l.Range == SoundRange::Near && nf.Near <= 0.001f) && !(l.Range == SoundRange::Far && nf.Far <= 0.001f)) ++wanted;
    if (wanted == 0) return kNone;
    CapInstances(CapKey(e->Id, false), e->MaxInstances);
    if (!MakeRoom(wanted, e->Priority)) {
        ++m_Dropped;
        return kNone;
    }

    const float pitch = p.Pitch * std::pow(2.0f, m_Bank.RandomUniform(-e->PitchSemitones, e->PitchSemitones) / 12.0f);
    const float gainDb = e->GainDb + p.GainDb + m_Bank.RandomUniform(-e->VolumeDb, e->VolumeDb);
    const std::uint64_t now = AudioEngine::EngineTimeFrames();
    const std::uint64_t start = std::max(p.StartFrame, now);
    const float rate = (float)AudioEngine::SampleRate();
    const float air = spatial ? AirCutoffHz(distance, e->AirAbsorption) : 20000.0f;

    Instance in;
    in.Id = m_NextId++;
    if (m_NextId == kNone) m_NextId = 1;
    in.EventId = e->Id;
    in.CapKey = CapKey(e->Id, false);
    in.Priority = e->Priority;
    in.StealFadeMs = e->StealFadeMs;
    in.Spatial = spatial;
    in.Occlusion = spatial && e->Occlusion;
    in.Loop = e->Loop;
    in.Outdoor = e->Outdoor;
    in.AirAbsorption = e->AirAbsorption;
    in.Position = p.Position;
    in.Order = ++m_Order;

    for (int li = 0; li < (int)e->Layers.size(); ++li) {
        const SoundLayer& l = e->Layers[(size_t)li];
        if (l.Echo) continue;
        const float w = l.Range == SoundRange::Near ? nf.Near : l.Range == SoundRange::Far ? nf.Far : 1.0f;
        if (w <= 0.001f) continue;
        const int ti = m_Bank.PickTake(*e, li);
        if (ti < 0) continue;
        const SoundTake& t = l.Takes[(size_t)ti];
        AudioEngine::VoiceFx fx;
        fx.Pitch = pitch;
        fx.Spatial = spatial;
        fx.Position = p.Position;
        fx.RolloffMode = e->Rolloff;
        fx.MinDistance = e->MinDistance;
        fx.MaxDistance = e->MaxDistance;
        fx.RolloffFactor = e->RolloffFactor;
        fx.ReverbSend = e->ReverbSend;
        fx.Occlusion = (spatial && (e->Occlusion || e->AirAbsorption > 0.0f)) || e->Outdoor;
        fx.Cutoff = e->Outdoor ? std::min(air, IndoorCutoffHz(m_Indoor)) : air;
        if (e->Outdoor) fx.Gain = IndoorGain(m_Indoor);
        fx.StartFrame = start + (std::uint64_t)std::max(0.0f, l.DelayMs * 0.001f * rate);
        fx.RegionStart = t.PlayStart();
        fx.RegionEnd = t.PlayEnd();
        // A scheduled play puts the take's sync point on its time: the voice starts that much earlier, and what of the lead-in
        // is already past is skipped (a play for now, the panel's, keeps the whole take).
        if (t.Sync > 0.0f && p.StartFrame > 0) {
            const double lead = (double)t.Sync / std::max(pitch, 0.01f) * rate;
            const double want = (double)fx.StartFrame - lead;
            if (want >= (double)now) {
                fx.StartFrame = (std::uint64_t)want;
            } else {
                fx.StartFrame = now;
                fx.RegionStart += (float)(((double)now - want) / rate * pitch);
            }
        }
        fx.FadeInMs = l.FadeInMs;
        fx.FadeOutMs = l.FadeOutMs;
        const float lin = DbToLin(gainDb + l.GainDb + t.GainDb) * w;
        const AudioEngine::SoundHandle h = AudioEngine::Play(t.PlayPath(ProjectPaths::Resolve(t.File)), lin, e->Loop, e->Bus, 0.0f, &fx);
        if (h != AudioEngine::InvalidHandle) in.Voices.push_back({h});
    }
    if (in.Voices.empty()) return kNone;
    const InstanceId id = in.Id;
    m_Instances.push_back(std::move(in));
    if (e->Reflections) StartEchoes(*e, spatial ? p.Position : m_Listener, start, DbToLin(gainDb), pitch, m_Space);
    return id;
}

void SoundPlayer::StartEchoes(const SoundEvent& e, const glm::vec3& source, std::uint64_t startFrame, float gain, float pitch,
                              AudioSpace* space) {
    if (!space) return;
    int echoLayer = -1;
    for (int i = 0; i < (int)e.Layers.size(); ++i)
        if (e.Layers[(size_t)i].Echo) echoLayer = i;
    if (echoLayer < 0) return;
    AudioSpace::Tap taps[AudioSpace::kProbeDirs];
    const int n = space->Reflections(source, m_Listener, taps, std::min(e.MaxReflections, AudioSpace::kProbeDirs));
    const SoundLayer& l = e.Layers[(size_t)echoLayer];
    const float rate = (float)AudioEngine::SampleRate();
    const std::uint64_t capKey = CapKey(e.Id, true);
    for (int i = 0; i < n; ++i) {
        CapInstances(capKey, e.MaxEchoInstances);
        if (!MakeRoom(1, e.Priority - 1)) return;
        const int ti = m_Bank.PickTake(e, echoLayer);
        if (ti < 0) return;
        const SoundTake& t = l.Takes[(size_t)ti];
        AudioEngine::VoiceFx fx;
        fx.Pitch = pitch;
        fx.Spatial = true; // placed at the surface for its direction; its level is the path's (below), not the engine's rolloff
        fx.Position = taps[i].Point;
        fx.RolloffMode = AudioEngine::Rolloff::Linear;
        fx.MinDistance = 10000.0f;
        fx.MaxDistance = 10001.0f;
        fx.Occlusion = true;
        fx.Cutoff = AirCutoffHz(taps[i].Path, std::max(e.AirAbsorption, 1.0f));
        fx.StartFrame = startFrame + (std::uint64_t)(taps[i].Delay * rate) + (std::uint64_t)std::max(0.0f, l.DelayMs * 0.001f * rate);
        fx.RegionStart = t.PlayStart();
        fx.RegionEnd = t.PlayEnd();
        fx.FadeInMs = l.FadeInMs;
        fx.FadeOutMs = l.FadeOutMs;
        const float spread = 10.0f / (10.0f + taps[i].Path); // the longer the path, the quieter the echo
        const float lin = gain * DbToLin(e.ReflectionGainDb + l.GainDb + t.GainDb) * spread;
        const AudioEngine::SoundHandle h = AudioEngine::Play(t.PlayPath(ProjectPaths::Resolve(t.File)), lin, false, e.Bus, 0.0f, &fx);
        if (h == AudioEngine::InvalidHandle) continue;
        Instance in;
        in.Id = m_NextId++;
        if (m_NextId == kNone) m_NextId = 1;
        in.EventId = e.Id;
        in.CapKey = capKey;
        in.Priority = e.Priority - 1;
        in.StealFadeMs = e.StealFadeMs;
        in.Position = taps[i].Point;
        in.Order = ++m_Order;
        in.Voices.push_back({h});
        m_Instances.push_back(std::move(in));
    }
}

void SoundPlayer::Stop(InstanceId id, float fadeMs) {
    for (size_t i = 0; i < m_Instances.size(); ++i)
        if (m_Instances[i].Id == id) {
            StopInstance(i, fadeMs < 0.0f ? m_Instances[i].StealFadeMs : fadeMs);
            return;
        }
}

void SoundPlayer::StopAll(float fadeMs) {
    while (!m_Instances.empty()) StopInstance(m_Instances.size() - 1, fadeMs);
}

void SoundPlayer::SetPosition(InstanceId id, const glm::vec3& p) {
    for (Instance& in : m_Instances)
        if (in.Id == id && in.Spatial) {
            in.Position = p;
            for (Voice& v : in.Voices) AudioEngine::SetPosition(v.Handle, p);
        }
}

bool SoundPlayer::IsPlaying(InstanceId id) const {
    for (const Instance& in : m_Instances)
        if (in.Id == id) return true;
    return false;
}

float SoundPlayer::IndoorCutoffHz(float indoor) {
    const float t = std::clamp(indoor, 0.0f, 1.0f);
    return 20000.0f * std::pow(kIndoorCutoffHz / 20000.0f, t);
}

void SoundPlayer::ApplyFilter(Instance& in) {
    const float air = in.Spatial ? AirCutoffHz(glm::length(in.Position - m_Listener), in.AirAbsorption) : 20000.0f;
    float cutoff = std::min(air, in.OccCutoff), gain = in.OccGain;
    if (in.Outdoor) {
        cutoff = std::min(cutoff, IndoorCutoffHz(m_Indoor));
        gain *= IndoorGain(m_Indoor);
    }
    for (Voice& v : in.Voices) AudioEngine::SetOcclusion(v.Handle, cutoff, gain);
}

void SoundPlayer::Update(const glm::vec3& listener, AudioSpace* space, float dt, int occlusionRays) {
    m_Listener = listener;
    m_Space = space;
    // Reap: an instance ends when every voice has.
    for (size_t i = 0; i < m_Instances.size();) {
        Instance& in = m_Instances[i];
        in.Voices.erase(std::remove_if(in.Voices.begin(), in.Voices.end(),
                                       [](const Voice& v) { return !AudioEngine::IsPlaying(v.Handle); }),
                        in.Voices.end());
        if (in.Voices.empty()) m_Instances.erase(m_Instances.begin() + (std::ptrdiff_t)i);
        else ++i;
    }
    // Occlusion: a few rays a frame, round robin over the positioned instances that ask for it. A ray is queued for the
    // physics step's pass and its answer read the frame after; the ones queued last frame are read first (an answer is
    // good for that one frame). One whose pass hasn't run (the game is paused) waits for it.
    for (Instance& in : m_Instances) {
        if (in.WallsTicket == AudioSpace::kNoTicket) continue;
        const int walls = AudioSpace::TakeWalls(in.WallsTicket);
        if (walls == AudioSpace::kWaiting) continue;
        if (walls >= 0) in.Walls = walls;
        in.WallsTicket = AudioSpace::kNoTicket;
    }
    if (space && occlusionRays > 0 && !m_Instances.empty()) {
        int cast = 0;
        for (size_t step = 0; step < m_Instances.size() && cast < occlusionRays; ++step) {
            m_OcclusionCursor = (m_OcclusionCursor + 1) % m_Instances.size();
            Instance& in = m_Instances[m_OcclusionCursor];
            if (!in.Occlusion) continue;
            if (ForcedWalls >= 0) {
                in.Walls = ForcedWalls;
            } else if (in.WallsTicket == AudioSpace::kNoTicket) {
                in.WallsTicket = AudioSpace::QueueWalls(listener, in.Position);
                if (in.WallsTicket == AudioSpace::kNoTicket) in.Walls = AudioSpace::WallsBetween(listener, in.Position); // at once
            }
            ++cast;
        }
    }
    // Smooth toward each instance's target (an eighth of a second), then filter.
    const float k = 1.0f - std::exp(-dt / 0.125f);
    m_Indoor += (std::clamp(IndoorTarget, 0.0f, 1.0f) - m_Indoor) * (1.0f - std::exp(-dt / kIndoorEaseSeconds));
    for (Instance& in : m_Instances) {
        if (!in.Spatial && !in.Outdoor) continue;
        const float g = in.Occlusion ? OcclusionGain(in.Walls) : 1.0f;
        const float c = in.Occlusion ? OcclusionCutoffHz(in.Walls) : 20000.0f;
        in.OccGain += (g - in.OccGain) * k;
        in.OccCutoff += (c - in.OccCutoff) * k;
        ApplyFilter(in);
    }
}
