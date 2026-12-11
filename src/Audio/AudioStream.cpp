#include "AudioStream.h"
#include "AudioAlloc.h"
#include "AssetDatabase.h"
#include "Core/Jobs.h"
#include "Log.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <thread>

namespace AudioInternal {
namespace {

StreamVoice g_Streams[kMaxStreams];

// ---- the data source the audio thread reads ------------------------------------------------------------------------

ma_result StreamRead(ma_data_source* ds, void* out, ma_uint64 frames, ma_uint64* framesRead) {
    auto* s = static_cast<StreamVoice*>(ds);
    const ma_uint32 ch = s->Channels;
    float* dst = static_cast<float*>(out);
    const int phase = s->Phase.load(std::memory_order_acquire);
    if (phase == StreamFailed || s->Cancel.load(std::memory_order_relaxed)) {
        *framesRead = 0;
        return MA_AT_END;
    }
    if (phase == StreamOpening) { // the file is still being opened: the voice is silent for now
        if (dst) std::memset(dst, 0, (size_t)frames * ch * sizeof(float));
        *framesRead = frames;
        return MA_SUCCESS;
    }
    ma_uint64 got = 0;
    auto drain = [&] {
        while (got < frames) {
            ma_uint32 n = (ma_uint32)std::min<ma_uint64>(frames - got, 4096);
            void* src = nullptr;
            if (ma_pcm_rb_acquire_read(&s->Ring, &n, &src) != MA_SUCCESS || n == 0) break;
            if (dst) std::memcpy(dst + got * ch, src, (size_t)n * ch * sizeof(float));
            ma_pcm_rb_commit_read(&s->Ring, n);
            got += n;
        }
    };
    drain();
    if (got < frames) {
        if (s->Eof.load(std::memory_order_acquire)) {
            drain(); // the job wrote its last frames before it said so
            if (got < frames) {
                s->Delivered.fetch_add(got, std::memory_order_relaxed);
                *framesRead = got;
                return MA_AT_END;
            }
        } else {
            // The ring ran dry before the refill job caught up (a long frame on the game thread): silence, not a stall.
            if (dst) std::memset(dst + got * ch, 0, (size_t)(frames - got) * ch * sizeof(float));
            got = frames;
            s->Underruns.fetch_add(1, std::memory_order_relaxed);
        }
    }
    s->Delivered.fetch_add(got, std::memory_order_relaxed);
    *framesRead = got;
    return MA_SUCCESS;
}

ma_result StreamSeek(ma_data_source*, ma_uint64) { return MA_NOT_IMPLEMENTED; }

ma_result StreamGetFormat(ma_data_source* ds, ma_format* format, ma_uint32* channels, ma_uint32* rate, ma_channel* map, size_t mapCap) {
    auto* s = static_cast<StreamVoice*>(ds);
    if (format) *format = ma_format_f32;
    if (channels) *channels = s->Channels;
    if (rate) *rate = s->Rate;
    if (map && mapCap > 0) ma_channel_map_init_standard(ma_standard_channel_map_default, map, mapCap, s->Channels);
    return MA_SUCCESS;
}

ma_result StreamGetCursor(ma_data_source* ds, ma_uint64* cursor) {
    *cursor = static_cast<StreamVoice*>(ds)->Delivered.load(std::memory_order_relaxed);
    return MA_SUCCESS;
}

ma_result StreamGetLength(ma_data_source* ds, ma_uint64* length) {
    const ma_uint64 n = static_cast<StreamVoice*>(ds)->LengthFrames.load(std::memory_order_relaxed);
    if (n == 0) return MA_NOT_IMPLEMENTED;
    *length = n;
    return MA_SUCCESS;
}

ma_data_source_vtable g_Vtable = {StreamRead, StreamSeek, StreamGetFormat, StreamGetCursor, StreamGetLength, nullptr, 0};

// ---- the job ---------------------------------------------------------------------------------------------------------

// Tops the ring up from the decoder. Runs on a background thread.
void Fill(StreamVoice* s) {
    constexpr ma_uint32 kChunk = 4096;
    int emptyLoops = 0;
    while (!s->Cancel.load(std::memory_order_relaxed)) {
        ma_uint32 n = kChunk;
        void* dst = nullptr;
        if (ma_pcm_rb_acquire_write(&s->Ring, &n, &dst) != MA_SUCCESS || n == 0) return; // full
        ma_uint64 got = 0;
        ma_decoder_read_pcm_frames(&s->Decoder, dst, n, &got);
        ma_pcm_rb_commit_write(&s->Ring, (ma_uint32)got);
        if (got == n) {
            emptyLoops = 0;
            continue;
        }
        // A short read: the end of the file (or an error that is the same to us).
        if (s->Loop) {
            emptyLoops = got == 0 ? emptyLoops + 1 : 0;
            if (emptyLoops >= 2 || ma_decoder_seek_to_pcm_frame(&s->Decoder, 0) != MA_SUCCESS) { // an empty file would spin
                s->Eof.store(true, std::memory_order_release);
                return;
            }
            continue;
        }
        s->Eof.store(true, std::memory_order_release);
        return;
    }
}

bool Open(StreamVoice* s) {
    ma_decoder_config cfg = ma_decoder_config_init(ma_format_f32, s->Channels, s->Rate); // the engine's format: no conversion on the audio thread
    cfg.allocationCallbacks = *AudioAlloc::Callbacks();
    if (ma_decoder_init_file(s->Path, &cfg, &s->Decoder) != MA_SUCCESS) {
        // A Drive file not fetched yet (a fresh checkout, CI): the asset scan's warning already counts it, not an error.
        if (!AssetDatabase::IsUnfetchedExternal(s->Path)) Log::Error(std::string("Audio: failed to load sound '") + s->Path + "'.", LogContext::Asset(s->Path));
        return false;
    }
    s->DecoderOpen = true;
    if (s->StartOffsetSeconds > 0.0) ma_decoder_seek_to_pcm_frame(&s->Decoder, (ma_uint64)(s->StartOffsetSeconds * s->Rate));
    if (s->WantLength) {
        ma_uint64 len = 0;
        if (ma_decoder_get_length_in_pcm_frames(&s->Decoder, &len) == MA_SUCCESS) s->LengthFrames.store(len, std::memory_order_relaxed);
    }
    if (!s->RingOpen) {
        s->RingFrames = s->Rate * kStreamRingSeconds;
        if (ma_pcm_rb_init(ma_format_f32, s->Channels, s->RingFrames, nullptr, AudioAlloc::Callbacks(), &s->Ring) != MA_SUCCESS) return false;
        s->RingOpen = true;
    }
    ma_pcm_rb_reset(&s->Ring);
    return true;
}

void StreamJob(void* ctx) {
    auto* s = static_cast<StreamVoice*>(ctx);
    if (!s->Cancel.load(std::memory_order_relaxed)) {
        if (!s->DecoderOpen) {
            if (!Open(s)) {
                s->Phase.store(StreamFailed, std::memory_order_release);
            } else {
                Fill(s);
                s->Phase.store(StreamPlaying, std::memory_order_release); // primed: the audio thread starts reading
            }
        } else {
            Fill(s);
        }
    }
    if (s->Cancel.load(std::memory_order_relaxed) && s->DecoderOpen) {
        ma_decoder_uninit(&s->Decoder);
        s->DecoderOpen = false;
    }
    s->JobRunning.store(false, std::memory_order_release);
}

void Kick(StreamVoice* s) {
    s->JobRunning.store(true, std::memory_order_release);
    s->Kicked = true;
    Jobs::RunInBackground([s] { StreamJob(s); });
}

void Cleanup(StreamVoice* s) {
    if (s->DecoderOpen) {
        ma_decoder_uninit(&s->Decoder);
        s->DecoderOpen = false;
    }
    s->Orphan = false;
    s->Kicked = false;
    s->InUse = false;
}

} // namespace

StreamVoice* StreamAcquire(const char* path, std::size_t length, bool loop, double startOffsetSeconds, ma_uint32 channels, ma_uint32 rate,
                           bool wantLength) {
    if (!path || length == 0 || length >= kStreamPathMax) return nullptr;
    StreamVoice* s = nullptr;
    for (StreamVoice& cand : g_Streams)
        if (!cand.InUse && !cand.JobRunning.load(std::memory_order_acquire)) {
            s = &cand;
            break;
        }
    if (!s) return nullptr;
    std::memcpy(s->Path, path, length);
    s->Path[length] = 0;
    s->Loop = loop;
    s->WantLength = wantLength;
    s->Channels = channels;
    s->Rate = rate;
    s->StartOffsetSeconds = startOffsetSeconds;
    s->InUse = true;
    s->Orphan = false;
    s->Kicked = false;
    s->Cancel.store(false, std::memory_order_relaxed);
    s->Phase.store(StreamOpening, std::memory_order_relaxed);
    s->Eof.store(false, std::memory_order_relaxed);
    s->Delivered.store(0, std::memory_order_relaxed);
    s->LengthFrames.store(0, std::memory_order_relaxed);
    s->Underruns.store(0, std::memory_order_relaxed);
    ma_data_source_config dc = ma_data_source_config_init();
    dc.vtable = &g_Vtable;
    ma_data_source_init(&dc, &s->Base);
    return s;
}

void StreamRelease(StreamVoice* s) {
    if (!s) return;
    s->Cancel.store(true, std::memory_order_release);
    if (!s->JobRunning.load(std::memory_order_acquire)) Cleanup(s);
    else s->Orphan = true; // the job lets go of it, StreamUpdate then frees it
}

void StreamUpdate() {
    for (StreamVoice& s : g_Streams) {
        if (!s.InUse) continue;
        if (s.JobRunning.load(std::memory_order_acquire)) continue;
        if (s.Orphan) {
            Cleanup(&s);
            continue;
        }
        if (!s.Kicked) {
            Kick(&s);
            continue;
        }
        if (s.Phase.load(std::memory_order_acquire) != StreamPlaying || s.Eof.load(std::memory_order_acquire)) continue;
        if (s.RingOpen && ma_pcm_rb_available_write(&s.Ring) >= s.RingFrames / 3) Kick(&s);
    }
}

void StreamShutdown() {
    for (StreamVoice& s : g_Streams) s.Cancel.store(true, std::memory_order_release);
    // A job holds a slot only for a decode pass. One still queued when the job system stopped never runs; its slot is left alone.
    for (int spin = 0; spin < 250; ++spin) {
        bool busy = false;
        for (const StreamVoice& s : g_Streams) busy = busy || s.JobRunning.load(std::memory_order_acquire);
        if (!busy) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    for (StreamVoice& s : g_Streams) {
        if (s.JobRunning.load(std::memory_order_acquire)) continue;
        Cleanup(&s);
        if (s.RingOpen) {
            ma_pcm_rb_uninit(&s.Ring);
            s.RingOpen = false;
        }
    }
}

ma_uint32 StreamBuffered(const StreamVoice* s) {
    return s && s->RingOpen ? ma_pcm_rb_available_read(const_cast<ma_pcm_rb*>(&s->Ring)) : 0;
}

int StreamsInUse() {
    int n = 0;
    for (const StreamVoice& s : g_Streams) n += s.InUse ? 1 : 0;
    return n;
}

} // namespace AudioInternal
