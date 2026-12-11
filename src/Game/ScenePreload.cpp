#include "ScenePreload.h"

#include "AssetDatabase.h"
#include "Core/Paths.h"
#include "Jobs.h"
#include "Log.h"
#include "PlayerBody.h"
#include "Weapons/WeaponAssets.h"

#include <json.hpp>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>

using json = nlohmann::json;
namespace fs = std::filesystem;

namespace {

double MsSince(std::chrono::steady_clock::time_point t) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count();
}

std::string LowerExt(const std::string& path) {
    std::string ext = fs::u8path(path).extension().u8string();
    for (char& c : ext) c = (char)std::tolower((unsigned char)c);
    return ext;
}

bool IsModelExt(const std::string& ext) {
    return ext == ".fbx" || ext == ".gltf" || ext == ".glb" || ext == ".obj" || ext == ".dae";
}

bool EndsWithNoCase(const std::string& s, const char* suffix) {
    const size_t n = std::char_traits<char>::length(suffix);
    if (s.size() < n) return false;
    for (size_t i = 0; i < n; ++i)
        if (std::tolower((unsigned char)s[s.size() - n + i]) != suffix[i]) return false;
    return true;
}

bool IsImageExt(const std::string& ext) {
    return ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".tga" || ext == ".bmp" || ext == ".tif" || ext == ".tiff";
}

// The keys a scene's own (embedded) material writes its texture maps under (SceneMaterialJson.cpp): the loader reads each
// with LoadIfPresent, a plain LoadTexture.
bool IsTextureKey(const std::string& key) {
    static const char* const kKeys[] = {"albedoMap",  "normalMap",       "metallicRoughnessMap", "metallicMap",
                                        "roughnessMap", "aoMap",         "emissiveMap",          "heightMap",
                                        "detailAlbedoMap", "detailNormalMap", "grungeMap"};
    for (const char* k : kKeys)
        if (key == k) return true;
    return false;
}

std::string ResolvePlain(const std::string& value) {
    if (value.empty() || value.find("://") != std::string::npos) return {};
    std::string path = value.substr(0, value.find('#'));
    if (fs::u8path(path).is_relative()) path = fs::u8path(ProjectPaths::Resolve(path)).lexically_normal().u8string();
    return path;
}

// A stored reference as the scene loader reads it: project-relative -> absolute, a GUID sibling
// ("<key>Guid") winning when it resolves; no "#clip" suffix, nothing synthetic ("primitive://").
std::string ResolveRef(const json& obj, const std::string& key, const std::string& value) {
    std::string path = ResolvePlain(value);
    if (path.empty()) return path;
    const auto guid = obj.find(key + "Guid");
    if (guid != obj.end() && guid->is_string())
        path = AssetDatabase::Resolve(AssetGuid::FromString(guid->get<std::string>()), path);
    return path;
}

// A texture reference: a plain path, or the {"path", "pathGuid"} object newer files write.
std::string ResolveTextureRef(const json& v) {
    if (v.is_string()) return ResolvePlain(v.get<std::string>());
    if (!v.is_object()) return {};
    const auto p = v.find("path");
    if (p == v.end() || !p->is_string()) return {};
    return ResolveRef(v, "path", p->get<std::string>());
}

bool ReadJsonFile(const std::string& path, json& out) {
    std::ifstream f(fs::u8path(path), std::ios::binary);
    if (!f.is_open()) return false;
    out = json::parse(f, nullptr, /*allow_exceptions=*/false);
    return !out.is_discarded();
}

// A string member (or array element) that names a file to load. `owner` holds its "<key>Guid" sibling, if any.
void AddStringRef(const json& owner, const std::string& key, const std::string& value, ScenePreload::Refs& out) {
    if (EndsWithNoCase(value, ".weapon.json")) {
        if (const std::string path = ResolvePlain(value); !path.empty()) out.Weapons.insert(path);
        return;
    }
    const std::string ext = LowerExt(value.substr(0, value.find('#')));
    if (!IsModelExt(ext) && ext != ".mat" && ext != ".prefab") return;
    const std::string path = ResolveRef(owner, key, value);
    if (path.empty()) return;
    if (IsModelExt(ext)) out.Models.insert(path);
    else if (ext == ".mat") out.Materials.insert(path);
    else out.Prefabs.insert(path);
}

void CollectNode(const json& node, ScenePreload::Refs& out, bool sceneRoot) {
    static const json kNoOwner = json::object();
    if (node.is_array()) {
        for (const json& v : node) {
            if (v.is_string()) AddStringRef(kNoOwner, {}, v.get_ref<const std::string&>(), out); // a plain-path reference
            else CollectNode(v, out, false);
        }
        return;
    }
    if (!node.is_object()) return;
    for (auto it = node.begin(); it != node.end(); ++it) {
        if (sceneRoot && (it.key() == "libraryModels" || it.key() == "libraryTextures")) continue;
        if (IsTextureKey(it.key()) && (it->is_string() || it->is_object())) {
            const std::string path = ResolveTextureRef(*it);
            if (!path.empty() && IsImageExt(LowerExt(path))) out.Textures.insert(path);
            continue;
        }
        if (it->is_string()) AddStringRef(node, it.key(), it->get_ref<const std::string&>(), out);
        else if (it->is_structured()) CollectNode(*it, out, false);
    }
}

} // namespace

void ScenePreload::CollectRefs(const json& scene, Refs& out, bool sceneRoot) { CollectNode(scene, out, sceneRoot); }

// The Reading stage, on a background thread: the file, the parse, and the asset paths it names (resolving a GUID waits
// for the project scan, so that wait is this thread's).
ScenePreload::ReadResult ScenePreload::ReadAndCollect(const std::string& path, const Options& options) {
    const auto t0 = std::chrono::steady_clock::now();
    ReadResult out;
    // The parse overlaps the project scan (resolving a GUID below waits for it), not the other way round.
    out.Parsed = SceneSerializer::ReadSceneFile(path);
    AssetDatabase::WaitForScan();
    if (out.Parsed) {
        Refs refs;
        CollectRefs(out.Parsed->Root, refs, /*sceneRoot=*/true);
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
        if (options.PlayAssets) {
            // What Play loads at its start (the player's body) and on a pickup (the gun and what it fires and flashes).
            refs.Models.insert(ProjectPaths::Resolve(PlayerBody::kBody));
            WeaponAssets::List weapons;
            for (const std::string& file : refs.Weapons) WeaponAssets::Collect(file, weapons);
            refs.Models.insert(weapons.Models.begin(), weapons.Models.end());
            refs.Materials.insert(weapons.Materials.begin(), weapons.Materials.end());
            std::error_code ec;
            for (const std::string& p : weapons.DataTextures)
                if (!refs.Textures.count(p) && fs::exists(fs::u8path(p), ec)) out.Textures.push_back({p, AssetLibrary::TextureUse::Data});
        }
        std::error_code ec;
        const auto keep = [&](const std::set<std::string>& from, std::vector<std::string>& to) {
            for (const std::string& p : from)
                if (fs::exists(fs::u8path(p), ec)) to.push_back(p);
        };
        keep(refs.Models, out.Models);
        keep(refs.Materials, out.Materials);
        for (const std::string& p : refs.Textures)
            if (fs::exists(fs::u8path(p), ec)) out.Textures.push_back({p, AssetLibrary::TextureUse::Color});
    }
    out.Ms = MsSince(t0);
    return out;
}

void ScenePreload::Begin(const std::string& path, const Options& options) {
    Reset();
    m_Path = path;
    m_Started = std::chrono::steady_clock::now();
    m_Stage = Stage::Reading;
    m_Read = Jobs::Background([path, options] { return ReadAndCollect(path, options); });
}

void ScenePreload::Recount() {
    size_t ready = 0;
    for (const auto& t : m_Tickets) ready += AssetLibrary::IsReady(t) ? 1u : 0u;
    m_Ready = ready;
    m_Total = m_Tickets.size() + (m_Models.size() - m_NextModel) + (m_Materials.size() - m_NextMaterial) +
              (m_Textures.size() - m_NextTexture);
    if (m_Total > 0) m_Progress = std::max(m_Progress, (float)((double)ready / (double)m_Total));
}

// A slice of the requests: models (a model's remapped materials join the material queue), then materials, then textures.
void ScenePreload::Request(AssetLibrary& assets, double budgetMs) {
    const auto t0 = std::chrono::steady_clock::now();
    std::error_code ec;
    const auto spent = [&] { return MsSince(t0) >= budgetMs; };
    // A model slot the scene leaves empty takes the model's material remap (its .meta's "materialRemap", read by
    // ApplyMaterialRemap during the load). Those .mat files are in no scene or prefab field, so they used to load
    // synchronously inside the open: ~3.4 s of the Forest's (22k placed models). The remap read here is cached for the load.
    while (m_NextModel < m_Models.size() && !spent()) {
        const std::string& m = m_Models[m_NextModel++];
        for (const auto& [name, mat] : assets.MaterialRemap(m)) {
            if (mat.empty()) continue;
            std::string resolved = ProjectPaths::Resolve(mat);
            if (m_MaterialSet.insert(resolved).second && fs::exists(fs::u8path(resolved), ec)) m_Materials.push_back(std::move(resolved));
        }
        m_Tickets.push_back(assets.RequestModelAsync(m));
    }
    while (m_NextModel >= m_Models.size() && m_NextMaterial < m_Materials.size() && !spent())
        m_Tickets.push_back(assets.RequestMaterialAsync(m_Materials[m_NextMaterial++]));
    while (m_NextModel >= m_Models.size() && m_NextMaterial >= m_Materials.size() && m_NextTexture < m_Textures.size() && !spent()) {
        const TextureRef& t = m_Textures[m_NextTexture++];
        m_Tickets.push_back(assets.RequestTextureAsync(t.Path, t.Use));
    }
}

bool ScenePreload::Poll(AssetLibrary& assets, double requestBudgetMs) {
    if (m_Stage == Stage::Idle) return false;
    if (m_Stage == Stage::Ready) return true;
    const auto t0 = std::chrono::steady_clock::now();
    struct Account {
        ScenePreload& P;
        std::chrono::steady_clock::time_point T0;
        ~Account() {
            const double ms = MsSince(T0);
            P.m_Timings.LongestPollMs = std::max(P.m_Timings.LongestPollMs, ms);
            P.m_Timings.PollMs += ms;
        }
    } account{*this, t0};

    if (m_Stage == Stage::Reading) {
        if (m_Read.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return false;
        ReadResult r = m_Read.get();
        m_Timings.ReadMs = r.Ms;
        m_Timings.ReadSeenAtMs = MsSince(m_Started);
        m_Parsed = std::move(r.Parsed);
        m_Models = std::move(r.Models);
        m_Materials = std::move(r.Materials);
        m_Textures = std::move(r.Textures);
        for (const std::string& m : m_Materials) m_MaterialSet.insert(m);
        m_Tickets.reserve(m_Models.size() + m_Materials.size() + m_Textures.size());
        m_Stage = Stage::Requesting;
        Recount();
        return false; // the requests start next call: this frame has had its share (the parse result's hand-over)
    }
    if (m_Stage == Stage::Requesting) {
        Request(assets, requestBudgetMs);
        if (m_NextModel >= m_Models.size() && m_NextMaterial >= m_Materials.size() && m_NextTexture >= m_Textures.size()) {
            m_RequestsDone = std::chrono::steady_clock::now();
            m_Timings.RequestsDoneAtMs = MsSince(m_Started);
            m_Stage = Stage::Loading;
        }
    }
    Recount();
    if (m_Stage == Stage::Loading) {
        // A load that never reports back must not leave the scene unopened forever.
        constexpr auto kGiveUp = std::chrono::minutes(10);
        const bool timedOut = std::chrono::steady_clock::now() - m_Started > kGiveUp;
        if (m_Ready < m_Tickets.size() && !timedOut) return false;
        if (timedOut) Log::Warn("Opening '" + m_Path + "': some assets were still loading after 10 minutes; opening anyway.");
        m_Timings.LoadMs = MsSince(m_RequestsDone);
        m_Progress = 1.0f;
        m_Stage = Stage::Ready;
        return true;
    }
    return false;
}

std::string ScenePreload::Summary() const {
    char buf[256];
    std::snprintf(buf, sizeof(buf),
                  "Scene preload: %zu assets (read %.0f ms in the background, seen at %.0f ms; requests done at %.0f ms, "
                  "%.1f ms of main-thread Poll, longest call %.1f ms; %.0f ms from the last request to the last asset)",
                  m_Tickets.size(), m_Timings.ReadMs, m_Timings.ReadSeenAtMs, m_Timings.RequestsDoneAtMs, m_Timings.PollMs,
                  m_Timings.LongestPollMs, m_Timings.LoadMs);
    return buf;
}

void ScenePreload::Reset() {
    m_Stage = Stage::Idle;
    m_Path.clear();
    m_Read = {};
    m_Models.clear();
    m_Materials.clear();
    m_Textures.clear();
    m_NextModel = m_NextMaterial = m_NextTexture = 0;
    m_MaterialSet.clear();
    m_Tickets.clear();
    m_Ready = m_Total = 0;
    m_Progress = 0.0f;
    m_Timings = {};
    m_Parsed.reset();
}
