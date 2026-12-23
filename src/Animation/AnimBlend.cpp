#include "AnimBlend.h"

#include <algorithm>
#include <cmath>

namespace Anim {

namespace {
// One bone of a weighted blend (weights already normalized by `inv`).
inline void BlendBone(const Pose* const* poses, const float* weights, int first, int count, float inv, size_t i, LocalTRS& out) {
    glm::vec3 t(0.0f), s(0.0f);
    glm::quat r(0.0f, 0.0f, 0.0f, 0.0f);
    const glm::quat& q0 = (*poses[first])[i].R;
    for (int k = first; k < count; ++k) {
        const float w = weights[k];
        if (!(w > 0.0f) || !poses[k] || poses[k]->size() <= i) continue;
        const LocalTRS& b = (*poses[k])[i];
        const float ww = w * inv;
        t += b.T * ww;
        s += b.S * ww;
        const float sign = glm::dot(q0, b.R) < 0.0f ? -ww : ww;
        r.w += b.R.w * sign;
        r.x += b.R.x * sign;
        r.y += b.R.y * sign;
        r.z += b.R.z * sign;
    }
    const float len = std::sqrt(r.w * r.w + r.x * r.x + r.y * r.y + r.z * r.z);
    out.T = t;
    out.S = s;
    out.R = len > 1e-12f ? glm::quat(r.w / len, r.x / len, r.y / len, r.z / len) : q0;
}
} // namespace

void BlendPoses(const Pose* const* poses, const float* weights, int count, Pose& out, const std::vector<int>& bones) {
    float total = 0.0f;
    int first = -1;
    for (int k = 0; k < count; ++k)
        if (weights[k] > 0.0f && poses[k]) {
            total += weights[k];
            if (first < 0) first = k;
        }
    if (first < 0) return;
    const size_t n = poses[first]->size();
    if (out.size() != n) out.resize(n);
    const float inv = 1.0f / total;
    for (int b : bones)
        if ((size_t)b < n) BlendBone(poses, weights, first, count, inv, (size_t)b, out[(size_t)b]);
}

void BlendPoses(const Pose* const* poses, const float* weights, int count, Pose& out) {
    float total = 0.0f;
    int first = -1;
    for (int k = 0; k < count; ++k)
        if (weights[k] > 0.0f && poses[k]) {
            total += weights[k];
            if (first < 0) first = k;
        }
    if (first < 0) return;
    const Pose& p0 = *poses[first];
    const size_t n = p0.size();
    if (out.size() != n) out.resize(n);
    if (&out == &p0 && count == 1) return;
    const float inv = 1.0f / total;
    for (size_t i = 0; i < n; ++i) BlendBone(poses, weights, first, count, inv, i, out[i]);
}

void BlendTwo(const Pose& a, const Pose& b, float t, Pose& out) {
    const size_t n = std::min(a.size(), b.size());
    if (out.size() != n) out.resize(n);
    for (size_t i = 0; i < n; ++i) out[i] = LocalTRS::Blend(a[i], b[i], t);
}

void BlendMasked(Pose& base, const Pose& layer, const BoneMask* mask, float weight) {
    if (!(weight > 0.0f)) return;
    weight = std::min(weight, 1.0f);
    const size_t n = std::min(base.size(), layer.size());
    for (size_t i = 0; i < n; ++i) {
        const float w = weight * (mask ? mask->At((int)i) : 1.0f);
        if (w <= 0.0f) continue;
        base[i] = w >= 1.0f ? layer[i] : LocalTRS::Blend(base[i], layer[i], w);
    }
}

void BlendMaskedMeshSpace(const Skeleton& skel, Pose& base, const Pose& layer, const BoneMask* mask, float weight,
                          std::vector<glm::quat>& baseModel, std::vector<glm::quat>& layerModel) {
    if (!(weight > 0.0f)) return;
    weight = std::min(weight, 1.0f);
    LocalToModelRotations(skel, base, baseModel);
    LocalToModelRotations(skel, layer, layerModel);
    const size_t n = std::min({base.size(), layer.size(), baseModel.size(), layerModel.size()});
    // baseModel becomes the result's model rotations as it goes (parents come before their children, so a bone's
    // entry still holds the base's own rotation when it is reached).
    for (size_t i = 0; i < n; ++i) {
        const int p = skel.Parents[i];
        const glm::quat parent = p >= 0 ? baseModel[(size_t)p] : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
        const float w = weight * (mask ? mask->At((int)i) : 1.0f);
        if (w <= 0.0f) {
            baseModel[i] = parent * base[i].R;
            continue;
        }
        const glm::quat target = w >= 1.0f ? layerModel[i] : glm::normalize(glm::slerp(baseModel[i], layerModel[i], w));
        base[i].R = glm::normalize(glm::conjugate(parent) * target);
        base[i].T = glm::mix(base[i].T, layer[i].T, std::min(w, 1.0f));
        base[i].S = glm::mix(base[i].S, layer[i].S, std::min(w, 1.0f));
        baseModel[i] = target;
    }
}

namespace {
inline void AdditiveBone(const LocalTRS& pose, const LocalTRS& ref, LocalTRS& delta) {
    delta.T = pose.T - ref.T;
    delta.R = glm::normalize(glm::conjugate(ref.R) * pose.R);
    delta.S = pose.S / glm::max(glm::abs(ref.S), glm::vec3(1e-6f)) * glm::sign(ref.S + glm::vec3(1e-12f));
}
// delta.R taken w of the way round (w > 1 goes past it: the same axis, w times the angle).
inline glm::quat ScaledRotation(const glm::quat& r, float w) {
    if (w == 1.0f) return r;
    if (w < 1.0f) return glm::slerp(glm::quat(1.0f, 0.0f, 0.0f, 0.0f), r, w);
    const glm::quat q = r.w < 0.0f ? -r : r; // the short way round
    const float s = std::sqrt(std::max(0.0f, 1.0f - q.w * q.w));
    if (s < 1e-6f) return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
    const float half = std::acos(std::clamp(q.w, -1.0f, 1.0f)) * w;
    const glm::vec3 axis = glm::vec3(q.x, q.y, q.z) / s;
    return glm::quat(std::cos(half), axis * std::sin(half));
}
inline void ApplyAdditiveBone(LocalTRS& base, const LocalTRS& delta, float w) {
    base.T += delta.T * w;
    base.R = glm::normalize(base.R * ScaledRotation(delta.R, w));
    base.S *= glm::mix(glm::vec3(1.0f), delta.S, std::min(w, 1.0f));
}
} // namespace

void MakeAdditive(const Pose& pose, const Pose& ref, Pose& delta) {
    const size_t n = std::min(pose.size(), ref.size());
    if (delta.size() != n) delta.resize(n);
    for (size_t i = 0; i < n; ++i) AdditiveBone(pose[i], ref[i], delta[i]);
}

void MakeAdditive(const Pose& pose, const Pose& ref, Pose& delta, const std::vector<int>& bones) {
    const size_t n = std::min({pose.size(), ref.size(), delta.size()});
    for (int b : bones)
        if ((size_t)b < n) AdditiveBone(pose[(size_t)b], ref[(size_t)b], delta[(size_t)b]);
}

void ApplyAdditive(Pose& base, const Pose& delta, const BoneMask* mask, float weight) {
    if (!(weight > 0.0f)) return;
    const size_t n = std::min(base.size(), delta.size());
    for (size_t i = 0; i < n; ++i) {
        const float w = weight * (mask ? mask->At((int)i) : 1.0f);
        if (w > 0.0f) ApplyAdditiveBone(base[i], delta[i], w);
    }
}

void ApplyAdditive(Pose& base, const Pose& delta, const BoneMask* mask, float weight, const std::vector<int>& bones) {
    if (!(weight > 0.0f)) return;
    const size_t n = std::min(base.size(), delta.size());
    for (int b : bones) {
        if ((size_t)b >= n) continue;
        const float w = weight * (mask ? mask->At(b) : 1.0f);
        if (w > 0.0f) ApplyAdditiveBone(base[(size_t)b], delta[(size_t)b], w);
    }
}

void MakeMeshSpaceAdditiveFromRef(const Skeleton& skel, const Pose& pose, const std::vector<glm::quat>& refModel,
                                  std::vector<glm::quat>& delta) {
    const size_t n = std::min({pose.size(), refModel.size(), skel.Parents.size()});
    // The pose's model rotations go straight into `delta`, then each becomes its delta against the reference.
    LocalToModelRotations(skel, pose, delta);
    for (size_t i = 0; i < n; ++i) delta[i] = glm::normalize(delta[i] * glm::inverse(refModel[i]));
}

void MakeMeshSpaceAdditiveFromRef(const Skeleton& skel, const Pose& pose, const std::vector<glm::quat>& refModel,
                                  std::vector<glm::quat>& delta, const std::vector<int>& bones) {
    const size_t n = std::min({pose.size(), refModel.size(), skel.Parents.size(), delta.size()});
    // Model rotations down the listed chains (each bone's parent is listed before it), then each one's delta.
    for (int b : bones) {
        if ((size_t)b >= n) continue;
        const int p = skel.Parents[(size_t)b];
        delta[(size_t)b] = p >= 0 ? delta[(size_t)p] * pose[(size_t)b].R : pose[(size_t)b].R;
    }
    for (int b : bones)
        if ((size_t)b < n) delta[(size_t)b] = glm::normalize(delta[(size_t)b] * glm::conjugate(refModel[(size_t)b]));
}

void MakeMeshSpaceAdditive(const Skeleton& skel, const Pose& pose, const Pose& ref, std::vector<glm::quat>& delta,
                           std::vector<glm::quat>& scratch) {
    LocalToModelRotations(skel, ref, scratch);
    MakeMeshSpaceAdditiveFromRef(skel, pose, scratch, delta);
}

void ApplyMeshSpaceAdditive(const Skeleton& skel, Pose& base, const std::vector<glm::quat>& delta, const BoneMask* mask,
                            float weight, std::vector<glm::quat>& scratchOld, std::vector<glm::quat>& scratchNew) {
    if (!(weight > 0.0f)) return;
    const size_t n = std::min({base.size(), delta.size(), skel.Parents.size()});
    LocalToModelRotations(skel, base, scratchOld);
    scratchNew.resize(n);
    const glm::quat id(1.0f, 0.0f, 0.0f, 0.0f);
    for (size_t i = 0; i < n; ++i) {
        const int p = skel.Parents[i];
        const float w = weight * (mask ? mask->At((int)i) : 1.0f);
        if (w <= 0.0f) {
            // Unmasked: keeps its local rotation and follows its (maybe turned) parent.
            scratchNew[i] = p >= 0 ? scratchNew[(size_t)p] * base[i].R : base[i].R;
            continue;
        }
        glm::quat d = delta[i];
        if (d.w < 0.0f) d = -d;
        const glm::quat rotated = glm::normalize((w >= 1.0f ? d : glm::slerp(id, d, w)) * scratchOld[i]);
        scratchNew[i] = rotated;
        base[i].R = glm::normalize(p >= 0 ? glm::inverse(scratchNew[(size_t)p]) * rotated : rotated);
    }
}

// ---- BlendSpace2D ----------------------------------------------------------------------------------------------------

namespace {
float FoldX(float x, float period) {
    if (period <= 0.0f) return x;
    const float half = 0.5f * period;
    float m = std::fmod(x + half, period);
    if (m < 0.0f) m += period;
    return m - half;
}
int FindNear(const std::vector<float>& axis, float v) {
    for (size_t i = 0; i < axis.size(); ++i)
        if (std::fabs(axis[i] - v) <= 1e-4f) return (int)i;
    return -1;
}
void AddUnique(std::vector<float>& axis, float v) {
    if (FindNear(axis, v) < 0) axis.push_back(v);
}
} // namespace

bool BlendSpace2D::Finalize(std::string* error) {
    Xs.clear();
    Ys.clear();
    Grid.clear();
    Warnings.clear();
    if (Samples.empty()) {
        if (error) *error = "blend space '" + Name + "' has no samples";
        return false;
    }
    for (const BlendSample& s : Samples) {
        AddUnique(Ys, s.Y);
        if (!s.AnyX) AddUnique(Xs, FoldX(s.X, XPeriod));
    }
    if (Xs.empty()) Xs.push_back(0.0f);
    std::sort(Xs.begin(), Xs.end());
    std::sort(Ys.begin(), Ys.end());
    const size_t nx = Xs.size(), ny = Ys.size();
    Grid.assign(nx * ny, -1);
    // Rows a sample covers whole first, then the samples at grid points (which win over a whole-row sample).
    for (size_t k = 0; k < Samples.size(); ++k) {
        if (!Samples[k].AnyX) continue;
        const int yi = FindNear(Ys, Samples[k].Y);
        for (size_t xi = 0; xi < nx; ++xi) Grid[(size_t)yi * nx + xi] = (int)k;
    }
    std::vector<char> explicitPoint(nx * ny, 0);
    for (size_t k = 0; k < Samples.size(); ++k) {
        if (Samples[k].AnyX) continue;
        const int yi = FindNear(Ys, Samples[k].Y), xi = FindNear(Xs, FoldX(Samples[k].X, XPeriod));
        const size_t at = (size_t)yi * nx + (size_t)xi;
        if (explicitPoint[at]) {
            Warnings.push_back("blend space '" + Name + "': two samples at the same point; '" + Samples[k].Clip + "' ignored");
            continue;
        }
        explicitPoint[at] = 1;
        Grid[at] = (int)k;
    }
    Explicit.assign(nx * ny, 0);
    for (size_t i = 0; i < nx * ny; ++i) Explicit[i] = explicitPoint[i] || (Grid[i] >= 0 && Samples[(size_t)Grid[i]].AnyX);
    // Fill the gaps of each row from its nearest sample.
    for (size_t yi = 0; yi < ny; ++yi) {
        bool any = false;
        for (size_t xi = 0; xi < nx; ++xi) any = any || Grid[yi * nx + xi] >= 0;
        if (!any) {
            if (error) *error = "blend space '" + Name + "': a row has no samples";
            return false;
        }
        for (size_t xi = 0; xi < nx; ++xi) {
            if (Grid[yi * nx + xi] >= 0 && (explicitPoint[yi * nx + xi] || Samples[(size_t)Grid[yi * nx + xi]].AnyX)) continue;
            float best = 1e30f;
            int pick = -1;
            for (size_t xj = 0; xj < nx; ++xj) {
                const size_t at = yi * nx + xj;
                if (!explicitPoint[at] && !(Grid[at] >= 0 && Samples[(size_t)Grid[at]].AnyX)) continue;
                float d = std::fabs(Xs[xj] - Xs[xi]);
                if (XPeriod > 0.0f) d = std::min(d, XPeriod - d);
                if (d < best) {
                    best = d;
                    pick = Grid[at];
                }
            }
            if (pick >= 0) {
                Grid[yi * nx + xi] = pick;
                Warnings.push_back("blend space '" + Name + "': no sample at (" + std::to_string(Xs[xi]) + ", " +
                                   std::to_string(Ys[yi]) + "); uses '" + Samples[(size_t)pick].Clip + "'");
            }
        }
    }
    return true;
}

int BlendSpace2D::Evaluate(float x, float y, int* sample, float* weight) const {
    const size_t nx = Xs.size(), ny = Ys.size();
    if (nx == 0 || ny == 0 || Grid.size() != nx * ny) return 0;
    // Y: clamped to the grid, then the row pair around it.
    size_t y0 = 0, y1 = 0;
    float fy = 0.0f;
    if (ny > 1 && std::isfinite(y)) {
        const float yc = std::clamp(y, Ys.front(), Ys.back());
        while (y0 + 2 < ny && Ys[y0 + 1] <= yc) ++y0;
        y1 = y0 + 1;
        fy = std::clamp((yc - Ys[y0]) / std::max(1e-6f, Ys[y1] - Ys[y0]), 0.0f, 1.0f);
    }
    // X: circular (folded into one turn from the first column) or clamped.
    size_t x0 = 0, x1 = 0;
    float fx = 0.0f;
    if (nx > 1 && std::isfinite(x)) {
        if (XPeriod > 0.0f) {
            float xf = std::fmod(x - Xs.front(), XPeriod);
            if (xf < 0.0f) xf += XPeriod;
            xf += Xs.front();
            while (x0 + 1 < nx && Xs[x0 + 1] <= xf) ++x0;
            x1 = x0 + 1 < nx ? x0 + 1 : 0;
            const float hi = x1 == 0 ? Xs.front() + XPeriod : Xs[x1];
            fx = std::clamp((xf - Xs[x0]) / std::max(1e-6f, hi - Xs[x0]), 0.0f, 1.0f);
        } else {
            const float xc = std::clamp(x, Xs.front(), Xs.back());
            while (x0 + 2 < nx && Xs[x0 + 1] <= xc) ++x0;
            x1 = x0 + 1;
            fx = std::clamp((xc - Xs[x0]) / std::max(1e-6f, Xs[x1] - Xs[x0]), 0.0f, 1.0f);
        }
    }
    int ids[4] = {Grid[y0 * nx + x0], Grid[y0 * nx + x1], Grid[y1 * nx + x0], Grid[y1 * nx + x1]};
    float ws[4] = {(1.0f - fx) * (1.0f - fy), fx * (1.0f - fy), (1.0f - fx) * fy, fx * fy};
    if (FillInterpolate && XPeriod <= 0.0f && nx > 1 && std::isfinite(x) && Explicit.size() == nx * ny) {
        // Each row between the samples it has on either side of x.
        const float xc = std::clamp(x, Xs.front(), Xs.back());
        for (int r = 0; r < 2; ++r) {
            const size_t row = r == 0 ? y0 : y1;
            int lo = -1, hi = -1;
            for (size_t i = 0; i < nx; ++i) {
                if (!Explicit[row * nx + i]) continue;
                if (Xs[i] <= xc) lo = (int)i;
                if (Xs[i] >= xc && hi < 0) hi = (int)i;
            }
            if (lo < 0) lo = hi;
            if (hi < 0) hi = lo;
            if (lo < 0) continue; // a row of filled points only (not possible after Finalize)
            const float f = hi == lo ? 0.0f : std::clamp((xc - Xs[(size_t)lo]) / std::max(1e-6f, Xs[(size_t)hi] - Xs[(size_t)lo]), 0.0f, 1.0f);
            const float wy = r == 0 ? 1.0f - fy : fy;
            ids[r * 2] = Grid[row * nx + (size_t)lo];
            ids[r * 2 + 1] = Grid[row * nx + (size_t)hi];
            ws[r * 2] = (1.0f - f) * wy;
            ws[r * 2 + 1] = f * wy;
        }
    }
    int count = 0;
    float total = 0.0f;
    for (int k = 0; k < 4; ++k) {
        if (ws[k] <= 1e-6f || ids[k] < 0) continue;
        int j = 0;
        while (j < count && sample[j] != ids[k]) ++j;
        if (j == count) {
            sample[count] = ids[k];
            weight[count] = 0.0f;
            ++count;
        }
        weight[j] += ws[k];
        total += ws[k];
    }
    for (int k = 0; k < count; ++k) weight[k] /= total;
    return count;
}

} // namespace Anim
