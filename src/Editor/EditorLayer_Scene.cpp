// Scene lifecycle: new/open/save, the recovery + unsaved-changes prompts, undo/redo, play
// mode enter/exit and dropped-file import. Split out of
// EditorLayer.cpp for build time (#179).

#include <chrono>
#include <cstdio>
#include <future>
#include <iterator>
#include "EditorTheme.h"
#include "EditorPanels.h"
#include "MaterialAsset.h"
#include "AtomicFile.h"
#include "AssetImport.h"
#include "AssetIntake.h"
#include "AssetDatabase.h"
#include "EditorLayer.h"
#include "DecalSystem.h"
#include "EditorLayerInternal.h"
#include "FileDialog.h"
#include "AssetLibrary.h"
#include "World.h"
#include "Openable.h" // BakePosed: --bake-gi's posed doors are never journaled or written to a recovery file
#include "PrefabMemberRef.h"
#include "Camera.h"
#include "Model.h"
#include "Texture.h"
#include "Material.h"
#include "SceneSerializer.h"
#include "SceneSnapshotJson.h" // undo / redo load the snapshot UndoDelta::Pop already parsed
#include "AABB.h"
#include "PhysicsWorld.h"
#include "Log.h"
#include "EditorSettings.h"
#include "EditorUIHelpers.h"
#include "AssetImporterInspector.h"
#include "Profiler.h"
#include "Core/Paths.h"
#include "ProjectSettings.h"
#include "GLStateCache.h"
#include "Framebuffer.h"
#include "gl.h"

#include "UndoDeltaChain.h" // undo history stores JSON-Patch deltas, not full snapshots (#174)

#include <imgui.h>
#include <imgui_internal.h> // ImMax/ImFloor, ImGuiWindow, and the item-flag helpers the panels use
#include <backends/imgui_impl_glfw.h>
#include <backends/imgui_impl_opengl3.h>
#include <IconsFontAwesome6.h>

#include <GLFW/glfw3.h>
#include <glm/gtc/type_ptr.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtx/quaternion.hpp>
#include <glm/gtx/euler_angles.hpp> // extractEulerAngleYXZ - must match ComposeTransform's order (#108)

#include <filesystem>
#include <memory>
#include <algorithm>
#include <unordered_map>
#include <set>
#include <sstream>
#include <fstream>
#include <cmath>
#include <cctype>
#include <cstring>
#include <functional>
#include <cfloat>

#include "UndoTrigger.h"
#include <ImGuizmo.h>
#include "RenderSettingsEpoch.h"

using namespace EditorInternal;

namespace {
// Cheap non-cryptographic hash of a serialized scene snapshot, used only to dedupe
// consecutive undo pushes (#174 stage 1) and to check a step's in-place verdict still applies
// (X-33 C). Comparing full multi-KB/MB JSON strings byte-for-byte on every edit was the actual
// cost being avoided; this hash only ever answers "is it the same scene", never reconstructs one.
uint64_t HashSceneJson(const std::string& s) { return UndoDelta::HashText(s); }

// Loads an undo / redo step's scene: from the parse UndoDelta::Pop already did when it has one.
bool LoadHistoryScene(World& world, AssetLibrary& assets, const std::string& text, const nlohmann::json& parsed,
                      const std::vector<EditorFileHistory::State>& files) {
    // A step that put a .prefab back (Apply to Prefab undone / redone): the instances are rebuilt
    // from it now, so the content they were built from before is gone with them. Kept, the load
    // would build them from that old content instead of the file.
    for (const auto& f : files)
        if (AssetDatabase::AssetType(f.Path.u8string()) == "prefab") { SceneSerializer::ClearPrefabPristineCache(); break; }
    return parsed.is_object() ? SceneSerializer::LoadFromJson(world, assets, parsed)
                              : SceneSerializer::LoadFromString(world, assets, text);
}

// A history snapshot parsed, or a discarded value when it won't parse (LoadHistoryScene then
// parses the text itself and reports it).
nlohmann::json ParseHistoryScene(const std::string& text) {
    try { return nlohmann::json::parse(text); }
    catch (const std::exception&) { return nlohmann::json(nlohmann::json::value_t::discarded); }
}

// The undo baseline (m_CurrentUndoScene) after an undo / redo step, without serializing the whole
// scene again when it's already known (X-33): the snapshot the step just loaded (with the live
// AssetLibrary half), or the pre-step save when the step left the scene alone (a selection step).
// Empty when neither holds (a load that failed, a step that put files back): it is saved then.
std::string BaselineAfterHistoryStep(bool loaded, const nlohmann::json& parsed, const std::string& text,
                                     bool sceneUntouched, const std::string& currentJson, const AssetLibrary& assets) {
    if (loaded && parsed.is_object()) return SceneSerializer::SnapshotAfterLoad(parsed, text, assets);
    if (sceneUntouched) return currentJson;
    return {};
}
} // namespace

void EditorLayer::EnsureUndoScene(const World& world) {
    // Not a baseline of --bake-gi's posed doors: after they're put back, it would read as an edit.
    if (!m_CurrentUndoScene.empty() || m_InPlayMode || !m_AssetsPtr || Openable::BakePosed()) return;
    PROFILE_SCOPE("Undo Scene Snapshot");
    SetUndoBaseline(SceneSerializer::SaveToString(world,*m_AssetsPtr));
    m_ChangesOutsideUndo=0; // the baseline is the World again
}

void EditorLayer::BeginSceneUndo(const World& world, const std::string& label) {
    if (m_GlobalUndoApplying || m_InPlayMode) return;
    if (m_OpenValueEdit) CommitValueEdit(world); // its own step first: this one starts where it ended
    EnsureUndoScene(world);
    if (!m_GlobalUndoActive) m_GlobalUndoSelection=CaptureSelectedOrders(world);
    if (!m_GlobalUndoHasScene) {
        m_GlobalUndoReplay.clear();
        m_GlobalUndoForceChanged=false;
        if (!m_BaselineReplay.empty() && m_AssetsPtr) {
            // Phase 7b: command steps moved the World past the baseline text. The snapshot step needs the scene as
            // it is: saved now (the snapshot path's own cost; a command step never pays it). A control may already
            // have written its value (one that reports a change after making it), and anything else changed
            // without a step would hide in this save too: when the World differs from the baseline outside the
            // commands' entities, the step's state is the old text with the commands re-applied instead (exact),
            // and it is a step even if nothing changes from here.
            const std::string current=SceneSerializer::SaveToString(world,*m_AssetsPtr);
            if (StaleBaselineDiffers(current)) {
                m_GlobalUndoScene=SceneSerializer::WithLibraryState(m_CurrentUndoScene,current);
                m_GlobalUndoReplay=m_BaselineReplay;
                m_GlobalUndoForceChanged=!m_GlobalUndoScene.empty();
            }
            if (!m_GlobalUndoForceChanged) {
                m_GlobalUndoScene=current;
                m_GlobalUndoReplay.clear();
            }
            SetUndoBaseline(current);
            m_ChangesOutsideUndo=0;
        } else {
            m_GlobalUndoScene=m_CurrentUndoScene;
        }
        m_GlobalUndoHasScene=true;
    }
    m_GlobalUndoLabel=label;
    m_GlobalUndoActive=true;
}

void EditorLayer::BeginGlobalUndoFrame(const World& world) {
    m_BaselineFromStop = false; // P-55c: an editor frame runs from here; edits may follow
    // Initialize once per scene/history context, before any controls mutate it. Mouse/key
    // activity alone is not an authored edit (camera fly, scrollbars, search, docking, etc.).
    EnsureUndoScene(world);
    AtomicFile::SetChangeObserver([this,&world](const std::filesystem::path& path) {
        if(m_GlobalUndoApplying) return;
        std::error_code ec;
        const auto absolute=std::filesystem::absolute(path,ec).lexically_normal();
        const auto relative=absolute.lexically_relative(std::filesystem::absolute(ProjectPaths::Root()).lexically_normal());
        const bool preferences=absolute==std::filesystem::path(EditorSettings::PrefsFilePath()) ||
            absolute==std::filesystem::path(UserPaths::Resolve("shortcuts.json"));
        // Per-user files live in %LOCALAPPDATA%, which may be on another drive than the project
        // (CI: C: vs D:), where there is no relative path at all - so they skip the project test.
        if(ec) return;
        if(!preferences) {
            if(relative.empty() || *relative.begin()=="..") return;
            for(const auto& part:relative) if(part=="Library" || part=="bin" || part=="obj") return;
        }
        if(!m_GlobalUndoActive) {
            m_GlobalUndoHasScene=false;
            m_GlobalUndoScene.clear();
            m_GlobalUndoSelection=CaptureSelectedOrders(world);
            m_GlobalUndoLabel="Edit " + path.filename().string();
            m_GlobalUndoActive=true;
        }
        m_FileJournal.Record(absolute);
    });
}
void EditorLayer::FinishGlobalUndo(const World& world,bool force) {
    // Phase 7b: an open value edit commits with the same timing as a snapshot step (a drag ends on release).
    if(m_OpenValueEdit && (force || (!ImGui::IsAnyItemActive() && !ImGui::IsMouseDown(ImGuiMouseButton_Left))))
        CommitValueEdit(world);
    if(!m_GlobalUndoActive || (!force && (ImGui::IsAnyItemActive() || ImGui::IsMouseDown(ImGuiMouseButton_Left)))) return;
    if(!force && m_PrefabRefreshJoinsUndo) return; // Apply to Prefab: its instance rebuild (next sync) is part of the step
    PROFILE_SCOPE("Undo Commit");
    EditorSettings::Flush();
    std::string current;
    if (m_GlobalUndoHasScene && !m_InPlayMode) {
        PROFILE_SCOPE("Undo Scene Snapshot");
        current=m_AssetsPtr?SceneSerializer::SaveToString(world,*m_AssetsPtr):SceneSerializer::SaveToString(world);
    }
    auto files=m_FileJournal.Changes();
    const auto selection=CaptureSelectedOrders(world);
    const bool sceneChanged=m_GlobalUndoHasScene && !m_InPlayMode && (current!=m_GlobalUndoScene || m_GlobalUndoForceChanged);
    if(sceneChanged || !files.empty() || selection!=m_GlobalUndoSelection) {
        // File/selection-only entries never restore scene content. Reuse the chain's anchor
        // (or valid empty JSON for the first entry), avoiding a whole-scene save and diff.
        static const std::string emptyScene="{}";
        const std::string& before=m_GlobalUndoHasScene?m_GlobalUndoScene:
            m_UndoBaseJson.empty()?emptyScene:m_UndoBaseJson.Text();
        UndoEntry entry;entry.Hash=HashSceneJson(before);entry.SelectedOrders=m_GlobalUndoSelection;
        entry.Label=m_GlobalUndoLabel;entry.Files=std::move(files);
        entry.AssetOnly=!sceneChanged && !entry.Files.empty();entry.SelectionOnly=!sceneChanged && entry.Files.empty();
        if(entry.CountsAsSceneEdit() && m_SavedUndoDepth>=0 && !m_RedoStack.empty()) m_SavedUndoDepth=-1;
        if(entry.CountsAsSceneEdit()) ++m_ContentDepth;
        if(sceneChanged) entry.Replay=std::move(m_GlobalUndoReplay); // Phase 7b: `before` plus these is the state
        // X-33 C - Ctrl+Z will leave `current` for `before`: can that be done in place?
        if(sceneChanged && entry.Files.empty() && entry.Replay.empty()) entry.Step.Start(current,before);
        PushHistoryEntry(m_UndoStack,m_UndoBaseJson,std::move(entry),before);
        m_CommandMergeOpen=false;
        TrimUndoHistory();
        ClearRedoHistory();RefreshDirtyFromHistory();m_EditPushedThisFrame=true;
    }
    if (m_GlobalUndoHasScene && !m_InPlayMode) {
        SetUndoBaseline(std::move(current));
        m_ChangesOutsideUndo=0;
    }
    m_FileJournal.Clear();m_GlobalUndoActive=false;m_GlobalUndoHasScene=false;m_GlobalUndoScene.clear();m_GlobalUndoSelection.clear();
    m_GlobalUndoReplay.clear();m_GlobalUndoForceChanged=false;
}
// #15 - Undo restores whole-scene snapshots, and the top entry's "after" is m_CurrentUndoScene.
// Anything that changed the scene since without an undo step would be reverted, unseen, by the
// next Ctrl+Z together with the edit it meant to take back. Journal it first instead: the Ctrl+Z
// that finds it takes back only it (Ctrl+Y brings it back), like any other edit. Like a new edit,
// it ends the redo branch. The AssetLibrary half of the snapshot is left out of it: the Asset
// Browser re-lists folders on its own (after an undo put files back, too), and that's no edit.
// Costs a string compare per Undo / Redo (the scene was serialized anyway), two parses on a miss.
bool EditorLayer::JournalUnrecordedChange(const World& world, const std::string& currentJson) {
    // --bake-gi has the doors posed for its captures: that is no edit, and no baseline either (nothing taken in, so
    // once RestoreDoors puts them back the scene matches the baseline again). Every caller passes through here.
    if (Openable::BakePosed()) return false;
    if (m_InPlayMode || m_CurrentUndoScene.empty()) return false;
    // Phase 7b: commands moved the World past the baseline text: compared outside their entities instead.
    if (!m_BaselineReplay.empty()) return RebaseStaleBaseline(world, currentJson, /*pushUnrecorded=*/true);
    if (SceneSerializer::SameSceneContent(currentJson, m_CurrentUndoScene)) return false;
    return PushUnrecordedChange(world, currentJson);
}

bool EditorLayer::PushUnrecordedChange(const World& world, const std::string& currentJson) {
    // The step takes back the scene change, not the library's own re-listing since.
    if (Openable::BakePosed()) return false; // never an undo step of --bake-gi's posed doors
    std::string before = SceneSerializer::WithLibraryState(m_CurrentUndoScene, currentJson);
    if (before.empty()) return false;
    Log::Warn("The scene changed without an undo step; it is undone as its own step, \"Unrecorded Change\".");
    UndoEntry entry;
    entry.Hash = HashSceneJson(before);
    entry.SelectedOrders = CaptureSelectedOrders(world);
    entry.Label = "Unrecorded Change";
    if (m_SavedUndoDepth >= 0 && !m_RedoStack.empty()) m_SavedUndoDepth = -1;
    ++m_ContentDepth;
    PushHistoryEntry(m_UndoStack, m_UndoBaseJson, std::move(entry), before);
    TrimUndoHistory();
    ClearRedoHistory();
    RefreshDirtyFromHistory();
    SetUndoBaseline(currentJson);
    m_ChangesOutsideUndo = 0;
    m_CommandMergeOpen = false;
    return true;
}

void EditorLayer::JournalUnrecordedChange(const World& world) {
    if (m_InPlayMode || m_CurrentUndoScene.empty() || !m_AssetsPtr) return;
    JournalUnrecordedChange(world, SceneSerializer::SaveToString(world, *m_AssetsPtr));
}

// Past kMaxHistory the oldest step goes. Safe with the delta chain as-is: entry 0's patch only ever
// rebuilt entry 0 from entry 1, so dropping it leaves every remaining link intact (#174 stage 2).
// The whole stack shifts down by one, so the saved depth and the content depth follow.
void EditorLayer::TrimUndoHistory() {
    if (m_UndoStack.size() <= kMaxHistory) return;
    if (m_UndoStack.front().CountsAsSceneEdit()) {
        --m_ContentDepth;
        if (m_SavedUndoDepth > 0) --m_SavedUndoDepth;
    }
    m_UndoStack.erase(m_UndoStack.begin());
}

void EditorLayer::ReloadHistoryFiles(AssetLibrary& assets,const std::vector<EditorFileHistory::State>& files) {
    bool assetIdentity=false;
    for(const auto& file:files) {
        if(file.Bytes && file.Path.extension()==".mat")assets.ReloadMaterial(file.Path.string());
        if(file.Path.extension()==".meta")assetIdentity=true;
        if(file.Path.extension()==".decal") {if(DecalSystem* decals=DecalSystem::Current())decals->Refresh(file.Path.string());}
        if(file.Path==std::filesystem::path(ProjectPaths::Resolve("settings.json")))ProjectSettings::Load();
        if(file.Path==std::filesystem::path(EditorSettings::PrefsFilePath())) {
            EditorSettings::ReloadForUndo();const auto& prefs=EditorSettings::Get();
            if(prefs.AssetBrowserTreeWidth>0)m_AssetTreeWidth=prefs.AssetBrowserTreeWidth;
            if(prefs.AssetBrowserIconSize>0)m_AssetIconSize=prefs.AssetBrowserIconSize;
            m_ShowGrid=prefs.ViewShowGrid;m_ShowGizmos=prefs.ViewShowGizmo;m_FrameOnSelect=prefs.ViewFrameOnSelect;
            m_GizmoSize=prefs.GizmoSize;m_VertexPickPixels=prefs.VertexPickPixels;m_GridSnapEnabled=prefs.SnapEnabled;
            m_SnapTranslation=prefs.SnapTranslation;m_SnapRotationDeg=prefs.SnapRotationDeg;m_SnapScale=prefs.SnapScale;
            m_GizmoLocalSpace=prefs.GizmoLocalSpace;m_GizmoPivotCenter=prefs.GizmoPivotCenter;
            m_GizmoOp=static_cast<GizmoOp>(prefs.ActiveTool);m_ShadingMode=static_cast<ShadingMode>(prefs.ShadingMode);
        }
        if(file.Path==std::filesystem::path(UserPaths::Resolve("shortcuts.json")))Shortcuts::Load();
    }
    if(assetIdentity)AssetDatabase::ScanProject();
}

// Thin wrappers over the delta chain (UndoDeltaChain.h) - the mechanism lives there, isolated
// from EditorLayer so it can be exercised on its own; these just bind it to UndoEntry and route
// the one failure mode to the Console.
// A deferred re-anchor (UndoDelta::PopDeferred) that failed leaves the entries under the top
// unreachable: drop them, as a failed re-anchor in UndoDelta::Pop does.
template <class Entry>
static void DropBrokenHistory(std::vector<Entry>& stack, UndoDelta::Base& base) {
    if (!base.TakeBroken()) return;
    stack.clear();
    base.clear();
    Log::Error("Undo history: a step couldn't be reconstructed - earlier history was dropped.");
}

void EditorLayer::PushHistoryEntry(std::vector<UndoEntry>& stack, UndoDelta::Base& base,
                                   UndoEntry&& entry, const std::string& newFullJson) {
    DropBrokenHistory(stack, base);
    UndoDelta::Push(stack, base.Text(), std::move(entry), newFullJson);
}

bool EditorLayer::PopHistoryEntry(std::vector<UndoEntry>& stack, UndoDelta::Base& base,
                                  UndoEntry& outEntry, std::string& outFullJson, nlohmann::json* outParsed) {
    DropBrokenHistory(stack, base);
    const UndoDelta::PopResult r = UndoDelta::Pop(stack, base.Text(), outEntry, outFullJson, outParsed);
    if (r == UndoDelta::PopResult::TailDropped)
        Log::Error("Undo history: a step couldn't be reconstructed - earlier history was dropped.");
    return r != UndoDelta::PopResult::Empty;
}

void EditorLayer::ClearRedoHistory() {
    m_RedoStack.clear();
    m_RedoBaseJson.clear();
}

// Writes LastScenePath to the prefs now, outside the undo journal. Left to the frame's coalesced
// Flush, the write landed after New/Open/Save As had cleared the history and was journaled as an
// "Edit editor_prefs.json" step, so the first Ctrl+Z after opening a scene only rewrote the prefs.
void EditorLayer::RememberLastScene(const std::string& path) {
    EditorSettings::Get().LastScenePath = path;
    EditorSettings::Save();
    const bool wasApplying = m_GlobalUndoApplying;
    m_GlobalUndoApplying = true; // the AtomicFile observer ignores writes while this is set
    EditorSettings::Flush();
    m_GlobalUndoApplying = wasApplying;
}

void EditorLayer::ClearUndoHistory() {
    m_BaselineFromStop = false; // P-55c
    m_GlobalUndoActive=false;m_FileJournal.Clear();m_GlobalUndoScene.clear();m_GlobalUndoSelection.clear();
    m_GlobalUndoHasScene=false;SetUndoBaseline({});
    m_OpenValueEdit.reset();m_GlobalUndoReplay.clear();m_GlobalUndoForceChanged=false;m_CommandMergeOpen=false;
    m_UndoStack.clear();
    m_UndoBaseJson.clear();
    m_ContentDepth = 0; // Q6 — the live stack is empty, so is its count of real (non-selection) edits
    ClearRedoHistory();
}

std::string EditorLayer::RecoveryPathFor(const std::string& scenePath) {
    std::filesystem::path p(scenePath);
    p.replace_extension(); // "…/scene.json" -> "…/scene"
    return p.string() + ".recovery.json";
}

bool EditorLayer::WriteRecoverySnapshot(const World& world, const AssetLibrary& assets, bool background) {
    if (m_CurrentScenePath.empty()) return false; // untitled scene (New Scene) has no sidecar location
    if (Openable::BakePosed()) return false; // the auto-save timer / an emergency: never a snapshot of posed doors
    WaitRecoveryWrite(); // one write at a time, in order
    const std::string path = RecoveryPathFor(m_CurrentScenePath);
    if (InPrefabMode()) { // #176 - the world holds the prefab; the scene is the snapshot
        return m_PrefabModeSceneDirty && SceneSerializer::SaveSnapshotToFile(m_PrefabModeSceneSnapshot, assets, path);
    }
    // The timer's write: the undo baseline when it still is the World (no entity walk on the UI thread).
    std::function<bool()> write = background && UndoBaselineIsCurrent()
        ? SceneSerializer::PrepareSaveFromSnapshot(m_CurrentUndoScene, assets, path)
        : SceneSerializer::PrepareSave(world, assets, path);
    if (!write) return false;
    if (background) {
        m_RecoveryWrite = Jobs::Async(std::move(write));
        return true;
    }
    if (!write()) return false;
    Log::Info("Auto-save: wrote recovery snapshot (unsaved changes are safe if the editor closes unexpectedly).");
    return true;
}

bool EditorLayer::UndoBaselineIsCurrent() const {
    return !m_CurrentUndoScene.empty() && m_BaselineReplay.empty() && !m_InPlayMode && !InPrefabMode() && !m_GlobalUndoActive &&
           !m_GlobalUndoApplying && m_ChangesOutsideUndo == 0;
}

void EditorLayer::WaitRecoveryWrite() {
    if (!m_RecoveryWrite.valid()) return;
    m_RecoveryWrite.wait();
    PollRecoveryWrite();
}

void EditorLayer::PollRecoveryWrite() {
    if (!m_RecoveryWrite.valid() || m_RecoveryWrite.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
    if (m_RecoveryWrite.get()) // a failure was logged by the write itself
        Log::Info("Auto-save: wrote recovery snapshot (unsaved changes are safe if the editor closes unexpectedly).");
}

void EditorLayer::ClearRecoverySnapshot() {
    WaitRecoveryWrite(); // a write still running would bring the file back
    if (m_CurrentScenePath.empty()) return;
    std::error_code ec;
    std::filesystem::remove(RecoveryPathFor(m_CurrentScenePath), ec); // absent file is not an error
}

bool EditorLayer::DoSaveAs(World& world, AssetLibrary& assets) {
    // #180 — the one choke point every save path goes through (menu, Ctrl+Shift+S, module API).
    if (InPrefabMode()) { // #176
        Log::Warn("Save As isn't available in Prefab Mode - Save writes the prefab; go Back to Scene to save the scene.");
        return false;
    }
    if (m_InPlayMode) {
        Log::Warn("Save is disabled while Playing - changes made in Play mode revert on Stop.");
        return false;
    }
    std::string path = FileDialog::SaveFile("Scene Files\0*.json\0All Files\0*.*\0", "json", m_Window);
    if (path.empty()) return false; // user cancelled
    if (!SceneSerializer::Save(world, assets, path)) return false;
    ClearRecoverySnapshot();       // clears the snapshot for the PREVIOUS path (still current here)
    m_CurrentScenePath = path;
    m_LoadFailedScenePath.clear(); // #84
    RememberLastScene(path); // reopen this one next launch (#95)
    m_Dirty = false;
    m_SavedUndoDepth = m_ContentDepth; // this history position now matches disk
    m_AutoSaveTimer = 0.0f;
    InvalidateScenesListing(); // (#175) may have written a new file under scenes/
    return true;
}

bool EditorLayer::DoSave(World& world, AssetLibrary& assets) {
    // #180 — the action bar's Save icon and the module's document strip reached this with no
    // Play-mode check (only the File menu and Ctrl+S had one), writing the live play state
    // over the scene file. Guarding here covers every entry point.
    if (m_InPlayMode) {
        Log::Warn("Save is disabled while Playing - changes made in Play mode revert on Stop.");
        return false;
    }
    if (InPrefabMode()) return SavePrefabMode(world); // #176 - Ctrl+S / Save icon save the open prefab
    if (m_CurrentScenePath.empty()) {   // untitled -> must choose a location
        return DoSaveAs(world, assets);
    }
    if (!m_LoadFailedScenePath.empty() && m_CurrentScenePath == m_LoadFailedScenePath) {
        // #84 — never silently replace a scene that failed to load with whatever is in the
        // world now (usually nothing). Ask for a new location instead.
        Log::Warn("'" + m_CurrentScenePath + "' failed to load at startup, so it won't be overwritten - "
                  "choose where to save instead (fix or restore the original file separately).");
        return DoSaveAs(world, assets);
    }
    // #86 — a failed save (read-only file, disk full, file locked by sync/AV) must leave the
    // scene dirty and keep the recovery snapshot; the error is logged, which also raises a toast.
    if (!SceneSerializer::Save(world, assets, m_CurrentScenePath)) {
        Log::Error("Save failed - '" + m_CurrentScenePath + "' was NOT updated. Your changes are still "
                   "unsaved; try File > Save As.");
        return false;
    }
    m_Dirty = false;
    m_SavedUndoDepth = m_ContentDepth; // this history position now matches disk
    m_AutoSaveTimer = 0.0f;
    ClearRecoverySnapshot();            // the real file is now current — the snapshot is stale
    return true;
}

void EditorLayer::OnStartupSceneLoadFailed(const std::string& path) {
    m_LoadFailedScenePath = path;
    Log::Error("Scene: '" + path + "' exists but could not be loaded (see the error above). The editor "
               "started with an empty scene; the file on disk has been left untouched and Save will "
               "ask for a new location instead of overwriting it.");
}

void EditorLayer::EmergencyRecoverySave(World& world, AssetLibrary& assets) noexcept {
    try {
        if (m_InPlayMode) OnExitPlayMode(world, assets);
        if (InPrefabMode()) ExitPrefabMode(world, assets, /*save=*/false); // #176 - back to the real scene
        if (m_Dirty && !m_CurrentScenePath.empty()) {
            WriteRecoverySnapshot(world, assets);
            Log::Error("Unexpected error - wrote a recovery snapshot of the unsaved scene.");
        }
    } catch (...) {
        // The world may be what's broken; nothing more can be done safely here.
    }
}

bool EditorLayer::CrashRecoverySave(const World& world, const AssetLibrary& assets) noexcept {
    // A crash mid --bake-gi: the World holds the posed doors and is const here, so it can't put them back. Write
    // nothing (a bake has no user edit to recover), so a restore + Save can never put open doors into the scene.
    if (Openable::BakePosed()) return false;
    try {
        if (InPrefabMode()) { // #176 - the scene is the snapshot taken on entering Prefab Mode
            return m_PrefabModeSceneDirty && !m_CurrentScenePath.empty() &&
                   SceneSerializer::SaveSnapshotToFile(m_PrefabModeSceneSnapshot, assets, RecoveryPathFor(m_CurrentScenePath));
        }
        if (!m_Dirty || m_CurrentScenePath.empty()) return false;
        // An auto-save write still running: give it a moment, so the two don't race to the file.
        if (m_RecoveryWrite.valid()) m_RecoveryWrite.wait_for(std::chrono::seconds(2));
        const std::string path = RecoveryPathFor(m_CurrentScenePath);
        if (m_InPlayMode)
            return !m_PlayModeSnapshot.empty() && SceneSerializer::SaveSnapshotToFile(m_PlayModeSnapshot, assets, path);
        return SceneSerializer::Save(world, assets, path);
    } catch (...) {
        return false;
    }
}

bool EditorLayer::RestoreRecoverySnapshot(World& world, AssetLibrary& assets) {
    const std::string recoveryPath = RecoveryPathFor(m_CurrentScenePath);
    const bool ok = SceneSerializer::Load(world, assets, recoveryPath);
    if (ok) {
        CheckSceneVersionWarning();
        ClearSelection();
        ClearUndoHistory();
        EnsureUndoScene(world);
        m_Dirty = true; // recovered content isn't in the real scene file yet
        m_LoadFailedScenePath.clear(); // #84 — the user chose this content for the path
        m_SavedUndoDepth = -1;
        Log::Info("Restored unsaved changes from the recovery snapshot.");
    } else {
        Log::Error("Recovery snapshot could not be read - kept the saved scene instead.");
    }
    ClearRecoverySnapshot();
    m_RecoveryPromptPending = false;
    return ok;
}

void EditorLayer::DrawRecoveryPrompt(World& world, AssetLibrary& assets) {
    if (!m_RecoveryPromptPending) return;

    if (BeginCenteredModal("Recover Unsaved Changes?")) {
        ImGui::TextUnformatted(
            "A recovery snapshot newer than the saved scene was found - the editor\n"
            "likely closed before these changes were saved.\n\n"
            "Restore the unsaved changes, or discard them and keep the saved scene?");
        ImGui::Separator();

        // Restore / Discard sound their outcome, not a click.
        bool restore = false, discard = false;
        {
            restore = PrimaryButton("Restore", ImVec2(120.0f * m_UIScale, 0.0f));
            ImGui::SameLine();
            discard = PrimaryButton("Discard", ImVec2(120.0f * m_UIScale, 0.0f));
        }
        if (restore) {
            RestoreRecoverySnapshot(world, assets);
            ImGui::CloseCurrentPopup();
        } else if (discard) {
            ClearRecoverySnapshot();
            m_RecoveryPromptPending = false;
            Log::Info("Discarded the recovery snapshot; opened the saved scene.");
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
}

void EditorLayer::CheckSceneVersionWarning() {
    std::string warning = SceneSerializer::TakeLoadWarning();
    if (!warning.empty()) m_SceneVersionWarning = std::move(warning);
}

void EditorLayer::DrawSceneVersionWarningPopup() {
    if (m_SceneVersionWarning.empty()) return;

    const char* kPopupId = "Newer Scene Format";
    ImGui::SetNextWindowSize(ImVec2(420.0f * m_UIScale, 0.0f));
    if (BeginCenteredModal(kPopupId)) {
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + 380.0f * m_UIScale);
        ImGui::TextUnformatted(m_SceneVersionWarning.c_str());
        ImGui::PopTextWrapPos();
        ImGui::Spacing();
        ImGui::Separator();
        const bool dismiss = ImGui::IsKeyPressed(ImGuiKey_Enter) ||
                             ImGui::IsKeyPressed(ImGuiKey_KeypadEnter) ||
                             ImGui::IsKeyPressed(ImGuiKey_Escape);
        if (PrimaryButton("OK", ImVec2(-FLT_MIN, 0.0f)) || dismiss) {
            m_SceneVersionWarning.clear();
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
}

void EditorLayer::DrawExitPrompt() {
    if (!m_ExitPromptPending) return;

    if (BeginCenteredModal("Save changes?")) {
        std::string sceneName = std::filesystem::path(m_CurrentScenePath).filename().string();
        if (sceneName.empty()) sceneName = "Untitled";
        ImGui::Text("\"%s\" has unsaved changes.", sceneName.c_str());
        ImGui::TextUnformatted("Save them before closing?");
        ImGui::Separator();

        if (PrimaryButton("Save", ImVec2(110.0f * m_UIScale, 0.0f))) {
            m_ExitDecision = ExitDecision::SaveAndExit;
            m_ExitPromptPending = false;
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (PrimaryButton("Don't Save", ImVec2(110.0f * m_UIScale, 0.0f))) {
            m_ExitDecision = ExitDecision::DiscardAndExit;
            m_ExitDiscardChosen = true; // Shutdown() may drop the recovery snapshot (#86)
            m_ExitPromptPending = false;
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (PrimaryButton("Cancel", ImVec2(110.0f * m_UIScale, 0.0f)) || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            m_ExitDecision = ExitDecision::None;
            m_ExitPromptPending = false; // main sees ExitPromptActive() == false -> stays open
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
}

void EditorLayer::RequestNewScene(World& world, AssetLibrary& assets) {
    if (InPrefabMode()) ExitPrefabMode(world, assets); // #176
    if (InPrefabMode()) return;
    // #85 — no scene switching while Playing: Stop would restore the pre-Play snapshot of the
    // OLD scene under the NEW scene's path (and PhysicsWorld still holds actors keyed by the old
    // scene's recycled entity ids), so the next save wrote scene A's content into B's file.
    if (m_InPlayMode) {
        Log::Warn("Stop Play mode before creating a new scene.");
        return;
    }
    if (m_Dirty) {
        m_PendingSceneSwitch = PendingSceneSwitch::New;
        m_PendingScenePath.clear();
        m_ScenePromptPending = true;
        return;
    }
    NewScene(world, assets);
}

void EditorLayer::RequestOpenScene(World& world, AssetLibrary& assets, const std::string& path) {
    if (InPrefabMode() && !path.empty()) ExitPrefabMode(world, assets); // #176
    if (InPrefabMode()) return;
    // #85 — no scene switching while Playing: Stop would restore the pre-Play snapshot of the
    // OLD scene under the NEW scene's path (and PhysicsWorld still holds actors keyed by the old
    // scene's recycled entity ids), so the next save wrote scene A's content into B's file.
    if (m_InPlayMode) {
        Log::Warn("Stop Play mode before opening another scene.");
        return;
    }
    if (path.empty()) return; // dialog cancelled, or an empty drag payload
    if (m_Dirty) {
        m_PendingSceneSwitch = PendingSceneSwitch::Open;
        m_PendingScenePath = path;
        m_ScenePromptPending = true;
        return;
    }
    BeginOpenScene(world, assets, path, /*frame=*/true);
}

// A scene the user opened (not a revert of the one already open) starts where it was left, or framed.
void EditorLayer::FrameOpenedScene(World& world, const std::string& path) {
    if (!m_EditorCameraPtr || m_CurrentScenePath != path) return; // the open failed or was refused
    PlaceSceneCamera(world, *m_EditorCameraPtr, path);
}

// The first "Player Spawn"-like entity: one with a First Person Controller, else a name containing
// "spawn" (any case). Camera ~3.5 m behind it and 1.7 m up, looking along its forward (-Z) a little down.
static bool FrameSpawn(World& world, Camera& cam) {
    entt::entity spawn = entt::null;
    auto controllers = world.Registry.view<FirstPersonControllerComponent>(entt::exclude<InactiveTag>);
    if (controllers.begin() != controllers.end()) spawn = *controllers.begin();
    if (spawn == entt::null) {
        for (entt::entity e : world.Registry.view<NameComponent>(entt::exclude<InactiveTag>)) {
            std::string n = world.Registry.get<NameComponent>(e).Name;
            std::transform(n.begin(), n.end(), n.begin(), [](unsigned char c) { return (char)std::tolower(c); });
            if (n.find("spawn") != std::string::npos) { spawn = e; break; }
        }
    }
    if (spawn == entt::null) return false;
    const glm::mat4 xf = world.ComposeWorldTransform(spawn);
    glm::vec3 fwd(-xf[2].x, 0.0f, -xf[2].z);
    fwd = glm::length(fwd) > 1e-4f ? glm::normalize(fwd) : glm::vec3(0.0f, 0.0f, -1.0f);
    cam.Position = glm::vec3(xf[3]) - fwd * 3.5f + glm::vec3(0.0f, 1.7f, 0.0f);
    cam.Yaw = glm::degrees(std::atan2(fwd.z, fwd.x));
    cam.Pitch = -10.0f;
    return true;
}

bool EditorLayer::PlaceSceneCamera(World& world, Camera& cam, const std::string& path) {
    // Test and screenshot runs keep the old, fixed behaviour (their fixtures place the camera
    // themselves): the camera is left as it is.
    if (m_DeterministicSceneCamera) return false;
    if (!path.empty()) {
        if (const EditorSettings::SceneCameraPose* saved = EditorSettings::Get().FindSceneCamera(path)) {
            cam.Position = glm::vec3(saved->X, saved->Y, saved->Z);
            cam.Yaw = saved->Yaw;
            cam.Pitch = saved->Pitch;
            EditorSettings::Get().SceneCameraFlySpeed = saved->FlySpeed;
            m_ViewTransition.Active = false;
            return true;
        }
    }
    if (FrameSpawn(world, cam)) { m_ViewTransition.Active = false; return true; }
    // Neutral aim (never the Sandbox's), then pull back to fit the scene; snap rather than glide.
    cam.Position = glm::vec3(0.0f, 2.5f, 6.0f);
    cam.Yaw = -90.0f;
    cam.Pitch = -20.0f;
    FrameSceneBounds(world, cam);
    if (m_ViewTransition.Active) { cam.Position = m_ViewTransition.ToPos; m_ViewTransition.Active = false; }
    return true;
}

void EditorLayer::RememberSceneCamera(const std::string& path, const Camera& cam) {
    if (path.empty() || m_DeterministicSceneCamera) return;
    EditorSettings::SceneCameraPose pose;
    pose.ScenePath = path;
    pose.X = cam.Position.x; pose.Y = cam.Position.y; pose.Z = cam.Position.z;
    pose.Yaw = cam.Yaw; pose.Pitch = cam.Pitch;
    pose.FlySpeed = EditorSettings::Get().SceneCameraFlySpeed;
    EditorSettings::Get().RememberSceneCamera(pose);
    EditorSettings::Save();
}

glm::vec3 EditorLayer::SelectionOutlineColor() const {
    return glm::vec3(1.0f, 0.55f, 0.1f);
}

bool EditorLayer::InSelectionTree(const World& world, entt::entity entity) const {
    for (int depth = 0; entity != entt::null && depth < 64; ++depth) {
        if (!world.Registry.valid(entity)) return false;
        if (IsSelected(entity)) return true;
        const auto* h = world.Registry.try_get<HierarchyComponent>(entity);
        entity = h ? h->Parent : entt::null;
    }
    return false;
}

void EditorLayer::RequestRevertScene(World& world, AssetLibrary& assets) {
    if (InPrefabMode()) ExitPrefabMode(world, assets); // #176
    if (InPrefabMode()) return;
    // #85 — no scene switching while Playing: Stop would restore the pre-Play snapshot of the
    // OLD scene under the NEW scene's path (and PhysicsWorld still holds actors keyed by the old
    // scene's recycled entity ids), so the next save wrote scene A's content into B's file.
    if (m_InPlayMode) {
        Log::Warn("Stop Play mode before reverting the scene.");
        return;
    }
    if (m_CurrentScenePath.empty()) return; // Untitled — nothing on disk to revert to
    std::error_code ec;
    if (!std::filesystem::exists(m_CurrentScenePath, ec) || ec) {
        Log::Warn("Revert Scene: '" + m_CurrentScenePath + "' no longer exists on disk.");
        return;
    }
    if (m_Dirty) { m_RevertPromptPending = true; return; }
    BeginOpenScene(world, assets, m_CurrentScenePath, /*frame=*/false);
}

void EditorLayer::DrawRevertScenePrompt(World& world, AssetLibrary& assets) {
    if (!m_RevertPromptPending) return;
    if (BeginCenteredModal("Revert Scene?##Revert")) {
        std::string name = std::filesystem::path(m_CurrentScenePath).filename().string();
        ImGui::Text("Discard unsaved changes to \"%s\"", name.c_str());
        ImGui::TextUnformatted("and reload it from disk?");
        ImGui::Separator();
        if (PrimaryButton("Revert", ImVec2(110.0f * m_UIScale, 0.0f))) {
            m_RevertPromptPending = false;
            ImGui::CloseCurrentPopup();
            BeginOpenScene(world, assets, m_CurrentScenePath, /*frame=*/false);
        }
        ImGui::SameLine();
        if (PrimaryButton("Cancel", ImVec2(110.0f * m_UIScale, 0.0f)) || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            m_RevertPromptPending = false;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
}

// "Save changes?" before New/Open discard the current scene (#216) — same Save / Don't Save /
// Cancel shape as DrawExitPrompt, but for switching scenes rather than closing the window, so it
// runs the stashed New/Open instead of exiting. A distinct popup ID ("##SceneSwitch") keeps it
// independent of the exit prompt even though the visible title text matches.
void EditorLayer::DrawSceneSwitchPrompt(World& world, AssetLibrary& assets) {
    if (!m_ScenePromptPending) return;

    if (BeginCenteredModal("Save changes?##SceneSwitch")) {
        std::string sceneName = std::filesystem::path(m_CurrentScenePath).filename().string();
        if (sceneName.empty()) sceneName = "Untitled";
        ImGui::Text("\"%s\" has unsaved changes.", sceneName.c_str());
        ImGui::TextUnformatted("Save them before continuing?");
        ImGui::Separator();

        auto runPendingSwitch = [&]() {
            if (m_PendingSceneSwitch == PendingSceneSwitch::New) NewScene(world, assets);
            else if (m_PendingSceneSwitch == PendingSceneSwitch::Open)
                BeginOpenScene(world, assets, m_PendingScenePath, /*frame=*/true);
            m_PendingSceneSwitch = PendingSceneSwitch::None;
            m_PendingScenePath.clear();
        };

        if (PrimaryButton("Save", ImVec2(110.0f * m_UIScale, 0.0f))) {
            // DoSaveAs returns false if the user cancels the file dialog — in that case the
            // switch stays pending and the prompt stays open, same as a fresh Cancel would.
            // #86 — DoSave now also reports a failed write, so a scene that couldn't be saved
            // isn't silently switched away from (it would lose the unsaved changes).
            const bool saved = DoSave(world, assets);
            if (saved) {
                runPendingSwitch();
                m_ScenePromptPending = false;
                ImGui::CloseCurrentPopup();
            }
        }
        ImGui::SameLine();
        if (PrimaryButton("Don't Save", ImVec2(110.0f * m_UIScale, 0.0f))) {
            runPendingSwitch();
            m_ScenePromptPending = false;
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (PrimaryButton("Cancel", ImVec2(110.0f * m_UIScale, 0.0f)) || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            m_PendingSceneSwitch = PendingSceneSwitch::None;
            m_PendingScenePath.clear();
            m_ScenePromptPending = false; // abort entirely — nothing happens
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
}
std::vector<int> EditorLayer::CaptureSelectedOrders(const World& world) const {
    return CaptureSelectedOrders(world, GetSelectedItems());
}

// Orders are never negative (World::AllocateOrder counts up from 0), so a prefab member is stored
// as its root's order followed by ~local (negative); everything else as its own order.
std::vector<int> EditorLayer::CaptureSelectedOrders(const World& world,
                                                     const std::vector<entt::entity>& entities) const {
    std::vector<int> orders;
    for (entt::entity e : entities) {
        if (e == entt::null || !world.Registry.valid(e)) continue;
        int rootOrder = -1, local = -1;
        if (PrefabMemberRef(world, e, rootOrder, local)) {
            orders.push_back(rootOrder);
            orders.push_back(~local);
        } else if (world.Registry.all_of<OrderComponent>(e)) {
            orders.push_back(world.Registry.get<OrderComponent>(e).Value);
        }
    }
    return orders;
}

std::vector<entt::entity> EditorLayer::ResolveSelectionOrders(const World& world, const std::vector<int>& orders) const {
    std::vector<entt::entity> found;
    if (orders.empty()) return found;
    std::unordered_map<int, entt::entity> byOrder;
    for (auto [e, o] : world.Registry.view<const OrderComponent>().each()) byOrder[o.Value] = e;
    for (size_t i = 0; i < orders.size(); ++i) {
        if (orders[i] < 0) continue; // a member index whose root wasn't found
        const auto it = byOrder.find(orders[i]);
        const int local = i + 1 < orders.size() && orders[i + 1] < 0 ? ~orders[++i] : -1;
        if (it == byOrder.end()) continue; // that object doesn't exist at this point in history
        entt::entity e = it->second;
        if (local >= 0) e = PrefabMemberAt(world, e, local);
        if (e != entt::null && world.Registry.valid(e) && std::find(found.begin(), found.end(), e) == found.end())
            found.push_back(e);
    }
    return found;
}

void EditorLayer::RestoreSelectionByOrder(World& world, const std::vector<int>& orders) {
    ClearSelection();
    // This selection change is Undo/Redo/JumpTo* restoring what an UndoEntry recorded, not a new
    // user action — swallow the next RecordSelectionHistory() poll (Q6) so it doesn't also push a
    // redundant "Select" entry (or m_SelHistory row) for a change we just drove ourselves.
    m_SelHistoryNavigating = true;
    if (orders.empty()) return;

    // OrderComponent values are assigned once per entity and unique (unlike NameComponent,
    // which two "Cube"s created via Add > Cube can share) and survive the scene JSON
    // round-trip Undo/Redo does, so - unlike a raw entt::entity, invalidated by the reload -
    // they reliably re-identify the same object. Same approach OnEnterPlayMode /
    // OnExitPlayMode already use to re-find the selection across a registry rebuild (#110).
    // Restoring by name instead let duplicate names collapse every match onto one entity, so
    // a multi-selected batch edit silently applied to the same object several times (#217).
    bool first = true;
    for (entt::entity e : ResolveSelectionOrders(world, orders)) {
        if (first) { m_Selected = e; first = false; }
        else m_ExtraSelection.push_back(e);
    }
}

void EditorLayer::PushUndo(const World& world, const std::string& label, bool selectionOnly,
                           const std::vector<int>* selectedOrdersOverride) {
    PROFILE_SCOPE("PushUndo");
    m_BaselineFromStop = false; // P-55c
    if(m_GlobalUndoActive && !m_GlobalUndoApplying && selectionOnly) return;
    if(!selectionOnly && !m_GlobalUndoApplying && m_AssetsPtr) {
        BeginSceneUndo(world,label);return;
    }
    // #138 - a selection-only entry never has its scene restored (Undo/Redo skip the reload for
    // it: popping the entries above it already brought the scene back to what it was when the
    // selection changed), so it doesn't need the current scene serialised - every Hierarchy /
    // viewport click used to cost a full save + diff. It records the top entry's state instead,
    // which keeps the delta chain intact (an empty patch) at the cost of a string copy.
    const bool reuseTop = selectionOnly && !m_UndoStack.empty() && !m_UndoBaseJson.empty();
    const std::string sceneJson = selectionOnly ? (reuseTop ? m_UndoBaseJson.Text() : "{}")
                                : m_AssetsPtr ? SceneSerializer::SaveToString(world, *m_AssetsPtr)
                                              : SceneSerializer::SaveToString(world);
    UndoEntry entry;
    entry.Hash = reuseTop ? m_UndoStack.back().Hash : HashSceneJson(sceneJson);
    entry.SelectedOrders = selectedOrdersOverride ? *selectedOrdersOverride : CaptureSelectedOrders(world);
    // Plenty of call sites fire on "field focused" / "gizmo grabbed" before anything actually
    // changes — a double-click-to-type on a Transform field lands here twice with no edit
    // between. Don't stack a byte-identical snapshot on the last one: it produced phantom
    // History entries and left extra Ctrl+Z presses that did nothing (#19 P8, #23 P23).
    // Compared by hash rather than the full JSON string (#174 stage 1) - scenes can be
    // megabytes, and this compare runs on every single edit. Also requires SelectedOrders to
    // match (Q6/Phase 6 item 6): a scene-identical push whose ONLY difference is a new selection
    // is exactly what RecordSelectionHistory's "Select" entries look like, and those must NOT be
    // deduped away — that's the whole point of unifying selection changes into this same stack.
    // A selection entry is never compared at all: it holds the PRE-change selection and the top
    // entry's hash, so the first pick after an edit (which left the selection alone) matched that
    // edit's entry exactly and was dropped. RecordSelectionHistory only pushes real changes.
    if (!selectionOnly && !m_UndoStack.empty() && m_UndoStack.back().Hash == entry.Hash &&
        m_UndoStack.back().SelectedOrders == entry.SelectedOrders) {
        ClearRedoHistory(); // still a fresh edit intent — a stale redo branch shouldn't survive it
        RefreshDirtyFromHistory();
        return;
    }
    entry.Label = label;
    entry.SelectionOnly = selectionOnly;
    // Branching off a mid-history position discards the redo entries — the saved state may be
    // among them, in which case there's no longer a clean point to return to (#22 P22).
    if (m_SavedUndoDepth >= 0 && !m_RedoStack.empty()) m_SavedUndoDepth = -1;
    PushHistoryEntry(m_UndoStack, m_UndoBaseJson, std::move(entry), sceneJson);
    if (!selectionOnly) m_ContentDepth++; // Q6 — only real edits count toward the dirty flag
    TrimUndoHistory();
    ClearRedoHistory(); // a fresh edit invalidates whatever redo history existed
    RefreshDirtyFromHistory();
    if (!selectionOnly) m_EditPushedThisFrame = true; // tells RecordSelectionHistory not to ALSO push a Select entry
}

void EditorLayer::PushAssetUndo(const World& world, const std::string& matPath, std::string before,
                                const std::string& label, bool assetOnly) {
    if(m_GlobalUndoActive && !m_GlobalUndoApplying) {m_GlobalUndoLabel=label;return;}
    const std::string sceneJson = m_AssetsPtr ? SceneSerializer::SaveToString(world, *m_AssetsPtr)
                                              : SceneSerializer::SaveToString(world);
    UndoEntry entry;
    entry.Hash = HashSceneJson(sceneJson);
    entry.SelectedOrders = CaptureSelectedOrders(world);
    entry.Label = label;
    entry.AssetPath = matPath;
    entry.AssetJson = std::move(before);
    entry.AssetOnly = assetOnly;
    PushHistoryEntry(m_UndoStack, m_UndoBaseJson, std::move(entry), sceneJson);
    TrimUndoHistory();
    ClearRedoHistory();
    RefreshDirtyFromHistory();
    m_EditPushedThisFrame = true; // not also a "Select" entry
}

std::string EditorLayer::ReadTextFile(const std::string& path) {
    std::ifstream f(std::filesystem::path(path), std::ios::binary);
    if (!f) return {};
    return std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

void EditorLayer::RestoreMaterialFile(AssetLibrary& assets, const std::string& path, const std::string& json) {
    if (!AtomicFile::WriteBytes(path, json, /*binary=*/true)) {
        Log::Error("Undo: couldn't write '" + path + "'.");
        return;
    }
    // Only a material is held in memory; for any other file, writing it back is the whole restore.
    if (std::filesystem::path(path).extension() != ".mat") return;
    // Reload in place: renderers and the Inspector hold this same shared_ptr.
    if (auto fresh = MaterialAsset::Load(path, &assets)) {
        std::shared_ptr<MaterialAsset> live = assets.LoadMaterial(path);
        if (live && live != fresh) *live = *fresh;
    }
}

// Phase 6 item 6 / Q6 helper — see the header's comment on SelectionUndoLabel.
std::string EditorLayer::SelectionUndoLabel(const World& world) const {
    const size_t count = (m_Selected != entt::null ? 1u : 0u) + m_ExtraSelection.size();
    if (count == 0) return "Deselect";
    if (count > 1) return "Select " + std::to_string(count) + " objects";
    const auto* name = world.Registry.try_get<NameComponent>(m_Selected);
    return "Select " + (name && !name->Name.empty() ? name->Name : std::string("Object"));
}

void EditorLayer::StageUndo(const World& world) {
    if (m_AssetsPtr && !m_GlobalUndoApplying) {BeginSceneUndo(world,"Edit");return;}
    if(m_GlobalUndoActive) return;
    if (m_HasStagedUndo) return; // keep the FIRST (true pre-edit) snapshot of this interaction
    m_StagedUndoJson = m_AssetsPtr ? SceneSerializer::SaveToString(world, *m_AssetsPtr)
                                   : SceneSerializer::SaveToString(world);
    m_StagedUndoHash = HashSceneJson(m_StagedUndoJson);
    m_StagedUndoSelectedOrders = CaptureSelectedOrders(world);
    m_HasStagedUndo = true;
}

void EditorLayer::CommitStagedUndo(const World& world, const std::string& label) {
    if(m_GlobalUndoActive) {m_GlobalUndoLabel=label; return;}
    if (!m_HasStagedUndo) return;
    m_HasStagedUndo = false;

    // If the interaction ended on the same state it began — a no-op drag, a value typed back to
    // what it was, or an input the commit path rejected (non-finite) — record nothing, so it
    // neither adds a phantom History entry nor dirties the scene (#22 P22, #23 P23, #34 D4).
    const std::string currentJson = m_AssetsPtr ? SceneSerializer::SaveToString(world, *m_AssetsPtr)
                                                : SceneSerializer::SaveToString(world);
    // Compared by hash rather than the full JSON string (#174 stage 1) - same reasoning as
    // the PushUndo dedupe above.
    if (HashSceneJson(currentJson) == m_StagedUndoHash) {
        m_StagedUndoJson.clear();
        m_StagedUndoHash = 0;
        m_StagedUndoSelectedOrders.clear();
        return;
    }

    // The staged snapshot is the PRE-edit state, so that's the full state this entry stands for.
    const std::string stagedJson = std::move(m_StagedUndoJson);
    m_StagedUndoJson.clear();
    UndoEntry entry;
    entry.Hash = m_StagedUndoHash;
    entry.SelectedOrders = std::move(m_StagedUndoSelectedOrders);
    entry.Label = label;
    if (m_SavedUndoDepth >= 0 && !m_RedoStack.empty()) m_SavedUndoDepth = -1;
    PushHistoryEntry(m_UndoStack, m_UndoBaseJson, std::move(entry), stagedJson);
    m_ContentDepth++; // Q6 — a staged edit is always a real edit, never SelectionOnly
    TrimUndoHistory();
    ClearRedoHistory();
    RefreshDirtyFromHistory();
    m_HasStagedUndo = false;
    m_EditPushedThisFrame = true; // Q6 — see PushUndo's matching line
}

// An undo / redo step that put files back (an asset created, renamed or edited, a label, a
// .meta) - the Asset Browser re-lists the project and redraws those files' thumbnails. Quietly:
// a full RefreshAssetBrowser() on every step dropped every thumbnail and flashed "refreshed".
void EditorLayer::RefreshAfterHistoryFiles(const std::vector<EditorFileHistory::State>& files) {
    if (files.empty()) return;
    InvalidateScenesListing();
    InvalidateShadersListing();
    InvalidateProjectAssetIndex();
    for (const auto& file : files) {
        const std::string path = file.Path.lexically_normal().string();
        m_AssetThumbs.Invalidate(path);
        InvalidateModelThumbnail(path);
        InvalidateModelThumbnail(ProjectPaths::Relativize(path));
    }
}

bool EditorLayer::InPlaceHistoryStep(const UndoEntry& top, uint64_t currentHash) const {
    const bool reloads = !top.SelectionOnly && !top.AssetOnly && (top.AssetPath.empty() || currentHash != top.Hash);
    // Files and .mat restores can change the asset library under the scene: those reload.
    return reloads && m_InPlaceUndo && top.Files.empty() && top.AssetPath.empty() && top.Replay.empty() &&
           top.Step.ResultFrom(currentHash);
}

bool EditorLayer::ApplyHistoryStepInPlace(World& world, AssetLibrary& assets, const UndoEntry& entry, uint64_t currentHash,
                                          const std::string& targetText) {
    const UndoInPlace::StepResult* step = entry.Step.ResultFrom(currentHash);
    if (!step || step->Targets.size() != step->Entities.size()) return false;
    PROFILE_SCOPE("Undo In Place");
    // Each changed entity's fields in the target snapshot, and its live entity by "order" (the
    // step didn't change it: only the four fields differ). All found before anything is written.
    std::vector<std::pair<const nlohmann::json*, entt::entity>> writes;
    std::unordered_map<int, size_t> byOrder; // order -> index into writes
    writes.reserve(step->Targets.size());
    for (const nlohmann::json& object : step->Targets) {
        const auto order = object.find("order");
        if (order == object.end() || !order->is_number_integer()) return false;
        if (!byOrder.emplace(order->get<int>(), writes.size()).second) return false; // a repeated order: ambiguous
        writes.emplace_back(&object, entt::null);
    }
    size_t found = 0;
    for (auto [e, o] : world.Registry.view<const OrderComponent>().each()) {
        const auto it = byOrder.find(o.Value);
        if (it == byOrder.end()) continue;
        if (writes[it->second].second != entt::null) return false; // two live entities share it
        writes[it->second].second = e;
        ++found;
    }
    if (found != writes.size()) return false;
    for (const auto& [object, e] : writes) SceneSerializer::ApplyEntityTransformAndName(world, e, *object);
    if (m_VerifyInPlaceUndo && SceneSerializer::SaveToString(world, assets) != targetText) {
        Log::Error("Undo: an in-place step did not give the scene a full reload gives; reloading it instead.");
        return false; // the caller's full reload overwrites what was written
    }
    ++m_InPlaceHistorySteps;
    return true;
}

void EditorLayer::Undo(World& world, AssetLibrary& assets) {
    FinishGlobalUndo(world,true);
    DropBrokenHistory(m_UndoStack, m_UndoBaseJson);
    if (m_UndoStack.empty()) return;
    if (m_UndoStack.back().IsCommand()) { StepCommand(world, assets, /*redo=*/false); return; } // Phase 7b
    struct Applying {bool& Flag;Applying(bool& flag):Flag(flag){Flag=true;}~Applying(){Flag=false;}} applying(m_GlobalUndoApplying);
    // #91 — Undo reloads the whole registry from a snapshot, which under a live PhysicsWorld
    // (actors keyed by entity id) scrambles the simulation; and anything done in Play reverts on
    // Stop anyway.
    // (An asset-only entry never touches the scene, so it works in Play.)
    if (m_InPlayMode && !m_UndoStack.back().AssetOnly && !m_UndoStack.back().SelectionOnly) { Log::Info("Scene undo requires stopping Play; asset undo remains available."); return; }

    const std::string currentJson = SceneSerializer::SaveToString(world, assets);
    JournalUnrecordedChange(world, currentJson); // #15 - then this undo takes back only that
    const uint64_t currentHash = HashSceneJson(currentJson);
    UndoEntry redoEntry;
    redoEntry.Hash = currentHash;
    redoEntry.SelectedOrders = CaptureSelectedOrders(world);
    redoEntry.Label = m_UndoStack.back().Label; // the action Redo would re-apply from here
    redoEntry.SelectionOnly = m_UndoStack.back().SelectionOnly; // Q6 — carry the flag across stacks
    // #107 — an asset entry's redo side holds the file as it is NOW, before we roll it back.
    redoEntry.AssetPath = m_UndoStack.back().AssetPath;
    redoEntry.AssetOnly = m_UndoStack.back().AssetOnly;
    try {
        redoEntry.Files=EditorFileHistory::CaptureCurrent(m_UndoStack.back().Files);
    } catch (const std::exception& e) { // a file in the step can't be read now (locked, a folder)
        Log::Error(std::string("Undo could not read a file it restores; history retained: ") + e.what());
        return;
    }
    if(!EditorFileHistory::Restore(m_UndoStack.back().Files)) {Log::Error("Undo could not restore files; history retained.");return;}
    ReloadHistoryFiles(assets,m_UndoStack.back().Files);
    if (!redoEntry.AssetPath.empty()) redoEntry.AssetJson = ReadTextFile(redoEntry.AssetPath);
    PushHistoryEntry(m_RedoStack, m_RedoBaseJson, std::move(redoEntry), currentJson);

    UndoEntry entry;
    std::string targetJson;
    nlohmann::json targetRoot;
    // X-33 C - a step that only moved / renamed entities is written onto them, not reloaded: its
    // target isn't parsed, and the chain re-anchors on a background thread.
    const bool tryInPlace = InPlaceHistoryStep(m_UndoStack.back(), currentHash);
    if (tryInPlace ? UndoDelta::PopDeferred(m_UndoStack, m_UndoBaseJson, entry, targetJson) == UndoDelta::PopResult::Empty
                   : !PopHistoryEntry(m_UndoStack, m_UndoBaseJson, entry, targetJson, &targetRoot)) return;
    if (entry.CountsAsSceneEdit()) m_ContentDepth--; // Q6 — a real-edit entry just left the live stack
    if (!entry.AssetPath.empty()) RestoreMaterialFile(assets, entry.AssetPath, entry.AssetJson); // #107
    // An asset-only step leaves the scene as it is — skip the full registry rebuild. So does a
    // selection-only step (#138): its stored state is only a placeholder (see PushUndo).
    const bool sceneReloaded = !entry.SelectionOnly && !entry.AssetOnly && (entry.AssetPath.empty() || currentHash != entry.Hash);
    bool targetLoaded = false;
    const bool inPlace = tryInPlace && ApplyHistoryStepInPlace(world, assets, entry, currentHash, targetJson);
    if (sceneReloaded && !inPlace) {
        if (tryInPlace) targetRoot = ParseHistoryScene(targetJson); // in place failed: the full reload
        targetLoaded = LoadHistoryScene(world, assets, targetJson, targetRoot, entry.Files);
        if (targetLoaded && !entry.Replay.empty()) UndoCmd::ApplyReplay(world, &assets, entry.Replay); // Phase 7b
        if (!targetLoaded) {
            // #83 — a snapshot that can't be applied must not leave a half-loaded world.
            Log::Error("Undo failed - the scene was left as it was.");
            SceneSerializer::LoadFromString(world, assets, currentJson);
        }
    }
    RestoreSelectionByOrder(world, entry.SelectedOrders);
    if (sceneReloaded && !inPlace) InvalidateModelThumbnail(); // LoadFromString may rebuild the asset library
    RefreshAfterHistoryFiles(entry.Files);
    RefreshDirtyFromHistory(); // "*" clears when history returns to the last-saved point (#22 P22)
    // The new baseline is the snapshot just loaded, or the save made above when the step left the
    // scene alone - not a second whole-scene save (X-33).
    const bool sceneUntouched = !sceneReloaded && entry.Files.empty() && entry.AssetPath.empty();
    // In place, the scene now saves as the target snapshot itself (only entity fields changed).
    SetUndoBaseline(m_InPlayMode ? std::string()
        : inPlace ? std::move(targetJson)
        : BaselineAfterHistoryStep(targetLoaded, targetRoot, targetJson, sceneUntouched, currentJson, assets));
    // Phase 7b: the loaded state had commands re-applied over it; the baseline is that text with them.
    if (targetLoaded && !entry.Replay.empty() && !m_CurrentUndoScene.empty()) m_BaselineReplay = entry.Replay;
    if (!m_CurrentUndoScene.empty()) m_ChangesOutsideUndo = 0; // taken from the World (loaded, or saved above)
    EnsureUndoScene(world);
    m_CommandMergeOpen = false;
    // X-33 C - Ctrl+Y will leave this baseline for `currentJson`.
    if (sceneReloaded && !m_CurrentUndoScene.empty() && m_BaselineReplay.empty() && !m_RedoStack.empty() &&
        m_RedoStack.back().Files.empty())
        m_RedoStack.back().Step.Start(m_CurrentUndoScene, currentJson);
}

void EditorLayer::Redo(World& world, AssetLibrary& assets) {
    FinishGlobalUndo(world,true);
    DropBrokenHistory(m_RedoStack, m_RedoBaseJson);
    if (m_RedoStack.empty()) return;
    if (m_RedoStack.back().IsCommand()) { StepCommand(world, assets, /*redo=*/true); return; } // Phase 7b
    struct Applying {bool& Flag;Applying(bool& flag):Flag(flag){Flag=true;}~Applying(){Flag=false;}} applying(m_GlobalUndoApplying);
    if (m_InPlayMode && !m_RedoStack.back().AssetOnly && !m_RedoStack.back().SelectionOnly) { Log::Info("Scene redo requires stopping Play; asset redo remains available."); return; }

    const std::string currentJson = SceneSerializer::SaveToString(world, assets);
    if (JournalUnrecordedChange(world, currentJson)) return; // #15 - a new step: nothing is left to redo
    const uint64_t currentHash = HashSceneJson(currentJson);
    UndoEntry undoEntry;
    undoEntry.Hash = currentHash;
    undoEntry.SelectedOrders = CaptureSelectedOrders(world);
    undoEntry.Label = m_RedoStack.back().Label;
    undoEntry.SelectionOnly = m_RedoStack.back().SelectionOnly; // Q6 — carry the flag across stacks
    undoEntry.AssetPath = m_RedoStack.back().AssetPath; // #107 — see Undo()
    undoEntry.AssetOnly = m_RedoStack.back().AssetOnly;
    try {
        undoEntry.Files=EditorFileHistory::CaptureCurrent(m_RedoStack.back().Files);
    } catch (const std::exception& e) { // a file in the step can't be read now (locked, a folder)
        Log::Error(std::string("Redo could not read a file it restores; history retained: ") + e.what());
        return;
    }
    if(!EditorFileHistory::Restore(m_RedoStack.back().Files)) {Log::Error("Redo could not restore files; history retained.");return;}
    ReloadHistoryFiles(assets,m_RedoStack.back().Files);
    if (!undoEntry.AssetPath.empty()) undoEntry.AssetJson = ReadTextFile(undoEntry.AssetPath);
    if (undoEntry.CountsAsSceneEdit()) m_ContentDepth++; // Q6 — a real-edit entry is returning to the live stack
    PushHistoryEntry(m_UndoStack, m_UndoBaseJson, std::move(undoEntry), currentJson);

    UndoEntry entry;
    std::string targetJson;
    nlohmann::json targetRoot;
    // X-33 C - a step that only moved / renamed entities is written onto them, not reloaded: its
    // target isn't parsed, and the chain re-anchors on a background thread.
    const bool tryInPlace = InPlaceHistoryStep(m_RedoStack.back(), currentHash);
    if (tryInPlace ? UndoDelta::PopDeferred(m_RedoStack, m_RedoBaseJson, entry, targetJson) == UndoDelta::PopResult::Empty
                   : !PopHistoryEntry(m_RedoStack, m_RedoBaseJson, entry, targetJson, &targetRoot)) return;
    if (!entry.AssetPath.empty()) RestoreMaterialFile(assets, entry.AssetPath, entry.AssetJson); // #107
    const bool sceneReloaded = !entry.SelectionOnly && !entry.AssetOnly && (entry.AssetPath.empty() || currentHash != entry.Hash); // #138
    bool targetLoaded = false;
    const bool inPlace = tryInPlace && ApplyHistoryStepInPlace(world, assets, entry, currentHash, targetJson);
    if (sceneReloaded && !inPlace) {
        if (tryInPlace) targetRoot = ParseHistoryScene(targetJson); // in place failed: the full reload
        targetLoaded = LoadHistoryScene(world, assets, targetJson, targetRoot, entry.Files);
        if (!targetLoaded) {
            Log::Error("Redo failed - the scene was left as it was."); // #83
            SceneSerializer::LoadFromString(world, assets, currentJson);
        }
    }
    RestoreSelectionByOrder(world, entry.SelectedOrders);
    if (sceneReloaded && !inPlace) InvalidateModelThumbnail(); // LoadFromString may rebuild the asset library
    RefreshAfterHistoryFiles(entry.Files);
    RefreshDirtyFromHistory(); // "*" clears when history returns to the last-saved point (#22 P22)
    // The new baseline is the snapshot just loaded, or the save made above when the step left the
    // scene alone - not a second whole-scene save (X-33).
    const bool sceneUntouched = !sceneReloaded && entry.Files.empty() && entry.AssetPath.empty();
    SetUndoBaseline(m_InPlayMode ? std::string()
        : inPlace ? std::move(targetJson)
        : BaselineAfterHistoryStep(targetLoaded, targetRoot, targetJson, sceneUntouched, currentJson, assets));
    if (!m_CurrentUndoScene.empty()) m_ChangesOutsideUndo = 0; // taken from the World (loaded, or saved above)
    EnsureUndoScene(world);
    m_CommandMergeOpen = false;
    // X-33 C - Ctrl+Z will leave this baseline for `currentJson`.
    if (sceneReloaded && !m_CurrentUndoScene.empty() && !m_UndoStack.empty() && m_UndoStack.back().Files.empty())
        m_UndoStack.back().Step.Start(m_CurrentUndoScene, currentJson);
}

void EditorLayer::JumpToUndoEntry(World& world, AssetLibrary& assets, size_t undoStackIndex) {
    if (undoStackIndex >= m_UndoStack.size()) return;
    // #15 - journal an unrecorded change up front, so the first Undo below isn't the one that
    // pushes it (it would leave the depth as it was and end the loop); the jump takes it back too.
    FinishGlobalUndo(world,true);
    // Phase 7b: only a snapshot step restores a whole scene; a jump over command steps needs no save.
    if (std::any_of(m_UndoStack.begin() + (std::ptrdiff_t)undoStackIndex, m_UndoStack.end(),
                    [](const UndoEntry& u) { return !u.IsCommand(); }))
        JournalUnrecordedChange(world);
    while (m_UndoStack.size() > undoStackIndex) {
        const auto before=m_UndoStack.size();
        Undo(world, assets);
        if(m_UndoStack.size()==before)break;
    }
}

void EditorLayer::JumpToRedoEntry(World& world, AssetLibrary& assets, size_t redoStackIndex) {
    if (redoStackIndex >= m_RedoStack.size()) return;
    size_t steps = m_RedoStack.size() - redoStackIndex;
    for (size_t i = 0; i < steps; ++i) Redo(world, assets);
}

void EditorLayer::OnEnterPlayMode(const World& world) {
    m_BaselineFromStop = false; // P-55c
    FinishGlobalUndo(world,true);
    // P-55: one walk of the scene gives both the Play snapshot (entities only) and the with-library snapshot the #15
    // check below compares with the undo baseline. They used to be two full saves.
    const auto playT0 = std::chrono::steady_clock::now();
    const bool journal = !m_InPlayMode && !m_CurrentUndoScene.empty() && m_AssetsPtr; // as JournalUnrecordedChange(world) checked
    SceneSerializer::SnapshotTimes snapTimes;
    std::string withLibrary;
    {
        PROFILE_SCOPE("Play Snapshot");
        SceneSerializer::SaveToStrings(world, m_PlayModeSnapshot, journal ? m_AssetsPtr : nullptr,
                                       journal ? &withLibrary : nullptr, &snapTimes);
    }
    const auto journalT0 = std::chrono::steady_clock::now();
    if (journal) JournalUnrecordedChange(world, withLibrary); // #15 - Stop drops the baseline; keep that change a step
    const double journalMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - journalT0).count();
    // P-55c: SaveToString(world, assets) of the scene Stop loads back, kept for Stop to take as the baseline again.
    m_PrePlayBaseline = journal ? std::move(withLibrary) : std::string();
    const double snapshotMs = std::chrono::duration<double, std::milli>(journalT0 - playT0).count();
    auto FormatMs = [](double ms) {
        char text[32];
        std::snprintf(text, sizeof text, "%.1f ms", ms);
        return std::string(text);
    };
    Log::Info("Play snapshot: " + FormatMs(snapshotMs) + " (scene build " + FormatMs(snapTimes.BuildMs) + ", text " +
              FormatMs(snapTimes.DumpMs) + ", library " + FormatMs(snapTimes.LibraryMs) + ", library text " +
              FormatMs(snapTimes.LibraryDumpMs) + "); unrecorded-change check " + FormatMs(journalMs) + ".");
    m_InPlayMode = true;
    m_PrePlayHistoryValid = true; // #91
    // Remember what's selected by OrderComponent value, not entt id: Stop rebuilds the whole
    // registry and entt recycles ids, so a retained handle can pass valid() yet denote a
    // different object afterward (#110).
    m_PlaySelectionOrders = CaptureSelectedOrders(world);
    m_PlayKeep.clear(); // Keep Changes After Play: chosen anew each session

    // Stand up the PhysX world for this Play session (#185): a static actor per collider plus
    // a controller manager for the Player's capsule (created lazily on the first Player::Update).
    // Torn down in OnExitPlayMode.
    PhysicsWorld::Create(world);

    Log::Info("Entered play mode - scene state saved, changes will be reverted on exit.");
}

// A scene snapshot that couldn't be loaded back (Stop, leaving Prefab Mode): written to
// Library/Recovery so nothing is lost, with an error saying what to do. The open scene file on
// disk is untouched by the failure.
void EditorLayer::KeepUnrestoredSnapshot(const std::string& snapshot, const char* action) {
    const std::filesystem::path dir = std::filesystem::u8path(ProjectPaths::Resolve("Library/Recovery"));
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    const std::filesystem::path file = dir / (std::string(action) + "_unrestored_scene.json");
    const bool kept = !snapshot.empty() && AtomicFile::WriteBytes(file, snapshot);
    Log::Error(std::string(action) + ": the scene couldn't be restored, so the editor still shows the previous state. "
               "Don't save it over the scene file: use File > Revert Scene." +
               (kept ? " The scene as it was is kept in " + ProjectPaths::Relativize(file.u8string()) + "." : ""));
    m_SavedUndoDepth = -1; // never "clean": the open world isn't the scene file's content
    m_Dirty = true;
    NoteChangeOutsideUndo();
}

void EditorLayer::OnExitPlayMode(World& world, AssetLibrary& assets) {
    FinishGlobalUndo(world,true);
    struct Applying {bool& Flag;Applying(bool& flag):Flag(flag){Flag=true;}~Applying(){Flag=false;}} applying(m_GlobalUndoApplying);
    m_InPlayMode = false;
    SetUndoBaseline({});
    std::string prePlayBaseline = std::move(m_PrePlayBaseline);
    m_PrePlayBaseline.clear();

    // Always tear the PhysX world down, even on the snapshot-empty early-out below — Create()
    // may have run regardless (#185). Destroy() is idempotent when nothing is active.
    PhysicsWorld::Destroy();

    // Keep Changes After Play: read the kept values off the Play world now, before the snapshot
    // reload below replaces it; written back (with undo) once it has.
    const std::vector<KeepAfterPlay::KeptValue> kept = KeepAfterPlay::Capture(world, m_PlayKeep);
    m_PlayKeep.clear();

    if (m_PlayModeSnapshot.empty()) return;

    // What Play loaded into the library goes too (the snapshot is entities only): otherwise a
    // Save after Stop writes Play's warm-ups into the scene.
    // Before the reload, so nothing the restored scene loads is forgotten.
    assets.EndPlayScope();
    if (!SceneSerializer::LoadFromString(world, assets, m_PlayModeSnapshot)) {
        // The world still holds Play's state. Keep the pre-Play scene where it can be recovered and
        // say so: a Save now would write Play's state over the scene file.
        KeepUnrestoredSnapshot(m_PlayModeSnapshot, "Stop");
    } else if (!prePlayBaseline.empty()) {
        // P-55c: the world is the pre-Play scene again: its save from Play entry, with the library as it is now (Stop
        // dropped what Play loaded; loads still pending at Play entry may be gone too), is the baseline. Else the next
        // frame's EnsureUndoScene saves the whole scene again (~0.5 s in the Forest). Empty if the text won't split: then it does.
        PROFILE_SCOPE("Undo Baseline From Play Entry");
        SetUndoBaseline(SceneSerializer::WithLiveLibrary(prePlayBaseline, assets));
        if (!m_CurrentUndoScene.empty()) m_ChangesOutsideUndo = 0;
        m_BaselineFromStop = !m_CurrentUndoScene.empty();
    }
    m_PlayModeSnapshot.clear();

    // Global transactions record only authored file/selection changes while Playing.
    // Those edits persist on disk, so retain their history after Stop as well.
    if (m_PrePlayHistoryValid) {
        m_PrePlayHistoryValid = false;
        m_HasStagedUndo = false;
        m_StagedUndoJson.clear();
        RefreshDirtyFromHistory();
    }

    // Drop every retained handle before it can rebind to a recycled id (#110).
    ClearSelection();
    m_HierarchyVisibleOrder.clear();
    m_HierarchyVisibleBuild.clear();

    // Re-resolve the pre-Play selection against the freshly rebuilt entities by OrderComponent.
    if (!m_PlaySelectionOrders.empty()) {
        bool first = true;
        for (entt::entity e : ResolveSelectionOrders(world, m_PlaySelectionOrders)) {
            SelectItem(e, /*addToSelection=*/!first);
            first = false;
        }
        m_PlaySelectionOrders.clear();
    }
    // Deliberately does NOT set m_Dirty: the scene is back exactly as it was before Play, so
    // there's nothing new to save — the same reason Unity doesn't dirty a scene on play/stop.
    if (!kept.empty()) {
        PushUndo(world, "Keep Play Mode Changes");
        const int n = KeepAfterPlay::Apply(world, kept);
        Log::Info("Kept " + std::to_string(n) + (n == 1 ? " component" : " components") +
                  " changed in Play; save the scene to keep them.");
    }
    Log::Info("Exited play mode - scene state restored.");
}
void EditorLayer::NewScene(World& world, AssetLibrary& assets) {
    // #85 — no scene switching while Playing: Stop would restore the pre-Play snapshot of the
    // OLD scene under the NEW scene's path (and PhysicsWorld still holds actors keyed by the old
    // scene's recycled entity ids), so the next save wrote scene A's content into B's file.
    if (m_InPlayMode) {
        Log::Warn("Stop Play mode before creating a new scene.");
        return;
    }
    world = World();
    InvalidateModelThumbnail();
    ClearSelection();
    m_SoloLights.clear();
    m_MutedLights.clear();
    m_LookThroughActive = false;
    m_LookThroughLight = entt::null;
    m_LookThroughMoved = false;
    m_PendingLookThrough = entt::null;
    ClearUndoHistory();
    m_AutoSaveTimer = 0.0f;

    // Write the fresh scene to disk right away — the first free "Untitled N.json" under
    // project/scenes/ — so it shows in the Asset Browser's Scenes folder immediately and can be
    // renamed / deleted / reopened like any other scene.
    std::error_code ec;
    const std::filesystem::path dir = ProjectPaths::Resolve("scenes");
    std::filesystem::create_directories(dir, ec);
    std::filesystem::path scenePath = dir / "Untitled.json";
    for (int n = 2; std::filesystem::exists(scenePath, ec); ++n)
        scenePath = dir / ("Untitled " + std::to_string(n) + ".json");

    const std::string pathStr = scenePath.generic_string();
    if (SceneSerializer::Save(world, assets, pathStr)) {
        // Only now that the fresh scene is safely on disk do we drop the OUTGOING scene's
        // recovery snapshot (#216) — while m_CurrentScenePath still names the outgoing scene,
        // so a failed write below leaves that snapshot in place as the way back.
        ClearRecoverySnapshot();
        if (m_EditorCameraPtr) RememberSceneCamera(m_CurrentScenePath, *m_EditorCameraPtr);
        m_CurrentScenePath = pathStr;
        m_LoadFailedScenePath.clear(); // #84
        m_Dirty = false;                       // matches disk
        m_SavedUndoDepth = m_ContentDepth;
        RememberLastScene(pathStr);
        InvalidateScenesListing(); // (#175) wrote a new file under scenes/
    } else {
        // Couldn't write (read-only project dir, …) — fall back to untitled-in-memory: Save
        // prompts for a location, main.cpp skips save-on-exit while the path is empty. The
        // outgoing scene's recovery snapshot is deliberately left alone: the fresh scene
        // couldn't be persisted, so it's still the only way back if this session is lost too.
        Log::Error("New Scene: couldn't create '" + pathStr + "' — scene is untitled/in-memory.");
        m_CurrentScenePath.clear();
        m_Dirty = true;
        m_SavedUndoDepth = -1;
    }
    EnsureUndoScene(world);
}

bool EditorLayer::OpenScene(World& world, AssetLibrary& assets, const std::string& path,
                            const SceneSerializer::ParsedSceneFile* parsed) {
    // #85 — no scene switching while Playing: Stop would restore the pre-Play snapshot of the
    // OLD scene under the NEW scene's path (and PhysicsWorld still holds actors keyed by the old
    // scene's recycled entity ids), so the next save wrote scene A's content into B's file.
    if (m_InPlayMode) {
        Log::Warn("Stop Play mode before opening another scene.");
        return false;
    }
    if (path.empty() || !SceneSerializer::Load(world, assets, path, /*persistMigration=*/true, parsed)) return false;
    m_LoadFailedScenePath.clear(); // #84 — a real scene is loaded now
    InvalidateModelThumbnail();
    ClearRecoverySnapshot(); // drop the outgoing scene's snapshot before switching away from it
    if (m_EditorCameraPtr && m_CurrentScenePath != path) RememberSceneCamera(m_CurrentScenePath, *m_EditorCameraPtr);
    m_CurrentScenePath = path;
    RememberLastScene(path); // reopen this one next launch (#95)
    ClearSelection();
    m_SoloLights.clear();
    m_MutedLights.clear();
    m_LookThroughActive = false;
    m_LookThroughLight = entt::null;
    m_LookThroughMoved = false;
    m_PendingLookThrough = entt::null;
    ClearUndoHistory();
    m_Dirty = false;
    m_SavedUndoDepth = 0; // freshly loaded — empty history == on disk
    m_AutoSaveTimer = 0.0f;
    Log::Info("Opened scene '" + path + "'.");
    EnsureUndoScene(world);
    return true;
}

// Extract Materials for one model (Asset Browser context menu / Inspector). Undoable.
void EditorLayer::ExtractMaterialsFor(World& world, AssetLibrary& assets, const std::string& modelKey) {
    const int changed = AssetIntake::ExtractMaterials(world, assets, modelKey, [&] { PushUndo(world, "Extract Materials"); });
    if (changed > 0) NoteRenderSettingsChanged();
}

std::string EditorLayer::ImportDroppedFile(World& world, AssetLibrary& assets, Camera& editorCamera,
    const std::string& path, const std::string& targetFolder) {
    (void)editorCamera; // kept for signature symmetry with HandleDroppedFiles; not needed here
    std::string ext = std::filesystem::path(path).extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return (char)std::tolower(c); });
    std::string name = std::filesystem::path(path).stem().string();

    if (ext == ".json") {
        Log::Info("Importing '" + path + "'...");
        // A dropped scene file offers to open it rather than silently doing nothing -
        // "import" has no other meaning for a whole scene.
        RequestOpenScene(world, assets, path);
        return "scene";
    } else if (ext == ".prefab") {
        Log::Info("Importing '" + path + "'...");
        PushUndo(world, "Place Prefab Instance"); // #15 - it was the one drop that changed the scene unrecorded
        entt::entity e = SceneSerializer::InstantiatePrefab(world, assets, path);
        if (e != entt::null) {
            UniquifyName(world, e);
            assets.RegisterPrefab(path);
            assets.SetAssetFolder(path, targetFolder);
            SelectItem(e, false);
            Log::Info("Instantiated prefab '" + name + "'.");
            return "prefab";
        }
        Log::Error("Failed to load prefab '" + path + "'.");
        return {};
    }
    return AssetIntake::ImportFile(assets, path, targetFolder, EditorSettings::Get().AssetLibraryPath);
}

void EditorLayer::EnqueueImports(const std::vector<std::string>& paths, const std::string& targetFolder) {
    if (paths.empty()) return;
    for (const std::string& p : paths) m_ImportTargetFolder[p] = targetFolder;
    m_ImportQueue.Enqueue(paths);
}

int EditorLayer::HandleDroppedFiles(World& world, AssetLibrary& assets, Camera& editorCamera,
    bool editorUIVisible, const std::vector<std::string>& paths) {
    (void)world; (void)editorCamera; // only queued here; the actual import (ImportDroppedFile) uses them later
    if (!editorUIVisible) {
        Log::Warn("Ignored " + std::to_string(paths.size()) + " dropped file(s) - restore the editor panels to import assets.");
        return 0;
    }
    // Expanding a dropped folder is filesystem traversal (no GL): done here, synchronously. Only the
    // per-file import, which touches GL, waits in the queue drained a few at a time from EditorLayer::Draw.
    const std::vector<AssetIntake::DropItem> items = AssetIntake::ExpandDroppedPaths(
        assets, paths, m_CurrentAssetFolder, EditorSettings::Get().AssetLibraryPath);
    std::vector<std::string> toEnqueue;
    toEnqueue.reserve(items.size());
    for (const AssetIntake::DropItem& item : items) {
        m_ImportTargetFolder[item.Path] = item.TargetFolder;
        toEnqueue.push_back(item.Path);
    }
    m_ImportQueue.Enqueue(toEnqueue);
    return (int)toEnqueue.size(); // the caller plays FilesDropped when > 0
}
