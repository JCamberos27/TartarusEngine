#include "IesProfile.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <sstream>

namespace {
constexpr float kPi = 3.14159265358979f;

std::string Trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace((unsigned char)s[a])) ++a;
    while (b > a && std::isspace((unsigned char)s[b - 1])) --b;
    return s.substr(a, b - a);
}

// The numbers after the TILT line: separated by spaces, tabs, commas or line breaks, any number per line.
struct NumberStream {
    const std::string& s;
    size_t at;
    bool Next(float& out) {
        while (at < s.size() && (std::isspace((unsigned char)s[at]) || s[at] == ',')) ++at;
        if (at >= s.size()) return false;
        const char* begin = s.c_str() + at;
        char* end = nullptr;
        const double v = std::strtod(begin, &end);
        if (end == begin) return false;
        at += (size_t)(end - begin);
        out = (float)v;
        return std::isfinite(v);
    }
};

// Linear interpolation in an ascending sample list; `t` outside it clamps to the end samples.
void Segment(const std::vector<float>& xs, float x, int& i0, int& i1, float& t) {
    const int n = (int)xs.size();
    if (n == 1 || x <= xs.front()) { i0 = i1 = 0; t = 0.0f; return; }
    if (x >= xs.back()) { i0 = i1 = n - 1; t = 0.0f; return; }
    const int hi = (int)(std::upper_bound(xs.begin(), xs.end(), x) - xs.begin());
    i0 = hi - 1; i1 = hi;
    const float span = xs[i1] - xs[i0];
    t = span > 1e-6f ? (x - xs[i0]) / span : 0.0f;
}
} // namespace

bool IesProfile::Load(const std::string& path, std::string& error) {
    std::ifstream f(path, std::ios::binary);
    if (!f) { error = "can't open " + path; return false; }
    std::ostringstream ss;
    ss << f.rdbuf();
    return Parse(ss.str(), error);
}

bool IesProfile::Parse(const std::string& text, std::string& error) {
    *this = IesProfile{};
    // Header: an optional IESNA:LM-63 line, then [KEYWORD] lines, up to the TILT= line.
    size_t at = 0;
    bool haveTilt = false;
    std::string tilt;
    while (at < text.size()) {
        size_t eol = text.find('\n', at);
        if (eol == std::string::npos) eol = text.size();
        const std::string line = Trim(text.substr(at, eol - at));
        at = eol + 1;
        if (line.rfind("TILT", 0) == 0) {
            const size_t eq = line.find('=');
            tilt = eq == std::string::npos ? std::string() : Trim(line.substr(eq + 1));
            haveTilt = true;
            break;
        }
        if (line.size() > 2 && line[0] == '[') {
            const size_t close = line.find(']');
            if (close == std::string::npos) continue;
            std::string key = line.substr(1, close - 1);
            for (char& c : key) c = (char)std::toupper((unsigned char)c);
            const std::string value = Trim(line.substr(close + 1));
            std::string* dst = key == "MANUFAC" ? &Manufacturer : key == "LUMINAIRE" ? &Luminaire
                             : key == "LUMCAT" ? &CatalogNumber : key == "LAMP" ? &Lamp : nullptr;
            if (dst && dst->empty()) *dst = value;
        }
    }
    if (!haveTilt) { error = "no TILT= line (not an IES photometric file)"; return false; }

    NumberStream num{text, at > text.size() ? text.size() : at};
    float v = 0.0f;
    // TILT=INCLUDE carries the lamp tilt table inline: geometry, pair count, angles, factors. Skipped (it only
    // matters for HID lamps burned off-vertical). TILT=<file> names a separate file, which we don't follow.
    if (tilt == "INCLUDE") {
        float geometry = 0.0f, pairs = 0.0f;
        if (!num.Next(geometry) || !num.Next(pairs) || pairs < 0.0f || pairs > 10000.0f) { error = "bad TILT table"; return false; }
        for (int i = 0; i < 2 * (int)pairs; ++i) if (!num.Next(v)) { error = "bad TILT table"; return false; }
    }

    float lamps, lumensPerLamp, multiplier, nV, nH, photometricType, unitsType, width, length, height;
    float ballast, ballastLamp, watts;
    if (!num.Next(lamps) || !num.Next(lumensPerLamp) || !num.Next(multiplier) || !num.Next(nV) || !num.Next(nH) ||
        !num.Next(photometricType) || !num.Next(unitsType) || !num.Next(width) || !num.Next(length) || !num.Next(height) ||
        !num.Next(ballast) || !num.Next(ballastLamp) || !num.Next(watts)) {
        error = "the photometric header is cut short";
        return false;
    }
    (void)lamps; (void)lumensPerLamp; (void)watts;
    if ((int)photometricType != 1) {
        error = "Type " + std::string((int)photometricType == 2 ? "B" : "A") + " photometry (only Type C is supported)";
        return false;
    }
    const int vCount = (int)nV, hCount = (int)nH;
    if (vCount < 1 || hCount < 1 || vCount > 10000 || hCount > 10000) { error = "bad angle counts"; return false; }

    VerticalDeg.resize(vCount);
    HorizontalDeg.resize(hCount);
    Values.resize((size_t)vCount * hCount);
    for (float& a : VerticalDeg) if (!num.Next(a)) { error = "the vertical angles are cut short"; return false; }
    for (float& a : HorizontalDeg) if (!num.Next(a)) { error = "the horizontal angles are cut short"; return false; }
    const float scale = multiplier * (ballast > 0.0f ? ballast : 1.0f) * (ballastLamp > 0.0f ? ballastLamp : 1.0f);
    for (float& c : Values) {
        if (!num.Next(c)) { error = "the candela values are cut short"; return false; }
        c = std::max(c * scale, 0.0f);
    }
    if (!std::is_sorted(VerticalDeg.begin(), VerticalDeg.end()) || !std::is_sorted(HorizontalDeg.begin(), HorizontalDeg.end())) {
        error = "the angles aren't in ascending order";
        return false;
    }

    // Luminous opening: negative sizes mean round; units 1 = feet, 2 = metres.
    const float toMetres = (int)unitsType == 1 ? 0.3048f : 1.0f;
    SourceRadius = 0.5f * std::max(std::abs(width), std::abs(length)) * toMetres;

    PeakCandela = 0.0f;
    for (float c : Values) PeakCandela = std::max(PeakCandela, c);
    if (PeakCandela <= 0.0f) { error = "every candela value is zero"; return false; }

    Symmetric = hCount == 1;
    if (!Symmetric) { // a file can list every plane and still be round (the same column repeated)
        Symmetric = true;
        for (int h = 1; h < hCount && Symmetric; ++h)
            for (int i = 0; i < vCount; ++i)
                if (std::abs(Values[(size_t)h * vCount + i] - Values[i]) > 1e-3f * PeakCandela) { Symmetric = false; break; }
    }

    // Flux and cutoff, from the interpolated distribution on a 1 x 2 degree grid (midpoint rule).
    double flux = 0.0;
    float cutoff = 0.0f;
    const int steps = 180, hSteps = Symmetric ? 1 : 180;
    for (int i = 0; i < steps; ++i) {
        const float theta = (i + 0.5f) * 180.0f / steps;
        const double band = (std::cos((double)i / steps * kPi) - std::cos((double)(i + 1) / steps * kPi)) * 2.0 * kPi;
        double sum = 0.0;
        float bandPeak = 0.0f;
        for (int j = 0; j < hSteps; ++j) {
            const float c = Candela(theta, (j + 0.5f) * 360.0f / hSteps);
            sum += c;
            bandPeak = std::max(bandPeak, c);
        }
        flux += sum / hSteps * band;
        if (bandPeak > 1e-3f * PeakCandela) cutoff = (i + 1) * 180.0f / steps;
    }
    Lumens = (float)flux;
    CutoffDeg = std::max(cutoff, 1.0f);
    return true;
}

float IesProfile::Candela(float verticalDeg, float horizontalDeg) const {
    if (Values.empty()) return 0.0f;
    const int vCount = (int)VerticalDeg.size(), hCount = (int)HorizontalDeg.size();
    // Outside the measured vertical range there is no light (a 0-90 file lights nothing above the horizon).
    if (verticalDeg < VerticalDeg.front() - 1e-3f || verticalDeg > VerticalDeg.back() + 1e-3f) return 0.0f;

    int v0, v1; float vt;
    Segment(VerticalDeg, verticalDeg, v0, v1, vt);
    auto column = [&](int h) {
        const float* c = &Values[(size_t)h * vCount];
        return c[v0] + (c[v1] - c[v0]) * vt;
    };
    if (hCount == 1) return column(0);

    // Fold the horizontal angle into the range the file covers (LM-63's symmetries).
    float h = std::fmod(horizontalDeg, 360.0f);
    if (h < 0.0f) h += 360.0f;
    const float first = HorizontalDeg.front(), last = HorizontalDeg.back();
    if (first <= 0.0f && std::abs(last - 90.0f) < 1e-3f) {        // one quadrant, mirrored into all four
        if (h > 180.0f) h = 360.0f - h;
        if (h > 90.0f) h = 180.0f - h;
    } else if (first <= 0.0f && std::abs(last - 180.0f) < 1e-3f) { // one half, mirrored about the 0-180 plane
        if (h > 180.0f) h = 360.0f - h;
    } else if (std::abs(first - 90.0f) < 1e-3f && std::abs(last - 270.0f) < 1e-3f) { // the 90-270 half
        if (h < 90.0f || h > 270.0f) { h = 180.0f - h; if (h < 0.0f) h += 360.0f; }
    } else if (h > last) {                                           // a full circle short of 360: wrap
        const float span = 360.0f + first - last;
        const float t = span > 1e-6f ? (h - last) / span : 0.0f;
        return column(hCount - 1) + (column(0) - column(hCount - 1)) * t;
    } else if (h < first) {
        const float span = 360.0f + first - last;
        const float t = span > 1e-6f ? (h + 360.0f - last) / span : 0.0f;
        return column(hCount - 1) + (column(0) - column(hCount - 1)) * t;
    }
    int h0, h1; float ht;
    Segment(HorizontalDeg, h, h0, h1, ht);
    return column(h0) + (column(h1) - column(h0)) * ht;
}

std::vector<float> IesProfile::Bake(int width, int height) const {
    std::vector<float> out((size_t)width * height, 0.0f);
    if (PeakCandela <= 0.0f) return out;
    const float inv = 1.0f / PeakCandela;
    for (int j = 0; j < height; ++j) {
        const float h = (j + 0.5f) * 360.0f / height;
        for (int i = 0; i < width; ++i) {
            const float v = (i + 0.5f) * 180.0f / width;
            out[(size_t)j * width + i] = Candela(v, h) * inv;
        }
    }
    return out;
}
