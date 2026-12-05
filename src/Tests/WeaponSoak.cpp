#include "Tests/WeaponSoak.h"

#include "Game/Weapons/FirstPersonWeapon.h"
#include "Env.h"
#include "Log.h"
#include "Player.h"

#include <cmath>
#include <cstdio>
#include <iostream>

void WeaponSoak::Reset() {
    auto select = std::move(SelectWeapon);
    *this = WeaponSoak(m_Dir);
    SelectWeapon = std::move(select);
    m_Seed ^= (unsigned)Env::Int(Env::Var::WeaponSoakSeed, 0) * 2654435761u;
    if (m_Seed == 0) m_Seed = 1;
    std::cout << "[WeaponSoak] seed " << Env::Int(Env::Var::WeaponSoakSeed, 0) << std::endl;
}

unsigned WeaponSoak::Rand() {
    m_Seed ^= m_Seed << 13;
    m_Seed ^= m_Seed >> 17;
    m_Seed ^= m_Seed << 5;
    return m_Seed;
}

void WeaponSoak::BeforeFrame(Player& p, FirstPersonWeapon* w) {
    if (!Enabled() || Done()) return;
    const float dt = 1.0f / 60.0f; // the script's own clock: it changes its mind in frames, not seconds
    p.ScriptedMove = true;
    p.ScriptToggleView = p.ScriptSwapShoulder = p.ScriptJump = false;
    // A new move every 0.3 - 2 s: stand, walk, jog (the sprint arms), any direction; sometimes crouched.
    if ((m_MoveLeft -= dt) <= 0.0f) {
        m_MoveLeft = 0.3f + 1.7f * Rand01();
        const unsigned r = Rand() % 10;
        const float a = 6.2831853f * Rand01();
        p.ScriptMove = r < 3 ? glm::vec2(0.0f) : r < 6 ? glm::vec2(0.0f, 1.0f) : glm::vec2(std::cos(a), std::sin(a));
        p.ScriptWalk = Rand() % 3 == 0;
        p.ScriptCrouch = Rand() % 8 == 0;
    }
    if ((m_AimLeft -= dt) <= 0.0f) {
        m_AimLeft = 0.2f + 1.5f * Rand01();
        p.ScriptAim = Rand() % 3 == 0;
    }
    // The view swapped every ~8 s on average (the dolly both ways).
    if (Rand() % 480 == 0) p.ScriptToggleView = true;
    if (!w || !w->Spawned()) return;
    WeaponInput& in = w->ScriptInput;
    if (m_HoldFireLeft > 0.0f) {
        m_HoldFireLeft -= dt;
        in.FireHeld = true;
    }
    const unsigned r = Rand() % 1000;
    if (r < 25) in.FirePressed = in.FireHeld = true;                      // ~1.5 presses a second
    else if (r < 29) m_HoldFireLeft = 0.2f + 1.0f * Rand01();             // a held burst
    else if (r < 36) in.ReloadPressed = true;
    else if (r < 38) in.HolsterPressed = true;
    else if (r < 40) in.InspectPressed = true;
    else if (r < 42) in.ModePressed = true;
    else if (r < 45 && SelectWeapon) { // a switch every ~5 s, sometimes to the gun already in hand
        SelectWeapon((int)(Rand() % 2));
        ++m_Switches;
    }
}

void WeaponSoak::AfterFrame(Player& p, FirstPersonWeapon* w, const Capture& capture) {
    if (!Enabled() || Done()) return;
    const int frame = m_Frame++;
    if (w && w->Spawned()) m_Shots += w->Controller().ShotsThisStep();
    if (Done()) {
        p.ScriptedMove = false;
        p.ScriptAim = p.ScriptWalk = p.ScriptCrouch = false;
        char line[256];
        std::snprintf(line, sizeof(line),
                      "[WeaponSoak] %d frames, %d judged: %d pop(s), worst step %.3f m; %d shots, %d view swaps, %d switch presses",
                      kFrames, m_Judged, m_Pops, m_WorstStep, m_Shots, m_Swaps, m_Switches);
        std::cout << line << std::endl;
        return;
    }
    if (!w || !w->Spawned()) return;
    const bool fp = p.ShowFirstPersonRig();
    if (p.ScriptToggleView) ++m_Swaps;
    const bool newGun = w != m_LastGun;
    m_LastGun = w;
    // A hidden rig (holstered, or the frame it hides) can't pop on screen: not judged.
    if (!fp || p.ScriptToggleView || newGun || !w->Visible()) {
        m_Have = false;
        m_Quiet = 3;
        return;
    }
    const glm::mat4 view = p.Cam.ViewMatrix();
    const glm::vec3 muzzle = glm::vec3(view * w->MuzzleWorld()[3]);
    if (!std::isfinite(muzzle.x) || !std::isfinite(muzzle.y) || !std::isfinite(muzzle.z)) {
        Log::Error("[WeaponSoak] frame " + std::to_string(frame) + ": the gun's muzzle is not finite");
        m_Have = false;
        return;
    }
    if (w->Controller().ShotsThisStep() > 0) m_Quiet = 3;
    const WeaponActionTimeline& tl = w->Controller().Timeline();
    char what[160];
    std::snprintf(what, sizeof(what), "action '%s' t=%.3f aim=%.2f move clip=%d w=%.2f%s%s",
                  tl.Playing() ? tl.Action()->Id.c_str() : "", tl.Time(), w->AimWeight(), (int)w->MoveLayer().Current,
                  w->MoveLayer().Weight, w->Controller().Holstered() ? " holstered" : "", w->Visible() ? "" : " hidden");
    if (m_Have) {
        const float step = glm::length(muzzle - m_Prev);
        // Judge the previous step now that the one after it is known.
        if (m_Quiet <= 0 && m_StepPrevPrev >= 0.0f) {
            ++m_Judged;
            m_WorstStep = std::max(m_WorstStep, m_StepPrev);
            if (m_StepPrev > kPopMetres && m_StepPrev > kPopRatio * std::max(m_StepPrevPrev, step)) {
                ++m_Pops;
                char line[400];
                std::snprintf(line, sizeof(line), "[WeaponSoak] pop at frame %d: %.3f m (before %.3f, after %.3f); %s",
                              frame - 1, m_StepPrev, m_StepPrevPrev, step, m_PrevWhat.c_str());
                std::cout << line << std::endl;
                if (m_Captures < kMaxCaptures && capture) capture(m_Dir, "soak_pop_" + std::to_string(m_Captures++));
            }
        }
        if (m_Quiet > 0) --m_Quiet;
        m_StepPrevPrev = m_StepPrev;
        m_StepPrev = step;
    } else {
        m_StepPrevPrev = -1.0f;
        m_StepPrev = 0.0f;
    }
    m_Prev = muzzle;
    m_PrevWhat = what;
    m_Have = true;
}
