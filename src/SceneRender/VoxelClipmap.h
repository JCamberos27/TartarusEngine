#pragma once

#include <glm/glm.hpp>
#include <cstdint>
#include <deque>
#include <unordered_map>
#include <vector>

// Live GI, phase 1 (docs/LIVE_GI.md): the CPU half of the voxel scene, no GL, so the unit tests run it as is.
//
// The scene around the camera is kept as a clipmap of `Levels` nested cubes of Resolution^3 voxels each. Level i's
// voxels are BaseVoxel * 2^i metres on a side, so each level covers twice the reach of the one inside it at half the
// detail. A level's cube is placed on its own voxel grid (Origin, in voxels, is the cube's min corner) and moves with
// the camera in steps of kSnap voxels. The GPU stores each level toroidally: world voxel v of level i lives at texel
// Wrap(v) of that level's slab, so when the cube moves only the newly exposed slabs are rewritten, never the rest.
//
// What has to be (re)voxelized is kept as Regions, boxes of whole voxels on one level in that level's absolute voxel
// coordinates: the slabs a move exposed, the boxes of renderables that moved, appeared or left, and the whole clipmap
// when it is (re)made. TakeRegions hands them out in pieces of at most kMaxRegionVoxels, clipped to where each level
// is now, so a teleport spreads its refill over a few frames instead of one long one.
namespace VoxelGI {

struct ClipmapConfig {
    int Resolution = 64;   // voxels along each side of one level (a multiple of kSnap, 16..256)
    int Levels = 5;        // nested levels (1..kMaxLevels)
    float BaseVoxel = 0.2f; // metres per voxel on level 0
    bool operator==(const ClipmapConfig& o) const {
        return Resolution == o.Resolution && Levels == o.Levels && BaseVoxel == o.BaseVoxel;
    }
    bool operator!=(const ClipmapConfig& o) const { return !(*this == o); }
};

// SceneRenderSettings::LiveGIQuality 0 Low, 1 Medium, 2 High.
ClipmapConfig ConfigForQuality(int quality);

constexpr int kMaxLevels = 8;
constexpr int kSnap = 4;                              // a level moves in steps of this many voxels
constexpr std::int64_t kMaxRegionVoxels = 64 * 64 * 16; // TakeRegions' largest piece

// Voxel `v` (any integer) folded into [0, n).
inline int Wrap(int v, int n) {
    const int m = v % n;
    return m < 0 ? m + n : m;
}

// A box of whole voxels on one level: [Min, Max) in that level's absolute voxel coordinates.
struct Region {
    int Level = 0;
    glm::ivec3 Min{0}, Max{0};
    bool Empty() const { return Max.x <= Min.x || Max.y <= Min.y || Max.z <= Min.z; }
    std::int64_t Voxels() const {
        return Empty() ? 0 : (std::int64_t)(Max.x - Min.x) * (Max.y - Min.y) * (Max.z - Min.z);
    }
};
// a's and b's overlap (Empty when they don't, or are on different levels).
Region Intersect(const Region& a, const Region& b);
// The parts of `box` outside `hole` (same level), as at most 6 disjoint boxes.
void Subtract(const Region& box, const Region& hole, std::vector<Region>& out);

class Clipmap {
public:
    // Sets the layout and forgets where the levels were: the next Recenter places every level and queues all of it.
    void Configure(const ClipmapConfig& cfg);
    const ClipmapConfig& Config() const { return m_Cfg; }
    bool Placed() const { return m_Placed; }

    float VoxelSize(int level) const { return m_Cfg.BaseVoxel * (float)(1 << level); }
    // Where `level`'s cube is now, in its absolute voxel coordinates (Min = Origin, Max = Origin + Resolution).
    Region LevelBox(int level) const;
    glm::ivec3 Origin(int level) const { return m_Origin[level]; }
    // The level's cube in metres.
    glm::vec3 LevelMin(int level) const { return glm::vec3(m_Origin[level]) * VoxelSize(level); }
    glm::vec3 LevelMax(int level) const { return glm::vec3(m_Origin[level] + m_Cfg.Resolution) * VoxelSize(level); }

    // Where each level's cube should be for a camera at `eye` (centred on it, snapped to kSnap voxels).
    glm::ivec3 TargetOrigin(int level, const glm::vec3& eye) const;
    // Moves the levels to `eye`. The slabs each move exposed are queued (a level that moved a whole cube or more, or
    // was never placed, is queued whole) and also returned in `exposed`, for the caller to clear at once: until they
    // are voxelized again they hold what left the far side. Returns how many levels moved.
    int Recenter(const glm::vec3& eye, std::vector<Region>* exposed = nullptr);

    // Queues the voxels of world box [mn, mx] on every level it reaches, a voxel wider each way (a triangle touching a
    // voxel's face is voxelized into both). The regions queued are also returned in `marked`. Returns how many.
    int MarkWorldBox(const glm::vec3& mn, const glm::vec3& mx, std::vector<Region>* marked = nullptr);
    // Queues every level whole (a full scene rebuild).
    void MarkAll();

    // Hands out queued work, oldest first, up to `voxelBudget` voxels (at least one piece when anything is queued):
    // each region clipped to where its level is now (what moved out of a level is dropped) and split into pieces of at
    // most kMaxRegionVoxels. A region overlapping one already queued is not merged: voxelizing a box twice is harmless.
    void TakeRegions(std::int64_t voxelBudget, std::vector<Region>& out);
    std::size_t Pending() const { return m_Queue.size(); }
    std::int64_t PendingVoxels() const;

private:
    void Queue(const Region& r);

    ClipmapConfig m_Cfg;
    glm::ivec3 m_Origin[kMaxLevels] = {};
    bool m_Placed = false;
    std::deque<Region> m_Queue;
};

// Splits `r` into pieces of at most `maxVoxels`, halving along its longest axis.
void SplitRegion(const Region& r, std::int64_t maxVoxels, std::vector<Region>& out);

// Akenine-Moeller's triangle / box overlap (separating axes): whether the triangle touches the box centred at `c`
// with half size `h`. The CPU twin of Voxelize.comp.glsl's TriBoxOverlap, for the tests.
bool TriBoxOverlap(const glm::vec3& c, const glm::vec3& h, const glm::vec3& a, const glm::vec3& b, const glm::vec3& d);

// The renderables' world boxes in a grid of square XZ cells (kCell metres), so finding what lies in a dirty region
// tests a few cells' worth instead of every slot in the scene. A box wider than kMaxCells cells (terrain) goes to a
// list every query tests.
class SlotGrid {
public:
    static constexpr float kCell = 8.0f;
    static constexpr int kMaxCells = 64;

    void Clear();
    // Slot `slot` now covers [mn, mx] (replaces where it was). `present` false: it covers nothing.
    void Set(std::uint32_t slot, const glm::vec3& mn, const glm::vec3& mx, bool present = true);
    void Remove(std::uint32_t slot) { Set(slot, glm::vec3(0.0f), glm::vec3(0.0f), false); }
    // Every slot whose box overlaps [mn, mx], each once, in ascending order.
    void Query(const glm::vec3& mn, const glm::vec3& mx, std::vector<std::uint32_t>& out);
    std::size_t Size() const { return m_Count; }

private:
    struct Entry {
        bool Present = false;
        bool Large = false;
        glm::vec3 Min{0.0f}, Max{0.0f};
        glm::ivec2 C0{0}, C1{-1}; // the cells it was put in
    };
    static std::uint64_t Key(int x, int z) {
        return ((std::uint64_t)(std::uint32_t)x << 32) | (std::uint64_t)(std::uint32_t)z;
    }
    static glm::ivec2 CellOf(float x, float z);
    void Unlink(std::uint32_t slot, const Entry& e);

    std::vector<Entry> m_Entries;                                      // by slot
    std::vector<std::uint32_t> m_Large;                                // slots too wide for the cells
    std::unordered_map<std::uint64_t, std::vector<std::uint32_t>> m_Cells;
    std::vector<std::uint32_t> m_Seen;                                 // by slot: the query that last returned it
    std::uint32_t m_Stamp = 0;
    std::size_t m_Count = 0;
};

} // namespace VoxelGI
