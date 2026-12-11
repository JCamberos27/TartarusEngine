#include "AssetIntake.h"

#include "AssetDatabase.h"
#include "AssetImport.h"
#include "AssetLibrary.h"
#include "AtomicFile.h"
#include "Core/Paths.h"
#include "Log.h"
#include "MaterialAsset.h"
#include "Model.h"
#include "Texture.h"
#include "World.h"

#include <algorithm>
#include <cctype>
#include <filesystem>

namespace fs = std::filesystem;

namespace AssetIntake {

std::string CopyIntoProject(const std::string& sourcePath, const std::string& subfolder, const std::string& libraryRoot) {
    std::error_code ec;
    fs::path abs = fs::absolute(sourcePath, ec);
    if (ec) return sourcePath;

    // Already under the project root (re-importing something the library already owns, or
    // dragging a file from inside project/ itself) — reference it in place. Re-organizing an
    // existing asset must never silently duplicate its file.
    const std::string root = fs::path(ProjectPaths::Root()).lexically_normal().generic_string();
    const std::string absStr = abs.lexically_normal().generic_string();
    if (absStr == root || absStr.rfind(root + "/", 0) == 0) return sourcePath;

    const std::string destDir = AssetImport::ProjectImportDirectory(ProjectPaths::Root(), sourcePath,
                                                                   libraryRoot, subfolder);
    fs::create_directories(destDir, ec);
    if (ec) {
        Log::Error("Couldn't create '" + destDir + "' (" + ec.message() + ") - importing '" +
                   sourcePath + "' from its original location instead.");
        return sourcePath;
    }

    // Name collision — append " (2)", " (3)"... rather than overwrite a different file that
    // happens to share a name, matching the naming convention CreateFolder/Duplicate already use
    // elsewhere in the Asset Browser.
    const std::string stem = abs.stem().string();
    const std::string ext = abs.extension().string();

    // #124 — a model that needs companion files (glTF .bin / images, OBJ .mtl, external
    // textures) gets its own folder, assets/models/<name>/, with those files copied alongside in
    // their original relative layout. Copying the model file alone left glTF unimportable and
    // OBJ / FBX untextured.
    std::vector<std::pair<std::string, std::string>> deps;
    // Callers pass "Models"; the old lower-case compare never matched, so a model's .bin / .mtl /
    // textures were left behind.
    if (subfolder == "Models" || subfolder == "models") deps = Model::SourceDependencies(abs.string());
    if (!deps.empty()) {
        // The same file imported before: reuse that copy rather than add "<name> (2)".
        for (int n = 1; n < 100; ++n) {
            const fs::path prior = fs::path(destDir) / (n == 1 ? stem : stem + " (" + std::to_string(n) + ")") / abs.filename();
            if (!fs::exists(prior, ec)) break;
            if (AssetImport::SameContents(abs.string(), prior.string())) {
                Log::Info("'" + abs.filename().string() + "' is already in the project as '" +
                          ProjectPaths::Relativize(prior.string()) + "' - using that copy.");
                return prior.generic_string();
            }
        }
        fs::path folder = fs::path(destDir) / stem;
        for (int n = 2; fs::exists(folder, ec); ++n) folder = fs::path(destDir) / (stem + " (" + std::to_string(n) + ")");
        fs::create_directories(folder, ec);
        const fs::path dest = folder / abs.filename();
        AtomicFile::NoteSelfWrite(dest); // imported below; the watcher mustn't reimport it
        AtomicFile::NotifyWillChange(dest);
        if (!ec) fs::copy_file(abs, dest, ec);
        if (ec) {
            Log::Error("Couldn't copy '" + sourcePath + "' into the project (" + ec.message() +
                       ") - importing from its original location instead.");
            return sourcePath;
        }
        int copied = 0;
        for (const auto& [src, rel] : deps) {
            const fs::path to = (folder / fs::path(rel)).lexically_normal();
            std::error_code dec;
            fs::create_directories(to.parent_path(), dec);
            if (!dec && !fs::exists(to, dec)) {AtomicFile::NotifyWillChange(to);fs::copy_file(src, to, dec);}
            if (dec) Log::Warn("Import: couldn't copy '" + src + "' (" + dec.message() + ").");
            else ++copied;
        }
        Log::Info("Copied '" + abs.filename().string() + "' and " + std::to_string(copied) +
                  " companion file(s) into '" + folder.generic_string() + "'.");
        return dest.generic_string();
    }

    fs::path dest = fs::path(destDir) / abs.filename();
    for (int n = 2; fs::exists(dest, ec); ++n) {
        if (AssetImport::SameContents(abs.string(), dest.string())) { // imported before, unchanged
            Log::Info("'" + abs.filename().string() + "' is already in the project as '" +
                      ProjectPaths::Relativize(dest.string()) + "' - using that copy.");
            return dest.generic_string();
        }
        dest = fs::path(destDir) / (stem + " (" + std::to_string(n) + ")" + ext);
    }

    AtomicFile::NoteSelfWrite(dest);
    AtomicFile::NotifyWillChange(dest);
    fs::copy_file(abs, dest, ec);
    if (ec) {
        Log::Error("Couldn't copy '" + sourcePath + "' into the project (" + ec.message() +
                   ") - importing from its original location instead.");
        return sourcePath;
    }
    return dest.generic_string();
}

int ExtractMaterials(World& world, AssetLibrary& assets, const std::string& modelKey,
                     const std::function<void()>& beforeEdit) {
    const auto ex = assets.ExtractModelMaterials(modelKey, false);
    const std::string file = std::filesystem::path(modelKey).filename().string();
    if (ex.Created + ex.Reused == 0) {
        Log::Warn("'" + file + "' has no materials to extract.");
        return 0;
    }
    // Placed objects using this model with at least one slot the new materials would fill.
    const std::string key = AssetDatabase::PathKey(modelKey);
    std::vector<entt::entity> targets;
    for (auto [e, rc] : world.Registry.view<RenderableComponent>().each()) {
        const Model* rm = world.ModelOf(rc);
        if (!rm || AssetDatabase::PathKey(rm->Path()) != key) continue;
        MaterialSlots probe = world.MaterialsOf(rc);
        if (assets.ApplyMaterialRemap(*rm, probe) > 0) targets.push_back(e);
    }
    if (!targets.empty()) {
        if (beforeEdit) beforeEdit();
        for (entt::entity e : targets) {
            auto& rc = world.Registry.get<RenderableComponent>(e);
            MaterialSlots slots = world.MaterialsOf(rc);
            assets.ApplyMaterialRemap(*world.ModelOf(rc), slots);
            world.SetMaterials(rc, std::move(slots));
        }
    }
    Log::Info("Extracted materials for '" + file + "': " + std::to_string(ex.Created) + " created, " +
              std::to_string(ex.Reused) + " already there, in '" + ProjectPaths::Relativize(ex.Folder) + "'" +
              (targets.empty() ? "." : "; now used by " + std::to_string(targets.size()) + " object(s) in the scene."));
    return (int)targets.size();
}

std::string ImportFile(AssetLibrary& assets, const std::string& path, const std::string& targetFolder,
                       const std::string& libraryRoot) {
    std::string ext = std::filesystem::path(path).extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return (char)std::tolower(c); });
    std::string name = std::filesystem::path(path).stem().string();

    Log::Info("Importing '" + path + "'...");

    if (ext == ".fbx" || ext == ".obj" || ext == ".gltf" || ext == ".glb") {
        // Phase 5 item 11 — copied into project/assets/models/ first (unless already inside the
        // project), rather than left referencing wherever the source file happened to sit.
        std::string projectPath = CopyIntoProject(path, "Models", libraryRoot);
        // Imports into the library only - it shows up in the Asset Browser, nothing more.
        // Deliberately NOT placed into the scene: that used to happen automatically here, but
        // it meant every dropped/imported model needed an undo (or a manual delete) if you only
        // wanted it available to drag in later. Explicit placement is now always the Asset
        // Browser -> Viewport drag (DrawViewportDropTarget's live ghost preview).
        const auto model = assets.LoadModel(projectPath);
        if (!model || model->MeshCount() == 0) {
            Log::Error("Failed to import model '" + path + "' - see the lines above.");
            return {};
        }
        assets.SetAssetFolder(projectPath, targetFolder);
        // Editable materials straight away: one .mat per textured material, in the asset's
        // Materials/ folder, used by every instance placed from now on. Only for files that
        // landed in the project (never writes next to a file outside it).
        if (!std::filesystem::path(ProjectPaths::Relativize(projectPath)).is_absolute()) {
            const auto ex = assets.ExtractModelMaterials(projectPath, true);
            if (ex.Created > 0)
                Log::Info("Created " + std::to_string(ex.Created) + " material(s) for '" + name + "' in '" +
                          ProjectPaths::Relativize(ex.Folder) + "'.");
        }
        Log::Info("Imported model '" + name + "'.");
        return "model";
    } else if (ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".tga" || ext == ".bmp") {
        std::string projectPath = CopyIntoProject(path, "Textures", libraryRoot);
        // A normal / data map (by its name: "_Normal", "_Roughness", "_AO", ...) is saved as one
        // in its .meta on import, so it's right in the Inspector and every later load, not only
        // once a material happens to use it. An existing importer block (the file came with its
        // .meta) is left alone.
        if (AssetLibrary::GuessTextureUse(projectPath) != AssetLibrary::TextureUse::Color &&
            AssetDatabase::ReadMetaFields(projectPath).find("\"importer\"") == std::string::npos) {
            AssetDatabase::EnsureGuid(projectPath);
            assets.SetTextureSettings(projectPath, AssetLibrary::DefaultTextureSettings(projectPath));
        }
        auto tex = assets.LoadTexture(projectPath);
        if (tex) {
            assets.SetAssetFolder(projectPath, targetFolder);
            Log::Info("Imported texture '" + name + "'.");
            return "texture";
        }
        Log::Error("Failed to load texture '" + path + "'.");
    } else if (ext == ".tif" || ext == ".tiff") {
        Log::Warn("Skipped '" + path + "' - TIFF isn't supported directly. Convert it to PNG first and drop that instead.");
    } else {
        Log::Warn("Don't know how to import '" + path + "' (unrecognized extension \"" + ext + "\").");
    }
    return {};
}

std::vector<DropItem> ExpandDroppedPaths(AssetLibrary& assets, const std::vector<std::string>& paths,
                                         const std::string& currentFolder, const std::string& libraryRoot) {
    // Expanding a dropped folder's structure and resolving every file's target virtual folder
    // is pure filesystem traversal (no GL calls) - cheap and safe to do synchronously, right
    // here. Only the actual per-file import (which DOES touch GL, via Texture/Model loading)
    // gets deferred to the caller's import queue.
    std::vector<DropItem> out;
    auto queueFile = [&](const std::string& filePath, const std::string& targetFolder) {
        out.push_back({filePath, targetFolder});
    };

    for (const std::string& path : paths) {
        std::error_code isDirErr;
        if (!std::filesystem::is_directory(path, isDirErr) || isDirErr) {
            queueFile(path, currentFolder);
            continue;
        }

        // A dropped folder mirrors its own structure into the Asset Browser rather than
        // dumping every file it contains flat into whichever folder is currently open - e.g.
        // dropping "BuildingKit" (containing Meshes/ and Textures/Walls/) creates matching
        // "BuildingKit", "BuildingKit/Meshes", "BuildingKit/Textures/Walls" virtual folders
        // under the current one, and files land in the folder that mirrors where they sat on
        // disk. GLFW hands directory drops through the exact same path list as files - nothing
        // upstream of this treats them differently, so without this branch a dropped folder
        // just fell through to the "unrecognized extension" case below (a folder path has no
        // extension) and silently did nothing.
        // A folder from outside the project is copied in whole first, keeping its layout, the
        // way Unity imports a folder. Asset packs keep textures in a sibling of the model's
        // folder (Models/ + Textures/); copying file by file scattered them into
        // assets/models/<name>/ and assets/textures/, copied every texture twice, and lost the
        // companion files (.bin, .mtl) the import queue doesn't load itself.
        std::filesystem::path root(path);
        std::error_code rootErr;
        const std::string projectRoot = std::filesystem::path(ProjectPaths::Root()).lexically_normal().generic_string();
        const std::string rootAbs = std::filesystem::absolute(root, rootErr).lexically_normal().generic_string();
        auto lower = [](std::string v) { for (char& c : v) c = (char)std::tolower((unsigned char)c); return v; };
        if (lower(rootAbs).rfind(lower(projectRoot) + "/", 0) != 0) {
            const std::string destination = AssetImport::ProjectImportDirectory(ProjectPaths::Root(), path,
                                                                                 libraryRoot);
            const AssetImport::FolderCopy copy = AssetImport::CopyFolderInto(path, destination);
            if (copy.Folder.empty()) {
                Log::Error("Couldn't copy the folder '" + path + "' into the project (" + copy.Error + ").");
                continue;
            }
            Log::Info("Copied '" + root.filename().string() + "' into '" + ProjectPaths::Relativize(copy.Folder) + "': " +
                      std::to_string(copy.Files.size()) + " file(s)" +
                      (copy.Skipped ? ", " + std::to_string(copy.Skipped) + " source/archive file(s) (.blend, .spp, .zip, ...) left behind" : "") + ".");
            if (!copy.Error.empty()) Log::Warn("Some files in '" + path + "' couldn't be copied: " + copy.Error);
            root = copy.Folder;
        }
        std::string rootFolder = currentFolder.empty()
            ? root.filename().string()
            : currentFolder + "/" + root.filename().string();
        assets.CreateFolder(rootFolder);

        std::error_code walkErr;
        // increment(ec), not a range-for: the range-for's operator++ throws on an unreadable entry.
        for (auto it = std::filesystem::recursive_directory_iterator(
                 root, std::filesystem::directory_options::skip_permission_denied, walkErr);
             !walkErr && it != std::filesystem::recursive_directory_iterator(); it.increment(walkErr)) {
            const std::filesystem::directory_entry& entry = *it;
            std::error_code relErr;
            std::filesystem::path rel = std::filesystem::relative(entry.path(), root, relErr);
            if (relErr) continue;

            // Virtual folder path mirroring this entry's position under rootFolder - '/'
            // regardless of the OS path separator, since that's what the Asset Browser expects.
            std::string relFolder;
            for (const auto& part : rel.parent_path()) {
                if (!relFolder.empty()) relFolder += "/";
                relFolder += part.string();
            }
            std::string virtualFolder = relFolder.empty() ? rootFolder : rootFolder + "/" + relFolder;

            std::error_code typeErr;
            if (entry.is_directory(typeErr)) {
                assets.CreateFolder(virtualFolder + "/" + entry.path().filename().string());
            } else if (entry.is_regular_file(typeErr) && !AssetImport::ImportKind(entry.path().string()).empty()) {
                // Only files the importer loads. The rest (.bin, .mtl, .meta, readmes, a pack's
                // manifest .json - which ImportFile would try to open as a scene) are
                // companion data that sits beside them.
                assets.CreateFolder(virtualFolder);
                queueFile(entry.path().string(), virtualFolder);
            }
        }
        if (walkErr) Log::Warn("Folder scan of '" + path + "' reported: " + walkErr.message());
    }

    return out;
}

} // namespace AssetIntake
