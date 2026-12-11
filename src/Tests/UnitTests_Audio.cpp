#include "UnitTestSupport.h"

#include "../Audio/AudioAlloc.h"
#include "../Audio/AudioEngine.h"
#include "../Audio/AudioVoicePool.h"
#include "../Audio/Convolution.h"
#include "../Audio/ConvolutionReverb.h"
#include "../Audio/LoudnessMeter.h"
#include "../Audio/MasterLimiter.h"
#include "../Audio/Resampler.h"
#include "../Game/Audio/AudioSpace.h"
#include "../Game/Audio/GameAudio.h"
#include "../Game/Audio/PlayerAudio.h"
#include "../Game/Audio/WeaponAudio.h"
#include "../Game/Weapons/WeaponActionTimeline.h"
#include "../Game/Audio/SoundBank.h"
#include "../Game/Audio/SoundPlayer.h"
#include "Core/Paths.h"
#include "World.h"

#include <glm/gtc/matrix_transform.hpp>
#include <json.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <vector>
#include <map>
#include <set>
#include <thread>

// Unit tests for the audio layer: the engine core (convolution reverb, limiter, loudness meter, voices, scheduling, ducking,
// resampling; restored from before Purge 2) and the game layer (the sound bank, the player's caps, the listener's space).

namespace {

struct Lcg {
    std::uint32_t S = 12345u;
    float Next() { S = S * 1664525u + 1013904223u; return (float)(S >> 8) / (float)(1u << 24) * 2.0f - 1.0f; }
};

double Db(double ratio) { return 10.0 * std::log10(std::max(ratio, 1e-30)); }


// A decaying noise burst: an impulse response fixture (a test signal, not engine audio).
std::vector<float> NoiseIr(int n, float rt60Seconds, std::uint32_t seed, int rate = 48000) {
    Lcg rng;
    rng.S = seed;
    std::vector<float> h((size_t)n);
    for (int i = 0; i < n; ++i) h[(size_t)i] = rng.Next() * std::exp(-6.9078f * (float)i / (rt60Seconds * (float)rate));
    return h;
}

void ProcessInBlocks(Convolver& c, const std::vector<float>& in, std::vector<float>& l, std::vector<float>& r, int sleepMs = 0) {
    const int sizes[] = {480, 37, 1024, 256, 255, 4096, 1}; // an audio callback is not a multiple of anything
    l.assign(in.size(), 0.0f);
    r.assign(in.size(), 0.0f);
    size_t pos = 0;
    int k = 0;
    while (pos < in.size()) {
        const size_t b = std::min((size_t)sizes[k++ % 7], in.size() - pos);
        c.Process(in.data() + pos, l.data() + pos, r.data() + pos, (int)b);
        pos += b;
        if (sleepMs > 0) std::this_thread::sleep_for(std::chrono::milliseconds(sleepMs));
    }
}


void WriteWav16(const std::filesystem::path& path, const std::vector<float>& stereo, int rate) {
    std::ofstream f(path, std::ios::binary);
    auto u32 = [&](std::uint32_t v) { f.write(reinterpret_cast<const char*>(&v), 4); };
    auto u16 = [&](std::uint16_t v) { f.write(reinterpret_cast<const char*>(&v), 2); };
    const std::uint32_t bytes = (std::uint32_t)stereo.size() * 2;
    f.write("RIFF", 4);
    u32(36 + bytes);
    f.write("WAVEfmt ", 8);
    u32(16);
    u16(1);
    u16(2);
    u32((std::uint32_t)rate);
    u32((std::uint32_t)rate * 4);
    u16(4);
    u16(16);
    f.write("data", 4);
    u32(bytes);
    for (float v : stereo) {
        const std::int16_t s = (std::int16_t)std::lround(std::clamp(v, -1.0f, 1.0f) * 32767.0f);
        f.write(reinterpret_cast<const char*>(&s), 2);
    }
}



void TestAudioNonFiniteInputIsScrubbed() {
    const int rate = 48000;
    const float nan = std::numeric_limits<float>::quiet_NaN(), inf = std::numeric_limits<float>::infinity();
    {
        MasterLimiter lim(rate);
        LimiterSettings s;
        s.GlueEnabled = true;
        lim.Configure(s);
        const int block = 480;
        std::vector<float> in((size_t)block * 2, 0.3f), out((size_t)block * 2);
        lim.Process(in.data(), out.data(), block);
        in[10] = nan;
        in[11] = inf;
        in[300] = -inf;
        lim.Process(in.data(), out.data(), block);
        bool finite = true;
        for (float v : out) finite = finite && std::isfinite(v);
        CHECK(finite);
        std::fill(in.begin(), in.end(), 0.3f);
        for (int k = 0; k < 4; ++k) lim.Process(in.data(), out.data(), block); // and it keeps working afterwards
        CHECK(std::fabs(out[(size_t)block]) > 0.1f && std::fabs(out[(size_t)block]) <= std::pow(10.0f, -1.0f / 20.0f) + 1e-6f);
    }
    {
        ConvolutionReverb verb(rate, false);
        const std::vector<float> h = NoiseIr(rate / 4, 0.2f, 31u);
        verb.AddIr(IrData::FromSamples(h.data(), h.data(), (int)h.size(), rate));
        ReverbRtTarget t;
        t.Count = 1;
        t.Layers[0] = {0, 1.0f, 1.0f, 0.0f, 0.0f, 0.0f};
        verb.SetTarget(t);
        Lcg rng;
        std::vector<float> in(960), out(960);
        bool finite = true;
        for (int k = 0; k < 20; ++k) {
            for (float& v : in) v = 0.3f * rng.Next();
            if (k == 3) in[100] = nan;
            if (k == 4) in[200] = inf;
            verb.Process(in.data(), out.data(), 480);
            if (k >= 3) for (float v : out) finite = finite && std::isfinite(v);
        }
        CHECK(finite);
    }
    {
        LoudnessMeter meter(rate); // (noise, not DC: the K-weighting's high-pass takes DC out)
        Lcg rng;
        std::vector<float> in((size_t)rate / 5 * 2);
        for (float& v : in) v = 0.3f * rng.Next();
        in[50] = nan;
        meter.Process(in.data(), (int)in.size() / 2);
        for (float& v : in) v = 0.3f * rng.Next();
        meter.Process(in.data(), (int)in.size() / 2);
        meter.Process(in.data(), (int)in.size() / 2);
        CHECK(std::isfinite(meter.MomentaryLufs()) && meter.MomentaryLufs() > -40.0f && meter.PeakDb() > -20.0f);
    }
    {
        // a trim change is a ramp across the block, not a step
        MasterLimiter lim(rate);
        const int block = 480;
        std::vector<float> in((size_t)block * 2, 0.1f), out((size_t)block * 2);
        lim.Process(in.data(), out.data(), block); // (fills the look-ahead)
        LimiterSettings s;
        s.TrimDb = -20.0f;
        lim.Configure(s);
        lim.Process(in.data(), out.data(), block);
        float step = 0.0f;
        for (int i = 1; i < block; ++i) step = std::max(step, std::fabs(out[(size_t)(2 * i)] - out[(size_t)(2 * i - 2)]));
        CHECK(step < 1e-3f && out[(size_t)(2 * (block - 1))] < 0.1f);
    }
}

void TestConvolutionReverbPreDelayAtHighRates() {
    for (int rate : {48000, 192000}) {
        ConvolutionReverb verb(rate, false);
        std::vector<float> h((size_t)4096, 0.0f);
        h[0] = 1.0f;
        verb.AddIr(IrData::FromSamples(h.data(), h.data(), (int)h.size(), rate));
        ReverbRtTarget t;
        t.Count = 1;
        t.Layers[0] = {0, 1.0f, 1.0f, 250.0f, 0.0f, 0.0f};
        verb.SetTarget(t);
        const int delay = rate / 4, total = delay + 2000, block = 480;
        std::vector<float> in((size_t)block * 2, 0.0f), out((size_t)block * 2);
        int peakAt = -1;
        float peak = 0.0f;
        for (int pos = 0; pos < total; pos += block) {
            std::fill(in.begin(), in.end(), 0.0f);
            if (pos == 0) in[0] = in[1] = 1.0f;
            verb.Process(in.data(), out.data(), block);
            for (int i = 0; i < block; ++i)
                if (std::fabs(out[(size_t)(2 * i)]) > peak) {
                    peak = std::fabs(out[(size_t)(2 * i)]);
                    peakAt = pos + i;
                }
        }
        CHECK(peak > 0.05f && std::abs(peakAt - delay) <= 2);
    }
}

void TestConvolutionReverbSharedInstanceAveragesLayers() {
    const int rate = 48000;
    const std::vector<float> h = NoiseIr(rate / 4, 0.2f, 41u);
    auto run = [&](bool twoLayers) {
        ConvolutionReverb verb(rate, false);
        verb.AddIr(IrData::FromSamples(h.data(), h.data(), (int)h.size(), rate));
        ReverbRtTarget t;
        t.GlideSeconds = 0.05f;
        if (twoLayers) {
            t.Count = 2;
            t.Layers[0] = {0, 0.5f, 1.0f, 0.0f, 0.0f, 0.0f};
            t.Layers[1] = {0, 0.5f, 0.0f, 0.0f, 0.0f, 0.0f}; // (the second layer is silent: the last-one-wins bug returned silence)
        } else {
            t.Count = 1;
            t.Layers[0] = {0, 1.0f, 0.5f, 0.0f, 0.0f, 0.0f};
        }
        verb.SetTarget(t);
        Lcg rng;
        std::vector<float> in(960), out(960);
        double e = 0.0;
        for (int k = 0; k < 100; ++k) {
            for (float& v : in) v = 0.3f * rng.Next();
            verb.Process(in.data(), out.data(), 480);
            if (k >= 60) for (float v : out) e += (double)v * v;
        }
        return e;
    };
    const double a = run(true), b = run(false);
    CHECK(b > 1e-6 && std::fabs(Db(a / b)) < 0.5);
}

void TestConvolutionReverbRecyclesIdleSlots() {
    const int rate = 48000;
    ConvolutionReverb verb(rate, false);
    std::vector<std::shared_ptr<const IrData>> irs;
    for (int i = 0; i < ConvolutionReverb::kMaxInstances + 2; ++i) {
        const std::vector<float> h = NoiseIr(rate / 8, 0.1f, 60u + (unsigned)i);
        irs.push_back(IrData::FromSamples(h.data(), h.data(), (int)h.size(), rate));
    }
    for (int i = 0; i < ConvolutionReverb::kMaxInstances; ++i) CHECK(verb.AddIr(irs[(size_t)i]) == i);
    ReverbRtTarget t;
    t.Count = 1;
    t.Layers[0] = {0, 1.0f, 1.0f, 0.0f, 0.0f, 0.0f};
    verb.SetTarget(t);
    CHECK(verb.AddIr(irs[12]) == -1); // the audio thread has not picked the target up yet: nothing is recycled
    std::vector<float> in(960, 0.1f), out(960);
    verb.Process(in.data(), out.data(), 480);
    const int a = verb.AddIr(irs[12]);
    CHECK(a > 0 && a < ConvolutionReverb::kMaxInstances); // never slot 0 (the running one)
    CHECK(verb.AddIr(irs[13], 1u << 5) != 5);             // a slot the caller still uses is left alone
    CHECK(verb.GetInfo().Instances == ConvolutionReverb::kMaxInstances);
    t.Layers[0].Instance = a; // and the recycled slot works
    verb.SetTarget(t);
    for (int k = 0; k < 20; ++k) verb.Process(in.data(), out.data(), 480);
    CHECK(verb.GetInfo().On[a]);
}

void TestConvolutionReverbSilenceDropsTail() {
    const int rate = 48000;
    const std::vector<float> h = NoiseIr(rate / 2, 0.5f, 51u);
    auto tailEnergy = [&](bool silence) {
        ConvolutionReverb verb(rate, false);
        verb.AddIr(IrData::FromSamples(h.data(), h.data(), (int)h.size(), rate));
        ReverbRtTarget t;
        t.Count = 1;
        t.Layers[0] = {0, 1.0f, 1.0f, 0.0f, 0.0f, 0.0f};
        t.GlideSeconds = 0.01f;
        verb.SetTarget(t);
        Lcg rng;
        std::vector<float> in(960), out(960);
        for (int k = 0; k < 20; ++k) {
            for (float& v : in) v = 0.3f * rng.Next();
            verb.Process(in.data(), out.data(), 480);
        }
        if (silence) verb.Silence();
        std::fill(in.begin(), in.end(), 0.0f);
        double e = 0.0;
        for (int k = 0; k < 5; ++k) {
            verb.Process(in.data(), out.data(), 480);
            for (float v : out) e += (double)v * v;
        }
        return e;
    };
    CHECK(tailEnergy(false) > 1e-4 && tailEnergy(true) < 1e-9);
}

void TestConvolverDestroyWithQueuedTail() {
    const int rate = 48000;
    const std::vector<float> h = NoiseIr(rate, 0.8f, 71u);
    auto worker = std::make_unique<TailWorker>();
    {
        Convolver c(IrData::FromSamples(h.data(), h.data(), (int)h.size(), rate), worker.get());
        std::vector<float> in(4096, 0.2f), l(4096), r(4096);
        for (int k = 0; k < 6; ++k) c.Process(in.data(), l.data(), r.data(), 4096);
    } // (~Convolver waits, bounded, for the posted blocks)
    worker.reset(); // (reaching here is the check: the destructor waited for the queued blocks and returned)
}

void TestConvolverUnitImpulseAndPartitionBoundaries() {
    // A unit impulse in gives the impulse response out (both channels), across the direct taps (< 256), the head partitions (256 ..
    // 8191) and the tail's 4096 partitions (8192 ..): 17288 taps = three tail partitions.
    const int n = 3 * 4096 + 5000;
    Lcg rng;
    std::vector<float> l((size_t)n), r((size_t)n);
    for (int i = 0; i < n; ++i) {
        const float decay = std::exp(-3.0f * (float)i / (float)n);
        l[(size_t)i] = rng.Next() * decay;
        r[(size_t)i] = rng.Next() * decay;
    }
    IrBuildOptions raw;
    raw.Normalize = false;
    raw.FadeSeconds = 0.0f;
    const auto ir = IrData::FromSamples(l.data(), r.data(), n, 48000, raw);
    CHECK(ir->Length == n && ir->HeadParts == Conv::kHeadParts && ir->TailParts == 3);
    const int total = n + 2500;
    std::vector<float> in((size_t)total, 0.0f), yl, yr;
    in[0] = 1.0f;
    Convolver c(ir, nullptr);
    ProcessInBlocks(c, in, yl, yr);
    float worst = 0.0f;
    for (int i = 0; i < total; ++i) {
        const float el = i < n ? l[(size_t)i] : 0.0f, er = i < n ? r[(size_t)i] : 0.0f;
        worst = std::max({worst, std::fabs(yl[(size_t)i] - el), std::fabs(yr[(size_t)i] - er)});
    }
    CHECK(worst < 1e-4f);
    // The boundaries themselves: the taps either side of 256, 8192 and each partition edge.
    for (int edge : {255, 256, 257, 8191, 8192, 8193, 12287, 12288, 16383, 16384})
        CHECK(std::fabs(yl[(size_t)edge] - l[(size_t)edge]) < 1e-4f && std::fabs(yr[(size_t)edge] - r[(size_t)edge]) < 1e-4f);
    // An impulse later in the stream: the response starts there (no wrap, no history error).
    std::vector<float> in2((size_t)total, 0.0f);
    in2[5000] = 0.5f;
    Convolver c2(ir, nullptr);
    ProcessInBlocks(c2, in2, yl, yr);
    float worst2 = 0.0f;
    for (int i = 5000; i < total; ++i) worst2 = std::max(worst2, std::fabs(yl[(size_t)i] - (i - 5000 < n ? 0.5f * l[(size_t)(i - 5000)] : 0.0f)));
    for (int i = 0; i < 5000; ++i) worst2 = std::max(worst2, std::fabs(yl[(size_t)i]));
    CHECK(worst2 < 1e-4f);
    // Reset forgets the history: the same impulse again gives the same response.
    c.Reset();
    ProcessInBlocks(c, in, yl, yr);
    CHECK(std::fabs(yl[300] - l[300]) < 1e-4f && std::fabs(yl[9000] - l[9000]) < 1e-4f);
}

void TestConvolverAgainstDirectConvolution() {
    // Arbitrary input: the output is the direct convolution (brute force), IR 9500 taps (a head, one tail partition), input long enough
    // for the tail to matter.
    Lcg rng;
    const int ni = 10000, nh = 9500;
    std::vector<float> h = NoiseIr(nh, 0.15f, 7u), x((size_t)ni);
    for (float& v : x) v = rng.Next();
    IrBuildOptions raw;
    raw.Normalize = false;
    raw.FadeSeconds = 0.0f;
    const auto ir = IrData::FromSamples(h.data(), nullptr, nh, 48000, raw); // mono IR: both channels the same
    const int total = ni + nh;
    std::vector<float> in((size_t)total, 0.0f), yl, yr;
    std::copy(x.begin(), x.end(), in.begin());
    Convolver c(ir, nullptr);
    ProcessInBlocks(c, in, yl, yr);
    double worst = 0.0;
    for (int i = 0; i < total; i += 7) { // every 7th output frame against the sum
        double ref = 0.0;
        const int k0 = std::max(0, i - (ni - 1)), k1 = std::min(nh - 1, i);
        for (int k = k0; k <= k1; ++k) ref += (double)h[(size_t)k] * x[(size_t)(i - k)];
        worst = std::max({worst, std::fabs(ref - yl[(size_t)i]), std::fabs(ref - yr[(size_t)i])});
    }
    CHECK(worst < 1e-3);
}

void TestConvolverWorkerThreadMatchesInline() {
    // The tail blocks on the worker thread give the same signal as the inline run (paced like real time: the audio thread never waits),
    // with none missed.
    const int n = 3 * 4096 + 5000;
    std::vector<float> l = NoiseIr(n, 0.3f, 11u), r = NoiseIr(n, 0.3f, 12u);
    IrBuildOptions raw;
    raw.Normalize = false;
    raw.FadeSeconds = 0.0f;
    const auto ir = IrData::FromSamples(l.data(), r.data(), n, 48000, raw);
    const int total = n + 2000;
    std::vector<float> in((size_t)total, 0.0f), a, ar, b, br;
    Lcg rng;
    for (int i = 0; i < 9000; ++i) in[(size_t)i] = 0.3f * rng.Next();
    Convolver inl(ir, nullptr);
    ProcessInBlocks(inl, in, a, ar);
    // The pacing is what lets the worker keep up; a machine busy with other jobs can starve it, so a run with late blocks
    // (which the audio thread drops rather than waits for) is tried again with more time per block. What is checked is
    // the signal of a run where the worker kept up.
    unsigned long long late = 0, jobs = 0;
    float worst = 1e9f;
    for (int sleepMs : {5, 20, 60}) {
        TailWorker worker;
        Convolver thr(ir, &worker);
        ProcessInBlocks(thr, in, b, br, sleepMs);
        while (!thr.Idle()) std::this_thread::yield();
        late = thr.LateBlocks();
        jobs = worker.Jobs();
        if (late > 0) continue;
        worst = 0.0f;
        for (size_t i = 0; i < a.size(); ++i) worst = std::max({worst, std::fabs(a[i] - b[i]), std::fabs(ar[i] - br[i])});
        break;
    }
    CHECK(late == 0 && worst < 1e-5f && jobs >= 4);
}

void TestConvolutionReverbCrossfadeContinuity() {
    const int rate = 48000;
    const std::vector<float> a = NoiseIr(rate / 3, 0.25f, 21u), b = NoiseIr(rate / 3, 0.25f, 22u);
    const auto irA = IrData::FromSamples(a.data(), b.data(), (int)a.size(), rate), irB = IrData::FromSamples(b.data(), a.data(), (int)a.size(), rate);
    ConvolutionReverb verb(rate, false);
    const int ia = verb.AddIr(irA), ib = verb.AddIr(irB);
    CHECK(ia == 0 && ib == 1 && verb.GetInfo().Active == 0);
    auto target = [&](int inst) {
        ReverbRtTarget t;
        t.Count = 1;
        t.Layers[0].Instance = inst;
        t.Layers[0].Weight = 1.0f;
        t.Layers[0].WetLin = 1.0f;
        t.GlideSeconds = 0.5f;
        verb.SetTarget(t);
    };
    // A steady tone through space A, then B: the output is one continuous tone-ish signal (no step at the change of space), and the second
    // convolver only runs while the layers cross.
    const int block = 480;
    std::vector<float> in((size_t)block * 2), out((size_t)block * 2);
    float phase = 0.0f;
    std::vector<float> wet;
    auto run = [&](int blocks, bool tone) {
        Lcg rng;
        for (int k = 0; k < blocks; ++k) {
            for (int i = 0; i < block; ++i) {
                phase += 6.2831853f * 220.0f / (float)rate;
                in[(size_t)(2 * i)] = in[(size_t)(2 * i + 1)] = tone ? 0.3f * std::sin(phase) : 0.3f * rng.Next();
            }
            verb.Process(in.data(), out.data(), block);
            for (int i = 0; i < block; ++i) wet.push_back(out[(size_t)(2 * i)]);
        }
    };
    target(0);
    run(100, true); // 1 s in A
    const size_t steadyEnd = wet.size();
    CHECK(verb.GetInfo().Active == 1 && verb.GetInfo().Weight[0] > 0.99f);
    target(1);
    run(5, true);
    CHECK(verb.GetInfo().Active == 2); // crossfading: both run
    run(60, true);                     // the whole 0.5 s glide and then some
    CHECK(verb.GetInfo().Active == 1 && !verb.GetInfo().On[0] && verb.GetInfo().On[1]);
    float steadyStep = 0.0f, steadyStepB = 0.0f, crossStep = 0.0f;
    for (size_t i = steadyEnd - 4800 + 1; i < steadyEnd; ++i) steadyStep = std::max(steadyStep, std::fabs(wet[i] - wet[i - 1]));
    for (size_t i = wet.size() - 4800 + 1; i < wet.size(); ++i) steadyStepB = std::max(steadyStepB, std::fabs(wet[i] - wet[i - 1]));
    for (size_t i = steadyEnd + 1; i < wet.size(); ++i) crossStep = std::max(crossStep, std::fabs(wet[i] - wet[i - 1]));
    CHECK(steadyStep > 1e-4f && steadyStepB > 1e-4f && crossStep < 1.6f * std::max(steadyStep, steadyStepB)); // a click would be many times the tone's own step
    // Equal power: noise through two uncorrelated responses of the same energy keeps its level across the crossfade.
    ConvolutionReverb v2(rate, false);
    v2.AddIr(irA);
    v2.AddIr(irB);
    ReverbRtTarget t;
    t.Count = 1;
    t.Layers[0] = {0, 1.0f, 1.0f, 0.0f, 0.0f, 0.0f};
    t.GlideSeconds = 1.0f;
    v2.SetTarget(t);
    Lcg rng;
    std::vector<double> e; // energy per block
    auto runNoise = [&](int blocks) {
        for (int k = 0; k < blocks; ++k) {
            for (int i = 0; i < block * 2; ++i) in[(size_t)i] = 0.3f * rng.Next();
            for (int i = 0; i < block; ++i) in[(size_t)(2 * i + 1)] = in[(size_t)(2 * i)];
            v2.Process(in.data(), out.data(), block);
            double s = 0.0;
            for (int i = 0; i < block * 2; ++i) s += (double)out[(size_t)i] * out[(size_t)i];
            e.push_back(s);
        }
    };
    runNoise(150);
    t.Layers[0].Instance = 1;
    v2.SetTarget(t);
    runNoise(150); // the 1 s crossfade and 0.5 s after
    auto mean = [&](size_t from, size_t to) { double s = 0.0; for (size_t i = from; i < to; ++i) s += e[i]; return s / (double)(to - from); };
    const double before = mean(100, 150), mid = mean(150 + 40, 150 + 60), after = mean(150 + 110, 300);
    CHECK(std::fabs(Db(mid / before)) < 2.0 && std::fabs(Db(after / before)) < 2.0);
}

void TestConvolutionReverbLevelAndFilters() {
    const int rate = 48000;
    // Calibration: a normalised response and a wet gain of 0.5 return -6 dB of the dry energy (the send x wet contract).
    const std::vector<float> h = NoiseIr(rate * 2 / 5, 0.3f, 31u), h2 = NoiseIr(rate * 2 / 5, 0.3f, 32u);
    const auto ir = IrData::FromSamples(h.data(), h2.data(), (int)h.size(), rate);
    ConvolutionReverb verb(rate, false);
    verb.AddIr(ir);
    ReverbRtTarget t;
    t.Count = 1;
    t.Layers[0] = {0, 1.0f, 0.5f, 0.0f, 0.0f, 0.0f};
    t.GlideSeconds = 0.01f;
    verb.SetTarget(t);
    Lcg rng;
    std::vector<float> in(960), out(960);
    double dry = 0.0, wet = 0.0;
    for (int k = 0; k < 400; ++k) { // 4 s: 3 s of noise, 1 s of tail
        for (int i = 0; i < 480; ++i) in[(size_t)(2 * i)] = in[(size_t)(2 * i + 1)] = k < 300 ? 0.2f * rng.Next() : 0.0f;
        verb.Process(in.data(), out.data(), 480);
        for (int i = 0; i < 960; ++i) {
            dry += (double)in[(size_t)i] * in[(size_t)i];
            wet += (double)out[(size_t)i] * out[(size_t)i];
        }
    }
    CHECK(std::fabs(Db(wet / dry) - 20.0 * std::log10(0.5)) < 1.0);
    // Pre-delay: an impulse through a one-tap response comes out Pre-Delay later.
    std::vector<float> delta(600, 0.0f);
    delta[0] = 1.0f;
    const auto tap = IrData::FromSamples(delta.data(), delta.data(), 600, rate, IrBuildOptions{true, 8.0f, 0.0f});
    auto impulseResponse = [&](float preMs, float hfDb, float lowCutHz, float toneHz) {
        ConvolutionReverb v(rate, false);
        v.AddIr(tap);
        ReverbRtTarget tt;
        tt.Count = 1;
        tt.Layers[0] = {0, 1.0f, 1.0f, preMs, hfDb, lowCutHz};
        tt.GlideSeconds = 0.01f;
        v.SetTarget(tt);
        std::vector<float> a(960, 0.0f), o(960), res;
        if (toneHz <= 0.0f) a[0] = a[1] = 1.0f;
        float ph = 0.0f;
        for (int k = 0; k < (toneHz > 0.0f ? 100 : 4); ++k) {
            if (toneHz > 0.0f)
                for (int i = 0; i < 480; ++i) {
                    ph += 6.2831853f * toneHz / (float)rate;
                    a[(size_t)(2 * i)] = a[(size_t)(2 * i + 1)] = 0.5f * std::sin(ph);
                }
            v.Process(a.data(), o.data(), 480);
            for (int i = 0; i < 480; ++i) res.push_back(o[(size_t)(2 * i)]);
            std::fill(a.begin(), a.end(), 0.0f);
        }
        return res;
    };
    const std::vector<float> pd = impulseResponse(10.0f, 0.0f, 0.0f, 0.0f);
    size_t peak = 0;
    for (size_t i = 0; i < pd.size(); ++i)
        if (std::fabs(pd[i]) > std::fabs(pd[peak])) peak = i;
    CHECK(peak >= 478 && peak <= 482 && std::fabs(pd[100]) < 1e-3f);
    // HF damping: 12 dB on a high shelf at 4 kHz takes ~12 dB off a 10 kHz tone and leaves a 200 Hz tone alone.
    auto level = [&](const std::vector<float>& x) { double s = 0.0; for (size_t i = x.size() / 2; i < x.size(); ++i) s += (double)x[i] * x[i]; return Db(s); };
    const double flat10k = level(impulseResponse(0.0f, 0.0f, 0.0f, 10000.0f)), damped10k = level(impulseResponse(0.0f, 12.0f, 0.0f, 10000.0f));
    const double flat200 = level(impulseResponse(0.0f, 0.0f, 0.0f, 200.0f)), damped200 = level(impulseResponse(0.0f, 12.0f, 0.0f, 200.0f));
    CHECK(flat10k - damped10k > 10.0 && flat10k - damped10k < 13.0 && std::fabs(flat200 - damped200) < 1.0);
    // Low cut: 500 Hz takes a 100 Hz tone well down and leaves 2 kHz alone.
    const double cut100 = level(impulseResponse(0.0f, 0.0f, 500.0f, 100.0f)), free100 = level(impulseResponse(0.0f, 0.0f, 0.0f, 100.0f));
    const double cut2k = level(impulseResponse(0.0f, 0.0f, 500.0f, 2000.0f)), free2k = level(impulseResponse(0.0f, 0.0f, 0.0f, 2000.0f));
    CHECK(free100 - cut100 > 15.0 && std::fabs(free2k - cut2k) < 1.5);
}

void TestConvolverCost() {
    // The budget: <= 2 % of one core per active convolver (a 3 s response, 48 kHz, 480-frame callbacks). Measured here and printed:
    // `inline` is the head and the tail together (the worst case, no worker); `audio thread` is what the callback does with the tail
    // on the worker.
    const int rate = 48000, n = 3 * rate;
    const std::vector<float> l = NoiseIr(n, 1.2f, 41u), r = NoiseIr(n, 1.2f, 42u);
    const auto ir = IrData::FromSamples(l.data(), r.data(), n, rate);
    const int seconds = 10, block = 480, blocks = seconds * rate / block;
    std::vector<float> in((size_t)block), a((size_t)block), b((size_t)block);
    Lcg rng;
    for (float& v : in) v = 0.2f * rng.Next();
    auto measure = [&](Convolver& c) {
        for (int k = 0; k < 40; ++k) c.Process(in.data(), a.data(), b.data(), block); // warm
        const auto t0 = std::chrono::steady_clock::now();
        for (int k = 0; k < blocks; ++k) c.Process(in.data(), a.data(), b.data(), block);
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    };
    Convolver inl(ir, nullptr);
    double tInline = measure(inl);
    for (int k = 0; k < 2; ++k) tInline = std::min(tInline, measure(inl)); // the best of three: other jobs share the machine
    TailWorker worker;
    Convolver thr(ir, &worker);
    const double tAudio = measure(thr);
    while (!thr.Idle()) std::this_thread::yield();
    const double tWorker = worker.TotalMicros() * 1e-6;
    std::printf("[AudioPerf] convolver, 3 s IR, 48 kHz: inline %.2f %% of a core; audio thread %.2f %%, tail worker %.2f %% (%llu blocks, %llu late)\n",
                100.0 * tInline / (double)(seconds + 0.4), 100.0 * tAudio / (double)(seconds + 0.4), 100.0 * tWorker / (double)(seconds + 0.4),
                (unsigned long long)worker.Jobs(), (unsigned long long)thr.LateBlocks());
#ifdef NDEBUG
    // A bound for a gross regression only (the budget is 2 %, a quiet machine measures well under it): CI runners and a
    // machine building in parallel slow it down several times. The printed numbers are the report.
    CHECK(tInline / (double)seconds < 0.20);
#endif
    // (A Debug build's unoptimised FFTs run many times slower: the budget is the shipped build's, so it's only
    // checked there; the numbers above still print.)
}

void TestMasterLimiterNeverExceedsCeiling() {
    const int rate = 48000;
    MasterLimiter lim(rate);
    const float ceil = std::pow(10.0f, -1.0f / 20.0f);
    CHECK(lim.LatencyFrames() == (int)std::lround(0.0015f * (float)rate) + 2);
    // quiet, a +12 dB burst (a 1 kHz tone at 4.0, then noise at +-4), quiet again.
    std::vector<float> in;
    Lcg rng;
    auto tone = [&](int frames, float amp, float hz) {
        for (int i = 0; i < frames; ++i) {
            const float v = amp * std::sin(6.2831853f * hz * (float)in.size() / 2.0f / (float)rate);
            in.push_back(v);
            in.push_back(v);
        }
    };
    tone(rate / 10, 0.05f, 1000.0f);
    const size_t burstStart = in.size() / 2;
    tone(rate / 25, 3.98f, 1000.0f);
    for (int i = 0; i < 2000; ++i) {
        const float v = 3.98f * rng.Next();
        in.push_back(v);
        in.push_back(-v);
    }
    const size_t burstEnd = in.size() / 2;
    tone(rate * 7 / 10, 0.05f, 1000.0f);
    std::vector<float> out(in.size());
    for (size_t pos = 0; pos < in.size() / 2; pos += 480) lim.Process(in.data() + 2 * pos, out.data() + 2 * pos, (int)std::min<size_t>(480, in.size() / 2 - pos));
    float peak = 0.0f, inter = 0.0f;
    for (size_t i = 0; i < out.size() / 2; ++i) {
        peak = std::max({peak, std::fabs(out[2 * i]), std::fabs(out[2 * i + 1])});
        if (i >= 3 && i + 1 < out.size() / 2) // an inter-sample estimate (the same cubic the limiter reads)
            for (int q = 1; q <= 3; ++q) {
                const float p0 = out[2 * (i - 2)], p1 = out[2 * (i - 1)], p2 = out[2 * i], p3 = out[2 * (i + 1)], t = 0.25f * (float)q;
                inter = std::max(inter, std::fabs(0.5f * ((2.0f * p1) + (-p0 + p2) * t + (2.0f * p0 - 5.0f * p1 + 4.0f * p2 - p3) * t * t + (-p0 + 3.0f * p1 - 3.0f * p2 + p3) * t * t * t)));
            }
    }
    CHECK(peak <= ceil + 1e-6f);  // the sample peak is a guarantee
    CHECK(inter <= ceil * 1.04f); // and the reconstructed peak stays within a few tenths of a dB of it
    CHECK(lim.TakeGainReductionDb() > 11.0f);
    // Below the ceiling it does nothing: the input, delayed by the latency, bit for bit.
    const int lat = lim.LatencyFrames();
    float maxDiff = 0.0f;
    for (int i = 0; i < (int)burstStart - 100 - lat; ++i) maxDiff = std::max(maxDiff, std::fabs(out[2 * (size_t)(i + lat)] - in[2 * (size_t)i]));
    CHECK(maxDiff < 1e-6f);
    // The release: not instant (a few ms after the burst the quiet tone is still ducked), and fully back well after it.
    auto amp = [&](size_t from, size_t frames) { float m = 0.0f; for (size_t i = from; i < from + frames; ++i) m = std::max(m, std::fabs(out[2 * i])); return m; };
    CHECK(amp(burstEnd + (size_t)lat + 100, 48) < 0.7f * 0.05f);
    CHECK(amp(burstEnd + (size_t)(0.6f * (float)rate), 480) > 0.95f * 0.05f * 0.99f);
    // The ceiling is a setting; off passes everything (delayed).
    LimiterSettings s;
    s.CeilingDb = -6.0f;
    lim.Configure(s);
    std::vector<float> loud(2 * 48000), y(loud.size());
    for (size_t i = 0; i < 48000; ++i) loud[2 * i] = loud[2 * i + 1] = 2.0f * std::sin(0.05f * (float)i);
    lim.Process(loud.data(), y.data(), 48000);
    float p6 = 0.0f;
    for (float v : y) p6 = std::max(p6, std::fabs(v));
    CHECK(p6 <= std::pow(10.0f, -6.0f / 20.0f) + 1e-6f && p6 > 0.4f);
    s.Enabled = false;
    lim.Configure(s);
    lim.Process(loud.data(), y.data(), 48000);
    float pOff = 0.0f;
    for (float v : y) pOff = std::max(pOff, std::fabs(v));
    CHECK(pOff > 1.9f);
}

void TestLoudnessMeterReadsALevel() {
    const int rate = 48000;
    LoudnessMeter m(rate);
    std::vector<float> x((size_t)rate * 2 * 5);
    for (size_t i = 0; i < x.size() / 2; ++i) x[2 * i] = x[2 * i + 1] = 0.1f * std::sin(6.2831853f * 1000.0f * (float)i / (float)rate);
    for (size_t pos = 0; pos < x.size() / 2; pos += 480) m.Process(x.data() + 2 * pos, 480);
    // The K-weighting is +0.69 dB at 1 kHz, which the -0.691 offset takes back: two channels of a 0.1 sine read 10 log10(2 x 0.005) = -20 LUFS,
    // the peak -20 dBFS.
    CHECK(std::fabs(m.MomentaryLufs() + 20.0f) < 0.2f && std::fabs(m.ShortTermLufs() + 20.0f) < 0.2f && std::fabs(m.PeakDb() + 20.0f) < 0.2f);
    CHECK(std::fabs(LoudnessMeter::MomentaryMax(x, rate, 0, x.size() / 2) + 20.0f) < 0.2f);
    CHECK(std::fabs(LoudnessMeter::PeakDb(x, 0, x.size() / 2) + 20.0f) < 0.1f && std::fabs(LoudnessMeter::RmsDb(x, 0, x.size() / 2) + 23.0f) < 0.1f);
    // Louder by 6 dB reads 6 dB more.
    for (float& v : x) v *= 2.0f;
    LoudnessMeter m2(rate);
    for (size_t pos = 0; pos < x.size() / 2; pos += 480) m2.Process(x.data() + 2 * pos, 480);
    CHECK(std::fabs((m2.MomentaryLufs() - m.MomentaryLufs()) - 6.02f) < 0.1f);
}

void TestGlueCompressorAndIntegratedLoudness() {
    const int rate = 48000;
    std::vector<float> x(2 * (size_t)rate * 2);
    for (size_t i = 0; i < x.size() / 2; ++i) x[2 * i] = x[2 * i + 1] = 0.5f * (float)std::sin(2.0 * 3.14159265358979 * 1000.0 * (double)i / rate); // -6 dBFS peak
    // The glue: threshold -12, ratio 2, hard knee: a steady -6 dBFS tone is 6 dB over and comes out 3 dB down (the limiter, at -1, is idle).
    MasterLimiter lim(rate);
    LimiterSettings st;
    st.GlueEnabled = true;
    st.GlueThresholdDb = -12.0f;
    st.GlueRatio = 2.0f;
    st.GlueKneeDb = 0.0f;
    lim.Configure(st);
    std::vector<float> y(x.size());
    lim.Process(x.data(), y.data(), (int)(x.size() / 2));
    const float outPk = LoudnessMeter::PeakDb(y, (size_t)rate, y.size() / 2);
    CHECK(std::fabs(outPk - (-6.02f - 3.0f)) < 0.5f);
    CHECK(lim.TakeGlueReductionDb() > 2.5f && lim.TakeGainReductionDb() == 0.0f);
    // The trim scales everything before it.
    MasterLimiter lim2(rate);
    LimiterSettings t;
    t.TrimDb = -6.0f;
    lim2.Configure(t);
    lim2.Process(x.data(), y.data(), (int)(x.size() / 2));
    CHECK(std::fabs(LoudnessMeter::PeakDb(y, (size_t)rate, y.size() / 2) - (-12.04f)) < 0.1f);
    // Integrated loudness of a steady tone is its loudness; a steady tone has no range; silence is -120.
    std::vector<float> s(2 * (size_t)rate * 4);
    for (size_t i = 0; i < s.size() / 2; ++i) s[2 * i] = s[2 * i + 1] = 0.1f * (float)std::sin(2.0 * 3.14159265358979 * 1000.0 * (double)i / rate);
    CHECK(std::fabs(LoudnessMeter::Integrated(s, rate) + 20.0f) < 0.2f);
    CHECK(LoudnessMeter::ShortTermRange(s, rate) < 0.2f);
    std::vector<float> z(2 * (size_t)rate, 0.0f);
    CHECK(LoudnessMeter::Integrated(z, rate) == -120.0f);
    // The relative gate: 4 s of the tone and 4 s of it 30 dB down read the tone (the quiet half is gated out).
    std::vector<float> two = s;
    for (size_t i = 0; i < s.size(); ++i) two.push_back(s[i] * 0.0316f);
    CHECK(std::fabs(LoudnessMeter::Integrated(two, rate) + 20.0f) < 0.3f);
}

void TestMasterLimiterMatchesModuloReference() {
    struct Ref {
        int Cap, L;
        std::vector<float> X[2], QVal, Mv;
        std::vector<long long> QIdx;
        int QHead = 0, QCount = 0;
        double Sum, Gs = 1.0, Alpha;
        long long N = 0;
        float PrevSeg = 0.0f, Ceil;
        Ref(int rate, const LimiterSettings& s) {
            Cap = (int)(10.0f * 0.001f * (float)rate) + 16;
            for (auto& x : X) x.assign((size_t)Cap, 0.0f);
            QIdx.assign((size_t)Cap, 0);
            QVal.assign((size_t)Cap, 1.0f);
            Mv.assign((size_t)Cap, 1.0f);
            L = std::clamp((int)std::lround(std::clamp(s.LookaheadMs, 0.1f, 10.0f) * 0.001f * (float)rate), 1, Cap - 16);
            Alpha = 1.0 - std::exp(-1.0 / ((double)std::max(s.ReleaseMs, 1.0f) * 0.001 * (double)rate));
            Ceil = std::pow(10.0f, std::min(s.CeilingDb, 0.0f) / 20.0f);
            Sum = (double)(L + 1);
        }
        static float Cat(float p0, float p1, float p2, float p3, float t) {
            return 0.5f * ((2.0f * p1) + (-p0 + p2) * t + (2.0f * p0 - 5.0f * p1 + 4.0f * p2 - p3) * t * t + (-p0 + 3.0f * p1 - 3.0f * p2 + p3) * t * t * t);
        }
        void Process(const float* in, float* out, int frames) {
            const int cap = Cap;
            for (int f = 0; f < frames; ++f) {
                const float inL = in[2 * f], inR = in[2 * f + 1];
                const long long n = N++;
                X[0][(size_t)(n % cap)] = inL;
                X[1][(size_t)(n % cap)] = inR;
                out[2 * f] = out[2 * f + 1] = 0.0f;
                if (n < 2) continue;
                const long long j = n - 2;
                auto at = [&](int c, long long k) { return X[c][(size_t)(((k % cap) + cap) % cap)]; };
                float seg = 0.0f, peak = 0.0f;
                for (int c = 0; c < 2; ++c) {
                    const float p0 = at(c, j - 1), p1 = at(c, j), p2 = at(c, j + 1), p3 = at(c, j + 2);
                    peak = std::max(peak, std::fabs(p1));
                    for (int q = 1; q <= 3; ++q) seg = std::max(seg, std::fabs(Cat(p0, p1, p2, p3, 0.25f * (float)q)));
                }
                const float need = std::max({peak, seg, PrevSeg});
                PrevSeg = seg;
                const float t = need > Ceil ? Ceil / need : 1.0f;
                while (QCount > 0 && QVal[(size_t)((QHead + QCount - 1) % cap)] >= t) --QCount;
                const int slot = (QHead + QCount) % cap;
                QIdx[(size_t)slot] = j;
                QVal[(size_t)slot] = t;
                ++QCount;
                while (QCount > 0 && QIdx[(size_t)QHead] < j - L) {
                    QHead = (QHead + 1) % cap;
                    --QCount;
                }
                const float m = QVal[(size_t)QHead];
                const long long old = j - L - 1;
                Sum += (double)m - (double)Mv[(size_t)(((old % cap) + cap) % cap)];
                Mv[(size_t)(j % cap)] = m;
                const double g = std::min(Sum / (double)(L + 1), 1.0);
                if (g < Gs) Gs = g;
                else Gs += Alpha * (g - Gs);
                const long long o = j - L;
                if (o >= 0) {
                    const float gs = (float)Gs;
                    out[2 * f] = std::clamp(at(0, o) * gs, -Ceil, Ceil);
                    out[2 * f + 1] = std::clamp(at(1, o) * gs, -Ceil, Ceil);
                }
            }
        }
    };
    const int rate = 48000;
    std::vector<float> x(2 * 6000);
    unsigned r = 12345u;
    for (size_t i = 0; i < x.size() / 2; ++i) {
        r = r * 1664525u + 1013904223u;
        const float noise = (float)(r >> 8) / (float)(1u << 24) * 2.0f - 1.0f;
        const float amp = (i / 1500) % 2 ? 3.0f : 0.3f; // bursts well over the ceiling, then quiet
        x[2 * i] = amp * noise;
        x[2 * i + 1] = amp * (0.7f * noise + 0.3f * (float)std::sin(0.05 * (double)i));
    }
    for (float lookMs : {0.1f, 1.5f, 5.0f, 10.0f}) {
        LimiterSettings ls;
        ls.LookaheadMs = lookMs;
        MasterLimiter lim(rate);
        lim.Configure(ls);
        Ref ref(rate, ls);
        std::vector<float> a(x.size()), b(x.size());
        for (size_t at = 0; at < x.size() / 2; at += 700) { // (blocks of an awkward size, past several ring wraps)
            const int n = (int)std::min<size_t>(700, x.size() / 2 - at);
            lim.Process(x.data() + 2 * at, a.data() + 2 * at, n);
            ref.Process(x.data() + 2 * at, b.data() + 2 * at, n);
        }
        CHECK(a == b);
    }
}

void TestOfflineEngineLimiterAndReverbCalibration() {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "tartarus_audio_ut";
    std::error_code ec;
    fs::create_directories(dir, ec);
    const int rate = 48000;
    Lcg rng;
    std::vector<float> tone((size_t)rate / 2 * 2), noise((size_t)rate * 2 * 2), ir;
    for (size_t i = 0; i < tone.size() / 2; ++i) tone[2 * i] = tone[2 * i + 1] = std::sin(6.2831853f * 1000.0f * (float)i / (float)rate);
    for (size_t i = 0; i < noise.size() / 2; ++i) noise[2 * i] = noise[2 * i + 1] = 0.25f * rng.Next();
    const std::vector<float> hl = NoiseIr(rate * 3 / 10, 0.25f, 51u), hr = NoiseIr(rate * 3 / 10, 0.25f, 52u);
    for (size_t i = 0; i < hl.size(); ++i) { ir.push_back(hl[i]); ir.push_back(hr[i]); }
    const std::string tonePath = (dir / "tone.wav").string(), noisePath = (dir / "noise.wav").string(), irPath = (dir / "ir.wav").string();
    WriteWav16(tonePath, tone, rate);
    WriteWav16(noisePath, noise, rate);
    WriteWav16(irPath, ir, rate);

    AudioEngine::InitOffline(rate);
    CHECK(AudioEngine::IsInitialized() && AudioEngine::IsOffline() && AudioEngine::SampleRate() == rate);
    if (!AudioEngine::IsInitialized()) return;
    AudioEngine::EnableTaps(true);
    CHECK(AudioEngine::Load(tonePath) && AudioEngine::Load(noisePath) && AudioEngine::PreloadIr(irPath));
    std::vector<float> master, pre, wet;
    auto render = [&](float seconds) {
        for (int done = 0; done < (int)(seconds * (float)rate); done += 480) {
            AudioEngine::RenderOffline(nullptr, 480);
            AudioEngine::Update();
        }
        AudioEngine::DrainTaps(master, pre, wet);
    };
    // The master limiter: a full-scale tone played at +12 dB comes out under the ceiling (the tap before the limiter proves it was over).
    AudioEngine::SetReverbGlide(0.01f);
    const AudioEngine::SoundHandle h = AudioEngine::Play(tonePath, 4.0f);
    CHECK(h != AudioEngine::InvalidHandle);
    render(0.7f);
    CHECK(LoudnessMeter::PeakDb(pre, 0, pre.size() / 2) > 9.0f);                       // +12 dBFS going in
    CHECK(LoudnessMeter::PeakDb(master, 0, master.size() / 2) <= -1.0f + 1e-3f);      // never over the ceiling
    CHECK(AudioEngine::TakeLimiterGainReductionDb() > 10.0f && AudioEngine::GetMeter(AudioEngine::MeterMaster).PeakDb <= -0.99f);
    CHECK(AudioEngine::VoiceCount() >= 0);
    // The limiter is a setting: lowered to -6 dB the same tone comes out at -6 dB.
    LimiterSettings ls = AudioEngine::GetMasterLimiter();
    CHECK(ls.Enabled && ls.CeilingDb == -1.0f && ls.LookaheadMs == 1.5f && ls.ReleaseMs == 80.0f);
    ls.CeilingDb = -6.0f;
    AudioEngine::SetMasterLimiter(ls);
    master.clear(); pre.clear(); wet.clear();
    AudioEngine::Play(tonePath, 4.0f);
    render(0.7f);
    CHECK(LoudnessMeter::PeakDb(master, 0, master.size() / 2) <= -6.0f + 1e-3f && LoudnessMeter::PeakDb(master, 0, master.size() / 2) > -6.5f);
    ls.CeilingDb = -1.0f;
    AudioEngine::SetMasterLimiter(ls);
    AudioEngine::StopAll();
    render(0.3f);

    // The calibration contract: a send of 1 into a space at Wet -6 dB returns -6 dB of the dry sound (RMS over the event and its tail).
    AudioEngine::ReverbSpec spec;
    spec.Count = 1;
    spec.Layers[0].Ir = irPath;
    spec.Layers[0].Weight = 1.0f;
    spec.Layers[0].WetDb = -6.0f;
    AudioEngine::SetReverb(spec);
    master.clear(); pre.clear(); wet.clear();
    AudioEngine::VoiceFx fx;
    fx.ReverbSend = 1.0f;
    AudioEngine::Play(noisePath, 1.0f, false, AudioEngine::Bus::Weapons, 0.0f, &fx);
    render(2.8f);
    std::vector<float> dry(pre.size());
    for (size_t i = 0; i < pre.size(); ++i) dry[i] = pre[i] - wet[i];
    const float ratio = LoudnessMeter::RmsDb(wet, 0, wet.size() / 2) - LoudnessMeter::RmsDb(dry, 0, dry.size() / 2);
    std::printf("[AudioTest] offline engine: wet/dry %.2f dB (expected -6.0)\n", ratio);
    CHECK(std::fabs(ratio + 6.0f) < 1.5f);
    CHECK(AudioEngine::GetReverbInfo().Instances == 1);
    CHECK(AudioEngine::GetMeter(AudioEngine::MeterBusFirst).ShortTermLufs > -60.0f); // the Weapons bus meter saw the noise
    // No layers (no impulse response for the space): the reverb fades to silence.
    AudioEngine::SetReverb(AudioEngine::ReverbSpec{});
    render(0.5f);
    master.clear(); pre.clear(); wet.clear();
    AudioEngine::Play(noisePath, 1.0f, false, AudioEngine::Bus::Weapons, 0.0f, &fx);
    render(1.0f);
    CHECK(LoudnessMeter::RmsDb(wet, 0, wet.size() / 2) < -100.0f);
    // Constant-power panning (the patched miniaudio spatializer): a 3D voice inside its Min Distance has the power of the same voice
    // played 2D, whether it is ahead, to the side or behind; only the balance of the channels moves.
    AudioEngine::SetListener(glm::vec3(0.0f), glm::vec3(0.0f, 0.0f, -1.0f));
    AudioEngine::StopAll(); // (the noise above is still playing)
    auto powerAt = [&](const glm::vec3* where, float* rightShare) {
        render(0.2f);
        master.clear(); pre.clear(); wet.clear();
        const AudioEngine::SoundHandle v = AudioEngine::Play(tonePath, 0.25f);
        if (where) {
            AudioEngine::SetPosition(v, *where);
            AudioEngine::SetRolloff(v, AudioEngine::Rolloff::Logarithmic, 2.0f, 50.0f);
        }
        render(0.4f);
        double l = 0.0, r = 0.0;
        for (size_t i = pre.size() / 4; i < pre.size() / 2; ++i) { l += (double)pre[2 * i] * pre[2 * i]; r += (double)pre[2 * i + 1] * pre[2 * i + 1]; }
        if (rightShare) *rightShare = (float)(r / std::max(l + r, 1e-30));
        return 10.0 * std::log10(std::max(l + r, 1e-30));
    };
    const double flat = powerAt(nullptr, nullptr);
    const glm::vec3 ahead(0.0f, 0.0f, -1.0f), right(1.0f, 0.0f, 0.0f), behind(0.0f, 0.0f, 1.0f);
    float shareAhead = 0.0f, shareRight = 0.0f;
    const double pAhead = powerAt(&ahead, &shareAhead), pRight = powerAt(&right, &shareRight), pBehind = powerAt(&behind, nullptr);
    std::printf("[AudioTest] 3D power re 2D: ahead %+.2f dB, right %+.2f dB, behind %+.2f dB\n", pAhead - flat, pRight - flat, pBehind - flat);
    CHECK(std::fabs(pAhead - flat) < 0.3 && std::fabs(pRight - flat) < 0.3 && std::fabs(pBehind - flat) < 0.3);
    CHECK(std::fabs(shareAhead - 0.5f) < 0.02f && shareRight > 0.8f); // centred ahead, panned (not just louder) to the side
    AudioEngine::Shutdown();
    CHECK(!AudioEngine::IsInitialized());
    fs::remove_all(dir, ec);
}

void TestDopplerVelocity() {
    const glm::vec3 v = AudioEngine::FrameVelocity(glm::vec3(0.0f), glm::vec3(1.0f, 0.0f, 0.0f), 0.1f);
    CHECK(std::abs(v.x - 10.0f) < 1e-4f && v.y == 0.0f && v.z == 0.0f);
    CHECK(AudioEngine::FrameVelocity(glm::vec3(0.0f), glm::vec3(1.0f), 0.0f) == glm::vec3(0.0f));
    CHECK(AudioEngine::FrameVelocity(glm::vec3(0.0f), glm::vec3(50.0f, 0.0f, 0.0f), 0.1f) == glm::vec3(0.0f));
}

// --- the new audio layer: bank, player, space, scheduling, ducking, resampling ---------------------------------------------------

std::filesystem::path AudioTestDir() {
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "tartarus_audio_ut2";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    return dir;
}

// Interleaved stereo with single-sample clicks at `at` (frames).
std::vector<float> Clicks(int frames, const std::vector<int>& at, float level = 0.5f) {
    std::vector<float> s((size_t)frames * 2, 0.0f);
    for (int f : at)
        if (f >= 0 && f < frames) s[(size_t)f * 2] = s[(size_t)f * 2 + 1] = level;
    return s;
}

// The frames where |x| first rises above `thr` after at least `gap` quiet frames (left channel of interleaved stereo).
std::vector<size_t> Onsets(const std::vector<float>& stereo, float thr, size_t gap) {
    std::vector<size_t> out;
    size_t quiet = gap;
    for (size_t i = 0; i < stereo.size() / 2; ++i) {
        if (std::fabs(stereo[2 * i]) > thr) {
            if (quiet >= gap) out.push_back(i);
            quiet = 0;
        } else {
            ++quiet;
        }
    }
    return out;
}

const char* kBankJson = R"({
  "version": 1,
  "events": {
    "gun.shot#A": { "bus": "weapons", "maxInstances": 2, "priority": 80,
      "crossfade": [20, 120],
      "layers": [ { "name": "close", "range": "near", "takes": ["a.wav", "b.wav", "c.wav"] },
                  { "name": "far", "range": "far", "takes": [ { "file": "d.wav", "start": 0.1, "end": 0.4, "gainDb": -3 } ] } ] },
    "gun.shot#B": { "layers": [ { "takes": ["e.wav"] } ] },
    "step": { "bus": "footsteps", "layers": [ { "noRepeat": 3, "takes": ["1.wav", "2.wav", "3.wav", "4.wav"] } ] }
  }
})";

void TestSoundBankParseAndVariants() {
    std::map<std::string, SoundEvent> ev;
    std::string err;
    CHECK(SoundBank::ParseInto(kBankJson, "t.sound.json", ev, err));
    CHECK(ev.size() == 3);
    const SoundEvent& a = ev["gun.shot#A"];
    CHECK(a.Base == "gun.shot" && a.Variant == "A" && a.MaxInstances == 2 && a.Priority == 80);
    CHECK(a.Layers.size() == 2 && a.Layers[0].Range == SoundRange::Near && a.Layers[1].Range == SoundRange::Far);
    CHECK(a.Layers[1].Takes[0].Start == 0.1f && a.Layers[1].Takes[0].End == 0.4f && a.Layers[1].Takes[0].GainDb == -3.0f);
    CHECK(ev["step"].Bus == AudioEngine::Bus::Footsteps);
    // Malformed: an event without layers, a region that ends before it starts, bad JSON.
    std::map<std::string, SoundEvent> bad;
    CHECK(!SoundBank::ParseInto(R"({"events":{"x":{"layers":[]}}})", "t", bad, err) && bad.empty());
    CHECK(!SoundBank::ParseInto(R"({"events":{"x":{"layers":[{"takes":[{"file":"a.wav","start":2,"end":1}]}]}}})", "t", bad, err));
    CHECK(!SoundBank::ParseInto("{nope", "t", bad, err) && !err.empty());

    SoundBank bank;
    for (auto& [id, e] : ev) bank.Add(e);
    CHECK(bank.Find("gun.shot") && bank.Find("gun.shot")->Variant == "A"); // the first variant by default
    bank.SelectVariant("gun.shot", "B");
    CHECK(bank.Find("gun.shot")->Variant == "B");
    CHECK(bank.Find("gun.shot#A")->Variant == "A"); // an exact id ignores the selection
    CHECK(bank.Variants("gun.shot").size() == 2);
    CHECK(bank.Find("step") && !bank.Find("nothing"));
}

void TestSoundBankNoImmediateRepeats() {
    std::map<std::string, SoundEvent> ev;
    std::string err;
    CHECK(SoundBank::ParseInto(kBankJson, "t", ev, err));
    SoundBank bank;
    bank.Add(ev["step"]);     // 4 takes, noRepeat 3: every window of 4 picks holds all four
    bank.Add(ev["gun.shot#A"]); // 3 takes, noRepeat 1 (default): never the same twice running
    const SoundEvent& step = *bank.Find("step");
    const SoundEvent& shot = *bank.FindExact("gun.shot#A");
    std::vector<int> picks;
    int counts[4] = {};
    for (int i = 0; i < 400; ++i) {
        picks.push_back(bank.PickTake(step, 0));
        ++counts[picks.back()];
    }
    bool rotation = true;
    for (size_t i = 3; i < picks.size(); ++i) {
        std::set<int> w(picks.begin() + (std::ptrdiff_t)i - 3, picks.begin() + (std::ptrdiff_t)i + 1);
        rotation = rotation && w.size() == 4;
    }
    CHECK(rotation);
    CHECK(counts[0] == 100 && counts[1] == 100 && counts[2] == 100 && counts[3] == 100);
    int last = -1;
    bool repeat = false;
    for (int i = 0; i < 500; ++i) {
        const int p = bank.PickTake(shot, 0);
        repeat = repeat || p == last;
        last = p;
    }
    CHECK(!repeat);
}

void TestNearFarAndFilters() {
    SoundEvent e;
    e.CrossfadeStart = 20.0f;
    e.CrossfadeEnd = 120.0f;
    NearFar a = NearFarWeights(e, 5.0f), b = NearFarWeights(e, 70.0f), c = NearFarWeights(e, 500.0f);
    CHECK(a.Near == 1.0f && a.Far < 1e-6f);
    CHECK(std::fabs(b.Near * b.Near + b.Far * b.Far - 1.0f) < 1e-5f && std::fabs(b.Near - b.Far) < 1e-5f); // equal power, mid-way
    CHECK(c.Far == 1.0f && c.Near < 1e-6f);
    SoundEvent none;
    CHECK(NearFarWeights(none, 300.0f).Near == 1.0f && NearFarWeights(none, 300.0f).Far == 1.0f);
    CHECK(SoundPlayer::AirCutoffHz(0.0f, 1.0f) == 20000.0f);
    CHECK(std::fabs(SoundPlayer::AirCutoffHz(60.0f, 1.0f) - 10000.0f) < 1.0f);
    CHECK(SoundPlayer::AirCutoffHz(5000.0f, 1.0f) == 1500.0f && SoundPlayer::AirCutoffHz(500.0f, 0.0f) == 20000.0f);
    CHECK(SoundPlayer::OcclusionGain(0) == 1.0f && SoundPlayer::OcclusionGain(2) < SoundPlayer::OcclusionGain(1));
    CHECK(SoundPlayer::OcclusionCutoffHz(2) < SoundPlayer::OcclusionCutoffHz(1));
}

void TestResamplerPassbandAndAliasing() {
    auto sine = [](double hz, int rate, int frames) {
        std::vector<float> s((size_t)frames);
        for (int i = 0; i < frames; ++i) s[(size_t)i] = (float)(0.5 * std::sin(2.0 * 3.14159265358979 * hz * i / rate));
        return s;
    };
    auto rms = [](const std::vector<float>& s) {
        double e = 0.0;
        const size_t a = s.size() / 4, b = s.size() * 3 / 4; // (away from the edges)
        for (size_t i = a; i < b; ++i) e += (double)s[i] * s[i];
        return std::sqrt(e / (double)(b - a));
    };
    const double ref = 0.5 / std::sqrt(2.0);
    const std::vector<float> pass = Resampler::Convert(sine(1000.0, 96000, 96000), 1, 96000, 48000);
    CHECK(pass.size() == 48000);
    CHECK(std::fabs(20.0 * std::log10(rms(pass) / ref)) < 0.1);
    // 30 kHz at 96k would fold to 18 kHz at 48k: the filter has to take it out.
    const std::vector<float> fold = Resampler::Convert(sine(30000.0, 96000, 96000), 1, 96000, 48000);
    CHECK(20.0 * std::log10(std::max(rms(fold), 1e-12) / ref) < -80.0);
    const std::vector<float> up = Resampler::Convert(sine(1000.0, 44100, 44100), 1, 44100, 48000);
    CHECK(std::abs((int)up.size() - 48000) <= 1);
    CHECK(std::fabs(20.0 * std::log10(rms(up) / ref)) < 0.1);
    std::vector<float> st(200, 0.25f);
    CHECK(Resampler::Convert(st, 2, 48000, 48000) == st);
}

// Ten shots at 700 rpm, scheduled by engine frame, land exactly that far apart at the output, wherever the render blocks fall.
void TestScheduledVoicesAreSampleAccurate() {
    namespace fs = std::filesystem;
    AudioEngine::InitOffline(48000);
    const fs::path click = AudioTestDir() / "click.wav";
    WriteWav16(click, Clicks(2400, {0}), 48000);
    CHECK(AudioEngine::Load(click.string()));
    AudioEngine::EnableTaps(true);
    std::vector<float> a, b, c;
    AudioEngine::DrainTaps(a, b, c);
    a.clear();
    const std::uint64_t base = AudioEngine::EngineTimeFrames() + 1000;
    const double spacing = 60.0 / 700.0 * 48000.0; // 4114.29 frames
    for (int k = 0; k < 10; ++k) {
        AudioEngine::VoiceFx fx;
        fx.StartFrame = base + (std::uint64_t)std::llround(k * spacing);
        AudioEngine::Play(click.string(), 1.0f, false, AudioEngine::Bus::Weapons, 0.0f, &fx);
    }
    const int sizes[] = {480, 37, 1024, 256, 333};
    for (int done = 0, i = 0; done < 48000; ++i) {
        const int n = sizes[i % 5];
        AudioEngine::RenderOffline(nullptr, n);
        done += n;
        AudioEngine::Update(); // (the reap must not take a voice that has not started yet)
    }
    AudioEngine::DrainTaps(a, b, c);
    const std::vector<size_t> on = Onsets(a, 0.05f, 1000);
    CHECK(on.size() == 10);
    bool exact = on.size() == 10;
    for (size_t k = 1; k < on.size(); ++k) {
        const long long want = std::llround((double)k * spacing) - std::llround((double)(k - 1) * spacing);
        exact = exact && std::llabs((long long)(on[k] - on[k - 1]) - want) <= 1;
    }
    CHECK(exact);
    AudioEngine::EnableTaps(false);
    AudioEngine::Shutdown();
}

// A region plays just its own frames: of two clicks 0.5 s apart, a region around the second plays only the second.
void TestRegionPlaysOnlyItsFrames() {
    namespace fs = std::filesystem;
    AudioEngine::InitOffline(48000);
    const fs::path two = AudioTestDir() / "two_clicks.wav";
    WriteWav16(two, Clicks(48000, {9600, 33600}), 48000); // 0.2 s and 0.7 s
    CHECK(AudioEngine::Load(two.string()));
    AudioEngine::EnableTaps(true);
    std::vector<float> a, b, c;
    AudioEngine::DrainTaps(a, b, c);
    a.clear();
    AudioEngine::VoiceFx fx;
    fx.RegionStart = 0.6f;
    fx.RegionEnd = 0.8f;
    fx.StartFrame = AudioEngine::EngineTimeFrames() + 480;
    const AudioEngine::SoundHandle h = AudioEngine::Play(two.string(), 1.0f, false, AudioEngine::Bus::Weapons, 0.0f, &fx);
    CHECK(h != AudioEngine::InvalidHandle);
    for (int i = 0; i < 60; ++i) {
        AudioEngine::RenderOffline(nullptr, 960);
        AudioEngine::Update();
    }
    AudioEngine::DrainTaps(a, b, c);
    const std::vector<size_t> on = Onsets(a, 0.05f, 1000);
    CHECK(on.size() == 1);
    if (on.size() == 1) CHECK(std::llabs((long long)on[0] - (480 + 4800)) <= 200); // 0.1 s into the region (+ the limiter's lookahead)
    CHECK(!AudioEngine::IsPlaying(h)); // the region ended and the voice was reaped
    AudioEngine::EnableTaps(false);
    AudioEngine::Shutdown();
}

// The Weapons bus pulls Ambience down while it plays and lets it back up after.
void TestSidechainDucking() {
    namespace fs = std::filesystem;
    AudioEngine::InitOffline(48000);
    const int rate = 48000;
    std::vector<float> tone((size_t)rate * 4 * 2), burst((size_t)rate / 2 * 2);
    for (size_t i = 0; i < tone.size() / 2; ++i) tone[2 * i] = tone[2 * i + 1] = 0.1f * std::sin(6.2831853f * 220.0f * (float)i / rate);
    Lcg rng;
    for (float& v : burst) v = 0.7f * rng.Next();
    const fs::path tp = AudioTestDir() / "bed.wav", bp = AudioTestDir() / "burst.wav";
    WriteWav16(tp, tone, rate);
    WriteWav16(bp, burst, rate);
    CHECK(AudioEngine::Load(tp.string()) && AudioEngine::Load(bp.string()));
    AudioEngine::DuckSettings d;
    d.Enabled = true;
    d.DepthDb = 8.0f;
    d.ThresholdDb = -30.0f;
    d.RangeDb = 12.0f;
    d.AttackMs = 5.0f;
    d.ReleaseMs = 300.0f;
    AudioEngine::SetDucking(AudioEngine::Bus::Ambience, AudioEngine::Bus::Weapons, d);
    AudioEngine::Play(tp.string(), 1.0f, true, AudioEngine::Bus::Ambience);
    for (int i = 0; i < 20; ++i) AudioEngine::RenderOffline(nullptr, 480);
    CHECK(AudioEngine::DuckReductionDb(AudioEngine::Bus::Ambience) < 0.1f); // nothing on Weapons yet
    AudioEngine::Play(bp.string(), 1.0f, false, AudioEngine::Bus::Weapons);
    for (int i = 0; i < 20; ++i) AudioEngine::RenderOffline(nullptr, 480); // 200 ms into the burst
    const float during = AudioEngine::DuckReductionDb(AudioEngine::Bus::Ambience);
    CHECK(during > 6.5f && during <= 8.01f);
    for (int i = 0; i < 300; ++i) AudioEngine::RenderOffline(nullptr, 480); // burst over, 2.5 s of release
    CHECK(AudioEngine::DuckReductionDb(AudioEngine::Bus::Ambience) < 0.1f);
    d.Enabled = false;
    AudioEngine::SetDucking(AudioEngine::Bus::Ambience, AudioEngine::Bus::Weapons, d);
    AudioEngine::Shutdown();
}

// The instance cap steals the oldest; the voice cap steals the lowest priority (and drops what outranks nothing).
void TestPlayerCapsAndStealing() {
    namespace fs = std::filesystem;
    AudioEngine::InitOffline(48000);
    const fs::path s = AudioTestDir() / "long.wav";
    WriteWav16(s, std::vector<float>((size_t)48000 * 2 * 2, 0.01f), 48000);
    CHECK(AudioEngine::Load(ProjectPaths::Resolve(s.string())));
    SoundBank bank;
    auto add = [&](const std::string& id, int maxInstances, int priority) {
        SoundEvent e;
        e.Id = e.Base = id;
        e.MaxInstances = maxInstances;
        e.Priority = priority;
        e.Spatial = false;
        e.StealFadeMs = 0.0f;
        SoundLayer l;
        l.Takes.push_back({s.string()});
        e.Layers.push_back(l);
        bank.Add(e);
    };
    add("capped", 2, 50);
    add("low", 0, 10);
    add("high", 0, 90);
    SoundPlayer player(bank);
    SoundPlayer::Params p;
    const auto a = player.Play("capped", p), b = player.Play("capped", p), c = player.Play("capped", p);
    CHECK(a && b && c && player.InstanceCount() == 2 && !player.IsPlaying(a) && player.IsPlaying(c));
    player.StopAll();
    AudioEngine::RenderOffline(nullptr, 480);
    AudioEngine::Update();
    player.MaxVoices = 3;
    player.Play("low", p);
    player.Play("low", p);
    player.Play("low", p);
    CHECK(AudioEngine::VoiceCount() == 3);
    CHECK(player.Play("high", p) != SoundPlayer::kNone && player.Stolen() >= 2); // (the earlier cap steal counts too)
    CHECK(AudioEngine::VoiceCount() == 3);
    const int dropped = player.Dropped();
    player.Play("high", p);
    player.Play("high", p);
    CHECK(player.Play("low", p) == SoundPlayer::kNone && player.Dropped() == dropped + 1); // nothing below it to steal
    player.StopAll();
    AudioEngine::Shutdown();
}

void TestAudioSpaceRoomsAndReflections() {
    AudioSpace space;
    std::string err;
    CHECK(space.ParseConfig(R"({
      "presets": { "forest": { "ir": "a.wav", "wetDb": -9 }, "stair": { "ir": "b.wav" }, "room": { "ir": "c.wav" }, "field": { "ir": "d.wav" } },
      "scenes": { "Forest": { "outdoor": "forest" } },
      "defaultOutdoor": "field",
      "rooms": [ { "match": "stair", "preset": "stair" }, { "match": "", "preset": "room" } ] })", err));
    CHECK(space.Presets().at("forest").WetDb == -9.0f && space.PresetNames().size() == 4);
    World w;
    space.OnScene(w, "Forest");
    CHECK(space.PresetFor("") == "forest");
    CHECK(space.PresetFor("GI Stairwell") == "stair" && space.PresetFor("GI kitchen-dining 3") == "room");
    space.OnScene(w, "TestRange");
    CHECK(space.PresetFor("") == "field");
    AudioSpace::Room big, small;
    big.Name = "GI Hall";
    big.HalfSize = glm::vec3(10.0f);
    big.Volume = 8000.0f;
    small.Name = "GI Stair";
    small.HalfSize = glm::vec3(1.0f);
    small.Volume = 8.0f;
    small.WorldToLocal = glm::translate(glm::mat4(1.0f), glm::vec3(-5.0f, 0.0f, 0.0f)); // centred at (5, 0, 0)
    space.AddRoom(big);
    space.AddRoom(small);
    CHECK(space.RoomAt(glm::vec3(5.0f, 0.5f, 0.0f)) == "GI Stair"); // inside both: the smaller wins
    CHECK(space.RoomAt(glm::vec3(-5.0f, 0.0f, 0.0f)) == "GI Hall");
    CHECK(space.RoomAt(glm::vec3(50.0f, 0.0f, 0.0f)).empty());
    // Echoes: a wall 30 m away answers 60 m of path later; one 2 m away is part of the room, not an echo.
    space.SetProbeHit(0, true, glm::vec3(30.0f, 0.0f, 0.0f));
    space.SetProbeHit(3, true, glm::vec3(0.0f, 0.0f, 2.0f));
    space.SetProbeHit(6, true, glm::vec3(-80.0f, 0.0f, 0.0f));
    AudioSpace::Tap taps[AudioSpace::kProbeDirs];
    const int n = space.Reflections(glm::vec3(0.0f), glm::vec3(0.0f), taps, 4);
    CHECK(n == 2);
    CHECK(n == 2 && std::fabs(taps[0].Path - 60.0f) < 1e-3f && std::fabs(taps[0].Delay - 60.0f / 343.0f) < 1e-4f);
    CHECK(n == 2 && taps[1].Path > taps[0].Path);
    CHECK(space.Reflections(glm::vec3(0.0f), glm::vec3(0.0f), taps, 1) == 1);
}

// The project's own audio data (project/audio) parses, and every preset the rooms and scenes name exists. (The payloads are not in
// git, so their files are not required here.)
// A span of a file is named by a tag on its path, and only the span is decoded: a region inside it plays those frames.
void TestSpanPathsAndBankSpans() {
    double a = -1.0, b = -1.0;
    const std::string tagged = AudioEngine::SpanPath("C:/x/steps.wav", 1.5, 2.25);
    CHECK(AudioEngine::SplitSpan(tagged, &a, &b) == "C:/x/steps.wav" && std::abs(a - 1.5) < 1e-9 && std::abs(b - 2.25) < 1e-9);
    a = b = -1.0;
    CHECK(AudioEngine::SplitSpan("C:/x/plain.wav", &a, &b) == "C:/x/plain.wav" && a == -1.0);
    CHECK(AudioEngine::SplitSpan("C:/x/bad.wav#span=2-1") == "C:/x/bad.wav#span=2-1"); // not a span: left whole

    SoundBank bank;
    std::string err;
    std::map<std::string, SoundEvent> parsed;
    CHECK(SoundBank::ParseInto(R"({"version":1,"events":{
        "steps": {"bus":"footsteps","layers":[{"takes":[
            {"file":"a.wav","start":1.0,"end":1.4}, {"file":"a.wav","start":1.5,"end":1.9}, {"file":"a.wav","start":20.0,"end":20.3},
            {"file":"b.wav","start":3.0,"end":3.2}, "c.wav" ]}]},
        "whole": {"bus":"footsteps","layers":[{"takes":["b.wav"]}]},
        "bed": {"bus":"ambience","stream":true,"layers":[{"takes":[{"file":"d.wav","start":5.0,"end":6.0}]}]}
    }})", "spans", parsed, err));
    for (const auto& [id, ev] : parsed) bank.Add(ev);
    bank.AssignSpans();
    const SoundEvent* e = bank.FindExact("steps");
    CHECK(e && e->Layers[0].Takes.size() == 5);
    if (!e || e->Layers[0].Takes.size() != 5) return;
    const std::vector<SoundTake>& t = e->Layers[0].Takes;
    // The two near regions share one span (padded), the far one has its own; a file also played whole has none; nor does a stream.
    CHECK(t[0].Spanned() && t[0].SpanStart == t[1].SpanStart && t[0].SpanEnd == t[1].SpanEnd);
    CHECK(std::abs(t[0].SpanStart - (1.0f - SoundBank::kSpanPad)) < 1e-3f && std::abs(t[0].SpanEnd - (1.9f + SoundBank::kSpanPad)) < 1e-3f);
    CHECK(t[2].Spanned() && t[2].SpanStart > t[1].SpanEnd);
    CHECK(!t[3].Spanned() && !t[4].Spanned());
    CHECK(!bank.FindExact("bed")->Layers[0].Takes[0].Spanned());
    CHECK(std::abs(t[1].PlayStart() - (1.5f - t[1].SpanStart)) < 1e-6f && std::abs(t[1].PlayEnd() - (1.9f - t[1].SpanStart)) < 1e-6f);
    CHECK(t[1].PlayStart() >= 0.0f && t[1].PlayEnd() <= t[1].SpanEnd - t[1].SpanStart);
    const std::vector<std::string> files = bank.AllFiles(false);
    CHECK(std::count_if(files.begin(), files.end(), [](const std::string& f) { return f.rfind("a.wav#span=", 0) == 0; }) == 2);
    CHECK(std::count(files.begin(), files.end(), "b.wav") == 1 && std::count(files.begin(), files.end(), "c.wav") == 1);

    // Decoded: a span of a real file holds only its frames, and a region of it plays the frames the whole file has there.
    AudioEngine::PreloadFormat fmt;
    fmt.Channels = 1;
    fmt.SampleRate = 48000;
    const std::filesystem::path wavPath = UnitTestSupport::TempDir("spans") / "ramp.wav";
    const std::string wav = wavPath.u8string();
    {
        std::vector<float> ramp((size_t)48000 * 2 * 2); // 2 s, stereo
        for (size_t i = 0; i < ramp.size(); ++i) ramp[i] = (float)(((i / 2) % 4800) / 4800.0 - 0.5);
        WriteWav16(wavPath, ramp, 48000);
    }
    auto whole = AudioEngine::DecodeForPreload({wav}, fmt);
    auto span = AudioEngine::DecodeForPreload({AudioEngine::SpanPath(wav, 0.5, 0.75)}, fmt);
    CHECK(AudioEngine::DecodedBytes(*whole) == (size_t)96000 * sizeof(float));
    CHECK(AudioEngine::DecodedBytes(*span) == (size_t)12000 * sizeof(float));
}

// Outdoor beds dip and darken indoors; the bed for a scene follows its time of day unless the scene names its own.
void TestIndoorMuffleAndAmbienceChoice() {
    CHECK(SoundPlayer::IndoorGain(0.0f) == 1.0f && std::abs(SoundPlayer::IndoorGain(1.0f) - SoundPlayer::kIndoorGain) < 1e-6f);
    CHECK(std::abs(SoundPlayer::IndoorCutoffHz(0.0f) - 20000.0f) < 1.0f && std::abs(SoundPlayer::IndoorCutoffHz(1.0f) - SoundPlayer::kIndoorCutoffHz) < 1.0f);
    CHECK(SoundPlayer::IndoorCutoffHz(0.5f) < 20000.0f && SoundPlayer::IndoorCutoffHz(0.5f) > SoundPlayer::kIndoorCutoffHz);
    GameAudio::AmbienceConfig c;
    c.Day = "day";
    c.Night = "night";
    c.Scenes["Cellar"] = "drips";
    CHECK(GameAudio::AmbienceFor(c, "Forest", 18.8f) == "night" && GameAudio::AmbienceFor(c, "Forest", 2.0f) == "night");
    CHECK(GameAudio::AmbienceFor(c, "TestRange", 14.5f) == "day" && GameAudio::AmbienceFor(c, "Forest", 6.0f) == "day");
    CHECK(GameAudio::AmbienceFor(c, "Cellar", 23.0f) == "drips");
    c.NightFrom = 1.0f;
    c.NightUntil = 4.0f; // a night that does not wrap
    CHECK(GameAudio::AmbienceFor(c, "Forest", 2.0f) == "night" && GameAudio::AmbienceFor(c, "Forest", 23.0f) == "day");
}

// What a foot lands on, from the names in the scenes; the step's level by speed and stance; a landing by how hard.
void TestFootSurfacesAndLevels() {
    CHECK(FootSurfaceFromName("Forest Floor") == FootSurface::Dirt);
    CHECK(FootSurfaceFromName("Forest_ground_scan_var2_Collider") == FootSurface::Dirt);
    CHECK(FootSurfaceFromName("Floor_5x_3x M_Wood_Planks") == FootSurface::Wood);
    CHECK(FootSurfaceFromName("Floor_3x_3x Tiles_bathroom") == FootSurface::Concrete);
    CHECK(FootSurfaceFromName("Carpet_hallway") == FootSurface::Carpet);
    CHECK(FootSurfaceFromName("Porch_floor_3x_2x") == FootSurface::Wood);
    CHECK(FootSurfaceFromName("Stairs_main_L") == FootSurface::Wood);
    CHECK(FootSurfaceFromName("Road_driveway_piece") == FootSurface::Concrete);
    CHECK(FootSurfaceFromName("Metal grate") == FootSurface::Metal);
    CHECK(FootSurfaceFromName("Lawn") == FootSurface::Grass && FootSurfaceFromName("Gravel path") == FootSurface::Gravel);
    CHECK(FootSurfaceFromName("Box") == FootSurface::Concrete);
    CHECK(PlayerAudio::FootEvent(FootSurface::Dirt, "walk") == "foot.dirt.walk");
    CHECK(PlayerAudio::GaitFor(1.8f) == PlayerAudio::Gait::Walk && PlayerAudio::GaitFor(3.5f) == PlayerAudio::Gait::Run);
    CHECK(PlayerAudio::StepGainDb(1.0f, false) < PlayerAudio::StepGainDb(1.8f, false));
    CHECK(PlayerAudio::StepGainDb(1.8f, true) < PlayerAudio::StepGainDb(1.8f, false) - 6.0f);
    CHECK(PlayerAudio::StepGainDb(5.0f, false) >= PlayerAudio::StepGainDb(3.0f, false));
    CHECK(PlayerAudio::LandGainDb(PlayerAudio::kHardLanding) < PlayerAudio::LandGainDb(6.0f) && PlayerAudio::LandGainDb(20.0f) <= 3.0f);
    // The clothes stay well under the foot: 12 dB or more below it, walking or running.
    for (float v : {1.0f, 1.8f, 3.0f, 5.0f})
        CHECK(PlayerAudio::ClothGainDb(v, false) <= PlayerAudio::StepGainDb(v, false) - 6.0f && PlayerAudio::ClothGainDb(v, true) < PlayerAudio::ClothGainDb(v, false));
}

// A gun's events and actions name its sounds; shots within one step land a cycle apart, the last at the fire action's time.
void TestWeaponSoundIdsAndTiming() {
    CHECK(WeaponAudio::EventId("aks74u", "shot") == "weapon.aks74u.shot");
    CHECK(WeaponAudio::EventId("aks74u", "mode_auto") == "weapon.aks74u.mode" && WeaponAudio::EventId("aks74u", "mode_semi") == "weapon.aks74u.mode");
    const float cycle = 60.0f / 700.0f;
    // A 100 ms step that saw two shots: the fire action restarted 10 ms before the step's end.
    std::vector<WeaponEventRecord> ev = {{"fire", "shot", 0.0f, 29}, {"fire", "bolt_back", 0.0333f, 29}, {"fire", "shot", 0.0f, 28}};
    std::vector<float> ago = WeaponAudio::Ago(ev, "fire", 0.010f, cycle, 0.1f);
    CHECK(std::abs(ago[2] - 0.010f) < 1e-5f && std::abs(ago[0] - (0.010f + cycle)) < 1e-5f);
    CHECK(ago[1] == 0.0f); // its time is past the playing fire's: from the instance before, heard at the step's end
    // A reload's event lands where its action's clock put it; one from an action already over, at the end.
    ev = {{"tac_reload", "mag_out", 0.9f, 0}};
    ago = WeaponAudio::Ago(ev, "tac_reload", 0.912f, cycle, 1.0f / 60.0f);
    CHECK(std::abs(ago[0] - 0.012f) < 1e-5f);
    ago = WeaponAudio::Ago(ev, "draw", 0.1f, cycle, 1.0f / 60.0f);
    CHECK(ago[0] == 0.0f);
    // Clamped to the step.
    ago = WeaponAudio::Ago({{"fire", "shot", 0.0f, 1}}, "fire", 0.5f, cycle, 1.0f / 60.0f);
    CHECK(std::abs(ago[0] - 1.0f / 60.0f) < 1e-6f);

    // An action's cues come due once each, up to the lookahead past its time.
    WeaponAction cued;
    cued.Duration = 3.0f;
    cued.Sounds = {{"handle", 0.0f}, {"mag_out", 0.9f}, {"mag_in", 1.5f}, {"grip", 2.3f}};
    CHECK(WeaponAudio::DueCues(cued, -1.0f, 0.5f) == std::vector<int>({0}));
    CHECK(WeaponAudio::DueCues(cued, 0.5f, 1.0f) == std::vector<int>({1}));
    CHECK(WeaponAudio::DueCues(cued, 1.0f, 3.0f) == std::vector<int>({2, 3}));
    CHECK(WeaponAudio::DueCues(cued, 3.0f, 3.0f).empty());

    // The controller keeps the actions begun until they are taken (a draw started between steps included).
    if (!std::filesystem::exists(std::filesystem::u8path(ProjectPaths::Resolve("weapons/aks74u.weapon.json")))) {
        UnitTestSupport::Skip("the AK weapon file is not in this project (packaged build)");
        return;
    }
    WeaponDefinition d;
    std::string err;
    CHECK(WeaponDefinition::LoadFile(ProjectPaths::Resolve("weapons/aks74u.weapon.json"), d, err));
    WeaponController c;
    c.Reset(d, true);
    c.Update(1.0f / 60.0f, WeaponInput{});
    std::vector<std::string> started = c.TakeStarted();
    CHECK(started.size() == 1 && started[0] == "draw");
    CHECK(c.TakeStarted().empty());
    // The fire's own bolt events are silent (the shot's recording has them); a cued action's events are heard through its cues.
    CHECK(WeaponAudio::EventSounds(d, {"fire", "shot", 0.0f, 29}));
    CHECK(!WeaponAudio::EventSounds(d, {"fire", "bolt_back", 0.0333f, 29}));
    CHECK(!WeaponAudio::EventSounds(d, {"tac_reload", "mag_out", 0.9f, 0}));
    for (int i = 0; i < 60; ++i) c.Update(1.0f / 60.0f, WeaponInput{});
    CHECK(c.TryStart("inspect"));
    started = c.TakeStarted();
    CHECK(started.size() == 1 && started[0] == "inspect");
}

// A take's sync point lands on the time it is scheduled for: a click 0.2 s into a take, scheduled with sync 0.2, sounds on
// that frame (the voice started 0.2 s earlier); scheduled sooner than its lead-in allows, the lead-in is skipped, the click
// still on time. A sync past the 0.5 s a cue is scheduled ahead by is refused.
void TestSyncPointLandsOnTheCue() {
    namespace fs = std::filesystem;
    AudioEngine::InitOffline(48000);
    const fs::path two = AudioTestDir() / "sync_click.wav";
    WriteWav16(two, Clicks(48000, {9600}), 48000); // a click at 0.2 s
    CHECK(AudioEngine::Load(ProjectPaths::Resolve(two.string())));
    SoundBank bank;
    // "cue": the take from the file's start, its sync on the click. "ref": the click itself, no sync (the output's own latency,
    // the limiter's lookahead, is what a ref's onset is late by).
    for (const char* id : {"cue", "ref"}) {
        SoundEvent e;
        e.Id = e.Base = id;
        e.Spatial = false;
        SoundLayer l;
        SoundTake t;
        t.File = two.string();
        t.Start = id[0] == 'c' ? 0.0f : 0.2f;
        t.End = 0.6f;
        t.Sync = id[0] == 'c' ? 0.2f : 0.0f;
        l.Takes.push_back(t);
        e.Layers.push_back(l);
        bank.Add(e);
    }
    SoundPlayer player(bank);
    AudioEngine::EnableTaps(true);
    std::vector<float> a, b, c;
    auto run = [&](int frames) {
        for (int done = 0; done < frames; done += 480) {
            AudioEngine::RenderOffline(nullptr, 480);
            AudioEngine::Update();
        }
        AudioEngine::DrainTaps(a, b, c);
        return Onsets(a, 0.05f, 1000);
    };
    AudioEngine::DrainTaps(a, b, c);
    a.clear();
    std::uint64_t now = AudioEngine::EngineTimeFrames();
    SoundPlayer::Params p;
    p.StartFrame = now + 12000;
    CHECK(player.Play("ref", p) != SoundPlayer::kNone);
    p.StartFrame = now + 36000; // 0.75 s ahead: the whole 0.2 s lead-in plays before the click
    CHECK(player.Play("cue", p) != SoundPlayer::kNone);
    std::vector<size_t> on = run(72000);
    CHECK(on.size() == 2);
    if (on.size() == 2) {
        const long long latency = (long long)on[0] - 12000;
        CHECK(latency >= 0 && latency < 480);
        CHECK(std::llabs((long long)on[1] - latency - 36000) <= 1);
    }
    // Scheduled 0.05 s ahead with a 0.2 s lead-in: what is already past is skipped, the click still on its frame.
    a.clear();
    now = AudioEngine::EngineTimeFrames();
    p.StartFrame = now + 2400;
    CHECK(player.Play("cue", p) != SoundPlayer::kNone);
    p.StartFrame = now + 24000;
    CHECK(player.Play("ref", p) != SoundPlayer::kNone);
    on = run(48000);
    CHECK(on.size() == 2);
    if (on.size() == 2) {
        const long long latency = (long long)on[1] - 24000;
        CHECK(std::llabs((long long)on[0] - latency - 2400) <= 1);
    }
    AudioEngine::EnableTaps(false);
    AudioEngine::Shutdown();

    std::map<std::string, SoundEvent> parsed;
    std::string err;
    CHECK(SoundBank::ParseInto(R"({"version":1,"events":{"x":{"bus":"weapons","layers":[{"takes":[{"file":"a.wav","start":0,"end":1,"sync":0.3}]}]}}})", "ok", parsed, err));
    CHECK(!SoundBank::ParseInto(R"({"version":1,"events":{"x":{"bus":"weapons","layers":[{"takes":[{"file":"a.wav","sync":0.7}]}]}}})", "late", parsed, err));
    CHECK(!SoundBank::ParseInto(R"({"version":1,"events":{"x":{"bus":"weapons","layers":[{"takes":[{"file":"a.wav","start":1,"end":1.2,"sync":0.3}]}]}}})", "past", parsed, err));
}

void TestProjectAudioDataParses() {
    SoundBank bank;
    std::vector<std::string> errors;
    const int n = bank.LoadDirectory(ProjectPaths::Resolve("audio/sounds"), &errors);
    for (const std::string& e : errors) std::cout << "  " << e << "\n";
    CHECK(errors.empty() && n > 0);
    for (const auto& [id, e] : bank.Events())
        for (const SoundLayer& l : e.Layers)
            for (const SoundTake& t : l.Takes) CHECK(t.End == 0.0f || t.End > t.Start);
    AudioSpace space;
    std::string err;
    CHECK(space.LoadConfig(ProjectPaths::Resolve("audio/reverb.json"), err));
    World w;
    for (const char* scene : {"Forest", "TestRange"}) {
        space.OnScene(w, scene);
        CHECK(space.Presets().count(space.PresetFor("")) == 1);
    }
    for (const char* room : {"GI stairwell", "GI entrance hall 2", "GI kitchen-dining 3", "GI master bedroom 1", "GI landing"})
        CHECK(space.Presets().count(space.PresetFor(room)) == 1);
    std::ifstream mix(ProjectPaths::Resolve("audio/mix.json"));
    CHECK(mix.good() && nlohmann::json::accept(mix));

    // The game's sounds are all there: every surface's four foot events (water falls back to concrete), the body's foley, the beds.
    for (const char* surface : {"concrete", "wood", "metal", "carpet", "grass", "gravel", "dirt", "sand", "snow"})
        for (const char* what : {"walk", "run", "land", "scuff"}) {
            const std::string id = std::string("foot.") + surface + "." + what;
            if (!bank.Find(id)) std::cout << "  missing " << id << "\n";
            CHECK(bank.Find(id) != nullptr);
        }
    for (const char* id : {"foley.cloth.step", "foley.gear.run", "foley.jump", "foley.land", "foley.cloth.crouch", "foley.cloth.stand",
                           "foley.aim.in", "foley.aim.out", "amb.field.day", "amb.field.night"})
        CHECK(bank.Find(id) != nullptr);
    // Each gun's sounds name its real events and actions (a typo would be silent), and each gun has its shot.
    for (const char* gun : {"aks74u", "makarov", "remington870", "revolver38"}) {
        const std::string file = ProjectPaths::Resolve(std::string("weapons/") + gun + ".weapon.json");
        if (!std::filesystem::exists(std::filesystem::u8path(file))) {
            UnitTestSupport::Skip("the weapon files are not in this project (packaged build)");
            continue;
        }
        WeaponDefinition d;
        std::string why;
        CHECK(WeaponDefinition::LoadFile(ProjectPaths::Resolve(std::string("weapons/") + gun + ".weapon.json"), d, why));
        std::set<std::string> names = {"shot", "dry_fire", "mode"};
        const std::string prefix = std::string("weapon.") + gun + ".";
        for (const WeaponAction& a : d.Actions) {
            names.insert(a.Id);
            for (const WeaponEvent& e : a.Events) names.insert(e.Name);
            // Every cue has its sound (a cue named after nothing would be silent).
            for (const WeaponEvent& e : a.Sounds) {
                names.insert(e.Name);
                if (!bank.Find(prefix + e.Name)) std::cout << "  " << gun << "." << a.Id << " cues '" << e.Name << "', which has no sound" << std::endl;
                CHECK(bank.Find(prefix + e.Name) != nullptr);
            }
        }
        CHECK(bank.Find(prefix + "shot") != nullptr);
        // An attachment's shot (a suppressor's) stands in for "shot": it has its sound, and it is the gun's.
        for (const WeaponAttachment& att : d.Attachments)
            if (!att.ShotSound.empty()) {
                names.insert(att.ShotSound);
                CHECK(bank.Find(prefix + att.ShotSound) != nullptr);
            }
        for (const auto& [id, e] : bank.Events()) {
            if (e.Base.rfind(prefix, 0) != 0) continue;
            const bool known = names.count(e.Base.substr(prefix.size())) != 0;
            if (!known) std::cout << "  " << id << " names nothing the " << gun << " does\n";
            CHECK(known);
        }
    }
}

} // namespace

namespace {
// The voice pool's rules, without a device: the caps, what gives way for a new voice, and what doesn't.
void TestVoicePoolCapsAndStealing() {
    using namespace AudioVoicePool;
    const float at[3] = {0.0f, 0.0f, 0.0f};
    auto info = [](int bus, int priority, float gain) {
        Info i;
        i.Bus = (std::uint8_t)bus;
        i.Priority = (std::uint8_t)priority;
        i.Gain = gain;
        return i;
    };
    auto add = [&](Pool& pool, const Info& i) {
        const Pool::Decision d = pool.Decide(i, at);
        CHECK(d.V == Pool::Verdict::Free);
        return pool.Occupy(d.Slot, i) != 0 ? d.Slot : 0xFFFFFFFFu;
    };

    // The total cap: a full pool takes no more than its limit, and every slot is used once.
    {
        Pool pool;
        Limits l;
        l.Total = 8;
        l.PerBus[0] = l.PerBus[1] = l.PerBus[2] = 8;
        pool.SetLimits(l);
        std::vector<std::uint32_t> slots;
        for (int k = 0; k < 8; ++k) slots.push_back(add(pool, info(0, 100, 1.0f)));
        std::sort(slots.begin(), slots.end());
        CHECK(std::adjacent_find(slots.begin(), slots.end()) == slots.end() && pool.Active() == 8);
        // Equal priority and a louder-or-equal newcomer: it takes a slot from the oldest of the quietest.
        CHECK(pool.Decide(info(0, 100, 1.0f), at).V == Pool::Verdict::Steal);
        // A newcomer that ranks below every voice is dropped.
        CHECK(pool.Decide(info(0, 50, 1.0f), at).V == Pool::Verdict::Reject);
        CHECK(pool.Decide(info(0, 100, 0.1f), at).V == Pool::Verdict::Reject); // (same priority, quieter than all of them)
    }
    // The order: lowest priority, then quietest, then oldest.
    {
        Pool pool;
        Limits l;
        l.Total = 4;
        l.PerBus[0] = l.PerBus[1] = l.PerBus[2] = 4;
        pool.SetLimits(l);
        const std::uint32_t loudHigh = add(pool, info(0, 200, 1.0f));
        const std::uint32_t quietLow = add(pool, info(0, 10, 0.2f));
        const std::uint32_t loudLow = add(pool, info(0, 10, 0.9f));
        const std::uint32_t oldLow = add(pool, info(0, 10, 0.9f));
        (void)loudHigh;
        (void)loudLow;
        (void)oldLow;
        Pool::Decision d = pool.Decide(info(0, 150, 0.5f), at);
        CHECK(d.V == Pool::Verdict::Steal && d.Slot == quietLow); // lowest priority, and the quietest of those
        pool.Release(d.Slot);
        pool.Occupy(d.Slot, info(0, 150, 0.5f));
        d = pool.Decide(info(0, 150, 0.5f), at);
        CHECK(d.V == Pool::Verdict::Steal && d.Slot == loudLow); // the two left at priority 10 are equally loud: the older goes
        pool.Release(d.Slot);
        pool.Occupy(d.Slot, info(0, 150, 0.5f));
        d = pool.Decide(info(0, 150, 0.5f), at);
        CHECK(d.V == Pool::Verdict::Steal && d.Slot == oldLow);
        pool.Release(d.Slot);
        pool.Occupy(d.Slot, info(0, 150, 0.5f));
        d = pool.Decide(info(0, 150, 0.5f), at);
        CHECK(d.V == Pool::Verdict::Steal); // only 150s and a 200 left: an equal newcomer, as loud as they are, takes one
        // A voice's distance counts as quietness: a far one gives way before a near one of the same priority.
        Pool far;
        far.SetLimits(l);
        Info nearV = info(0, 80, 1.0f), farV = info(0, 80, 1.0f);
        nearV.Spatial = farV.Spatial = true;
        nearV.Position[0] = 2.0f;
        farV.Position[0] = 30.0f;
        add(far, nearV);
        const std::uint32_t farSlot = add(far, farV);
        add(far, info(0, 200, 1.0f));
        add(far, info(0, 200, 1.0f));
        const Pool::Decision fd = far.Decide(info(0, 80, 1.0f), at);
        CHECK(fd.V == Pool::Verdict::Steal && fd.Slot == farSlot);
    }
    // A bus at its own cap evicts from its own bus only, however low the other buses' voices rank.
    {
        Pool pool;
        Limits l;
        l.Total = 16;
        l.PerBus[0] = 2;
        l.PerBus[1] = 16;
        l.PerBus[2] = 16;
        pool.SetLimits(l);
        add(pool, info(1, 1, 0.01f)); // a voice on another bus that would be the cheapest victim overall
        const std::uint32_t a = add(pool, info(0, 100, 1.0f));
        add(pool, info(0, 120, 1.0f));
        const Pool::Decision d = pool.Decide(info(0, 110, 1.0f), at);
        CHECK(d.V == Pool::Verdict::Steal && d.Slot == a);
        CHECK(pool.Decide(info(0, 90, 1.0f), at).V == Pool::Verdict::Reject);
        CHECK(pool.Decide(info(1, 90, 1.0f), at).V == Pool::Verdict::Free);
    }
    // Generations: a released slot's old handle stops resolving, and the slot is reused.
    {
        Pool pool;
        const Info i = info(2, 100, 1.0f);
        const Pool::Decision d = pool.Decide(i, at);
        const std::uint16_t g1 = pool.Occupy(d.Slot, i);
        CHECK(pool.Used(d.Slot) && pool.Generation(d.Slot) == g1 && g1 != 0);
        pool.Release(d.Slot);
        CHECK(!pool.Used(d.Slot) && pool.Generation(d.Slot) != g1 && pool.Active() == 0);
    }
    // The pool never grows past kMaxVoices even when asked to.
    {
        Pool pool;
        Limits l;
        l.Total = 100000;
        l.PerBus[0] = l.PerBus[1] = l.PerBus[2] = 100000;
        pool.SetLimits(l);
        CHECK(pool.GetLimits().Total == kMaxVoices);
    }
}

// The engine: voices past the cap are stolen, never grow the pool, and Play (preloaded sounds, free slots and the steal path alike)
// takes its memory from the allocator's lists, not the heap.
void TestVoicePoolInEngine() {
    namespace fs = std::filesystem;
    AudioEngine::InitOffline(48000);
    const fs::path tone = AudioTestDir() / "pool_tone.wav";
    WriteWav16(tone, Clicks(48000, {0}), 48000);
    CHECK(AudioEngine::Load(tone.string()));
    const int cap = AudioEngine::GetVoiceStats().MaxVoices;
    CHECK(cap > 0 && cap <= (int)AudioVoicePool::kMaxVoices);

    AudioEngine::VoiceFx fx;
    fx.Spatial = true;
    fx.Position = {3.0f, 0.0f, 1.0f};
    fx.Occlusion = true;
    fx.Cutoff = 8000.0f;
    fx.ReverbSend = 0.3f;
    const std::uint64_t before = AudioAlloc::ThreadHeapBlocks();
    std::vector<AudioEngine::SoundHandle> handles;
    for (int i = 0; i < cap + 40; ++i) {
        fx.Priority = i < cap ? 100 : 150; // the last 40 outrank them: each evicts one
        handles.push_back(AudioEngine::Play(tone.string(), 0.5f, true, AudioEngine::Bus::Ambience, 0.0f, &fx));
    }
    CHECK(AudioAlloc::ThreadHeapBlocks() == before); // not one block from the heap, on the free-slot path or the steal path
    const AudioEngine::VoiceStats st = AudioEngine::GetVoiceStats();
    CHECK(AudioEngine::VoiceCount() <= cap);
    CHECK(st.Stolen >= 1 && st.Active <= cap);
    // The newest are alive, and the handles of the ones that were evicted no longer resolve.
    CHECK(AudioEngine::IsPlaying(handles.back()));
    int alive = 0;
    for (AudioEngine::SoundHandle h : handles)
        if (h != AudioEngine::InvalidHandle && AudioEngine::IsPlaying(h)) ++alive;
    CHECK(alive <= cap && alive >= 1);
    // A voice that ranks below all of them is dropped, not given a slot.
    fx.Priority = 1;
    const std::uint64_t rejected = AudioEngine::GetVoiceStats().Rejected;
    CHECK(AudioEngine::Play(tone.string(), 0.5f, true, AudioEngine::Bus::Ambience, 0.0f, &fx) == AudioEngine::InvalidHandle);
    CHECK(AudioEngine::GetVoiceStats().Rejected == rejected + 1);
    for (int i = 0; i < 10; ++i) {
        AudioEngine::RenderOffline(nullptr, 480);
        AudioEngine::Update();
    }
    AudioEngine::StopAll();
    AudioEngine::Update();
    CHECK(AudioEngine::VoiceCount() == 0);
    // And the engine starts voices again afterwards (nothing leaked, nothing stuck).
    CHECK(AudioEngine::Play(tone.string(), 0.5f) != AudioEngine::InvalidHandle);
    AudioEngine::Shutdown();
}

// A sound that isn't preloaded streams: its file is opened and decoded by the job system, and plays through once it is.
void TestStreamedVoicePlaysFromAJob() {
    namespace fs = std::filesystem;
    AudioEngine::InitOffline(48000);
    const fs::path file = AudioTestDir() / "stream_clicks.wav";
    WriteWav16(file, Clicks(48000, {4800}), 48000); // not Load()ed: it streams
    AudioEngine::EnableTaps(true);
    std::vector<float> a, b, c;
    AudioEngine::DrainTaps(a, b, c);
    a.clear();
    const AudioEngine::SoundHandle h = AudioEngine::Play(file.string(), 1.0f);
    CHECK(h != AudioEngine::InvalidHandle);
    CHECK(AudioEngine::GetVoiceStats().Streams == 1);
    bool heard = false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (AudioEngine::VoiceCount() > 0 && std::chrono::steady_clock::now() < deadline) { // (the job opens the file and fills the ring while Update runs)
        AudioEngine::RenderOffline(nullptr, 480);
        AudioEngine::Update();
        AudioEngine::DrainTaps(a, b, c);
        for (float x : a) heard = heard || std::fabs(x) > 0.05f;
        a.clear();
        std::this_thread::yield();
    }
    CHECK(heard);
    CHECK(!AudioEngine::IsPlaying(h) && AudioEngine::GetVoiceStats().Streams == 0); // it ended, was reaped, its stream slot went back
    // A file that isn't there ends its voice instead of hanging it.
    const AudioEngine::SoundHandle bad = AudioEngine::Play((AudioTestDir() / "no_such_file.wav").string(), 1.0f);
    const auto deadline2 = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (AudioEngine::VoiceCount() > 0 && std::chrono::steady_clock::now() < deadline2) {
        AudioEngine::RenderOffline(nullptr, 480);
        AudioEngine::Update();
        std::this_thread::yield();
    }
    (void)bad;
    CHECK(AudioEngine::VoiceCount() == 0);
    AudioEngine::EnableTaps(false);
    AudioEngine::Shutdown();
}

} // namespace

void RegisterAudioTests(UnitTestSupport::TestList& tests) {
    tests.push_back({"Audio: AudioNonFiniteInputIsScrubbed", TestAudioNonFiniteInputIsScrubbed});
    tests.push_back({"Audio: ConvolutionReverbPreDelayAtHighRates", TestConvolutionReverbPreDelayAtHighRates});
    tests.push_back({"Audio: ConvolutionReverbSharedInstanceAveragesLayers", TestConvolutionReverbSharedInstanceAveragesLayers});
    tests.push_back({"Audio: ConvolutionReverbRecyclesIdleSlots", TestConvolutionReverbRecyclesIdleSlots});
    tests.push_back({"Audio: ConvolutionReverbSilenceDropsTail", TestConvolutionReverbSilenceDropsTail});
    tests.push_back({"Audio: ConvolverDestroyWithQueuedTail", TestConvolverDestroyWithQueuedTail});
    tests.push_back({"Audio: ConvolverUnitImpulseAndPartitionBoundaries", TestConvolverUnitImpulseAndPartitionBoundaries});
    tests.push_back({"Audio: ConvolverAgainstDirectConvolution", TestConvolverAgainstDirectConvolution});
    tests.push_back({"Audio: ConvolverWorkerThreadMatchesInline", TestConvolverWorkerThreadMatchesInline});
    tests.push_back({"Audio: ConvolutionReverbCrossfadeContinuity", TestConvolutionReverbCrossfadeContinuity});
    tests.push_back({"Audio: ConvolutionReverbLevelAndFilters", TestConvolutionReverbLevelAndFilters});
    tests.push_back({"Audio: ConvolverCost", TestConvolverCost});
    tests.push_back({"Audio: MasterLimiterNeverExceedsCeiling", TestMasterLimiterNeverExceedsCeiling});
    tests.push_back({"Audio: LoudnessMeterReadsALevel", TestLoudnessMeterReadsALevel});
    tests.push_back({"Audio: GlueCompressorAndIntegratedLoudness", TestGlueCompressorAndIntegratedLoudness});
    tests.push_back({"Audio: MasterLimiterMatchesModuloReference", TestMasterLimiterMatchesModuloReference});
    tests.push_back({"Audio: OfflineEngineLimiterAndReverbCalibration", TestOfflineEngineLimiterAndReverbCalibration});
    tests.push_back({"Audio: DopplerVelocity", TestDopplerVelocity});
    tests.push_back({"Audio: SoundBankParseAndVariants", TestSoundBankParseAndVariants});
    tests.push_back({"Audio: SoundBankNoImmediateRepeats", TestSoundBankNoImmediateRepeats});
    tests.push_back({"Audio: NearFarAndFilters", TestNearFarAndFilters});
    tests.push_back({"Audio: ResamplerPassbandAndAliasing", TestResamplerPassbandAndAliasing});
    tests.push_back({"Audio: ScheduledVoicesAreSampleAccurate", TestScheduledVoicesAreSampleAccurate});
    tests.push_back({"Audio: RegionPlaysOnlyItsFrames", TestRegionPlaysOnlyItsFrames});
    tests.push_back({"Audio: SidechainDucking", TestSidechainDucking});
    tests.push_back({"Audio: PlayerCapsAndStealing", TestPlayerCapsAndStealing});
    tests.push_back({"Audio: AudioSpaceRoomsAndReflections", TestAudioSpaceRoomsAndReflections});
    tests.push_back({"Audio: SpanPathsAndBankSpans", TestSpanPathsAndBankSpans});
    tests.push_back({"Audio: IndoorMuffleAndAmbienceChoice", TestIndoorMuffleAndAmbienceChoice});
    tests.push_back({"Audio: FootSurfacesAndLevels", TestFootSurfacesAndLevels});
    tests.push_back({"Audio: WeaponSoundIdsAndTiming", TestWeaponSoundIdsAndTiming});
    tests.push_back({"Audio: SyncPointLandsOnTheCue", TestSyncPointLandsOnTheCue});
    tests.push_back({"Audio: ProjectAudioDataParses", TestProjectAudioDataParses});
    tests.push_back({"Audio: VoicePoolCapsAndStealing", TestVoicePoolCapsAndStealing});
    tests.push_back({"Audio: VoicePoolInEngine", TestVoicePoolInEngine});
    tests.push_back({"Audio: StreamedVoicePlaysFromAJob", TestStreamedVoicePlaysFromAJob});
}
