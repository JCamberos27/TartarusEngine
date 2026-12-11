#pragma once

// Shared internals of the audio engine's translation units (AudioEngine, AudioGraph, AudioVoices, AudioReverbBus).
// Not part of the public API: callers use AudioEngine.h.

#include "AudioEngine.h"
#include "AudioStream.h"
#include "AudioVoicePool.h"
#include "ConvolutionReverb.h"
#include "LoudnessMeter.h"
#include "MasterLimiter.h"
#include "miniaudio.h"
#include "AudioAlloc.h"
#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

namespace AudioInternal {

// Fully-decoded PCM data for a preloaded sound (#202), kept in the engine's own output format so
// playing it needs no runtime resample/convert. Shared (#171): every voice playing the clip reads
// this one buffer through a non-owning ma_audio_buffer and holds a reference, so Unload()ing a
// path can never invalidate a voice already playing from it. Each Play() used to deep-copy the
// whole PCM buffer, allocating megabytes per rapid-fire SFX shot.
struct PreloadedClip {
    std::vector<uint8_t> Data;
    ma_format Format = ma_format_unknown;
    ma_uint32 Channels = 0;
    ma_uint32 SampleRate = 0;
    ma_uint64 FrameCount = 0;
};

// The occlusion low-pass: a miniaudio low-pass filter in a node of our own, so a new cutoff is applied (ma_lpf_reinit, which keeps
// the filter's state) by the audio thread itself between two blocks, never under it. The game thread only states the target.
struct OcclusionNode {
    ma_node_base Base;
    ma_lpf Lpf;
    ma_uint32 Rate = 48000;
    std::atomic<double> Target{20000.0};
    double Applied = 20000.0; // audio thread
};

// One slot of the voice pool (AudioVoicePool: the caps, priorities and stealing; its generation tags the handles). The pool is a
// fixed array, and every miniaudio object a voice needs (the sound, the occlusion node, the splitter, the clip's buffer) is a member
// of its slot: starting a voice is an init in place, not an allocation. The pointers are null while the part is not in use.
struct Voice {
    ma_sound SoundStorage;
    ma_sound* Sound = nullptr;                 // non-null while the slot holds a voice
    OcclusionNode LpfStorage;
    OcclusionNode* Lpf = nullptr;              // occlusion low-pass, between the sound and its splitter / bus
    double LpfHz = 0.0;                        // its cutoff target (SetOcclusion skips an update that changes nothing)
    ma_splitter_node SplitStorage;
    ma_splitter_node* Split = nullptr;         // output 0: the bus, output 1: the reverb send (its volume is the send level)
    ma_audio_buffer BufferStorage;
    ma_audio_buffer* Buffer = nullptr;         // non-null only for a voice playing preloaded data (#202)
    std::shared_ptr<const PreloadedClip> Clip; // keeps Buffer's PCM alive past Unload() (#171)
    StreamVoice* Stream = nullptr;             // non-null for a voice playing a file that is opened and decoded on the job system
    bool Looping = false;
    bool Paused = false;                       // stopped by SetPaused(true); resumed, not reaped (#171)
    bool Fading = false;                       // Stop(fade): fading out; its handle no longer resolves, the reap frees it once silent
    ma_uint64 StartAt = 0;                     // a scheduled voice: the engine frame it starts on (miniaudio reports it stopped until then)
    // What the stealing rule hears: the pieces of the voice's gain (the pool's Info.Gain is their product).
    float Volume = 1.0f, Duck = 1.0f, OcclusionGain = 1.0f;
    // A streamed voice's fade over its last milliseconds, applied once its file has been measured (Update).
    float PendingFadeOutMs = 0.0f, Pitch = 1.0f;
    ma_uint64 EffectiveStart = 0;
};

// --- the output graph ----------------------------------------------------------------------------------------------
// sound groups (the mixer buses) -> a meter node each -> the MASTER LIMITER node -> the endpoint, and the two reverb returns -> the limiter.
// All three kinds are pass-through / processing nodes written here; miniaudio sums what is attached to an input bus.

// Taps (the --audio-test, AUDIO_CAPTURE): three equal rings of stereo frames. The reverb nodes add their return at the position the
// limiter is about to write; the limiter writes the other two and advances the count (they run in that order within one graph read).
struct TapRing {
    static constexpr unsigned long long kFrames = 1ull << 19; // 10.9 s at 48 kHz
    std::vector<float> Master, Pre, Wet;                      // kFrames x 2 each
    std::atomic<unsigned long long> Written{0};
    unsigned long long Read = 0;
};

struct MeterNode {
    ma_node_base Base;
    LoudnessMeter* Meter = nullptr;
    ma_uint32 Rate = 48000;
    std::atomic<float> BlockPeak{0.0f};          // the last block's peak (linear), read by a bus ducked under this one
    std::atomic<MeterNode*> DuckSource{nullptr}; // set: this bus ducks under that one
    std::atomic<float> DuckDepthDb{0.0f}, DuckThresholdDb{-36.0f}, DuckRangeDb{18.0f}, DuckAttackMs{8.0f}, DuckReleaseMs{700.0f};
    std::atomic<float> DuckReport{0.0f};         // the reduction now (dB)
    float DuckEnvDb = 0.0f;                      // audio thread
};
struct LimiterNode {
    ma_node_base Base;
    MasterLimiter* Lim = nullptr;
    LoudnessMeter* Master = nullptr;
    std::vector<float> Scratch;
    // Settings from the game thread: written under Lock, picked up by the audio thread when Dirty and the lock is free (it never waits).
    std::mutex Lock;
    LimiterSettings Pending;
    std::atomic<bool> Dirty{false};
    std::atomic<float> LastGrDb{0.0f}, LastGlueGrDb{0.0f};
    std::atomic<float> Gain{1.0f};  // master volume x mute (applied here, ramped per block, not as the node's output bus volume)
    float GainPrev = -1.0f;         // audio thread: the gain at the end of the last block (< 0: none yet)
};

// --- the reverb bus ------------------------------------------------------------------------------------------------
// One node, input bus 0 = every send (miniaudio sums what is attached to an input bus), output bus 0 -> the limiter.
// The game thread states where the reverb is heading (ConvolutionReverb::SetTarget); the audio callback glides there.
struct ReverbNode {
    ma_node_base Base;
    ConvolutionReverb* Verb = nullptr;
    LoudnessMeter* Meter = nullptr;
    std::atomic<float> Return{1.0f};    // linear gain of the wet signal (the reverb return level x the SFX bus volume)
    std::atomic<bool> Enabled{true};
    bool WasEnabled = true;             // audio thread: Enabled at the last callback (the switch-off resets the reverb)
    float PrevGain = -1.0f;             // audio thread: Return at the end of the last block (< 0: none yet)
    std::atomic<std::uint64_t> Callbacks{0};
    std::atomic<double> TotalMicros{0.0}, MaxMicros{0.0};
    std::atomic<int> LastFrames{0};
    std::map<std::string, int> IrIndex; // game thread only: path -> the convolver's index
    std::vector<std::string> IrPaths;   // game thread only: by index
    std::set<std::string> IrFullWarned; // game thread only: paths already warned about for want of a free convolver slot
};

// Everything the engine used to keep in file-level statics. One instance (g_Audio, defined in AudioEngine.cpp).
struct AudioState {
    ma_engine Engine;
    bool Initialized = false;

    std::unordered_map<std::string, std::shared_ptr<const PreloadedClip>> Preloaded;
    // Paths whose decode failed (Load / LoadClip): remembered so the failure is logged once, not on every play. Reload(path) clears one.
    // (A Drive file that is not fetched yet is never remembered: it may arrive.)
    std::set<std::string> LoadFailed;

    Voice Voices[AudioVoicePool::kMaxVoices];
    AudioVoicePool::Pool Pool;
    float ListenerPos[3] = {0.0f, 0.0f, 0.0f};

    std::atomic<TapRing*> Taps{nullptr};
    std::unique_ptr<TapRing> TapStorage;
    bool TapsExternal = false;

    LimiterNode* Limiter = nullptr;
    MeterNode* BusMeters[AudioEngine::kBusCount] = {};

    ReverbNode* Reverbs[2] = {nullptr, nullptr}; // 0: the listener's room, 1: the remote room (a portal voice's own)
    bool ReverbInit = false;
    float ReverbReturn = 1.0f;
    float ReverbGlide = 0.35f;
    bool Offline = false;
    std::map<std::string, std::shared_ptr<const IrData>> IrCache; // game thread

    LoudnessMeter* WetMeter = nullptr;
    LoudnessMeter* BusLoudness[AudioEngine::kBusCount] = {};
    MasterLimiter* LimiterDsp = nullptr;
    LoudnessMeter* MasterMeter = nullptr;
    ma_encoder Encoder;
    bool EncoderOpen = false;

    // #171 - mixer buses: every voice plays through one sound group, whose volume is the bus
    // volume. Master is the engine volume (times the editor's Mute).
    ma_sound_group Buses[AudioEngine::kBusCount];
    bool BusesReady = false;
    float BusVolume[AudioEngine::kBusCount] = {1.0f, 1.0f, 1.0f};
    float MasterVolume = 1.0f;
    bool MutedFlag = false;
    bool EnvMuted = false; // TARTARUS_MUTE=1: a test run on a desktop someone is using - everything mixes as ever, silently
    bool Paused = false;

};

extern AudioState g_Audio;

// The node vtables (defined in AudioGraph.cpp).
extern ma_node_vtable OcclusionVtable, MeterVtable, LimiterVtable, ReverbVtable;

// AudioGraph.cpp
void OcclusionUninit(OcclusionNode& n);
void ApplyMasterVolume(ma_engine& engine);
void UpdateReturnGains();
bool InitNode(ma_node_vtable* vt, ma_node_base* node, const ma_allocation_callbacks* alloc = nullptr);

// AudioVoices.cpp: uninits the voice in a slot and recycles the slot.
void FreeSlot(uint32_t index);
// AudioVoices.cpp: builds and tears down a full pool once, so Play finds every block it needs in the allocator's free lists.
void PrewarmVoices();

} // namespace AudioInternal
