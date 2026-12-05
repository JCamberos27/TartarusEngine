#include "AnimPose.h"

#include "Model.h"

#include <algorithm>
#include <cmath>

namespace Anim {

int Skeleton::Find(const std::string& name) const {
    const auto it = m_Lookup.find(name);
    return it == m_Lookup.end() ? -1 : it->second;
}

int Skeleton::AddBone(const std::string& name, int parent, const LocalTRS& bind) {
    const int index = Count();
    if (parent >= index) parent = -1; // parents come first
    Names.push_back(name);
    Parents.push_back(parent);
    Bind.push_back(bind);
    m_Lookup.emplace(name, index); // keeps the first of a repeated name
    return index;
}

bool Skeleton::IsInSubtree(int node, int ancestor) const {
    if (ancestor < 0) return false;
    for (int n = node; n >= 0 && n >= ancestor; n = Parents[(size_t)n])
        if (n == ancestor) return true;
    return false;
}

Skeleton Skeleton::FromModel(const Model& model) {
    Skeleton s;
    Pose bind;
    model.BindLocalPose(bind);
    const int n = model.NodeCount();
    s.Names.reserve((size_t)n);
    s.Parents.reserve((size_t)n);
    s.Bind.reserve((size_t)n);
    for (int i = 0; i < n; ++i)
        s.AddBone(model.NodeName(i), model.NodeParent(i), i < (int)bind.size() ? bind[(size_t)i] : LocalTRS{});
    return s;
}

void LocalToModel(const Skeleton& skel, const Pose& pose, std::vector<glm::mat4>& model) {
    const size_t n = std::min(pose.size(), skel.Parents.size());
    model.resize(n);
    for (size_t i = 0; i < n; ++i) {
        const glm::mat4 local = pose[i].ToMatrix();
        const int p = skel.Parents[i];
        model[i] = p >= 0 ? AffineMul(model[(size_t)p], local) : local;
    }
}

void LocalToModelRotations(const Skeleton& skel, const Pose& pose, std::vector<glm::quat>& model) {
    const size_t n = std::min(pose.size(), skel.Parents.size());
    model.resize(n);
    for (size_t i = 0; i < n; ++i) {
        const int p = skel.Parents[i];
        model[i] = p >= 0 ? model[(size_t)p] * pose[i].R : pose[i].R;
    }
}

void ModelToLocal(const Skeleton& skel, const std::vector<glm::mat4>& model, Pose& out) {
    const size_t n = std::min(model.size(), skel.Parents.size());
    out.resize(n);
    for (size_t i = 0; i < n; ++i) {
        const int p = skel.Parents[i];
        out[i] = LocalTRS::FromMatrix(p >= 0 ? AffineMul(AffineInverse(model[(size_t)p]), model[i]) : model[i]);
    }
}

void ModelToLocalChain(const Skeleton& skel, const std::vector<glm::mat4>& model, const int* nodes, int count, Pose& out) {
    for (int k = 0; k < count; ++k) {
        const int i = nodes[k];
        if (i < 0 || i >= (int)model.size() || i >= (int)out.size()) continue;
        const int p = skel.Parents[(size_t)i];
        out[(size_t)i] = LocalTRS::FromMatrix(p >= 0 ? AffineMul(AffineInverse(model[(size_t)p]), model[(size_t)i]) : model[(size_t)i]);
    }
}

glm::vec3 Position(const glm::mat4& m) { return glm::vec3(m[3]); }

glm::quat Rotation(const glm::mat4& m) {
    glm::mat3 basis(m);
    for (int c = 0; c < 3; ++c) {
        const float len = glm::length(basis[c]);
        if (len > 1e-12f) basis[c] /= len;
    }
    return glm::normalize(glm::quat_cast(basis));
}

BoneMask BuildMask(const Skeleton& skel, const std::vector<MaskEntry>& entries, std::vector<std::string>* missing) {
    BoneMask mask;
    mask.Weight.assign((size_t)skel.Count(), 0.0f);
    for (const MaskEntry& e : entries) {
        const int b = skel.Find(e.Bone);
        if (b < 0) {
            if (missing) missing->push_back(e.Bone);
            continue;
        }
        const float w = std::clamp(e.Weight, 0.0f, 1.0f);
        mask.Weight[(size_t)b] = w;
        if (!e.Descendants) continue;
        // Parents come first: everything after b whose parent is marked is in the subtree.
        std::vector<char> in((size_t)skel.Count(), 0);
        in[(size_t)b] = 1;
        for (int i = b + 1; i < skel.Count(); ++i) {
            const int p = skel.Parents[(size_t)i];
            if (p >= 0 && in[(size_t)p]) {
                in[(size_t)i] = 1;
                mask.Weight[(size_t)i] = w;
            }
        }
    }
    return mask;
}

} // namespace Anim
