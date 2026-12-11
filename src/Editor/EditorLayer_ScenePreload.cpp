// Opening a scene in stages (the runtime half is Game/ScenePreload: read in the background, request the assets, wait
// for them): the editor adds the bookkeeping around it - the unsaved-changes prompt, play mode, the undo history - and
// the progress bar.
#include "EditorLayer.h"

#include "AssetLibrary.h"
#include "Log.h"
#include "ScenePreload.h"
#include "World.h"

#include <imgui.h>

#include <algorithm>
#include <cstdio>
#include <filesystem>

namespace fs = std::filesystem;

struct EditorLayer::ScenePreloadState {
    ScenePreload Load;
    bool Frame = false; // frame the camera once it's open (a user open, not a revert)
    bool Startup = false; // the launch's own scene (BeginStartupOpen)
    // The history when the open was asked for: unsaved changes then were already dismissed (Don't Save,
    // Revert); a step recorded while the assets load is a new edit, and the open asks again.
    size_t UndoSize = 0, RedoSize = 0;
    int ContentDepth = 0;
};

void EditorLayer::BeginOpenScene(World& world, AssetLibrary& assets, const std::string& path, bool frame) {
    m_ScenePreload.reset();
    auto state = std::make_shared<ScenePreloadState>();
    state->Load.Begin(path);
    state->Frame = frame;
    state->UndoSize = m_UndoStack.size();
    state->RedoSize = m_RedoStack.size();
    state->ContentDepth = m_ContentDepth;
    m_ScenePreload = std::move(state);
    PumpScenePreload(world, assets); // already loaded (or nothing to load): opens now
}

void EditorLayer::BeginStartupOpen(World& world, AssetLibrary& assets, const std::string& path) {
    BeginOpenScene(world, assets, path, /*frame=*/false);
    if (m_ScenePreload) m_ScenePreload->Startup = true; // (the first Poll only starts the read: the open is still pending)
}

void EditorLayer::PumpScenePreload(World& world, AssetLibrary& assets) {
    if (!m_ScenePreload) return;
    ScenePreloadState& st = *m_ScenePreload;
    if (!st.Load.Poll(assets)) {
        m_ScenePreloadReady = st.Load.Ready();
        m_ScenePreloadTotal = st.Load.Total();
        return;
    }
    const std::string path = st.Load.Path();
    const bool frame = st.Frame;
    const bool startup = st.Startup;
    const std::shared_ptr<SceneSerializer::ParsedSceneFile> parsed = st.Load.TakeParsed();
    Log::Info(st.Load.Summary());
    const bool editedSince = m_UndoStack.size() != st.UndoSize || m_RedoStack.size() != st.RedoSize ||
                             m_ContentDepth != st.ContentDepth;
    m_ScenePreload.reset();
    m_ScenePreloadReady = m_ScenePreloadTotal = 0;
    if (m_InPlayMode) {
        Log::Warn("Stop Play mode before opening another scene.");
        return;
    }
    if (m_Dirty && editedSince) { // edited while it loaded: ask again (the open is instant now, the caches are warm)
        m_PendingSceneSwitch = PendingSceneSwitch::Open;
        m_PendingScenePath = path;
        m_ScenePromptPending = true;
        return;
    }
    if (!OpenScene(world, assets, path, parsed.get())) {
        if (startup) OnStartupSceneLoadFailed(path); // #84: the empty world must not be saved over the file
        return;
    }
    if (frame) FrameOpenedScene(world, path);
}

bool EditorLayer::ScenePreloadProgress(std::string& sceneName, size_t& ready, size_t& total) const {
    if (!m_ScenePreload) return false;
    sceneName = fs::u8path(m_ScenePreload->Load.Path()).stem().u8string();
    ready = m_ScenePreloadReady;
    total = m_ScenePreloadTotal;
    return true;
}

// A panel over the main viewport while a scene opens: its name, the stage, and a bar of the assets that are in.
void EditorLayer::DrawScenePreloadOverlay() {
    if (!m_ScenePreload) return;
    const ScenePreload& load = m_ScenePreload->Load;
    const std::string name = fs::u8path(load.Path()).stem().u8string();
    char title[256], status[128];
    std::snprintf(title, sizeof(title), "Opening %s", name.c_str());
    if (load.CurrentStage() == ScenePreload::Stage::Reading)
        std::snprintf(status, sizeof(status), "Reading the scene...");
    else
        std::snprintf(status, sizeof(status), "Loading assets %zu / %zu", load.Ready(), load.Total());
    const float s = m_UIScale;
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImDrawList* dl = ImGui::GetForegroundDrawList(const_cast<ImGuiViewport*>(vp));
    const ImVec2 titleSize = ImGui::CalcTextSize(title);
    const ImVec2 statusSize = ImGui::CalcTextSize(status);
    const ImVec2 pad(16.0f * s, 12.0f * s);
    const float barH = 6.0f * s, gap = 6.0f * s;
    const float width = std::max(320.0f * s, std::max(titleSize.x, statusSize.x) + pad.x * 2.0f);
    const float height = pad.y * 2.0f + titleSize.y + gap + statusSize.y + gap + barH;
    const ImVec2 min(vp->WorkPos.x + (vp->WorkSize.x - width) * 0.5f, vp->WorkPos.y + (vp->WorkSize.y - height) * 0.5f);
    const ImVec2 max(min.x + width, min.y + height);
    dl->AddRectFilled(min, max, IM_COL32(20, 22, 26, 230), 6.0f * s);
    dl->AddText(ImVec2(min.x + pad.x, min.y + pad.y), IM_COL32(235, 235, 240, 255), title);
    dl->AddText(ImVec2(min.x + pad.x, min.y + pad.y + titleSize.y + gap), IM_COL32(170, 175, 185, 255), status);
    const ImVec2 barMin(min.x + pad.x, max.y - pad.y - barH);
    const ImVec2 barMax(max.x - pad.x, max.y - pad.y);
    dl->AddRectFilled(barMin, barMax, IM_COL32(50, 54, 62, 255), 3.0f * s);
    const float f = std::clamp(load.Progress(), 0.0f, 1.0f);
    if (f > 0.0f)
        dl->AddRectFilled(barMin, ImVec2(barMin.x + (barMax.x - barMin.x) * f, barMax.y), IM_COL32(90, 160, 255, 255), 3.0f * s);
}
