#include "AssetDatabase.h"
#include "Log.h"
#include "Core/Paths.h"
#include "ProjectSettings.h"
#include "AtomicFile.h"
#include <json.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <array>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <thread>
#include <random>
#include <cctype>
#include <cstring>
#include <sstream>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

using json = nlohmann::json;

// ---------------------------------------------------------------------------
// AssetGuid implementation
// ---------------------------------------------------------------------------

std::string AssetGuid::ToString() const {
    char buf[17];
    snprintf(buf, sizeof(buf), "%016llx", (unsigned long long)Value);
    return buf;
}

AssetGuid AssetGuid::FromString(const std::string& s) {
    if (s.size() != 16) return {};
    // #131 — case-insensitive: a hand-edited or tool-written uppercase GUID used to read as
    // invalid, so the asset got a brand-new GUID and every reference to it broke.
    for (char c : s) {
        if (!std::isxdigit((unsigned char)c)) return {};
    }
    AssetGuid g;
    g.Value = std::stoull(s, nullptr, 16);
    return g;
}

namespace {
// ProjectSettings (Core) follows its scenes by GUID through these, registered before main() runs.
const bool s_SceneRefsRegistered = [] {
    ProjectSettings::SceneRefResolver r;
    r.FollowRef = [](const std::string& ref, const std::string& guid) { return AssetDatabase::FollowRef(ref, guid); };
    r.PathForGuid = [](const std::string& guid) { return AssetDatabase::PathForGuid(AssetGuid::FromString(guid)); };
    r.GuidForPath = [](const std::string& path) {
        const AssetGuid g = AssetDatabase::GuidForPath(path);
        return g.IsValid() ? g.ToString() : std::string();
    };
    ProjectSettings::SetSceneRefResolver(r);
    return true;
}();
} // namespace

AssetGuid AssetGuid::Generate() {
    // One engine per thread: the scan and loader workers generate under g_RegMutex, the editor on the main thread without it.
    thread_local std::mt19937_64 rng(std::random_device{}());
    AssetGuid g;
    do { g.Value = rng(); } while (g.Value == 0);
    return g;
}

// ---------------------------------------------------------------------------
// AssetDatabase internals
// ---------------------------------------------------------------------------

namespace AssetDatabase {
namespace {

// The two identity maps. g_Mutex guards the maps and nothing else: it is held for a hash lookup or an insert, never across disk
// I/O (it used to be held across the existence check, the .meta read, parse and write, so every GUID lookup on the main thread
// queued behind the asset loaders' first sight of a file). Lookups take it shared.
std::shared_mutex g_Mutex;
// Serialises the paths that register, move or rewrite things on disk (EnsureGuid's first sight of a file, NotifyMoved,
// MergeMetaFields). The I/O of those happens under this one, not under g_Mutex, so lookups never wait for it. Every writer of
// the maps holds it, which lets the slow path read the maps, do I/O, then write them without anyone slipping in between.
// First come, first served. std::mutex (an SRW lock on Windows) lets the thread that just released take it straight back, and
// every holder here does disk I/O: a loader merging import settings in a loop starved a NotifyMoved on the main thread for
// hundreds of milliseconds per move (the AssetMoveKeepsGuidUnderMerges test ran into CI's 5-minute timeout). With a ticket each
// waiter is behind only those that asked before it. It is never taken on a lookup, so the condition variable costs nothing hot.
class FifoMutex {
public:
    void lock() {
        std::unique_lock<std::mutex> lk(m_Mutex);
        const std::uint64_t ticket = m_Next++;
        m_Turn.wait(lk, [&] { return m_Serving == ticket; });
    }
    void unlock() {
        {
            std::lock_guard<std::mutex> lk(m_Mutex);
            ++m_Serving;
        }
        m_Turn.notify_all();
    }
private:
    std::mutex m_Mutex;
    std::condition_variable m_Turn;
    std::uint64_t m_Next = 0, m_Serving = 0;
};
FifoMutex g_RegMutex;
std::atomic<std::uint64_t> g_Revision{0};
std::unordered_map<std::string, AssetGuid> g_PathToGuid;
std::unordered_map<AssetGuid, std::string> g_GuidToPath;

// Extensions that get a .meta sidecar (binary and non-asset types are excluded).
const std::unordered_map<std::string, std::string>& KnownExtensions() {
    static const std::unordered_map<std::string, std::string> kExts = {
        {".png",   "texture"}, {".jpg",  "texture"}, {".jpeg", "texture"},
        {".tga",   "texture"}, {".bmp",  "texture"},
        {".fbx",   "model"},   {".obj",  "model"},
        {".gltf",  "model"},   {".glb",  "model"},
        {".wav",   "audio"},   {".mp3",  "audio"},
        {".ogg",   "audio"},   {".flac", "audio"},
        {".prefab","prefab"},
        {".mat",   "material"},
        // #132 — HDR images (.hdr / .exr): GUID-tracked like textures.
        {".hdr",   "hdri"},    {".exr",  "hdri"},
        // #208 - shader descriptors (materials reference them by GUID too) and their stage /
        // include sources, so a rename or move keeps materials linked.
        {".shader", "shader"},
        {".glsl",  "shadersource"}, {".vert", "shadersource"}, {".frag", "shadersource"},
        {".comp",  "shadersource"},
        // #132 / #175 - gameplay scripts are referenced from scenes too.
        {".tescript", "script"},
        {".physicmaterial", "physicmaterial"}, // #170
        {".preset", "preset"},                 // #178 - saved component settings
        {".decal", "decal"},                   // DecalComponent assets (docs/DECALS.md)
        {".decalpalette", "decalpalette"},     // weighted decal sets for the brush and auto-grime
    };
    return kExts;
}

// #132 - the background startup scan (BeginScanProject). Lookups from any other thread wait
// for it to finish, so nothing ever sees a half-registered project; the scan thread itself
// (which calls EnsureGuid for every file) must not wait on itself.
std::mutex              g_ScanMutex;
std::condition_variable g_ScanDone;
std::atomic<bool>       g_Scanning{false};
std::atomic<int>        g_MissingExternal{0}; // the last scan's count of unfetched external_assets.csv files
std::thread::id         g_ScanThread;
// Joined on destruction so an early exit (a startup error) never destroys a joinable
// std::thread, which would call std::terminate.
struct ScanWorker {
    std::thread Thread;
    ~ScanWorker() { if (Thread.joinable()) Thread.join(); }
} g_ScanWorker;

void WaitIfScanning() {
    if (!g_Scanning.load(std::memory_order_acquire)) return;
    std::unique_lock<std::mutex> lk(g_ScanMutex);
    if (std::this_thread::get_id() == g_ScanThread) return;
    g_ScanDone.wait(lk, [] { return !g_Scanning.load(std::memory_order_acquire); });
}

std::string MetaPath(const std::string& assetPath) {
    return assetPath + ".meta";
}

// Reads the full .meta file; returns an empty object on any error.
// A .meta's JSON object, or null when it is missing, doesn't parse or isn't an object (an array or a number would make
// the callers' j["guid"] throw).
json ReadMetaFull(const std::string& metaPath) {
    std::ifstream f(metaPath);
    if (!f.is_open()) return {};
    try {
        json j = json::parse(f);
        return j.is_object() ? j : json{};
    } catch (...) { return {}; }
}

// Reads the GUID from an existing .meta file. Returns invalid guid on any error.
AssetGuid ReadMetaGuid(const std::string& metaPath) {
    json j = ReadMetaFull(metaPath);
    if (!j.contains("guid") || !j["guid"].is_string()) return {};
    return AssetGuid::FromString(j["guid"].get<std::string>());
}

// #131 — last resort for a .meta that no longer parses as JSON (merge conflict markers, a
// truncated write, a stray edit): pull the first "guid": "<16 hex>" out of the raw text, so
// the asset keeps its identity instead of being handed a new GUID.
AssetGuid SalvageMetaGuid(const std::string& metaPath) {
    std::ifstream f(metaPath, std::ios::binary);
    if (!f.is_open()) return {};
    std::stringstream ss;
    ss << f.rdbuf();
    const std::string guid = FindMetaGuid(ss.str());
    return guid.empty() ? AssetGuid{} : AssetGuid::FromString(guid);
}

// The .meta text ReadMetaFields hands out, parsed once per change of the file. Callers ask for a sidecar's fields on every model and
// texture load, and the answer used to be a fresh open, parse and dump each time. An entry is valid while the file's size and write
// time are what they were when it was read (a git checkout or an edit outside the editor changes them; the project watcher does not
// report .meta files, so the stat is the check), and the database's own writes drop their entry. Sharded: loaders on several threads
// ask at once.
struct MetaEntry {
    std::uintmax_t Size = 0;
    std::int64_t Time = 0;
    std::string Text; // the object, dumped; "{}" when the file holds no object
};
constexpr size_t kMetaShards = 16;
struct MetaShard {
    std::shared_mutex Lock;
    std::unordered_map<std::string, MetaEntry> Map; // by the .meta path as the caller spelled it
};
MetaShard& MetaShardFor(const std::string& metaPath) {
    static std::array<MetaShard, kMetaShards> s_Shards;
    return s_Shards[std::hash<std::string>{}(metaPath) & (kMetaShards - 1)];
}

bool StatMeta(const std::string& metaPath, std::uintmax_t& size, std::int64_t& time) {
    std::error_code ec;
    const std::filesystem::path p(metaPath);
    size = std::filesystem::file_size(p, ec);
    if (ec) return false;
    const auto written = std::filesystem::last_write_time(p, ec);
    if (ec) return false;
    time = (std::int64_t)written.time_since_epoch().count();
    return true;
}

void DropMetaCache(const std::string& metaPath) {
    MetaShard& shard = MetaShardFor(metaPath);
    std::unique_lock<std::shared_mutex> lk(shard.Lock);
    shard.Map.erase(metaPath);
}

// The .meta's object dumped as text ("{}" for a missing file or anything that isn't an object), from the cache while the file is as
// it was when it was read.
std::string ReadMetaText(const std::string& metaPath) {
    std::uintmax_t size = 0;
    std::int64_t time = 0;
    if (!StatMeta(metaPath, size, time)) return "{}";
    MetaShard& shard = MetaShardFor(metaPath);
    {
        std::shared_lock<std::shared_mutex> lk(shard.Lock);
        if (auto it = shard.Map.find(metaPath); it != shard.Map.end() && it->second.Size == size && it->second.Time == time)
            return it->second.Text;
    }
    const json j = ReadMetaFull(metaPath); // no lock held: the disk and the parse
    MetaEntry e{size, time, j.empty() ? std::string("{}") : j.dump()};
    std::string text = e.Text;
    std::unique_lock<std::shared_mutex> lk(shard.Lock);
    if (shard.Map.size() > 50000 / kMetaShards) shard.Map.clear(); // bounded; a real project is far below this
    shard.Map[metaPath] = std::move(e);
    return text;
}

// Writes a new .meta sidecar. Returns false on I/O error.
bool WriteMetaFile(const std::string& metaPath, AssetGuid guid, const std::string& type) {
    json j;
    j["metaVersion"] = 1;
    j["guid"] = guid.ToString();
    j["type"] = type;
    // Atomic: a crash mid-write must not truncate a .meta — the asset would lose its GUID and
    // every scene reference to it would break (audit CPP-206).
    DropMetaCache(metaPath);
    return AtomicFile::WriteJson(metaPath, j);
}

// #132 — the path-map key: absolute, lexically normalised, '/' separators, and lower-case on
// Windows (case-insensitive filesystem). Without it "project/a.png", "project\\a.png" and
// "Project/A.png" were three different keys for one file, so GuidForPath missed and one asset
// could be registered several times. Lexical only (no filesystem hit), so it stays cheap on
// hot lookups. g_GuidToPath keeps the caller's own spelling for display/IO.
//
// Memoised for absolute inputs: std::filesystem::absolute is a system call on Windows (~1.6 us),
// and AssetLibrary's any-spelling cache lookups key every entry on a miss - with a few hundred
// assets loaded, one model swap made tens of thousands of these calls (a ~100 ms hitch). An
// absolute path's key never changes; a relative one depends on the working directory, so it isn't
// memoised. The memo is sharded by the path's hash, each shard under its own shared mutex: the asset loaders, the
// project scan and the main thread key paths all the time, and one lock for all of them was the hottest in the database.
constexpr size_t kMemoShards = 32;
struct MemoShard {
    std::shared_mutex Lock;
    std::unordered_map<std::string, std::string> Map;
};
MemoShard& MemoShardFor(const std::string& path) {
    static std::array<MemoShard, kMemoShards> s_Shards;
    return s_Shards[std::hash<std::string>{}(path) & (kMemoShards - 1)];
}

// std::filesystem::path(p).is_absolute() without building a path: a drive and a separator, or a UNC / extended prefix (Windows),
// a leading '/' elsewhere.
bool LooksAbsolute(const std::string& p) {
#ifdef _WIN32
    const auto sep = [](char c) { return c == '/' || c == '\\'; };
    if (p.size() >= 3 && std::isalpha((unsigned char)p[0]) && p[1] == ':' && sep(p[2])) return true;
    return p.size() >= 2 && sep(p[0]) && sep(p[1]);
#else
    return !p.empty() && p[0] == '/';
#endif
}

std::string Key(const std::string& path) {
    const bool memo = LooksAbsolute(path);
    MemoShard* shard = memo ? &MemoShardFor(path) : nullptr;
    if (memo) {
        std::shared_lock<std::shared_mutex> lk(shard->Lock);
        if (auto it = shard->Map.find(path); it != shard->Map.end()) return it->second;
    }
    std::error_code ec;
    std::string k = std::filesystem::absolute(path, ec).lexically_normal().generic_string();
    if (ec || k.empty()) k = std::filesystem::path(path).lexically_normal().generic_string();
    // "C:/Pack/" and "C:/Pack" are one folder (but "C:/" stays a root, not drive-relative "C:").
    while (k.size() > 1 && k.back() == '/' && k[k.size() - 2] != ':') k.pop_back();
#ifdef _WIN32
    for (char& c : k) c = (char)std::tolower((unsigned char)c);
#endif
    if (memo) {
        std::unique_lock<std::shared_mutex> lk(shard->Lock);
        if (shard->Map.size() > 200000 / kMemoShards) shard->Map.clear(); // bounded; a real project is far below this
        shard->Map.emplace(path, k);
    }
    return k;
}

// The map operations. Each takes g_Mutex for its own few instructions; none of them touches the disk.
AssetGuid LookupKey(const std::string& key) {
    std::shared_lock<std::shared_mutex> lk(g_Mutex);
    auto it = g_PathToGuid.find(key);
    return it != g_PathToGuid.end() ? it->second : AssetGuid{};
}

// Registers guid ↔ path in both maps (the caller holds g_RegMutex).
void Register(const std::string& path, AssetGuid guid) {
    const std::string key = Key(path);
    std::unique_lock<std::shared_mutex> lk(g_Mutex);
    g_PathToGuid[key] = guid;
    g_GuidToPath[guid] = path;
    ++g_Revision;
}

// The path registered under `guid`, or "".
std::string OwnerOf(AssetGuid guid) {
    std::shared_lock<std::shared_mutex> lk(g_Mutex);
    auto it = g_GuidToPath.find(guid);
    return it != g_GuidToPath.end() ? it->second : std::string{};
}

// File creation time as a comparable tick count, or 0 if unknown. A copy made in Explorer
// keeps the source's modified time but gets a fresh creation time, so this is what tells
// the original from the copy (#130).
unsigned long long CreationTime(const std::string& path) {
#ifdef _WIN32
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(std::filesystem::path(path).wstring().c_str(), GetFileExInfoStandard, &data))
        return 0;
    return ((unsigned long long)data.ftCreationTime.dwHighDateTime << 32) | data.ftCreationTime.dwLowDateTime;
#else
    (void)path;
    return 0;
#endif
}

// Gives `path` a brand-new GUID and rewrites its .meta, keeping every other field (import
// settings etc.). Returns the new GUID, or an invalid one on I/O failure.
AssetGuid RegenerateGuid(const std::string& path) {
    const std::string meta = MetaPath(path);
    json j = ReadMetaFull(meta);
    AssetGuid guid;
    do { guid = AssetGuid::Generate(); } while (!OwnerOf(guid).empty());
    j["guid"] = guid.ToString();
    if (!j.contains("metaVersion")) j["metaVersion"] = 1;
    DropMetaCache(meta);
    if (!AtomicFile::WriteJson(meta, j)) return {};
    return guid;
}

// #130 — `path`'s .meta holds `guid`, which may already belong to another registered file
// (an asset copied together with its .meta). Resolves the clash the way Unity does: the
// original keeps the GUID and the copy is re-issued a new one, with a warning. Returns the
// GUID `path` should be registered under (the caller holds g_RegMutex, not g_Mutex: this reads the disk).
AssetGuid ResolveDuplicateGuid(const std::string& path, AssetGuid guid) {
    namespace fs = std::filesystem;
    const std::string other = OwnerOf(guid);
    if (other.empty() || Key(other) == Key(path)) return guid;

    std::error_code ec;
    if (!fs::exists(other, ec) || ec || ReadMetaGuid(MetaPath(other)) != guid) {
        // The previous owner is gone or no longer claims this GUID: the file was moved or
        // renamed outside the editor. Follow it rather than treating it as a copy.
        std::unique_lock<std::shared_mutex> lk(g_Mutex);
        g_PathToGuid.erase(Key(other));
        return guid;
    }
    if (fs::equivalent(other, path, ec) && !ec) {
        // Same file under a different spelling of its path — an alias, not a copy.
        const std::string key = Key(path);
        std::unique_lock<std::shared_mutex> lk(g_Mutex);
        g_PathToGuid[key] = guid;
        return guid;
    }

    // A real duplicate. The file created first is the original; if creation times are
    // unavailable or equal (git checkout makes them arbitrary), the lexicographically smaller
    // normalized path keeps the GUID so the outcome is deterministic.
    const unsigned long long tPath = CreationTime(path), tOther = CreationTime(other);
    const bool pathIsOriginal = (tPath && tOther && tPath != tOther) ? tPath < tOther : Key(path) < Key(other);
    const std::string& copy = pathIsOriginal ? other : path;
    const std::string& original = pathIsOriginal ? path : other;

    const AssetGuid fresh = RegenerateGuid(copy);
    if (!fresh.IsValid()) {
        Log::Error("AssetDatabase: '" + copy + "' has the same GUID " + guid.ToString() + " as '" + original +
                   "' and its .meta could not be rewritten. References by GUID may resolve to the wrong asset.");
        return pathIsOriginal ? guid : AssetGuid{};
    }
    Log::Warn("AssetDatabase: '" + copy + "' had the same GUID as '" + original +
              "' (copied together with its .meta?). Assigned it a new GUID " + fresh.ToString() +
              "; '" + original + "' keeps " + guid.ToString() + ".");

    if (!pathIsOriginal) return fresh;
    // The already-registered file turned out to be the copy: move it to its new GUID.
    Register(other, fresh);
    return guid;
}

} // namespace

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------

std::string PathKey(const std::string& path) { return Key(path); }

bool SamePath(const std::string& a, const std::string& b) {
    return !a.empty() && !b.empty() && Key(a) == Key(b);
}

bool IsUnderPath(const std::string& path, const std::string& dir) {
    if (path.empty() || dir.empty()) return false;
    const std::string p = Key(path), d = Key(dir);
    if (p.size() <= d.size() || p.compare(0, d.size(), d) != 0) return false;
    return d.back() == '/' || p[d.size()] == '/'; // (a root key like "c:/" already ends in '/')
}

std::string FindMetaGuid(const std::string& text) {
    const auto space = [&text](size_t i) {
        while (i < text.size() && std::isspace((unsigned char)text[i])) ++i;
        return i;
    };
    for (size_t at = text.find("\"guid\""); at != std::string::npos; at = text.find("\"guid\"", at + 1)) {
        size_t i = space(at + 6);
        if (i >= text.size() || text[i] != ':') continue;
        i = space(i + 1);
        if (i >= text.size() || text[i] != '"') continue;
        ++i;
        if (i + 16 >= text.size() || text[i + 16] != '"') continue;
        std::string g = text.substr(i, 16);
        bool hex = true;
        for (char& c : g) {
            if (!std::isxdigit((unsigned char)c)) { hex = false; break; }
            c = (char)std::tolower((unsigned char)c);
        }
        if (hex) return g;
    }
    return {};
}

std::string AssetType(const std::string& path) {
    std::string ext = std::filesystem::path(path).extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return (char)std::tolower(c); });
    const auto& known = KnownExtensions();
    if (auto it = known.find(ext); it != known.end()) return it->second;
    // #132 - a .json is a scene only under project/scenes (settings.json, layers.json and
    // player.json are not assets), so scenes get GUIDs without every JSON file getting a .meta.
    if (ext == ".json" && IsUnderPath(path, ProjectPaths::Resolve("scenes"))) {
        const std::string name = std::filesystem::path(path).filename().string();
        auto endsWith = [&](const char* s) { const size_t n = std::strlen(s); return name.size() > n && name.compare(name.size() - n, n, s) == 0; };
        if (endsWith(".recovery.json") || endsWith(".backup.json")) return {}; // editor safety copies
        return "scene";
    }
    return {};
}

bool IsSynthetic(const std::string& path) {
    return path.rfind("primitive://", 0) == 0;
}

AssetGuid EnsureGuid(const std::string& path) {
    if (IsSynthetic(path) || path.empty()) return {};
    WaitIfScanning();

    const std::string key = Key(path);
    if (const AssetGuid known = LookupKey(key); known.IsValid()) return known; // the usual case: a shared lock, no I/O

    // First sight of the file. Everything below reads or writes the disk, under g_RegMutex only: lookups never wait for it.
    std::lock_guard<FifoMutex> reg(g_RegMutex);
    if (const AssetGuid known = LookupKey(key); known.IsValid()) return known; // registered while this waited

    // Asset type from the extension (fall back to "asset").
    std::string type = AssetType(path);
    if (type.empty()) type = "asset";

    // Only create a .meta if the source file actually exists on disk. Missing assets (stale
    // scene references, paths from a different checkout) are tracked in-memory only so they
    // don't produce stale .meta files, and the caller can still load/fail gracefully.
    std::error_code existEc;
    if (!std::filesystem::exists(path, existEc) || existEc) return {};

    std::string meta = MetaPath(path);
    AssetGuid guid = ReadMetaGuid(meta);
    std::error_code metaEc;
    if (!guid.IsValid() && std::filesystem::exists(meta, metaEc)) {
        // #131 — the sidecar exists but is unreadable. Never overwrite it blindly: keep a copy,
        // try to recover its GUID, and say so loudly.
        const std::string bak = meta + ".bak";
        std::filesystem::copy_file(meta, bak, std::filesystem::copy_options::overwrite_existing, metaEc);
        guid = SalvageMetaGuid(meta);
        if (guid.IsValid()) {
            Log::Error("AssetDatabase: '" + meta + "' is corrupt; recovered its GUID " + guid.ToString() +
                       " and rewrote it (import settings reset; original kept as " + bak + ").");
            if (!WriteMetaFile(meta, guid, type)) Log::Warn("AssetDatabase: failed to rewrite '" + meta + "'");
            guid = ResolveDuplicateGuid(path, guid);
            if (!guid.IsValid()) return {};
            Register(path, guid);
            return guid;
        }
        Log::Error("AssetDatabase: '" + meta + "' is corrupt and has no recoverable GUID - assigning a new "
                   "one. References to this asset by GUID will break; the original is kept as " + bak + ".");
    }
    if (!guid.IsValid()) {
        // #125 — never litter a folder outside the project (Downloads, another repo, read-only
        // media) with .meta sidecars. Such a file is referenced by path only; importing copies
        // it into the project first, where it gets a GUID.
        if (!IsUnderPath(path, ProjectPaths::Root()) && !IsUnderPath(path, EnginePaths::Resolve("assets")))
            return {};
        guid = AssetGuid::Generate();
        if (!WriteMetaFile(meta, guid, type)) {
            Log::Warn("AssetDatabase: failed to write .meta for '" + path + "'");
            return {};
        }
    } else {
        guid = ResolveDuplicateGuid(path, guid);
        if (!guid.IsValid()) return {};
    }

    Register(path, guid);
    return guid;
}

AssetGuid GuidForPath(const std::string& path) {
    WaitIfScanning();
    return LookupKey(Key(path));
}

std::string PathForGuid(AssetGuid guid) {
    WaitIfScanning();
    return OwnerOf(guid);
}

std::string Resolve(AssetGuid guid, const std::string& fallbackPath) {
    if (guid.IsValid()) {
        std::string path = PathForGuid(guid);
        if (!path.empty()) return path;
    }
    return fallbackPath;
}

void NotifyMoved(const std::string& oldPath, const std::string& newPath) {
    if (oldPath == newPath) return;
    WaitIfScanning();

    const std::string oldKey = Key(oldPath);
    std::lock_guard<FifoMutex> reg(g_RegMutex); // the .meta move below is disk I/O: not under g_Mutex
    const AssetGuid guid = LookupKey(oldKey);    // under the lock: a path forgotten or moved while this waited is not moved twice
    if (!guid.IsValid()) return;

    // #132 — move the .meta sidecar FIRST and only re-key the maps if that worked (or there was
    // no sidecar to move). Updating the maps regardless left the in-memory GUID at the new path
    // while its .meta stayed behind at the old one, so the next launch minted a fresh GUID.
    std::error_code ec;
    const std::string oldMeta = MetaPath(oldPath);
    if (std::filesystem::exists(oldMeta, ec)) {
        std::filesystem::rename(oldMeta, MetaPath(newPath), ec);
        if (ec) {
            Log::Error("AssetDatabase: failed to move .meta from '" + oldPath + "' to '" + newPath +
                       "' (" + ec.message() + ") - the asset keeps its GUID only until the editor restarts.");
            return;
        }
        DropMetaCache(oldMeta);
        DropMetaCache(MetaPath(newPath));
    }
    {
        std::unique_lock<std::shared_mutex> lk(g_Mutex);
        g_PathToGuid.erase(oldKey);
        g_GuidToPath.erase(guid);
    }
    Register(newPath, guid);
}

std::vector<std::string> ParseExternalAssetList(const std::string& csvText) {
    std::vector<std::string> paths;
    std::istringstream in(csvText);
    std::string line;
    bool first = true;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const bool header = first;
        first = false;
        if (line.empty() || line[0] == '#') continue;
        std::string path;
        if (line[0] == '"') { // quoted first field ("" is an escaped quote)
            for (size_t i = 1; i < line.size(); ++i) {
                if (line[i] != '"') { path += line[i]; continue; }
                if (i + 1 < line.size() && line[i + 1] == '"') { path += '"'; ++i; continue; }
                break;
            }
        } else {
            path = line.substr(0, line.find(','));
        }
        if (header && path == "path") continue;
        if (!path.empty()) paths.push_back(path);
    }
    return paths;
}

// Absolute paths of the files external_assets.csv lists (see the header), read fresh per scan.
static std::vector<std::string> ExternalAssetPaths() {
    std::ifstream f(ProjectPaths::Resolve("external_assets.csv"), std::ios::binary);
    if (!f) return {};
    std::stringstream ss;
    ss << f.rdbuf();
    std::vector<std::string> paths = ParseExternalAssetList(ss.str());
    for (std::string& p : paths) p = ProjectPaths::Resolve(p);
    return paths;
}

bool IsUnfetchedExternal(const std::string& path) {
    static std::once_flag s_Once;
    static std::unordered_set<std::string> s_Keys;
    std::call_once(s_Once, [] {
        for (const std::string& p : ExternalAssetPaths()) s_Keys.insert(Key(p));
    });
    const std::string resolved = ProjectPaths::Resolve(path);
    if (!s_Keys.count(Key(resolved))) return false;
    std::error_code ec;
    return !std::filesystem::exists(resolved, ec);
}

void ScanProject() {
    namespace fs = std::filesystem;
    const auto t0 = std::chrono::steady_clock::now();
    const std::string root = ProjectPaths::Root();
    int assets = 0;

    // Third-party files kept on the shared Drive: a missing one keeps its .meta (pruning it would
    // mint a new GUID once the file is copied in and break every reference to it).
    const std::vector<std::string> external = ExternalAssetPaths();
    std::unordered_set<std::string> externalKeys;
    externalKeys.reserve(external.size());
    for (const std::string& p : external) externalKeys.insert(PathKey(p));

    std::vector<std::string> orphanMetas;
    std::error_code ec;
    for (auto it = fs::recursive_directory_iterator(root, ec); it != fs::recursive_directory_iterator(); it.increment(ec)) {
        if (ec) { ec.clear(); continue; }
        const auto& entry = *it;
        // #133 / #132 — Library/ holds caches (thumbnails etc.) and screenshots/ holds editor
        // captures, not assets. Scanning them gave every cached thumbnail and every screenshot
        // its own .meta and GUID. (A screenshot used as a texture still gets one on first use.)
        if (it.depth() == 0 && entry.is_directory(ec)) {
            const std::string dir = entry.path().filename().string();
            if (dir == "Library" || dir == "screenshots") {
                it.disable_recursion_pending();
                continue;
            }
        }
        if (!entry.is_regular_file(ec)) { ec.clear(); continue; }

        std::string path = entry.path().lexically_normal().string();

        // .meta files aren't assets. #132 — one whose asset is gone (deleted outside the editor)
        // is an orphan; collected here and pruned below.
        if (path.size() > 5 && path.substr(path.size() - 5) == ".meta") {
            const std::string assetPath = path.substr(0, path.size() - 5);
            std::error_code existEc;
            if (!AssetType(assetPath).empty() && !fs::exists(assetPath, existEc) && !existEc &&
                !externalKeys.count(PathKey(assetPath)))
                orphanMetas.push_back(path);
            continue;
        }

        if (AssetType(path).empty()) continue;
        EnsureGuid(path);
        ++assets;
    }

    int missingExternal = 0;
    for (const std::string& p : external) {
        std::error_code existEc;
        if (!fs::exists(p, existEc)) ++missingExternal;
    }
    g_MissingExternal.store(missingExternal, std::memory_order_relaxed);
    if (missingExternal > 0)
        Log::Warn("AssetDatabase: " + std::to_string(missingExternal) + " of " + std::to_string(external.size()) +
                  " third-party asset file(s) in external_assets.csv are missing - copy them from the shared Drive "
                  "with tools/assets/fetch-assets.ps1. Their .meta files are kept.");

    // Unity deletes a .meta whose asset no longer exists; do the same, but say which ones.
    for (const std::string& meta : orphanMetas) {
        std::error_code rmEc;
        if (fs::remove(meta, rmEc))
            Log::Info("AssetDatabase: removed orphaned '" + ProjectPaths::Relativize(meta) + "' (its asset no longer exists).");
    }
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    char buf[96];
    std::snprintf(buf, sizeof(buf), "AssetDatabase: %d asset(s) registered in %.0f ms.", assets, ms);
    Log::Info(buf);
}

int MissingExternalCount() {
    WaitIfScanning();
    return g_MissingExternal.load(std::memory_order_relaxed);
}

void ShutdownScan() {
    if (g_ScanWorker.Thread.joinable()) g_ScanWorker.Thread.join();
}

void WaitForScan() { WaitIfScanning(); }

void BeginScanProject() {
    if (g_Scanning.exchange(true)) return; // already running
    if (g_ScanWorker.Thread.joinable()) g_ScanWorker.Thread.join(); // a previous, finished scan
    std::lock_guard<std::mutex> lk(g_ScanMutex); // held until the worker's id is recorded
    g_ScanWorker.Thread = std::thread([] {
        {
            std::lock_guard<std::mutex> wait(g_ScanMutex); // g_ScanThread is set by now
        }
        try { ScanProject(); } catch (...) { Log::Error("AssetDatabase: the project scan failed."); }
        {
            std::lock_guard<std::mutex> done(g_ScanMutex);
            g_ScanThread = {};
            g_Scanning.store(false, std::memory_order_release);
        }
        g_ScanDone.notify_all();
    });
    g_ScanThread = g_ScanWorker.Thread.get_id();
}


namespace {
std::string RefFileAbsolute(const std::string& file) {
    return std::filesystem::path(file).is_absolute() ? file : ProjectPaths::Resolve(file);
}
} // namespace

std::string RefGuid(const std::string& ref) {
    const std::string file = ref.substr(0, ref.find('#'));
    if (file.empty() || IsSynthetic(file)) return {};
    const std::string abs = RefFileAbsolute(file);
    std::error_code ec;
    if (!std::filesystem::is_regular_file(abs, ec)) return {};
    const AssetGuid g = EnsureGuid(abs);
    return g.IsValid() ? g.ToString() : std::string();
}

std::string FollowRef(const std::string& ref, const std::string& guid) {
    if (guid.empty()) return ref;
    const size_t hash = ref.find('#');
    const std::string file = ref.substr(0, hash);
    std::error_code ec;
    if (!file.empty() && std::filesystem::exists(RefFileAbsolute(file), ec)) return ref;
    const std::string moved = PathForGuid(AssetGuid::FromString(guid));
    if (moved.empty() || !std::filesystem::exists(moved, ec)) return ref;
    const std::string followed = ProjectPaths::Relativize(moved) + (hash == std::string::npos ? std::string() : ref.substr(hash));
    Log::Info("AssetDatabase: reference '" + ref + "' followed its file to '" + followed + "'.");
    return followed;
}

void ForgetPath(const std::string& path) {
    WaitIfScanning();
    const std::string key = Key(path);
    std::lock_guard<FifoMutex> reg(g_RegMutex);
    std::unique_lock<std::shared_mutex> lk(g_Mutex);
    auto it = g_PathToGuid.find(key);
    if (it == g_PathToGuid.end()) return;
    auto back = g_GuidToPath.find(it->second);
    if (back != g_GuidToPath.end() && Key(back->second) == key) g_GuidToPath.erase(back);
    g_PathToGuid.erase(it);
    ++g_Revision;
}

std::uint64_t Revision() {WaitIfScanning();return g_Revision.load();}

std::string ReadMetaFields(const std::string& path) {
    if (IsSynthetic(path)) return "{}";
    WaitIfScanning();
    // No g_Mutex: this touches no map, and .meta writes are atomic renames, so a read sees the
    // old file or the new one. (Held across the read and parse, it stalled every GUID lookup on
    // the main thread behind the asset-loader workers.) The parse itself is cached per file change (ReadMetaText).
    return ReadMetaText(MetaPath(path));
}

bool MergeMetaFields(const std::string& path, const std::string& fieldsJson) {
    if (IsSynthetic(path)) return false;

    json incoming;
    try { incoming = json::parse(fieldsJson); } catch (...) { return false; }
    if (!incoming.is_object()) return false;

    WaitIfScanning();
    // The read-merge-write of the sidecar is one step per file: g_RegMutex orders writers, g_Mutex is not held across the disk.
    // The GUID is looked up under it too: looked up before, a NotifyMoved that moved this .meta in between left the merge reading
    // a sidecar that was no longer there and writing a fresh one at the old path (an orphan carrying the moved asset's GUID).
    std::lock_guard<FifoMutex> reg(g_RegMutex);
    const AssetGuid guid = LookupKey(Key(path));
    if (!guid.IsValid()) return false;

    std::string meta = MetaPath(path);
    json j = ReadMetaFull(meta);
    const json before = j;

    if (!j.contains("metaVersion")) j["metaVersion"] = 1;
    if (!j.contains("guid"))        j["guid"] = guid.ToString();
    if (!j.contains("type")) {
        const std::string type = AssetType(path);
        j["type"] = type.empty() ? std::string("asset") : type;
    }

    for (auto& [key, val] : incoming.items()) j[key] = val;
    // Nothing new: leave the file alone. An undo re-applies every asset's metadata, and a
    // rewrite that changes nothing still dirties tracked .meta files.
    if (j == before) return true;

    DropMetaCache(meta);
    return AtomicFile::WriteJson(meta, j); // atomic — see WriteMetaFile (audit CPP-206)
}

} // namespace AssetDatabase
