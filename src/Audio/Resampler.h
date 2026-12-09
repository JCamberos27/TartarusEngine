#pragma once
#include <vector>

// Sample-rate conversion for decoded clips: a Kaiser-windowed sinc (polyphase table, linear between phases). Used at load, never
// per voice, so it can afford the long filter a linear converter cannot: the cutoff sits at 0.95 of the lower Nyquist and the
// stopband is below -90 dB, so a 96 kHz recording's ultrasonic content does not fold back into the audible band at 48 kHz.
// Pure DSP, any thread.
namespace Resampler {

// Interleaved `channels` at `fromRate` -> the same at `toRate`. Returns the input unchanged when the rates match.
std::vector<float> Convert(const std::vector<float>& in, int channels, int fromRate, int toRate);

} // namespace Resampler
