// Model skinning: the per-instance pose (node globals, palette, posed bounds, sockets), the camera hide mask and the
// bone-palette ring buffer the skinned draws read (Skin.glsl, SSBO binding 1).

#include "Model.h"
#include "AnimPose.h"
#include "Shader.h"
#include "gl.h"

#include <cmath>
#include "ModelDrawInternal.h"

#include <algorithm>
#include <cstring>

using ModelInternal::CachedMaterialLocs;
using ModelInternal::MaterialLocs;

namespace {
// Bone palettes live in one ring buffer split into per-frame slices. Each skinned instance uploads its palette once per
// frame (and again only when its pose changes) into its own range of the current slice and binds that range; the
// shadow maps, depth passes and the lit pass that follow only rebind it. A slice is rewritten kBoneRingSlices frames
// later, after the GPU is done with it. Process-lifetime, never freed (like the other engine-lifetime GL objects).
constexpr int kBoneRingSlices = 3;
constexpr GLsizeiptr kBoneSliceBytes = 2 * 1024 * 1024; // 32768 matrices per frame
unsigned int g_BoneRing = 0;
GLsizeiptr g_BoneAlign = 256;
int g_BoneSlice = 0;
GLsizeiptr g_BoneCursor = 0;
// Advances at every new frame and whenever a full slice wraps onto itself mid-frame, so an instance's remembered range
// is only trusted while nothing can have overwritten it.
std::uint64_t g_BoneEpoch = 1;
GLintptr g_BoundOffset = -1;
GLsizeiptr g_BoundSize = 0;
bool g_ShadowCasters = false; // Model::ShadowCasterScope
bool g_ViewModelScope = false; // Model::ViewModelDepthScope
int g_SkeletonOverlays = 0;   // Model::SkeletonOverlays

void EnsureBoneRing() {
    if (g_BoneRing) return;
    glCreateBuffers(1, &g_BoneRing);
    glNamedBufferStorage(g_BoneRing, kBoneRingSlices * kBoneSliceBytes, nullptr, GL_DYNAMIC_STORAGE_BIT);
    GLint align = 0;
    glGetIntegerv(GL_SHADER_STORAGE_BUFFER_OFFSET_ALIGNMENT, &align);
    if (align > 0) g_BoneAlign = align;
}

void BindBoneRange(GLintptr offset, GLsizeiptr size) {
    if (offset == g_BoundOffset && size == g_BoundSize) return;
    glBindBufferRange(GL_SHADER_STORAGE_BUFFER, 1, g_BoneRing, offset, size);
    g_BoundOffset = offset;
    g_BoundSize = size;
}

const std::vector<glm::mat4>& EmptyPalette() {
    static const std::vector<glm::mat4> empty;
    return empty;
}
} // namespace

void Model::BeginRenderFrame() {
    EnsureBoneRing();
    g_BoneSlice = (g_BoneSlice + 1) % kBoneRingSlices;
    g_BoneCursor = 0;
    ++g_BoneEpoch;
    // Every program that includes Skin.glsl declares the block: keep binding 1 on a real buffer even in a frame that
    // draws nothing skinned.
    BindBoneRange((GLintptr)(g_BoneSlice * kBoneSliceBytes), (GLsizeiptr)sizeof(glm::mat4));
}

Model::ShadowCasterScope::ShadowCasterScope() : Prev(g_ShadowCasters) { g_ShadowCasters = true; }
Model::ShadowCasterScope::~ShadowCasterScope() { g_ShadowCasters = Prev; }
bool Model::DrawingShadowCasters() { return g_ShadowCasters; }
bool Model::DrawingViewModels() { return g_ViewModelScope; }
Model::ViewModelDepthScope::ViewModelDepthScope() : Prev(g_ViewModelScope) { g_ViewModelScope = true; }
Model::ViewModelDepthScope::~ViewModelDepthScope() { g_ViewModelScope = Prev; }

void Model::EvaluatePose(const SharedData& d, const LocalTRS* local, std::vector<glm::mat4>& globals,
                         std::vector<glm::mat4>& palette) {
    const size_t n = d.Nodes.size();
    globals.resize(n);
    for (size_t i = 0; i < n; ++i) {
        const AnimNode& node = d.Nodes[i];
        const glm::mat4 l = local ? local[i].ToMatrix() : node.BindLocal;
        globals[i] = node.Parent >= 0 ? AffineMul(globals[(size_t)node.Parent], l) : AffineMul(d.GlobalInverseTransform, l);
    }
    palette.assign((size_t)std::max(d.BoneCount, 0), glm::mat4(1.0f));
    for (size_t i = 0; i < n; ++i) {
        const AnimNode& node = d.Nodes[i];
        if (node.BoneId >= 0 && node.BoneId < d.BoneCount) palette[(size_t)node.BoneId] = AffineMul(globals[i], node.BoneOffset);
    }
}

Model::PoseState& Model::Pose() const {
    if (m_Pose && m_Pose->Skeleton == m_D.get() && m_Pose->Stamp == m_D->ImportStamp) return *m_Pose;
    const std::uint64_t version = m_Pose ? m_Pose->Version + 1 : 1;
    m_Pose = std::make_unique<PoseState>();
    PoseState& p = *m_Pose;
    p.Skeleton = m_D.get();
    p.Stamp = m_D->ImportStamp;
    p.Version = version;
    p.Local.resize(m_D->Nodes.size());
    for (size_t i = 0; i < m_D->Nodes.size(); ++i) p.Local[i] = m_D->Nodes[i].BindTRS;
    std::vector<glm::mat4> unused;
    EvaluatePose(*m_D, nullptr, p.Globals, unused); // the bind pose's globals, from the nodes' own matrices
    return p;
}

void Model::ResolvePose() const {
    PoseState& p = Pose();
    if (!p.Dirty) return;
    EvaluatePose(*m_D, p.Local.data(), p.Globals, p.Palette);
    p.Dirty = false;
}

int Model::NodeIndex(const std::string& name) const {
    const auto it = m_D->NodeLookup.find(name);
    return it != m_D->NodeLookup.end() ? it->second : -1;
}

int Model::BoneId(const std::string& name) const {
    const auto it = m_D->BoneLookup.find(name);
    return it != m_D->BoneLookup.end() ? it->second : -1;
}

int Model::BoneNode(int boneId) const {
    return boneId >= 0 && boneId < (int)m_D->BoneNodes.size() ? m_D->BoneNodes[(size_t)boneId] : -1;
}

glm::mat4 Model::InverseBindMatrix(int boneId) const {
    const int node = BoneNode(boneId);
    return node >= 0 ? m_D->Nodes[(size_t)node].BoneOffset : glm::mat4(1.0f);
}

void Model::BindLocalPose(std::vector<LocalTRS>& out) const {
    out.resize(m_D->Nodes.size());
    for (size_t i = 0; i < m_D->Nodes.size(); ++i) out[i] = m_D->Nodes[i].BindTRS;
}

Anim::Skeleton Model::MakeSkeleton() const {
    Anim::Skeleton s;
    Anim::Pose bind;
    BindLocalPose(bind);
    const int n = NodeCount();
    s.Names.reserve((size_t)n);
    s.Parents.reserve((size_t)n);
    s.Bind.reserve((size_t)n);
    for (int i = 0; i < n; ++i)
        s.AddBone(NodeName(i), NodeParent(i), i < (int)bind.size() ? bind[(size_t)i] : LocalTRS{});
    return s;
}

float Model::AnimationLength(int clip) const {
    return clip >= 0 && clip < AnimationCount() ? m_D->Animations[(size_t)clip].LengthSeconds() : 0.0f;
}

int Model::FindAnimation(const std::string& name) const {
    for (int i = 0; i < AnimationCount(); ++i)
        if (m_D->Animations[(size_t)i].Name == name) return i;
    return -1;
}

bool Model::SampleLocalPose(int clip, float seconds, AnimationWrapMode wrap, std::vector<LocalTRS>& out) const {
    BindLocalPose(out);
    if (clip < 0 || clip >= AnimationCount()) return false;
    const AnimationClip& c = m_D->Animations[(size_t)clip];
    const float ticks = WrappedClipTicks(c, seconds, wrap);
    for (size_t i = 0; i < out.size() && i < c.NodeChannel.size(); ++i)
        if (const int ch = c.NodeChannel[i]; ch >= 0) out[i] = c.Channels[(size_t)ch].Sample(ticks, m_D->Nodes[i].BindTRS);
    return true;
}

void Model::SetLocalPose(const std::vector<LocalTRS>& pose) {
    if (!IsSkinned() || pose.size() != m_D->Nodes.size()) return;
    PoseState& p = Pose();
    p.Local = pose;
    p.Dirty = p.Posed = true;
    ++p.Version;
}

bool Model::SetNodeLocal(int node, const LocalTRS& local) {
    if (!IsSkinned() || node < 0 || node >= NodeCount()) return false;
    PoseState& p = Pose();
    p.Local[(size_t)node] = local;
    p.Dirty = p.Posed = true;
    ++p.Version;
    return true;
}

void Model::ResetPose() {
    if (!IsSkinned()) return;
    PoseState& p = Pose();
    BindLocalPose(p.Local);
    std::vector<glm::mat4> unused;
    EvaluatePose(*m_D, nullptr, p.Globals, unused);
    p.Palette.clear();
    p.Dirty = p.Posed = false;
    ++p.Version;
}

const std::vector<LocalTRS>& Model::LocalPose() const {
    static const std::vector<LocalTRS> none;
    return IsSkinned() ? Pose().Local : none;
}

bool Model::NodeModelTransform(int node, glm::mat4& out) const {
    if (!IsSkinned() || node < 0 || node >= NodeCount()) return false;
    ResolvePose();
    out = m_Pose->Globals[(size_t)node];
    return true;
}

bool Model::NodeTransform(const std::string& name, glm::mat4& out) const {
    return NodeModelTransform(NodeIndex(name), out);
}

const std::vector<glm::mat4>& Model::SkinPalette() const {
    if (!IsSkinned()) return EmptyPalette();
    ResolvePose();
    return m_Pose->Posed ? m_Pose->Palette : m_D->BindPalette;
}

std::uint64_t Model::PoseVersion() const { return IsSkinned() ? Pose().Version : 0; }

void Model::PosedBounds(glm::vec3& outMin, glm::vec3& outMax) const {
    outMin = m_D->BoundsMin;
    outMax = m_D->BoundsMax;
    if (!IsSkinned()) return;
    PoseState& p = Pose();
    if (!p.Posed) return; // the bind pose's bounds are the import's
    if (p.BoundsVersion == p.Version) { outMin = p.BoundsMin; outMax = p.BoundsMax; return; }
    const std::vector<glm::mat4>& palette = SkinPalette();
    glm::vec3 mn(1e30f), mx(-1e30f);
    const auto addBox = [&](const glm::mat4& m, const glm::vec3& lo, const glm::vec3& hi) {
        // The moved box of an affine transform: centre moved, extent through |m|.
        const glm::vec3 c = (lo + hi) * 0.5f, e = (hi - lo) * 0.5f;
        const glm::vec3 mc = glm::vec3(m * glm::vec4(c, 1.0f));
        const glm::mat3 a(m);
        const glm::vec3 me = glm::abs(a[0]) * e.x + glm::abs(a[1]) * e.y + glm::abs(a[2]) * e.z;
        mn = glm::min(mn, mc - me);
        mx = glm::max(mx, mc + me);
    };
    for (size_t b = 0; b < palette.size() && b < m_D->BoneBoxMin.size(); ++b)
        if (m_D->BoneBoxMin[b].x <= m_D->BoneBoxMax[b].x) addBox(palette[b], m_D->BoneBoxMin[b], m_D->BoneBoxMax[b]);
    if (m_D->UnweightedMin.x <= m_D->UnweightedMax.x) addBox(glm::mat4(1.0f), m_D->UnweightedMin, m_D->UnweightedMax);
    if (mn.x > mx.x) { mn = m_D->BoundsMin; mx = m_D->BoundsMax; }
    // A little room so a shadow or a cull test never shaves the skin at a box face.
    p.BoundsMin = mn - glm::vec3(0.02f);
    p.BoundsMax = mx + glm::vec3(0.02f);
    p.BoundsVersion = p.Version;
    outMin = p.BoundsMin;
    outMax = p.BoundsMax;
}

void Model::SetCameraHiddenNodes(const std::vector<int>& nodes, bool withDescendants, bool collapse) {
    if (!IsSkinned()) return;
    PoseState& p = Pose();
    std::memset(p.HideMask, 0, sizeof p.HideMask);
    p.AnyHidden = false;
    std::memset(p.HideSlot, 0, sizeof p.HideSlot);
    for (int& n : p.HideCollapseNodes) n = -1;
    std::vector<char> hidden(m_D->Nodes.size(), 0);
    std::vector<signed char> slotOf(m_D->Nodes.size(), -1); // the collapse slot of a listed node (its subtree inherits it)
    int slots = 0;
    for (int n : nodes)
        if (n >= 0 && n < NodeCount()) {
            hidden[(size_t)n] = 1;
            if (collapse && slotOf[(size_t)n] < 0) {
                if (slots < PoseState::kHideCollapseSlots) p.HideCollapseNodes[slots] = n;
                slotOf[(size_t)n] = (signed char)(slots < PoseState::kHideCollapseSlots ? slots : 0);
                ++slots;
            }
        }
    for (size_t i = 0; i < hidden.size(); ++i) { // parents first: a subtree follows its root
        const int parent = m_D->Nodes[i].Parent;
        if (withDescendants && parent >= 0 && hidden[(size_t)parent]) {
            hidden[i] = 1;
            if (slotOf[i] < 0) slotOf[i] = slotOf[(size_t)parent];
        }
        const int b = m_D->Nodes[i].BoneId;
        if (hidden[i] && b >= 0 && b < MAX_BONES) {
            p.HideMask[b >> 5] |= 1u << (b & 31);
            if (slotOf[i] > 0) p.HideSlot[b >> 4] |= (std::uint32_t)slotOf[i] << ((b & 15) * 2);
            p.AnyHidden = true;
        }
    }
}

void Model::SetCameraHiddenBones(const std::vector<std::string>& names, bool withDescendants, bool collapse) {
    std::vector<int> nodes;
    for (const std::string& name : names)
        if (const int n = NodeIndex(name); n >= 0) nodes.push_back(n);
    SetCameraHiddenNodes(nodes, withDescendants, collapse);
}

bool Model::HasCameraHiddenBones() const { return IsSkinned() && m_Pose && m_Pose->AnyHidden; }

void Model::SetViewModelDepth(float fraction) {
    if (!IsSkinned()) return;
    Pose().ViewModelDepth = std::clamp(fraction, 0.0f, 1.0f);
}

void Model::SetViewModelScale(float scale) {
    if (!IsSkinned()) return;
    Pose().ViewModelScale = std::isfinite(scale) && scale > 0.0f ? scale : 1.0f;
}

float Model::ViewModelScale() const { return IsSkinned() && m_Pose ? m_Pose->ViewModelScale : 1.0f; }

float Model::ViewModelDepth() const { return IsSkinned() && m_Pose ? m_Pose->ViewModelDepth : 0.0f; }

void Model::SetViewModelBones(const std::vector<std::string>& names) {
    if (!IsSkinned()) return;
    PoseState& p = Pose();
    std::memset(p.ViewModelMask, 0, sizeof p.ViewModelMask);
    p.ViewModelBones = false;
    std::vector<char> in(m_D->Nodes.size(), 0);
    for (const std::string& name : names)
        if (const int n = NodeIndex(name); n >= 0) in[(size_t)n] = 1;
    for (size_t i = 0; i < in.size(); ++i) { // parents first: a subtree follows its root
        const int parent = m_D->Nodes[i].Parent;
        if (parent >= 0 && in[(size_t)parent]) in[i] = 1;
        const int b = m_D->Nodes[i].BoneId;
        if (in[i] && b >= 0 && b < MAX_BONES) {
            p.ViewModelMask[b >> 5] |= 1u << (b & 31);
            p.ViewModelBones = true;
        }
    }
}

void Model::SkeletonLines(const glm::mat4& world, std::vector<std::pair<glm::vec3, glm::vec3>>& out) const {
    if (!IsSkinned()) return;
    ResolvePose();
    const auto& g = m_Pose->Globals;
    for (size_t i = 0; i < m_D->Nodes.size(); ++i) {
        const int parent = m_D->Nodes[i].Parent;
        // The root and its direct children are the file's frame nodes (RootNode, the armature), not limbs.
        if (parent < 0 || m_D->Nodes[(size_t)parent].Parent < 0) continue;
        out.emplace_back(glm::vec3(world * g[(size_t)parent][3]), glm::vec3(world * g[i][3]));
    }
}

void Model::SetShowSkeleton(bool on) {
    if (on == m_ShowSkeleton) return;
    m_ShowSkeleton = on;
    g_SkeletonOverlays += on ? 1 : -1;
}

int Model::SkeletonOverlays() { return g_SkeletonOverlays; }

void Model::BindSkinning(Shader& shader) const {
    const MaterialLocs& L = CachedMaterialLocs(shader);
    if (!IsSkinned()) {
        shader.SetInt(L.useSkinning, 0);
        if (L.viewModelDepth >= 0) shader.SetFloat(L.viewModelDepth, 0.0f);
        if (L.viewModelScale >= 0) shader.SetFloat(L.viewModelScale, 1.0f);
        if (L.viewModelBones >= 0) shader.SetInt(L.viewModelBones, 0);
        return;
    }
    const std::vector<glm::mat4>& palette = SkinPalette();
    PoseState& p = *m_Pose;
    EnsureBoneRing();
    const GLsizeiptr bytes = (GLsizeiptr)(palette.size() * sizeof(glm::mat4));
    if (p.UploadEpoch != g_BoneEpoch || p.UploadVersion != p.Version) {
        const GLsizeiptr slot = (bytes + g_BoneAlign - 1) / g_BoneAlign * g_BoneAlign;
        if (g_BoneCursor + slot > kBoneSliceBytes) { g_BoneCursor = 0; ++g_BoneEpoch; } // slice full: reuse it
        p.UploadOffset = (std::ptrdiff_t)(g_BoneSlice * kBoneSliceBytes + g_BoneCursor);
        g_BoneCursor += slot;
        glNamedBufferSubData(g_BoneRing, (GLintptr)p.UploadOffset, bytes, palette.data());
        p.UploadEpoch = g_BoneEpoch;
        p.UploadVersion = p.Version;
    }
    BindBoneRange((GLintptr)p.UploadOffset, bytes);
    const bool hide = p.AnyHidden && !g_ShadowCasters;
    shader.SetInt(L.useSkinning, hide ? 2 : 1);
    const bool viewModel = g_ViewModelScope && !g_ShadowCasters && p.ViewModelDepth > 0.0f;
    if (L.viewModelDepth >= 0) shader.SetFloat(L.viewModelDepth, viewModel ? p.ViewModelDepth : 0.0f);
    if (L.viewModelScale >= 0) shader.SetFloat(L.viewModelScale, viewModel ? p.ViewModelScale : 1.0f);
    if (L.viewModelBones >= 0) shader.SetInt(L.viewModelBones, viewModel && p.ViewModelBones ? 1 : 0);
    if (viewModel && p.ViewModelBones && L.viewModelBoneMask >= 0)
        glUniform1iv(L.viewModelBoneMask, MAX_BONES / 32, reinterpret_cast<const GLint*>(p.ViewModelMask));
    // int[16] on the GL side (the loader has glUniform1iv): the bits arrive unchanged, Skin.glsl reads them as uint.
    if (hide && L.hideBoneMask >= 0) glUniform1iv(L.hideBoneMask, MAX_BONES / 32, reinterpret_cast<const GLint*>(p.HideMask));
    if (hide && L.hideCollapse >= 0) {
        glm::vec4 at[PoseState::kHideCollapseSlots] = {};
        for (int s = 0; s < PoseState::kHideCollapseSlots; ++s) {
            const int n = p.HideCollapseNodes[s];
            if (n >= 0 && n < (int)p.Globals.size()) at[s] = glm::vec4(glm::vec3(p.Globals[(size_t)n][3]), 1.0f);
        }
        for (int s = 0; s < PoseState::kHideCollapseSlots; ++s) // an array's elements sit at consecutive locations; [0].w = 1: collapse on
            glUniform4f(L.hideCollapse + s, at[s].x, at[s].y, at[s].z, at[s].w);
        if (L.hideSlot >= 0) glUniform1iv(L.hideSlot, MAX_BONES / 16, reinterpret_cast<const GLint*>(p.HideSlot));
    }
}
