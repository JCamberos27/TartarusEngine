#include "ProjectWatcher.h"
#include "AssetDatabase.h"
#include "Log.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <filesystem>
#include <mutex>
#include <thread>
#include <unordered_map>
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

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

namespace ProjectWatcher {
namespace {

struct Pending {
    Change C;
    Clock::time_point Last;
};

std::mutex g_Mutex;
std::unordered_map<std::string, Pending> g_Pending; // keyed by Key(Change::Path)
bool g_Overflowed = false;

std::thread g_Thread;
std::atomic<bool> g_Running{false};
std::string g_Root;
#ifdef _WIN32
HANDLE g_StopEvent = nullptr;
HANDLE g_ReadyEvent = nullptr; // set once the first directory read is armed (Start waits on it)
#endif

std::string Key(const std::string& p) { return AssetDatabase::PathKey(p); }
// A bare file name, compared the way Windows does (case-insensitively). Key() would make it absolute against the working
// directory first: a filesystem call per pending change for nothing.
std::string NameKey(const std::string& path) {
    std::string n = std::filesystem::path(path).filename().string();
    for (char& ch : n) ch = (char)std::tolower((unsigned char)ch);
    return n;
}

// Paths the editor itself churns (caches, captures, layouts) and transient files are never news.
bool Ignored(const fs::path& rel) {
    if (rel.empty()) return true;
    std::string first = rel.begin()->string();
    std::transform(first.begin(), first.end(), first.begin(), [](unsigned char c) { return (char)std::tolower(c); });
    if (first == "library" || first == "screenshots" || first == "layouts") return true;
    const std::string name = rel.filename().string();
    if (name.find(".tmp-") != std::string::npos) return true;        // AtomicFile's temp files
    if (name.size() > 4 && name.compare(name.size() - 4, 4, ".tmp") == 0) return true;
    if (name.rfind("~$", 0) == 0) return true;                         // Office-style lock files
    if (name.size() > 5 && name.compare(name.size() - 5, 5, ".meta") == 0) return true; // follow their asset
    return false;
}

// Folds a new event for one path into whatever is already pending for it (caller holds g_Mutex).
void Record(Change c) {
    const auto now = Clock::now();
    const std::string key = Key(c.Path);
    if (c.Type == Change::Kind::Renamed) {
        // A rename of something already pending chains onto it (a -> b -> c is a -> c).
        auto prev = g_Pending.find(Key(c.OldPath));
        if (prev != g_Pending.end()) {
            Change merged = c;
            if (prev->second.C.Type == Change::Kind::Added) { merged.Type = Change::Kind::Added; merged.OldPath.clear(); }
            else if (prev->second.C.Type == Change::Kind::Renamed) merged.OldPath = prev->second.C.OldPath;
            g_Pending.erase(prev);
            c = merged;
        }
        g_Pending[key] = {c, now};
        return;
    }
    auto it = g_Pending.find(key);
    if (it == g_Pending.end()) { g_Pending[key] = {c, now}; return; }
    Change& p = it->second.C;
    using K = Change::Kind;
    if (p.Type == K::Added && c.Type == K::Removed) { g_Pending.erase(it); return; }   // a temp file
    // Replaced in place: deleted, then created again, or put back by an atomic save (a temp file
    // renamed over it arrives as Modified) before the delete settled. It exists: report a write.
    if (p.Type == K::Removed && (c.Type == K::Added || c.Type == K::Modified)) p.Type = K::Modified;
    else if (c.Type == K::Removed) { p.Type = K::Removed; p.OldPath.clear(); }
    // Added/Renamed followed by Modified stays Added/Renamed.
    it->second.Last = now;
}

#ifdef _WIN32
// A folder added or renamed arrives as one event; report each file inside it.
void RecordFolder(const fs::path& dir, const fs::path& oldDir, Change::Kind kind) {
    std::error_code ec;
    for (auto it = fs::recursive_directory_iterator(dir, fs::directory_options::skip_permission_denied, ec);
         !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        if (!it->is_regular_file(ec)) continue;
        const fs::path rel = fs::relative(it->path(), dir, ec);
        if (Ignored(fs::relative(it->path(), g_Root, ec))) continue;
        Change c;
        c.Type = kind;
        c.Path = it->path().string();
        if (kind == Change::Kind::Renamed) c.OldPath = (oldDir / rel).string();
        Record(c);
    }
}

void ThreadMain(std::wstring rootW) {
    HANDLE dir = CreateFileW(rootW.c_str(), FILE_LIST_DIRECTORY,
                             FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                             FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr);
    if (dir == INVALID_HANDLE_VALUE) {
        Log::Warn("Project watcher: can't watch '" + g_Root + "' - changes made outside the editor are picked up on restart.");
        g_Running = false;
        SetEvent(g_ReadyEvent);
        return;
    }
    OVERLAPPED ov{};
    ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    alignas(DWORD) static BYTE buffer[64 * 1024];
    const DWORD filter = FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME |
                         FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_SIZE;
    const fs::path root(g_Root);

    std::vector<BYTE> events; // a copy of each batch, so the next read is armed before this one is processed
    bool firstArm = true;
    auto arm = [&] {
        ResetEvent(ov.hEvent);
        return ReadDirectoryChangesW(dir, buffer, sizeof(buffer), TRUE, filter, nullptr, &ov, nullptr) != FALSE;
    };
    bool armed = arm();
    while (g_Running) {
        if (firstArm) { firstArm = false; SetEvent(g_ReadyEvent); }
        if (!armed) {
            Log::Warn("Project watcher: stopped (ReadDirectoryChangesW failed).");
            break;
        }
        HANDLE waits[2] = {ov.hEvent, g_StopEvent};
        const DWORD w = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
        if (w != WAIT_OBJECT_0) { // stop requested
            CancelIoEx(dir, &ov);
            DWORD cancelled = 0;
            GetOverlappedResult(dir, &ov, &cancelled, TRUE); // the kernel may still write &ov/buffer until this returns
            break;
        }
        DWORD bytes = 0;
        if (!GetOverlappedResult(dir, &ov, &bytes, FALSE)) { armed = arm(); continue; }
        events.assign(buffer, buffer + bytes);
        armed = arm(); // re-arm now: changes made while this batch is processed must not fall in a gap
        std::lock_guard<std::mutex> lk(g_Mutex);
        if (bytes == 0) { g_Overflowed = true; continue; } // too many changes at once: rescan

        std::wstring renamedFrom;
        for (auto* info = reinterpret_cast<FILE_NOTIFY_INFORMATION*>(events.data());;) {
            const std::wstring relW(info->FileName, info->FileNameLength / sizeof(WCHAR));
            const fs::path rel(relW);
            const fs::path abs = (root / rel).lexically_normal();
            if (!Ignored(rel)) {
                std::error_code ec;
                const bool isDir = fs::is_directory(abs, ec);
                Change c;
                c.Path = abs.string();
                switch (info->Action) {
                    case FILE_ACTION_ADDED:
                        if (isDir) RecordFolder(abs, {}, Change::Kind::Added);
                        else { c.Type = Change::Kind::Added; Record(c); }
                        break;
                    case FILE_ACTION_REMOVED:
                        c.Type = Change::Kind::Removed; // a file or a whole folder; the consumer matches prefixes
                        Record(c);
                        break;
                    case FILE_ACTION_MODIFIED:
                        if (!isDir) { c.Type = Change::Kind::Modified; Record(c); }
                        break;
                    case FILE_ACTION_RENAMED_OLD_NAME:
                        renamedFrom = relW;
                        break;
                    case FILE_ACTION_RENAMED_NEW_NAME: {
                        const fs::path oldAbs = (root / fs::path(renamedFrom)).lexically_normal();
                        if (renamedFrom.empty() || Ignored(fs::path(renamedFrom))) {
                            // Renamed from a temp/ignored name (e.g. an atomic save): it's a write.
                            if (isDir) RecordFolder(abs, {}, Change::Kind::Added);
                            else { c.Type = Change::Kind::Modified; Record(c); }
                        } else if (isDir) {
                            RecordFolder(abs, oldAbs, Change::Kind::Renamed);
                        } else {
                            c.Type = Change::Kind::Renamed;
                            c.OldPath = oldAbs.string();
                            Record(c);
                        }
                        renamedFrom.clear();
                        break;
                    }
                }
            } else if (info->Action == FILE_ACTION_RENAMED_OLD_NAME) {
                renamedFrom = relW; // an ignored name renamed to a real one (atomic save) - handled above
            }
            if (info->NextEntryOffset == 0) break;
            info = reinterpret_cast<FILE_NOTIFY_INFORMATION*>(reinterpret_cast<BYTE*>(info) + info->NextEntryOffset);
        }
    }
    CloseHandle(ov.hEvent);
    CloseHandle(dir);
}
#endif

} // namespace

bool Start(const std::string& root) {
#ifdef _WIN32
    if (g_Running && Key(root) == Key(g_Root)) return true;
    Stop();
    std::error_code ec;
    if (!fs::is_directory(root, ec)) return false;
    g_Root = fs::absolute(root, ec).lexically_normal().string();
    g_StopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g_ReadyEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g_Running = true;
    g_Thread = std::thread(ThreadMain, fs::path(g_Root).wstring());
    WaitForSingleObject(g_ReadyEvent, 5000); // the watch is live when Start returns: nothing after it is missed
    return g_Running; // false when the directory couldn't be opened
#else
    (void)root;
    return false;
#endif
}

void Stop() {
#ifdef _WIN32
    if (!g_Thread.joinable()) return;
    g_Running = false;
    SetEvent(g_StopEvent);
    g_Thread.join();
    CloseHandle(g_StopEvent);
    g_StopEvent = nullptr;
    CloseHandle(g_ReadyEvent);
    g_ReadyEvent = nullptr;
    std::lock_guard<std::mutex> lk(g_Mutex);
    g_Pending.clear();
    g_Overflowed = false;
#endif
}

bool IsRunning() { return g_Running; }

std::vector<Change> Drain(int settleMs, bool& overflowed) {
    std::vector<Change> out;
    const auto now = Clock::now();
    const auto settle = std::chrono::milliseconds(settleMs);
    std::lock_guard<std::mutex> lk(g_Mutex);
    overflowed = g_Overflowed;
    g_Overflowed = false;
    // Hand out settled entries and hold back only the unsettled ones, so one file that is written
    // continuously can't starve the rest. A Removed and an Added sharing a file name are a possible
    // move and are held back together if either is still settling.
    auto nameOf = [](const std::string& key) { return fs::path(key).filename().string(); };
    std::unordered_map<std::string, bool> busyNames;
    for (const auto& [key, p] : g_Pending)
        if (now - p.Last < settle && (p.C.Type == Change::Kind::Removed || p.C.Type == Change::Kind::Added))
            busyNames[nameOf(key)] = true;
    for (auto it = g_Pending.begin(); it != g_Pending.end();) {
        const bool pairable = it->second.C.Type == Change::Kind::Removed || it->second.C.Type == Change::Kind::Added;
        const bool busy = now - it->second.Last < settle || (pairable && busyNames.count(nameOf(it->first)));
        if (busy) { ++it; continue; }
        out.push_back(std::move(it->second.C));
        it = g_Pending.erase(it);
    }

    // A Removed + an Added with the same file name in one batch is a move (Explorer moves across
    // folders that way): report it as a rename so the asset keeps its identity. Only an unambiguous
    // pair (exactly one of each for that name) is treated as a move.
    struct NameGroup { int Removed = -1, Added = -1, RemovedCount = 0, AddedCount = 0; };
    std::unordered_map<std::string, NameGroup> groups;
    for (int i = 0; i < (int)out.size(); ++i) {
        const Change& c = out[i];
        if (c.Type != Change::Kind::Removed && c.Type != Change::Kind::Added) continue;
        NameGroup& g = groups[NameKey(c.Path)];
        if (c.Type == Change::Kind::Removed) { g.Removed = i; ++g.RemovedCount; }
        else { g.Added = i; ++g.AddedCount; }
    }
    for (const auto& [name, g] : groups) {
        if (g.RemovedCount != 1 || g.AddedCount != 1) continue;
        out[g.Added].Type = Change::Kind::Renamed;
        out[g.Added].OldPath = out[g.Removed].Path;
        out[g.Removed].Path.clear(); // consumed
    }
    out.erase(std::remove_if(out.begin(), out.end(), [](const Change& c) { return c.Path.empty(); }), out.end());
    return out;
}

// --- FolderWatch ------------------------------------------------------------------------------------------------------

struct FolderWatch::Impl {
    std::mutex Lock;
    std::unordered_map<std::string, Clock::time_point> Pending; // absolute path -> last event
    std::thread Thread;
    std::atomic<bool> Running{false};
    std::string Root;
#ifdef _WIN32
    HANDLE StopEvent = nullptr;
    HANDLE ReadyEvent = nullptr;

    void Main(std::wstring rootW) {
        HANDLE dir = CreateFileW(rootW.c_str(), FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                 OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr);
        if (dir == INVALID_HANDLE_VALUE) {
            Running = false;
            SetEvent(ReadyEvent);
            return;
        }
        OVERLAPPED ov{};
        ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        std::vector<BYTE> buffer(64 * 1024), events;
        const DWORD filter = FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_SIZE;
        const fs::path root(Root);
        auto arm = [&] {
            ResetEvent(ov.hEvent);
            return ReadDirectoryChangesW(dir, buffer.data(), (DWORD)buffer.size(), TRUE, filter, nullptr, &ov, nullptr) != FALSE;
        };
        bool armed = arm();
        SetEvent(ReadyEvent);
        while (Running && armed) {
            HANDLE waits[2] = {ov.hEvent, StopEvent};
            if (WaitForMultipleObjects(2, waits, FALSE, INFINITE) != WAIT_OBJECT_0) {
                CancelIoEx(dir, &ov);
                DWORD cancelled = 0;
                GetOverlappedResult(dir, &ov, &cancelled, TRUE);
                break;
            }
            DWORD bytes = 0;
            if (!GetOverlappedResult(dir, &ov, &bytes, FALSE)) {
                armed = arm();
                continue;
            }
            events.assign(buffer.begin(), buffer.begin() + bytes);
            armed = arm();
            if (bytes == 0) continue; // the journal overflowed; a cache that cares re-reads on its own schedule
            std::lock_guard<std::mutex> lk(Lock);
            const auto now = Clock::now();
            for (auto* info = reinterpret_cast<FILE_NOTIFY_INFORMATION*>(events.data());;) {
                const bool wrote = info->Action == FILE_ACTION_ADDED || info->Action == FILE_ACTION_MODIFIED ||
                                   info->Action == FILE_ACTION_RENAMED_NEW_NAME;
                if (wrote) {
                    const fs::path rel(std::wstring(info->FileName, info->FileNameLength / sizeof(WCHAR)));
                    Pending[(root / rel).lexically_normal().string()] = now;
                }
                if (info->NextEntryOffset == 0) break;
                info = reinterpret_cast<FILE_NOTIFY_INFORMATION*>(reinterpret_cast<BYTE*>(info) + info->NextEntryOffset);
            }
        }
        CloseHandle(ov.hEvent);
        CloseHandle(dir);
    }
#endif
};

FolderWatch::FolderWatch() : m_Impl(std::make_unique<Impl>()) {}
FolderWatch::~FolderWatch() { Stop(); }

bool FolderWatch::Start(const std::string& root) {
#ifdef _WIN32
    Stop();
    std::error_code ec;
    if (!fs::is_directory(root, ec)) return false;
    Impl& d = *m_Impl;
    d.Root = fs::absolute(root, ec).lexically_normal().string();
    d.StopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    d.ReadyEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    d.Running = true;
    d.Thread = std::thread([&d, w = fs::path(d.Root).wstring()] { d.Main(w); });
    WaitForSingleObject(d.ReadyEvent, 5000); // live when Start returns: nothing after it is missed
    if (!d.Running) {
        Stop();
        return false;
    }
    return true;
#else
    (void)root;
    return false;
#endif
}

void FolderWatch::Stop() {
#ifdef _WIN32
    Impl& d = *m_Impl;
    if (d.Thread.joinable()) {
        d.Running = false;
        SetEvent(d.StopEvent);
        d.Thread.join();
    }
    if (d.StopEvent) CloseHandle(d.StopEvent);
    if (d.ReadyEvent) CloseHandle(d.ReadyEvent);
    d.StopEvent = d.ReadyEvent = nullptr;
    d.Running = false;
    std::lock_guard<std::mutex> lk(d.Lock);
    d.Pending.clear();
#endif
}

bool FolderWatch::IsRunning() const { return m_Impl->Running; }
const std::string& FolderWatch::Root() const { return m_Impl->Root; }

void FolderWatch::TakeSettled(int settleMs, std::vector<std::string>& out) {
    Impl& d = *m_Impl;
    const auto now = Clock::now();
    const auto settle = std::chrono::milliseconds(settleMs);
    std::lock_guard<std::mutex> lk(d.Lock);
    for (auto it = d.Pending.begin(); it != d.Pending.end();) {
        if (now - it->second < settle) {
            ++it;
            continue;
        }
        out.push_back(it->first);
        it = d.Pending.erase(it);
    }
}

} // namespace ProjectWatcher
