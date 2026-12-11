#pragma once
// Bringing outside files into the project: copying them in, importing a model or texture into the library,
// expanding a dropped folder into its mirrored Asset Browser folders, extracting a model's materials. The
// editor's drop target and import queue call these; nothing here touches editor state, so the player (or a
// tool) can import the same way. Importing loads GL resources, so call from the main thread.
#include <functional>
#include <string>
#include <vector>

class AssetLibrary;
class World;

namespace AssetIntake {

// Imports one file (never a directory) into the project: a file already under the project root is
// referenced in place, anything else is copied into the import directory for `subfolder` (a model that
// needs companion files gets its own folder with them alongside). Returns the path to import from: the
// copy, or the source itself when it can't be copied. `libraryRoot` is the user's external asset library
// (EditorSettings::AssetLibraryPath): imports from there go to the Git-ignored External directory.
std::string CopyIntoProject(const std::string& sourcePath, const std::string& subfolder, const std::string& libraryRoot);

// Imports one model or texture file (never a directory) into `assets` under the virtual Asset Browser folder
// `targetFolder`: copies it into the project first, loads it, and for a model writes its editable materials.
// Returns "model" or "texture" on success, "" when it failed or the file kind isn't one this imports (a scene
// or prefab is the caller's to open or place). Logs what it did.
std::string ImportFile(AssetLibrary& assets, const std::string& path, const std::string& targetFolder,
                       const std::string& libraryRoot);

// Extract Materials for one model: every material, textured or not, then the new .mat files go into the
// empty slots of each placed object that uses this model, so the result shows immediately. `beforeEdit`
// runs once before the first object is changed (the editor records its undo step there). Returns how many
// objects were changed.
int ExtractMaterials(World& world, AssetLibrary& assets, const std::string& modelKey,
                     const std::function<void()>& beforeEdit = {});

// One file to import and the virtual folder it lands in.
struct DropItem { std::string Path, TargetFolder; };

// Expands dropped paths into the files to import. A file goes to `currentFolder`; a dropped folder is copied
// into the project whole (unless it is already there) and mirrors its own structure under `currentFolder`
// in the Asset Browser, with each importable file in the folder that matches where it sat on disk. Pure
// filesystem work plus AssetLibrary::CreateFolder - the per-file import is left to the caller's queue.
std::vector<DropItem> ExpandDroppedPaths(AssetLibrary& assets, const std::vector<std::string>& paths,
                                         const std::string& currentFolder, const std::string& libraryRoot);

} // namespace AssetIntake
