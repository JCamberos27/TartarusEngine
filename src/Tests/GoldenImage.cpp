#include "Tests/GoldenImage.h"

#include "PngWrite.h"
#include "stb_image.h"

#include <algorithm>
#include <cstdlib>
#include <filesystem>

namespace GoldenImage {

Image Shrink(const std::vector<unsigned char>& rgba, int w, int h) {
    Image out;
    if (w <= 0 || h <= 0 || rgba.size() < (size_t)w * h * 4) return out;
    if (w <= kWidth) {
        out.W = w;
        out.H = h;
        out.Rgba = rgba;
        return out;
    }
    out.W = kWidth;
    out.H = std::max(1, (int)((long long)h * kWidth / w));
    out.Rgba.assign((size_t)out.W * out.H * 4, 0);
    for (int y = 0; y < out.H; ++y) {
        const int y0 = (int)((long long)y * h / out.H), y1 = std::max(y0 + 1, (int)((long long)(y + 1) * h / out.H));
        for (int x = 0; x < out.W; ++x) {
            const int x0 = (int)((long long)x * w / out.W), x1 = std::max(x0 + 1, (int)((long long)(x + 1) * w / out.W));
            unsigned sum[4] = {};
            for (int sy = y0; sy < y1; ++sy)
                for (int sx = x0; sx < x1; ++sx) {
                    const unsigned char* p = &rgba[((size_t)sy * w + sx) * 4];
                    for (int c = 0; c < 4; ++c) sum[c] += p[c];
                }
            const unsigned n = (unsigned)((y1 - y0) * (x1 - x0));
            unsigned char* o = &out.Rgba[((size_t)y * out.W + x) * 4];
            for (int c = 0; c < 4; ++c) o[c] = (unsigned char)((sum[c] + n / 2) / n);
        }
    }
    return out;
}

bool Load(const std::string& path, Image& out) {
    int w = 0, h = 0, channels = 0;
    unsigned char* data = stbi_load(path.c_str(), &w, &h, &channels, 4);
    if (!data) return false;
    out.W = w;
    out.H = h;
    out.Rgba.assign(data, data + (size_t)w * h * 4);
    stbi_image_free(data);
    return true;
}

bool Save(const std::string& path, const Image& img) {
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(path).parent_path(), ec);
    return PngWrite::ToFile(std::filesystem::path(path).u8string(), img.W, img.H, 4, img.Rgba.data(), img.W * 4);
}

Diff Compare(const Image& reference, const Image& actual) {
    Diff d;
    d.SizeMatches = reference.W == actual.W && reference.H == actual.H && !reference.Rgba.empty() &&
                    reference.Rgba.size() == actual.Rgba.size();
    if (!d.SizeMatches) return d;
    const size_t pixels = (size_t)reference.W * reference.H;
    size_t over = 0;
    double sum = 0.0;
    for (size_t i = 0; i < pixels; ++i) {
        int worst = 0;
        for (int c = 0; c < 3; ++c) { // alpha is forced opaque on capture; colour only
            const int delta = std::abs((int)reference.Rgba[i * 4 + c] - (int)actual.Rgba[i * 4 + c]);
            worst = std::max(worst, delta);
            sum += delta;
        }
        d.MaxChannel = std::max(d.MaxChannel, worst);
        if (worst > kPixelThreshold) ++over;
    }
    d.FractionOver = (double)over / (double)pixels;
    d.MeanAbs = sum / (double)(pixels * 3);
    return d;
}

} // namespace GoldenImage
