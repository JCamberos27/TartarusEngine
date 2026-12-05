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
    m_Events.clear();
    if (draw)
        if (const WeaponAction* a = def.FindAction("draw")) Begin(*a);
}

bool WeaponController::AimAllowed() const {
    return m_Def && !m_Holstered && (!m_Timeline.Playing() || m_Timeline.Is("fire"));
}

std::string WeaponController::ReloadAction() const {
    if (!m_Def) return {};
    if (m_Def->ReloadKind() == WeaponReloadKind::PerRound)
        return m_Ammo.Magazine < m_Def->Fire.Magazine ? "reload_start" : std::string();
    if (m_Ammo.Magazine >= m_Def->Fire.Magazine && (m_Ammo.Chambered || !m_Def->Fire.Chamber)) return {};
    return m_Ammo.Magazine > 0 || m_Ammo.Chambered ? "tac_reload" : "empty_reload";
}

bool WeaponController::TryStart(const std::string& id) {
    if (!m_Def) return false;
    const WeaponAction* a = m_Def->FindAction(id);
    if (!a) return false;
    const bool drawAction = id == "draw";
    if (m_Holstered != drawAction) return false; // holstered: only the draw; drawn: anything but the draw
    // Firing can be cut short by anything; the others play to their end.
    if (m_Timeline.Playing() && !m_Timeline.Is("fire")) return false;
    Begin(*a);
    return true;
}

void WeaponController::Begin(const WeaponAction& a) {
    m_Timeline.Start(a);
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
            if (m_Ammo.Magazine > 0) { // the bolt strips the next round
                --m_Ammo.Magazine;
                m_Ammo.Chambered = true;
            }
        } else if (m_Ammo.Magazine > 0) {
            --m_Ammo.Magazine;
        }
        ++m_Shots;
    } else if (e.Name == "ammo_refill") {
        m_Ammo.Magazine = f.Magazine;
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

void WeaponController::Update(float dt, const WeaponInput& in) {
    m_Events.clear();
    m_Shots = 0;
    if (!m_Def) return;
    dt = std::max(dt, 0.0f);

    // The playing action moves on; its events run its gameplay.
    if (m_Timeline.Playing()) {
        m_Fired.clear();
        m_Timeline.Advance(dt, m_Fired);
        for (const WeaponEvent* e : m_Fired) Dispatch(*e);
        if (m_Timeline.Finished()) {
            if (m_Timeline.Is("holster")) m_Holstered = true;
            m_Timeline.Stop();
        }
    }

    // New actions.
    if (in.HolsterPressed) TryStart(m_Holstered ? "draw" : "holster");
    if (in.ReloadPressed) {
        const std::string reload = ReloadAction();
        if (!reload.empty()) TryStart(reload);
    }
    if (in.InspectPressed) TryStart("inspect");
    if (in.ModePressed && m_Def->Fire.Modes.size() > 1) {
        const auto& modes = m_Def->Fire.Modes;
        const auto at = std::find(modes.begin(), modes.end(), m_Mode);
        m_Mode = at == modes.end() || at + 1 == modes.end() ? modes.front() : *(at + 1);
        m_Events.push_back({"", m_Mode == WeaponFireMode::Auto ? "mode_auto" : "mode_semi", 0.0f, m_Ammo.Total()});
    }

    // The trigger: a semi gun fires once per press, an auto one while held, never faster than the cycle. The cooldown
    // runs down in step time and is never banked past zero while the trigger rests.
    m_Cooldown -= dt;
    const bool wantFire = m_Mode == WeaponFireMode::Auto ? in.FireHeld : in.FirePressed;
    const bool idleOrFiring = !m_Holstered && (!m_Timeline.Playing() || m_Timeline.Is("fire"));
    if (wantFire && idleOrFiring) {
        const bool canShoot = m_Def->Fire.Chamber ? m_Ammo.Chambered : m_Ammo.Magazine > 0;
        if (canShoot && m_Cooldown <= 0.0f) Fire();
        // Auto fire at a step longer than the cycle: the rounds due this step, each from a fresh action.
        while (m_Mode == WeaponFireMode::Auto && m_Cooldown <= 0.0f &&
               (m_Def->Fire.Chamber ? m_Ammo.Chambered : m_Ammo.Magazine > 0))
            Fire();
    }
    if (m_Cooldown < 0.0f) m_Cooldown = 0.0f;
}
