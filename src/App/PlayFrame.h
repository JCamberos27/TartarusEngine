#pragma once
#include <atomic>
#include <cstdint>

#include "Env.h"
#include "Jobs.h"
#include "SystemScheduler.h"
#include "FxSpriteRenderer.h"
#include "Renderer.h"
#include "Game/Weapons/ShotImpacts.h"
#include "Game/Weapons/FirstPersonWeapon.h"
#include "Game/Weapons/WeaponLoadout.h"
#include "Game/ViewMotion.h"
#include "Game/Audio/PlayerAudio.h"
#include "Game/Audio/WeaponAudio.h"
#include "Renderer/Resources/AssetLibrary.h" // AsyncHandle

struct Flashlight;
class Player;
class PlayerBody;
struct PlayState;
class World;
struct WeaponPickupComponent;

// What Play's per-frame simulation step reads, gathered once per frame (the Renderer/ShadowFrame pattern: pointers to
// the session's long-lived objects, no ownership).
struct PlayFrameInputs {
    // This frame
    float dt = 0.0f;      // real time
    float gameDt = 0.0f;  // the game clock's step (time-scaled, 0 while paused)
    bool simThisFrame = false;
    bool gameHasInput = false;
    bool devKeys = false;
    bool physicsDebugInput = false; // the editor's physics-debug input pref (EditorSettings::PhysicsDebugInput)
    std::uint64_t frameIndex = 0;
    PlayState* play = nullptr; // Play's state bits (App/PlayState.h)

    World* world = nullptr;
    AssetLibrary* assets = nullptr;

    // The player (the bodiless walker) and its flashlight
    Player* player = nullptr;
    Flashlight* flashlight = nullptr;
    PlayerBody* body = nullptr; // the player's animated body (inactive: the bodiless walker)
};

// Play's per-frame simulation: interact (doors, light switches), the physics step, the light flickers, the player's move
// and look, the flashlight.
class PlayFrame {
public:
    // The gun in hand at the start is known before anything loads (the smoke harness holds it from the start).
    PlayFrame() {
        m_Loadout.Reset(kSlots, StartingSlot());
        BuildSystems();
    }
    ~PlayFrame() {
        m_StopClipRead = true;
        m_ClipRead.wait();
    }

    // The step itself: main calls it only when gameplay advances this frame (playing and not paused, or a Step). Its
    // systems (BuildSystems) run on the scheduler (Scene/SystemScheduler).
    void Simulate(const PlayFrameInputs& in);
    const SystemScheduler& Systems() const { return m_Systems; }

    // Play is over (called every frame while not playing): the weapons' rig entities go.
    void EndPlay(World& world) {
        for (FirstPersonWeapon& w : m_Weapons) {
            w.Despawn(world);
            w.ThirdPersonMuzzle = nullptr;
        }
        for (bool& failed : m_BodyArmFailed) failed = false;
        for (int slot = 0; slot < kSlots; ++slot) {
            m_Owned[slot] = StartArmed; // the next Play starts as the game does
            m_OwnedParts[slot].clear();
            if (!StartArmed && m_Weapons[slot].Fitted() >= 0) m_Weapons[slot].SetFitted(-1); // no part not picked up
        }
        m_DrawOnSpawn = -1;
        m_Hud = InteractHud{};
        m_Shake = m_LocoView = m_ActionView = CameraEffectApplied{};
        m_ViewMotion.Reset();
        m_Impacts.Clear(world); // the holes and what is still flying
        m_PlayerAudio.Reset();
        m_Casings.Clear(world);
        m_FirstShotWarm = false;
        m_CaseWarm.clear();
        Renderer::Get().Fx().BeginFrame(); // no muzzle smoke left hanging in the editor
    }

    // The guns the player carries (Game/Weapons), one slot each: the AK, the 870, the .38, the Makarov. TARTARUS_WEAPON
    // picks the one in hand at the start (a file not in the loadout takes the first slot).
    static constexpr int kSlots = 4;
    static constexpr int kReservedCases = 32; // per kind of case, made at Play's start (past a magazine: the pile's own reuse takes over)
    // The view switch's blink: how far the body is run on while the eyes are shut (s), in this many steps.
    static constexpr float kBlinkSettleSeconds = 0.5f;
    static constexpr int kBlinkSettleSteps = 10;
    static constexpr const char* kLoadout[kSlots] = {"weapons/aks74u.weapon.json", "weapons/remington870.weapon.json",
                                                     "weapons/revolver38.weapon.json", "weapons/makarov.weapon.json"};
    // The gun in hand (or being put away / drawn): its first-person arms and weapon, ammo and actions.
    FirstPersonWeapon& Weapon() { return m_Weapons[m_Loadout.Active()]; }
    FirstPersonWeapon& WeaponInSlot(int slot) { return m_Weapons[slot]; }
    const WeaponLoadout& Loadout() const { return m_Loadout; }
    // Where rounds strike: holes, chips, dust and sparks (every gun's).
    ShotImpacts& Impacts() { return m_Impacts; }
    ShellCasings& Casings() { return m_Casings; }
    // Tests and shots: ask for a slot as keys 1 / 2 do (consumed by the next step).
    int ScriptSelect = -1;
    // The player starts unarmed and picks guns up (Weapon Pickup, E). The harnesses (smoke, perf, editor tests) and a
    // TARTARUS_WEAPON run start with all of them, as they always have: set by the app before the first Play.
    bool StartArmed = false;
    // Whether slot `slot`'s gun is carried (picked up, or StartArmed).
    bool Owned(int slot) const { return slot >= 0 && slot < kSlots && m_Owned[slot]; }
    // A gun in hand (carried, in the active slot).
    bool Armed() const { return Owned(m_Loadout.Active()); }
    // Picks up `file`'s gun (its slot; false when no slot carries that file, or it is carried already): it is drawn.
    bool Give(const std::string& file);
    // The slot that carries `file` (-1 none).
    static int SlotOf(const std::string& file);
    // Picks up attachment `id` of `file`'s gun (Toggle Suppressor puts it on and off from then on); with that gun in
    // hand it goes on at once. False when no slot carries that file, or it is had already.
    bool GiveAttachment(const std::string& file, const std::string& id);
    // What the crosshair is on this frame (the player's own view, within reach): what Interact (its key) would do there,
    // "E  Pick up Volkov-74U". The Game view draws it under the crosshair, and rings the crosshair.
    struct InteractHud {
        bool OnSomething = false;
        std::string Prompt;
    };
    const InteractHud& Hud() const { return m_Hud; }
    // Whether slot `slot`'s gun has attachment `id` to put on (picked up, or StartArmed).
    bool HasAttachment(int slot, const std::string& id) const;
    // The first-person view's own motion (Game/ViewMotion.h): the locomotion's lean, stride roll and landing, and the
    // view following the gun through an action. Off: the camera only bobs with the head and kicks with the shots.
    // TARTARUS_VIEW_MOTION=0 starts it off (A/B captures, --perf-bench).
    bool ViewMotionOn = Env::Int(Env::Var::ViewMotion, 1) != 0;
    ViewMotion& Motion() { return m_ViewMotion; }

private:
    // The step's systems, declared once (PlayFrame.cpp), and each one's body. m_In: this step's inputs, while it runs.
    void BuildSystems();
    void SpectateRestore();
    void Interact();
    void PlayerMove();
    void Physics();
    void PhysicsResults();
    void LightFlickers();
    void PlayerStep();
    void Spectate();
    SystemScheduler m_Systems;
    const PlayFrameInputs* m_In = nullptr;

    // Loads the weapons (once), spawns them, runs a switch and the gun in hand's gameplay step; false when there is no
    // weapon in hand.
    bool StepWeapon(const PlayFrameInputs& in, FirstPersonWeapon::Frame& f);
    // What a gun's first shot would load in its own frame, loaded at Play's start instead (WarmFirstShot).
    // The spent cases' meshes and materials come in on the loader's threads: each case's programs are compiled the
    // frame both land (WarmCases), one case a frame.
    void WarmFirstShot(const PlayFrameInputs& in);
    void WarmCases(World& world, AssetLibrary& assets);
    struct CaseWarm {
        std::string Model, Material;
        AssetLibrary::AsyncHandle MeshLoad, MaterialLoad;
    };
    std::vector<CaseWarm> m_CaseWarm;
    int m_CasePrograms = 0, m_CasesMade = 0;
    double m_CaseCompileMs = 0.0;
    void Select(int slot);
    // A pickup as the player sees it: the gun's or the attachment's display name.
    std::string PickupName(const WeaponPickupComponent& p) const;
    // TARTARUS_WEAPON's slot (0 when unset, or a file not in the loadout: it takes the first slot).
    static int StartingSlot();

    FirstPersonWeapon m_Weapons[kSlots];
    WeaponLoadout m_Loadout;
    ShotImpacts m_Impacts;
    PlayerAudio m_PlayerAudio;   // footsteps, clothes, jump and landing (Game/Audio/PlayerAudio.h)
    WeaponAudio m_WeaponAudio;   // the guns' events as sounds (Game/Audio/WeaponAudio.h)
    ShellCasings m_Casings;
    bool m_WeaponLoadTried = false;
    bool m_FirstShotWarm = false; // this Play's WarmFirstShot has run (EndPlay clears it)
    // The guns not carried at the start: their animation files read on this thread once Play starts (~1.2 s a gun), so
    // a pickup only binds them (it read them on the spot: a 1-1.4 s hitch).
    Jobs::Task<void> m_ClipRead; // on the background lane
    std::atomic<bool> m_StopClipRead{false};
    CameraEffectApplied m_Shake; // the gun's camera shake on the player's camera this frame, taken off before the next
    CameraEffectApplied m_LocoView, m_ActionView; // the view's own motion this frame (ViewMotion), likewise
    glm::mat4 m_BodyGunWorld{1.0f}; // FirstPersonWeapon::Frame::BodyGunWorld's storage this frame
    ViewMotion m_ViewMotion;
    bool m_BodyArmFailed[kSlots] = {}; // that slot's gun could not be put on the body this Play (logged once)
    bool m_Owned[kSlots] = {};         // carried this Play (StartArmed: all of them)
    int m_DrawOnSpawn = -1;            // a gun picked up with none in hand: drawn once it is spawned
    InteractHud m_Hud;
    std::vector<std::string> m_OwnedParts[kSlots]; // attachments picked up this Play, per gun (StartArmed: all)
};

// The player's flashlight follows the eye and is aimed in at the crosshair's hit (as the gun's aim ray: from the
// eye, triggers ignored). Every frame while playing as the player, before the lights are gathered.
void AimFlashlight(const Player& player, Flashlight& flashlight, float gameDt);
