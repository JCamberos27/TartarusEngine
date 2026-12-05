#pragma once
// The animation runtime's skeleton and pose: a Skeleton describes the bones (names, parents first, bind local
// transforms), a Pose is one LocalTRS per bone in the same order. Everything in src/Animation works on these two, so the
// runtime runs the same on a Model's skeleton (Skeleton::FromModel) and on a synthetic one built in code (tests, tools).
//
// Spaces: "local" is a bone relative to its parent (what a Pose holds); "model" is the skeleton's own space, the product
// down the parent chain (Model::NodeModelTransform's frame). Model-space rotations here assume a parent scale that is
// uniform, as imported rigs have.
#include "Animation.h" // LocalTRS, AffineMul

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

class Model;

namespace Anim {

using Pose = std::vector<LocalTRS>;

struct Skeleton {
    std::vector<std::string> Names;
    std::vector<int> Parents; // Parents[i] < i, -1 for a root
    Pose Bind;                // the bind (reference) pose

    int Count() const { return (int)Parents.size(); }
    // -1 when no bone has that name (the first bone of a repeated name otherwise).
    int Find(const std::string& name) const;
    // Appends a bone; `parent` must already exist (or be -1). Returns its index.
    int AddBone(const std::string& name, int parent, const LocalTRS& bind);
    // True when `node` is `ancestor` or sits anywhere below it.
    bool IsInSubtree(int node, int ancestor) const;
    // The skeleton of a skinned (or any) model: its node tree, parents first, at the authored pose.
    static Skeleton FromModel(const Model& model);

private:
    std::unordered_map<std::string, int> m_Lookup;
};

// Model-space matrix of every bone under `pose` (`model` resized to the bone count).
void LocalToModel(const Skeleton& skel, const Pose& pose, std::vector<glm::mat4>& model);
// Model-space rotation of every bone (scale ignored: cheaper than LocalToModel when only rotations matter).
void LocalToModelRotations(const Skeleton& skel, const Pose& pose, std::vector<glm::quat>& model);
// The pose whose model-space matrices are `model` (every bone; scale kept from the matrices).
void ModelToLocal(const Skeleton& skel, const std::vector<glm::mat4>& model, Pose& out);
// The same for only `nodes` (any order): each listed bone's local transform is set from its model-space matrix and its
// parent's (taken from `model`, so a chain moved as a whole in model space converts in one call). Other bones untouched.
void ModelToLocalChain(const Skeleton& skel, const std::vector<glm::mat4>& model, const int* nodes, int count, Pose& out);

glm::vec3 Position(const glm::mat4& m);
glm::quat Rotation(const glm::mat4& m); // the rotation of an affine matrix, its scale removed

// A per-bone weight (0..1), for masked layers: the upper body, the aim chain.
struct BoneMask {
    std::vector<float> Weight; // one per bone; empty = every bone at 1
    float At(int bone) const { return Weight.empty() ? 1.0f : Weight[(size_t)bone]; }
    bool Empty() const { return Weight.empty(); }
};
// One line of a mask: `Bone` (and, with Descendants, everything below it) at `Weight`. Lines apply in order, so a later
// line overrides an earlier one on the bones they share ("spine_01 at 0.25 alone, spine_02 and below at 1").
struct MaskEntry {
    std::string Bone;
    float Weight = 1.0f;
    bool Descendants = true;
};
// Bones not named by any line get 0. Names the skeleton lacks are appended to `missing` (when given) and skipped.
BoneMask BuildMask(const Skeleton& skel, const std::vector<MaskEntry>& entries, std::vector<std::string>* missing = nullptr);

} // namespace Anim
