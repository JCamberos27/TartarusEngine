#pragma once
// Pose blending: weighted blends of N poses, masked layering, local-space and mesh-space additives, and the 2D blend
// space (direction x speed) the locomotion states sample. Nothing here allocates once its buffers have their size.
#include "AnimPose.h"

#include <string>
#include <vector>

namespace Anim {

// out = the weighted blend of `count` poses (weights normalized; non-positive ones skipped). Translations and scales
// are weighted sums, rotations a normalized weighted sum with each quaternion put in the first's hemisphere (nlerp:
// order-independent, exact for two poses on the same arc up to the slerp/nlerp difference). `out` may be one of the
// inputs only when count == 1.
void BlendPoses(const Pose* const* poses, const float* weights, int count, Pose& out);
// The same over `bones` only (the other bones of `out` untouched; `out` must have the poses' size).
void BlendPoses(const Pose* const* poses, const float* weights, int count, Pose& out, const std::vector<int>& bones);
// out = a blended toward b by t (lerp / slerp). `out` may alias `a` or `b`.
void BlendTwo(const Pose& a, const Pose& b, float t, Pose& out);
// base blended toward layer, per bone by weight x mask (null mask = every bone).
void BlendMasked(Pose& base, const Pose& layer, const BoneMask* mask, float weight);
// The same with the rotations blended in MODEL space: each masked bone turns toward the layer's model-space rotation
// (relative to the root), so the layer's bones hold their authored orientation whatever the unmasked bones below them
// do (an upper body held on legs whose pelvis twists another way). Translations and scales blend as BlendMasked's.
// `baseModel` / `layerModel` are the caller's scratch (resized here, no allocation once sized).
void BlendMaskedMeshSpace(const Skeleton& skel, Pose& base, const Pose& layer, const BoneMask* mask, float weight,
                          std::vector<glm::quat>& baseModel, std::vector<glm::quat>& layerModel);

// Local-space additive: delta = pose relative to ref, bone by bone (T: pose - ref, R: inverse(ref) * pose, S: ratio).
// ApplyAdditive puts weight x mask of it on base (R: base * slerp(identity, delta)). An additive of a pose against
// itself is the identity, and applying it changes nothing.
void MakeAdditive(const Pose& pose, const Pose& ref, Pose& delta);
// A weight past 1 exaggerates the delta (translation and rotation angle scaled; scale held at 1x).
void ApplyAdditive(Pose& base, const Pose& delta, const BoneMask* mask, float weight);
// Both over `bones` only (a masked layer's bones; `delta` must have the poses' size).
void MakeAdditive(const Pose& pose, const Pose& ref, Pose& delta, const std::vector<int>& bones);
void ApplyAdditive(Pose& base, const Pose& delta, const BoneMask* mask, float weight, const std::vector<int>& bones);

// Mesh-space rotation additive (aim offsets on the spine): the delta is each bone's MODEL-space rotation relative to
// the reference's, and it is applied in model space, so a spine twisted by a strafe clip still aims where the offset
// says instead of along its own twisted axes. Bones with a mask weight of 0 keep their local rotation (they follow
// their parents). `scratch` is the caller's (resized here, no allocation once sized).
void MakeMeshSpaceAdditive(const Skeleton& skel, const Pose& pose, const Pose& ref, std::vector<glm::quat>& delta,
                           std::vector<glm::quat>& scratch);
// `refModel`: the reference pose's model-space rotations (LocalToModelRotations), cached by the caller.
void MakeMeshSpaceAdditiveFromRef(const Skeleton& skel, const Pose& pose, const std::vector<glm::quat>& refModel,
                                  std::vector<glm::quat>& delta);
// The same over `bones` only: ascending, and holding every ancestor of each (a model rotation needs its whole chain).
// `delta` must have the skeleton's size; bones outside the list are left as they are.
void MakeMeshSpaceAdditiveFromRef(const Skeleton& skel, const Pose& pose, const std::vector<glm::quat>& refModel,
                                  std::vector<glm::quat>& delta, const std::vector<int>& bones);
void ApplyMeshSpaceAdditive(const Skeleton& skel, Pose& base, const std::vector<glm::quat>& delta, const BoneMask* mask,
                            float weight, std::vector<glm::quat>& scratchOld, std::vector<glm::quat>& scratchNew);

// ---- 2D blend space ------------------------------------------------------------------------------------------------
// Samples on a grid of X (direction, degrees, circular) by Y (speed, m/s) values, evaluated bilinearly: up to 4 clips
// get weights. A sample with AnyX covers its whole row (idle at speed 0: direction doesn't matter there). A grid point
// no sample names borrows the nearest sample of its row (circular X distance), so a run row without back diagonals
// still blends.
struct BlendSample {
    std::string Clip;
    float X = 0.0f, Y = 0.0f;
    bool AnyX = false;
};

struct BlendSpace2D {
    std::string Name;
    std::string XParam = "direction", YParam = "speed";
    float XPeriod = 360.0f; // X wraps with this period (0: X is clamped like Y)
    // A row's missing points: false = the row's nearest sample stands in; true (clamped X only) = each row blends
    // between the samples it does have on either side of x (an aim grid whose corner rows hold only L90 / C / R90).
    bool FillInterpolate = false;
    std::vector<BlendSample> Samples;

    // Builds the grid. False (with a message) when there are no samples or a row has no sample at all.
    bool Finalize(std::string* error = nullptr);
    // The weights at (x, y): up to 4 (sample index, weight) pairs, summing to 1, none zero. Returns the count.
    int Evaluate(float x, float y, int* sample, float* weight) const;

    std::vector<float> Xs, Ys;   // grid axes, ascending (X folded into [-period/2, period/2) when circular)
    std::vector<int> Grid;       // Ys.size() x Xs.size() sample indices
    std::vector<char> Explicit;  // per grid point: a sample sits there (not filled in)
    std::vector<std::string> Warnings; // from Finalize: duplicates, filled-in points
};

} // namespace Anim
