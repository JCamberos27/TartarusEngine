#include "Tests/WeaponSoak.h"

#include "Game/Weapons/FirstPersonWeapon.h"
#include "AnimCharacter.h"
#include "Env.h"
#include "Log.h"
#include "Player.h"
#include "PlayerBody.h"
#include "Physics/PhysicsWorld.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <sstream>

void WeaponSoak::Reset() {
    if (m_Digest) std::fclose(m_Digest);
    m_Digest = nullptr;
    auto select = std::move(SelectWeapon);
    *this = WeaponSoak(m_Dir);
    SelectWeapon = std::move(select);
    m_Seed ^= (unsigned)Env::Int(Env::Var::WeaponSoakSeed, 0) * 2654435761u;
    if (m_Seed == 0) m_Seed = 1;
    m_Look = Env::Int(Env::Var::WeaponSoakLook, 0) != 0;
    m_LookSeed ^= m_Seed;
    if (m_LookSeed == 0) m_LookSeed = 1;
    std::cout << "[WeaponSoak] seed " << Env::Int(Env::Var::WeaponSoakSeed, 0) << std::endl;
    const std::string range = Env::Str(Env::Var::WeaponSoakFrames, "");
    m_Film.clear();
    for (size_t at = 0; at < range.size();) {
        size_t end = range.find(',', at);
        if (end == std::string::npos) end = range.size();
        const std::string part = range.substr(at, end - at);
        if (const size_t dash = part.find('-'); dash != std::string::npos && dash > 0)
            m_Film.emplace_back(std::atoi(part.substr(0, dash).c_str()), std::atoi(part.substr(dash + 1).c_str()));
        else if (!part.empty())
            m_Film.emplace_back(std::atoi(part.c_str()), std::atoi(part.c_str()));
        at = end + 1;
    }
#if defined(_MSC_VER)
    if (Enabled() && fopen_s(&m_Digest, (m_Dir + "/digest.txt").c_str(), "w") != 0) m_Digest = nullptr;
#else
    if (Enabled()) m_Digest = std::fopen((m_Dir + "/digest.txt").c_str(), "w");
#endif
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
    { // TARTARUS_WEAPON_SOAK_SPECTATE: the captured range filmed from outside the body
        std::istringstream in(Env::Str(Env::Var::WeaponSoakSpectate, ""));
        glm::vec3 off;
        p.Spectate = (in >> off.x >> off.y >> off.z) && Filming(m_Frame);
        p.SpectateOffset = off;
    }
    if (m_Frame == 0) { // TARTARUS_WEAPON_SOAK_AT: start somewhere else
        glm::vec3 at;
        std::istringstream in(Env::Str(Env::Var::WeaponSoakAt, ""));
        if (in >> at.x >> at.y >> at.z) {
            PhysicsWorld::SetCharacterFootPosition(&at.x);
            p.Feet = at;
            p.Pivot = at + glm::vec3(0.0f, p.EyeHeight, 0.0f);
            p.Velocity = glm::vec3(0.0f);
        }
    }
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
    // Looking around: a new look every 0.5 - 2 s, often steeply down at the feet, turning or not.
    if (m_Look) {
        auto look = [&] {
            m_LookSeed ^= m_LookSeed << 13;
            m_LookSeed ^= m_LookSeed >> 17;
            m_LookSeed ^= m_LookSeed << 5;
            return float(m_LookSeed % 10000) / 10000.0f;
        };
        if ((m_LookLeft -= dt) <= 0.0f) {
            m_LookLeft = 0.5f + 1.5f * look();
            m_PitchGoal = look() < 0.5f ? -60.0f - 25.0f * look() : -40.0f + 60.0f * look();
            m_YawRate = look() < 0.4f ? 0.0f : (look() - 0.5f) * 360.0f;
        }
        p.Cam.Pitch += std::clamp(m_PitchGoal - p.Cam.Pitch, -120.0f * dt, 120.0f * dt);
        p.Cam.Yaw += m_YawRate * dt;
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

// One watched point: judge the previous step now that the one after it is known.
void WeaponSoak::Track::Feed(const glm::vec3& at, const std::string& what, int frame, const char* name, const std::string& dir,
                             const Capture& capture, int& captures) {
    if (Have) {
        const float step = glm::length(at - Prev);
        if (Quiet <= 0 && StepPrevPrev >= 0.0f) {
            ++Judged;
            Worst = std::max(Worst, StepPrev);
            if (StepPrev > kPopMetres && StepPrev > kPopRatio * std::max(StepPrevPrev, step)) {
                ++Pops;
                char line[400];
                std::snprintf(line, sizeof(line), "[WeaponSoak] %s pop at frame %d: %.3f m (before %.3f, after %.3f); %s", name,
                              frame - 1, StepPrev, StepPrevPrev, step, PrevWhat.c_str());
                std::cout << line << std::endl;
                if (captures < kMaxCaptures && capture)
                    capture(dir, std::string("soak_") + name + "_pop_" + std::to_string(captures++));
            }
        }
        // A flicker: three steps over kPopMetres in a row, each back the way the last came (every step big, so the pop
        // rule's ratio never fires).
        const glm::vec3 delta = at - Prev;
        if (Quiet <= 0 && step > kPopMetres && glm::dot(delta, PrevDelta) < -0.5f * step * glm::length(PrevDelta)) {
            if (++Reversals == 3) {
                ++Flickers;
                char line[400];
                std::snprintf(line, sizeof(line), "[WeaponSoak] %s flicker at frame %d: steps of %.3f m back and forth; %s", name, frame,
                              step, what.c_str());
                std::cout << line << std::endl;
            }
        } else {
            Reversals = 0;
        }
        PrevDelta = delta;
        if (Quiet > 0) --Quiet;
        StepPrevPrev = StepPrev;
        StepPrev = step;
    } else {
        StepPrevPrev = -1.0f;
        StepPrev = 0.0f;
        PrevDelta = glm::vec3(0.0f);
        Reversals = 0;
    }
    Prev = at;
    PrevWhat = what;
    Have = true;
}

void WeaponSoak::AfterFrame(Player& p, FirstPersonWeapon* w, const PlayerBody* body, const Capture& capture) {
    if (!Enabled() || Done()) return;
    const int frame = m_Frame++;
    if (w && w->Spawned()) m_Shots += w->Controller().ShotsThisStep();
    if (m_Digest) {
        const WeaponActionTimeline* tl = w && w->Spawned() ? &w->Controller().Timeline() : nullptr;
        glm::vec3 gun(0.0f);
        glm::vec3 pelvis(0.0f); // the pelvis in the body's frame
        glm::vec3 eye(0.0f); // the camera in the body's frame (first person: where the body stands under the eye)
        float hand[2] = {-1.0f, -1.0f}, elbow[2] = {-1.0f, -1.0f}; // one body: the taken arms against the rig's (mm)
        // The first-person rig's right hand against where its clips hold the gun (mm; -1 none).
        const float grip = w && w->Spawned() && p.ShowFirstPersonRig() && w->RightGripError() >= 0.0f ? w->RightGripError() * 1000.0f : -1.0f;
        if (grip > m_GripWorst) m_GripWorst = grip;
        if (body && body->Active()) {
            if (const Anim::AnimCharacter* ch = body->Character())
                for (int s = 0; s < 2; ++s) {
                    hand[s] = ch->TakenHandError(s) < 0.0f ? -1.0f : ch->TakenHandError(s) * 1000.0f;
                    elbow[s] = ch->TakenElbowError(s) < 0.0f ? -1.0f : ch->TakenElbowError(s) * 1000.0f;
                    // (Only with the arms fully the rig's: easing in or out they are part of the way, by design.)
                    if (hand[s] >= 0.0f && body->TakenArmsWeight() >= 1.0f) {
                        if (hand[s] > m_ArmHandWorst) m_ArmHandWorstFrame = frame;
                        m_ArmHandWorst = std::max(m_ArmHandWorst, hand[s]);
                        m_ArmElbowWorst = std::max(m_ArmElbowWorst, elbow[s]);
                        m_ArmFrames += s;
                    }
                }
            if (Filming(frame) && w)
                std::printf("[WeaponSoak] arms %d: hands %.1f / %.1f mm, weight %.3f, handover %.3f, action '%s' t=%.3f, fp %d lean %.2f shift %.3f/%.3f anchor %.3f %.3f %.3f cam d %.3f\n", frame, hand[0], hand[1],
                            body->TakenArmsWeight(), w->HandoverWeight(), w->Controller().Timeline().Action() ? w->Controller().Timeline().Action()->Id.c_str() : "",
                            w->Controller().Timeline().Time(), (int)p.ShowFirstPersonRig(), body->Character() ? body->Character()->ReachLeanDegrees() : 0.0f,
                            body->Character() ? body->Character()->TakenReachShift(0) : 0.0f, body->Character() ? body->Character()->TakenReachShift(1) : 0.0f,
                            body->FirstPersonChestAnchor().x, body->FirstPersonChestAnchor().y, body->FirstPersonChestAnchor().z, p.View.Distance());
            if (body->Gun().Spawned()) gun = glm::vec3(glm::inverse(body->ModelToWorld()) * body->Gun().GunWorld()[3]);
            eye = glm::vec3(glm::inverse(body->ModelToWorld()) * glm::vec4(p.Cam.Position, 1.0f));
            const int pelvisBone = body->BoneIndex("pelvis");
            if (const Anim::AnimCharacter* ch = body->Character(); ch && pelvisBone >= 0 && pelvisBone < (int)ch->Globals().size())
                pelvis = glm::vec3(ch->Globals()[(size_t)pelvisBone][3]);
        }
        std::fprintf(m_Digest,
                     "%d feet %.5f %.5f %.5f v %.5f %.5f %.5f cam %.4f %.4f face %.4f fp %d action %s %.4f gun %.5f %.5f %.5f eye %.4f %.4f %.4f "
                     "pelvis %.4f %.4f %.4f arms %.1f %.1f %.1f %.1f grip %.1f seed %u\n",
                     frame, p.Feet.x, p.Feet.y, p.Feet.z, p.Velocity.x, p.Velocity.y, p.Velocity.z, p.Cam.Yaw, p.Cam.Pitch, p.FacingYaw,
                     (int)p.ShowFirstPersonRig(), tl && tl->Playing() ? tl->Action()->Id.c_str() : "-", tl ? tl->Time() : 0.0f, gun.x, gun.y,
                     gun.z, eye.x, eye.y, eye.z, pelvis.x, pelvis.y, pelvis.z, hand[0], hand[1], elbow[0], elbow[1], grip, m_Seed);
    }
    if (Done()) {
        if (m_Digest) std::fclose(m_Digest);
        m_Digest = nullptr;
        p.ScriptedMove = false;
        p.ScriptAim = p.ScriptWalk = p.ScriptCrouch = false;
        char line[400];
        std::snprintf(line, sizeof(line),
                      "[WeaponSoak] %d frames, %d judged: %d pop(s), worst step %.3f m; third person %d judged: %d pop(s), "
                      "worst step %.3f m, %d flicker(s); %d shots, %d view swaps, %d switch presses",
                      kFrames, m_Fp.Judged, m_Fp.Pops, m_Fp.Worst, m_Tp.Judged, m_Tp.Pops, m_Tp.Worst, m_Tp.Flickers, m_Shots, m_Swaps,
                      m_Switches);
        std::cout << line << std::endl;
        if (m_ArmFrames > 0)
            std::printf("[WeaponSoak] one body: %d frames with taken arms, hands worst %.1f mm, elbows worst %.1f mm\n", m_ArmFrames,
                        m_ArmHandWorst, m_ArmElbowWorst);
        if (m_ArmFrames > 0) std::printf("[WeaponSoak] one body: the hands' worst at frame %d\n", m_ArmHandWorstFrame);
        if (m_GripWorst >= 0.0f)
            std::printf("[WeaponSoak] first-person grip: the right hand off the gun, worst %.1f mm\n", m_GripWorst);
        return;
    }
    if (Filming(frame) && capture) capture(m_Dir, "soak_frame_" + std::to_string(frame));
    if (!w || !w->Spawned()) return;
    const bool fp = p.ShowFirstPersonRig();
    if (p.ScriptToggleView) ++m_Swaps;
    const bool newGun = w != m_LastGun;
    m_LastGun = w;
    const WeaponActionTimeline& tl = w->Controller().Timeline();
    char what[160];
    std::snprintf(what, sizeof(what), "action '%s' t=%.3f aim=%.2f move clip=%d w=%.2f%s%s",
                  tl.Playing() ? tl.Action()->Id.c_str() : "", tl.Time(), w->AimWeight(), (int)w->MoveLayer().Current,
                  w->MoveLayer().Weight, w->Controller().Holstered() ? " holstered" : "", w->Visible() ? "" : " hidden");
    const glm::mat4 view = p.Cam.ViewMatrix();
    const bool shot = w->Controller().ShotsThisStep() > 0;

    // First person: the gun's muzzle in the camera's frame. A hidden rig (holstered, or the frame it hides) can't pop
    // on screen: not judged.
    if (!fp || p.ScriptToggleView || newGun || !w->Visible()) {
        m_Fp.Have = false;
        m_Fp.Quiet = 3;
    } else {
        const glm::vec3 muzzle = glm::vec3(view * w->MuzzleWorld()[3]);
        if (!std::isfinite(muzzle.x) || !std::isfinite(muzzle.y) || !std::isfinite(muzzle.z)) {
            Log::Error("[WeaponSoak] frame " + std::to_string(frame) + ": the gun's muzzle is not finite");
            m_Fp.Have = false;
        } else {
            if (shot) m_Fp.Quiet = 3;
            m_Fp.Feed(muzzle, what, frame, "first-person", m_Dir, capture, m_Captures);
        }
    }

    // Third person: the body's gun (in hand or on the back) in the body's own frame, not the camera's:
    // the third-person camera moves on its own (the boom pulled in by a tree, the aim dolly).
    const ThirdPersonWeapon* tp = body && body->Active() ? &body->Gun() : nullptr;
    glm::mat4 tpMuzzle(1.0f);
    if (fp || p.ScriptToggleView || newGun || !tp || !tp->Spawned() || !tp->MuzzleWorld(tpMuzzle)) {
        m_Tp.Have = false;
        m_Tp.Quiet = 3;
    } else {
        const glm::vec3 gun = glm::vec3(glm::inverse(body->ModelToWorld()) * tp->GunWorld()[3]);
        if (!std::isfinite(gun.x) || !std::isfinite(gun.y) || !std::isfinite(gun.z)) {
            Log::Error("[WeaponSoak] frame " + std::to_string(frame) + ": the body's gun is not finite");
            m_Tp.Have = false;
        } else {
            if (shot) m_Tp.Quiet = 3;
            if (Filming(frame)) {
                const glm::mat4& m = body->ModelToWorld();
                const glm::vec3 gw = glm::vec3(tp->GunWorld()[3]);
                char trace[640];
                std::snprintf(trace, sizeof(trace),
                              "[WeaponSoak] trace %d: gun body (%.3f %.3f %.3f) world (%.3f %.3f %.3f) body at (%.3f %.3f %.3f) "
                              "fwd (%.3f %.3f) crouch %d grounded %d vy %.2f crouched %d move (%.2f %.2f) slot %d %s; %s",
                              frame, gun.x, gun.y, gun.z, gw.x, gw.y, gw.z, m[3].x, m[3].y, m[3].z, m[2].x, m[2].z,
                              (int)p.ScriptCrouch, (int)p.Grounded, p.Velocity.y, (int)p.Crouched, p.ScriptMove.x, p.ScriptMove.y, body->GunInHand(), tp->InHand() ? "in hand" : "on back", what);
                std::string states;
                if (const Anim::AnimCharacter* ch = body->Character())
                    for (int l = 0; l < ch->Graph.LayerCount(); ++l) {
                        char st[96];
                        std::snprintf(st, sizeof(st), " [%d %s %.2f b%d]", l, ch->Graph.CurrentStateName(l).c_str(), ch->Graph.LayerWeight(l),
                                      ch->Graph.BlendStarts(l));
                        states += st;
                    }
                if (const Anim::AnimCharacter* ch = body->Character()) {
                    auto at = [&](int b) { return b >= 0 && b < (int)ch->Globals().size() ? glm::vec3(ch->Globals()[(size_t)b][3]) : glm::vec3(0.0f); };
                    const glm::vec3 hr = at(ch->RightArm.End), hl = at(ch->LeftArm.End);
                    char st[360];
                    std::snprintf(st, sizeof(st), " handR (%.2f %.2f %.2f) handL (%.2f %.2f %.2f) aim %.1f pelvis %.3f lead %s t=%.3f dir %.1f", hr.x, hr.y,
                                  hr.z, hl.x, hl.y, hl.z, ch->AimCorrectionDegrees(), ch->Feet.PelvisOffset(), body->LeadClipName().c_str(),
                                  ch->Graph.LeadClipTime(0), body->LastParams().Direction);
                    const Anim::AnimParams& lp = body->LastParams();
                    const glm::vec3 ap = glm::vec3(glm::inverse(body->ModelToWorld()) * glm::vec4(w->AimPoint(), 1.0f));
                    char pa[240];
                    std::snprintf(pa, sizeof(pa), " aimYaw %.1f aimPitch %.1f aimPt body (%.2f %.2f %.2f) stance %d action %d at %.3f fire %d", lp.AimYaw,
                                  lp.AimPitch, ap.x, ap.y, ap.z, (int)lp.Stance, (int)lp.Action, lp.ActionTime, (int)lp.Fire);
                    states += pa;
                    const glm::vec3 af = glm::vec3(glm::inverse(body->ModelToWorld()) * glm::vec4(w->AimFrom(), 1.0f));
                    const glm::vec3 cam = glm::vec3(glm::inverse(body->ModelToWorld()) * glm::vec4(p.Cam.Position, 1.0f));
                    std::snprintf(pa, sizeof(pa), " aimFrom body (%.2f %.2f %.2f) cam body (%.2f %.2f %.2f)", af.x, af.y, af.z, cam.x, cam.y, cam.z);
                    states += pa;
                    states += st;
                }
                std::cout << trace << states << std::endl;
            }
            // The mover's part: off the ground, or a step up or down this frame (the body's origin is the capsule's feet).
            const float bodyY = body->ModelToWorld()[3].y;
            const float dy = m_HaveBodyY ? bodyY - m_BodyY : 0.0f;
            m_BodyY = bodyY;
            m_HaveBodyY = true;
            char tpWhat[300];
            std::snprintf(tpWhat, sizeof(tpWhat), "%s; body clip %s t=%.3f%s; %s dy %.3f", what, tp->ActionClip.empty() ? "-" : tp->ActionClip.c_str(),
                          tp->ActionClipTime, tp->InHand() ? " in hand" : " on the back", p.Grounded ? "grounded" : "AIRBORNE", dy);
            m_Tp.Feed(gun, tpWhat, frame, "third-person", m_Dir, capture, m_Captures);
        }
    }
}
