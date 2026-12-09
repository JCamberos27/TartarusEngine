// The resampler behind streamed sounds and per-voice pitch: miniaudio's linear converter with its anti-alias low-pass at the
// highest order (8) instead of the default. Preloaded clips are converted at load by src/Audio/Resampler instead.
#define MA_DEFAULT_RESAMPLER_LPF_ORDER 8
#define MINIAUDIO_IMPLEMENTATION
#include "miniaudio.h"
