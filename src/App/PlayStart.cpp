#include "App/PlayStart.h"

#include "AssetLibrary.h"
#include "Components.h"
#include "Core/Env.h"
#include "Flashlight.h"
#include "Log.h"
#include "Player.h"
#include "PlayerBody.h"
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

entt::entity SpawnPlayer(World& world, AssetLibrary& assets, Player& player, Flashlight& flashlight, PlayerBody& body) {
    body.Stop(player);
    player = Player{};
    flashlight = Flashlight{};
    // The player's fall is its own game-feel value (the First Person Controller's Gravity,
    // 18 m/s^2 when there's none), not the physics world's Earth gravity.
    const entt::entity ctrl = FindFirstPersonController(world);
    if (ctrl != entt::null) {
        const auto& fp = world.Registry.get<FirstPersonControllerComponent>(ctrl);
        player.MoveSpeed = fp.MoveSpeed;
        player.Gravity = -std::abs(fp.Gravity);
        player.SprintSpeed = fp.SprintSpeed;
        player.JumpEnabled = fp.JumpEnabled;
        player.JumpSpeed = fp.JumpSpeed;
        player.JumpBufferTime = fp.JumpBufferTime;
        player.CoyoteTime = fp.CoyoteTime;
        player.GroundAccelTime = fp.GroundAccelTime;
        player.GroundDecelTime = fp.GroundDecelTime;
        player.GroundMaxAccel = fp.GroundMaxAccel;
        player.GroundMaxBrake = fp.GroundMaxBrake;
        player.GroundMaxCut = fp.GroundMaxCut;
        // TARTARUS_GROUND_ACCEL=accel,decel[,maxAccel,maxBrake,maxCut]: the A/B recordings (times in s, limits in
        // m/s^2, 0 = none; "0.08,0.06,0,0,0" is the old uncapped move).
        if (Env::IsSet(Env::Var::GroundAccel)) {
            const std::string text = Env::Str(Env::Var::GroundAccel);
            float v[5] = {0.0f, 0.0f, -1.0f, -1.0f, -1.0f};
            const char* at = text.c_str();
            for (int i = 0; i < 5 && at && *at; ++i) {
                char* rest = nullptr;
                v[i] = std::strtof(at, &rest);
                at = rest && *rest == ',' ? rest + 1 : nullptr;
            }
            if (v[0] > 0.0f && v[1] > 0.0f) {
                player.GroundAccelTime = v[0];
                player.GroundDecelTime = v[1];
            }
            if (v[2] >= 0.0f) player.GroundMaxAccel = v[2];
            if (v[3] >= 0.0f) player.GroundMaxBrake = v[3];
            if (v[4] >= 0.0f) player.GroundMaxCut = v[4];
        }
        player.AirAccelTime = fp.AirAccelTime;
        player.DoorwayAssist = fp.DoorwayAssist;
        player.DoorwayAssistMaxAngle = fp.DoorwayAssistMaxAngle;
        player.EyeHeight = fp.EyeHeight;
        player.Size = glm::vec3(fp.CapsuleRadius * 2.0f, std::max(fp.CapsuleHeight, fp.CapsuleRadius * 2.0f + 0.1f),
                                fp.CapsuleRadius * 2.0f);
        player.MouseSensitivity = fp.MouseSensitivity;
        player.InvertY = fp.InvertY;
        player.KillY = fp.KillY;
        player.CrouchHeight = fp.CrouchHeight;
        player.CrouchSpeedMultiplier = fp.CrouchSpeed;
        player.BaseFov = fp.VerticalFov();
        player.Cam.Fov = player.BaseFov;
        player.FacingTurnTime = fp.FacingTurnTime;
        player.FacingTurnRate = fp.FacingTurnRate;
        player.View.Config = fp.Camera;
        player.View.SetThirdPerson(fp.Camera.ThirdPersonAllowed && fp.Camera.StartInThirdPerson);
        player.View.Snap();
        const glm::mat4 spawn = world.ComposeWorldTransform(ctrl);
        player.RespawnFeet = glm::vec3(spawn[3]);
        player.Feet = player.RespawnFeet;
        player.Pivot = player.RespawnFeet + glm::vec3(0.0f, player.EyeHeight, 0.0f);
        player.Cam.Position = player.Pivot;
        YawPitchFromWorld(spawn, player.Cam.Yaw, player.Cam.Pitch);
        player.FacingYaw = WrapDegrees(player.Cam.Yaw);
        // The body (Quantum, animated) when its assets are here; without them the player stays the bodiless walker.
        std::string why;
        if (!Env::IsSet(Env::Var::NoPlayerBody) && !body.Start(world, assets, player, &why))
            Log::Info("Play: no player body (" + why + ")");
        const std::string armsView = Env::Str(Env::Var::FpArmsView, "body");
        body.ArmsView = armsView == "rig" ? PlayerBody::ArmsViewMode::Rig
                        : armsView == "both" ? PlayerBody::ArmsViewMode::Both : PlayerBody::ArmsViewMode::Body;
    }
    return ctrl;
}
