#pragma once
// The editor's toolbars: the main tool palette, play transport, viewport header and action bar, the status bar and the menu
// bodies (File / Edit / View / Window, grid-snap and gizmo popups, the history list).
#include "EditorLayer.h"
#include "EditorModuleAPI.h"

class ToolbarPanel {
public:
    explicit ToolbarPanel(EditorLayer& ed) : m_Ed(ed) {}
    ToolbarPanel(const ToolbarPanel&) = delete;
    ToolbarPanel& operator=(const ToolbarPanel&) = delete;

    EditorLayer& m_Ed; // the shared editor state (selection, scene, undo) and the services every panel uses



    // The floating action bar centered over the Scene/Game viewport — Undo/Redo/Save, the
    // Play/Stop/Pause/Step/Fullscreen transport, and the panel-toggle/notification
    // cluster that used to live in the toolbar's one-click icon row (that row is gone; see
    // EditorModuleToolbar.cpp's file comment). main.cpp calls this every frame, unconditionally.
    // Clicks only raise request flags — main.cpp owns the play/maximize/cursor state itself.
    void DrawViewportActionBar(World& world, AssetLibrary& assets, bool playing, bool maximized, bool paused);
    // The main toolbar row under the menus (EditorLayer_ToolPalette.cpp), Unreal-style: Save,
    // the transform tools, space / pivot, snap and the Tools menu on the left; Play / Pause /
    // Step centred; Stats / Console / History / Preferences on the right. `transport` false hides
    // the Play cluster (prefab mode has its own bar).
    void DrawMainToolbar(World& world, AssetLibrary& assets, bool playing, bool paused, bool transport);
    float MainToolbarHeightPx() const; // the row's height; the dock space starts below it

    // --- Reloadable toolbar module bridge (issue #229) --------------------------------------
    // The top toolbar strip + its dropdown menus + the window min/max/close controls live in
    // TartarusEditor.dll now (EditorModuleToolbar.cpp). The module owns the pinned window, the
    // XP chrome and the icon-row layout; it reaches everything below through EditorModuleHostAPI
    // (bodies in HotReloadEditorModule.cpp). These are public purely for that host-side glue.
    float ToolbarHeightPx() const; // kToolbarHeight * m_UIScale; defined in EditorLayer_Toolbar.cpp
    float StatusBarHeightPx() const; // kStatusBarHeight * m_UIScale (the window-wide status bar)

    // Menu / popup bodies for the module's dropdowns, rendered host-side into the module-begun
    // menu/popup (shared ImGuiContext). Defined in EditorLayer_Toolbar.cpp.
    void DrawFileMenuBody(World& world, AssetLibrary& assets);
    void DrawEditMenuBody(World& world, AssetLibrary& assets);
    void DrawViewMenuBody(World& world, Camera& editorCamera);
    void DrawWindowMenuBody();
    void DrawGridSnapPopupBody(); // #236 — grid spacing + per-op snap increments, opened from the toolbar magnet's caret
    void DrawGizmosPopupBody();   // #236 — master gizmo switch + per-type visibility, opened from the toolbar Gizmos caret

    // --- Reloadable History panel bridge (issue #229) ----------------------------------------
    // DrawHistoryListBody renders the click-to-jump rows into the module's History panel.
    // ShowHistory()/SetShowHistory() (above) carry the toggle.
    void DrawHistoryListBody(World& world, AssetLibrary& assets);                // EditorLayer_Toolbar.cpp
    // --- Console ------------------------------------------------------------------------
    // The panel itself now lives in TartarusEditor.dll (src/Editor/EditorModuleConsole.cpp) so
    // editing it hot-reloads instead of needing an editor restart; main.cpp draws it through
    // editorModule.Draw(). Its visibility, level toggles and filter text moved to the host-owned
    // EditorModuleHost::ConsoleState() (HotReloadEditorModule.h) — host-side so they survive a
    // module reload, and so this class's toolbar button can still toggle the panel. Nothing about
    // the Console needs EditorLayer member state any more.


    // (PushAdaptiveHudText, AsyncLuminanceReadback, SampleTextureLuminance and
    // ContrastForLuminance were here — the async GPU luminance sampling every viewport HUD used
    // to steer its text between white-on-dark and black-on-light. Removed by Defect #54 (Phase
    // 1): every HUD now draws a fixed opaque plate behind fixed light text instead, legible over
    // anything with no runtime GPU readback. See EditorUIPrimitives.h's "Viewport HUD
    // legibility" section.)

    // --- Statistics --------------------------------------------------------------------
    // The compact transparent HUD pinned to the Scene viewport's top-left corner (#149) moved
    // into the reloadable editor module (src/Editor/EditorModuleStats.cpp) so its code
    // hot-reloads while the editor stays open; the host still owns every number it shows and
    // exposes them through EditorModuleHostAPI (see UIScale()/SmoothedFrameMs()/GetRenderStats
    // etc.). main.cpp draws it via editorModule.Draw(), right after this class's Draw().
    // Thin always-on strip along the bottom of the Scene viewport: FPS / ms / draws / tris /
    // scene name / selection count / lock-to-selection / active tool — the at-a-glance surface
    // (#92). The Statistics panel above is the deeper readout. Phase 3 item 5 — genuinely
    // interactive now (used to be ImGuiWindowFlags_NoInputs, pure decoration): the perf cluster
    // opens Statistics, the scene name reveals the file, selection count frames it, and the lock
    // indicator toggles itself off, all in place instead of requiring the Stats panel/menu/
    // shortcut. World&/Camera& are for Frame Selected.
    // The bar itself draws from the editor module (EditorModuleStatusBar.cpp); these are its host half.
    void FillStatusBarState(EditorModuleStatusBarState& out) const;
    void StatusBarAction(World& world, Camera& editorCamera, int action);
    // The actual Play/Stop/Pause/Step/Restore buttons, drawn by DrawViewportActionBar.
    void DrawPlayTransportButtons(bool playing, bool maximized, bool paused);

    // The Scene panel's header strip (EditorLayer_ToolPalette.cpp): the transform tools, space,
    // snap and the Tools dropdown on the left, draw mode / projection / gizmos / grid / camera
    // speed on the right. Drawn at the top of Scene's content, above the image, so nothing
    // floats over the scene; the image fills what's left (and the scene render is sized to it).
    void DrawViewportHeader(World& world, Camera& editorCamera);
    float ViewportHeaderHeight() const;


    bool   m_TransportPlaying = false;         // last DrawViewportActionBar's play state (starts the play clock)
    double m_PlayStartedAt = -1.0;             // ImGui time Play began (the title bar's play clock)
    float  m_TitleTransportW = 0.0f;           // last frame's transport width, to centre it
};
