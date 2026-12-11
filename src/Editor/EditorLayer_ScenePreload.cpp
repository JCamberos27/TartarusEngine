// Opening a scene in two steps (the runtime half is Game/ScenePreload): the editor adds the bookkeeping
// around it - the unsaved-changes prompt, play mode, the undo history - and the progress line.
#include "EditorLayer.h"

#include "AssetLibrary.h"
#include "Log.h"
#include "ScenePreload.h"
#include "World.h"

#include <imgui.h>

#include <filesystem>

namespace fs = std::filesystem;

struct EditorLayer::ScenePreloadState {
    ScenePreload Load;
    bool Frame = false; // frame the camera once it's open (a user open, not a revert)
    // The history when the open was asked for: unsaved changes then were already dismissed (Don't Save,
    // Revert); a step recorded while the assets load is a new edit, and the open asks again.
    size_t UndoSize = 0, RedoSize = 0;
    int ContentDepth = 0;
};

void EditorLayer::BeginOpenScene(World& world, AssetLibrary& assets, const std::string& path, bool frame) {
    m_ScenePreload.reset();
    auto state = std::make_shared<ScenePreloadState>();
    state->Load.Begin(assets, path);
    state->Frame = frame;
    state->UndoSize = m_UndoStack.size();
    state->RedoSize = m_RedoStack.size();
    state->ContentDepth = m_ContentDepth;
    m_ScenePreload = std::move(state);
    PumpScenePreload(world, assets); // already loaded (or nothing to load): opens now
}

void EditorLayer::PumpScenePreload(World& world, AssetLibrary& assets) {
    if (!m_ScenePreload) return;
    ScenePreloadState& st = *m_ScenePreload;
    if (!st.Load.Poll()) {
        m_ScenePreloadReady = st.Load.Ready();
        m_ScenePreloadTotal = st.Load.Total();
        return;
    }
    const std::string path = st.Load.Path();
    const bool frame = st.Frame;
    const std::shared_ptr<SceneSerializer::ParsedSceneFile> parsed = st.Load.TakeParsed();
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
    OpenScene(world, assets, path, parsed.get());
    if (frame) FrameOpenedScene(world, path);
}

bool EditorLayer::ScenePreloadProgress(std::string& sceneName, size_t& ready, size_t& total) const {
    if (!m_ScenePreload) return false;
    sceneName = fs::u8path(m_ScenePreload->Load.Path()).stem().u8string();
    ready = m_ScenePreloadReady;
    total = m_ScenePreloadTotal;
    return true;
}

// A line over the main viewport while a scene's assets load.
void EditorLayer::DrawScenePreloadOverlay() {
    std::string name;
    size_t ready = 0, total = 0;
    if (!ScenePreloadProgress(name, ready, total)) return;
    char text[256];
    std::snprintf(text, sizeof(text), "Opening %s: loading assets %zu / %zu", name.c_str(), ready, total);
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImDrawList* dl = ImGui::GetForegroundDrawList(const_cast<ImGuiViewport*>(vp));
    const ImVec2 size = ImGui::CalcTextSize(text);
    const ImVec2 pad(14.0f * m_UIScale, 8.0f * m_UIScale);
    const ImVec2 min(vp->WorkPos.x + (vp->WorkSize.x - size.x) * 0.5f - pad.x, vp->WorkPos.y + vp->WorkSize.y * 0.5f - size.y * 0.5f - pad.y);
    const ImVec2 max(min.x + size.x + pad.x * 2.0f, min.y + size.y + pad.y * 2.0f);
    dl->AddRectFilled(min, max, IM_COL32(20, 22, 26, 225), 6.0f * m_UIScale);
    dl->AddText(ImVec2(min.x + pad.x, min.y + pad.y), IM_COL32(235, 235, 240, 255), text);
    if (total > 0) {
        const float f = (float)ready / (float)total;
        dl->AddRectFilled(ImVec2(min.x, max.y - 3.0f * m_UIScale), ImVec2(min.x + (max.x - min.x) * f, max.y),
                          IM_COL32(90, 160, 255, 255), 6.0f * m_UIScale);
    }
}
