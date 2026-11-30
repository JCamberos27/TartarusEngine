#include "PoseRing.h"

#include "ComponentsRender.h" // RenderableComponent
#include "Model.h"
#include "World.h" // ComposeTransform

#include <glm/gtc/quaternion.hpp>

#include <cstdint>
#include <cstring>
#include <string>

namespace AnimDebug {

namespace {
// Bit for bit the same (a node the pose left as it was). Five 8-byte words, inlined: memcmp of 40 bytes is a CRT call on
// MSVC, ~8000 a frame here, and was most of the push's cost.
inline bool SameTrs(const LocalTRS& a, const LocalTRS& b) {
    static_assert(sizeof(LocalTRS) == 40, "LocalTRS: 10 floats");
    std::uint64_t x[5], y[5];
    std::memcpy(x, &a, sizeof(x));
    std::memcpy(y, &b, sizeof(y));
    return ((x[0] ^ y[0]) | (x[1] ^ y[1]) | (x[2] ^ y[2]) | (x[3] ^ y[3]) | (x[4] ^ y[4])) == 0;
}
} // namespace

glm::mat4 PoseRing::WorldOf(const entt::registry& reg, entt::entity e) {
    glm::mat4 w(1.0f);
    for (int depth = 0; depth < 64 && e != entt::null && reg.valid(e); ++depth) { // (capped: a cycle can't spin it)
        if (const auto* t = reg.try_get<TransformComponent>(e)) w = ComposeTransform(*t) * w;
        const auto* h = reg.try_get<HierarchyComponent>(e);
        e = h ? h->Parent : entt::null;
    }
    return w;
}

void PoseRing::Reserve(std::size_t frames) {
    m_Ring.assign(frames, Frame{});
    m_Head = m_Count = 0;
}

void PoseRing::Clear() {
    for (Frame& f : m_Ring) f.Items.clear(); // (lets go of the models; the storage stays)
    m_Saved.Items.clear();
    m_Head = m_Count = 0;
    m_Maps.clear(); // (keyed by model: the next Play's are new ones)
    m_Binds.clear();
    m_RefModels.clear();
    m_RefOf.clear();
}

const PoseRing::NodeMap& PoseRing::NameMap(const Model* m, const Model* ref) {
    auto [it, made] = m_Maps.try_emplace({m, ref});
    NodeMap& map = it->second;
    if (made || map.Idx.size() != (std::size_t)m->NodeCount()) { // (a new model at a freed one's address)
        map.Idx.assign((std::size_t)m->NodeCount(), -1);
        map.Identity = ref && ref->NodeCount() == m->NodeCount();
        if (ref)
            for (int n = 0; n < m->NodeCount(); ++n) {
                map.Idx[(std::size_t)n] = ref->NodeIndex(m->NodeName(n));
                map.Identity = map.Identity && map.Idx[(std::size_t)n] == n;
            }
    }
    return map;
}

const std::vector<LocalTRS>& PoseRing::Bind(const Model* m) {
    auto [it, made] = m_Binds.try_emplace(m);
    if (made || it->second.size() != (std::size_t)m->NodeCount()) m->BindLocalPose(it->second);
    return it->second;
}

const LocalTRS& PoseRing::Expected(int n, const NodeMap& map, const std::vector<LocalTRS>* refPose,
                                   const std::vector<LocalTRS>& bind) {
    const int p = map.Idx[(std::size_t)n];
    return refPose && p >= 0 && p < (int)refPose->size() ? (*refPose)[(std::size_t)p] : bind[(std::size_t)n];
}

int PoseRing::Differing(const std::vector<LocalTRS>& pose, const NodeMap& map, const std::vector<LocalTRS>* refPose,
                        const std::vector<LocalTRS>& bind) {
    int d = 0;
    for (int n = 0; n < (int)pose.size(); ++n)
        d += !SameTrs(Expected(n, map, refPose, bind), pose[(std::size_t)n]) ? 1 : 0;
    return d;
}

void PoseRing::ChooseRefs(const std::vector<const Model*>& models) {
    m_RefModels = models;
    m_RefOf.assign(models.size(), -1);
    ++m_Refits;
    for (std::size_t i = 0; i < models.size(); ++i) {
        const Model* m = models[i];
        if (!m) continue;
        const std::vector<LocalTRS>& pose = m->AppliedLocalPose();
        const std::vector<LocalTRS>& bind = Bind(m);
        int best = Differing(pose, NameMap(m, nullptr), nullptr, bind);
        for (std::size_t j = 0; j < i && best > 0; ++j) {
            if (!models[j]) continue;
            const int d = Differing(pose, NameMap(m, models[j]), &models[j]->AppliedLocalPose(), bind);
            if (d < best) {
                best = d;
                m_RefOf[i] = (int)j;
            }
        }
    }
}

void PoseRing::Push(const entt::registry& reg, const std::vector<entt::entity>& entities) {
    if (m_Ring.empty()) return;
    // This frame's posed models, in list order (null: an entity without a pose, or gone).
    m_Models.assign(entities.size(), nullptr);
    for (std::size_t i = 0; i < entities.size(); ++i) {
        const entt::entity e = entities[i];
        if (e == entt::null || !reg.valid(e) || !reg.all_of<TransformComponent>(e)) continue;
        const RenderableComponent* r = reg.try_get<RenderableComponent>(e);
        if (r && r->ModelRef && r->ModelRef->HasExternalPose() && (int)r->ModelRef->AppliedLocalPose().size() == r->ModelRef->NodeCount())
            m_Models[i] = r->ModelRef.get();
    }
    if (m_Models != m_RefModels) ChooseRefs(m_Models);

    std::size_t slot;
    if (m_Count < m_Ring.size()) {
        slot = (m_Head + m_Count) % m_Ring.size();
        ++m_Count;
    } else {
        slot = m_Head;
        m_Head = (m_Head + 1) % m_Ring.size();
    }
    Frame& fr = m_Ring[slot];
    fr.Items.clear(); // (capacity kept: no allocation once the ring has gone round)
    fr.Nodes.clear();
    m_Live.assign(entities.size(), nullptr);
    m_ItemOf.assign(entities.size(), -1); // (list index -> item index: the refs are by list index)
    for (std::size_t i = 0; i < entities.size(); ++i) {
        const entt::entity e = entities[i];
        if (e == entt::null || !reg.valid(e) || !reg.all_of<TransformComponent>(e)) continue;
        Item it;
        it.E = e;
        it.Slot = (std::uint16_t)i;
        it.T = reg.get<TransformComponent>(e);
        if (const auto* h = reg.try_get<HierarchyComponent>(e); h && h->Parent != entt::null && reg.valid(h->Parent)) {
            it.HasParent = true;
            it.ParentWorld = WorldOf(reg, h->Parent);
        }
        if (const Model* m = m_Models[i]) {
            const std::vector<LocalTRS>& pose = m->AppliedLocalPose();
            const int ref = m_RefOf[i];
            const NodeMap& map = NameMap(m, ref >= 0 ? m_Models[(std::size_t)ref] : nullptr);
            const std::vector<LocalTRS>& bind = Bind(m);
            const std::vector<LocalTRS>* refPose = ref >= 0 ? m_Live[(std::size_t)ref] : nullptr;
            it.M = reg.get<RenderableComponent>(e).ModelRef;
            it.Ref = ref >= 0 ? m_ItemOf[(std::size_t)ref] : -1;
            it.NodeAt = (std::uint32_t)fr.Nodes.size();
            const int nodes = m->NodeCount();
            if (!refPose || (map.Identity && refPose->size() == pose.size())) { // straight: the bind pose, or a same-layout model
                const LocalTRS* base = refPose ? refPose->data() : bind.data();
                for (int n = 0; n < nodes; ++n)
                    if (!SameTrs(base[n], pose[(std::size_t)n])) fr.Nodes.push_back({(std::uint32_t)n, pose[(std::size_t)n]});
            } else { // by name
                for (int n = 0; n < nodes; ++n)
                    if (!SameTrs(Expected(n, map, refPose, bind), pose[(std::size_t)n]))
                        fr.Nodes.push_back({(std::uint32_t)n, pose[(std::size_t)n]});
            }
            it.NodeCount = (std::uint32_t)fr.Nodes.size() - it.NodeAt;
            m_Live[i] = &pose;
        }
        m_ItemOf[i] = (int)fr.Items.size();
        fr.Items.push_back(std::move(it));
    }
}

bool PoseRing::Apply(entt::registry& reg, std::size_t i) {
    if (i >= m_Count) return false;
    ApplyFrame(reg, m_Ring[(m_Head + i) % m_Ring.size()]);
    return true;
}

void PoseRing::ApplyFrame(entt::registry& reg, const Frame& fr) {
    if (m_Recon.size() < fr.Items.size()) m_Recon.resize(fr.Items.size());
    for (std::size_t k = 0; k < fr.Items.size(); ++k) {
        const Item& it = fr.Items[k];
        const bool alive = reg.valid(it.E) && reg.all_of<TransformComponent>(it.E);
        if (alive) {
            TransformComponent& t = reg.get<TransformComponent>(it.E);
            t = it.T;
            const auto* h = reg.try_get<HierarchyComponent>(it.E);
            const entt::entity parent = h && h->Parent != entt::null && reg.valid(h->Parent) ? h->Parent : entt::null;
            const glm::mat4 parentNow = parent != entt::null ? WorldOf(reg, parent) : glm::mat4(1.0f);
            if ((it.HasParent || parent != entt::null) && parentNow != it.ParentWorld) {
                // Back to the same world place under the parent as it stands now (items go parents first). A root put
                // back this way matches "then" only to float precision, so its pieces usually take this path too, off
                // by well under a micron.
                const glm::mat4 local = glm::inverse(parentNow) * it.ParentWorld * ComposeTransform(it.T);
                const glm::vec3 scale(glm::length(glm::vec3(local[0])), glm::length(glm::vec3(local[1])), glm::length(glm::vec3(local[2])));
                const glm::mat3 r(glm::vec3(local[0]) / std::max(scale.x, 1e-6f), glm::vec3(local[1]) / std::max(scale.y, 1e-6f),
                                  glm::vec3(local[2]) / std::max(scale.z, 1e-6f));
                t.Position = glm::vec3(local[3]);
                t.Rotation = glm::normalize(glm::quat_cast(r));
                t.Scale = scale;
            }
        }
        if (!it.M) continue;
        // The pose, rebuilt as it was stored: its reference's (by name) or its bind pose, then its own nodes.
        const Model* m = it.M.get();
        const Model* refModel = it.Ref >= 0 ? fr.Items[(std::size_t)it.Ref].M.get() : nullptr;
        const NodeMap& map = NameMap(m, refModel);
        const std::vector<LocalTRS>& bind = Bind(m);
        const std::vector<LocalTRS>* refPose = it.Ref >= 0 ? &m_Recon[(std::size_t)it.Ref] : nullptr;
        std::vector<LocalTRS>& cur = m_Recon[k];
        cur.resize((std::size_t)m->NodeCount());
        for (int n = 0; n < m->NodeCount(); ++n) cur[(std::size_t)n] = Expected(n, map, refPose, bind);
        for (std::uint32_t q = 0; q < it.NodeCount; ++q) {
            const Node& nd = fr.Nodes[it.NodeAt + q];
            cur[nd.Index] = nd.Trs;
        }
        if (alive) {
            const RenderableComponent* r = reg.try_get<RenderableComponent>(it.E);
            if (r && r->ModelRef.get() == m) r->ModelRef->ApplyLocalPose(cur);
        }
    }
}

namespace {
template <class T> void Put(std::vector<unsigned char>& out, const T& v) {
    const auto* p = reinterpret_cast<const unsigned char*>(&v);
    out.insert(out.end(), p, p + sizeof(T));
}
// Reads through a saved frame front to back; a read past the end fails it.
struct Cursor {
    const std::vector<unsigned char>& B;
    std::size_t At = 0;
    template <class T> bool Get(T& v) {
        if (sizeof(T) > B.size() - At) return false;
        std::memcpy(&v, B.data() + At, sizeof(T));
        At += sizeof(T);
        return true;
    }
};
bool Fail(std::string* error, const std::string& what) {
    if (error) *error = what;
    return false;
}
} // namespace

bool PoseRing::Save(std::size_t i, std::vector<unsigned char>& out) const {
    out.clear();
    if (i >= m_Count || Slot(i).Items.empty()) return false;
    const Frame& fr = Slot(i);
    static_assert(sizeof(LocalTRS) == 40, "a saved node is LocalTRS's 10 floats");
    out.reserve(8 + fr.Items.size() * 140 + fr.Nodes.size() * 44);
    Put(out, (std::uint32_t)fr.Items.size());
    Put(out, (std::uint32_t)fr.Nodes.size());
    for (const Item& it : fr.Items) {
        Put(out, it.Slot);
        Put(out, (std::uint8_t)(it.HasParent ? 1 : 0));
        Put(out, (std::uint8_t)(it.M ? 1 : 0));
        Put(out, (std::int32_t)it.Ref);
        Put(out, it.NodeAt);
        Put(out, it.NodeCount);
        Put(out, (std::int32_t)(it.M ? it.M->NodeCount() : 0));
        for (int k = 0; k < 3; ++k) Put(out, it.T.Position[k]);
        Put(out, it.T.Rotation.x), Put(out, it.T.Rotation.y), Put(out, it.T.Rotation.z), Put(out, it.T.Rotation.w);
        for (int k = 0; k < 3; ++k) Put(out, it.T.Scale[k]);
        for (int c = 0; c < 4; ++c)
            for (int r = 0; r < 4; ++r) Put(out, it.ParentWorld[c][r]);
    }
    for (const Node& n : fr.Nodes) {
        Put(out, n.Index);
        Put(out, n.Trs);
    }
    return true;
}

bool PoseRing::ApplySaved(entt::registry& reg, const std::vector<entt::entity>& entities, const std::vector<unsigned char>& bytes,
                          std::string* error) {
    Cursor c{bytes};
    std::uint32_t items = 0, nodes = 0;
    if (!c.Get(items) || !c.Get(nodes) || items > 4096 || nodes > bytes.size() / 44) return Fail(error, "the saved pose is cut short");
    Frame& fr = m_Saved;
    fr.Items.clear();
    fr.Nodes.clear();
    for (std::uint32_t k = 0; k < items; ++k) {
        Item it;
        std::uint8_t hasParent = 0, hasModel = 0;
        std::int32_t ref = -1, modelNodes = 0;
        glm::vec3 pos, scale;
        glm::quat rot;
        if (!c.Get(it.Slot) || !c.Get(hasParent) || !c.Get(hasModel) || !c.Get(ref) || !c.Get(it.NodeAt) || !c.Get(it.NodeCount) ||
            !c.Get(modelNodes) || !c.Get(pos.x) || !c.Get(pos.y) || !c.Get(pos.z) || !c.Get(rot.x) || !c.Get(rot.y) || !c.Get(rot.z) ||
            !c.Get(rot.w) || !c.Get(scale.x) || !c.Get(scale.y) || !c.Get(scale.z))
            return Fail(error, "the saved pose is cut short");
        for (int col = 0; col < 4; ++col)
            for (int r = 0; r < 4; ++r)
                if (!c.Get(it.ParentWorld[col][r])) return Fail(error, "the saved pose is cut short");
        if (it.Slot >= entities.size()) return Fail(error, "item " + std::to_string(k) + ": place " + std::to_string(it.Slot) + " past this body's " +
                                                    std::to_string(entities.size()) + " entities");
        const entt::entity e = entities[it.Slot];
        if (e == entt::null || !reg.valid(e) || !reg.all_of<TransformComponent>(e))
            return Fail(error, "item " + std::to_string(k) + ": this body has nothing at place " + std::to_string(it.Slot));
        if (ref >= (std::int32_t)k) return Fail(error, "item " + std::to_string(k) + ": its reference comes after it");
        if ((std::uint64_t)it.NodeAt + it.NodeCount > nodes) return Fail(error, "item " + std::to_string(k) + ": its nodes run past the frame's");
        it.E = e;
        it.HasParent = hasParent != 0;
        it.Ref = hasModel ? ref : -1;
        it.T = reg.get<TransformComponent>(e); // (keeps the editor's Euler hint)
        it.T.Position = pos;
        it.T.Rotation = rot;
        it.T.Scale = scale;
        if (hasModel) {
            const RenderableComponent* r = reg.try_get<RenderableComponent>(e);
            if (!r || !r->ModelRef || r->ModelRef->NodeCount() != modelNodes)
                return Fail(error, "item " + std::to_string(k) + ": this body's model at place " + std::to_string(it.Slot) + " has " +
                                       std::to_string(r && r->ModelRef ? r->ModelRef->NodeCount() : 0) + " nodes, the saved one " +
                                       std::to_string(modelNodes));
            it.M = r->ModelRef;
        }
        fr.Items.push_back(std::move(it));
    }
    fr.Nodes.resize(nodes);
    for (Node& n : fr.Nodes)
        if (!c.Get(n.Index) || !c.Get(n.Trs)) return Fail(error, "the saved pose is cut short");
    for (const Item& it : fr.Items)
        if (it.M)
            for (std::uint32_t q = 0; q < it.NodeCount; ++q)
                if (fr.Nodes[it.NodeAt + q].Index >= (std::uint32_t)it.M->NodeCount()) return Fail(error, "a saved node past its model's");
    ApplyFrame(reg, fr);
    return true;
}

std::size_t PoseRing::Bytes() const {
    std::size_t b = m_Ring.capacity() * sizeof(Frame);
    for (const auto& v : m_Recon) b += v.capacity() * sizeof(LocalTRS);
    for (const Frame& f : m_Ring) b += f.Items.capacity() * sizeof(Item) + f.Nodes.capacity() * sizeof(Node);
    for (const auto& [k, v] : m_Maps) b += v.Idx.capacity() * sizeof(int);
    for (const auto& [k, v] : m_Binds) b += v.capacity() * sizeof(LocalTRS);
    return b;
}

} // namespace AnimDebug
