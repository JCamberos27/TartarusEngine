#include "PlayFrame.h"

#include <cmath>

#include <GLFW/glfw3.h>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include "Camera.h"
#include "Components.h"
#include "EditorSettings.h"
#include "Flashlight.h"
#include "Input.h"
#include "InputMap.h"
#include "LightFlickerSystem.h"
#include "LightSwitch.h"
#include "Openable.h"
#include "PhysicsWorld.h"
#include "PlaySession.h"
#include "Player.h"
#include "Profiler.h"
#include "World.h"

void PlayFrame::Simulate(const PlayFrameInputs& in) {
    // main's names for what the step reads, so the step reads as it did there.
    World& world = *in.world;
    Player& player = *in.player;
    Flashlight& flashlight = *in.flashlight;
    const float gameDt = in.gameDt;
    const bool gameHasInput = in.gameHasInput;
    PlayState& play = *in.play;
    const bool playUsesPlayer = play.UsesPlayer;
    const entt::entity playControllerEntity = play.ControllerEntity;

    // Doors, drawers and lids (Openable) and light switches / lamps (LightSwitch): Interact works whichever of them is
    // nearest under the crosshair; the openables all move.
    {
        const bool interact = gameHasInput && playUsesPlayer && InputMap::GetButtonDown("Interact");
        float doorAt = 1e30f, switchAt = 1e30f;
        if (interact) {
            if (Openable::Pick(world, player.Cam.Position, player.Cam.Front(), &doorAt) == entt::null) doorAt = 1e30f;
            if (LightSwitch::Pick(world, player.Cam.Position, player.Cam.Front(), &switchAt) == entt::null) switchAt = 1e30f;
        }
        Openable::Update(world, player.Cam.Position, player.Cam.Front(), interact && doorAt <= switchAt, gameDt);
        LightSwitch::Update(world, player.Cam.Position, player.Cam.Front(), interact && switchAt < doorAt);
    }
    // G = explosion shockwave at the player. A physics debug/test tool, behind Gizmos > Physics debug input.
    if (gameHasInput && playUsesPlayer && EditorSettings::Get().PhysicsDebugInput) {
        if (Input::IsKeyPressed(GLFW_KEY_G)) {
            const float c[3] = {player.Cam.Position.x,
                                player.Cam.Position.y - player.EyeHeight,
                                player.Cam.Position.z};
            PhysicsWorld::AddExplosionForce(c, 7.0f, 22.0f, 0.4f);
        }
    }
    // Step the PhysX world (#185): kinematic bodies pushed from their Transforms,
    // then the sim, then dynamic bodies' poses written back into theirs.
    // Everything in this block runs on the time-scaled step (#169: slow-mo used to
    // reach physics only).
    {
    PROFILE_SCOPE("Physics Step");
    PhysicsWorld::Step(gameDt, world);
    }
    if (playUsesPlayer) {
        PROFILE_SCOPE("Player Update");
        player.Update(gameDt, gameHasInput);
        if (playControllerEntity != entt::null && world.Registry.valid(playControllerEntity)) {
            const float yaw = glm::radians(player.Cam.Yaw); // Camera forward = (cos, 0, sin)
            world.SetWorldPose(playControllerEntity, player.Cam.Position - glm::vec3(0.0f, player.EyeHeight, 0.0f),
                               glm::angleAxis(std::atan2(-std::cos(yaw), -std::sin(yaw)), glm::vec3(0.0f, 1.0f, 0.0f)));
        }
        if (gameHasInput && InputMap::GetButtonDown("Flashlight")) flashlight.Toggle();
    }
}

void PlayFrame::Advance(const PlayFrameInputs& in) {
    // Forest's flickering lamps: only while the game advances (Play, not paused).
    if (in.simThisFrame) {
        PROFILE_SCOPE("Light Flickers");
        UpdateLightFlickers(*in.world, in.gameDt);
    }
}
