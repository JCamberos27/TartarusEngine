#pragma once
// Opening a scene in stages, for the editor and the player alike. Loading it straight away imported every model
// it places on the main thread, one after another, inside a single frame: with the Drive assets that froze the editor
// for ~19 s on AnimTestbed and minutes on Forest. Instead:
//
//   1. Reading    the scene file (and the prefabs it places, a few levels deep) is read, parsed and searched for the
//                 models, materials and textures it uses, on the background lane. Nothing on the main thread waits for
//                 the file, the parse or the project's asset scan.
//   2. Requesting the main thread asks the library to load them (AssetLibrary::Request*Async), a couple of milliseconds
//                 of requests a frame, never the whole list at once.
//   3. Loading    the library's workers import and decode; the pump uploads (AssetLibrary::PumpAsync). The caller keeps
//                 drawing a progress bar (Progress()).
//   4. Ready      Poll returns true: the caller instantiates the scene (SceneSerializer::Load with TakeParsed()) from
//                 warm caches.
//
// The caller pumps the library (AssetLibrary::PumpAsync; the frame loop already does) and calls Poll once a frame.
#include "AssetLibrary.h"
#include "SceneFileJson.h"

#include <chrono>
#include <cstddef>
#include <future>
#include <memory>
#include <set>
#include <string>
#include <vector>

class ScenePreload {
public:
    enum class Stage { Idle, Reading, Requesting, Loading, Ready };

    // What a scene (or a prefab) names that has to be loaded, as absolute paths. A set each: sorted, no repeats.
    struct Refs {
        std::set<std::string> Models, Materials, Prefabs, Textures;
        std::set<std::string> Weapons; // .weapon.json files (a pickup's gun)
    };
    // The references in `scene` (a scene or prefab file's root), added to `out`. `sceneRoot`: an older scene file's
    // "libraryModels" / "libraryTextures" lists are skipped - the loader ignores them (P-45). Thread-safe. Textures are
    // the maps a scene's own (embedded) materials name; the ones .mat files name load with their material.
    static void CollectRefs(const nlohmann::json& scene, Refs& out, bool sceneRoot = false);

    struct Options {
        // The player build: also ask for what Play will load the moment it starts (the player's body) and for the
        // guns lying in the scene (their rigs, casings and muzzle effects), so neither loads inside a frame later. Off
        // for the editor: what it loads is listed in the library and written to the scene file.
        bool PlayAssets = false;
    };
    // Starts reading `path` (returns at once) and replaces any open preload.
    void Begin(const std::string& path, const Options& options = {});

    bool Active() const { return m_Stage != Stage::Idle; }
    Stage CurrentStage() const { return m_Stage; }
    const std::string& Path() const { return m_Path; }

    // How many of the requested assets are in (updated by Poll), out of how many are known to be needed; both 0 while
    // the scene is being read. Total grows while requests are made (a model's remapped materials are found then).
    size_t Ready() const { return m_Ready; }
    size_t Total() const { return m_Total; }
    // The fraction of the assets that are ready, 0..1, never going back; 0 while the scene is being read.
    float Progress() const { return m_Progress; }

    // Moves the open along (the Requesting stage works for about `requestBudgetMs` per call). True once every asset is
    // in, or after a ten-minute give-up (logged), when the scene should open now. False while still loading. Cheap
    // enough to call every frame.
    bool Poll(AssetLibrary& assets, double requestBudgetMs = 2.0);

    // The scene file as parsed here, for SceneSerializer::Load so it isn't parsed again in the open frame.
    // Null when the file could not be read. One-shot: hands over ownership.
    std::shared_ptr<SceneSerializer::ParsedSceneFile> TakeParsed() { return std::move(m_Parsed); }

    // Where the open's time went, in ms: the background read (the job's own time, and when Poll saw it finished, from
    // Begin), the main thread's time in Poll (summed over the frames it spread across) and its longest single call, when
    // the last request was made, and the wait for the loads from the last request to the last asset.
    struct Timings {
        double ReadMs = 0.0, ReadSeenAtMs = 0.0, PollMs = 0.0, LongestPollMs = 0.0, RequestsDoneAtMs = 0.0, LoadMs = 0.0;
    };
    const Timings& GetTimings() const { return m_Timings; }
    // One line for the log: the counts and the timings.
    std::string Summary() const;

    // Drops the preload (a finished or abandoned open).
    void Reset();

private:
    struct TextureRef {
        std::string Path;
        AssetLibrary::TextureUse Use = AssetLibrary::TextureUse::Color;
    };
    struct ReadResult {
        std::shared_ptr<SceneSerializer::ParsedSceneFile> Parsed;
        std::vector<std::string> Models, Materials;
        std::vector<TextureRef> Textures;
        double Ms = 0.0;
    };
    static ReadResult ReadAndCollect(const std::string& path, const Options& options);
    void Request(AssetLibrary& assets, double budgetMs);
    void Recount();

    Stage m_Stage = Stage::Idle;
    std::string m_Path;
    std::future<ReadResult> m_Read;
    // Requesting: what is left to ask for (cursors into the lists), and the materials already queued.
    std::vector<std::string> m_Models, m_Materials;
    std::vector<TextureRef> m_Textures;
    size_t m_NextModel = 0, m_NextMaterial = 0, m_NextTexture = 0;
    std::set<std::string> m_MaterialSet;
    std::vector<AssetLibrary::AsyncHandle> m_Tickets;
    std::chrono::steady_clock::time_point m_Started, m_RequestsDone;
    size_t m_Ready = 0, m_Total = 0;
    float m_Progress = 0.0f;
    Timings m_Timings;
    std::shared_ptr<SceneSerializer::ParsedSceneFile> m_Parsed;
};
