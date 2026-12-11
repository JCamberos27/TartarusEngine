#pragma once
// Opening a scene in two steps, for the editor and the player alike. Loading it straight away imported
// every model it places on the main thread, one after another, inside a single frame: with the Drive
// assets that froze the editor for ~19 s on AnimTestbed and minutes on Forest. Instead the scene file (and
// the prefabs it places, a few levels deep) is read for the models and materials it uses, those load on
// the asset workers (AssetLibrary::Request*Async) while the caller keeps drawing a progress line, and the
// scene itself loads once they're in, from warm caches.
#include "AssetLibrary.h"
#include "SceneFileJson.h"

#include <chrono>
#include <cstddef>
#include <memory>
#include <string>
#include <vector>

class ScenePreload {
public:
    // Reads `path`, collects the models and materials it (and its prefabs) place and asks `assets` to load
    // them on its workers. Replaces any open preload.
    void Begin(AssetLibrary& assets, const std::string& path);

    bool Active() const { return m_Active; }
    const std::string& Path() const { return m_Path; }

    // How many of the requested assets are in (updated by Poll). `Total` is 0 when the scene needs none.
    size_t Ready() const { return m_Ready; }
    size_t Total() const { return m_Tickets.size(); }

    // True once every asset is in, or after a ten-minute give-up (logged), when the scene should open
    // now. False while still loading. Cheap enough to call every frame.
    bool Poll();

    // The scene file as parsed here, for SceneSerializer::Load so it isn't parsed again in the open frame.
    // Null when the file could not be read. One-shot: hands over ownership.
    std::shared_ptr<SceneSerializer::ParsedSceneFile> TakeParsed() { return std::move(m_Parsed); }

    // Drops the preload (a finished or abandoned open).
    void Reset();

private:
    bool m_Active = false;
    std::string m_Path;
    std::vector<AssetLibrary::AsyncHandle> m_Tickets;
    std::chrono::steady_clock::time_point m_Started;
    size_t m_Ready = 0;
    std::shared_ptr<SceneSerializer::ParsedSceneFile> m_Parsed;
};
