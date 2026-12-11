// Editor chrome: the top toolbar and its menus, the window controls, the play/stop button,
// the viewport status bar and its adaptive-contrast HUD text, and the Console, Stats and
// History panels. Split out of EditorLayer.cpp for build time (#179).

#include "EditorLayer.h"
#include "Panels/ToolbarPanel.h"
#include "Shortcuts.h"
#include "EditorModuleBuild.h"
#include "EditorPanels.h"
#include "EditorLayerInternal.h"
#include "EditorIcons.h"
#include "FileDialog.h"
#include "AssetLibrary.h"
#include "World.h"
#include "Camera.h"
#include "Model.h"
#include "Texture.h"
#include "Material.h"
#include "OsShell.h"
#include "SceneSerializer.h"
#include "SceneMigration.h"
#include "AABB.h"
#include "Log.h"
#include "EditorSettings.h"
#include "EditorUIHelpers.h"
#include "EditorUIPrimitives.h"
#include "EditorTheme.h"
#include "PhysicsWorld.h"             // #185 — PDD_* debug-draw channel flags
#include "EditorModuleAPI.h"          // EditorConsoleState — the Console panel lives in the module now
#include "HotReloadEditorModule.h"    // EditorModuleHost::ConsoleState()
#include "AssetImporterInspector.h"
#include "Profiler.h"
#include "Core/Paths.h"
#include "LayerRegistry.h"
#include "GLStateCache.h"
#include "Framebuffer.h"
#include "gl.h"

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
#include <cstdio>
#include <functional>
#include <cfloat>

using namespace EditorInternal;

namespace {

// A menu item's shortcut hint, as the Shortcuts table binds it now (a rebind shows here too).
std::string KeyHint(const char* id) {
    const Shortcuts::Shortcut* sc = Shortcuts::Find(id);
    return sc && sc->Current.IsBound() ? Shortcuts::ToString(sc->Current) : std::string();
}
#define KEY_HINT(id) (KeyHint(id).c_str())

} // namespace


// Called from DrawViewportActionBar, which pushes a fixed light ImGuiCol_Text for its dark HUD
// plate before calling this — so this deliberately doesn't touch ImGuiCol_Text itself.
void ToolbarPanel::DrawPlayTransportButtons(bool playing, bool maximized, bool paused) {
    // Flat "vector" buttons: no body at rest, just the glyph + label; a faint wash of the ambient
    // foreground on hover/press so they still read as pressable without fighting whatever plate
    // (or lack of one) the caller drew behind them.
    ImGui::PushStyleColor(ImGuiCol_Button,        ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, EditorUIPrimitives::FlatHover());
    ImGui::PushStyleColor(ImGuiCol_ButtonActive,  EditorUIPrimitives::FlatPressed());
    // The Unity-dark reskin's FrameBorderSize=1 (EditorLayer.cpp ApplyThemeStyle) draws a hairline
    // around every frame widget including plain Button() — suppress it for these flat transport
    // buttons the same way EditorUIPrimitives::ActionButton does.
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);

    // Play and Stop are one button: green Play, red Stop (the traffic lights' green and red,
    // EditorTheme::Signal*). Play is the one
    // control every other toolbar button treatment defers to — Unity's own Play button is the
    // single green accent in an otherwise monochrome toolbar, so it reads as "the important one".
    {
        const ImVec4 col = playing ? EditorTheme::SignalRed : EditorTheme::SignalGreen;
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(col.x, col.y, col.z, 0.20f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive,  ImVec4(col.x, col.y, col.z, 0.32f));
        ImGui::PushStyleColor(ImGuiCol_Text, col);
        // One ###transport ID for Play and Stop (tooltips, tests and screen readers find it either way).
        if (ImGui::Button(playing ? ICON_FA_STOP "  Stop###transport" : ICON_FA_PLAY "  Play###transport"))
            m_Ed.m_PlayStopRequested = true;
        ImGui::PopStyleColor(3);
        if (ImGui::IsItemHovered())
            EditorUI::SetTooltip(playing ? "Stop and revert the scene (F1)" : "Play the scene in the Game panel (F1)");
    }
    // Pause, Step and Fullscreen only mean something while playing: they show beside Stop on Play.
    if (playing) {
        ImGui::SameLine();

        // Pause toggle + single-frame Step (#236). Pause reads as pressed-in while active; Step
        // is only meaningful (and only enabled) once paused.
        { // Pause / Resume / Step sound when the state changes (main.cpp), not as clicks
        if (ActionButton(paused ? ICON_FA_PLAY "  Resume" : ICON_FA_PAUSE "  Pause",
                         paused ? "Resume simulation (F2)" : "Freeze simulation, keep rendering (F2)", paused)) {
            m_Ed.m_PauseToggleRequested = true;
        }

        ImGui::SameLine();
        ImGui::BeginDisabled(!paused);
        if (ActionButton(ICON_FA_FORWARD_STEP "  Step", "Advance exactly one frame (F3)")) m_Ed.m_StepRequested = true;
        ImGui::EndDisabled();
        }

        ImGui::SameLine();
        const char* fsLabel = maximized ? ICON_FA_COMPRESS "  Restore" : ICON_FA_EXPAND "  Fullscreen";
        if (ActionButton(fsLabel, maximized ? "Back to windowed play (editor panels return) (F4)"
                                            : "Maximize the Game view over the editor panels (F4)")) {
            m_Ed.m_MaximizeToggleRequested = true;
        }
    }

    ImGui::PopStyleVar();
    ImGui::PopStyleColor(3);
}

// Play / Stop and the rest of the transport live in the main toolbar row now (DrawMainToolbar,
// EditorLayer_ToolPalette.cpp), under the menus: nothing floats over the scene. This draws that
// row, the prefab-mode bar, and - only while play is maximized and the editor chrome is hidden -
// a slim transport over the game.
void ToolbarPanel::DrawViewportActionBar(World& world, AssetLibrary& assets,
                                         bool playing, bool maximized, bool paused) {
    if (playing && !m_TransportPlaying) m_PlayStartedAt = ImGui::GetTime();
    m_TransportPlaying = playing;
    const bool prefab = m_Ed.InPrefabMode() || !m_Ed.m_InspectorRequestedPrefab.empty();
    if (!maximized) DrawMainToolbar(world, assets, playing, paused, /*transport=*/!prefab);
    if (prefab) {
        m_Ed.DrawPrefabModeBar(world, assets);
        return; // also on the frame Back to Scene is clicked
    }
    if (!maximized) return;

    int ww = 0, wh = 0;
    glfwGetWindowSize(m_Ed.m_Window, &ww, &wh);
    // NoDocking: a dockable floating window can drop out of the window list on a dock rebuild.
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav |
        ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_AlwaysAutoResize;
    ImGui::SetNextWindowPos(ImVec2((float)ww * 0.5f, 8.0f * m_Ed.m_UIScale), ImGuiCond_Always, ImVec2(0.5f, 0.0f));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, EditorUIPrimitives::kHudPlateColor);
    ImGui::PushStyleColor(ImGuiCol_Text,     EditorUIPrimitives::kHudTextColor);
    ImGui::Begin("##ViewportActionBar", nullptr, flags);
    DrawPlayTransportButtons(playing, maximized, paused);
    ImGui::PopStyleColor(2);
    ImGui::End();
}

// The Console panel moved into TartarusEditor.dll (src/Editor/EditorModuleConsole.cpp) so its
// code hot-reloads while the editor stays open. The host still owns the log itself and the
// panel's persistent UI state (EditorModuleHost::ConsoleState()), which the module reads through
// the EditorModuleHostAPI callback table; main.cpp draws it via editorModule.Draw().

// The Statistics HUD itself lives in the reloadable editor module (src/Editor/EditorModuleStats.cpp).

// The window-wide status bar draws from TartarusEditor.dll (EditorModuleStatusBar.cpp); this is the
// host half: the state it shows and the actions its segments raise.
#ifndef TARTARUS_BUILD_CONFIG
#define TARTARUS_BUILD_CONFIG "Build?"
#endif
void ToolbarPanel::FillStatusBarState(EditorModuleStatusBarState& out) const {
    int ww = 0, wh = 0;
    if (m_Ed.m_Window) glfwGetWindowSize(m_Ed.m_Window, &ww, &wh);
    out.WindowW = (float)ww;
    out.WindowH = (float)wh;
    out.BarH = StatusBarHeightPx();
    out.HandTool = m_Ed.m_HandTool;
    out.Dirty = m_Ed.m_Dirty;
    out.LockView = m_Ed.m_LockViewToSelection;
    out.Rebuilding = EditorModuleBuild::Running();
    out.ImportActive = m_Ed.m_ImportQueue.IsActive();
    out.ImportTotal = m_Ed.m_ImportQueue.BatchTotal();
    out.ImportPending = m_Ed.m_ImportQueue.PendingCount();
    out.SelectedCount = (int)m_Ed.GetSelectedItems().size();
    out.DrawCalls = m_Ed.m_RenderStats.DrawCalls;
    out.Triangles = m_Ed.m_RenderStats.Triangles;
    out.SmoothedMs = m_Ed.m_SmoothedFrameMs;
    float worst = 0.0f;
    for (int i = 0; i < m_Ed.m_FrameTimeHistoryFilled; ++i) worst = std::max(worst, m_Ed.m_FrameTimeHistory[i]);
    out.WorstFrameMs = worst;
    const char* toolName =
        m_Ed.m_HandTool                       ? "Hand"      :
        m_Ed.m_GizmoOp == GizmoOp::Translate  ? "Move"      :
        m_Ed.m_GizmoOp == GizmoOp::Rotate     ? "Rotate"    :
        m_Ed.m_GizmoOp == GizmoOp::Scale      ? "Scale"     :
        m_Ed.m_GizmoOp == GizmoOp::Universal  ? "Transform" : "Rect";
    snprintf(out.ToolName, sizeof(out.ToolName), "%s", toolName);
    snprintf(out.ScenePath, sizeof(out.ScenePath), "%s", m_Ed.m_CurrentScenePath.c_str());
    out.BuildWarning[0] = '\0';
#if !defined(NDEBUG)
    snprintf(out.BuildWarning, sizeof(out.BuildWarning), "%s", TARTARUS_BUILD_CONFIG);
#endif
    snprintf(out.HitchBreakdown, sizeof(out.HitchBreakdown), "%s", m_Ed.m_HitchBreakdown.c_str());
}

void ToolbarPanel::StatusBarAction(World& world, Camera& editorCamera, int action) {
    switch (action) {
        case EditorModuleStatusBarAction_OpenStats: EditorSettings::Get().SceneShowStats = true; EditorSettings::Save(); break;
        case EditorModuleStatusBarAction_ShowSceneInFolder:
            if (!m_Ed.m_CurrentScenePath.empty()) OsShell::ShowInFolder(m_Ed.m_CurrentScenePath);
            break;
        case EditorModuleStatusBarAction_UnlockView: m_Ed.SetLockViewToSelection(false); break;
        case EditorModuleStatusBarAction_FrameSelection: m_Ed.FocusOnSelection(world, editorCamera); break;
        case EditorModuleStatusBarAction_ToggleHandTool: m_Ed.SetHandToolActive(!m_Ed.m_HandTool); break;
        default: break;
    }
}

// Unity-style Undo History: every recorded change, oldest to newest, with the current position
// highlighted. Clicking any entry jumps straight there via JumpToUndoEntry/JumpToRedoEntry -
// each step is still a single full-snapshot load (see PushUndo's own comment), not incremental
// command replay, so jumping several steps at once stays cheap regardless of distance.
//
// The HUD window itself — the bottom-right pin, the height ceiling, the contrast-adaptive tint —
// moved into TartarusEditor.dll (EditorModuleHistory.cpp, issue #229 API v15). These three are
// the host half the module reaches back through EditorModuleHostAPI.

// The click-to-jump rows, drawn host-side into the module's window between its heading Separator
// and its End. The undo/redo stacks, World& and AssetLibrary& never cross the DLL boundary.
void ToolbarPanel::DrawHistoryListBody(World& world, AssetLibrary& assets) {
    if (m_Ed.m_UndoStack.empty() && m_Ed.m_RedoStack.empty()) {
        ImGui::TextDisabled("No changes yet.");
        return;
    }

    for (size_t k = 0; k < m_Ed.m_UndoStack.size(); ++k) {
        ImGui::PushID((int)k);
        // Q6/Phase 6 item 6 — a selection-change row reads as secondary (dimmed, cursor glyph)
        // next to a real edit, without hiding it: the panel must list every step, selection
        // included, so Ctrl+Z's press count always matches what's shown here.
        const bool selOnly = m_Ed.m_UndoStack[k].SelectionOnly;
        if (selOnly) ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
        const std::string label = (selOnly ? std::string(ICON_FA_ARROW_POINTER "  ") : std::string()) + m_Ed.m_UndoStack[k].Label;
        bool clicked = ImGui::Selectable(label.c_str());
        if (selOnly) ImGui::PopStyleColor();
        if (clicked) m_Ed.JumpToUndoEntry(world, assets, k);
        ImGui::PopID();
    }

    ImGui::PushStyleColor(ImGuiCol_Text, EditorTheme::Warning);
    ImGui::Selectable(ICON_FA_LOCATION_DOT "  Current", true);
    ImGui::PopStyleColor();
    if (ImGui::IsItemHovered()) EditorUI::SetTooltip("Where you are right now");

    // Newest-future-first won't read naturally, so this walks the redo stack back-to-front
    // (Redo() always consumes from .back()) to show it oldest-to-newest like everything above.
    for (size_t idx = m_Ed.m_RedoStack.size(); idx-- > 0;) {
        ImGui::PushID((int)(100000 + idx)); // distinct ID range from the undo rows above
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
        bool clicked = ImGui::Selectable(m_Ed.m_RedoStack[idx].Label.c_str());
        ImGui::PopStyleColor();
        if (clicked) m_Ed.JumpToRedoEntry(world, assets, idx);
        ImGui::PopID();
    }
}

float ToolbarPanel::ToolbarHeightPx() const { return kToolbarHeight * m_Ed.m_UIScale; }
float ToolbarPanel::MainToolbarHeightPx() const { return std::floor(kMainToolbarHeight * m_Ed.m_UIScale); }
float ToolbarPanel::StatusBarHeightPx() const { return kStatusBarHeight * m_Ed.m_UIScale; }

// The toolbar strip + its menu bar + the window min/max/close controls moved into
// TartarusEditor.dll (EditorModuleToolbar.cpp, issue #229). What stays here is the deep host
// logic behind the menus — scene load/save, camera framing, the capture options popup — exposed
// to the module through EditorModuleHostAPI (API v4) as the four Draw*Body methods below.
// DrawAddEntityItems (EditorLayer_Hierarchy.cpp) is the fifth; the Shift+A quick-add popup and
// the Hierarchy's context menu call it too. The play/stop button, viewport status bar and
// History HUD further down this file are still host-drawn (a later #229 pass).

// The Edit menu: the commands every editor puts there, each one already a shortcut elsewhere.
void ToolbarPanel::DrawEditMenuBody(World& world, AssetLibrary& assets) {
    const bool sel = m_Ed.HasAnySelection();
    if (ImGui::MenuItem(ICON_FA_ROTATE_LEFT "  Undo", KEY_HINT("editor.undo"), false, !m_Ed.m_UndoStack.empty())) m_Ed.Undo(world, assets);
    if (ImGui::MenuItem(ICON_FA_ROTATE_RIGHT "  Redo", KEY_HINT("editor.redo"), false, !m_Ed.m_RedoStack.empty())) m_Ed.Redo(world, assets);
    ImGui::Separator();
    if (ImGui::MenuItem(ICON_FA_COPY "  Copy", KEY_HINT("edit.copy"), false, sel)) m_Ed.CopySelection(world);
    if (ImGui::MenuItem(ICON_FA_PASTE "  Paste", KEY_HINT("edit.paste"))) m_Ed.PasteClipboard(world, assets);
    if (ImGui::MenuItem(ICON_FA_CLONE "  Duplicate", KEY_HINT("edit.duplicate"), false, sel)) m_Ed.DuplicateSelection(world, assets);
    if (ImGui::MenuItem(ICON_FA_TRASH "  Delete", KEY_HINT("edit.delete"), false, sel)) m_Ed.DeleteSelection(world);
    ImGui::Separator();
    if (ImGui::MenuItem(ICON_FA_OBJECT_GROUP "  Select All", KEY_HINT("edit.selectAll"))) m_Ed.SelectAllEntities(world);
    ImGui::Separator();
    if (ImGui::MenuItem(ICON_FA_SLIDERS "  Preferences...", KEY_HINT("editor.preferences"))) m_Ed.OpenPreferences();
    if (ImGui::MenuItem(ICON_FA_GEAR "  Project Settings...", KEY_HINT("project.settings"))) m_Ed.OpenProjectSettings();
}

void ToolbarPanel::DrawFileMenuBody(World& world, AssetLibrary& assets) {
            if (ImGui::MenuItem(ICON_FA_FILE "  New Scene", KEY_HINT("editor.newScene"))) {
                m_Ed.RequestNewScene(world, assets);
            }
            ImGui::Separator();
            if (ImGui::MenuItem(ICON_FA_FOLDER_OPEN "  Open...", KEY_HINT("editor.openScene"))) {
                m_Ed.RequestOpenScene(world, assets, FileDialog::OpenFile(
                    "Scene Files\0*.json\0All Files\0*.*\0", m_Ed.m_Window));
            }
            {
                // Scenes that no longer exist are hidden rather than offered and then refused. Worked out when
                // the File menu opens (or the list / open scene changes), not every frame while it is open: each
                // entry cost an exists() stat plus an equivalent() that opens both files.
                struct RecentRow { std::string Path, Name; bool Current = false; };
                static std::vector<RecentRow> s_Recent;
                static std::vector<std::string> s_RecentFrom;
                static std::string s_RecentCurrent;
                const std::vector<std::string>& recentSrc = EditorSettings::Get().RecentScenes;
                if (ImGui::IsWindowAppearing() || recentSrc != s_RecentFrom || m_Ed.m_CurrentScenePath != s_RecentCurrent) {
                    s_RecentFrom = recentSrc;
                    s_RecentCurrent = m_Ed.m_CurrentScenePath;
                    s_Recent.clear();
                    std::error_code ec;
                    for (const std::string& p : recentSrc) {
                        if (!std::filesystem::exists(p, ec)) continue;
                        s_Recent.push_back({p, std::filesystem::path(p).filename().string(),
                                            std::filesystem::equivalent(p, m_Ed.m_CurrentScenePath, ec)});
                    }
                }
                // The click is acted on after the loop: opening a scene changes RecentScenes (and so s_Recent).
                std::string toOpen;
                if (ImGui::BeginMenu(ICON_FA_CLOCK_ROTATE_LEFT "  Open Recent", !s_Recent.empty() && !m_Ed.m_InPlayMode)) {
                    for (size_t i = 0; i < s_Recent.size(); ++i) {
                        const RecentRow& row = s_Recent[i];
                        ImGui::PushID((int)i);
                        if (ImGui::MenuItem(row.Name.c_str(), nullptr, row.Current) && !row.Current) toOpen = row.Path;
                        if (ImGui::IsItemHovered()) EditorUI::SetTooltip("%s", row.Path.c_str());
                        ImGui::PopID();
                    }
                    ImGui::EndMenu();
                }
                if (!toOpen.empty()) m_Ed.RequestOpenScene(world, assets, toOpen);
                if (m_Ed.m_InPlayMode && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                    EditorUI::SetTooltip("Stop Play mode to open another scene.");
            }
            // Q12 (Phase 4 / #6) — disabled while Playing rather than left live: a Play-mode edit
            // reverts on Stop anyway (OnEnterPlayMode snapshots the scene), so saving mid-Play
            // would either silently discard that guarantee or persist a state the user never
            // meant to keep. Editing itself stays fully live — this only gates the two ways to
            // write it to disk. AllowWhenDisabled so the "why" tooltip still shows on the greyed
            // item, not just when it's enabled.
            if (ImGui::MenuItem(ICON_FA_FLOPPY_DISK "  Save", KEY_HINT("editor.save"), false, !m_Ed.m_InPlayMode)) {
                m_Ed.DoSave(world, assets);
            }
            if (m_Ed.m_InPlayMode && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                EditorUI::SetTooltip("Disabled while Playing \xE2\x80\x94 changes here revert on Stop anyway.");
            if (ImGui::MenuItem(ICON_FA_FLOPPY_DISK "  Save As...", KEY_HINT("editor.saveAs"), false, !m_Ed.m_InPlayMode)) {
                m_Ed.DoSaveAs(world, assets);
            }
            if (m_Ed.m_InPlayMode && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                EditorUI::SetTooltip("Disabled while Playing \xE2\x80\x94 changes here revert on Stop anyway.");
            if (ImGui::MenuItem(ICON_FA_ROTATE_LEFT "  Revert Scene", nullptr, false,
                                !m_Ed.m_CurrentScenePath.empty())) {
                m_Ed.RequestRevertScene(world, assets); // #236 R2 — reload from disk, discard edits
            }
            if (ImGui::IsItemHovered())
                EditorUI::SetTooltip("Reload the scene file from disk, discarding unsaved (and in-play) changes.");
            {
                const std::string restartBlocked = m_Ed.RestartBlockedReason();
                if (ImGui::MenuItem(ICON_FA_ROTATE "  Rebuild && Restart", KEY_HINT("editor.rebuildRestart"), false,
                                    restartBlocked.empty()))
                    m_Ed.RequestRebuildRestart();
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                    EditorUI::SetTooltip("%s", restartBlocked.empty()
                        ? "Build the engine, game and editor, then restart on this scene: unsaved edits, selection and Play come back."
                        : restartBlocked.c_str());
            }
            ImGui::Separator();
            {
                std::string cur = std::filesystem::path(m_Ed.m_CurrentScenePath).filename().string();
                if (cur.empty()) cur = "Untitled";
                ImGui::TextDisabled("Current: %s%s", cur.c_str(), m_Ed.m_Dirty ? " (unsaved)" : "");
            }
            if (EditorSettings::Get().AutoSaveEnabled) {
                float remaining = std::max(0.0f, EditorSettings::Get().AutoSaveIntervalMinutes * 60.0f - m_Ed.m_AutoSaveTimer);
                ImGui::TextDisabled("Next auto-save in %.0fs%s", remaining, m_Ed.m_Dirty ? "" : " (nothing to save)");
            }

            ImGui::Separator();
            if (ImGui::BeginMenu(ICON_FA_FILE_IMPORT "  Import")) {
                if (ImGui::MenuItem(ICON_FA_CUBE "  Model...")) {
                    const std::vector<std::string> paths = FileDialog::OpenFiles( // #139 multi-select
                        "3D Models\0*.fbx;*.obj;*.gltf;*.glb\0All Files\0*.*\0", m_Ed.m_Window);
                    // Imports into the library only — doesn't place an instance in the scene.
                    // Drag it from the Asset Browser into the Viewport to place one. #125 — same
                    // pipeline as drag-drop: copied into the project (with its companion files)
                    // and filed into the open Asset Browser folder.
                    m_Ed.EnqueueImports(paths, m_Ed.m_CurrentAssetFolder);
                }
                if (ImGui::IsItemHovered()) EditorUI::SetTooltip("FBX / OBJ / glTF - added to the asset library");
                if (ImGui::MenuItem(ICON_FA_IMAGE "  Texture...")) {
                    const std::vector<std::string> paths = FileDialog::OpenFiles( // #139 multi-select
                        "Images\0*.png;*.jpg;*.jpeg;*.tga;*.bmp\0All Files\0*.*\0", m_Ed.m_Window);
                    m_Ed.EnqueueImports(paths, m_Ed.m_CurrentAssetFolder); // #125
                }
                if (ImGui::IsItemHovered()) EditorUI::SetTooltip("PNG / JPG / TGA / BMP");
                if (ImGui::MenuItem(ICON_FA_MUSIC "  Sound...")) {
                    const std::vector<std::string> paths = FileDialog::OpenFiles( // #139 multi-select
                        "Audio\0*.wav;*.mp3;*.ogg;*.flac\0All Files\0*.*\0", m_Ed.m_Window);
                    m_Ed.EnqueueImports(paths, m_Ed.m_CurrentAssetFolder); // #125
                }
                if (ImGui::IsItemHovered()) EditorUI::SetTooltip("WAV / MP3 / OGG / FLAC");
                ImGui::EndMenu();
            }
            // Scenes and prefabs are upgraded to the current file format when they are loaded, but stay as they
            // were on disk until saved: this re-saves the whole project's in one pass (the same function as
            // --upgrade-assets). Not while there are unsaved edits or Play is running: the open scene's file may be
            // among the ones rewritten.
            if (ImGui::MenuItem(ICON_FA_FILE_CIRCLE_CHECK "  Upgrade Scenes && Prefabs", nullptr, false,
                                !m_Ed.m_InPlayMode && !m_Ed.m_Dirty)) {
                const SceneMigration::UpgradeReport r = SceneMigration::UpgradeProject(ProjectPaths::Root());
                SceneSerializer::ClearPrefabPristineCache();
                const std::string summary = std::to_string(r.Upgraded) + " upgraded, " + std::to_string(r.AlreadyCurrent) +
                    " already current, " + std::to_string(r.TooNew) + " newer than this build, " + std::to_string(r.Failed) + " failed";
                if (r.Failed || r.TooNew) Log::Warn("Upgrade Scenes & Prefabs: " + summary + ".");
                else Log::Info("Upgrade Scenes & Prefabs: " + summary + ".");
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                EditorUI::SetTooltip("Re-save every scene and prefab of the project in the current file format (older ones upgrade when loaded anyway).");
            ImGui::Separator();
            if (ImGui::MenuItem(ICON_FA_CODE "  Rebuild Editor Module", nullptr, false,
                                EditorModuleBuild::CanRebuild() && !EditorModuleBuild::Running()))
                EditorModuleBuild::Start();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                EditorUI::SetTooltip("%s", EditorModuleBuild::CanRebuild()
                    ? "Compiles TartarusEditor; the running editor hot reloads it."
                    : EditorModuleBuild::RebuildUnavailableReason().c_str());
            // Same path as the window's close button, so unsaved changes still prompt first.
            if (ImGui::MenuItem(ICON_FA_RIGHT_FROM_BRACKET "  Exit", "Alt+F4") && m_Ed.m_Window)
                glfwSetWindowShouldClose(m_Ed.m_Window, GLFW_TRUE);
}

void ToolbarPanel::DrawViewMenuBody(World& world, Camera& editorCamera) {
            if (ImGui::MenuItem(ICON_FA_MAGNIFYING_GLASS_PLUS "  Frame Selected", "F", false, m_Ed.HasAnySelection())) {
                m_Ed.FocusOnSelection(world, editorCamera);
            }
            if (ImGui::MenuItem(ICON_FA_MAGNIFYING_GLASS "  Frame All")) {
                m_Ed.FrameSceneBounds(world, editorCamera);
            }

            EditorUIPrimitives::SectionHeader("Selection");
            if (ImGui::MenuItem(ICON_FA_ARROW_LEFT "  Selection Back", KEY_HINT("select.historyBack"), false, m_Ed.CanSelectionHistoryBack()))
                m_Ed.SelectionHistoryBack(world);
            if (ImGui::MenuItem(ICON_FA_ARROW_RIGHT "  Selection Forward", KEY_HINT("select.historyForward"), false, m_Ed.CanSelectionHistoryForward()))
                m_Ed.SelectionHistoryForward(world);

            // #4 item 7 — Draw mode moved out: it has its own viewport control (the left tool
            // palette's draw-mode icon, DrawToolPalette in EditorLayer_ToolPalette.cpp), so this
            // menu copy was a live duplicate. Grid lives only there too (#148) — the menu keeps
            // just the toggles that have no viewport-control home.
            EditorUIPrimitives::SectionHeader("Options");
            ImGui::MenuItem(EDITOR_ICON_TOGGLE_GIZMOS "  Transform Gizmo", nullptr, &m_Ed.m_ShowGizmos);
            ImGui::MenuItem(ICON_FA_CROSSHAIRS "  Frame on Select", nullptr, &m_Ed.m_FrameOnSelect);
            if (ImGui::IsItemHovered()) EditorUI::SetTooltip("Move the camera to frame each object as you select it.");

            if (ImGui::MenuItem(EDITOR_ICON_ORTHOGRAPHIC "  Orthographic", "5", editorCamera.Orthographic)) {
                m_Ed.ToggleOrthographic(world, editorCamera);
            }

            // #4 item 7 — Camera sliders (FOV/Fly speed/Near/Far) moved to Preferences > Viewport
            // > Camera, the only home they didn't already have; the persisted fields are unchanged
            // (EditorSettings::SceneCameraFov etc.), so existing editor_prefs.json values carry over.

            EditorUIPrimitives::SectionHeader("Snap to view");
            if (ImGui::MenuItem("  Iso", "0")) {
                m_Ed.SnapToView(world, editorCamera, -45.0f, -35.264f, true);
            }
            if (ImGui::MenuItem("  Front", "1")) m_Ed.SnapToView(world, editorCamera, -90.0f, 0.0f, true);
            if (ImGui::MenuItem("  Back", "Ctrl+1")) m_Ed.SnapToView(world, editorCamera, 90.0f, 0.0f, true);
            if (ImGui::MenuItem("  Right", "3")) m_Ed.SnapToView(world, editorCamera, 180.0f, 0.0f, true);
            if (ImGui::MenuItem("  Left", "Ctrl+3")) m_Ed.SnapToView(world, editorCamera, 0.0f, 0.0f, true);
            if (ImGui::MenuItem("  Top", "7")) m_Ed.SnapToView(world, editorCamera, -90.0f, -89.9f, true);
            if (ImGui::MenuItem("  Bottom", "Ctrl+7")) m_Ed.SnapToView(world, editorCamera, -90.0f, 89.9f, true);
}

void ToolbarPanel::DrawWindowMenuBody() {
            // #4 item 5 — every dockable surface listed here, not just the ones without their own
            // toolbar toggle. Scene and Game get entries too (audit's explicit ask), even though
            // Scene can never be closed and Game's toggle round-trips through main.cpp (it owns
            // GameViewPanel, not this class) via SetGameViewOpenState/ConsumeGameViewOpenRequest.
            bool sceneAlwaysOpen = true;
            ImGui::MenuItem(ICON_FA_CUBE "  Scene", nullptr, &sceneAlwaysOpen, false);
            // IsItemHovered() ignores disabled items by default (AllowWhenDisabled) — without this
            // flag the tooltip below never fires, since this MenuItem is always disabled (#69 QA).
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                EditorUI::SetTooltip("Always open — the core viewport can't be closed.");
            {
                bool gameOpen = m_Ed.m_GameViewOpenCached;
                if (ImGui::MenuItem(ICON_FA_GAMEPAD "  Game", nullptr, &gameOpen))
                    m_Ed.m_GameViewOpenRequest = gameOpen ? 1 : 0;
            }
            ImGui::MenuItem(ICON_FA_LIST "  Hierarchy", nullptr, &m_Ed.m_ShowHierarchy);
            ImGui::MenuItem(ICON_FA_SLIDERS "  Inspector", nullptr, &m_Ed.m_ShowInspector);
            ImGui::MenuItem(ICON_FA_FOLDER_OPEN "  Assets", nullptr, &m_Ed.m_ShowAssetBrowser);
            if (ImGui::MenuItem(ICON_FA_BOX_ARCHIVE "  Asset Library", nullptr, &EditorSettings::Get().ShowAssetLibrary))
                EditorSettings::Save();
            if (ImGui::IsItemHovered())
                EditorUI::SetTooltip("Browse an asset collection outside the project and import packs from it.");
            ImGui::MenuItem(ICON_FA_LIGHTBULB "  Lighting", nullptr, &m_Ed.m_ShowLighting);
            if (ImGui::IsItemHovered())
                EditorUI::SetTooltip("Environment (sky / ambient), post-processing (exposure / tone map) and shadow settings in one place.");
            {
                bool consoleOpen = EditorModuleHost::ConsoleState().Visible;
                if (ImGui::MenuItem(ICON_FA_TERMINAL "  Console", nullptr, &consoleOpen))
                    EditorModuleHost::ConsoleState().Visible = consoleOpen;
            }
            if (ImGui::MenuItem(ICON_FA_CHART_SIMPLE "  Statistics", nullptr, &EditorSettings::Get().SceneShowStats))
                EditorSettings::Save();
            ImGui::MenuItem(ICON_FA_CLOCK_ROTATE_LEFT "  History", nullptr, &m_Ed.m_ShowHistory);
            ImGui::Separator();
            if (ImGui::MenuItem(ICON_FA_HEADPHONES "  Sound Test", nullptr, &EditorSettings::Get().ShowSoundTestPanel))
                EditorSettings::Save();
            if (ImGui::IsItemHovered())
                EditorUI::SetTooltip("Audition the sound events: A/B/C variants and ratings, distance, walls, environment, bus meters.");
            if (ImGui::MenuItem(ICON_FA_CUBES "  Physics Debug", nullptr, &EditorSettings::Get().ShowPhysicsPanel))
                EditorSettings::Save();
            if (ImGui::IsItemHovered())
                EditorUI::SetTooltip("Live sim stats, visual debug-draw channels, slow-mo / break-on, body + joint + event inspectors (#185).");
            if (ImGui::MenuItem(ICON_FA_GAUGE_HIGH "  Physics HUD overlay", nullptr, &EditorSettings::Get().PhysicsHudOverlay))
                EditorSettings::Save();
            if (ImGui::IsItemHovered())
                EditorUI::SetTooltip("Corner text overlay on the Scene viewport while playing.");
            ImGui::Separator();
            // Console, Statistics, History and every panel above also keep their existing toolbar
            // toggle (#148) — the menu entry is a second, discoverable path to the same state, not
            // a replacement. The engine mark lives in Preferences ▸ Viewport. Project Settings
            // moved to its own menu-bar item beside Preferences (it's a settings window, not a
            // dock panel).
            if (ImGui::MenuItem(ICON_FA_WINDOW_RESTORE "  Reset Layout")) {
                m_Ed.m_ResetLayoutRequested = true;
            }
}

void ToolbarPanel::DrawGridSnapPopupBody() {
    auto& gs = EditorSettings::Get();
    ImGui::PushItemWidth(120.0f * m_Ed.m_UIScale);

    ImGui::TextDisabled("GRID");
    // #4 item 4 — "Show grid" everywhere this toggle appears (Preferences > Viewport, the Gizmos
    // popover below, and here) instead of three different labels for the same m_ShowGrid bool.
    bool showGrid = m_Ed.m_ShowGrid;
    if (EditorUIPrimitives::Checkbox("Show grid", &showGrid)) m_Ed.m_ShowGrid = showGrid;
    // EditorUI::SliderFloat's out-param is needed — a bare IsItemDeactivatedAfterEdit() after the
    // call only ever sees the trailing number box, so releasing a track drag wouldn't save.
    {
        bool committed = false;
        EditorUI::SliderFloat("Cell size", &gs.GridMinorSpacing, 0.05f, 50.0f, "%.2f m",
                              ImGuiSliderFlags_Logarithmic, nullptr, &committed);
        if (committed) EditorSettings::Save();
    }
    if (ImGui::IsItemHovered())
        EditorUI::SetTooltip("World units between minor grid lines.\nAlso the step used when snapping a dropped object to the ground grid.");
    {
        bool committed = false;
        EditorUI::SliderInt("Major every", &gs.GridMajorEvery, 2, 100, "%d cells",
                            0, nullptr, &committed);
        if (committed) EditorSettings::Save();
    }

    ImGui::Separator();
    ImGui::TextDisabled("SNAP  (hold Ctrl while dragging to invert)");
    bool snap = m_Ed.m_GridSnapEnabled;
    if (EditorUIPrimitives::Checkbox("Snap enabled", &snap)) m_Ed.m_GridSnapEnabled = snap;
    ImGui::BeginDisabled(!m_Ed.m_GridSnapEnabled);
    // #4 item 4 — same vocabulary as Preferences > Grid & Snapping's sliders (same three fields).
    EditorUI::SliderFloat("Move snap",   &m_Ed.m_SnapTranslation, 0.001f, 100.0f, "%.3f m", ImGuiSliderFlags_Logarithmic);
    EditorUI::SliderFloat("Rotate snap", &m_Ed.m_SnapRotationDeg, 0.1f,   180.0f, "%.1f deg");
    EditorUI::SliderFloat("Scale snap",  &m_Ed.m_SnapScale,       0.001f, 10.0f,  "%.3f",   ImGuiSliderFlags_Logarithmic);
    ImGui::EndDisabled();

    if (EditorUIPrimitives::SecondaryButton("Match Move snap to grid")) m_Ed.m_SnapTranslation = gs.GridMinorSpacing;
    if (ImGui::IsItemHovered())
        EditorUI::SetTooltip("Set the gizmo Move increment equal to the grid cell size.");

    ImGui::Separator();
    ImGui::TextDisabled("SURFACE  (hold Shift while dragging to invert)");
    EditorUIPrimitives::Checkbox("Snap to surface under cursor", &m_Ed.m_SurfaceSnap);
    if (ImGui::IsItemHovered())
        EditorUI::SetTooltip("While dragging the Move gizmo, drop the object where the cursor\nray meets another object's surface instead of following the axis.");
    ImGui::BeginDisabled(!m_Ed.m_SurfaceSnap);
    EditorUIPrimitives::Checkbox("Align to surface normal", &m_Ed.m_SurfaceSnapAlign);
    if (ImGui::IsItemHovered())
        EditorUI::SetTooltip("Also orient the object's up axis to the face it lands on.");
    ImGui::EndDisabled();

    ImGui::Separator();
    ImGui::TextDisabled("MODULAR KITS  (hold Shift while dragging to invert)");
    EditorUIPrimitives::Checkbox("Snap kit pieces together", &m_Ed.m_ModularSnap);
    if (ImGui::IsItemHovered())
        EditorUI::SetTooltip("Walls, floors and other pieces of a modular pack (asset_library.json \"kits\")\n"
                             "sit flush against their neighbours and on the kit grid when moved or dropped,\n"
                             "and turn in quarter turns.");

    ImGui::PopItemWidth();
}

void ToolbarPanel::DrawGizmosPopupBody() {
    EditorUIPrimitives::Checkbox("Gizmos", &m_Ed.m_GizmosMasterVisible);
    if (ImGui::IsItemHovered())
        EditorUI::SetTooltip("Master switch for every viewport gizmo and icon below.\nThe nav cube and selection outline are unaffected.");
    ImGui::Separator();

    ImGui::BeginDisabled(!m_Ed.m_GizmosMasterVisible);
    // #4 item 4 — "Show transform gizmo" everywhere this checkbox appears, matching Preferences >
    // Viewport (the View menu's "Transform Gizmo" MenuItem keeps menu-style title case — a MenuItem
    // reads as a noun, a Checkbox as a sentence, so that's a genuine format difference, not the
    // same three-different-labels problem this pass is fixing).
    EditorUIPrimitives::Checkbox("Show transform gizmo", &m_Ed.m_ShowGizmos);
    EditorSettings& gp = EditorSettings::Get();
    // One saved toggle row: the checkbox, its tooltip, and the Save on change.
    auto pref = [&](const char* label, bool& value, const char* tip) {
        bool v = value;
        if (EditorUIPrimitives::Checkbox(label, &v)) {
            value = v;
            EditorSettings::Save();
        }
        if (tip && ImGui::IsItemHovered()) EditorUI::SetTooltip("%s", tip);
    };

    EditorUIPrimitives::SectionHeader("Icons");
    {
        static const char* kIconModes[] = {"All", "Lights", "None"};
        int mode = std::clamp(gp.EntityIconsMode, 0, 2);
        ImGui::SetNextItemWidth(160.0f * m_Ed.m_UIScale);
        if (ImGui::Combo("##EntityIconsMode", &mode, kIconModes, IM_ARRAYSIZE(kIconModes))) {
            gp.EntityIconsMode = mode;
            EditorSettings::Save();
        }
        if (ImGui::IsItemHovered())
            EditorUI::SetTooltip("Which billboard markers the Scene view shows. A selected object always keeps its icon.");
        pref("Through walls", gp.EntityIconsThroughWalls,
             "Icons behind geometry stay visible, dimmed. Off hides them.");
    }

    EditorUIPrimitives::SectionHeader("Shapes");
    pref("Light gizmos", gp.ShowLightGizmos, "Range spheres and spot cones drawn from each light.");
    if (gp.ShowLightGizmos) pref("Selected lights only", gp.LightGizmoSelectedOnly, nullptr);
    pref("Colliders", gp.ShowColliders, "Wireframe of every Collider's shape (#185), edit and Play mode.");
    if (gp.ShowColliders) pref("Selected colliders only", gp.CollidersSelectedOnly, nullptr);
    pref("Decals", gp.ShowDecalGizmos, "The projection box of each decal.");
    pref("Reflection probes", gp.ShowProbeGizmos, "The influence box of each reflection probe.");
    pref("Selected only (decals, probes)", gp.VolumeGizmosSelectedOnly,
         "Draw those boxes only for the selected object and its children.");
    ImGui::EndDisabled();

    EditorUIPrimitives::SectionHeader("Debug");

    bool physDbg = EditorSettings::Get().PhysicsDebugInput;
    if (EditorUIPrimitives::Checkbox("Physics debug input", &physDbg)) {
        EditorSettings::Get().PhysicsDebugInput = physDbg;
        EditorSettings::Save();
    }
    if (ImGui::IsItemHovered())
        EditorUI::SetTooltip("While playing (Game view focused): right-click = gravity-gun grab,\nleft-click = launch / raycast-shove, G = shockwave at the Player (#185).");

    {
        unsigned& ddf = EditorSettings::Get().PhysicsDebugDrawFlags;
        bool anyDraw = ddf != 0u;
        if (EditorUIPrimitives::Checkbox("Physics debug draw", &anyDraw)) {
            // Toggle a sensible default bundle; the Physics panel has the per-channel toggles.
            ddf = anyDraw ? (PhysicsWorld::PDD_Contacts | PhysicsWorld::PDD_Raycasts |
                             PhysicsWorld::PDD_Velocity) : 0u;
            EditorSettings::Save();
        }
        if (ImGui::IsItemHovered())
            EditorUI::SetTooltip("Contact sparks, raycasts and velocity arrows in the Scene viewport.\nWindow \xE2\x96\xB8 Physics has the individual channels + a slow-mo slider.");
        ImGui::SameLine();
        if (EditorUIPrimitives::SecondaryButton("Panel\xE2\x80\xA6")) {
            EditorSettings::Get().ShowPhysicsPanel = true;
            EditorSettings::Save();
        }
    }

    ImGui::Separator();
    EditorUIPrimitives::Checkbox("Show grid", &m_Ed.m_ShowGrid); // independent of the master switch, like Unity's grid
    ImGui::Spacing();
    if (EditorUIPrimitives::SecondaryButton("Restore clean view")) {
        // Back to the clean defaults; the live copies of the grid / gizmo toggles follow the prefs.
        gp.ResetViewDefaults();
        m_Ed.m_ShowGrid = gp.ViewShowGrid;
        m_Ed.m_ShowGizmos = gp.ViewShowGizmo;
        m_Ed.m_GizmosMasterVisible = true;
        EditorSettings::Save();
    }
    if (ImGui::IsItemHovered())
        EditorUI::SetTooltip("Put the Scene view's gizmos, icons, grid and overlays back to the clean defaults.");

    // --- Layers (#236 A1) -------------------------------------------------------------
    // Per-layer Scene-viewport visibility (eye) + pick-lock (padlock), plus rename for the
    // seven authorable slots. Visibility/lock masks are per-user (EditorSettings); the slot
    // names are project content (LayerRegistry / project/layers.json).
    ImGui::Separator();
    if (EditorUIPrimitives::Foldout("Layers")) {
        EditorSettings& s = EditorSettings::Get();
        for (int i = 0; i < LayerRegistry::kCount; ++i) {
            if (!LayerRegistry::IsListed(i)) continue; // #150: 32 slots; show Default + named ones
            ImGui::PushID(i);
            const unsigned bit = 1u << i;

            bool vis = (s.LayerVisibleMask & bit) != 0;
            if (EditorUIPrimitives::Checkbox("##vis", &vis)) {
                if (vis) s.LayerVisibleMask |= bit; else s.LayerVisibleMask &= ~bit;
                EditorSettings::Save();
            }
            if (ImGui::IsItemHovered()) EditorUI::SetTooltip("Show this layer in the Scene viewport.\nHidden layers stay in the scene, the Hierarchy and every save.");

            ImGui::SameLine();
            bool locked = (s.LayerPickLockMask & bit) != 0;
            if (EditorUIPrimitives::Checkbox("##lock", &locked)) {
                if (locked) s.LayerPickLockMask |= bit; else s.LayerPickLockMask &= ~bit;
                EditorSettings::Save();
            }
            if (ImGui::IsItemHovered()) EditorUI::SetTooltip("Lock: objects on this layer can't be clicked in the viewport.\nHierarchy selection still works.");

            ImGui::SameLine();
            // Read-only label here — renaming lives in Project Settings ▸ Tags & Layers (#236 A4),
            // since the slot names are project content, not per-user viewport state.
            ImGui::TextUnformatted(LayerRegistry::DisplayName(i).c_str());
            ImGui::PopID();
        }
        ImGui::TextDisabled("Rename in Project Settings \xE2\x96\xB8 Tags & Layers");
    }
}

