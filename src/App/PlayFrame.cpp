#include "PlayFrame.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <system_error>

#include <GLFW/glfw3.h>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include "Camera.h"
#include "AmmoBox.h"
#include "WeaponPickup.h"
#include "Components.h"
#include "Env.h"
#include "Flashlight.h"
#include "FxSpriteRenderer.h"
#include "Renderer.h"
#include "Game/Audio/GameAudio.h"
#include "Game/Weapons/WeaponClip.h"
#include "Input.h"
#include "InputMap.h"
#include "Log.h"
#include "LightFlickerSystem.h"
#include "LightSwitch.h"
#include "Model.h"
#include "Openable.h"
#include "PhysicsWorld.h"
#include "PhysicsTypes.h"
#include "App/PlayState.h"
#include "Player.h"
#include "PlayerBody.h"
#include "Profiler.h"
#include "DecalSystem.h"
#include "SceneRenderer.h"
#include "Renderer/MaterialAsset.h"
#include "Core/Paths.h"
#include "SystemScheduler.h"
#include "World.h"

namespace {
// A view effect at a share of its size (the view part first person: PlayerCameraRig::FirstPersonWeight).
CameraEffectPose ScaledEffect(const CameraEffectPose& e, float share) {
    const float w = std::clamp(share, 0.0f, 1.0f);
    CameraEffectPose s;
    s.Position = e.Position * w;
    s.Rotation = glm::slerp(glm::quat(1.0f, 0.0f, 0.0f, 0.0f), e.Rotation, w);
    return s;
}
} // namespace

namespace {
// Shared state the gameplay systems declare that isn't a component (Scene/SystemScheduler).
struct PhysicsScene {};  // PhysX's scene, its actors and the character capsule
struct EffectSprites {}; // FxSpriteRenderer's frame of sprites
} // namespace

// The step's systems, in the order they run (a writer of anything another reads or writes runs in this order; the rest
// share a wave). The player's step (its guns, its body, their effects and sounds) and the interaction spawn and remove
// entities: Exclusive. The light flickers touch only the lamps: beside the player's move, on a worker.
//
// The physics step is in two halves (Phase 3c): Physics starts the last substep simulating on the job system's workers,
// Physics Results collects it after the player's step, so the two overlap. Between them nothing touches a PhysX actor:
// the player's capsule moves before the step (Player Move; it moved after it, which alternates with the steps the same
// way), and what the player's step asks of PhysX is scene queries (its aim and shots, the casings, the feet, the
// footsteps' surface), which read the scene as the step found it. A shot's shove (an impulse on a body) finishes the step
// first (PhysicsWorld::BeginStep). The dynamic bodies' poses land in their transforms after the player's step, not
// before it: the player's step sees last frame's (as the physics step has its own last substep's in the scene queries).
// The rays the player's step and the audio can wait a frame for (the casings' line of sight, the sounds' occlusion and
// reflection probes) are queued (PhysicsWorld::QueueRaycast) and answered in one pass at the start of Physics Results,
// while the last substep still simulates.
void PlayFrame::BuildSystems() {
    m_Systems.Add("Spectate Restore", [](void* f) { static_cast<PlayFrame*>(f)->SpectateRestore(); }, this)
        .WritesState<Player>();
    m_Systems.Add("Interact", [](void* f) { static_cast<PlayFrame*>(f)->Interact(); }, this).Exclusive();
    m_Systems.Add("Player Move", [](void* f) { static_cast<PlayFrame*>(f)->PlayerMove(); }, this)
        .WritesState<Player, PlayFrame, PhysicsScene>();
    m_Systems.Add("Physics", [](void* f) { static_cast<PlayFrame*>(f)->Physics(); }, this)
        .ReadsState<Player>()
        .WritesState<PhysicsScene>()
        .Reads<TransformComponent, HierarchyComponent, ColliderComponent, RigidbodyComponent, LayerComponent,
               RenderableComponent, OrderComponent, NameComponent, InactiveTag>();
    // (Ran after the player's step, as Advance; it touches nothing the player's step does, so before it is the same.)
    m_Systems.Add("Light Flickers", [](void* f) { static_cast<PlayFrame*>(f)->LightFlickers(); }, this)
        .Reads<InactiveTag>()
        .Writes<LightFlickerComponent, LightComponent>()
        .AnyThread();
    m_Systems.Add("Effects Begin", [](void*) { Renderer::Get().Fx().BeginFrame(); }, nullptr).WritesState<EffectSprites>();
    m_Systems.Add("Player", [](void* f) { static_cast<PlayFrame*>(f)->PlayerStep(); }, this).Exclusive();
    m_Systems.Add("Physics Results", [](void* f) { static_cast<PlayFrame*>(f)->PhysicsResults(); }, this)
        .WritesState<PhysicsScene>()
        .Writes<TransformComponent>() // the dynamic bodies' poses
        .Reads<HierarchyComponent, RigidbodyComponent, NameComponent, OrderComponent>();
    m_Systems.Add("Spectate", [](void* f) { static_cast<PlayFrame*>(f)->Spectate(); }, this).WritesState<Player>();
    m_Systems.Build();
}

void PlayFrame::Simulate(const PlayFrameInputs& in) {
    m_In = &in;
    m_Systems.Run(in.world->Registry);
    m_In = nullptr;
}

void PlayFrame::SpectateRestore() {
    Player& player = *m_In->player;
    if (player.SpectateSwapped) { // a test filmed the last frame from outside: the look's own camera back
        player.Cam = player.SpectateSaved;
        player.SpectateSwapped = false;
    }
}

void PlayFrame::Interact() {
    World& world = *m_In->world;
    Player& player = *m_In->player;
    const float gameDt = m_In->gameDt;
    const bool gameHasInput = m_In->gameHasInput;
    const bool playUsesPlayer = m_In->play->UsesPlayer;
    // Doors, drawers and lids (Openable) and light switches / lamps (LightSwitch): Interact works whichever of them is
    // nearest under the crosshair; the openables all move.
    {
        const bool interact = playUsesPlayer && ((gameHasInput && InputMap::GetButtonDown("Interact")) || player.ScriptInteract);
        player.ScriptInteract = false;
        float doorAt = 1e30f, switchAt = 1e30f, boxAt = 1e30f, gunAt = 1e30f;
        entt::entity doorHit = entt::null, boxHit = entt::null, gunHit = entt::null;
        // Along the crosshair's own ray (the camera's), from level with the eye, as the gun aims: in third person the
        // camera is over the shoulder, and a ray from the head along the view passed a shoulder's width beside what the
        // crosshair was on. The reach counts from there in both views.
        const glm::vec3 look = player.Cam.Front();
        const glm::vec3 eye = player.Cam.Position + look * std::max(0.0f, glm::dot(player.Pivot - player.Cam.Position, look));
        // Every frame, not only on Interact: the crosshair shows what Interact would do.
        if (playUsesPlayer) {
            PROFILE_SCOPE("Interact Pick");
            if ((doorHit = Openable::Pick(world, eye, look, &doorAt)) == entt::null) doorAt = 1e30f;
            if (LightSwitch::Pick(world, eye, look, &switchAt) == entt::null) switchAt = 1e30f;
            if ((boxHit = AmmoBox::Pick(world, eye, look, &boxAt)) == entt::null) boxAt = 1e30f;
            if ((gunHit = WeaponPickup::Pick(world, eye, look, &gunAt)) == entt::null) gunAt = 1e30f;
        }
        const bool gunFirst = gunAt < doorAt && gunAt < switchAt && gunAt < boxAt;
        const bool boxFirst = !gunFirst && boxAt < doorAt && boxAt < switchAt;
        const bool doorFirst = !gunFirst && !boxFirst && doorAt < 1e30f && doorAt <= switchAt;
        const bool switchFirst = !gunFirst && !boxFirst && switchAt < doorAt;
        m_Hud = InteractHud{};
        if (gunFirst || boxFirst || doorFirst || switchFirst) {
            std::string what;
            if (gunFirst) {
                what = "Pick up " + PickupName(world.Registry.get<WeaponPickupComponent>(gunHit));
            } else if (boxFirst) {
                const auto& b = world.Registry.get<AmmoBoxComponent>(boxHit);
                const auto* r = world.Registry.try_get<RenderableComponent>(boxHit);
                const Model* rm = r ? world.ModelOf(*r) : nullptr;
                const bool opens = rm && rm->AnimationCount() > 0 && b.Progress <= 0.0f && !b.Opening;
                what = opens ? "Open" : "Take " + b.Caliber.Text() + " ammo";
            } else if (doorFirst) {
                what = world.Registry.get<OpenableComponent>(doorHit).Target > 0.5f ? "Close" : "Open";
            } else {
                what = "Light switch";
            }
            const InputMap::Action* a = InputMap::Find("Interact");
            const std::string key = a && a->Positive != InputMap::kNone ? InputMap::BindingName(a->Positive) : std::string("E");
            m_Hud.OnSomething = true;
            m_Hud.Prompt = key + "  " + what;
        }
        // A gun lying there: picked up (its slot, drawn) when it is the nearest thing under the crosshair.
        const bool toGun = interact && gunFirst;
        if (toGun) {
            const WeaponPickupComponent got = WeaponPickup::Take(world, gunHit);
            const std::string& weapon = got.Weapon.Text();
            const bool ok = got.Attachment.empty() ? Give(weapon) : GiveAttachment(weapon, got.Attachment.Text());
            if (!ok) Log::Warn("[WeaponPickup] nothing takes " + weapon + (got.Attachment.empty() ? "" : " " + got.Attachment.Text()));
        }
        const bool toBox = interact && boxFirst;
        Openable::Update(world, eye, look, interact && !toBox && !toGun && doorAt <= switchAt, gameDt);
        LightSwitch::Update(world, eye, look, interact && !toBox && !toGun && switchAt < doorAt);
        // An ammo box taken fills every gun of its caliber.
        const std::string caliber = AmmoBox::Update(world, eye, look, toBox, gameDt);
        if (!caliber.empty())
            for (FirstPersonWeapon& w : m_Weapons) w.FillFromBox(caliber);
    }
}

void PlayFrame::Physics() {
    World& world = *m_In->world;
    Player& player = *m_In->player;
    const float gameDt = m_In->gameDt;
    const bool gameHasInput = m_In->gameHasInput;
    const bool playUsesPlayer = m_In->play->UsesPlayer;
    // G = explosion shockwave at the player. A physics debug/test tool, behind Gizmos > Physics debug input.
    if (gameHasInput && playUsesPlayer && m_In->physicsDebugInput) {
        if (Input::IsKeyPressed(GLFW_KEY_G)) {
            const float c[3] = {player.Feet.x, player.Feet.y, player.Feet.z};
            PhysicsWorld::AddExplosionForce(c, 7.0f, 22.0f, 0.4f);
        }
    }
    // Step the PhysX world (#185): kinematic bodies pushed from their Transforms, then the sim, left running on the
    // job system's workers (Phase 3c) while the player's guns, body, effects and sounds run; PhysicsResults collects it
    // and writes the dynamic bodies' poses back into theirs. All on the time-scaled step (#169: slow-mo used to reach
    // physics only).
    PROFILE_SCOPE("Physics Step");
    PhysicsWorld::BeginStep(gameDt, world);
}

void PlayFrame::LightFlickers() {
    // Forest's flickering lamps: only while the game advances (Play, not paused). On a worker: the scheduler times it.
    UpdateLightFlickers(*m_In->world, m_In->gameDt);
}

void PlayFrame::PlayerMove() {
    if (!m_In->play->UsesPlayer) return;
    PROFILE_SCOPE("Player Move");
    Player& player = *m_In->player;
    // Last frame's shake and view motion (taken off as they went on, last first): the view is the player's own again.
    m_ActionView.Remove(player.Cam);
    m_Shake.Remove(player.Cam);
    m_LocoView.Remove(player.Cam);
    player.Update(m_In->gameDt, m_In->gameHasInput); // the capsule's move: before the physics step simulates
}

void PlayFrame::PhysicsResults() {
    PROFILE_SCOPE("Physics Results");
    PhysicsWorld::EndStep(); // the queued rays run, then the last substep's results, the bodies' poses written back, the trigger events
}

void PlayFrame::PlayerStep() {
    const PlayFrameInputs& in = *m_In;
    World& world = *m_In->world;
    Player& player = *m_In->player;
    const float gameDt = m_In->gameDt;
    const bool gameHasInput = m_In->gameHasInput;
    const bool playUsesPlayer = m_In->play->UsesPlayer;
    Flashlight& flashlight = *in.flashlight;
    const entt::entity playControllerEntity = in.play->ControllerEntity;
    if (playUsesPlayer) {
        PROFILE_SCOPE("Player Update");
        // The weapon's gameplay and the first-person rig's pose, then the body (its gun posed from that step; in first
        // person its arms take the rig's pose: one body), then the shots (from the body's muzzle as placed this frame).
        FirstPersonWeapon::Frame wf;
        bool weapon;
        {
            PROFILE_SCOPE("Weapon Step");
            weapon = StepWeapon(in, wf);
        }
        if (!weapon) player.LookScale = 1.0f;
        // The guns' sounds: the one in hand from its step, the others' begun actions (a holster on a switch).
        const bool armed = weapon && !Weapon().Controller().Holstered();
        if (GameAudio* ga = GameAudio::Get()) {
            PROFILE_SCOPE("Weapon Audio");
            const float clockPerGame = gameDt > 0.0f ? in.dt / gameDt : 1.0f;
            for (int slot = 0; slot < kSlots; ++slot) {
                FirstPersonWeapon& w = m_Weapons[slot];
                if (!w.Loaded() || !m_Owned[slot]) continue;
                m_WeaponAudio.SetShotSound(w.Controller(), w.ShotSound());
                if (weapon && slot == m_Loadout.Active()) m_WeaponAudio.Step(w.Controller(), gameDt, ga->Now(), player.Pivot, clockPerGame);
                else m_WeaponAudio.StepIdle(w.Controller(), ga->Now(), player.Pivot);
            }
        }
        // The view's own motion from the body's movement (first person): on the camera before the gun hangs from it, so
        // the gun moves with the head. The gameplay above (the aim's ray, the shots) had the player's own view.
        {
            ViewMotionLocomotion lm;
            lm.Dt = gameDt;
            lm.On = ViewMotionOn && player.ShowFirstPersonRig();
            lm.Aim = weapon ? Weapon().AimWeight() : 0.0f;
            lm.Velocity = player.Velocity;
            lm.Forward = player.Cam.Front();
            lm.Grounded = player.Grounded;
            lm.StridePhase = in.body && in.body->Active() ? in.body->StridePhase() : -1.0f;
            lm.StrideRate = in.body && in.body->Active() ? in.body->StrideRate() : 0.0f;
            m_ViewMotion.UpdateLocomotion(lm);
            if (lm.On) {
                const glm::mat4 before = glm::inverse(player.Cam.ViewMatrix());
                m_LocoView = ApplyCameraEffect(player.Cam, ScaledEffect(m_ViewMotion.Locomotion(), player.View.FirstPersonWeight()));
                if (weapon) {
                    wf.CameraWorld = glm::inverse(player.Cam.ViewMatrix());
                    wf.EyeWorld = wf.CameraWorld * glm::inverse(before) * wf.EyeWorld;
                }
            }
        }
        if (weapon) {
            Weapon().BodyWearsArms = in.body && in.body->Active() && in.body->Armed(m_Loadout.Active()) && in.body->WearsFirstPersonArms;
            Weapon().ChestAnchor = Weapon().BodyWearsArms ? in.body->FirstPersonChestAnchor() : glm::vec3(0.0f);
            Weapon().DrawRigArms = in.body && in.body->ArmsView != PlayerBody::ArmsViewMode::Body;
            Weapon().PresentPose(world, wf);
        }
        if (in.body) {
            PROFILE_SCOPE("Player Body");
            // The body's guns: the one in hand follows the loadout (a switch swaps them once the old one is away), each
            // loaded gun on the body once.
            if (in.body->Active()) {
                in.body->SetGunInHand(m_Loadout.Active());
                for (int slot = 0; slot < kSlots; ++slot) in.body->SetFitted(slot, m_Weapons[slot].Fitted());
                for (int slot = 0; weapon && slot < kSlots; ++slot) {
                    FirstPersonWeapon& w = m_Weapons[slot];
                    if (!w.Spawned() || in.body->Armed(slot) || m_BodyArmFailed[slot]) continue;
                    std::string why;
                    if (in.body->Arm(world, *in.assets, w.Definition(), &why, slot, &w.HandGrip())) {
                        PlayerBody* body = in.body;
                        w.ThirdPersonMuzzle = [body](glm::mat4& m) { return body->MuzzleWorld(m); };
                    } else {
                        m_BodyArmFailed[slot] = true;
                        Log::Info("[PlayerBody] no " + w.Definition().DisplayName + " on the body: " + why);
                    }
                }
            }
            PlayerBody::WeaponFrame bw;
            bw.Controller = &Weapon().Controller();
            bw.AimPoint = Weapon().AimPoint();
            bw.AimFrom = Weapon().AimFrom();
            bw.AimDir = Weapon().AimDir();
            bw.FireWanted = Weapon().FireWanted();
            if (weapon && Weapon().BodyWearsArms && Weapon().RigLive()) bw.FirstPersonArms = &Weapon();
            // The body aims by the player's own view (its chest pitch, its turn), not the view's motion on it: a nod near
            // straight down would flip its yaw. Off for the body's update, then back.
            const bool loco = m_LocoView.On;
            m_LocoView.Remove(player.Cam);
            // Its footsteps (the graph's foot plants, during its update): the player's sound of them.
            // The blink's cut (the eyes shut): the body run on half a second, silently, so its blends between the views' poses
            // (the aimed stance first person keeps, the relaxed one over the shoulder; the cheek weld, the arms) are over
            // before the eyes open on it. Each view keeps its own pose; nothing is seen changing.
            if (player.View.BlinkCut() && gameDt > 0.0f) {
                PROFILE_SCOPE("Player Body Blink Settle");
                for (int k = 0; k < kBlinkSettleSteps; ++k)
                    in.body->Update(world, player, kBlinkSettleSeconds / kBlinkSettleSteps,
                                    weapon && in.body->Armed(m_Loadout.Active()) ? &bw : nullptr);
            }
            in.body->OnFootstep = [this, &world, &player, armed](int, const glm::vec3& at) { m_PlayerAudio.OnFootstep(world, player, at, armed); };
            in.body->Update(world, player, gameDt, weapon && in.body->Armed(m_Loadout.Active()) ? &bw : nullptr);
            in.body->OnFootstep = nullptr;
            // Switching views with the gun in both hands: the first-person gun where the body's right hand now has it.
            if (glm::mat4 grip(1.0f); weapon && Weapon().RigLive() && in.body->GripGunWorld(grip))
                Weapon().PlaceGunAt(world, grip);
            if (loco) m_LocoView = ApplyCameraEffect(player.Cam, ScaledEffect(m_ViewMotion.Locomotion(), player.View.FirstPersonWeight()));
            if (gameHasInput && Input::IsKeyPressed(GLFW_KEY_F7)) in.body->DebugOpen = !in.body->DebugOpen;
        }
        if (weapon) {
            {
                PROFILE_SCOPE("Weapon Shots");
                Weapon().PresentShots(wf);
            }
            // The sights' zoom (the rig sets Fov every Update), and the mouse slowed by as much (next frame's look).
            // Each faded by how first person the view is (none of it left at the crossover).
            const float baseFov = player.Cam.Fov, fpw = wf.FirstPersonWeight;
            if (wf.FirstPersonView) player.Cam.Fov *= 1.0f + (Weapon().FovScale(baseFov) - 1.0f) * fpw;
            player.LookScale = wf.FirstPersonView ? 1.0f + (Weapon().LookScale(baseFov) - 1.0f) * fpw : 1.0f;
            // The arms and gun at their own FOV (the old view model's), against the camera's as it now is; eased in and
            // out with the hand-over too (from the body's hands, at the world's).
            const float vmScale = wf.FirstPersonView
                                      ? 1.0f + (Weapon().ViewModelScaleFor(player.Cam.Fov) - 1.0f) * fpw * Weapon().HandoverWeight()
                                      : 1.0f;
            Weapon().SetViewModelScale(vmScale);
            if (in.body) in.body->SetViewModelScale(vmScale);
            if (Weapon().HasShake()) m_Shake = ApplyCameraEffect(player.Cam, Weapon().Shake()); // this frame only
            // The view following the gun through an action: after the gun is placed, so it stays where its clip has it
            // and the view turns toward it.
            ViewMotionAction am;
            am.Dt = gameDt;
            am.On = ViewMotionOn && wf.FirstPersonView;
            am.Aim = Weapon().AimWeight();
            am.Turn = Weapon().ActionGunTurn();
            am.Move = Weapon().ActionGunMove();
            am.Weight = Weapon().ActionGunWeight();
            am.Share = Weapon().ActionGunShare();
            m_ViewMotion.UpdateAction(am);
            if (am.On) m_ActionView = ApplyCameraEffect(player.Cam, ScaledEffect(m_ViewMotion.Action(), wf.FirstPersonWeight));
            // Where this step's rounds struck (every gun: one put away mid-burst still lands its last).
            {
                PROFILE_SCOPE("Shot Impacts");
                for (FirstPersonWeapon& w : m_Weapons)
                    for (const WeaponHit& h : w.TakeHits()) m_Impacts.Hit(world, h);
                m_Impacts.Update(gameDt);
                m_Impacts.Submit(Renderer::Get().Fx());
            }
            // The spent cases: out of the port at the player's own speed plus the throw; they lie where they land.
            PROFILE_SCOPE("Shell Casings");
            for (FirstPersonWeapon& w : m_Weapons)
                for (CasingSpawn c : w.TakeEjections()) {
                    c.Velocity += player.Velocity;
                    if (in.assets) m_Casings.Spawn(world, *in.assets, c);
                }
            m_Casings.Update(world, gameDt, player.Cam, player.Pivot);
            // The muzzle effects: the gun in hand's; a gun put away leaves its smoke (and its light) behind.
            PROFILE_SCOPE("Muzzle Fx");
            for (int slot = 0; slot < kSlots; ++slot) {
                FirstPersonWeapon& w = m_Weapons[slot];
                if (slot == m_Loadout.Active()) w.SubmitFx(Renderer::Get().Fx(), &player.Cam.Position);
                else if (w.HasMuzzleFx() && (w.Muzzle().Live() > 0 || w.Muzzle().LightIntensity() > 0.0f)) {
                    w.Muzzle().Clear();
                    w.Muzzle().PlaceLight();
                }
            }
        }
        m_PlayerAudio.Update(world, player, armed, gameDt);
        if (playControllerEntity != entt::null && world.Registry.valid(playControllerEntity)) {
            const float yaw = glm::radians(player.FacingYaw); // the body's facing; forward = (cos, 0, sin)
            world.SetWorldPose(playControllerEntity, player.Pivot - glm::vec3(0.0f, player.EyeHeight, 0.0f),
                               glm::angleAxis(std::atan2(-std::cos(yaw), -std::sin(yaw)), glm::vec3(0.0f, 1.0f, 0.0f)));
        }
        if (gameHasInput && InputMap::GetButtonDown("Flashlight")) {
            flashlight.Toggle();
            if (GameAudio* ga = GameAudio::Get()) ga->Play(flashlight.On ? "foley.flashlight.on" : "foley.flashlight.off", nullptr, ga->Now());
        }
        if (gameHasInput && Input::IsKeyPressed(GLFW_KEY_F10)) { // the old framing against today's (A/B), every gun
            const bool old = !Weapon().OldFraming;
            for (FirstPersonWeapon& w : m_Weapons) w.OldFraming = old;
            Log::Info(std::string("[Weapon] framing: ") + (old ? "old (head bone, own FOV)" : "today's (clips' camera, world FOV)"));
        }
        if (gameHasInput && Input::IsKeyPressed(GLFW_KEY_F9)) { // the debug shot lines and blocked cue, on every gun
            const bool show = !Weapon().ShowShotLines;
            for (FirstPersonWeapon& w : m_Weapons) w.ShowShotLines = w.ShowBlockedCue = show;
        }
    }
}

void PlayFrame::Spectate() {
    Player& player = *m_In->player;
    if (player.Spectate) {
        const float yaw = glm::radians(player.FacingYaw);
        const glm::vec3 forward(std::cos(yaw), 0.0f, std::sin(yaw)), up(0.0f, 1.0f, 0.0f);
        const glm::vec3 side = glm::normalize(glm::cross(forward, up));
        const glm::vec3 eye = player.SpectateAtPoint ? player.SpectatePoint : player.Cam.Position;
        const glm::vec3 look = player.SpectateAtPoint ? player.SpectatePoint : eye - 0.3f * up;
        player.SpectateSaved = player.Cam;
        player.SpectateSwapped = true;
        player.Cam.Position = eye + player.SpectateOffset.x * side + player.SpectateOffset.y * up + player.SpectateOffset.z * forward;
        const glm::vec3 d = look - player.Cam.Position;
        if (glm::length(d) > 1e-3f) {
            player.Cam.Yaw = glm::degrees(std::atan2(d.z, d.x));
            player.Cam.Pitch = glm::degrees(std::asin(std::clamp(d.y / glm::length(d), -1.0f, 1.0f)));
        }
        player.Cam.Fov = player.SpectateAtPoint ? 40.0f : 50.0f;
    }
}

int PlayFrame::StartingSlot() {
    const std::string chosen = Env::Str(Env::Var::Weapon, "");
    for (int slot = 0; slot < kSlots; ++slot)
        if (chosen == kLoadout[slot]) return slot;
    return 0;
}

int PlayFrame::SlotOf(const std::string& file) {
    for (int slot = 0; slot < kSlots; ++slot)
        if (file == kLoadout[slot]) return slot;
    return -1;
}

std::string PlayFrame::PickupName(const WeaponPickupComponent& p) const {
    const int slot = SlotOf(p.Weapon.Text());
    if (slot < 0 || !m_Weapons[slot].Loaded()) return p.Attachment.empty() ? "gun" : "attachment";
    const WeaponDefinition& def = m_Weapons[slot].Definition();
    if (p.Attachment.empty()) return def.DisplayName;
    for (const WeaponAttachment& a : def.Attachments)
        if (p.Attachment == a.Id) return a.Name;
    return p.Attachment.Text();
}

bool PlayFrame::Give(const std::string& file) {
    const int slot = SlotOf(file);
    if (slot < 0 || m_Owned[slot]) return false;
    const bool wasArmed = Armed();
    m_Owned[slot] = true;
    if (!wasArmed) { // nothing in hand: this one is, drawn once it is spawned
        m_Loadout.Reset(kSlots, slot);
        m_DrawOnSpawn = slot;
    } else {
        Select(slot); // put the one in hand away, then draw this
    }
    return true;
}

bool PlayFrame::HasAttachment(int slot, const std::string& id) const {
    if (slot < 0 || slot >= kSlots) return false;
    if (StartArmed) return true;
    const auto& parts = m_OwnedParts[slot];
    return std::find(parts.begin(), parts.end(), id) != parts.end();
}

bool PlayFrame::GiveAttachment(const std::string& file, const std::string& id) {
    const int slot = SlotOf(file);
    if (slot < 0 || HasAttachment(slot, id)) return false;
    m_OwnedParts[slot].push_back(id);
    // With that gun in hand, on at once.
    FirstPersonWeapon& w = m_Weapons[slot];
    if (slot == m_Loadout.Active() && Armed() && w.Loaded()) {
        const auto& parts = w.Definition().Attachments;
        for (int i = 0; i < (int)parts.size(); ++i)
            if (parts[i].Id == id) w.SetFitted(i);
    }
    return true;
}

void PlayFrame::Select(int slot) {
    if (slot < 0 || slot >= kSlots || !m_Owned[slot] || !m_Weapons[slot].Loaded()) return;
    // The gun in hand's key with it put away (H) draws it.
    if (slot == m_Loadout.Active() && !m_Loadout.Switching() && m_Weapons[slot].Controller().Holstered()) {
        m_Weapons[slot].Controller().TryStart("draw");
        return;
    }
    m_Loadout.Select(slot);
}

// A gun's first shot used to load half of what it shows in the frame it fired: the spent case's mesh read from disk, its
// material's shader programs compiled for the frame's light and decal state (and again for each new state: the muzzle
// flash lights the next shot, the first hole adds decals), the hole's .decal read and its maps decoded and uploaded,
// the impact table read, and the scene's own programs drawn for the first time with lights and decals in. 25-60 ms on
// the first shot and again on the second (the 74U in the Test Range), against ~2.5 ms for a later one. All of it from
// Play's start instead, once a Play, for every gun loaded (a pickup is one too). A shot before the cases land loads
// its case as before.
void PlayFrame::WarmFirstShot(const PlayFrameInputs& in) {
    m_FirstShotWarm = true;
    PROFILE_SCOPE("Warm First Shot");
    const auto start = std::chrono::steady_clock::now();
    m_CaseWarm.clear();
    m_CasePrograms = m_CasesMade = 0;
    m_CaseCompileMs = 0.0;
    if (in.world) m_Impacts.Reserve(*in.world);
    for (FirstPersonWeapon& w : m_Weapons) {
        if (!w.Loaded() || !w.Definition().Eject.Enabled) continue;
        const WeaponEject& eject = w.Definition().Eject;
        for (const std::string* model : {&eject.Model, &eject.LiveModel}) {
            if (model->empty() || std::any_of(m_CaseWarm.begin(), m_CaseWarm.end(), [&](const CaseWarm& c) {
                    return c.Model == *model && c.Material == eject.Material;
                }))
                continue;
            // A case that isn't on this machine (the gun assets live outside the repo: CI, a fresh clone) is not asked
            // for: the import would only log an error. Its shot warns once, as it always did.
            std::error_code ec;
            if (!std::filesystem::exists(std::filesystem::u8path(ProjectPaths::Resolve(*model)), ec)) continue;
            CaseWarm c;
            c.Model = *model;
            c.Material = eject.Material;
            c.MeshLoad = in.assets->RequestModelAsync(ProjectPaths::Resolve(c.Model));
            if (!c.Material.empty()) c.MaterialLoad = in.assets->RequestMaterialAsync(ProjectPaths::Resolve(c.Material));
            m_CaseWarm.push_back(std::move(c));
        }
    }
    const std::vector<std::string> decals = m_Impacts.Warm();
    if (DecalSystem* ds = DecalSystem::Current())
        for (const std::string& decal : decals) ds->Prewarm(decal);
    SceneRenderer::DrawFullVariants(3); // the guns spawn below: their first frames draw too
    Log::Info("[Weapon] first shot warming: " + std::to_string(m_CaseWarm.size()) + " cases loading, " + std::to_string(decals.size()) +
              " impact decals queued (" + std::to_string((int)std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count()) +
              " ms)");
}

void PlayFrame::WarmCases(World& world, AssetLibrary& assets) {
    const auto landed = std::find_if(m_CaseWarm.begin(), m_CaseWarm.end(), [](const CaseWarm& c) {
        return AssetLibrary::IsReady(c.MeshLoad) && AssetLibrary::IsReady(c.MaterialLoad);
    });
    if (landed == m_CaseWarm.end()) return;
    PROFILE_SCOPE("Warm Case");
    const auto start = std::chrono::steady_clock::now();
    if (std::shared_ptr<MaterialAsset> material = m_Casings.Preload(assets, landed->Model, landed->Material)) // cache hits now
        m_CasePrograms += SceneRenderer::WarmShaderVariants(MaterialSlots{material});
    m_CasesMade += m_Casings.Reserve(world, assets, landed->Model, landed->Material, kReservedCases);
    m_CaseCompileMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    m_CaseWarm.erase(landed);
    if (m_CaseWarm.empty())
        Log::Info("[Weapon] first shot warmed: the cases in, " + std::to_string(m_CasesMade) + " made ahead, " + std::to_string(m_CasePrograms) + " of their programs (" +
                  std::to_string((int)m_CaseCompileMs) + " ms on the main thread)");
}

bool PlayFrame::StepWeapon(const PlayFrameInputs& in, FirstPersonWeapon::Frame& f) {
    if (!m_WeaponLoadTried) {
        m_WeaponLoadTried = true;
        const std::string chosen = Env::Str(Env::Var::Weapon, "");
        int active = StartingSlot();
        const bool chosenInLoadout = chosen.empty() || chosen == kLoadout[active];
        for (int slot = 0; slot < kSlots; ++slot) {
            const std::string file = !chosenInLoadout && slot == 0 ? chosen : std::string(kLoadout[slot]);
            std::string error;
            if (!m_Weapons[slot].Load(file, error)) Log::Error("[Weapon] " + error);
        }
        if (!m_Weapons[active].Loaded())
            for (int slot = 0; slot < kSlots; ++slot)
                if (m_Weapons[slot].Loaded()) {
                    active = slot;
                    break;
                }
        m_Loadout.Reset(kSlots, active);
        for (int slot = 0; slot < kSlots; ++slot) m_Owned[slot] = StartArmed;
        // The guns not in hand at the start: their clips read ahead (one thread; a pickup mid-read waits for that file).
        std::vector<std::string> files;
        for (int slot = 0; slot < kSlots; ++slot)
            if (!m_Owned[slot] && m_Weapons[slot].Loaded())
                for (std::string& file : m_Weapons[slot].ClipFiles()) files.push_back(std::move(file));
        if (!files.empty() && !m_ClipRead.valid())
            m_ClipRead = Jobs::Async([this, files = std::move(files)] {
                const auto start = std::chrono::steady_clock::now();
                std::string error;
                for (const std::string& file : files) {
                    if (m_StopClipRead) return;
                    WeaponClip::Load(file, error);
                }
                Log::Info("[Weapon] read the guns' " + std::to_string(files.size()) + " clips ahead in " +
                          std::to_string((int)std::chrono::duration<float>(std::chrono::steady_clock::now() - start).count()) + " s");
            });
    }
    if (!in.assets) return false;
    if (!m_FirstShotWarm) WarmFirstShot(in);
    if (!m_CaseWarm.empty() && in.world) WarmCases(*in.world, *in.assets);
    // Every carried gun spawned; those not in hand put away (hidden: only the gun in hand presents). A gun not carried
    // is not spawned: not in the hands, not on the body.
    for (int slot = 0; slot < kSlots; ++slot) {
        FirstPersonWeapon& w = m_Weapons[slot];
        if (!m_Owned[slot] || !w.Loaded() || !w.Spawn(*in.world, *in.assets)) continue;
        if (slot != m_Loadout.Active() && !w.Controller().Holstered()) w.Controller().SetHolstered();
        if (slot == m_DrawOnSpawn) { // picked up with nothing in hand: out of the holster into the hands
            m_DrawOnSpawn = -1;
            if (!w.Controller().Holstered()) w.Controller().SetHolstered();
            w.Controller().TryStart("draw");
            Log::Info("[Weapon] picked up and drawing " + w.Definition().DisplayName);
        }
    }
    if (!Armed()) return false; // unarmed: nothing in hand until a gun is picked up
    // A switch: keys 1 / 2 / 3 / 4 and the wheel (down: the next gun).
    if (in.gameHasInput) {
        if (InputMap::GetButtonDown("Weapon 1")) Select(0);
        if (InputMap::GetButtonDown("Weapon 2")) Select(1);
        if (InputMap::GetButtonDown("Weapon 3")) Select(2);
        if (InputMap::GetButtonDown("Weapon 4")) Select(3);
        if (const double wheel = Input::GetScrollDeltaY(); wheel != 0.0) {
            // The next (down) or previous carried gun from where a switch is going, wrapping.
            const int dir = wheel < 0.0 ? 1 : -1;
            const int from = m_Loadout.Switching() ? m_Loadout.Pending() : m_Loadout.Active();
            for (int k = 1; k < kSlots; ++k) {
                const int slot = ((from + dir * k) % kSlots + kSlots) % kSlots;
                if (m_Owned[slot] && m_Weapons[slot].Loaded()) {
                    Select(slot);
                    break;
                }
            }
        }
    }
    if (ScriptSelect >= 0) {
        Select(ScriptSelect);
        ScriptSelect = -1;
    }
    switch (m_Loadout.Step(Weapon().Controller())) {
    case WeaponLoadout::Do::Holster: Weapon().Controller().HolsterForSwitch(); break;
    case WeaponLoadout::Do::Swap: {
        WeaponController& now = Weapon().Controller(); // Active() is the new slot
        if (!now.Holstered()) now.SetHolstered();
        now.TryStart("draw");
        Log::Info("[Weapon] switched to " + Weapon().Definition().DisplayName);
        break;
    }
    case WeaponLoadout::Do::Nothing: break;
    }
    FirstPersonWeapon& gun = Weapon();
    if (!gun.Spawned()) return false;
    Player& player = *in.player;
    f.dt = in.gameDt;
    if (in.gameHasInput) {
        f.Input.FireHeld = InputMap::GetButton("Fire");
        f.Input.FirePressed = InputMap::GetButtonDown("Fire");
        f.Input.ReloadPressed = InputMap::GetButtonDown("Reload");
        f.Input.ReloadHeld = InputMap::GetButton("Reload");
        f.Input.HolsterPressed = InputMap::GetButtonDown("Holster");
        f.Input.InspectPressed = InputMap::GetButtonDown("Inspect");
        f.Input.MeleePressed = InputMap::GetButtonDown("Melee");
        f.Input.ModePressed = InputMap::GetButtonDown("Fire Mode");
        // The suppressor on or off: once it has been picked up (the harnesses have them all).
        if (InputMap::GetButtonDown("Toggle Suppressor")) {
            const WeaponAttachment* can = gun.Definition().FindAttachmentInSlot("muzzle");
            if (can && HasAttachment(m_Loadout.Active(), can->Id)) gun.ToggleSlot("muzzle");
            else if (can) Log::Info("[Weapon] no " + can->Name + " for the " + gun.Definition().DisplayName + " yet");
        }
    }
    f.Input.AimHeld = player.Aiming;
    f.Input.Moving = !player.Grounded || player.WishSpeed > 0.1f;
    // The arms' movement: walk while walking (Walk held, or crouched), sprint on the faster gaits (jog and run).
    if (player.Grounded && player.WishSpeed > 0.1f)
        f.Move = player.Walking || player.Crouched ? FirstPersonWeapon::Movement::Walk : FirstPersonWeapon::Movement::Sprint;
    f.GroundSpeed = std::hypot(player.Velocity.x, player.Velocity.z);
    if (in.body && in.body->Active()) { // the legs' stride, for the arms to keep step with
        f.StridePhase = in.body->StridePhase();
        f.StrideRate = in.body->StrideRate();
    }
    f.FirstPersonView = player.ShowFirstPersonRig();
    f.FirstPersonWeight = player.View.FirstPersonWeight();
    // V pressed for third person: the sights come down and a look at the gun ends now, on the way out, not at the
    // crossover.
    f.LeavingFirstPerson = f.FirstPersonView && player.View.WantsThirdPerson();
    f.ViewCut = player.View.BlinkCut();
    f.Input.FirstPerson = f.FirstPersonView && !f.LeavingFirstPerson;
    f.BodyGunWorld = in.body && in.body->HandGunWorldNow(player, m_BodyGunWorld) ? &m_BodyGunWorld : nullptr;
    f.HoldFire = in.body && in.body->Active() && in.body->FireHold(player, &gun.Controller());
    f.CameraWorld = glm::inverse(player.Cam.ViewMatrix());
    f.EyeWorld = glm::inverse(player.EyeCamera().ViewMatrix());
    f.LookDelta = player.LookDelta;
    {
        // The movement in the view's frame, a walk's pace = 1 (the sway leans into it); a sprint's pace winds the breath.
        glm::vec3 fwd = player.Cam.Front();
        fwd.y = 0.0f;
        fwd = glm::length(fwd) > 1e-4f ? glm::normalize(fwd) : glm::vec3(0.0f, 0.0f, -1.0f);
        const glm::vec3 right = glm::cross(fwd, glm::vec3(0.0f, 1.0f, 0.0f));
        glm::vec2 move(glm::dot(player.Velocity, right), glm::dot(player.Velocity, fwd));
        move /= std::max(player.MoveSpeed, 0.1f);
        if (glm::length(move) > 1.0f) move = glm::normalize(move);
        f.MoveInput = player.Grounded ? move : glm::vec2(0.0f);
        f.Sprinting = player.Grounded && glm::length(glm::vec2(player.Velocity.x, player.Velocity.z)) > player.SprintSpeed * 0.9f;
    }
    gun.Step(*in.world, f);
    player.ViewKick += gun.TakeViewKick(); // the recoil's climb, on the view at the next update
    return gun.Spawned();
}

void AimFlashlight(const Player& player, Flashlight& flashlight, float gameDt) {
    const Camera eyeCam = player.EyeCamera();
    float hitDist = -1.0f;
    if ((flashlight.On || flashlight.Lit()) && PhysicsWorld::IsActive()) {
        const glm::vec3 from = eyeCam.Position, dir = eyeCam.Front();
        QueryFilter filter;
        filter.HitTriggers = 0;
        RaycastHit hit;
        if (PhysicsWorld::RaycastFiltered(&from.x, &dir.x, flashlight.ConvergeMax, filter, hit) && hit.Hit)
            hitDist = hit.Distance;
    }
    flashlight.Update(eyeCam, gameDt, hitDist);
}
