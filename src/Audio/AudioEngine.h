#pragma once
#include <string>
#include <vector>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <memory>
#include <cstdint>
#include <glm/glm.hpp>
#include "LimiterSettings.h"

// Thin wrapper over miniaudio's ma_engine: loads sounds by path (wav/mp3/flac/ogg) and plays
// them as individually addressable voices.
//
// Every Play() returns a SoundHandle that stays valid until the voice stops (or is stopped) and
// gets reaped by Update(). Handles are generation-tagged: the low bits index a voice slot, the
// high bits carry the generation that slot was handed out at. A handle to a finished voice
// therefore resolves to null rather than addressing whatever sound later recycled that slot, so
// holding a stale handle is harmless — Stop/SetVolume/SetPosition on it are no-ops and
// IsPlaying() returns false.
class AudioEngine {
public:
    using SoundHandle = uint32_t;
    static constexpr SoundHandle InvalidHandle = 0;

    static void Init();
    static void Shutdown();

    // Reaps voices that have finished playing (uninit + free their slot) so repeated Play/Stop
    // cycles don't accumulate ma_sound objects and open streaming file handles. Call once per
    // frame; main.cpp does.
    static void Update();

    // Decodes a sound fully into memory up front (#202) so the first Play() of it has no
    // disk-read/decode hitch — worth it for short SFX/UI sounds, not for music/ambience (which
    // should keep streaming; simply never call Load() on those). Idempotent: a path already
    // preloaded returns true immediately without re-decoding. Returns false if the file doesn't
    // exist or can't be decoded.
    static bool Load(const std::string& path);
    // P-56 (the Play assets warm-up): Load's decode, done on a worker thread ahead of the first Play.
    // PreloadDecodeFormat (main thread): the format Load decodes to. DecodeForPreload (any thread: no engine state):
    // decodes `paths` (as Load takes them); `cancel` stops it between files. AdoptPreloaded (main thread): each decoded
    // clip joins the preload table as Load would have put it there - a path preloaded or reloaded meanwhile keeps its
    // own - and a failure is logged and remembered as Load's. Returns the clips adopted.
    struct PreloadFormat { unsigned Channels = 2, SampleRate = 48000; };
    static PreloadFormat PreloadDecodeFormat();
    struct DecodedSounds; // AudioVoices.cpp
    // `pause`: slept after each file, so a worker sharing the machine with the editor's frames takes its time - unless
    // `hurry` is set by then (something waits on the decode: no breathers left).
    static std::shared_ptr<DecodedSounds> DecodeForPreload(const std::vector<std::string>& paths, PreloadFormat format,
                                                          const std::atomic<bool>* cancel = nullptr,
                                                          std::chrono::microseconds pause = std::chrono::microseconds(0),
                                                          const std::atomic<bool>* hurry = nullptr);
    static int AdoptPreloaded(DecodedSounds& sounds);
    static std::size_t DecodedBytes(const DecodedSounds& sounds); // the decoded PCM it holds
    static int DecodedCount(const DecodedSounds& sounds);         // the files it tried (failures included)
    static bool IsPreloaded(const std::string& path);
    // A span of a file: "<file>#span=<start>-<end>" (seconds). Preloaded under that name, only those frames are decoded (a few steps
    // out of a 30 s footstep take); a region of it then counts from the span's start. SplitSpan gives the file back, and the span
    // when there is one.
    static constexpr const char* kSpanTag = "#span=";
    static std::string SpanPath(const std::string& file, double start, double end);
    static std::string SplitSpan(const std::string& path, double* start = nullptr, double* end = nullptr);
    // Voices share a preloaded sound's decoded data by reference (#171): a reload while one plays is safe, the old PCM
    // lives until the last voice playing it is reaped.
    // Re-decodes a preloaded sound after its file changed on disk (`path` absolute; preloaded
    // entries under a project-relative name match too). Voices already playing keep the old PCM;
    // a failed decode keeps the old copy. False when the sound isn't preloaded (streamed sounds
    // read the file on each Play anyway) or didn't decode.
    static bool Reload(const std::string& path);

    // Starts a voice and returns its handle (InvalidHandle if the engine is down or the file
    // failed to load). Voices start unspatialized — full volume regardless of listener position,
    // which is what UI/one-shot sounds want. Call SetPosition() to turn a voice into a 3D source.
    // #171 - mixer buses (Unity's Audio Mixer groups, fixed set). Every voice plays through one;
    // its volume scales everything on that bus. Values are serialized by index.
    // The game's mix: every voice plays through one bus; ducking pulls Ambience under Weapons.
    enum class Bus { Weapons = 0, Footsteps = 1, Ambience = 2 };
    // #171 - Unity's rolloff modes. Logarithmic = miniaudio's inverse model; Linear fades to silence exactly at maxDistance;
    // Exponential = (d / min)^-rolloff past min: a fixed dB per doubling of distance (6.02 x rolloff), the mix's distance model.
    enum class Rolloff { Logarithmic = 0, Linear = 1, Exponential = 2 };
    static constexpr int kBusCount = 3;
    static void SetBusVolume(Bus bus, float volume);  // 0..1
    static void SetMasterVolume(float volume);        // 0..1, applied on top of every bus
    // Sidechain ducking, on the audio thread: the `source` bus's level pulls the `target` bus down. Reduction = DepthDb x how far
    // the source's block peak is above ThresholdDb (full depth RangeDb above it), smoothed with AttackMs / ReleaseMs.
    struct DuckSettings {
        bool Enabled = false;
        float DepthDb = 8.0f, ThresholdDb = -36.0f, RangeDb = 18.0f, AttackMs = 8.0f, ReleaseMs = 700.0f;
    };
    static void SetDucking(Bus target, Bus source, const DuckSettings& s);
    static float DuckReductionDb(Bus target); // the reduction applied right now (dB, >= 0)

    // startOffsetSeconds > 0 starts the voice that far into the file (skips a lead-in: weapon sounds whose contact
    // transient has to land on an animation frame that is nearer than the file's lead).
    // Per-voice processing built into the voice's node chain when it starts: a send into the reverb bus (0 = none: the voice
    // is not routed through a splitter at all) and a low-pass for occlusion (SetOcclusion drives its cutoff).
    struct VoiceFx {
        float ReverbSend = 0.0f;   // linear level of the voice into the reverb (post fader, post spatialisation)
        bool Occlusion = false;
        float Cutoff = 20000.0f;   // the occlusion low-pass it starts with (Hz), and the gain after it (so the first block is already right)
        float Gain = 1.0f;
        int ReverbBus = 0;         // which reverb the send feeds (see SetReverbSendBus)
        // Set before the voice starts, so its first block is already placed, pitched and ducked (setting them after Play() let
        // the audio thread render a block unspatialised at the voice's full calibrated gain).
        float Pitch = 1.0f;
        float Duck = 1.0f;         // the mix's duck gain (the voice's fader; SetDuck moves it)
        bool Spatial = false;
        glm::vec3 Position{0.0f};
        Rolloff RolloffMode = Rolloff::Logarithmic;
        float MinDistance = 1.0f, MaxDistance = 40.0f;
        float RolloffFactor = 1.0f; // Exponential only
        // Sample-accurate start: the engine frame (EngineTimeFrames) the voice begins on; 0 or a frame already past = at once.
        std::uint64_t StartFrame = 0;
        // A region of a preloaded clip (seconds into the file): one hit out of a multi-hit recording. End 0 = the file's end.
        float RegionStart = 0.0f, RegionEnd = 0.0f;
        float FadeInMs = 0.0f;      // a fade at the start (a region that begins mid-sound starts without a click)
        float FadeOutMs = 0.0f;     // a fade over the region's last milliseconds
        // The voice pool's rank for this voice (0..255, higher = more important). When every slot is taken, or the voice's bus is at its
        // cap, a new voice takes the place of the lowest-priority one (the quietest, then the oldest, among equals), or is itself
        // dropped when it ranks below all of them. -1: the bus's default (gunfire above ambience above footsteps).
        int Priority = -1;
    };
    // A sound that is not preloaded (Load) streams: its file is opened and decoded on the job system (Core/Jobs), never on the calling
    // thread, so the voice is silent for the few milliseconds that takes (Update() submits the work) and ends at once if the file
    // can't be opened. Play does no heap allocation.
    static SoundHandle Play(const std::string& path, float volume = 1.0f, bool loop = false, Bus bus = Bus::Weapons,
                            float startOffsetSeconds = 0.0f, const VoiceFx* fx = nullptr);
    // Occlusion low-pass of a voice that was started with VoiceFx::Occlusion: cutoff in Hz (>= 20000 or <= 0 = open).
    // `gain` (linear) scales the voice after the filter - its dry and its reverb send alike (a portal's loss).
    static void SetOcclusion(SoundHandle handle, float cutoffHz, float gain = 1.0f);
    // Which reverb a voice's send feeds: 0 = the listener's room (the default), 1 = the "remote room" bus (a sound heard through a
    // portal carries its own room's reverb: its params are set separately, SetReverb(p, 1)).
    static void SetReverbSendBus(SoundHandle handle, int bus);

    // The reverb bus: a send every voice with a ReverbSend feeds, one convolution reverb (Audio/ConvolutionReverb, real recorded
    // impulse responses) summed into the output through the master limiter. A space is up to two weighted layers; the DSP glides to
    // what it is told (a change of space is an equal-power crossfade, no clicks), so it is safe to call from the game thread every
    // frame. A layer whose IR cannot be loaded is dropped; with no layers the reverb fades to silence.
    struct ReverbLayerSpec {
        std::string Ir;                // the impulse response file (resolved path)
        float Weight = 1.0f;           // crossfade weight (the layers' weights sum to 1)
        float WetDb = 0.0f;            // return level of this layer (dB)
        float PreDelayMs = 0.0f;
        float HfDampDb = 0.0f;         // attenuation (dB) of a high shelf at 4 kHz on the reverb input
        float LowCutHz = 0.0f;         // high-pass on the reverb input (0 = off)
    };
    struct ReverbSpec {
        int Count = 0;
        ReverbLayerSpec Layers[2];
    };
    // Decodes and prepares an impulse response ahead of its first use (the first SetReverb naming it would otherwise do it on the
    // game thread). False if the file is missing or cannot be decoded.
    static bool PreloadIr(const std::string& path);
    static void SetReverbEnabled(bool enabled, int bus = 0); // bus 1 (the remote room) is off until a portal voice needs it
    static bool ReverbEnabled(int bus = 0);
    static void SetReverb(const ReverbSpec& target, int bus = 0);
    static void SetReverbReturn(float level); // linear gain of the wet signal into the output (times the SFX bus volume)
    static void SetReverbGlide(float seconds); // how long the reverb takes to follow a change of space (the crossfade)
    struct ReverbStats {
        std::uint64_t Callbacks = 0;
        double TotalMicros = 0.0, MaxMicros = 0.0;
        int Frames = 0;            // frames of the last callback
        std::uint64_t WorkerJobs = 0, LateBlocks = 0; // tail blocks run on the worker thread / not finished in time
        double WorkerMicros = 0.0;
        int ActiveConvolvers = 0;
    };
    static ReverbStats GetReverbStats(int bus = 0);
    static void ResetReverbStats();
    // What the reverb is doing now (the editor's Audio panel): the IRs it holds, which run and at what weight.
    struct ReverbInfo {
        int Instances = 0;
        struct Entry { std::string Ir; bool Running = false; float Weight = 0.0f; };
        std::vector<Entry> Entries;
    };
    static ReverbInfo GetReverbInfo(int bus = 0);

    // The master peak limiter: the last node before the output (after every bus and the reverb returns).
    static void SetMasterLimiter(const LimiterSettings& s);
    static LimiterSettings GetMasterLimiter();
    static float TakeLimiterGainReductionDb(); // the deepest gain reduction since the last call (dB, >= 0)
    static float TakeGlueGainReductionDb();    // the glue compressor's, the same way

    // Level meters: the master (after the limiter), each mixer bus, the reverb return. K-weighted loudness and peak.
    enum MeterId { MeterMaster = 0, MeterBusFirst = 1, MeterWet = 1 + kBusCount, MeterCount = 2 + kBusCount };
    struct MeterReading { float PeakDb = -120.0f, MomentaryLufs = -120.0f, ShortTermLufs = -120.0f; };
    static MeterReading GetMeter(int id);
    static int VoiceCount(); // voices that have been started and not yet reaped
    // The voice pool: a fixed number of slots (128), capped in total and per bus, so Play never allocates. A Play with no free slot
    // evicts a voice by VoiceFx::Priority (see there) or returns InvalidHandle. Limits can be lowered (never raised above 128).
    static void SetVoiceLimits(int total, int weapons, int footsteps, int ambience);
    struct VoiceStats {
        int Active = 0, ActiveOnBus[kBusCount] = {}, Streams = 0, MaxVoices = 0;
        std::uint64_t Stolen = 0, Rejected = 0; // voices evicted for a new one / new voices dropped, since start
    };
    static VoiceStats GetVoiceStats();

    // Capture. AUDIO_CAPTURE=<wav path> in the environment records the master output (after the limiter) as a float WAV for the whole
    // session. EnableTaps keeps the last seconds of three streams for DrainTaps (the --audio-test): the master output, the signal
    // entering the limiter (dry + wet) and the reverb returns alone.
    static bool StartCapture(const std::string& wavPath);
    static void StopCapture();
    static void EnableTaps(bool on);
    static size_t DrainTaps(std::vector<float>& master, std::vector<float>& beforeLimiter, std::vector<float>& wet); // appends stereo frames
    static int SampleRate();

    // An engine with no audio device that renders on demand (the --audio-test, unit tests): deterministic and faster than real
    // time. Everything else (voices, buses, the reverb, the limiter) is the same code; the reverb's tail runs inline.
    static void InitOffline(int sampleRate = 48000);
    static void RenderOffline(float* interleavedStereo, int frames);
    static bool IsOffline();

    // All no-ops / false for a stale or invalid handle.
    // Stops a voice. fadeMs > 0 fades it out first (no click) and reaps it once silent; the handle stops resolving at once.
    static void Stop(SoundHandle handle, float fadeMs = 0.0f);
    // The engine's clock in output frames (the time base of VoiceFx::StartFrame).
    static std::uint64_t EngineTimeFrames();
    static void SetVolume(SoundHandle handle, float volume);
    // The mix's duck gain on a voice (linear, on top of its volume), ramped over `seconds` from where it is now.
    static void SetDuck(SoundHandle handle, float gain, float seconds);
    static void SetPitch(SoundHandle handle, float pitch);
    static bool IsPlaying(SoundHandle handle);

    // Placing a voice in the world implicitly enables spatialization on it.
    static void SetPosition(SoundHandle handle, const glm::vec3& position);
    // Distance attenuation for a positioned voice: full volume within minDistance, silent-ish
    // past maxDistance, rolloff shaping the curve between them (miniaudio's inverse model).
    static void SetAttenuation(SoundHandle handle, float minDistance, float maxDistance,
                               float rolloff = 1.0f);
    static void SetRolloff(SoundHandle handle, Rolloff mode, float minDistance, float maxDistance, float factor = 1.0f);
    // Turns positional audio off (2D: no panning, no distance falloff) or back on.
    static void SetSpatial(SoundHandle handle, bool spatial);
    // #171 - Doppler. Unity's Doppler Level (0 = off, 1 = physical): scales the pitch shift from
    // the voice's and the listener's velocities (metres per second, set every frame by the caller).
    static void SetDopplerLevel(SoundHandle handle, float level);
    static void SetVelocity(SoundHandle handle, const glm::vec3& velocity);
    static void SetListenerVelocity(const glm::vec3& velocity);
    // Velocity from two frame positions: zero on the first frame (dt <= 0) and for anything faster
    // than kMaxDopplerSpeed, which is a teleport, not motion, and would otherwise shriek.
    static constexpr float kMaxDopplerSpeed = 100.0f;
    static glm::vec3 FrameVelocity(const glm::vec3& prev, const glm::vec3& cur, float dt) {
        if (dt <= 1e-6f) return glm::vec3(0.0f);
        const glm::vec3 v = (cur - prev) / dt;
        return glm::dot(v, v) > kMaxDopplerSpeed * kMaxDopplerSpeed ? glm::vec3(0.0f) : v;
    }

    // Drives the 3D listener. Called once per frame from the Play-mode camera; while not
    // playing, the listener simply stays wherever it was last put.
    static void SetListener(const glm::vec3& position, const glm::vec3& forward,
                            const glm::vec3& up = glm::vec3(0.0f, 1.0f, 0.0f));

    static void StopAll();

    // Editor Pause / Error Pause (#171): stops every audible voice in place and resumes them
    // from the same position on SetPaused(false). Paused voices aren't reaped by Update(). The
    // Asset Browser preview is unaffected. Idempotent, so it can be driven every frame.
    static void SetPaused(bool paused);

    // Master mute: silences the output without stopping any voice (they keep their playback position).
    static void SetMuted(bool muted);

    static bool IsInitialized();

private:
    AudioEngine() = delete;
};
