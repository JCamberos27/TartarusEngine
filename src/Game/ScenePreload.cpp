#include "ScenePreload.h"

#include "AssetDatabase.h"
#include "Core/Paths.h"
#include "Log.h"

#include <json.hpp>

#include <cctype>
#include <filesystem>
#include <fstream>
#include <set>

using json = nlohmann::json;
namespace fs = std::filesystem;

namespace {

std::string LowerExt(const std::string& path) {
    std::string ext = fs::u8path(path).extension().u8string();
    for (char& c : ext) c = (char)std::tolower((unsigned char)c);
    return ext;
}

bool IsModelExt(const std::string& ext) {
    return ext == ".fbx" || ext == ".gltf" || ext == ".glb" || ext == ".obj" || ext == ".dae";
}

// A stored reference as the scene loader reads it: project-relative -> absolute, a GUID sibling
// ("<key>Guid") winning when it resolves; no "#clip" suffix, nothing synthetic ("primitive://").
std::string ResolveRef(const json& obj, const std::string& key, const std::string& value) {
    if (value.empty() || value.find("://") != std::string::npos) return {};
    std::string path = value.substr(0, value.find('#'));
    if (fs::u8path(path).is_relative()) path = fs::u8path(ProjectPaths::Resolve(path)).lexically_normal().u8string();
    const auto guid = obj.find(key + "Guid");
    if (guid != obj.end() && guid->is_string())
        path = AssetDatabase::Resolve(AssetGuid::FromString(guid->get<std::string>()), path);
    return path;
}

struct PreloadRefs {
    std::set<std::string> Models, Materials, Prefabs;
};

// `sceneRoot`: an older scene file's "libraryModels" / "libraryTextures" lists are skipped - the loader ignores them (P-45).
void CollectRefs(const json& node, PreloadRefs& out, bool sceneRoot = false) {
    if (node.is_array()) {
        for (const json& v : node) CollectRefs(v, out);
        return;
    }
    if (!node.is_object()) return;
    for (auto it = node.begin(); it != node.end(); ++it) {
        if (sceneRoot && (it.key() == "libraryModels" || it.key() == "libraryTextures")) continue;
        if (it->is_string()) {
            const std::string& value = it->get_ref<const std::string&>();
            const std::string ext = LowerExt(value.substr(0, value.find('#')));
            if (!IsModelExt(ext) && ext != ".mat" && ext != ".prefab") continue;
            const std::string path = ResolveRef(node, it.key(), value);
            if (path.empty()) continue;
            if (IsModelExt(ext)) out.Models.insert(path);
            else if (ext == ".mat") out.Materials.insert(path);
            else out.Prefabs.insert(path);
        } else if (it->is_structured()) {
            CollectRefs(*it, out);
        }
    }
}

bool ReadJsonFile(const std::string& path, json& out) {
    std::ifstream f(fs::u8path(path), std::ios::binary);
    if (!f.is_open()) return false;
    out = json::parse(f, nullptr, /*allow_exceptions=*/false);
    return !out.is_discarded();
}

} // namespace

void ScenePreload::Begin(AssetLibrary& assets, const std::string& path) {
    Reset();
    PreloadRefs refs;
    m_Parsed = SceneSerializer::ReadSceneFile(path);
    if (m_Parsed) {
        CollectRefs(m_Parsed->Root, refs, /*sceneRoot=*/true);
        // Prefabs place models too: follow them a few levels (a prefab can nest others).
        std::set<std::string> seen;
        for (int depth = 0; depth < 4 && !refs.Prefabs.empty(); ++depth) {
            std::set<std::string> next;
            next.swap(refs.Prefabs);
            for (const std::string& prefab : next) {
                if (!seen.insert(prefab).second) continue;
                json pj;
                if (ReadJsonFile(prefab, pj)) CollectRefs(pj, refs);
            }
        }
    }
    // A model slot the scene leaves empty takes the model's material remap (its .meta's
    // "materialRemap", read by ApplyMaterialRemap during the load). Those .mat files are in no
    // scene or prefab field, so they used to load synchronously inside the open: ~3.4 s of the
    // Forest's (22k placed models). The remap read here is cached for the load.
    for (const std::string& m : refs.Models)
        for (const auto& [name, mat] : assets.MaterialRemap(m))
            if (!mat.empty()) refs.Materials.insert(ProjectPaths::Resolve(mat));
    m_Path = path;
    m_Started = std::chrono::steady_clock::now();
    std::error_code ec;
    for (const std::string& m : refs.Models)
        if (fs::exists(fs::u8path(m), ec)) m_Tickets.push_back(assets.RequestModelAsync(m));
    for (const std::string& m : refs.Materials)
        if (fs::exists(fs::u8path(m), ec)) m_Tickets.push_back(assets.RequestMaterialAsync(m));
    m_Active = true;
}

bool ScenePreload::Poll() {
    if (!m_Active) return false;
    size_t ready = 0;
    for (const auto& t : m_Tickets) ready += AssetLibrary::IsReady(t) ? 1u : 0u;
    // A load that never reports back must not leave the scene unopened forever.
    constexpr auto kGiveUp = std::chrono::minutes(10);
    const bool timedOut = std::chrono::steady_clock::now() - m_Started > kGiveUp;
    if (ready < m_Tickets.size() && !timedOut) {
        m_Ready = ready;
        return false;
    }
    if (timedOut) Log::Warn("Opening '" + m_Path + "': some assets were still loading after 10 minutes; opening anyway.");
    return true;
}

void ScenePreload::Reset() {
    m_Active = false;
    m_Path.clear();
    m_Tickets.clear();
    m_Ready = 0;
    m_Parsed.reset();
}
