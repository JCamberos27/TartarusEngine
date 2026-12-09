#include "Resampler.h"

#include <algorithm>
#include <cmath>
#include <cstddef>

namespace {

constexpr int kZeroCrossings = 32; // half-width of the sinc in (lower-rate) samples
constexpr int kPhases = 512;       // table resolution between input samples
constexpr double kBeta = 9.6;      // Kaiser shape: ~-95 dB sidelobes
constexpr double kPi = 3.14159265358979323846;

double BesselI0(double x) {
    double sum = 1.0, term = 1.0;
    const double q = x * x * 0.25;
    for (int k = 1; k < 64; ++k) {
        term *= q / ((double)k * k);
        sum += term;
        if (term < sum * 1e-17) break;
    }
    return sum;
}

} // namespace

std::vector<float> Resampler::Convert(const std::vector<float>& in, int channels, int fromRate, int toRate) {
    if (fromRate == toRate || channels <= 0 || fromRate <= 0 || toRate <= 0 || in.empty()) return in;
    const size_t inFrames = in.size() / (size_t)channels;
    const double step = (double)fromRate / toRate;               // input samples per output sample
    const double fc = 0.95 * std::min(1.0, (double)toRate / fromRate); // cutoff, as a fraction of the input Nyquist
    const int half = (int)std::ceil(kZeroCrossings / fc);        // taps each side, in input samples
    const int taps = 2 * half;
    const double i0Beta = BesselI0(kBeta);

    // table[p * taps + j]: the filter at fractional offset p / kPhases, tap j (input sample floor(t) - half + 1 + j).
    std::vector<float> table((size_t)(kPhases + 1) * taps);
    for (int p = 0; p <= kPhases; ++p) {
        const double frac = (double)p / kPhases;
        for (int j = 0; j < taps; ++j) {
            const double x = (double)(j - half + 1) - frac; // distance from the output instant, in input samples
            const double r = x / half;
            double w = 0.0;
            if (std::abs(r) < 1.0) w = BesselI0(kBeta * std::sqrt(1.0 - r * r)) / i0Beta;
            const double a = kPi * fc * x;
            const double sinc = std::abs(a) < 1e-12 ? 1.0 : std::sin(a) / a;
            table[(size_t)p * taps + j] = (float)(fc * sinc * w);
        }
    }

    const size_t outFrames = (size_t)std::floor((double)inFrames / step);
    std::vector<float> out(outFrames * (size_t)channels, 0.0f);
    std::vector<float> h((size_t)taps);
    for (size_t o = 0; o < outFrames; ++o) {
        const double t = (double)o * step;
        const long long base = (long long)std::floor(t);
        const double phase = (t - (double)base) * kPhases;
        const int p = std::min((int)phase, kPhases - 1);
        const float mix = (float)(phase - p);
        const float* h0 = &table[(size_t)p * taps];
        const float* h1 = h0 + taps;
        for (int j = 0; j < taps; ++j) h[(size_t)j] = h0[j] + (h1[j] - h0[j]) * mix;
        const long long first = base - half + 1;
        const int j0 = (int)std::max<long long>(0, -first);
        const int j1 = (int)std::min<long long>(taps, (long long)inFrames - first);
        for (int c = 0; c < channels; ++c) {
            double acc = 0.0;
            const float* src = in.data() + (size_t)c;
            for (int j = j0; j < j1; ++j) acc += (double)h[(size_t)j] * src[(size_t)(first + j) * channels];
            out[o * (size_t)channels + c] = (float)acc;
        }
    }
    return out;
}
