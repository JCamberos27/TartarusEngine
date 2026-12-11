#pragma once
// A skinned instance's evaluated pose, kept apart from the shared model data: the local transforms, the model-space
// matrix of every node (forward kinematics: the one pass that turns locals into globals) and the skinning palette read
// straight off those matrices. A Model owns one per placed instance; the animation runtime hands it a pose it has already
// run FK on (SetGlobals), so a character's FK runs once and the palette, the socket and bone queries and the foot
// meters all read that result.
//
// The matrices are the same arithmetic wherever they come from: node i's global is its parent's global times its local
// matrix (LocalTRS::ToMatrix, AffineMul), a root's is the rig's root transform times its local.
#include "Animation.h"

#include <cstdint>
#include <vector>

namespace Anim {

// The skeleton a SkinPose is evaluated against: borrowed, owned by whatever holds the imported nodes (a Model's shared data).
struct SkinRig {
    const AnimNode* Nodes = nullptr; // parents first
    int NodeCount = 0;
    int BoneCount = 0;                 // palette slots
    const glm::mat4* Root = nullptr;   // applied to the roots' locals (the import's global inverse); null: identity
    bool IdentityRoot() const;
};

// Node globals from `local` (one LocalTRS per node; null: the nodes' own BindLocal matrices), the nodes from `from` on
// (a node's parent always comes first, so those before `from` stay as they are). `globals` is resized to the node count.
void EvaluateGlobals(const SkinRig& rig, const LocalTRS* local, std::vector<glm::mat4>& globals, int from = 0);
// The palette from node globals: per bone id, the node's global times its inverse bind matrix. From `from` on only the
// nodes at or after it are redone (the palette must already be sized and right for the ones before); 0 rebuilds it.
void EvaluatePalette(const SkinRig& rig, const std::vector<glm::mat4>& globals, std::vector<glm::mat4>& palette, int from = 0);

struct SkinPose {
    std::vector<LocalTRS> Local;     // per node
    std::vector<glm::mat4> Globals;  // per node, model space (the rig's root applied)
    std::vector<glm::mat4> Palette;  // per bone id (valid once Posed and resolved; the import's bind palette until then)
    bool Posed = false;              // Local differs from the bind pose
    // The first node whose Globals / Palette entry is behind Local; the node count when none is. An edit to one node
    // only dirties that node and everything after it (its children and later siblings).
    int GlobalsFrom = 0, PaletteFrom = 0;

    // The bind pose: Local from the nodes' decomposed bind transforms, Globals from their own matrices, no palette.
    void Reset(const SkinRig& rig);
    void SetLocal(const SkinRig& rig, const std::vector<LocalTRS>& pose);
    void SetNode(const SkinRig& rig, int node, const LocalTRS& local);
    // The caller ran FK on Local already (`globals`: one per node, the same arithmetic, the rig's root being identity):
    // take its matrices instead of computing them. The palette still follows.
    void SetGlobals(const SkinRig& rig, const std::vector<glm::mat4>& globals);
    // Brings Globals up to Local (what a socket or bone query reads), or Globals and Palette (what a skinned draw reads).
    void ResolveGlobals(const SkinRig& rig);
    void ResolvePalette(const SkinRig& rig);
};

} // namespace Anim
