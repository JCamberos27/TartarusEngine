#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

// Persistent, on-disk thumbnail cache (Phase 5 item 9). Backs the in-RAM LRUs that already exist
// for model previews and screenshot thumbnails (EditorLayer::m_ModelThumbnails / its screenshot
// equivalent) so a fresh editor launch doesn't have to re-render every thumbnail from scratch —
// only ever a few new/changed ones per frame, same as today's per-frame render budget.
//
// Cache files live at project/Library/thumbnails/{guid}.png, keyed by AssetDatabase's GUID for
// the source path. #133 — staleness used to be "cache mtime >= source mtime", which missed a
// thumbnail's other inputs (import settings in the .meta, the textures its materials use). Now
// each PNG has a {guid}.png.key sidecar holding a DependencyKey() hash; a cache entry is only
// used when the caller's current key matches.
namespace ThumbnailCache {

// The cache file path for `path`'s thumbnail (registers a GUID via AssetDatabase::EnsureGuid if
// one doesn't exist yet). Empty for a synthetic path (AssetDatabase::IsSynthetic) or an
// unresolvable one.
std::string CacheFilePath(const std::string& path);

// Hash of everything a thumbnail of `path` depends on: the source's mtime, its .meta content
// (import settings), and each of `dependencies`' path + mtime (e.g. a model's texture files).
// A missing file contributes a sentinel, so creating or deleting one also changes the key.
std::uint64_t DependencyKey(const std::string& path, const std::vector<std::string>& dependencies);

// Loads a cached `size` x `size` RGBA8 thumbnail for `path` into `outPixels` (size*size*4 bytes).
// Returns false — leaving outPixels untouched — on any miss: no cache file, a key mismatch
// (something it depends on changed), a dimension mismatch, or a decode failure.
bool Load(const std::string& path, int size, std::uint64_t key, std::vector<unsigned char>& outPixels);

// Like Load, but takes whatever thumbnail is cached regardless of its key - a possibly stale
// preview for an asset that isn't loaded, so its current key can't be computed (a model's key
// needs the textures its materials use). Never creates a GUID or .meta for `path`.
bool LoadAnyVersion(const std::string& path, int size, std::vector<unsigned char>& outPixels);

// Writes a `size` x `size` RGBA8 thumbnail for `path` plus its key sidecar. Best-effort: I/O
// failures are logged, not fatal — a missing persistent cache just means the in-RAM render
// happens again next launch, not a correctness problem.
// A cache needs no durability: the files are written to a temp name and renamed into place,
// without a flush to disk or the AtomicFile change observer (the undo journal and the project
// watcher ignore Library/ anyway). Safe to call from any thread.
void Save(const std::string& path, int size, std::uint64_t key, const unsigned char* pixels);
// Save() on a background worker: for the UI thread (the Asset Browser's model / material
// thumbnails), where the PNG encode and two file writes cost a frame hitch per thumbnail.
// The cache path is resolved here, on the calling thread.
void SaveAsync(const std::string& path, int size, std::uint64_t key, std::vector<unsigned char> pixels);
// Blocks until every SaveAsync queued so far is written (tests; shutdown drains on its own).
void FlushAsync();
// Writes what SaveAsync still holds and stops its thread (ProcessGuard, before main returns; it used to run in a static
// destructor). A later SaveAsync starts it again.
void Shutdown();

// Deletes cached thumbnails whose GUID no longer belongs to any asset (no .meta under the
// project or the engine's shipped assets carries it) and any stray non-thumbnail files in the
// cache folder. Call once at startup, after AssetDatabase::ScanProject().
void PruneOrphans();

// DependencyKey() + Load() on a background worker: for the UI thread (Asset Browser model
// thumbnails), where the file stats, the .meta read and the PNG decode cost a hitch per tile.
// Newest requests run first, so the tiles on screen fill in before ones scrolled past.
// Results carry the caller's ticket; Pixels is empty on a miss (render it, then SaveAsync with Key).
class AsyncProbe {
public:
    struct Result {
        std::string Path;
        unsigned Ticket = 0;
        std::uint64_t Key = 0;
        std::vector<unsigned char> Pixels; // size*size*4 on a hit, empty on a miss
    };
    AsyncProbe();
    ~AsyncProbe(); // drops queued work and joins the worker
    void Push(std::string path, unsigned ticket, int size, std::vector<std::string> deps);
    // Moves at most `max` finished results into `out` (appended). Main thread.
    void Take(std::vector<Result>& out, size_t max);
private:
    struct Impl;
    std::unique_ptr<Impl> m_Impl;
};

} // namespace ThumbnailCache
