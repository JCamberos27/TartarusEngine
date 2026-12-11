#pragma once
#include <memory>
#include <string>
#include <vector>

// #132 - notices files added, removed, renamed or edited in the project folder while the editor
// runs (Explorer, git, an image editor saving over a texture), the way Unity's Asset Database
// does. A background thread reads the OS change journal for the folder tree
// (ReadDirectoryChangesW); the main thread drains settled changes once per frame.
//
// Changes are coalesced per path and only handed out once a path has been quiet for `settleMs`,
// so a file still being written (a big FBX copy, a PNG export) isn't read half-finished. Editor-
// only folders (Library/, screenshots/, layouts/) and temp files are never reported.
namespace ProjectWatcher {

struct Change {
    enum class Kind { Added, Removed, Modified, Renamed };
    Kind Type = Kind::Modified;
    std::string Path;     // absolute, native separators
    std::string OldPath;  // Renamed only: where it was before
};

// Starts watching `root` (recursively). Safe to call again with the same root; a different root
// restarts the watch. False when the folder can't be watched (it's then simply not watched).
bool Start(const std::string& root);
void Stop();
bool IsRunning();

// Every change whose path has been quiet for at least `settleMs`. When the OS journal
// overflowed (thousands of changes at once) `overflowed` is set: callers should rescan instead.
std::vector<Change> Drain(int settleMs, bool& overflowed);

// A watch of one folder tree outside the project's own (the engine's shader folder), for a cache that wants "this file changed"
// without walking the folder every second. The same OS journal (ReadDirectoryChangesW) feeds it; it reports the absolute path of every
// file written, added or renamed into place, once the path has been quiet for the settle time. Nothing else is filtered: the caller
// picks the extensions it cares about. Where the folder can't be watched (it doesn't exist, another OS) Start returns false and the
// caller keeps whatever polling it had.
class FolderWatch {
public:
    FolderWatch();
    ~FolderWatch();
    FolderWatch(const FolderWatch&) = delete;
    FolderWatch& operator=(const FolderWatch&) = delete;

    bool Start(const std::string& root);
    void Stop();
    bool IsRunning() const;
    const std::string& Root() const;
    // Appends the settled paths to `out` and forgets them.
    void TakeSettled(int settleMs, std::vector<std::string>& out);

private:
    struct Impl;
    std::unique_ptr<Impl> m_Impl;
};

} // namespace ProjectWatcher
