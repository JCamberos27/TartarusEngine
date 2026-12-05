#pragma once

#include <glm/glm.hpp>

#include <string>
#include <vector>

// What a baked clip does, measured on the retargeted skeleton: foot contacts and footsteps, how far a planted foot
// slides and how far off the ground it sits, stride / cadence / speed, and the loop seam. Pure functions over
// sampled positions (one entry per frame at a fixed rate), so the bake tool and the unit tests feed them the same way.
namespace ClipAnalysis {

// A cyclic or open on/off signal with its flicker taken out: gaps of `minRun` samples or fewer between two "on" runs
// are filled, then "on" runs of `minRun` or fewer dropped. A cyclic signal's runs may wrap past its end; an open one's
// runs touching either end are kept as they are (a contact at the clip's start is real even if it is short).
void Debounce(std::vector<char>& v, int minRun, bool cyclic = true);

struct ContactParams {
    // A foot is planted while its lowest point is within the bottom `HeightFraction` of its height range over the clip
    // (but at least `MinBand` and at most `MaxBand` meters) of its lowest height, and only in a clip where that lowest
    // height is under `GroundTolerance` (a foot that never comes down - a jump's air loop - never plants)...
    float HeightFraction = 0.2f;
    float MinBand = 0.015f, MaxBand = 0.03f;
    float GroundTolerance = 0.04f;
    // ...or, for a foot that hardly moves (its range under `StillRange`: idles, aims, reloads), all the time.
    float StillRange = 0.03f;
    int MinRun = 2; // Debounce
    bool Loop = false;
};

// `height`: per frame, the foot's lowest point above the ground (heel or toe, each against its rest height).
std::vector<char> DetectContacts(const std::vector<float>& height, const ContactParams& p);

struct Window {
    int Start = 0, End = 0; // first and last planted frame; End < Start for a window that wraps a loop's end
};
std::vector<Window> ContactWindows(const std::vector<char>& down, bool loop);
inline int WindowLength(const Window& w, int frames) { return w.End >= w.Start ? w.End - w.Start + 1 : frames - w.Start + w.End + 1; }

struct PlantStats {
    float MeanSlide = 0.0f, MaxSlide = 0.0f;   // m/s, horizontal, of the foot's lower point (heel or toe)
    float MeanHeight = 0.0f, MaxHeight = 0.0f; // m, |lowest point above ground|
    int Frames = 0;
};
// One plant: `heel` / `toe` positions (world, Y up, per frame) with their rest heights above the ground, over the
// window's frames. The window's first and last frame (touch-down, lift-off) are left out of the slide when it is four
// frames or longer: those frames are mid-impact by definition. The speed is a difference over the window's own frames
// only (one-sided at its ends), never over a frame the foot is already off the ground. `wrapContinuous`: the positions carry on across a
// looping clip's end (an in-place clip); off, a window that wraps is measured on each side of the seam separately
// (a root-motion take, whose last frame is a stride away from its first).
PlantStats MeasurePlant(const std::vector<glm::vec3>& heel, const std::vector<glm::vec3>& toe, float heelRest, float toeRest,
                        const Window& w, float fps, bool wrapContinuous);

// The lowest point per frame: min(heel.y - heelRest, toe.y - toeRest).
std::vector<float> FootHeights(const std::vector<glm::vec3>& heel, const std::vector<glm::vec3>& toe, float heelRest, float toeRest);

// Gait: a stride is one full cycle (left and right step), cadence is steps per minute. speed = stride * cadence / 120.
inline float GaitSpeed(float strideMeters, float cadenceStepsPerMinute) { return strideMeters * cadenceStepsPerMinute / 120.0f; }
inline float GaitStride(float speed, float cadenceStepsPerMinute) {
    return cadenceStepsPerMinute > 1e-3f ? speed * 120.0f / cadenceStepsPerMinute : 0.0f;
}

// Whether a sampled loop repeats its first frame at the end (|last - first| under `tolerance` for every track).
bool ClosesOnItself(const std::vector<std::vector<glm::vec3>>& tracks, float tolerance = 0.002f);
// The seam of a looping clip: the worst track's jump from the last frame played to the first, beyond the step its
// own motion predicts there (the second difference across the seam; 0 for a seamless loop). `closed`: the last frame
// repeats the first (the seam is then between the second-to-last and the second frame).
float LoopSeamError(const std::vector<std::vector<glm::vec3>>& tracks, bool closed, int* worstTrack = nullptr);
// The plain position gap between the last and the first frame, worst track.
float LoopSeamGap(const std::vector<std::vector<glm::vec3>>& tracks, int* worstTrack = nullptr);

} // namespace ClipAnalysis
