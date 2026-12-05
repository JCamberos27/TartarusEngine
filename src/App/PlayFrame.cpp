#include "PlayFrame.h"

#include <cmath>

#include <GLFW/glfw3.h>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include "Camera.h"
#include "Components.h"
#include "EditorSettings.h"
#include "Env.h"
#include "Flashlight.h"
#include "Input.h"
#include "InputMap.h"
#include "Log.h"
#include "LightFlickerSystem.h"
#include "LightSwitch.h"
#include "Openable.h"
#include "PhysicsWorld.h"
#include "PlaySession.h"
#include "Player.h"
#include "PlayerBody.h"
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
        // From the eye (the rig's pivot), along the view: the same reach in first and third person.
        const glm::vec3 eye = player.Pivot, look = player.Cam.Front();
        if (interact) {
            if (Openable::Pick(world, eye, look, &doorAt) == entt::null) doorAt = 1e30f;
            if (LightSwitch::Pick(world, eye, look, &switchAt) == entt::null) switchAt = 1e30f;
        }
        Openable::Update(world, eye, look, interact && doorAt <= switchAt, gameDt);
        LightSwitch::Update(world, eye, look, interact && switchAt < doorAt);
    }
    // G = explosion shockwave at the player. A physics debug/test tool, behind Gizmos > Physics debug input.
    if (gameHasInput && playUsesPlayer && EditorSettings::Get().PhysicsDebugInput) {
        if (Input::IsKeyPressed(GLFW_KEY_G)) {
            const float c[3] = {player.Feet.x, player.Feet.y, player.Feet.z};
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
        // The weapon's gameplay, then the body (its gun posed from that step), then the first-person rig and the shots
        // (from the body's muzzle as placed this frame).
        FirstPersonWeapon::Frame wf;
        const bool weapon = StepWeapon(in, wf);
        if (in.body) {
            PROFILE_SCOPE("Player Body");
            if (weapon && in.body->Active() && !in.body->Gun().Spawned() && !m_BodyArmFailed) {
                std::string why;
                if (in.body->Arm(world, *in.assets, m_Weapon.Definition(), &why)) {
                    PlayerBody* body = in.body;
                    m_Weapon.ThirdPersonMuzzle = [body](glm::mat4& m) { return body->MuzzleWorld(m); };
                } else {
                    m_BodyArmFailed = true;
                    Log::Info("[PlayerBody] no gun on the body: " + why);
                }
            }
            PlayerBody::WeaponFrame bw;
            bw.Controller = &m_Weapon.Controller();
            bw.AimPoint = m_Weapon.AimPoint();
            in.body->Update(world, player, gameDt, weapon ? &bw : nullptr);
            if (gameHasInput && Input::IsKeyPressed(GLFW_KEY_F7)) in.body->DebugOpen = !in.body->DebugOpen;
        }
        if (weapon) {
            m_Weapon.Present(world, wf);
            if (wf.FirstPersonView) player.Cam.Fov *= m_Weapon.FovScale(); // the sights' zoom (the rig sets Fov every Update)
        }
        if (playControllerEntity != entt::null && world.Registry.valid(playControllerEntity)) {
            const float yaw = glm::radians(player.FacingYaw); // the body's facing; forward = (cos, 0, sin)
            world.SetWorldPose(playControllerEntity, player.Pivot - glm::vec3(0.0f, player.EyeHeight, 0.0f),
                               glm::angleAxis(std::atan2(-std::cos(yaw), -std::sin(yaw)), glm::vec3(0.0f, 1.0f, 0.0f)));
        }
        if (gameHasInput && InputMap::GetButtonDown("Flashlight")) flashlight.Toggle();
    }
}

bool PlayFrame::StepWeapon(const PlayFrameInputs& in, FirstPersonWeapon::Frame& f) {
    if (!m_WeaponLoadTried) {
        m_WeaponLoadTried = true;
        std::string error;
        if (!m_Weapon.Load(Env::Str(Env::Var::Weapon, kStartingWeapon), error)) Log::Error("[Weapon] " + error);
    }
    if (!m_Weapon.Loaded() || !in.assets || !m_Weapon.Spawn(*in.world, *in.assets)) return false;
    Player& player = *in.player;
    f.dt = in.gameDt;
    if (in.gameHasInput) {
        f.Input.FireHeld = InputMap::GetButton("Fire");
        f.Input.FirePressed = InputMap::GetButtonDown("Fire");
        f.Input.ReloadPressed = InputMap::GetButtonDown("Reload");
        f.Input.HolsterPressed = InputMap::GetButtonDown("Holster");
        f.Input.InspectPressed = InputMap::GetButtonDown("Inspect");
        f.Input.ModePressed = InputMap::GetButtonDown("Fire Mode");
    }
    f.Input.AimHeld = player.Aiming;
    // The arms' movement: walk while walking (Walk held, or crouched), sprint on the faster gaits (jog and run).
    if (player.Grounded && player.WishSpeed > 0.1f)
        f.Move = player.Walking || player.Crouched ? FirstPersonWeapon::Movement::Walk : FirstPersonWeapon::Movement::Sprint;
    f.FirstPersonView = player.ShowFirstPersonRig();
    f.CameraWorld = glm::inverse(player.Cam.ViewMatrix());
    f.EyeWorld = glm::inverse(player.EyeCamera().ViewMatrix());
    m_Weapon.Step(*in.world, f);
    return m_Weapon.Spawned();
}

void PlayFrame::Advance(const PlayFrameInputs& in) {
    // Forest's flickering lamps: only while the game advances (Play, not paused).
    if (in.simThisFrame) {
        PROFILE_SCOPE("Light Flickers");
        UpdateLightFlickers(*in.world, in.gameDt);
    }
}
