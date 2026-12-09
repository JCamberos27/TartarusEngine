#pragma once
// The weapon's gameplay clock: one action at a time on its data timeline (WeaponDefinition.h), its events fired at the
// data's times, and the gun's rounds changed by them. Nothing here draws: the first-person player (and later the
// third-person body) reads the playing action and its time and poses its clips from them (WeaponTimeWarp).
//
// Event timing: the first Advance after Start covers [0, t] (so an event at 0 fires even on a zero step); each later one
// covers (previous t, t]. An event exactly at the action's end fires on the step that reaches the end; the action is
// then finished. Steps never skip an event however large they are.
#include "WeaponDefinition.h"

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

class WeaponActionTimeline {
public:
    void Start(const WeaponAction& action);
    void Stop() { m_Action = nullptr; m_Time = 0.0f; m_Started = false; }
    // Moves on by dt (clamped at the action's end) and appends the events crossed, in time order, to `fired`.
    void Advance(float dt, std::vector<const WeaponEvent*>& fired);

    bool Playing() const { return m_Action != nullptr; }
    bool Finished() const { return m_Action && m_Started && m_Time >= m_Action->Duration; }
    const WeaponAction* Action() const { return m_Action; }
    bool Is(const char* id) const { return m_Action && m_Action->Id == id; }
    float Time() const { return m_Time; }
    float Normalized() const { return m_Action && m_Action->Duration > 0.0f ? m_Time / m_Action->Duration : 0.0f; }

private:
    const WeaponAction* m_Action = nullptr;
    float m_Time = 0.0f;
    bool m_Started = false; // the first Advance (which covers t = 0) has run
};

// The rounds in the gun: the magazine (or tube) and the chamber.
struct WeaponAmmo {
    int Magazine = 0;
    bool Chambered = false;
    int Total() const { return Magazine + (Chambered ? 1 : 0); }
};

// One frame of the player's weapon input.
struct WeaponInput {
    bool FireHeld = false;
    bool FirePressed = false;  // this frame
    bool ReloadPressed = false;
    bool ReloadHeld = false;     // R down: held kReloadHoldSeconds it checks the magazine, a tap reloads (as it's let go)
    bool HolsterPressed = false; // holsters a drawn gun, draws a holstered one
    bool InspectPressed = false;
    bool MeleePressed = false;
    bool ModePressed = false;    // the next of the weapon's fire modes
    bool AimHeld = false;
    bool Moving = false; // walking, running or in the air: no fidget starts, and one playing stops
    bool FirstPerson = true; // the view: a first-person-only action (WeaponAction::FirstPersonOnly) needs it
};

// Something the weapon did this step, for the presentation and the log.
struct WeaponEventRecord {
    std::string Action;
    std::string Event;
    float Time = 0.0f;  // the event's time on the action's timeline
    int AmmoAfter = 0;  // rounds in the gun once the event's gameplay ran
};

// The weapon's state machine: idle, firing (the trigger, the cadence, semi or auto), the reloads (tac when there's a
// round left, empty when dry; a shotgun's per-round chain), the pump, draw / holster, inspect, the mag check (R held),
// the melee, the idle fidget (the regrip: WeaponAction::Fidget); and the rounds. Sprint is not an action (the first-person arms' sprint clips are presentation only: FirstPersonWeapon::MovementLayer).
//
// Chains (an action that ends starts the next itself, the step's leftover time carried into it so nothing stalls):
//   fire -> pump                                   (fire.cycle pump; a fire cut short by another action skips it, and
//                                                   the trigger on the empty chamber then pumps)
//   reload_start[_empty] -> reload_loop ... -> reload_end, or -> reload_loop_end for the last round when the gun has it
//   The trigger during a per-round reload (with a round to fire once it ends) finishes the round in hand, then
//   reload_end; still held when the reload ends, the gun fires.
class WeaponController {
public:
    // R held this long checks the magazine (a gun with a mag_check, in first person if it is first-person only; else R
    // reloads as it goes down).
    static constexpr float kReloadHoldSeconds = 0.35f;
    // Standing idle (drawn, nothing playing, the sights down, not moving) this long, a random time in the range, the
    // gun's fidget plays; the old guns' 10..20 s.
    static constexpr float kFidgetMinSeconds = 10.0f, kFidgetMaxSeconds = 20.0f;

    // A full, drawn gun with nothing playing (`draw`: start the draw action instead).
    void Reset(const WeaponDefinition& def, bool draw);
    void Update(float dt, const WeaponInput& in);

    const WeaponDefinition* Definition() const { return m_Def; }
    const WeaponActionTimeline& Timeline() const { return m_Timeline; }
    const WeaponAmmo& Ammo() const { return m_Ammo; }
    void SetAmmo(const WeaponAmmo& a) { m_Ammo = a; }
    bool Holstered() const { return m_Holstered; }
    WeaponFireMode Mode() const { return m_Mode; }
    // The events of the last Update, in order (shots included).
    const std::vector<WeaponEventRecord>& Events() const { return m_Events; }
    int ShotsThisStep() const { return m_Shots; }
    // The actions begun since the last take (by Update, a chain, or TryStart between Updates), oldest first: the sound of a draw,
    // a holster, a reload's start. The caller empties it; nobody taking it keeps only the last kStartedKept.
    std::vector<std::string> TakeStarted() { return std::exchange(m_Started, {}); }
    static constexpr size_t kStartedKept = 16;
    // A double-action gun (WeaponFire::DoubleActionPull): how far back its hammer is (0 down, 1 at the let-off), and
    // whether a pull is under way. The round leaves, and the hammer drops, as it gets to 1.
    float Hammer() const { return m_Hammer; }
    bool Pulling() const { return m_Pulling; }
    // The sights may be up: drawn, and nothing playing but an aimable action (WeaponAction::Aimable: fire, a pump).
    bool AimAllowed() const;
    // What R does now: "tac_reload", "empty_reload"; a per-round gun's "reload_start" or "reload_start_empty" (its
    // chamber empty); a pump gun with a full tube and an empty chamber pumps; "" when there is nothing to load.
    std::string ReloadAction() const;
    // Starts an action by id if the gun can (not mid draw / holster / reload; a fire or a fidget gives way; a
    // first-person-only one only in first person, as of the last Update); false if it can't or doesn't exist.
    bool TryStart(const std::string& id);
    // A weapon switch: the holster now, whatever is playing (a reload stops where it is: the rounds it already loaded
    // stay, the rest don't come). False when holstered or holstering already, or the gun has no holster.
    bool HolsterForSwitch();
    // The gun put away at once (a weapon that isn't in hand: the next draw brings it out).
    void SetHolstered() { m_Timeline.Stop(); m_Holstered = true; m_ReloadCancel = m_FireQueued = false; }

private:
    void Begin(const WeaponAction& a);
    void Dispatch(const WeaponEvent& e);
    void Fire();
    // A double-action gun's trigger this step (WeaponFire::DoubleActionPull).
    void PullDoubleAction(float dt, bool wantFire, bool idleOrFiring);
    // The action that follows `finished` on its own (see Chains above), or null.
    const WeaponAction* Next(const std::string& finished);
    int RoundsWanted() const; // rounds a per-round reload still has to load (tube and chamber)
    bool PerRoundReloading() const;

    const WeaponDefinition* m_Def = nullptr;
    WeaponActionTimeline m_Timeline;
    WeaponAmmo m_Ammo;
    WeaponFireMode m_Mode = WeaponFireMode::Semi;
    bool m_Holstered = false;
    float m_Cooldown = 0.0f; // s until the next round may leave
    // The trigger cut an inspect or a mag check: s until the gun is back up (FirstPersonWeapon::kLookBackSeconds, 0.2 s,
    // and a frame), and whether the round goes then (the trigger still held).
    static constexpr float kRaiseAfterCut = 0.22f;
    float m_Raising = 0.0f;
    float m_Hammer = 0.0f;   // a double-action gun's hammer, 0 down .. 1 at the let-off
    bool m_Pulling = false; // its trigger is on the way back
    bool m_FireWhenRaised = false;
    int m_Shots = 0;
    std::vector<std::string> m_Started;
    bool m_ReloadCancel = false; // the trigger came during a per-round reload: reload_end after the round in hand
    bool m_FireQueued = false;   // the trigger came during a per-round reload: fire as it ends, if still held
    bool m_FirstPerson = true; // the last Update's view
    float m_ReloadHeld = -1.0f; // s R has been held towards a mag check (-1: not down, or its press is spent)
    float m_IdleTime = 0.0f;    // s standing idle (the fidget's clock)
    float m_FidgetDelay = 0.0f; // s idle before the next fidget
    std::uint32_t m_Rng = 0x9E3779B9u;
    void NextFidgetDelay();
    std::vector<WeaponEventRecord> m_Events;
    std::vector<const WeaponEvent*> m_Fired;
};
