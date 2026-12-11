#pragma once

// Streamed voices: a sound that is not preloaded plays from a file that is opened and decoded on the job system (Core/Jobs'
// background lane), never on the game thread. Each stream is a miniaudio data source of our own, backed by a ring of decoded PCM in
// the engine's format: a job opens the decoder (the disk read and the format probe), then keeps the ring full; the audio thread only
// copies out of the ring. The game thread (AudioEngine::Update) decides when a job is due. Until the file is open and the first PCM
// is in the ring the voice plays silence; a file that cannot be opened ends the voice.
//
// Stream slots are fixed (kMaxStreams, preallocated with the voice pool), so AudioEngine::Play takes one without allocating: it
// copies the path into the slot's own buffer and flags the slot; the job is submitted from Update.

#include "miniaudio.h"
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace AudioInternal {

constexpr std::uint32_t kMaxStreams = 24; // streamed voices alive at once (a ring is allocated, once, the first time a slot is used)
constexpr std::size_t kStreamPathMax = 1024;
constexpr ma_uint32 kStreamRingSeconds = 2; // decoded audio held ahead of the audio thread

struct StreamVoice {
    ma_data_source_base Base; // first: miniaudio treats a pointer to the slot as the data source
    // Set by the game thread while the slot is idle, read-only to the job.
    char Path[kStreamPathMax] = {};
    ma_uint32 Channels = 2, Rate = 48000;
    bool Loop = false;
    bool WantLength = false;
    double StartOffsetSeconds = 0.0;
    bool InUse = false;       // game thread: the slot belongs to a voice
    bool Orphan = false;      // game thread: its voice is gone, the slot waits for a running job to let go of it
    bool Kicked = false;      // game thread: the open job has been submitted
    // Shared with the job and the audio thread.
    std::atomic<bool> JobRunning{false};
    std::atomic<bool> Cancel{false};
    std::atomic<int> Phase{0};              // StreamPhase
    std::atomic<bool> Eof{false};           // the file is exhausted (never for a loop): the ring's last frames are all there is
    std::atomic<ma_uint64> Delivered{0};    // frames handed to the audio thread's reader
    std::atomic<ma_uint64> LengthFrames{0}; // the file's length in engine frames, once open (0: unknown)
    std::atomic<std::uint32_t> Underruns{0};
    // Owned by the job while it runs (and by the game thread while none does).
    ma_decoder Decoder;
    bool DecoderOpen = false;
    ma_pcm_rb Ring;
    bool RingOpen = false;
    ma_uint32 RingFrames = 0;
};

enum StreamPhase { StreamOpening = 0, StreamPlaying = 1, StreamFailed = 2 };

// Takes a free slot for `path` (copied into it) and returns it, or null when every slot is busy or the path is too long. The
// slot decodes to `channels` / `rate` (the engine's format). `wantLength`: the job also measures the file (for a fade out at its end). No heap.
StreamVoice* StreamAcquire(const char* path, std::size_t length, bool loop, double startOffsetSeconds, ma_uint32 channels, ma_uint32 rate,
                           bool wantLength);
// A voice that streams has gone (after its sound was uninitialised): cancels the slot and frees it once no job holds it.
void StreamRelease(StreamVoice* s);
// Once per AudioEngine::Update: submits an open or refill job for each stream that needs one, and frees slots that were waiting for
// a job to finish. May allocate (the job queue); never called from Play.
void StreamUpdate();
// Engine shutdown: cancels every stream, waits for the running jobs and frees the rings.
void StreamShutdown();
// Frames of audio decoded and waiting in the ring (diagnostics, tests).
ma_uint32 StreamBuffered(const StreamVoice* s);
// How many slots are in use.
int StreamsInUse();

} // namespace AudioInternal
