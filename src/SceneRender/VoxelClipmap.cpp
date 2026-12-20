#include "VoxelClipmap.h"

#include <algorithm>
#include <cmath>

namespace VoxelGI {

ClipmapConfig ConfigForQuality(int quality) {
    ClipmapConfig c;
    switch (std::clamp(quality, 0, 2)) {
    case 0: c.Resolution = 64; c.Levels = 4; c.BaseVoxel = 0.25f; break; // 2 m voxels at 128 m
    case 1: c.Resolution = 64; c.Levels = 5; c.BaseVoxel = 0.2f; break;  // 3.2 m voxels at 205 m
    default: c.Resolution = 96; c.Levels = 5; c.BaseVoxel = 0.15f; break; // 2.4 m voxels at 230 m
    }
    return c;
}

Region Intersect(const Region& a, const Region& b) {
    Region r;
    r.Level = a.Level;
    if (a.Level != b.Level) return r; // Empty
    r.Min = glm::max(a.Min, b.Min);
    r.Max = glm::min(a.Max, b.Max);
    return r;
}

void Subtract(const Region& box, const Region& hole, std::vector<Region>& out) {
    if (box.Empty()) return;
    if (Intersect(box, hole).Empty()) {
        out.push_back(box);
        return;
    }
    Region rest = box;
    for (int a = 0; a < 3; ++a) {
        if (hole.Min[a] > rest.Min[a]) {
            Region piece = rest;
            piece.Max[a] = std::min(hole.Min[a], rest.Max[a]);
            if (!piece.Empty()) out.push_back(piece);
            rest.Min[a] = hole.Min[a];
        }
        if (hole.Max[a] < rest.Max[a]) {
            Region piece = rest;
            piece.Min[a] = std::max(hole.Max[a], rest.Min[a]);
            if (!piece.Empty()) out.push_back(piece);
            rest.Max[a] = hole.Max[a];
        }
        if (rest.Empty()) return;
    }
}

void SplitRegion(const Region& r, std::int64_t maxVoxels, std::vector<Region>& out) {
    if (r.Empty()) return;
    if (r.Voxels() <= std::max<std::int64_t>(maxVoxels, 1)) {
        out.push_back(r);
        return;
    }
    const glm::ivec3 size = r.Max - r.Min;
    int axis = 0;
    if (size.y > size[axis]) axis = 1;
    if (size.z > size[axis]) axis = 2;
    if (size[axis] <= 1) { // one voxel thick on every axis and still too big can't happen; keep it whole
        out.push_back(r);
        return;
    }
    const int mid = r.Min[axis] + size[axis] / 2;
    Region lo = r, hi = r;
    lo.Max[axis] = mid;
    hi.Min[axis] = mid;
    SplitRegion(lo, maxVoxels, out);
    SplitRegion(hi, maxVoxels, out);
}

void Clipmap::Configure(const ClipmapConfig& cfg) {
    m_Cfg = cfg;
    m_Cfg.Levels = std::clamp(m_Cfg.Levels, 1, kMaxLevels);
    m_Cfg.Resolution = std::clamp(m_Cfg.Resolution / kSnap * kSnap, 16, 256);
    m_Cfg.BaseVoxel = std::max(m_Cfg.BaseVoxel, 0.01f);
    m_Placed = false;
    m_Queue.clear();
    for (glm::ivec3& o : m_Origin) o = glm::ivec3(0);
}

Region Clipmap::LevelBox(int level) const {
    Region r;
    r.Level = level;
    r.Min = m_Origin[level];
    r.Max = m_Origin[level] + glm::ivec3(m_Cfg.Resolution);
    return r;
}

static int FloorDiv(int a, int b) {
    return a >= 0 ? a / b : -((-a + b - 1) / b);
}

glm::ivec3 Clipmap::TargetOrigin(int level, const glm::vec3& eye) const {
    const float vs = VoxelSize(level);
    glm::ivec3 o;
    for (int a = 0; a < 3; ++a) {
        const int v = (int)std::floor(eye[a] / vs);
        o[a] = FloorDiv(v, kSnap) * kSnap - m_Cfg.Resolution / 2;
    }
    return o;
}

int Clipmap::Recenter(const glm::vec3& eye, std::vector<Region>* exposed) {
    int moved = 0;
    std::vector<Region> slabs;
    for (int l = 0; l < m_Cfg.Levels; ++l) {
        const glm::ivec3 target = TargetOrigin(l, eye);
        if (m_Placed && target == m_Origin[l]) continue;
        const Region before = LevelBox(l);
        const glm::ivec3 delta = glm::abs(target - m_Origin[l]);
        const bool whole = !m_Placed || delta.x >= m_Cfg.Resolution || delta.y >= m_Cfg.Resolution ||
                           delta.z >= m_Cfg.Resolution;
        m_Origin[l] = target;
        ++moved;
        slabs.clear();
        if (whole) slabs.push_back(LevelBox(l));
        else Subtract(LevelBox(l), before, slabs);
        for (const Region& r : slabs) {
            Queue(r);
            if (exposed) exposed->push_back(r);
        }
    }
    m_Placed = true;
    return moved;
}

int Clipmap::MarkWorldBox(const glm::vec3& mn, const glm::vec3& mx, std::vector<Region>* marked) {
    if (!m_Placed) return 0; // the first Recenter queues everything anyway
    int n = 0;
    for (int l = 0; l < m_Cfg.Levels; ++l) {
        const float vs = VoxelSize(l);
        Region r;
        r.Level = l;
        for (int a = 0; a < 3; ++a) {
            r.Min[a] = (int)std::floor(mn[a] / vs) - 1;
            r.Max[a] = (int)std::floor(mx[a] / vs) + 2;
        }
        r = Intersect(r, LevelBox(l));
        if (r.Empty()) continue;
        Queue(r);
        if (marked) marked->push_back(r);
        ++n;
    }
    return n;
}

void Clipmap::MarkAll() {
    if (!m_Placed) return;
    for (int l = 0; l < m_Cfg.Levels; ++l) Queue(LevelBox(l));
}

void Clipmap::Queue(const Region& r) {
    if (!r.Empty()) m_Queue.push_back(r);
}

std::int64_t Clipmap::PendingVoxels() const {
    std::int64_t n = 0;
    for (const Region& r : m_Queue) n += r.Voxels();
    return n;
}

void Clipmap::TakeRegions(std::int64_t voxelBudget, std::vector<Region>& out) {
    std::int64_t used = 0;
    std::vector<Region> pieces;
    while (!m_Queue.empty() && (used == 0 || used < voxelBudget)) {
        const Region r = Intersect(m_Queue.front(), LevelBox(m_Queue.front().Level));
        m_Queue.pop_front();
        if (r.Empty()) continue; // it moved out of its level
        pieces.clear();
        SplitRegion(r, kMaxRegionVoxels, pieces);
        std::size_t i = 0;
        for (; i < pieces.size(); ++i) {
            if (used > 0 && used >= voxelBudget) break;
            out.push_back(pieces[i]);
            used += pieces[i].Voxels();
        }
        // What didn't fit goes back to the front, in order.
        for (std::size_t j = pieces.size(); j > i; --j) m_Queue.push_front(pieces[j - 1]);
    }
}

// --- triangle / box overlap (Akenine-Moeller 2001) ---

static bool PlaneBoxOverlap(const glm::vec3& n, const glm::vec3& v, const glm::vec3& h) {
    glm::vec3 vmin, vmax;
    for (int a = 0; a < 3; ++a) {
        if (n[a] > 0.0f) {
            vmin[a] = -h[a] - v[a];
            vmax[a] = h[a] - v[a];
        } else {
            vmin[a] = h[a] - v[a];
            vmax[a] = -h[a] - v[a];
        }
    }
    if (glm::dot(n, vmin) > 0.0f) return false;
    return glm::dot(n, vmax) >= 0.0f;
}

bool TriBoxOverlap(const glm::vec3& c, const glm::vec3& h, const glm::vec3& a, const glm::vec3& b, const glm::vec3& d) {
    const glm::vec3 v0 = a - c, v1 = b - c, v2 = d - c;
    const glm::vec3 e[3] = {v1 - v0, v2 - v1, v0 - v2};
    const glm::vec3 v[3] = {v0, v1, v2};
    // The 9 edge cross axes.
    for (int i = 0; i < 3; ++i) {
        for (int k = 0; k < 3; ++k) {
            glm::vec3 axis(0.0f);
            axis[k] = 1.0f;
            const glm::vec3 L = glm::cross(axis, e[i]);
            const float p0 = glm::dot(L, v[0]), p1 = glm::dot(L, v[1]), p2 = glm::dot(L, v[2]);
            const float mn = std::min(p0, std::min(p1, p2)), mx = std::max(p0, std::max(p1, p2));
            const float r = h.x * std::abs(L.x) + h.y * std::abs(L.y) + h.z * std::abs(L.z);
            if (mn > r || mx < -r) return false;
        }
    }
    // The box's 3 face axes.
    for (int k = 0; k < 3; ++k) {
        const float mn = std::min(v0[k], std::min(v1[k], v2[k])), mx = std::max(v0[k], std::max(v1[k], v2[k]));
        if (mn > h[k] || mx < -h[k]) return false;
    }
    // The triangle's plane.
    const glm::vec3 n = glm::cross(e[0], e[1]);
    return PlaneBoxOverlap(n, v0, h);
}

// --- slot grid ---

glm::ivec2 SlotGrid::CellOf(float x, float z) {
    return glm::ivec2((int)std::floor(x / kCell), (int)std::floor(z / kCell));
}

void SlotGrid::Clear() {
    m_Entries.clear();
    m_Large.clear();
    m_Cells.clear();
    m_Seen.clear();
    m_Stamp = 0;
    m_Count = 0;
}

void SlotGrid::Unlink(std::uint32_t slot, const Entry& e) {
    auto drop = [slot](std::vector<std::uint32_t>& list) {
        const auto it = std::find(list.begin(), list.end(), slot);
        if (it == list.end()) return;
        *it = list.back();
        list.pop_back();
    };
    if (e.Large) {
        drop(m_Large);
        return;
    }
    for (int x = e.C0.x; x <= e.C1.x; ++x)
        for (int z = e.C0.y; z <= e.C1.y; ++z) {
            const auto it = m_Cells.find(Key(x, z));
            if (it == m_Cells.end()) continue;
            drop(it->second);
            if (it->second.empty()) m_Cells.erase(it);
        }
}

void SlotGrid::Set(std::uint32_t slot, const glm::vec3& mn, const glm::vec3& mx, bool present) {
    if (slot >= m_Entries.size()) {
        if (!present) return;
        m_Entries.resize((std::size_t)slot + 1);
        m_Seen.resize((std::size_t)slot + 1, 0);
    }
    Entry& e = m_Entries[slot];
    if (e.Present) {
        Unlink(slot, e);
        --m_Count;
    }
    e = Entry{};
    if (!present) return;
    e.Present = true;
    e.Min = mn;
    e.Max = mx;
    e.C0 = CellOf(mn.x, mn.z);
    e.C1 = CellOf(mx.x, mx.z);
    const std::int64_t cells = (std::int64_t)(e.C1.x - e.C0.x + 1) * (std::int64_t)(e.C1.y - e.C0.y + 1);
    e.Large = cells > kMaxCells;
    if (e.Large) {
        m_Large.push_back(slot);
    } else {
        for (int x = e.C0.x; x <= e.C1.x; ++x)
            for (int z = e.C0.y; z <= e.C1.y; ++z) m_Cells[Key(x, z)].push_back(slot);
    }
    ++m_Count;
}

void SlotGrid::Query(const glm::vec3& mn, const glm::vec3& mx, std::vector<std::uint32_t>& out) {
    out.clear();
    if (++m_Stamp == 0) { // wrapped: forget every old stamp
        std::fill(m_Seen.begin(), m_Seen.end(), 0u);
        m_Stamp = 1;
    }
    auto consider = [&](std::uint32_t slot) {
        if (m_Seen[slot] == m_Stamp) return;
        m_Seen[slot] = m_Stamp;
        const Entry& e = m_Entries[slot];
        if (e.Min.x > mx.x || e.Max.x < mn.x || e.Min.y > mx.y || e.Max.y < mn.y || e.Min.z > mx.z || e.Max.z < mn.z)
            return;
        out.push_back(slot);
    };
    for (std::uint32_t s : m_Large) consider(s);
    const glm::ivec2 c0 = CellOf(mn.x, mn.z), c1 = CellOf(mx.x, mx.z);
    const std::int64_t cells = (std::int64_t)(c1.x - c0.x + 1) * (std::int64_t)(c1.y - c0.y + 1);
    if (cells > (std::int64_t)m_Cells.size()) { // a query wider than the occupied cells: walk those instead
        for (const auto& [key, list] : m_Cells) {
            const int x = (int)(std::int32_t)(std::uint32_t)(key >> 32), z = (int)(std::int32_t)(std::uint32_t)key;
            if (x < c0.x || x > c1.x || z < c0.y || z > c1.y) continue;
            for (std::uint32_t s : list) consider(s);
        }
    } else {
        for (int x = c0.x; x <= c1.x; ++x)
            for (int z = c0.y; z <= c1.y; ++z) {
                const auto it = m_Cells.find(Key(x, z));
                if (it == m_Cells.end()) continue;
                for (std::uint32_t s : it->second) consider(s);
            }
    }
    std::sort(out.begin(), out.end());
}

} // namespace VoxelGI
