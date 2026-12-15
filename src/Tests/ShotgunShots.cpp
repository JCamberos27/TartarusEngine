// TARTARUS_SHOTGUN_SHOTS (with TARTARUS_WEAPON naming a shotgun): the armed harness's sequence for the 870. Its hold
// from the side, walking, jogging and running; the shot and the pump from off either shoulder; the per-round reload
// (tactical and from empty) from the left and from the front; crouched; holster onto the back, the gun on the back,
// and the draw. Stills, and video frames with TARTARUS_SHOTS_VIDEO. The per-step measures go to <dir>/rifle_frames.csv as the rifle's do.
#include "Tests/LocomotionShots.h"
#include "Core/Env.h"

#include "Game/Weapons/FirstPersonWeapon.h"
#include "Player.h"
#include "PlayerBody.h"

#include <cmath>
#include <iostream>

namespace {
void Boom(Player& p, float back, float pitch, float shoulder = 0.35f) {
    p.View.Config.BoomLength = p.View.Config.AimBoomLength = back;
    p.View.Config.ShoulderOffset = p.View.Config.AimShoulderOffset = shoulder;
    p.View.Config.ShoulderHeight = p.View.Config.AimShoulderHeight = 0.0f;
    p.Cam.Pitch = pitch;
}

void Move(Player& p, glm::vec2 move, bool walk = false, bool sprint = false, bool crouch = false, bool aim = false) {
    p.ScriptedMove = true;
    p.ScriptMove = move;
    p.ScriptWalk = walk;
    p.ScriptSprint = sprint;
    p.ScriptCrouch = crouch;
    p.ScriptJump = false;
    p.ScriptAim = aim;
    p.ScriptToggleView = p.ScriptSwapShoulder = false;
}
} // namespace

void LocomotionShots::BuildShotgun() {
    const glm::vec2 right(1.0f, 0.0f), fwd(0.0f, 1.0f), none(0.0f);
    auto seg = [&](const char* name, int frames, std::function<void(Player&, PlayerBody*, int)> drive, std::vector<Shot> shots = {}) {
        m_Segs.push_back({name, frames, Env::Flag(Env::Var::ShotsVideo), std::move(drive), std::move(shots)});
    };
    auto gun = [this]() -> WeaponInput* { return m_Weapon ? &m_Weapon->ScriptInput : nullptr; };
    auto drawn = [this]() { return m_Weapon && !m_Weapon->Controller().Holstered(); };
    auto ammo = [this](int rounds, bool chambered) {
        if (m_Weapon) m_Weapon->Controller().SetAmmo({rounds, chambered});
    };
    // Down the runway, the camera wide off a shoulder (-1 left: the left hand's side).
    auto offShoulder = [this](Player& p, float side, float back = 1.9f, float pitch = -12.0f) {
        GoHome(p);
        p.Cam.Yaw = p.FacingYaw = m_Heading + 90.0f;
        p.View.SetThirdPerson(true);
        p.View.SetShoulder(side);
        Boom(p, back, pitch, 1.3f);
        p.View.Snap();
    };
    // Facing down the runway, the camera round in front of him (not aiming: the facing holds).
    auto front = [this](Player& p, float side) {
        GoHome(p);
        p.FacingYaw = m_Heading + 90.0f;
        p.Cam.Yaw = m_Heading + 90.0f + side * 150.0f;
        p.View.SetThirdPerson(true);
        p.View.SetShoulder(1.0f);
        Boom(p, 2.0f, -12.0f);
        p.View.Snap();
    };

    seg("870 setup", 90, [=](Player& p, PlayerBody* b, int f) {
        if (f == 0) {
            if (!m_Weapon || m_Weapon->Definition().Class != WeaponClass::Shotgun) {
                std::cout << "[ShotgunShots] FAIL the player's weapon is not a shotgun (set TARTARUS_WEAPON)" << std::endl;
                ++m_Failures;
            }
            p.View.SetThirdPerson(true);
            p.View.SetShoulder(1.0f);
            Boom(p, 2.6f, -8.0f);
            FindRunway(p);
            p.View.Snap();
            if (b) b->ResetMeters();
        }
        if (f == 1 && !drawn())
            if (WeaponInput* w = gun()) w->HolsterPressed = true; // draw
        if (f == 2) ammo(4, true);
        Move(p, none);
    }, {{80, "870_hold_side"}});
    seg("870 walk", 150, [=](Player& p, PlayerBody*, int) { Move(p, right, true); }, {{130, "870_walk"}});
    seg("870 jog", 120, [=](Player& p, PlayerBody*, int) { Move(p, right); }, {{100, "870_jog"}});
    seg("870 run", 120, [=](Player& p, PlayerBody*, int) { Move(p, right, false, true); }, {{100, "870_run"}});
    seg("870 stop", 80, [=](Player& p, PlayerBody*, int) { Move(p, none); }, {{70, "870_stopped"}});
    // Shouldered: standing, walking, jogging and crouch-walking aimed (off the right shoulder: the cheek on the stock).
    seg("870 aim idle", 120, [=](Player& p, PlayerBody*, int f) {
        if (f == 0) offShoulder(p, 1.0f);
        Move(p, none, false, false, false, true);
    }, {{100, "870_aim_idle"}});
    seg("870 aim walk", 150, [=](Player& p, PlayerBody*, int) { Move(p, right, true, false, false, true); }, {{130, "870_aim_walk"}});
    seg("870 aim jog", 120, [=](Player& p, PlayerBody*, int) { Move(p, right, false, false, false, true); }, {{100, "870_aim_jog"}});
    seg("870 crouch aim walk", 150, [=](Player& p, PlayerBody*, int f) {
        if (f == 0) offShoulder(p, 1.0f);
        Move(p, right, true, false, true, true);
    }, {{130, "870_crouch_aim_walk"}});

    // The shot (0.7 s) and the pump chained after it (back at 0.133 s, home at 0.3 s): fire at 20.
    for (int side = 0; side < 2; ++side) {
        const float s = side == 0 ? -1.0f : 1.0f;
        const std::string n = side == 0 ? "870_left_" : "870_right_";
        seg(side == 0 ? "870 fire and pump, left" : "870 fire and pump, right", 140, [=](Player& p, PlayerBody*, int f) {
            if (f == 0) {
                offShoulder(p, s);
                ammo(4, true);
            }
            if (WeaponInput* w = gun(); w && f == 40) w->FirePressed = w->FireHeld = true;
            Move(p, none, false, false, false, true);
        }, {{36, n + "aim"}, {42, n + "kick"}, {40 + 42 + 8, n + "pump_back"}, {40 + 42 + 18, n + "pump_home"}, {135, n + "after"}});
    }
    // Hip fire (relaxed: the shot puts the gun up for the ready hold).
    seg("870 hip fire", 120, [=](Player& p, PlayerBody*, int f) {
        if (f == 0) {
            offShoulder(p, -1.0f, 2.2f, -8.0f);
            ammo(4, true);
        }
        if (WeaponInput* w = gun(); w && f == 30) w->FirePressed = w->FireHeld = true;
        Move(p, none);
    }, {{28, "870_hip_before"}, {32, "870_hip_kick"}, {30 + 42 + 8, "870_hip_pump_back"}});

    // Shot after shot, each pumped (fire at 30, 100, 170: the pump done before the next), at the hip and aimed, standing
    // and crouched: the kick, the recoil layer in and out, the hands through the pump.
    for (int crouch = 0; crouch < 2; ++crouch) {
        const bool c = crouch == 1;
        seg(c ? "870 hip fire x3, crouched" : "870 hip fire x3", 330, [=](Player& p, PlayerBody*, int f) { // (on to the gun lowered)
            if (f == 0) { offShoulder(p, -1.0f, 2.2f, -8.0f); ammo(6, true); }
            if (WeaponInput* w = gun(); w && (f == 30 || f == 100 || f == 170)) w->FirePressed = w->FireHeld = true;
            Move(p, none, false, false, c, false);
        }, {{32, c ? "870_hipx3c_kick" : "870_hipx3_kick"}, {80, c ? "870_hipx3c_pump_back" : "870_hipx3_pump_back"}});
        seg(c ? "870 aimed fire x3, crouched" : "870 aimed fire x3", 260, [=](Player& p, PlayerBody*, int f) {
            if (f == 0) { offShoulder(p, -1.0f); ammo(6, true); }
            if (WeaponInput* w = gun(); w && (f == 50 || f == 120 || f == 190)) w->FirePressed = w->FireHeld = true;
            Move(p, none, false, false, c, true);
        }, {{48, c ? "870_aimx3c_aim" : "870_aimx3_aim"}, {54, c ? "870_aimx3c_kick" : "870_aimx3_kick"}, {100, c ? "870_aimx3c_pump_back" : "870_aimx3_pump_back"}});
    }
    // A reload from a settled aim and back to it (the aim held through): the aim -> reload start and reload end -> aim
    // transitions on their own (the segments below press reload while the gun is still coming up).
    for (int crouch = 0; crouch < 2; ++crouch) {
        const bool c = crouch == 1;
        seg(c ? "870 aimed reload, settled, crouched" : "870 aimed reload, settled", 340, [=](Player& p, PlayerBody*, int f) {
            if (f == 0) { offShoulder(p, -1.0f); ammo(4, true); }
            if (WeaponInput* w = gun(); w && f == 70) w->ReloadPressed = true;
            Move(p, none, false, false, c, true);
        }, {{68, c ? "870_aimrlc_settled" : "870_aimrl_settled"}, {78, c ? "870_aimrlc_start" : "870_aimrl_start"},
            {330, c ? "870_aimrlc_back_on_aim" : "870_aimrl_back_on_aim"}});
    }
    // Tactical: one in the tube and one chambered -> start, 2 loops, the last loop, end. Fire at 10.
    //   start 10-40, loop 40-110 (round_in 80), loop 110-180 (150), last loop 180-278 (220), end 278-328.
    seg("870 tactical reload, left", 340, [=](Player& p, PlayerBody*, int f) {
        if (f == 0) {
            offShoulder(p, -1.0f);
            ammo(1, true);
        }
        if (WeaponInput* w = gun(); w && f == 10) w->ReloadPressed = true;
        Move(p, none, false, false, false, true);
    }, {{30, "870_tac_start"}, {60, "870_tac_shell_from_belt"}, {80, "870_tac_round_in"}, {150, "870_tac_round_in_2"},
        {220, "870_tac_last_round_in"}, {300, "870_tac_end"}});
    // From empty: the dry start (pump back, a shell into the port, home), then the tube: 3 loops and the last.
    //   start 10-170 (pump back 20, round_in 128), loops 170-380, last 380-478, end 478-528.
    seg("870 empty reload, right", 540, [=](Player& p, PlayerBody*, int f) {
        if (f == 0) {
            offShoulder(p, 1.0f);
            ammo(0, false);
        }
        if (WeaponInput* w = gun(); w && f == 10) w->ReloadPressed = true;
        Move(p, none, false, false, false, true);
    }, {{20, "870_empty_pump_back"}, {90, "870_empty_shell_to_port"}, {128, "870_empty_round_in"}, {160, "870_empty_close"},
        {210, "870_empty_loop_round_in"}, {500, "870_empty_end"}});
    seg("870 reload from the front", 360, [=](Player& p, PlayerBody*, int f) {
        if (f == 0) {
            front(p, 1.0f);
            ammo(2, true);
        }
        if (WeaponInput* w = gun(); w && f == 20) w->ReloadPressed = true;
        Move(p, none);
    }, {{20 + 50, "870_front_shell_from_belt"}, {20 + 70, "870_front_round_in"}, {20 + 160, "870_front_last_round_in"}});
    seg("870 crouched", 200, [=](Player& p, PlayerBody*, int f) {
        if (f == 0) {
            offShoulder(p, -1.0f);
            ammo(2, true);
        }
        if (WeaponInput* w = gun(); w && f == 60) w->ReloadPressed = true;
        Move(p, none, false, false, true, f < 60);
    }, {{50, "870_crouch_aim"}, {60 + 70, "870_crouch_round_in"}});
    // Melee (the butt stroke) at 90, the regrip at 200. Not sooner: the crouched segment's reload is still ending (about
    // 60 steps into this one), and a melee pressed over it is dropped.
    seg("870 melee and regrip", 320, [=](Player& p, PlayerBody*, int f) {
        if (f == 0) {
            offShoulder(p, 1.0f);
            ammo(4, true);
        }
        if (WeaponInput* w = gun(); w && f == 90) w->MeleePressed = true;
        if (m_Weapon && f == 200 && !m_Weapon->Controller().TryStart("regrip"))
            std::cout << "[ShotgunShots] 870 melee and regrip: no regrip" << std::endl;
        Move(p, none);
    }, {{90 + 25, "870_melee_hit"}, {200 + 30, "870_regrip"}});

    // Transitions: walking fire, turns in place, stand <-> crouch, sprint -> aim.
    // Walking aimed (strafing right) from 20: shots at 40 and 110 (each pumped walking), stopped at 200.
    seg("870 aim walk fire", 260, [=](Player& p, PlayerBody*, int f) {
        if (f == 0) {
            offShoulder(p, 1.0f, 3.0f, -8.0f);
            ammo(6, true);
        }
        if (WeaponInput* w = gun(); w && (f == 40 || f == 110)) w->FirePressed = w->FireHeld = true;
        Move(p, f >= 20 && f < 200 ? right : none, true, false, false, true);
    }, {{44, "870_aimwalk_kick"}, {110 + 50, "870_aimwalk_pump"}, {215, "870_aimwalk_stopped"}});
    // Turns in place, standing then crouched. Relaxed, the facing holds while the view swings (third person relaxed has
    // no turn in place): the view goes 110 degrees right at 20-40, aim is pressed at 70 (the body turns to it from a
    // still stance) and let go at 150; then 110 left at 170-190, aim at 220, let go at 300.
    for (int crouch = 0; crouch < 2; ++crouch) {
        const bool c = crouch == 1;
        seg(c ? "870 relaxed turn, crouched" : "870 relaxed turn", 330, [=](Player& p, PlayerBody*, int f) {
            if (f == 0) offShoulder(p, 1.0f, 3.0f, -8.0f);
            if (f >= 20 && f < 40) p.Cam.Yaw += 110.0f / 20.0f;
            if (f >= 170 && f < 190) p.Cam.Yaw -= 110.0f / 20.0f;
            Move(p, none, false, false, c, (f >= 70 && f < 150) || (f >= 220 && f < 300));
        }, {{c ? 90 : 88, c ? "870_relturn_c_right" : "870_relturn_right"}, {c ? 240 : 238, c ? "870_relturn_c_left" : "870_relturn_left"}});
        // Aimed: the view 110 degrees right at 20-40 (the body turns in place after it), back left at 150-170.
        seg(c ? "870 aim turn right, crouched" : "870 aim turn right", 260, [=](Player& p, PlayerBody*, int f) {
            if (f == 0) offShoulder(p, 1.0f, 3.0f, -8.0f);
            if (f >= 20 && f < 40) p.Cam.Yaw += 110.0f / 20.0f;
            if (f >= 150 && f < 170) p.Cam.Yaw -= 110.0f / 20.0f;
            Move(p, none, false, false, c, true);
        }, {{c ? 62 : 60, c ? "870_aimturn_c_right" : "870_aimturn_right"}});
    }
    // Stand <-> crouch in place: relaxed (down at 30, up at 110, down at 190, up at 250), then the same aimed.
    for (int aimed = 0; aimed < 2; ++aimed) {
        const bool a = aimed == 1;
        seg(a ? "870 aimed stand crouch" : "870 relaxed stand crouch", 320, [=](Player& p, PlayerBody*, int f) {
            if (f == 0) offShoulder(p, 1.0f, 3.0f, -8.0f);
            Move(p, none, false, false, (f >= 30 && f < 110) || (f >= 190 && f < 250), a);
        }, {{a ? 50 : 48, a ? "870_aim_crouch_down" : "870_rel_crouch_down"}, {a ? 130 : 128, a ? "870_aim_crouch_up" : "870_rel_crouch_up"}});
    }
    // Sprint -> aim: sprinting from 20, aim pressed at 100 (jogging on aimed), stopped at 160, aim let go at 200.
    seg("870 sprint to aim", 230, [=](Player& p, PlayerBody*, int f) {
        if (f == 0) offShoulder(p, 1.0f, 3.4f, -8.0f);
        Move(p, f >= 20 && f < 160 ? fwd : none, false, f < 100, false, f >= 100 && f < 200);
    }, {{106, "870_sprint_to_aim"}});
    // Sprinting, then aim and the key let go together at 100 (aimed to a stop), aim let go at 170.
    seg("870 sprint to aim, stopping", 200, [=](Player& p, PlayerBody*, int f) {
        if (f == 0) offShoulder(p, 1.0f, 3.4f, -8.0f);
        Move(p, f >= 20 && f < 100 ? fwd : none, false, f < 100, false, f >= 100 && f < 170);
    }, {{110, "870_sprint_to_aim_stop"}});

    // Holster onto the back, the gun on the back, the draw.
    seg("870 holster", 160, [=](Player& p, PlayerBody*, int f) {
        if (f == 0) {
            GoHome(p);
            p.Cam.Yaw = p.FacingYaw = m_Heading + 45.0f;
            p.View.SetShoulder(1.0f);
            Boom(p, 2.4f, -10.0f);
            p.View.Snap();
            ammo(4, true);
        }
        if (WeaponInput* w = gun(); w && f == 20 && drawn()) w->HolsterPressed = true;
        Move(p, none);
    }, {{20 + 14, "870_holster_reach"}, {20 + 28, "870_holster_release"}, {150, "870_on_back"}});
    seg("870 on the back, side", 60, [=](Player& p, PlayerBody*, int f) {
        if (f == 0) {
            GoHome(p);
            p.Cam.Yaw = p.FacingYaw = m_Heading + 90.0f;
            p.Cam.Yaw += 100.0f;
            p.View.SetShoulder(1.0f);
            Boom(p, 2.2f, -6.0f);
            p.View.Snap();
        }
        Move(p, none);
    }, {{50, "870_on_back_side"}});
    seg("870 draw", 160, [=](Player& p, PlayerBody*, int f) {
        if (f == 0) {
            GoHome(p);
            p.Cam.Yaw = p.FacingYaw = m_Heading + 45.0f;
            Boom(p, 2.4f, -10.0f);
            p.View.Snap();
        }
        if (WeaponInput* w = gun(); w && f == 20 && !drawn()) w->HolsterPressed = true;
        Move(p, none);
    }, {{20 + 12, "870_draw_reach"}, {20 + 26, "870_draw_grab"}, {20 + 46, "870_draw_end"}, {20 + 100, "870_draw_settled"}});
    // Crouched: holster onto the back and draw again without standing (the crouch clips), then stand up mid-draw and
    // crouch mid-holster (the stance swap inside the action). Ends drawn and standing.
    seg("870 crouched holster", 170, [=](Player& p, PlayerBody*, int f) {
        if (f == 0) {
            GoHome(p);
            p.Cam.Yaw = p.FacingYaw = m_Heading + 45.0f;
            Boom(p, 2.8f, -20.0f); // crouched: lower and wider, the gun at the hip stays in frame
            p.View.Snap();
        }
        // (pressed once the crouch has settled: the body still lowers for over a second after the crouch starts)
        if (WeaponInput* w = gun(); w && f == 100 && drawn()) w->HolsterPressed = true;
        Move(p, none, false, false, true);
    }, {{100 + 14, "870_crouch_holster_reach"}, {100 + 28, "870_crouch_holster_release"}, {166, "870_crouch_on_back"}});
    seg("870 crouched draw", 170, [=](Player& p, PlayerBody*, int f) {
        if (f == 0) {
            GoHome(p);
            p.Cam.Yaw = p.FacingYaw = m_Heading + 45.0f;
            Boom(p, 2.8f, -20.0f); // crouched: lower and wider, the gun at the hip stays in frame
            p.View.Snap();
        }
        if (WeaponInput* w = gun(); w && f == 20 && !drawn()) w->HolsterPressed = true;
        Move(p, none, false, false, true);
    }, {{20 + 18, "870_crouch_draw_grab"}, {20 + 46, "870_crouch_draw_end"}, {20 + 120, "870_crouch_draw_settled"}});
    seg("870 crouch mid-holster, stand mid-draw", 260, [=](Player& p, PlayerBody*, int f) {
        if (f == 0) {
            GoHome(p);
            p.Cam.Yaw = p.FacingYaw = m_Heading + 45.0f;
            Boom(p, 2.8f, -20.0f); // crouched: lower and wider, the gun at the hip stays in frame
            p.View.Snap();
        }
        // standing holster at 20, crouch at 32 (mid-holster); crouched draw at 120, stand at 140 (mid-draw)
        if (WeaponInput* w = gun(); w && ((f == 20 && drawn()) || (f == 120 && !drawn()))) w->HolsterPressed = true;
        Move(p, none, false, false, (f >= 32 && f < 140));
    }, {{40, "870_crouch_mid_holster"}, {150, "870_stand_mid_draw"}, {250, "870_mid_settled"}});
    // Weapon switching: to the AK (the 870 goes on the back, the AK comes off it), both guns on the back, and back to
    // the 870. From behind and to the right, where the back and the hands both show.
    auto backQuarter = [this](Player& p) {
        GoHome(p);
        p.FacingYaw = m_Heading + 90.0f;
        p.Cam.Yaw = m_Heading + 90.0f + 35.0f;
        p.View.SetThirdPerson(true);
        p.View.SetShoulder(1.0f);
        Boom(p, 2.2f, -10.0f);
        p.View.Snap();
    };
    auto inHand = [this](WeaponClass c, const char* what) {
        if (!m_Weapon || m_Weapon->Definition().Class != c || m_Weapon->Controller().Holstered()) {
            std::cout << "[ShotgunShots] FAIL " << what << std::endl;
            ++m_Failures;
        }
    };
    seg("switch to the AK", 200, [=](Player& p, PlayerBody*, int f) {
        if (f == 0) backQuarter(p);
        if (f == 20 && SelectWeapon) SelectWeapon(0);
        if (f == 199) inHand(WeaponClass::Rifle, "the AK is not drawn after the switch");
        Move(p, none);
    }, {{20 + 15, "switch_870_holster"}, {20 + 45, "switch_ak_reach"}, {20 + 70, "switch_ak_draw"},
        {190, "switch_ak_in_hand_870_on_back"}});
    seg("both on the back", 120, [=](Player& p, PlayerBody*, int f) {
        if (f == 0) {
            GoHome(p);
            p.FacingYaw = m_Heading + 90.0f;
            p.Cam.Yaw = m_Heading + 90.0f + 10.0f; // from behind: the two guns crossed on the back
            p.View.SetThirdPerson(true);
            p.View.SetShoulder(1.0f);
            Boom(p, 1.6f, -12.0f, 0.2f);
            p.View.Snap();
        }
        if (WeaponInput* w = gun(); w && f == 5 && drawn()) w->HolsterPressed = true;
        Move(p, none);
    }, {{110, "switch_both_on_back"}});
    seg("switch back to the 870", 200, [=](Player& p, PlayerBody*, int f) {
        if (f == 0) backQuarter(p);
        if (f == 10 && SelectWeapon) SelectWeapon(1); // the AK is away: the 870 comes straight out
        if (f == 199) inHand(WeaponClass::Shotgun, "the 870 is not drawn after switching back");
        Move(p, none);
    }, {{10 + 30, "switch_870_draw"}, {190, "switch_870_in_hand_ak_on_back"}});
    seg("870 end", 20, [=](Player& p, PlayerBody*, int f) {
        Move(p, none);
        if (f == 19) p.ScriptedMove = false;
    });
}
