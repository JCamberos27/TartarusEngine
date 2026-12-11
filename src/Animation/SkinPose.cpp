#include "SkinPose.h"

#include <algorithm>

namespace Anim {

bool SkinRig::IdentityRoot() const { return !Root || *Root == glm::mat4(1.0f); }

void EvaluateGlobals(const SkinRig& rig, const LocalTRS* local, std::vector<glm::mat4>& globals, int from) {
    const size_t n = (size_t)std::max(rig.NodeCount, 0);
    globals.resize(n);
    const glm::mat4 root = rig.Root ? *rig.Root : glm::mat4(1.0f);
    for (size_t i = (size_t)std::max(from, 0); i < n; ++i) {
        const AnimNode& node = rig.Nodes[i];
        const glm::mat4 l = local ? local[i].ToMatrix() : node.BindLocal;
        globals[i] = node.Parent >= 0 ? AffineMul(globals[(size_t)node.Parent], l) : AffineMul(root, l);
    }
}

void EvaluatePalette(const SkinRig& rig, const std::vector<glm::mat4>& globals, std::vector<glm::mat4>& palette, int from) {
    const size_t bones = (size_t)std::max(rig.BoneCount, 0);
    if (from <= 0 || palette.size() != bones) {
        palette.assign(bones, glm::mat4(1.0f));
        from = 0;
    }
    const size_t n = std::min((size_t)std::max(rig.NodeCount, 0), globals.size());
    for (size_t i = (size_t)from; i < n; ++i) {
        const AnimNode& node = rig.Nodes[i];
        if (node.BoneId >= 0 && node.BoneId < rig.BoneCount) palette[(size_t)node.BoneId] = AffineMul(globals[i], node.BoneOffset);
    }
}

void SkinPose::Reset(const SkinRig& rig) {
    Local.resize((size_t)rig.NodeCount);
    for (int i = 0; i < rig.NodeCount; ++i) Local[(size_t)i] = rig.Nodes[i].BindTRS;
    EvaluateGlobals(rig, nullptr, Globals, 0); // the bind pose's globals, from the nodes' own matrices
    Palette.clear();
    Posed = false;
    GlobalsFrom = PaletteFrom = rig.NodeCount;
}

void SkinPose::SetLocal(const SkinRig& rig, const std::vector<LocalTRS>& pose) {
    Local = pose;
    Posed = true;
    GlobalsFrom = PaletteFrom = 0;
    (void)rig;
}

void SkinPose::SetNode(const SkinRig& rig, int node, const LocalTRS& local) {
    Local[(size_t)node] = local;
    Posed = true;
    GlobalsFrom = std::min(GlobalsFrom, node);
    // A palette that was never built (or was cleared by a Reset) has no valid entries to keep.
    PaletteFrom = Palette.size() == (size_t)std::max(rig.BoneCount, 0) ? std::min(PaletteFrom, node) : 0;
}

void SkinPose::SetGlobals(const SkinRig& rig, const std::vector<glm::mat4>& globals) {
    Globals = globals;
    GlobalsFrom = rig.NodeCount;
    PaletteFrom = 0;
}

void SkinPose::ResolveGlobals(const SkinRig& rig) {
    if (GlobalsFrom >= rig.NodeCount) return;
    EvaluateGlobals(rig, Local.data(), Globals, GlobalsFrom);
    GlobalsFrom = rig.NodeCount;
}

void SkinPose::ResolvePalette(const SkinRig& rig) {
    ResolveGlobals(rig);
    if (PaletteFrom >= rig.NodeCount) return;
    EvaluatePalette(rig, Globals, Palette, PaletteFrom);
    PaletteFrom = rig.NodeCount;
}

} // namespace Anim
