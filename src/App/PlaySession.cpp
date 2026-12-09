#include "App/PlaySession.h"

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

namespace {
// The active entity with component C and a Transform that `keep` accepts, with the lowest Order (no Order: 0); the
// first in creation order among equals. entt::null when there is none.
template <typename C, typename Keep>
entt::entity LowestOrder(const World& world, Keep keep) {
    entt::entity best = entt::null;
    int bestOrder = 0x7fffffff;
    for (auto e : world.Registry.view<const C, const TransformComponent>()) {
        if (world.Registry.all_of<InactiveTag>(e) || !keep(world.Registry.get<const C>(e))) continue;
        const auto* ord = world.Registry.try_get<OrderComponent>(e);
        const int o = ord ? ord->Value : 0;
        if (o < bestOrder) { bestOrder = o; best = e; }
    }
    return best;
}
} // namespace

entt::entity FindFirstPersonController(World& world) {
    return LowestOrder<FirstPersonControllerComponent>(world, [](const FirstPersonControllerComponent&) { return true; });
}

void YawPitchFromWorld(const glm::mat4& m, float& yawDeg, float& pitchDeg) {
    glm::vec3 f = -glm::vec3(m[2]);
    const float len = glm::length(f);
    f = len > 1e-6f ? f / len : glm::vec3(0.0f, 0.0f, -1.0f);
    yawDeg = glm::degrees(std::atan2(f.z, f.x));
    pitchDeg = std::clamp(glm::degrees(std::asin(std::clamp(f.y, -1.0f, 1.0f))), -89.0f, 89.0f);
}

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
    m_Body.Stop(m_Player);
    m_Player = Player{};
    m_Flashlight = Flashlight{};
    // The player's fall is its own game-feel value (the First Person Controller's Gravity,
    // 18 m/s^2 when there's none), not the physics world's Earth gravity.
    m_State.UsesPlayer = false;
    m_State.ControllerEntity = FindFirstPersonController(m_World);
    if (entt::entity ctrl = m_State.ControllerEntity; ctrl != entt::null) {
        m_State.UsesPlayer = true;
        const auto& fp = m_World.Registry.get<FirstPersonControllerComponent>(ctrl);
        m_Player.MoveSpeed = fp.MoveSpeed;
        m_Player.Gravity = -std::abs(fp.Gravity);
        m_Player.SprintSpeed = fp.SprintSpeed;
        m_Player.JumpEnabled = fp.JumpEnabled;
        m_Player.JumpSpeed = fp.JumpSpeed;
        m_Player.JumpBufferTime = fp.JumpBufferTime;
        m_Player.CoyoteTime = fp.CoyoteTime;
        m_Player.GroundAccelTime = fp.GroundAccelTime;
        m_Player.GroundDecelTime = fp.GroundDecelTime;
        if (Env::IsSet(Env::Var::GroundAccel)) { // TARTARUS_GROUND_ACCEL=accel,decel: the A/B recordings
            const std::string times = Env::Str(Env::Var::GroundAccel);
            char* rest = nullptr;
            const float accelS = std::strtof(times.c_str(), &rest);
            const float decelS = rest && *rest == ',' ? std::strtof(rest + 1, nullptr) : 0.0f;
            if (accelS > 0.0f && decelS > 0.0f) {
                m_Player.GroundAccelTime = accelS;
                m_Player.GroundDecelTime = decelS;
            }
        }
        m_Player.AirAccelTime = fp.AirAccelTime;
        m_Player.DoorwayAssist = fp.DoorwayAssist;
        m_Player.DoorwayAssistMaxAngle = fp.DoorwayAssistMaxAngle;
        m_Player.EyeHeight = fp.EyeHeight;
        m_Player.Size = glm::vec3(fp.CapsuleRadius * 2.0f, std::max(fp.CapsuleHeight, fp.CapsuleRadius * 2.0f + 0.1f),
                                fp.CapsuleRadius * 2.0f);
        m_Player.MouseSensitivity = fp.MouseSensitivity;
        m_Player.InvertY = fp.InvertY;
        m_Player.KillY = fp.KillY;
        m_Player.CrouchHeight = fp.CrouchHeight;
        m_Player.CrouchSpeedMultiplier = fp.CrouchSpeed;
        m_Player.BaseFov = fp.VerticalFov();
        m_Player.Cam.Fov = m_Player.BaseFov;
        m_Player.FacingTurnTime = fp.FacingTurnTime;
        m_Player.FacingTurnRate = fp.FacingTurnRate;
        m_Player.View.Config = fp.Camera;
        m_Player.View.SetThirdPerson(fp.Camera.ThirdPersonAllowed && fp.Camera.StartInThirdPerson);
        m_Player.View.Snap();
        const glm::mat4 spawn = m_World.ComposeWorldTransform(ctrl);
        m_Player.RespawnFeet = glm::vec3(spawn[3]);
        m_Player.Feet = m_Player.RespawnFeet;
        m_Player.Pivot = m_Player.RespawnFeet + glm::vec3(0.0f, m_Player.EyeHeight, 0.0f);
        m_Player.Cam.Position = m_Player.Pivot;
        YawPitchFromWorld(spawn, m_Player.Cam.Yaw, m_Player.Cam.Pitch);
        m_Player.FacingYaw = WrapDegrees(m_Player.Cam.Yaw);
        // The body (Quantum, animated) when its assets are here; without them the player stays the bodiless walker.
        std::string why;
        if (!Env::IsSet(Env::Var::NoPlayerBody) && !m_Body.Start(m_World, m_Assets, m_Player, &why))
            Log::Info("Play: no player body (" + why + ")");
        const std::string armsView = Env::Str(Env::Var::FpArmsView, "body");
        m_Body.ArmsView = armsView == "rig" ? PlayerBody::ArmsViewMode::Rig
                        : armsView == "both" ? PlayerBody::ArmsViewMode::Both : PlayerBody::ArmsViewMode::Body;
    } else {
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
