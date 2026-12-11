#include "AudioEngineInternal.h"
#include "Log.h"
#include "AssetDatabase.h"
#include "Core/Paths.h"
#include "Resampler.h"
#include "AudioAlloc.h"
#include <algorithm>
#include <chrono>
#include <thread>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>

using namespace AudioInternal;

namespace {
constexpr uint32_t kIndexBits = 16;
constexpr uint32_t kIndexMask = (1u << kIndexBits) - 1u;

AudioEngine::SoundHandle MakeHandle(uint32_t index, uint16_t generation) {
    return (static_cast<uint32_t>(generation) << kIndexBits) | (index & kIndexMask);
}

// Resolves a handle to its ma_sound, or null if the handle is invalid, stale (the slot has since
// been recycled), or points at a slot whose voice has already been reaped.
ma_sound* Resolve(AudioEngine::SoundHandle handle) {
    if (handle == AudioEngine::InvalidHandle) return nullptr;
    uint32_t index = handle & kIndexMask;
    uint16_t generation = static_cast<uint16_t>(handle >> kIndexBits);
    if (index >= AudioVoicePool::kMaxVoices) return nullptr;
    Voice& voice = g_Audio.Voices[index];
    if (!voice.Sound || voice.Fading || !g_Audio.Pool.Used(index) || g_Audio.Pool.Generation(index) != generation) return nullptr;
    return voice.Sound;
}

AudioVoicePool::Falloff FalloffOf(AudioEngine::Rolloff mode) {
    return mode == AudioEngine::Rolloff::Linear        ? AudioVoicePool::Falloff::Linear
           : mode == AudioEngine::Rolloff::Exponential ? AudioVoicePool::Falloff::Exponential
                                                       : AudioVoicePool::Falloff::Inverse;
}

// The pool's view of a voice's gain after one of its parts changed.
void SyncGain(uint32_t index) {
    Voice& v = g_Audio.Voices[index];
    if (AudioVoicePool::Info* info = g_Audio.Pool.Get(index)) info->Gain = v.Volume * v.Duck * v.OcclusionGain;
}

void ApplyRolloff(ma_sound* sound, AudioEngine::Rolloff mode, float minDistance, float maxDistance, float factor) {
    minDistance = std::max(minDistance, 0.01f);
    maxDistance = std::max(maxDistance, minDistance + 0.01f);
    ma_sound_set_attenuation_model(sound, mode == AudioEngine::Rolloff::Linear        ? ma_attenuation_model_linear
                                          : mode == AudioEngine::Rolloff::Exponential ? ma_attenuation_model_exponential
                                                                                      : ma_attenuation_model_inverse);
    ma_sound_set_min_distance(sound, minDistance);
    ma_sound_set_max_distance(sound, maxDistance);
    ma_sound_set_rolloff(sound, mode == AudioEngine::Rolloff::Exponential ? std::max(factor, 0.0f) : 1.0f);
}
} // namespace

namespace AudioInternal {

void FreeSlot(uint32_t index) {
    Voice& voice = g_Audio.Voices[index];
    if (!voice.Sound) return;
    ma_sound_stop(voice.Sound);
    ma_sound_uninit(voice.Sound);
    voice.Sound = nullptr;
    if (voice.Split) { // after the sound: nothing feeds them any more
        ma_splitter_node_uninit(voice.Split, AudioAlloc::Callbacks());
        voice.Split = nullptr;
    }
    if (voice.Lpf) {
        OcclusionUninit(*voice.Lpf);
        voice.Lpf = nullptr;
    }
    if (voice.Buffer) {
        ma_audio_buffer_uninit(voice.Buffer);
        voice.Buffer = nullptr;
    }
    if (voice.Stream) { // the sound that read it is gone: the slot goes back once its job lets go
        StreamRelease(voice.Stream);
        voice.Stream = nullptr;
    }
    voice.Clip.reset();
    voice.Paused = false;
    voice.Fading = false;
    voice.StartAt = 0;
    voice.PendingFadeOutMs = 0.0f;
    // The pool bumps the slot's generation here, which invalidates every outstanding handle to it the moment its sound goes away.
    g_Audio.Pool.Release(index);
}

} // namespace AudioInternal

namespace {
// `path` decoded whole into the engine's own output format/rate (PreloadDecodeFormat), so playing a preloaded clip
// needs no per-instance resample - just a straight PCM copy into a fresh ma_audio_buffer. Null when it won't decode.
// No engine state: safe on any thread.
// Decoded at the file's own rate, then converted to the engine's with the windowed-sinc Resampler (miniaudio's own converter is
// linear: a 96 kHz recording would fold its ultrasonic content back into the audible band).
// A path may name a span of its file ("<file>#span=<start>-<end>", seconds: AudioEngine::SpanPath): only those frames are decoded.
std::shared_ptr<PreloadedClip> DecodeClip(const std::string& path, AudioEngine::PreloadFormat format) {
    double spanStart = 0.0, spanEnd = 0.0;
    const std::string file = AudioEngine::SplitSpan(path, &spanStart, &spanEnd);
    ma_decoder_config config = ma_decoder_config_init(ma_format_f32, format.Channels, 0); // 0: the file's own rate
    ma_decoder decoder;
    if (ma_decoder_init_file(file.c_str(), &config, &decoder) != MA_SUCCESS) return nullptr;
    const ma_uint32 srcRate = decoder.outputSampleRate;
    ma_uint64 left = ~(ma_uint64)0;
    if (spanEnd > spanStart) {
        if (ma_decoder_seek_to_pcm_frame(&decoder, (ma_uint64)(spanStart * srcRate)) != MA_SUCCESS) {
            ma_decoder_uninit(&decoder);
            return nullptr;
        }
        left = (ma_uint64)std::ceil((spanEnd - spanStart) * srcRate);
    }
    std::vector<float> pcm;
    std::vector<float> block(4096 * (size_t)format.Channels);
    while (left > 0) {
        ma_uint64 got = 0;
        ma_decoder_read_pcm_frames(&decoder, block.data(), std::min<ma_uint64>(4096, left), &got);
        if (got == 0) break;
        pcm.insert(pcm.end(), block.begin(), block.begin() + (size_t)got * format.Channels);
        left -= got;
        if (got < 4096 && left > 0) break;
    }
    ma_decoder_uninit(&decoder);
    if (pcm.empty()) return nullptr;
    if (srcRate != format.SampleRate) pcm = Resampler::Convert(pcm, (int)format.Channels, (int)srcRate, (int)format.SampleRate);
    auto clip = std::make_shared<PreloadedClip>();
    clip->Format = ma_format_f32;
    clip->Channels = format.Channels;
    clip->SampleRate = format.SampleRate;
    clip->FrameCount = pcm.size() / format.Channels;
    const uint8_t* begin = reinterpret_cast<const uint8_t*>(pcm.data());
    clip->Data.assign(begin, begin + pcm.size() * sizeof(float));
    return clip;
}

// Load's failure: logged and remembered (Reload(path) lifts it) - unless it is a Drive file not fetched yet, which the
// asset scan's warning already counts.
void NoteLoadFailed(const std::string& path) {
    if (AssetDatabase::IsUnfetchedExternal(AudioEngine::SplitSpan(path))) return;
    Log::Error("Audio: failed to preload '" + path + "'.", LogContext::Asset(path));
    g_Audio.LoadFailed.insert(path);
}
} // namespace

std::string AudioEngine::SpanPath(const std::string& file, double start, double end) {
    char buf[64];
    std::snprintf(buf, sizeof buf, "%s%.3f-%.3f", kSpanTag, start, end);
    return file + buf;
}

std::string AudioEngine::SplitSpan(const std::string& path, double* start, double* end) {
    const size_t at = path.rfind(kSpanTag);
    if (at == std::string::npos) return path;
    const char* p = path.c_str() + at + std::strlen(kSpanTag);
    char* dash = nullptr;
    const double a = std::strtod(p, &dash);
    if (dash == p || *dash != '-') return path;
    char* tail = nullptr;
    const double b = std::strtod(dash + 1, &tail);
    if (tail == dash + 1 || *tail != 0 || !(b > a) || a < 0.0) return path;
    if (start) *start = a;
    if (end) *end = b;
    return path.substr(0, at);
}

struct AudioEngine::DecodedSounds {
    std::vector<std::pair<std::string, std::shared_ptr<PreloadedClip>>> Clips; // null: the file wouldn't decode
};

AudioEngine::PreloadFormat AudioEngine::PreloadDecodeFormat() {
    PreloadFormat f;
    if (g_Audio.Initialized) {
        f.Channels = ma_engine_get_channels(&g_Audio.Engine);
        f.SampleRate = ma_engine_get_sample_rate(&g_Audio.Engine);
    }
    return f;
}

std::shared_ptr<AudioEngine::DecodedSounds> AudioEngine::DecodeForPreload(const std::vector<std::string>& paths,
                                                                          PreloadFormat format, const std::atomic<bool>* cancel,
                                                                          std::chrono::microseconds pause, const std::atomic<bool>* hurry) {
    auto out = std::make_shared<DecodedSounds>();
    out->Clips.reserve(paths.size());
    for (const std::string& p : paths) {
        if (cancel && cancel->load(std::memory_order_relaxed)) break;
        out->Clips.emplace_back(p, DecodeClip(p, format));
        if (pause.count() > 0 && !(hurry && hurry->load(std::memory_order_relaxed)))
            std::this_thread::sleep_for(pause); // a breather between files for the frames it overlaps (none once waited on)
    }
    return out;
}

int AudioEngine::AdoptPreloaded(DecodedSounds& sounds) {
    int adopted = 0;
    for (auto& [path, clip] : sounds.Clips) {
        if (g_Audio.Preloaded.count(path) || g_Audio.LoadFailed.count(path)) continue; // Load or Reload got there first
        if (!clip) { NoteLoadFailed(path); continue; }
        g_Audio.Preloaded.emplace(path, std::move(clip));
        ++adopted;
    }
    sounds.Clips.clear();
    return adopted;
}

std::size_t AudioEngine::DecodedBytes(const DecodedSounds& sounds) {
    std::size_t n = 0;
    for (const auto& [path, clip] : sounds.Clips)
        if (clip) n += clip->Data.size();
    return n;
}

int AudioEngine::DecodedCount(const DecodedSounds& sounds) { return (int)sounds.Clips.size(); }

bool AudioEngine::IsPreloaded(const std::string& path) { return g_Audio.Preloaded.count(path) != 0; }

bool AudioEngine::Load(const std::string& path) {
    if (g_Audio.Preloaded.find(path) != g_Audio.Preloaded.end()) return true; // already preloaded
    if (g_Audio.LoadFailed.count(path)) return false;                    // failed before (logged then); Reload(path) lifts it
    std::shared_ptr<PreloadedClip> clip = DecodeClip(path, PreloadDecodeFormat());
    if (!clip) {
        NoteLoadFailed(path);
        return false;
    }
    g_Audio.Preloaded.emplace(path, std::move(clip));
    return true;
}

bool AudioEngine::Reload(const std::string& path) {
    namespace fs = std::filesystem;
    const fs::path changed = fs::u8path(path).lexically_normal();
    auto same = [&](const std::string& key) { return key == path || fs::u8path(ProjectPaths::Resolve(key)).lexically_normal() == changed; };
    // a fixed file gets another chance: forget its remembered failures (decode, editor clip, impulse response, no-slot index)
    for (auto it = g_Audio.LoadFailed.begin(); it != g_Audio.LoadFailed.end();) it = same(*it) ? g_Audio.LoadFailed.erase(it) : std::next(it);
    for (auto it = g_Audio.IrCache.begin(); it != g_Audio.IrCache.end();) it = same(it->first) ? g_Audio.IrCache.erase(it) : std::next(it);
    for (ReverbNode* r : g_Audio.Reverbs)
        if (r)
            for (auto it = r->IrIndex.begin(); it != r->IrIndex.end();) it = (it->second < 0 && same(it->first)) ? r->IrIndex.erase(it) : std::next(it);
    std::vector<std::string> keys;
    for (const auto& [key, clip] : g_Audio.Preloaded)
        if (key == path || fs::u8path(ProjectPaths::Resolve(key)).lexically_normal() == changed) keys.push_back(key);
    bool reloaded = false;
    for (const std::string& key : keys) {
        const std::shared_ptr<const PreloadedClip> previous = g_Audio.Preloaded[key];
        g_Audio.Preloaded.erase(key);
        if (Load(key)) reloaded = true;
        else g_Audio.Preloaded[key] = previous;
    }
    return reloaded;
}

namespace {
// The occlusion low-pass node and the reverb splitter of a voice, built in the slot's own storage. Shared by Play and the prewarm.
// Returns the node the chain ends in (the sound itself when neither was asked for).
ma_node* BuildChain(Voice& v, ma_sound_group* group, bool occlusion, float cutoff, float occlusionGain, float reverbSend, int reverbBus) {
    ma_node* tail = v.Sound;
    const ma_uint32 sr = ma_engine_get_sample_rate(&g_Audio.Engine);
    if (occlusion) {
        OcclusionNode* n = &v.LpfStorage;
        const double hz = std::clamp((double)cutoff, 80.0, 20000.0);
        const ma_lpf_config lc = ma_lpf_config_init(ma_format_f32, 2, sr, hz, 2);
        if (ma_lpf_init(&lc, AudioAlloc::Callbacks(), &n->Lpf) == MA_SUCCESS) {
            n->Rate = sr;
            n->Target.store(hz);
            n->Applied = hz;
            if (InitNode(&OcclusionVtable, &n->Base, AudioAlloc::Callbacks())) {
                ma_node_set_output_bus_volume(&n->Base, 0, std::max(occlusionGain, 0.0f));
                ma_node_attach_output_bus(tail, 0, &n->Base, 0);
                tail = &n->Base;
                v.Lpf = n;
                v.LpfHz = hz;
            } else {
                ma_lpf_uninit(&n->Lpf, AudioAlloc::Callbacks());
            }
        }
    }
    if (reverbSend > 0.0f && g_Audio.Reverbs[0]) {
        ma_splitter_node* n = &v.SplitStorage;
        ma_splitter_node_config sc = ma_splitter_node_config_init(2);
        if (ma_splitter_node_init(ma_engine_get_node_graph(&g_Audio.Engine), &sc, AudioAlloc::Callbacks(), n) == MA_SUCCESS) {
            ma_node_attach_output_bus(tail, 0, n, 0);
            ma_node_attach_output_bus(n, 0, group, 0);
            ma_node_attach_output_bus(n, 1, &g_Audio.Reverbs[reverbBus == 1 && g_Audio.Reverbs[1] ? 1 : 0]->Base, 0);
            ma_node_set_output_bus_volume(n, 1, reverbSend);
            tail = n;
            v.Split = n;
        }
    }
    if (v.Lpf && !v.Split) ma_node_attach_output_bus(&v.Lpf->Base, 0, group, 0);
    return tail;
}

void DropChain(Voice& v) {
    if (v.Split) {
        ma_splitter_node_uninit(v.Split, AudioAlloc::Callbacks());
        v.Split = nullptr;
    }
    if (v.Lpf) {
        OcclusionUninit(*v.Lpf);
        v.Lpf = nullptr;
    }
}

bool g_WarnedStreams = false;
} // namespace

AudioEngine::SoundHandle AudioEngine::Play(const std::string& path, float volume, bool loop, Bus bus, float startOffsetSeconds, const VoiceFx* fx) {
    if (!g_Audio.Initialized) return InvalidHandle;
    const int busIndex = std::clamp((int)bus, 0, kBusCount - 1);
    ma_sound_group* group = g_Audio.BusesReady ? &g_Audio.Buses[busIndex] : nullptr;

    const auto cached = g_Audio.Preloaded.find(path);
    const bool preloaded = cached != g_Audio.Preloaded.end();
    if (!preloaded && (path.find(kSpanTag) != std::string::npos || (fx && (fx->RegionStart > 0.0f || fx->RegionEnd > 0.0f)))) {
        // A span or a region plays from decoded PCM only: not decoded yet (the preload is still running), the voice is skipped
        // rather than streaming the whole file it is a piece of.
        return InvalidHandle;
    }

    // What the pool judges this voice by, and its verdict: a free slot, a voice to evict, or no slot for it.
    AudioVoicePool::Info info;
    info.Bus = (std::uint8_t)busIndex;
    info.Priority = fx && fx->Priority >= 0 ? (std::uint8_t)std::min(fx->Priority, 255) : AudioVoicePool::DefaultPriority(busIndex);
    info.Looping = loop;
    info.Gain = volume * (fx ? std::max(fx->Duck, 0.0f) : 1.0f) * (fx && fx->Occlusion ? std::max(fx->Gain, 0.0f) : 1.0f);
    if (fx && fx->Spatial) {
        info.Spatial = true;
        info.Position[0] = fx->Position.x;
        info.Position[1] = fx->Position.y;
        info.Position[2] = fx->Position.z;
        info.MinDistance = std::max(fx->MinDistance, 0.01f);
        info.MaxDistance = std::max(fx->MaxDistance, info.MinDistance + 0.01f);
        info.Rolloff = fx->RolloffMode == Rolloff::Exponential ? std::max(fx->RolloffFactor, 0.0f) : 1.0f;
        info.Model = FalloffOf(fx->RolloffMode);
    }
    const AudioVoicePool::Pool::Decision decision = g_Audio.Pool.Decide(info, g_Audio.ListenerPos);
    if (decision.V == AudioVoicePool::Pool::Verdict::Reject) {
        g_Audio.Pool.NoteRejected();
        return InvalidHandle;
    }
    // A streamed sound takes a stream slot first (nothing is evicted for a voice that cannot start).
    StreamVoice* stream = nullptr;
    if (!preloaded) {
        stream = StreamAcquire(path.c_str(), path.size(), loop, startOffsetSeconds, ma_engine_get_channels(&g_Audio.Engine),
                               ma_engine_get_sample_rate(&g_Audio.Engine), fx && fx->FadeOutMs > 0.0f && !loop);
        if (!stream) {
            if (!g_WarnedStreams) {
                g_WarnedStreams = true;
                Log::Warn("Audio: no free stream slot (or the path is too long); '" + path + "' was skipped.", LogContext::Asset(path));
            }
            g_Audio.Pool.NoteRejected();
            return InvalidHandle;
        }
    }
    if (decision.V == AudioVoicePool::Pool::Verdict::Steal) {
        FreeSlot(decision.Slot);
        g_Audio.Pool.NoteStolen();
    }
    const uint32_t index = decision.Slot;
    Voice& v = g_Audio.Voices[index];
    ma_sound* sound = &v.SoundStorage;
    auto fail = [&] {
        if (stream) StreamRelease(stream);
        v.Clip.reset();
        return InvalidHandle;
    };

    if (preloaded) {
        // Preloaded (#202): play the already-decoded PCM instead of re-decoding from disk on
        // every Play(). The non-owning ma_audio_buffer_init reads the shared clip in place; the
        // voice's Clip reference (#171) keeps that storage alive even if the cache entry is
        // Unload()ed mid-playback.
        v.Clip = cached->second;
        const PreloadedClip& clip = *v.Clip;
        // A region: the buffer reads just those frames of the shared PCM (no copy).
        ma_uint64 f0 = 0, f1 = clip.FrameCount;
        if (fx && (fx->RegionStart > 0.0f || fx->RegionEnd > 0.0f)) {
            f0 = std::min<ma_uint64>((ma_uint64)std::max(0.0, (double)fx->RegionStart * clip.SampleRate), clip.FrameCount);
            if (fx->RegionEnd > fx->RegionStart) f1 = std::clamp<ma_uint64>((ma_uint64)((double)fx->RegionEnd * clip.SampleRate), f0, clip.FrameCount);
        }
        const size_t frameBytes = (size_t)clip.Channels * ma_get_bytes_per_sample(clip.Format);
        ma_audio_buffer_config config = ma_audio_buffer_config_init(
            clip.Format, clip.Channels, f1 - f0, clip.Data.data() + f0 * frameBytes, nullptr);
        config.allocationCallbacks = *AudioAlloc::Callbacks();
        if (ma_audio_buffer_init(&config, &v.BufferStorage) != MA_SUCCESS) {
            Log::Error("Audio: failed to instantiate preloaded '" + path + "'.", LogContext::Asset(path));
            return fail();
        }
        if (ma_sound_init_from_data_source(&g_Audio.Engine, (ma_data_source*)&v.BufferStorage, 0, group, sound) != MA_SUCCESS) {
            Log::Error("Audio: failed to play preloaded '" + path + "'.", LogContext::Asset(path));
            ma_audio_buffer_uninit(&v.BufferStorage);
            return fail();
        }
        v.Buffer = &v.BufferStorage;
    } else {
        // Not preloaded: a stream. The file is opened and decoded on the job system (AudioStream); the voice is silent until that has
        // happened, and ends if the file can't be opened.
        if (ma_sound_init_from_data_source(&g_Audio.Engine, (ma_data_source*)&stream->Base, 0, group, sound) != MA_SUCCESS) {
            Log::Error("Audio: failed to start streaming '" + path + "'.", LogContext::Asset(path));
            return fail();
        }
    }
    v.Sound = sound;

    if (!stream) ma_sound_set_looping(sound, loop ? MA_TRUE : MA_FALSE); // (a stream loops in its own ring)
    ma_sound_set_volume(sound, volume);
    // Off until someone calls SetPosition (or the fx place it): an unpositioned voice would otherwise sit at the
    // origin and get attenuated against the listener, which is wrong for UI and preview sounds.
    ma_sound_set_spatialization_enabled(sound, MA_FALSE);
    ma_uint64 startAt = 0;
    ma_uint64 effectiveStart = 0;
    if (fx) {
        ma_sound_set_pitch(sound, fx->Pitch);
        const float duck = std::max(fx->Duck, 0.0f);
        if (fx->FadeInMs > 0.0f) ma_sound_set_fade_in_milliseconds(sound, 0.0f, duck, (ma_uint64)fx->FadeInMs);
        else if (duck != 1.0f) ma_sound_set_fade_in_pcm_frames(sound, duck, duck, 0);
        const ma_uint64 now = ma_engine_get_time_in_pcm_frames(&g_Audio.Engine);
        const ma_uint64 start = fx->StartFrame > now ? fx->StartFrame : now;
        effectiveStart = start;
        if (fx->StartFrame > now) {
            ma_sound_set_start_time_in_pcm_frames(sound, start);
            startAt = start;
        }
        // The fade over a voice's last milliseconds: a stop time with a fade, in engine frames (the clip's length over its pitch).
        // A stream's length is known once its file is open: Update applies it then.
        if (fx->FadeOutMs > 0.0f && !loop && !stream) {
            ma_uint64 len = 0;
            ma_uint32 rate = 0;
            if (ma_sound_get_length_in_pcm_frames(sound, &len) == MA_SUCCESS &&
                ma_sound_get_data_format(sound, nullptr, nullptr, &rate, nullptr, 0) == MA_SUCCESS && rate > 0 && len > 0) {
                const double engineRate = ma_engine_get_sample_rate(&g_Audio.Engine);
                const double out = (double)len / rate * engineRate / std::max(fx->Pitch, 0.01f);
                const ma_uint64 fade = std::min<ma_uint64>((ma_uint64)(fx->FadeOutMs * 0.001 * engineRate), (ma_uint64)out);
                ma_sound_set_stop_time_with_fade_in_pcm_frames(sound, start + (ma_uint64)out, fade);
            }
        }
        if (fx->Spatial) {
            ma_sound_set_spatialization_enabled(sound, MA_TRUE);
            ma_sound_set_position(sound, fx->Position.x, fx->Position.y, fx->Position.z);
            ApplyRolloff(sound, fx->RolloffMode, fx->MinDistance, fx->MaxDistance, fx->RolloffFactor);
        }
    }
    if (startOffsetSeconds > 0.0f && !stream) { // (a stream seeks in its open job)
        ma_uint32 sampleRate = 0;
        if (ma_sound_get_data_format(sound, nullptr, nullptr, &sampleRate, nullptr, 0) == MA_SUCCESS && sampleRate > 0)
            ma_sound_seek_to_pcm_frame(sound, (ma_uint64)(startOffsetSeconds * (float)sampleRate));
    }
    // The node chain: sound -> [occlusion low-pass] -> [splitter: bus | reverb send]. Built before the voice starts, so its first
    // block already goes through it. A failure leaves the voice on the plain path.
    v.Lpf = nullptr;
    v.LpfHz = 0.0;
    v.Split = nullptr;
    if (fx && group && ma_engine_get_channels(&g_Audio.Engine) == 2)
        BuildChain(v, group, fx->Occlusion, fx->Cutoff, fx->Gain, fx->ReverbSend, fx->ReverbBus);
    if (ma_sound_start(sound) != MA_SUCCESS) {
        Log::Error("Audio: failed to start sound '" + path + "'.", LogContext::Asset(path));
        ma_sound_uninit(sound);
        v.Sound = nullptr;
        DropChain(v);
        if (v.Buffer) { // (a preloaded clip's buffer, after the sound that read it)
            ma_audio_buffer_uninit(v.Buffer);
            v.Buffer = nullptr;
        }
        return fail();
    }

    v.Stream = stream;
    v.Looping = loop;
    v.StartAt = startAt;
    v.Paused = false;
    v.Fading = false;
    v.Volume = volume;
    v.Duck = fx ? std::max(fx->Duck, 0.0f) : 1.0f;
    v.OcclusionGain = fx && fx->Occlusion ? std::max(fx->Gain, 0.0f) : 1.0f;
    v.Pitch = fx ? fx->Pitch : 1.0f;
    v.EffectiveStart = effectiveStart;
    v.PendingFadeOutMs = stream && fx && fx->FadeOutMs > 0.0f && !loop ? fx->FadeOutMs : 0.0f;
    const std::uint16_t generation = g_Audio.Pool.Occupy(index, info);
    return MakeHandle(index, generation);
}

void AudioEngine::SetReverbSendBus(SoundHandle handle, int bus) {
    if (!Resolve(handle)) return;
    Voice& v = g_Audio.Voices[handle & kIndexMask];
    ReverbNode* r = g_Audio.Reverbs[bus == 1 ? 1 : 0];
    if (v.Split && r) ma_node_attach_output_bus(v.Split, 1, &r->Base, 0);
}

void AudioEngine::SetOcclusion(SoundHandle handle, float cutoffHz, float gain) {
    if (!Resolve(handle)) return;
    Voice& v = g_Audio.Voices[handle & kIndexMask];
    if (!v.Lpf) return;
    ma_node_set_output_bus_volume(&v.Lpf->Base, 0, std::max(gain, 0.0f));
    v.OcclusionGain = std::max(gain, 0.0f);
    SyncGain(handle & kIndexMask);
    const double hz = (cutoffHz <= 0.0f || cutoffHz >= 20000.0f) ? 20000.0 : std::max(80.0, (double)cutoffHz);
    // Only when the cutoff really moves (half a percent is inaudible). The audio thread applies the target itself, between blocks.
    if (std::abs(hz - v.LpfHz) <= v.LpfHz * 0.005) return;
    v.LpfHz = hz;
    v.Lpf->Target.store(hz, std::memory_order_relaxed);
}

int AudioEngine::VoiceCount() { return (int)g_Audio.Pool.Active(); }

void AudioEngine::SetVoiceLimits(int total, int weapons, int footsteps, int ambience) {
    AudioVoicePool::Limits l;
    l.Total = (std::uint32_t)std::max(total, 1);
    l.PerBus[0] = (std::uint32_t)std::max(weapons, 0);
    l.PerBus[1] = (std::uint32_t)std::max(footsteps, 0);
    l.PerBus[2] = (std::uint32_t)std::max(ambience, 0);
    g_Audio.Pool.SetLimits(l); // a lowered cap takes effect as voices end or are stolen for new ones
}

AudioEngine::VoiceStats AudioEngine::GetVoiceStats() {
    VoiceStats s;
    s.Active = (int)g_Audio.Pool.Active();
    for (int b = 0; b < kBusCount; ++b) s.ActiveOnBus[b] = (int)g_Audio.Pool.ActiveOnBus(b);
    s.Stolen = g_Audio.Pool.Stolen();
    s.Rejected = g_Audio.Pool.Rejected();
    s.Streams = StreamsInUse();
    s.MaxVoices = (int)g_Audio.Pool.GetLimits().Total;
    return s;
}

void AudioEngine::Stop(SoundHandle handle, float fadeMs) {
    ma_sound* sound = Resolve(handle);
    if (!sound) return;
    if (fadeMs <= 0.0f || !IsPlaying(handle)) {
        FreeSlot(handle & kIndexMask);
        return;
    }
    ma_sound_stop_with_fade_in_milliseconds(sound, (ma_uint64)fadeMs);
    g_Audio.Voices[handle & kIndexMask].Fading = true; // Update() frees it once the fade has stopped it
    if (AudioVoicePool::Info* info = g_Audio.Pool.Get(handle & kIndexMask)) { // on its way out: the first to give way
        info->Priority = 0;
        info->Gain = 0.0f;
    }
}

std::uint64_t AudioEngine::EngineTimeFrames() { return g_Audio.Initialized ? ma_engine_get_time_in_pcm_frames(&g_Audio.Engine) : 0; }

void AudioEngine::SetVolume(SoundHandle handle, float volume) {
    if (ma_sound* sound = Resolve(handle)) {
        ma_sound_set_volume(sound, volume);
        g_Audio.Voices[handle & kIndexMask].Volume = volume;
        SyncGain(handle & kIndexMask);
    }
}

void AudioEngine::SetDuck(SoundHandle handle, float gain, float seconds) {
    if (ma_sound* sound = Resolve(handle)) {
        ma_sound_set_fade_in_milliseconds(sound, -1.0f, std::max(gain, 0.0f), (ma_uint64)std::max(seconds * 1000.0f, 0.0f));
        g_Audio.Voices[handle & kIndexMask].Duck = std::max(gain, 0.0f); // (where the ramp ends: what the voice will sound like)
        SyncGain(handle & kIndexMask);
    }
}

void AudioEngine::SetPitch(SoundHandle handle, float pitch) {
    if (ma_sound* sound = Resolve(handle)) {
        ma_sound_set_pitch(sound, pitch);
        g_Audio.Voices[handle & kIndexMask].Pitch = pitch;
    }
}

bool AudioEngine::IsPlaying(SoundHandle handle) {
    ma_sound* sound = Resolve(handle);
    if (!sound) return false;
    if (g_Audio.Voices[handle & kIndexMask].StartAt > ma_engine_get_time_in_pcm_frames(&g_Audio.Engine)) return true; // scheduled
    return ma_sound_is_playing(sound) == MA_TRUE;
}

void AudioEngine::SetPosition(SoundHandle handle, const glm::vec3& position) {
    ma_sound* sound = Resolve(handle);
    if (!sound) return;
    ma_sound_set_spatialization_enabled(sound, MA_TRUE);
    ma_sound_set_position(sound, position.x, position.y, position.z);
    if (AudioVoicePool::Info* info = g_Audio.Pool.Get(handle & kIndexMask)) {
        info->Spatial = true;
        info->Position[0] = position.x;
        info->Position[1] = position.y;
        info->Position[2] = position.z;
    }
}

void AudioEngine::SetAttenuation(SoundHandle handle, float minDistance, float maxDistance,
                                 float rolloff) {
    ma_sound* sound = Resolve(handle);
    if (!sound) return;
    ma_sound_set_attenuation_model(sound, ma_attenuation_model_inverse);
    ma_sound_set_min_distance(sound, minDistance);
    ma_sound_set_max_distance(sound, maxDistance);
    ma_sound_set_rolloff(sound, rolloff);
    if (AudioVoicePool::Info* info = g_Audio.Pool.Get(handle & kIndexMask)) {
        info->Model = AudioVoicePool::Falloff::Inverse;
        info->MinDistance = minDistance;
        info->MaxDistance = maxDistance;
        info->Rolloff = rolloff;
    }
}

void AudioEngine::SetRolloff(SoundHandle handle, Rolloff mode, float minDistance, float maxDistance, float factor) {
    ma_sound* sound = Resolve(handle);
    if (!sound) return;
    ApplyRolloff(sound, mode, minDistance, maxDistance, factor);
    if (AudioVoicePool::Info* info = g_Audio.Pool.Get(handle & kIndexMask)) {
        info->Model = FalloffOf(mode);
        info->MinDistance = std::max(minDistance, 0.01f);
        info->MaxDistance = std::max(maxDistance, info->MinDistance + 0.01f);
        info->Rolloff = mode == Rolloff::Exponential ? std::max(factor, 0.0f) : 1.0f;
    }
}

void AudioEngine::SetSpatial(SoundHandle handle, bool spatial) {
    ma_sound* sound = Resolve(handle);
    if (!sound) return;
    ma_sound_set_spatialization_enabled(sound, spatial ? MA_TRUE : MA_FALSE);
    if (AudioVoicePool::Info* info = g_Audio.Pool.Get(handle & kIndexMask)) info->Spatial = spatial;
}

void AudioEngine::SetDopplerLevel(SoundHandle handle, float level) {
    if (ma_sound* sound = Resolve(handle)) ma_sound_set_doppler_factor(sound, level < 0.0f ? 0.0f : level);
}

void AudioEngine::SetVelocity(SoundHandle handle, const glm::vec3& v) {
    if (ma_sound* sound = Resolve(handle)) ma_sound_set_velocity(sound, v.x, v.y, v.z);
}

void AudioEngine::SetListenerVelocity(const glm::vec3& v) {
    if (g_Audio.Initialized) ma_engine_listener_set_velocity(&g_Audio.Engine, 0, v.x, v.y, v.z);
}

void AudioEngine::SetListener(const glm::vec3& position, const glm::vec3& forward,
                              const glm::vec3& up) {
    if (!g_Audio.Initialized) return;
    ma_engine_listener_set_position(&g_Audio.Engine, 0, position.x, position.y, position.z);
    g_Audio.ListenerPos[0] = position.x;
    g_Audio.ListenerPos[1] = position.y;
    g_Audio.ListenerPos[2] = position.z;
    ma_engine_listener_set_direction(&g_Audio.Engine, 0, forward.x, forward.y, forward.z);
    ma_engine_listener_set_world_up(&g_Audio.Engine, 0, up.x, up.y, up.z);
}

void AudioEngine::StopAll() {
    for (uint32_t i = 0; i < AudioVoicePool::kMaxVoices; ++i) FreeSlot(i);
}

void AudioEngine::SetBusVolume(Bus bus, float volume) {
    const int b = std::clamp((int)bus, 0, kBusCount - 1);
    g_Audio.BusVolume[b] = std::clamp(volume, 0.0f, 1.0f);
    if (g_Audio.BusesReady) ma_sound_group_set_volume(&g_Audio.Buses[b], g_Audio.BusVolume[b]);
}

namespace AudioInternal {

// Builds and tears down a full pool of voices once, so the allocator's free lists hold every block a voice needs (the sound's node,
// the occlusion filter, the splitter, the buffer) and AudioEngine::Play never has to ask the heap for one. Engine start-up only.
void PrewarmVoices() {
    if (!g_Audio.Initialized) return;
    static const float kSilence[16] = {};
    ma_sound_group* group = g_Audio.BusesReady ? &g_Audio.Buses[0] : nullptr;
    const ma_uint32 ch = ma_engine_get_channels(&g_Audio.Engine);
    std::uint32_t built = 0;
    for (std::uint32_t i = 0; i < AudioVoicePool::kMaxVoices; ++i) {
        Voice& v = g_Audio.Voices[i];
        ma_audio_buffer_config bc = ma_audio_buffer_config_init(ma_format_f32, 2, 8, kSilence, nullptr);
        bc.allocationCallbacks = *AudioAlloc::Callbacks();
        if (ma_audio_buffer_init(&bc, &v.BufferStorage) != MA_SUCCESS) break;
        if (ma_sound_init_from_data_source(&g_Audio.Engine, (ma_data_source*)&v.BufferStorage, 0, group, &v.SoundStorage) != MA_SUCCESS) {
            ma_audio_buffer_uninit(&v.BufferStorage);
            break;
        }
        v.Sound = &v.SoundStorage;
        v.Buffer = &v.BufferStorage;
        if (group && ch == 2) BuildChain(v, group, true, 20000.0f, 1.0f, 1.0f, 0);
        ++built;
    }
    for (std::uint32_t i = 0; i < built; ++i) {
        Voice& v = g_Audio.Voices[i];
        ma_sound_uninit(v.Sound);
        v.Sound = nullptr;
        DropChain(v);
        ma_audio_buffer_uninit(v.Buffer);
        v.Buffer = nullptr;
    }
}

} // namespace AudioInternal
