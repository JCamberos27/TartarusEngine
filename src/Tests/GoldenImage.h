#pragma once

#include <string>
#include <vector>

// Golden images for --smoke-test (TARTARUS_GOLDEN=check|update): each scene's Scene view, captured on a fixed frame,
// is shrunk to kWidth and compared with tests/golden/<scene>.png. The refactor's visual guard: a change to the
// renderer that alters a picture fails its scene, and `update` records the new look once it is the intended one.
//
// Shrinking does two jobs: the references stay small enough to commit, and the box filter averages away single-
// pixel noise (dither, temporal jitter) that is not a regression.
namespace GoldenImage {

constexpr int kWidth = 480;
// A pixel "differs" when any channel moved more than this many levels (of 255).
constexpr int kPixelThreshold = 24;

struct Image {
    int W = 0, H = 0;
    std::vector<unsigned char> Rgba; // top-down rows
};

// Box-filters a top-down RGBA image down to kWidth (aspect kept); a narrower image is returned as is.
Image Shrink(const std::vector<unsigned char>& rgba, int w, int h);

bool Load(const std::string& path, Image& out);
bool Save(const std::string& path, const Image& img);

struct Diff {
    bool SizeMatches = false;
    double FractionOver = 0.0; // pixels past kPixelThreshold, as a fraction of all pixels
    double MeanAbs = 0.0;      // mean absolute channel difference, in levels
    int MaxChannel = 0;
};
Diff Compare(const Image& reference, const Image& actual);

} // namespace GoldenImage
