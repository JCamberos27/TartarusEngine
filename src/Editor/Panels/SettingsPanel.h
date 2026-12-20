#pragma once
// The Lighting panel and the Settings / Project Settings windows: environment, post-process, shadows, lights, the physical
// sky, preferences. Shared editor state comes from m_Ed.
#include "EditorLayer.h"

struct EditorSettings;

class SettingsPanel {
public:
    explicit SettingsPanel(EditorLayer& ed) : m_Ed(ed) {}
    SettingsPanel(const SettingsPanel&) = delete;
    SettingsPanel& operator=(const SettingsPanel&) = delete;

    EditorLayer& m_Ed; // the shared editor state (selection, scene, undo) and the services every panel uses


    // Lights panel solo/mute (#140 phase 4). main.cpp's per-frame light gather skips a light
    // this returns true for, but only while editing (Play mode always renders every light).
    // Muted lights are always suppressed; if ANY light is soloed, every non-soloed one is too.
    // #182 — keyed by the light's OrderComponent value (stable across undo / Play-Stop / reload,
    // unique since #118), not its entt::entity id, which is recycled whenever the registry is
    // rebuilt and used to move Mute / Solo onto other entities.
    static int LightKey(const World& world, entt::entity e);
    bool IsLightSuppressed(const World& world, entt::entity e) const;

    // Lighting panel (#236 R2) — one place for the environment / post-process / shadow controls
    // that were split between Preferences ▸ Environment and Preferences ▸ Performance. The three
    // section helpers are shared, so Preferences renders the same widgets.
    void DrawLightingPanel(World& world);
    void DrawEnvironmentSettings(World& world, float itemWidth);
    void DrawPhysicalSkySettings(World& world, float itemWidth); // EditorLayer_Sky.cpp
    void DrawPostProcessSettings(World& world, float itemWidth);
    void DrawShadowSettings(World& world, float itemWidth);
    // Live GI (docs/LIVE_GI.md), in development: the scene's switch and quality, and the session's voxel debug view.
    void DrawLiveGISettings(World& world, float itemWidth);
    // Phase 6 item 9 — the Solo/Mute mixer row list. m_SoloLights/m_MutedLights and
    // IsLightSuppressed() (above) predate this UI and were already wired into main.cpp's per-frame
    // light gather; this is the first and only place anything writes to either set.
    void DrawLightsSection(World& world, float itemWidth);
    // Settings window (Ctrl+,) — #4 item 3 merged the old separate Preferences (per-user,
    // editor_prefs.json) and Project Settings (#236 A4; project-scoped, project/settings.json +
    // layers.json) windows into one searchable, dockable window with two category groups. Both
    // groups' bodies are unchanged from their old separate windows — only the shell (Begin/sidebar/
    // End) and the entry points (OpenPreferences/OpenProjectSettings above) are unified.
    void DrawSettingsWindow(World& world);
    void DrawPrefsPerformance(World& world, EditorSettings& prefs, float kw); // category bodies of DrawSettingsWindow
    void DrawPrefsShortcuts();

    void DrawProjectSettingsBody(World& world); // "THIS PROJECT" group's body, called from DrawSettingsWindow

    int m_PrefsCaptureStage = 0;
    Shortcuts::Chord m_PrefsCapturePrefix;
    char m_NewTagBuf[48] = {};
};
