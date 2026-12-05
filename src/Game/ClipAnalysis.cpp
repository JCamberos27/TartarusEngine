#include "ClipAnalysis.h"

#include <algorithm>
#include <cmath>

namespace ClipAnalysis {

void Debounce(std::vector<char>& v, int minRun, bool cyclic) {
    const int n = (int)v.size();
    if (n == 0 || minRun < 1) return;
    auto flipRuns = [&](char value) {
        if (cyclic) {
            // Start somewhere outside a `value` run, so every run is seen whole.
            int start = -1;
            for (int i = 0; i < n; ++i)
                if (v[(size_t)i] != value) { start = i; break; }
            if (start < 0) return; // all `value`
            for (int k = 0; k < n;) {
                const int i = (start + k) % n;
                if (v[(size_t)i] != value) { ++k; continue; }
                int len = 0;
                while (k + len < n && v[(size_t)((start + k + len) % n)] == value) ++len;
                if (len <= minRun)
                    for (int j = 0; j < len; ++j) v[(size_t)((start + k + j) % n)] = (char)!value;
                k += len;
            }
            return;
        }
        for (int i = 0; i < n;) {
            if (v[(size_t)i] != value) { ++i; continue; }
            int len = 0;
            while (i + len < n && v[(size_t)(i + len)] == value) ++len;
            const bool touchesEnd = i == 0 || i + len == n;
            if (len <= minRun && !touchesEnd)
                for (int j = 0; j < len; ++j) v[(size_t)(i + j)] = (char)!value;
            i += len;
        }
    };
    flipRuns(0); // fill short gaps
    flipRuns(1); // drop short contacts
}

std::vector<float> FootHeights(const std::vector<glm::vec3>& heel, const std::vector<glm::vec3>& toe, float heelRest, float toeRest) {
    std::vector<float> h(std::min(heel.size(), toe.size()));
    for (size_t i = 0; i < h.size(); ++i) h[i] = std::min(heel[i].y - heelRest, toe[i].y - toeRest);
    return h;
}

std::vector<char> DetectContacts(const std::vector<float>& height, const ContactParams& p) {
    const int n = (int)height.size();
    std::vector<char> down((size_t)n, 0);
    if (n == 0) return down;
    float lo = 1e9f, hi = -1e9f;
    for (float h : height) { lo = std::min(lo, h); hi = std::max(hi, h); }
    if (!(lo < p.GroundTolerance)) return down;
    const bool still = hi - lo < p.StillRange;
    const float limit = lo + std::clamp(p.HeightFraction * (hi - lo), p.MinBand, std::max(p.MinBand, p.MaxBand));
    for (int i = 0; i < n; ++i) down[(size_t)i] = (char)(still || height[(size_t)i] <= limit);
    Debounce(down, p.MinRun, p.Loop);
    return down;
}

std::vector<Window> ContactWindows(const std::vector<char>& down, bool loop) {
    std::vector<Window> out;
    const int n = (int)down.size();
    if (n == 0) return out;
    bool all = true;
    for (char d : down) all = all && d;
    if (all) {
        out.push_back({0, n - 1});
        return out;
    }
    for (int i = 0; i < n; ++i) {
        const bool startsHere = down[(size_t)i] && (i == 0 ? !(loop && down[(size_t)(n - 1)]) : !down[(size_t)(i - 1)]);
        if (!startsHere) continue;
        int j = i;
        if (loop) {
            while (down[(size_t)((j + 1) % n)] && (j + 1) % n != i) j = (j + 1) % n;
        } else {
            while (j + 1 < n && down[(size_t)(j + 1)]) ++j;
        }
        out.push_back({i, j});
    }
    return out;
}

PlantStats MeasurePlant(const std::vector<glm::vec3>& heel, const std::vector<glm::vec3>& toe, float heelRest, float toeRest,
                        const Window& w, float fps, bool wrapContinuous) {
    PlantStats s;
    const int n = (int)std::min(heel.size(), toe.size());
    if (n == 0 || !(fps > 0.0f)) return s;
    const int len = WindowLength(w, n);
    s.Frames = len;
    const int trim = len >= 4 ? 1 : 0;
    int slideCount = 0;
    double slideSum = 0.0, heightSum = 0.0;
    for (int k = 0; k < len; ++k) {
        const int i = (w.Start + k) % n;
        const float hh = heel[(size_t)i].y - heelRest, th = toe[(size_t)i].y - toeRest;
        const float h = std::min(hh, th);
        heightSum += std::fabs(h);
        s.MaxHeight = std::max(s.MaxHeight, std::fabs(h));
        if (k < trim || k >= len - trim) continue;
        // The lower point's horizontal speed: a central difference over the window's frames, one-sided at the window's
        // ends and (positions that don't carry on across a loop's end) at the clip's.
        const std::vector<glm::vec3>& p = hh <= th ? heel : toe;
        int ka = std::max(k - 1, 0), kb = std::min(k + 1, len - 1);
        if (!wrapContinuous) {
            if ((w.Start + ka) % n > i) ka = k;
            if ((w.Start + kb) % n < i) kb = k;
        }
        const int a = (w.Start + ka) % n, b = (w.Start + kb) % n, steps = kb - ka;
        if (steps <= 0) continue;
        const float span = float(steps) / fps;
        const glm::vec3 d = p[(size_t)b] - p[(size_t)a];
        const float v = std::sqrt(d.x * d.x + d.z * d.z) / span;
        slideSum += v;
        s.MaxSlide = std::max(s.MaxSlide, v);
        ++slideCount;
    }
    s.MeanSlide = slideCount ? (float)(slideSum / slideCount) : 0.0f;
    s.MeanHeight = len ? (float)(heightSum / len) : 0.0f;
    return s;
}

bool ClosesOnItself(const std::vector<std::vector<glm::vec3>>& tracks, float tolerance) {
    for (const auto& t : tracks)
        if (t.size() >= 2 && glm::length(t.back() - t.front()) > tolerance) return false;
    return true;
}

float LoopSeamError(const std::vector<std::vector<glm::vec3>>& tracks, bool closed, int* worstTrack) {
    float worst = 0.0f;
    if (worstTrack) *worstTrack = -1;
    for (size_t k = 0; k < tracks.size(); ++k) {
        const auto& t = tracks[k];
        const size_t n = t.size();
        if (n < 4) continue;
        // Played order around the seam: ..., z, a, b | c, ... with c the frame played after b. A closed loop's last
        // frame is its first (b == t[0]), so c is the second frame; an open one wraps from the last frame to the first.
        const glm::vec3 z = t[n - 3], a = t[n - 2], b = t[n - 1];
        const glm::vec3 c = closed ? t[1] : t[0];
        // c should be where b's motion carries it: b + (b - a).
        const float e = glm::length(c - (2.0f * b - a));
        // Less the curvature the track has anyway at that point (the same second difference one frame earlier).
        const float base = glm::length(b - 2.0f * a + z);
        const float err = std::max(0.0f, e - base);
        if (err > worst) {
            worst = err;
            if (worstTrack) *worstTrack = (int)k;
        }
    }
    return worst;
}

float LoopSeamGap(const std::vector<std::vector<glm::vec3>>& tracks, int* worstTrack) {
    float worst = 0.0f;
    if (worstTrack) *worstTrack = -1;
    for (size_t k = 0; k < tracks.size(); ++k)
        if (tracks[k].size() >= 2) {
            const float g = glm::length(tracks[k].back() - tracks[k].front());
            if (g > worst) {
                worst = g;
                if (worstTrack) *worstTrack = (int)k;
            }
        }
    return worst;
}

} // namespace ClipAnalysis
