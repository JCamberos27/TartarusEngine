#include "WeaponActionTimeline.h"

#include <algorithm>

void WeaponActionTimeline::Start(const WeaponAction& action) {
    m_Action = &action;
    m_Time = 0.0f;
    m_Started = false;
}

void WeaponActionTimeline::Advance(float dt, std::vector<const WeaponEvent*>& fired) {
    if (!m_Action) return;
    const float from = m_Time;
    const float to = std::min(m_Action->Duration, m_Time + std::max(dt, 0.0f));
    const bool first = !m_Started;
    m_Started = true;
    m_Time = to;
    for (const WeaponEvent& e : m_Action->Events) // sorted by time
        if ((first ? e.Time >= from : e.Time > from) && e.Time <= to) fired.push_back(&e);
}

void WeaponController::Reset(const WeaponDefinition& def, bool draw) {
    m_Def = &def;
    m_Timeline.Stop();
    m_Ammo.Magazine = def.Fire.Magazine;
    m_Ammo.Chambered = def.Fire.Chamber;
    m_Mode = def.Fire.Modes.empty() ? WeaponFireMode::Semi : def.Fire.Modes.front();
    m_Holstered = false;
    m_Cooldown = 0.0f;
    m_Shots = 0;
    m_ReloadCancel = m_FireQueued = m_FireWhenRaised = false;
    m_Raising = 0.0f;
    m_Hammer = 0.0f;
    m_Pulling = false;
    m_Events.clear();
    m_ReloadHeld = -1.0f;
    m_IdleTime = 0.0f;
    m_Rng = 0x9E3779B9u;
    NextFidgetDelay();
    if (draw)
        if (const WeaponAction* a = def.FindAction("draw")) Begin(*a);
}

void WeaponController::NextFidgetDelay() {
    m_Rng ^= m_Rng << 13; // xorshift32: the same run of delays every time (the harness replays)
    m_Rng ^= m_Rng >> 17;
    m_Rng ^= m_Rng << 5;
    const float u = (float)(m_Rng >> 8) / 16777216.0f;
    m_FidgetDelay = kFidgetMinSeconds + (kFidgetMaxSeconds - kFidgetMinSeconds) * u;
}

bool WeaponController::AimAllowed() const {
    return m_Def && !m_Holstered && (!m_Timeline.Playing() || m_Timeline.Action()->Aimable);
}

int WeaponController::RoundsWanted() const {
    if (!m_Def) return 0;
    return std::max(0, m_Def->Fire.Magazine - m_Ammo.Magazine) + (m_Def->Fire.Chamber && !m_Ammo.Chambered ? 1 : 0);
}

bool WeaponController::PerRoundReloading() const {
    return m_Timeline.Is("reload_start") || m_Timeline.Is("reload_start_empty") || m_Timeline.Is("reload_loop");
}

std::string WeaponController::ReloadAction() const {
    if (!m_Def) return {};
    if (m_Def->ReloadKind() == WeaponReloadKind::PerRound) {
        if (RoundsWanted() == 0) return {};
        const bool chamberEmpty = m_Def->Fire.Chamber && !m_Ammo.Chambered;
        // A full tube behind an empty chamber: a pump gun just pumps.
        if (chamberEmpty && m_Ammo.Magazine >= m_Def->Fire.Magazine && m_Def->Fire.Cycle == WeaponCycle::Pump)
            return "pump";
        if (chamberEmpty && m_Def->FindAction("reload_start_empty")) return "reload_start_empty";
        return "reload_start";
    }
    if (m_Ammo.Magazine >= m_Def->Fire.Magazine && (m_Ammo.Chambered || !m_Def->Fire.Chamber)) return {};
    // An empty chamber always gets the empty reload, whose chamber event racks a round in: with a full magazine behind
    // it too (a reload cut off by a switch after the refill but before the rack), which a tac reload would leave dead.
    const bool empty = m_Def->Fire.Chamber ? !m_Ammo.Chambered : m_Ammo.Magazine == 0;
    if (empty && m_Def->FindAction("empty_reload")) return "empty_reload";
    return "tac_reload";
}

bool WeaponController::TryStart(const std::string& id) {
    if (!m_Def) return false;
    const WeaponAction* a = m_Def->FindAction(id);
    if (!a) return false;
    if (a->FirstPersonOnly && !m_FirstPerson) return false;
    const bool drawAction = id == "draw";
    if (m_Holstered != drawAction) return false; // holstered: only the draw; drawn: anything but the draw
    // Firing and a fidget can be cut short by anything; the others play to their end.
    if (m_Timeline.Playing() && !m_Timeline.Is("fire") && !m_Timeline.Action()->Fidget) return false;
    Begin(*a);
    return true;
}

bool WeaponController::HolsterForSwitch() {
    if (!m_Def || m_Holstered || m_Timeline.Is("holster")) return false;
    const WeaponAction* a = m_Def->FindAction("holster");
    if (!a) return false;
    m_ReloadCancel = m_FireQueued = m_FireWhenRaised = false;
    Begin(*a);
    return true;
}

void WeaponController::Begin(const WeaponAction& a) {
    m_Timeline.Start(a);
    if (m_Started.size() >= kStartedKept) m_Started.erase(m_Started.begin());
    m_Started.push_back(a.Id);
    if (a.Id == "draw") m_Holstered = false;
    // Its events at 0 fire now.
    m_Fired.clear();
    m_Timeline.Advance(0.0f, m_Fired);
    for (const WeaponEvent* e : m_Fired) Dispatch(*e);
}

void WeaponController::Dispatch(const WeaponEvent& e) {
    const WeaponFire& f = m_Def->Fire;
    if (e.Name == "shot") {
        if (f.Chamber) {
            m_Ammo.Chambered = false;
            if (f.Cycle == WeaponCycle::Self && m_Ammo.Magazine > 0) { // the bolt strips the next round
                --m_Ammo.Magazine;
                m_Ammo.Chambered = true;
            }
        } else if (m_Ammo.Magazine > 0) {
            --m_Ammo.Magazine;
        }
        ++m_Shots;
    } else if (e.Name == "ammo_refill") {
        m_Ammo.Magazine = f.Magazine;
    } else if (e.Name == "mag_out" && f.Cylinder) {
        // The crane out: the cylinder dumps every chamber, the live rounds with the hulls (they fly out as rounds).
        // Kept, a reload cut off before its refill left them firable while the next reload dumped them again.
        m_Ammo.Magazine = 0;
    } else if (e.Name == "chamber") {
        if (f.Chamber && !m_Ammo.Chambered && m_Ammo.Magazine > 0) {
            --m_Ammo.Magazine;
            m_Ammo.Chambered = true;
        }
    } else if (e.Name == "round_in") {
        if (f.Chamber && !m_Ammo.Chambered) m_Ammo.Chambered = true;
        else m_Ammo.Magazine = std::min(m_Ammo.Magazine + 1, f.Magazine);
    }
    m_Events.push_back({m_Timeline.Action() ? m_Timeline.Action()->Id : std::string(), e.Name, e.Time, m_Ammo.Total()});
}

void WeaponController::Fire() {
    const WeaponAction* fire = m_Def->FindAction("fire");
    if (!fire) return;
    Begin(*fire);
    m_Cooldown += m_Def->Fire.CycleSeconds();
}

void WeaponController::PullDoubleAction(float dt, bool wantFire, bool idleOrFiring) {
    // An action that takes the gun (a reload, a holster, an inspect) takes the pull with it; its clip has the hammer.
    if (!idleOrFiring) {
        m_Pulling = false;
        m_Hammer = 0.0f;
        return;
    }
    if (wantFire && !m_Pulling && m_Cooldown <= 0.0f) m_Pulling = true;
    if (!m_Pulling) return;
    m_Hammer = std::min(1.0f, m_Hammer + dt / m_Def->Fire.DoubleActionPull);
    if (m_Hammer < 1.0f) return;
    // The let-off: the hammer drops on a round, or on an empty chamber (a click, and the next pull waits the cycle too).
    m_Pulling = false;
    m_Hammer = 0.0f;
    if (m_Def->Fire.Chamber ? m_Ammo.Chambered : m_Ammo.Magazine > 0) {
        Fire();
    } else {
        m_Events.push_back({"", "dry_fire", 0.0f, m_Ammo.Total()});
        m_Cooldown += m_Def->Fire.CycleSeconds();
    }
}

const WeaponAction* WeaponController::Next(const std::string& finished) {
    const WeaponDefinition& d = *m_Def;
    if (finished == "fire") return d.Fire.Cycle == WeaponCycle::Pump ? d.FindAction("pump") : nullptr;
    if (d.ReloadKind() != WeaponReloadKind::PerRound) return nullptr;
    if (finished == "reload_start" || finished == "reload_start_empty" || finished == "reload_loop") {
        const int wanted = RoundsWanted();
        if (m_ReloadCancel || wanted == 0) return d.FindAction("reload_end");
        if (wanted == 1)
            if (const WeaponAction* last = d.FindAction("reload_loop_end")) return last;
        return d.FindAction("reload_loop");
    }
    return nullptr;
}

void WeaponController::Update(float dt, const WeaponInput& in) {
    m_Events.clear();
    m_Shots = 0;
    if (!m_Def) return;
    dt = std::max(dt, 0.0f);

    // Third person: a first-person-only action (the inspect, the mag check) stops, and none starts.
    m_FirstPerson = in.FirstPerson;
    if (!in.FirstPerson && m_Timeline.Playing() && m_Timeline.Action()->FirstPersonOnly) m_Timeline.Stop();

    // A fidget gives way to anything the player does: the trigger, the sights, a key, moving.
    if (m_Timeline.Playing() && m_Timeline.Action()->Fidget &&
        (in.FireHeld || in.FirePressed || in.ReloadPressed || in.ReloadHeld || in.HolsterPressed || in.InspectPressed ||
         in.MeleePressed || in.AimHeld || in.Moving))
        m_Timeline.Stop();

    // The trigger during a per-round reload: finish the round in hand, then out (only if there is something to fire),
    // and fire as it ends if the trigger is still down.
    if (in.FirePressed && (m_Ammo.Chambered || m_Ammo.Magazine > 0)) {
        if (PerRoundReloading()) m_ReloadCancel = m_FireQueued = true;
        if (m_Timeline.Is("reload_end") || m_Timeline.Is("reload_loop_end")) m_FireQueued = true;
    }

    // The playing action moves on; its events run its gameplay. One that ends hands the rest of the step to the next
    // in its chain (a few at most: every action lasts more than 0).
    bool fireAfterReload = false;
    float step = dt;
    for (int i = 0; i < 8 && m_Timeline.Playing(); ++i) {
        const float before = m_Timeline.Time();
        m_Fired.clear();
        m_Timeline.Advance(step, m_Fired);
        for (const WeaponEvent* e : m_Fired) Dispatch(*e);
        // A pump gun's fire ends at its cycle delay: the pump comes straight after the shot, as the old gun's did.
        const float delay = m_Def->Fire.Cycle == WeaponCycle::Pump && m_Timeline.Is("fire") ? m_Def->Fire.CycleDelay : 0.0f;
        const bool cut = delay > 0.0f && m_Timeline.Time() >= delay;
        if (!m_Timeline.Finished() && !cut) break;
        step = std::max(0.0f, before + step - (cut ? std::min(delay, m_Timeline.Action()->Duration) : m_Timeline.Action()->Duration));
        const std::string id = m_Timeline.Action()->Id;
        if (id == "holster") m_Holstered = true;
        m_Timeline.Stop();
        if (id == "reload_end" || id == "reload_loop_end") {
            fireAfterReload = m_FireQueued && in.FireHeld;
            m_ReloadCancel = m_FireQueued = false;
        }
        const WeaponAction* next = Next(id);
        if (!next) break;
        Begin(*next);
        if (!(step > 0.0f)) break;
    }

    // New actions.
    if (in.HolsterPressed) TryStart(m_Holstered ? "draw" : "holster");
    // R: with a mag check, a tap reloads as it's let go and a hold checks the magazine; without one it reloads now.
    const auto reload = [this] {
        const std::string id = ReloadAction();
        if (!id.empty()) TryStart(id);
    };
    const WeaponAction* check = m_Def->FindAction("mag_check");
    if (!check || (check->FirstPersonOnly && !in.FirstPerson)) {
        if (in.ReloadPressed) reload();
        m_ReloadHeld = -1.0f;
    } else {
        if (in.ReloadPressed) m_ReloadHeld = 0.0f;
        if (m_ReloadHeld >= 0.0f) {
            if (!in.ReloadHeld) { // let go (or a press and release in one step): a tap
                reload();
                m_ReloadHeld = -1.0f;
            } else if ((m_ReloadHeld += dt) >= kReloadHoldSeconds) {
                TryStart("mag_check");
                m_ReloadHeld = -1.0f;
            }
        }
    }
    if (in.InspectPressed) TryStart("inspect");
    if (in.MeleePressed) TryStart("melee");
    if (in.ModePressed && m_Def->Fire.Modes.size() > 1) {
        const auto& modes = m_Def->Fire.Modes;
        const auto at = std::find(modes.begin(), modes.end(), m_Mode);
        m_Mode = at == modes.end() || at + 1 == modes.end() ? modes.front() : *(at + 1);
        m_Events.push_back({"", m_Mode == WeaponFireMode::Auto ? "mode_auto" : "mode_semi", 0.0f, m_Ammo.Total()});
    }

    // The trigger: a semi gun fires once per press, an auto one while held, never faster than the cycle. The cooldown
    // runs down in step time and is never banked past zero while the trigger rests.
    m_Cooldown -= dt;
    bool wantFire = m_Mode == WeaponFireMode::Auto ? in.FireHeld : in.FirePressed;
    if (fireAfterReload) wantFire = true;
    // The trigger cuts a look at the gun (an inspect, a mag check: first person only, nothing to finish) or a fidget. A
    // fidget leaves the gun on target and fires at once; a look has it turned away, so the round waits for the gun to come
    // back up (kRaiseAfterCut) and leaves only if the trigger is still held then (not out of the side of an inspect).
    if (wantFire && !m_Holstered && m_Timeline.Playing() &&
        (m_Timeline.Action()->FirstPersonOnly || m_Timeline.Action()->Fidget)) {
        if (m_Timeline.Action()->FirstPersonOnly) {
            m_Raising = kRaiseAfterCut;
            m_FireWhenRaised = true;
        }
        m_Timeline.Stop();
    }
    if (m_Raising > 0.0f) {
        m_Raising -= dt;
        wantFire = false;
        if (!in.FireHeld) m_FireWhenRaised = false;
    } else if (m_FireWhenRaised) {
        m_FireWhenRaised = false;
        if (in.FireHeld) wantFire = true;
    }
    const bool idleOrFiring = !m_Holstered && (!m_Timeline.Playing() || m_Timeline.Is("fire"));
    // A pump gun with nothing in the chamber: the trigger works the pump instead.
    if (wantFire && m_Def->Fire.Cycle == WeaponCycle::Pump && !m_Ammo.Chambered && m_Ammo.Magazine > 0 &&
        !m_Holstered && !m_Timeline.Playing())
        TryStart("pump");
    if (m_Def->Fire.DoubleActionPull > 0.0f) {
        PullDoubleAction(dt, wantFire, idleOrFiring);
    } else if (wantFire && idleOrFiring) {
        const bool canShoot = m_Def->Fire.Chamber ? m_Ammo.Chambered : m_Ammo.Magazine > 0;
        if (canShoot && m_Cooldown <= 0.0f) Fire();
        // Auto fire at a step longer than the cycle: the rounds due this step, each from a fresh action.
        while (m_Mode == WeaponFireMode::Auto && m_Cooldown <= 0.0f &&
               (m_Def->Fire.Chamber ? m_Ammo.Chambered : m_Ammo.Magazine > 0))
            Fire();
    }
    if (m_Cooldown < 0.0f) m_Cooldown = 0.0f;

    // The fidget: after a while standing idle, the gun's own (the first action marked one).
    if (!m_Holstered && !m_Timeline.Playing() && !in.AimHeld && !in.Moving && !in.FireHeld && m_ReloadHeld < 0.0f) {
        m_IdleTime += dt;
        if (m_IdleTime >= m_FidgetDelay) {
            m_IdleTime = 0.0f;
            NextFidgetDelay();
            for (const WeaponAction& a : m_Def->Actions)
                if (a.Fidget) {
                    Begin(a);
                    break;
                }
        }
    } else {
        m_IdleTime = 0.0f;
    }
}
