#include "SceneMigration.h"

#include "SceneSerializerInternal.h"

#include <cctype>
#include <system_error>

namespace SceneMigration {

namespace {

using nlohmann::json;
namespace fs = std::filesystem;

// v0 -> v1 (#122): boxes wrote "center" / "size"; every entity now uses "position" / "scale".
void LegacyBoxKeys(json& root) { SceneDetail::UpgradeLegacyBoxKeys(root); }

// v3 -> v4 (#123): every entity "rotation" went from YXZ Euler degrees [x,y,z] to a quaternion [x,y,z,w].
bool IsEuler(const json& v) {
    return v.is_array() && v.size() == 3 && v[0].is_number() && v[1].is_number() && v[2].is_number();
}
void EulerToQuaternion(json& v) {
    if (IsEuler(v)) v = SceneDetail::QuatToJson(QuaternionFromEulerYXZ(SceneDetail::JsonToVec3(v)));
}
void RotationsToQuaternions(json& root) {
    for (const char* key : {"boxes", "models", "empties", "prefabInstances"}) {
        auto list = root.find(key);
        if (list == root.end() || !list->is_array()) continue;
        for (json& entity : *list) {
            if (!entity.is_object()) continue;
            if (auto r = entity.find("rotation"); r != entity.end()) EulerToQuaternion(*r);
            // A prefab instance's per-field overrides can carry the same value for any entity inside it.
            auto overrides = entity.find("overrides");
            if (overrides == entity.end() || !overrides->is_array()) continue;
            for (json& ov : *overrides) {
                if (!ov.is_object() || ov.contains("op")) continue;
                auto c = ov.find("c"), f = ov.find("f"), v = ov.find("v");
                if (c != ov.end() && f != ov.end() && v != ov.end() && c->is_string() && f->is_string() &&
                    *c == "Transform" && *f == "rotation")
                    EulerToQuaternion(*v);
            }
        }
    }
}

struct Step {
    const char* What;      // one line for the migration log
    void (*Run)(json&);    // upgrades a file of version (this step's index) to the next
};

// kSteps[n] upgrades version n to n + 1. Append one when kCurrentVersion is bumped; never edit a step that has
// shipped. Steps that only note a change which needs no data conversion (every new field is optional on load,
// and an absent one keeps its default) have a null Run.
constexpr Step kSteps[] = {
    /* 0 -> 1 */ {"boxes' \"center\"/\"size\" keys renamed to \"position\"/\"scale\"", LegacyBoxKeys},
    /* 1 -> 2 */ {"format v2 (new optional scene fields only)", nullptr},
    /* 2 -> 3 */ {"format v3: post-processing and shadow settings live on the scene (absent: defaults)", nullptr},
    /* 3 -> 4 */ {"transform rotation storage migrated from YXZ Euler degrees to quaternions", RotationsToQuaternions},
};
static_assert(sizeof(kSteps) / sizeof(kSteps[0]) == (size_t)kCurrentVersion, "one migration step per version");

std::string Lower(std::string s) {
    for (char& c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}

bool EndsWith(const std::string& s, const char* suffix) {
    const size_t n = std::char_traits<char>::length(suffix);
    return s.size() >= n && s.compare(s.size() - n, n, suffix) == 0;
}

// Reads and parses a JSON file; false (with `why`) when it can't.
bool ReadJsonFile(const fs::path& path, json& out, std::string& why) {
    std::ifstream f(path, std::ios::binary);
    if (!f.is_open()) { why = "can't open it"; return false; }
    out = json::parse(f, nullptr, /*allow_exceptions=*/false);
    if (out.is_discarded()) { why = "not valid JSON"; return false; }
    if (!out.is_object()) { why = "not a scene object"; return false; }
    return true;
}

} // namespace

int VersionOf(const json& root) {
    if (!root.is_object()) return 0;
    const auto it = root.find("formatVersion");
    if (it == root.end() || !it->is_number_integer()) return 0;
    return it->get<int>();
}

Result Migrate(json& root, std::vector<std::string>* log) {
    const int from = VersionOf(root);
    if (from > kCurrentVersion) return Result::TooNew;
    if (from == kCurrentVersion) return Result::Current;
    for (int v = std::max(from, 0); v < kCurrentVersion; ++v) {
        if (kSteps[v].Run) kSteps[v].Run(root);
        if (log) log->push_back(kSteps[v].What);
    }
    root["formatVersion"] = kCurrentVersion;
    return Result::Upgraded;
}

void ReportTooNew(int version, const std::string& what) {
    const std::string msg = what + ": its format version (" + std::to_string(version) +
        ") is newer than this build supports (" + std::to_string(kCurrentVersion) +
        "). It was saved by a newer version of the engine, so it was not loaded.";
    Log::Error("Scene: " + msg);
    SceneDetail::g_LastLoadWarning = msg;
}

bool PrepareForRead(json& root, const std::string& what) {
    // Not an object (the loaders reject that themselves with their own message): nothing to migrate.
    if (!root.is_object()) return true;
    if (Migrate(root) != Result::TooNew) return true;
    ReportTooNew(VersionOf(root), what);
    return false;
}

UpgradeReport UpgradeProject(const std::string& projectRoot, bool dryRun) {
    UpgradeReport report;
    std::error_code ec;
    const fs::path root = fs::u8path(projectRoot);
    if (!fs::is_directory(root, ec)) {
        Log::Error("Upgrade: '" + projectRoot + "' is not a folder.");
        report.Failed = 1;
        return report;
    }

    struct Item { fs::path Path; bool Scene; };
    std::vector<Item> items;
    for (fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end;
         !ec && it != end; it.increment(ec)) {
        if (it->is_directory(ec)) {
            if (Lower(it->path().filename().string()) == "library") it.disable_recursion_pending(); // the caches
            continue;
        }
        const std::string name = Lower(it->path().filename().string());
        if (EndsWith(name, ".prefab")) { items.push_back({it->path(), false}); continue; }
        if (!EndsWith(name, ".json") || EndsWith(name, ".recovery.json") || EndsWith(name, ".backup.json")) continue;
        // A scene is a .json directly in or below the project's Scenes folder.
        const fs::path rel = it->path().lexically_relative(root);
        if (!rel.empty() && Lower(rel.begin()->string()) == "scenes") items.push_back({it->path(), true});
    }

    for (const Item& item : items) {
        ++report.Scanned;
        const std::string shown = item.Path.u8string();
        json doc;
        std::string why;
        if (!ReadJsonFile(item.Path, doc, why)) {
            Log::Error("Upgrade: skipped '" + shown + "': " + why + ".");
            ++report.Failed;
            continue;
        }
        std::vector<std::string> steps;
        switch (Migrate(doc, &steps)) {
            case Result::Current:
                ++report.AlreadyCurrent;
                continue;
            case Result::TooNew:
                Log::Error("Upgrade: '" + shown + "' is format v" + std::to_string(VersionOf(doc)) +
                           ", newer than this build (v" + std::to_string(kCurrentVersion) + "); left alone.");
                ++report.TooNew;
                continue;
            case Result::Upgraded: break;
        }
        if (!dryRun) {
            if (item.Scene) {
                // One backup of a scene before it is rewritten, as Load's own migration makes (.json.bak is gitignored).
                std::error_code copyEc;
                fs::copy_file(item.Path, fs::u8path(shown + ".bak"), fs::copy_options::overwrite_existing, copyEc);
            }
            if (!AtomicFile::WriteJson(item.Path, doc)) {
                Log::Error("Upgrade: couldn't write '" + shown + "'.");
                ++report.Failed;
                continue;
            }
        }
        ++report.Upgraded;
        Log::Info(std::string(dryRun ? "Upgrade: would upgrade '" : "Upgrade: upgraded '") + shown + "' to v" +
                  std::to_string(kCurrentVersion) + ".");
    }
    return report;
}

} // namespace SceneMigration
