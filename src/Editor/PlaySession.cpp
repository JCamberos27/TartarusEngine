#include "PlaySession.h"

#include "App/PlayStart.h"

#include "App/LaunchOptions.h"
#include "Core/Env.h"
#include "AssetLibrary.h"
#include "Camera.h"
#include "Components.h"
#include "EditorLayer.h"
#include "EditorModuleAPI.h"
#include "Flashlight.h"
#include "GameViewPanel.h"
#include "HotReloadEditorModule.h"
#include "Log.h"
#include "PhysicsWorld.h"
#include "Player.h"
#include "PlayerBody.h"
#include "SkySettings.h"
#include "ProjectSettings.h"
#include "TimeService.h"
#include "Window.h"
#include "World.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <string>

void PlaySession::Start() {
    if (m_State.Playing) return;
    if (m_Editor.InPrefabMode()) m_Editor.ExitPrefabMode(m_World, m_Assets); // #176 - Play runs the scene
    if (EditorModuleHost::ConsoleState().ClearOnPlay) Log::Clear(); // #236 A5
    m_Editor.OnEnterPlayMode(m_World);
    if (Env::Int(Env::Var::TestDaylight, 0) != 0) { // look at bodies and hands at midday: no fog, no night grade
        ApplySkyPreset(m_World.Render.Sky, SkyPreset::ClearDay); // Stop restores the scene's own settings (the snapshot)
        m_World.Render.Sky.SkyIntensity = 1.0f;
        m_World.Render.ExposureEV = 0.0f;
        m_World.Render.VolumetricEnabled = false;
        for (auto [e, light] : m_World.Registry.view<LightComponent>().each()) // the night's moon, lit as the sun
            if (light.Kind == LightComponent::Type::Directional) {
                light.Color = glm::vec3(1.0f, 0.95f, 0.85f);
                light.Intensity = 5.0f;
            }
        Log::Info("Play at midday (TARTARUS_TEST_DAYLIGHT).");
    }
    m_Assets.BeginPlayScope(); // Stop forgets what Play loads (OnExitPlayMode)
    Time::SetTimeScale(ProjectSettings::Time().TimeScale); // #144 - each run starts from the project's scale
    m_State.ErrPauseSeen = Log::CountOf(LogLevel::Error); // ignore errors that predate this run
    m_State.Playing = true;
    m_State.Maximized = false;
    m_State.EditorUIVisible = true;
    m_State.GameInputEngaged = false;
    m_Editor.RequestGameTabFocus(); // show what you just started
    // #165 - pick what Play runs: a First Person Controller entity (spawn there, with its
    // settings), else the view from the editor camera so Play inspects what you were just working on.
    // The editor camera is left where it is — the Scene tab stays usable during play.
    // The player at the scene's First Person Controller, with its settings and body (App/PlayStart.h).
    m_State.ControllerEntity = SpawnPlayer(m_World, m_Assets, m_Player, m_Flashlight, m_Body);
    m_State.UsesPlayer = m_State.ControllerEntity != entt::null;
    if (!m_State.UsesPlayer) {
        m_Player.Cam.Position = m_EditorCamera.Position;
        m_Player.Cam.Yaw = m_EditorCamera.Yaw;
        m_Player.Cam.Pitch = m_EditorCamera.Pitch;
    }
    m_Window.SetCursorLocked(false); // click the Game view to take control
}

void PlaySession::Stop() {
    if (!m_State.Playing) return;
    m_Body.Stop(m_Player);
    m_Editor.OnExitPlayMode(m_World, m_Assets);
    m_State.Playing = false;
    m_State.Paused = false;
    m_State.Maximized = false;
    m_State.EditorUIVisible = true;
    m_State.GameInputEngaged = false;
    m_Editor.RequestSceneTabFocus();
    m_Window.SetCursorLocked(false);
}
