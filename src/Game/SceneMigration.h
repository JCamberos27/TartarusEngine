// Versioned scene / prefab files: the format version, the migration chain that upgrades an older file to it,
// and the project-wide re-save (--upgrade-assets, File > Upgrade Scenes && Prefabs).
//
// Every scene, prefab and clipboard fragment the engine writes carries an integer "formatVersion" at its root
// (BuildSceneJson). A file with no such key predates it and is version 0. Loading runs the file's JSON through
// Migrate() before anything reads it: each step upgrades one version to the next, in order, so a file of any age
// reaches the current shape. A file that is already current is not touched (one key lookup), and a file NEWER
// than this build is refused with a logged error rather than loaded half-understood.
#pragma once

#include <json.hpp>

#include <string>
#include <vector>

namespace SceneMigration {

// The version this build writes. Bump it together with a new entry at the end of kSteps (SceneMigration.cpp).
constexpr int kCurrentVersion = 4;

// The file's version: its "formatVersion" integer, or 0 when the key is missing (or not an integer).
int VersionOf(const nlohmann::json& root);

enum class Result {
    Current,  // already the current version: nothing was touched
    Upgraded, // older: migrated in place to the current version
    TooNew,   // written by a newer build: left as it is, and must not be loaded
};

// Upgrades `root` (a scene, prefab or fragment object) to kCurrentVersion in place, running each step from its
// version up. `log` (optional) gets one line per step run. Steps never throw on malformed data: they leave a
// field they do not understand as it is, and the loaders report it as before.
Result Migrate(nlohmann::json& root, std::vector<std::string>* log = nullptr);

// Logs the refusal of a file of `version` > kCurrentVersion (named `what`) and stashes the editor's dialog text.
void ReportTooNew(int version, const std::string& what);

// Migrate() for a loader about to read `root`: false (and a logged error naming `what`) when the file is newer
// than this build; true otherwise, upgraded or not. Also stashes the editor's "newer format" dialog text.
bool PrepareForRead(nlohmann::json& root, const std::string& what);

// What a project-wide upgrade did.
struct UpgradeReport {
    int Scanned = 0;        // scene and prefab files looked at
    int Upgraded = 0;       // older than current: re-saved (or, with dryRun, would be)
    int AlreadyCurrent = 0; // left alone
    int TooNew = 0;         // written by a newer build: left alone
    int Failed = 0;         // unreadable, not JSON, or the write failed
};

// Re-saves every scene (<projectRoot>/Scenes/**.json, never the editor's .recovery / .backup copies) and every
// .prefab under `projectRoot` (skipping its Library/ cache) in the current version. Files already current are not
// rewritten. `dryRun` counts without writing.
UpgradeReport UpgradeProject(const std::string& projectRoot, bool dryRun = false);

} // namespace SceneMigration
