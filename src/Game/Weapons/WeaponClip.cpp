#include "WeaponClip.h"

#include "Renderer/Model.h"

#include <assimp/Importer.hpp>
#include <assimp/postprocess.h>
#include <assimp/scene.h>

#include <algorithm>
#include <filesystem>
#include <future>
#include <map>
#include <mutex>

namespace {
glm::mat4 ToGlm(const aiMatrix4x4& m) {
    return glm::mat4(m.a1, m.b1, m.c1, m.d1, m.a2, m.b2, m.c2, m.d2, m.a3, m.b3, m.c3, m.d3, m.a4, m.b4, m.c4, m.d4);
}

void ReadNodes(const aiNode* node, int parent, std::vector<AnimNode>& out) {
    AnimNode n;
    n.Name = node->mName.C_Str();
    n.Parent = parent;
    n.BindLocal = ToGlm(node->mTransformation);
    n.BindTRS = LocalTRS::FromMatrix(n.BindLocal);
    const int self = (int)out.size();
    out.push_back(std::move(n));
    for (unsigned int i = 0; i < node->mNumChildren; ++i) ReadNodes(node->mChildren[i], self, out);
}

struct CacheEntry {
    std::uintmax_t Size = 0;
    std::filesystem::file_time_type Written;
    std::shared_ptr<const WeaponClip> Clip;
};
std::mutex g_CacheMutex;
std::map<std::string, CacheEntry> g_Cache;
// A file being read now (a Prefetch thread, or another caller): a second caller waits for that read, not a second one.
struct Loaded {
    std::shared_ptr<const WeaponClip> Clip;
    std::string Error;
};
std::map<std::string, std::shared_future<Loaded>> g_Loading;

// The global of every node for per-node locals (parents come first).
void ComposeGlobals(const std::vector<AnimNode>& nodes, const std::vector<LocalTRS>& local, std::vector<glm::mat4>& out) {
    out.resize(nodes.size());
    for (std::size_t i = 0; i < nodes.size(); ++i) {
        const glm::mat4 l = i < local.size() ? local[i].ToMatrix() : nodes[i].BindLocal;
        out[i] = nodes[i].Parent >= 0 ? AffineMul(out[(std::size_t)nodes[i].Parent], l) : l;
    }
}
} // namespace

std::shared_ptr<const WeaponClip> WeaponClip::Load(const std::string& absolutePath, std::string& error) {
    std::error_code ec;
    const std::filesystem::path p = std::filesystem::u8path(absolutePath);
    const std::uintmax_t size = std::filesystem::file_size(p, ec);
    if (ec) {
        error = "no such file";
        return nullptr;
    }
    const auto written = std::filesystem::last_write_time(p, ec);
    std::promise<Loaded> reading;
    {
        std::unique_lock<std::mutex> lock(g_CacheMutex);
        auto it = g_Cache.find(absolutePath);
        if (it != g_Cache.end() && it->second.Size == size && it->second.Written == written) return it->second.Clip;
        if (auto busy = g_Loading.find(absolutePath); busy != g_Loading.end()) {
            const std::shared_future<Loaded> other = busy->second;
            lock.unlock();
            const Loaded& got = other.get();
            if (!got.Clip) error = got.Error;
            return got.Clip;
        }
        g_Loading.emplace(absolutePath, reading.get_future().share());
    }
    Loaded got;
    got.Clip = Read(absolutePath, got.Error);
    std::lock_guard<std::mutex> lock(g_CacheMutex);
    if (got.Clip) g_Cache[absolutePath] = CacheEntry{size, written, got.Clip};
    else error = got.Error;
    g_Loading.erase(absolutePath);
    reading.set_value(got);
    return got.Clip;
}

std::shared_ptr<const WeaponClip> WeaponClip::Read(const std::string& absolutePath, std::string& error) {
    // Model's import settings (ModelImport.cpp): the file's unit scale converted to metres, pivots folded into nodes.
    Assimp::Importer importer;
    importer.SetPropertyFloat(AI_CONFIG_GLOBAL_SCALE_FACTOR_KEY, 1.0f);
    importer.SetPropertyBool(AI_CONFIG_IMPORT_FBX_PRESERVE_PIVOTS, false);
    const aiScene* scene = importer.ReadFile(absolutePath, aiProcess_GlobalScale);
    if (!scene || !scene->mRootNode) {
        error = std::string("Assimp could not read it: ") + importer.GetErrorString();
        return nullptr;
    }
    if (scene->mNumAnimations == 0) {
        error = "it has no animation";
        return nullptr;
    }
    auto clip = std::make_shared<WeaponClip>();
    clip->m_Path = absolutePath;
    ReadNodes(scene->mRootNode, -1, clip->m_Nodes);
    const aiAnimation* anim = scene->mAnimations[0];
    AnimationClip& c = clip->m_Clip;
    c.Name = anim->mName.length ? anim->mName.C_Str() : "Animation_0";
    c.DurationTicks = (float)anim->mDuration;
    c.TicksPerSecond = anim->mTicksPerSecond != 0 ? (float)anim->mTicksPerSecond : 25.0f;
    for (unsigned int i = 0; i < anim->mNumChannels; ++i) {
        const aiNodeAnim* ch = anim->mChannels[i];
        BoneAnimChannel bac;
        bac.BoneName = ch->mNodeName.C_Str();
        for (unsigned int k = 0; k < ch->mNumPositionKeys; ++k) {
            const aiVector3D& v = ch->mPositionKeys[k].mValue;
            bac.Positions.push_back({glm::vec3(v.x, v.y, v.z), (float)ch->mPositionKeys[k].mTime});
        }
        for (unsigned int k = 0; k < ch->mNumRotationKeys; ++k) {
            const aiQuaternion& q = ch->mRotationKeys[k].mValue;
            bac.Rotations.push_back({glm::quat(q.w, q.x, q.y, q.z), (float)ch->mRotationKeys[k].mTime});
        }
        for (unsigned int k = 0; k < ch->mNumScalingKeys; ++k) {
            const aiVector3D& v = ch->mScalingKeys[k].mValue;
            bac.Scales.push_back({glm::vec3(v.x, v.y, v.z), (float)ch->mScalingKeys[k].mTime});
        }
        bac.Finalize();
        c.Channels.push_back(std::move(bac));
    }
    clip->Index();
    return clip;
}

void WeaponClip::ClearCache() {
    std::lock_guard<std::mutex> lock(g_CacheMutex);
    g_Cache.clear();
}

std::shared_ptr<WeaponClip> WeaponClip::FromParts(std::vector<AnimNode> nodes, AnimationClip clip) {
    auto c = std::make_shared<WeaponClip>();
    c->m_Nodes = std::move(nodes);
    c->m_Clip = std::move(clip);
    for (BoneAnimChannel& ch : c->m_Clip.Channels) ch.Finalize();
    c->Index();
    return c;
}

void WeaponClip::Index() {
    m_Clip.NodeChannel.assign(m_Nodes.size(), -1);
    for (int ch = 0; ch < (int)m_Clip.Channels.size(); ++ch) {
        const int n = NodeIndex(m_Clip.Channels[(std::size_t)ch].BoneName);
        if (n >= 0 && m_Clip.NodeChannel[(std::size_t)n] < 0) m_Clip.NodeChannel[(std::size_t)n] = ch;
    }
}

int WeaponClip::NodeIndex(const std::string& name) const {
    for (int i = 0; i < (int)m_Nodes.size(); ++i)
        if (m_Nodes[(std::size_t)i].Name == name) return i;
    return -1;
}

void WeaponClip::SamplePose(float seconds, std::vector<LocalTRS>& out) const {
    out.resize(m_Nodes.size());
    const float ticks = WrappedClipTicks(m_Clip, seconds, AnimationWrapMode::ClampForever);
    for (std::size_t i = 0; i < m_Nodes.size(); ++i) {
        const int ch = m_Clip.NodeChannel[i];
        out[i] = ch >= 0 ? m_Clip.Channels[(std::size_t)ch].Sample(ticks, m_Nodes[i].BindTRS) : m_Nodes[i].BindTRS;
    }
}

void WeaponClip::Globals(const std::vector<LocalTRS>& pose, std::vector<glm::mat4>& out) const { ComposeGlobals(m_Nodes, pose, out); }

bool WeaponClipBinding::Bind(std::shared_ptr<const WeaponClip> clip, const Model& target) {
    *this = WeaponClipBinding();
    if (!clip) return false;
    const int count = target.NodeCount();
    m_TargetChannel.assign((std::size_t)count, -1);
    m_Correction.assign((std::size_t)count, glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
    m_SourceBind.assign((std::size_t)count, LocalTRS{});
    std::vector<int> sourceNode((std::size_t)count, -1);
    for (int n = 0; n < count; ++n) {
        const int s = clip->NodeIndex(target.NodeName(n));
        if (s < 0) continue;
        sourceNode[(std::size_t)n] = s;
        m_SourceBind[(std::size_t)n] = clip->Nodes()[(std::size_t)s].BindTRS;
        const int ch = clip->Clip().NodeChannel[(std::size_t)s];
        if (ch < 0) continue;
        m_TargetChannel[(std::size_t)n] = ch;
        ++m_Matched;
    }
    if (m_Matched == 0) return false;
    // Rest frames: at the top of what the clip animates, the parent's bind global in the clip file vs in the target.
    std::vector<LocalTRS> targetBind;
    target.BindLocalPose(targetBind);
    std::vector<glm::mat4> targetGlobal((std::size_t)count);
    for (int n = 0; n < count; ++n) {
        const int p = target.NodeParent(n);
        const glm::mat4 l = targetBind[(std::size_t)n].ToMatrix();
        targetGlobal[(std::size_t)n] = p >= 0 ? AffineMul(targetGlobal[(std::size_t)p], l) : l;
    }
    std::vector<LocalTRS> sourceBind(clip->Nodes().size());
    for (std::size_t i = 0; i < sourceBind.size(); ++i) sourceBind[i] = clip->Nodes()[i].BindTRS;
    std::vector<glm::mat4> sourceGlobal;
    clip->Globals(sourceBind, sourceGlobal);
    for (int n = 0; n < count; ++n) {
        if (m_TargetChannel[(std::size_t)n] < 0) continue;
        const int p = target.NodeParent(n);
        if (p >= 0 && m_TargetChannel[(std::size_t)p] >= 0) continue;
        const int sp = clip->Nodes()[(std::size_t)sourceNode[(std::size_t)n]].Parent;
        const glm::quat tp = p >= 0 ? glm::quat_cast(glm::mat3(targetGlobal[(std::size_t)p])) : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
        const glm::quat spq = sp >= 0 ? glm::quat_cast(glm::mat3(sourceGlobal[(std::size_t)sp])) : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
        const glm::quat corr = glm::normalize(glm::inverse(glm::normalize(tp)) * glm::normalize(spq));
        if (std::abs(corr.w) > 0.99996f) continue; // under ~1 degree: the same frame
        m_Correction[(std::size_t)n] = corr;
    }
    m_Clip = std::move(clip);
    return true;
}

void WeaponClipBinding::Apply(float seconds, std::vector<LocalTRS>& pose) const {
    if (!m_Clip) return;
    const AnimationClip& clip = m_Clip->Clip();
    const float ticks = WrappedClipTicks(clip, seconds, AnimationWrapMode::ClampForever);
    const std::size_t count = std::min(pose.size(), m_TargetChannel.size());
    for (std::size_t n = 0; n < count; ++n) {
        const int ch = m_TargetChannel[n];
        if (ch < 0) continue;
        LocalTRS t = clip.Channels[(std::size_t)ch].Sample(ticks, m_SourceBind[n]);
        const glm::quat& corr = m_Correction[n];
        if (corr.w < 0.99996f && corr.w > -0.99996f) {
            t.T = corr * t.T;
            t.R = glm::normalize(corr * t.R);
        }
        pose[n] = t;
    }
}
