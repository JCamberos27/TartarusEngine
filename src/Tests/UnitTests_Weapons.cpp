// Weapons as data (Game/Weapons): the weapon file, the action timeline and its gameplay, the clip time warp, the fire
// cadence, and the clip event times measured from the AK's clips (that one skips when the clips are not on disk).
#include "UnitTestSupport.h"

#include "../Core/Paths.h"
#include "../Game/Weapons/ClipEventExtraction.h"
#include "../Game/Weapons/FirstPersonWeapon.h"
#include "../Game/Weapons/WeaponActionTimeline.h"
#include "../Game/Weapons/WeaponClip.h"
#include "../Game/Weapons/WeaponDefinition.h"
#include "../Game/Weapons/WeaponLoadout.h"
#include "../Game/Weapons/WeaponTimeWarp.h"

#include <json.hpp>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <iostream>

namespace {
const char* const kAkFile = "weapons/aks74u.weapon.json";

bool Near(float a, float b, float eps = 1e-4f) { return std::abs(a - b) <= eps; }

std::string AkText() { return UnitTestSupport::ReadAll(ProjectPaths::Resolve(kAkFile)); }

// The AK file with `edit` applied, parsed: true when it loads.
template <typename Edit>
bool LoadsWith(Edit edit, std::string* error = nullptr) {
    nlohmann::json j = nlohmann::json::parse(AkText());
    edit(j);
    WeaponDefinition d;
    std::string err;
    const bool ok = WeaponDefinition::FromJsonString(j.dump(), d, err);
    if (error) *error = err;
    return ok;
}

// The AK data is in the repo but not in the packaged engine, whose sample ships no weapons: the tests that read it skip there.
bool AkAbsent() {
    if (std::filesystem::exists(std::filesystem::u8path(ProjectPaths::Resolve(kAkFile)))) return false;
    UnitTestSupport::Skip("the AK weapon file is not in this project (packaged build)");
    return true;
}

bool LoadAk(WeaponDefinition& d) {
    std::string err;
    const bool ok = WeaponDefinition::LoadFile(ProjectPaths::Resolve(kAkFile), d, err);
    if (!ok) std::cout << "[UnitTest]   " << err << "\n";
    return ok;
}

std::vector<WeaponEvent> Ev(std::initializer_list<WeaponEvent> e) { return e; }

void TestAkFile() {
    if (AkAbsent()) return;
    WeaponDefinition d;
    CHECK(LoadAk(d));
    CHECK(d.Id == "aks74u");
    CHECK(d.DisplayName == "Volkov-74U");
    CHECK(d.Class == WeaponClass::Rifle);
    CHECK(d.ReloadKind() == WeaponReloadKind::Magazine);
    CHECK(!d.WeaponModel.empty() && !d.ArmsModel.empty());
    CHECK(d.ThirdPersonAttach.Bone == "ik_hand_gun");
    // The AK's own third-person set carries the gun on its own ik_hand_gun (UE convention: the first-person mount).
    CHECK(d.ThirdPersonActionAttach.Bone == "ik_hand_gun");
    CHECK(glm::length(d.ThirdPersonActionAttach.Offset.Rotation - d.FirstPerson.Mount.Rotation) < 1e-4f);
    CHECK(d.HolsterSlot == WeaponHolsterSlot::BackPrimary);
    CHECK(!d.Holster.Bone.empty());
    CHECK(d.Muzzle.Bone == "root" && d.LeftHandGrip.Bone == "root" && d.MagazineBone == "magazine");
    CHECK(Near(d.Fire.Rpm, 700.0f));
    CHECK(d.Fire.Modes.size() == 2 && d.Fire.Modes[0] == WeaponFireMode::Auto);
    CHECK(d.Fire.Magazine == 30 && d.Fire.Chamber);
    CHECK(Near(d.FirstPerson.RecoilKickDegrees, 0.0f)); // the clips play as authored
    // The first-person view is the clips' own camera: the Blender scene's, a child of the head bone, measured there
    // (looking down the rig's forward, level).
    CHECK(d.FirstPerson.HasCamera && d.FirstPerson.HasBodyFraming);
    {
        const glm::mat4 cam = d.FirstPerson.Camera.Matrix();
        CHECK(glm::length(glm::vec3(cam[3]) - glm::vec3(0.0297f, -0.0876f, -0.0334f)) < 1e-4f);
        CHECK(glm::length(-glm::vec3(cam[2]) - glm::vec3(-0.1087f, -0.9915f, 0.0718f)) < 2e-3f);
        CHECK(glm::length(glm::vec3(cam[1]) - glm::vec3(0.994f, -0.109f, 0.0f)) < 2e-3f);
    }
    // The arms while moving: walk, and the sprint's in / loop / out.
    CHECK(!d.FirstPerson.Move.WalkClip.empty() && !d.FirstPerson.Move.SprintClip.empty());
    CHECK(!d.FirstPerson.Move.SprintInClip.empty() && !d.FirstPerson.Move.SprintOutClip.empty());
    CHECK(d.FirstPerson.Move.BlendTime > 0.0f);
    for (const char* id : {"fire", "tac_reload", "empty_reload", "draw", "holster", "inspect"}) {
        const WeaponAction* a = d.FindAction(id);
        CHECK(a != nullptr);
        if (!a) continue;
        CHECK(!a->FirstPerson.Arms.empty());
        // Every action but the inspect has a third-person clip: the reloads the AK's own (AKS-74U 3P, keyed on
        // Quantum), the rest from the Rifle pack; the inspect is first person only.
        const bool inspect = std::string(id) == "inspect";
        const bool reload = std::string(id).find("reload") != std::string::npos;
        CHECK(inspect ? a->ThirdPerson.Body.empty()
                      : a->ThirdPerson.Body.rfind(reload ? "AK_" : "RFL_", 0) == 0);
        CHECK(a->FirstPersonOnly == inspect);
    }
    const WeaponAction* tac = d.FindAction("tac_reload");
    const WeaponAction* empty = d.FindAction("empty_reload");
    CHECK(tac && Near(tac->FindEvent("mag_out")->Time, 0.9f) && Near(tac->FindEvent("mag_in")->Time, 1.55f));
    CHECK(empty && Near(empty->FindEvent("chamber")->Time, 2.6f));
    // Third person has one reload clip for both: each reload warps it onto its own timeline.
    CHECK(tac && empty && tac->ThirdPerson.Body == empty->ThirdPerson.Body);
    CHECK(tac && empty && tac->FirstPerson.Arms != empty->FirstPerson.Arms);
    // Round trip: written and read back, the same weapon.
    WeaponDefinition back;
    std::string err;
    CHECK(WeaponDefinition::FromJsonString(d.ToJsonString(), back, err));
    CHECK(back.ToJsonString() == d.ToJsonString());
    CHECK(back.Actions.size() == d.Actions.size());
}

void TestValidation() {
    if (AkAbsent()) return;
    std::string err;
    CHECK(LoadsWith([](nlohmann::json&) {}));
    CHECK(!LoadsWith([](nlohmann::json& j) { j.erase("id"); }, &err) && err.find("id") != std::string::npos);
    CHECK(!LoadsWith([](nlohmann::json& j) { j["id"] = "AK 74"; }));
    CHECK(!LoadsWith([](nlohmann::json& j) { j["class"] = "bow"; }, &err) && err.find("class") != std::string::npos);
    CHECK(!LoadsWith([](nlohmann::json& j) { j["version"] = 2; }));
    CHECK(!LoadsWith([](nlohmann::json& j) { j["fire"]["rpm"] = 0; }));
    CHECK(!LoadsWith([](nlohmann::json& j) { j["fire"]["modes"] = nlohmann::json::array({"burst"}); }));
    CHECK(!LoadsWith([](nlohmann::json& j) { j["fire"]["magazine"] = 0; }));
    CHECK(!LoadsWith([](nlohmann::json& j) { j["actions"].erase("tac_reload"); }, &err) &&
          err.find("tac_reload") != std::string::npos);
    CHECK(!LoadsWith([](nlohmann::json& j) { j["actions"]["tac_reload"]["events"].erase("ammo_refill"); }));
    // An event outside its action.
    CHECK(!LoadsWith([](nlohmann::json& j) { j["actions"]["draw"]["events"]["late"] = 5.0; }));
    // The magazine goes in before it came out.
    CHECK(!LoadsWith([](nlohmann::json& j) { j["actions"]["tac_reload"]["events"]["mag_in"] = 0.5; }, &err) &&
          err.find("mag_out") != std::string::npos);
    // Refilled before the magazine is in.
    CHECK(!LoadsWith([](nlohmann::json& j) { j["actions"]["empty_reload"]["events"]["ammo_refill"] = 1.0; }));
    // The shot leaves at the trigger press.
    CHECK(!LoadsWith([](nlohmann::json& j) { j["actions"]["fire"]["events"]["shot"] = 0.05; }));
    // The clip's events in another order than the timeline's: no monotonic warp.
    CHECK(!LoadsWith([](nlohmann::json& j) {
        auto& ce = j["actions"]["tac_reload"]["firstPerson"]["clipEvents"];
        ce["mag_out"] = 1.6;
        ce["mag_in"] = 1.0;
    }));
    // A clip event past the clip's end.
    CHECK(!LoadsWith([](nlohmann::json& j) { j["actions"]["fire"]["firstPerson"]["clipEvents"]["bolt_home"] = 9.0; }));
    // A required action naming no clip.
    CHECK(!LoadsWith([](nlohmann::json& j) { j["actions"]["draw"].erase("firstPerson"); }));
    // A shotgun needs the per-round reload's actions, not the magazine's.
    CHECK(!LoadsWith([](nlohmann::json& j) { j["class"] = "shotgun"; }, &err) && err.find("reload_start") != std::string::npos);
    CHECK(!LoadsWith([](nlohmann::json& j) { j = nlohmann::json::array(); }));
    // The movement clips: a negative blend, a clip that isn't a path; none at all is fine (the idle shows).
    CHECK(!LoadsWith([](nlohmann::json& j) { j["firstPerson"]["movement"]["blendTime"] = -0.1; }, &err) &&
          err.find("movement.blendTime") != std::string::npos);
    CHECK(!LoadsWith([](nlohmann::json& j) { j["firstPerson"]["movement"]["walk"] = 3; }));
    // The walk in the sights: a share of the walk clip, never negative; 0.6 unless the file says.
    CHECK(!LoadsWith([](nlohmann::json& j) { j["firstPerson"]["movement"]["adsWalkScale"] = -0.1; }, &err) &&
          err.find("movement.adsWalkScale") != std::string::npos);
    CHECK(LoadsWith([](nlohmann::json& j) { j["firstPerson"]["movement"]["adsWalkScale"] = 0.0; }));
    // In step with the legs: the dip's offset from a footfall, within half a stride either way.
    CHECK(!LoadsWith([](nlohmann::json& j) { j["firstPerson"]["movement"]["phaseOffset"] = 0.6; }, &err) &&
          err.find("movement.phaseOffset") != std::string::npos);
    CHECK(LoadsWith([](nlohmann::json& j) { j["firstPerson"]["movement"]["phaseOffset"] = -0.25; }));
    // An action that keeps the right hand on the grip: a flag, nothing else.
    CHECK(!LoadsWith([](nlohmann::json& j) { j["actions"]["melee"]["keepGrip"] = "yes"; }));
    CHECK(LoadsWith([](nlohmann::json& j) { j["actions"]["melee"]["keepGrip"] = true; }));
    {
        WeaponDefinition plain, ak;
        std::string e;
        CHECK(WeaponDefinition::LoadFile(ProjectPaths::Resolve("weapons/makarov.weapon.json"), plain, e));
        CHECK(WeaponDefinition::LoadFile(ProjectPaths::Resolve("weapons/aks74u.weapon.json"), ak, e));
        CHECK(std::fabs(plain.FirstPerson.Move.AdsWalkScale - 0.6f) < 1e-6f);
        CHECK(std::fabs(ak.FirstPerson.Move.AdsWalkScale - 0.35f) < 1e-6f);
    }
    CHECK(LoadsWith([](nlohmann::json& j) { j["firstPerson"].erase("movement"); }));
    // Cycling: a name it knows; a pump gun needs its pump (with a chamber event) and a chamber.
    CHECK(!LoadsWith([](nlohmann::json& j) { j["fire"]["cycle"] = "bolt"; }, &err) && err.find("fire.cycle") != std::string::npos);
    CHECK(!LoadsWith([](nlohmann::json& j) { j["fire"]["cycle"] = "pump"; }, &err) && err.find("actions.pump") != std::string::npos);
    CHECK(!LoadsWith([](nlohmann::json& j) {
        j["fire"]["cycle"] = "pump";
        j["actions"]["pump"] = j["actions"]["fire"];
    }, &err) && err.find("pump.events.chamber") != std::string::npos);
    CHECK(LoadsWith([](nlohmann::json& j) {
        j["fire"]["cycle"] = "pump";
        j["actions"]["pump"] = j["actions"]["fire"];
        j["actions"]["pump"]["events"] = {{"chamber", 0.05}};
        j["actions"]["pump"]["firstPerson"].erase("clipEvents");
    }));
    CHECK(!LoadsWith([](nlohmann::json& j) { j["actions"]["inspect"]["aimable"] = "yes"; }));
    WeaponDefinition d;
    if (LoadAk(d)) {
        CHECK(d.FindAction("fire")->Aimable && !d.FindAction("tac_reload")->Aimable && d.Fire.Cycle == WeaponCycle::Self);
        // Written back out, it reads the same (the defaults stay implicit).
        WeaponDefinition back;
        CHECK(WeaponDefinition::FromJsonString(d.ToJsonString(), back, err) && back.FindAction("fire")->Aimable &&
              back.ToJsonString() == d.ToJsonString() && d.ToJsonString().find("aimable") == std::string::npos);
    }
}

// The first-person arms' movement layer: walk / sprint in, loop, out, easing in and out of the idle and actions.
void TestFpMovementLayer() {
    using L = FirstPersonWeapon::MovementLayer;
    using C = L::Clip;
    using M = FirstPersonWeapon::Movement;
    const float dt = 1.0f / 60.0f;
    auto fresh = [] {
        L l;
        l.Length[(int)C::Walk] = 1.0f;
        l.Length[(int)C::SprintIn] = 0.5f;
        l.Length[(int)C::Sprint] = 0.8f;
        l.Length[(int)C::SprintOut] = 0.6f;
        l.BlendTime = 0.2f;
        return l;
    };
    auto run = [&](L& l, M want, float seconds, bool free = true) {
        bool switched = false;
        for (float t = 0.0f; t < seconds - 1e-4f; t += dt) {
            l.Step(want, free, dt);
            switched |= l.Switched;
        }
        return switched;
    };
    // Walking: the walk loops in, at its own pace, and eases out on stopping, then rests.
    L l = fresh();
    run(l, M::Walk, 0.1f);
    CHECK(l.Current == C::Walk && l.Weight > 0.3f && l.Weight < 0.7f);
    run(l, M::Walk, 1.5f);
    CHECK(l.Current == C::Walk && Near(l.Weight, 1.0f) && l.Time < 1.0f);
    CHECK(Near(l.Time, std::fmod(1.6f, 1.0f), 2.0f * dt)); // looped, not rescaled
    run(l, M::None, 0.1f);
    CHECK(l.Current == C::Walk && l.Weight > 0.3f && l.Weight < 0.7f);
    run(l, M::None, 0.2f);
    CHECK(l.Current == C::None && Near(l.Weight, 0.0f));
    // Sprinting: the in plays once into the loop (a fade between them), the out once back to rest.
    l = fresh();
    run(l, M::Sprint, 0.4f);
    CHECK(l.Current == C::SprintIn);
    CHECK(run(l, M::Sprint, 0.2f) && l.Current == C::Sprint && l.Fade < 1.0f);
    run(l, M::Sprint, 2.0f);
    CHECK(l.Current == C::Sprint && Near(l.Fade, 1.0f) && Near(l.Weight, 1.0f));
    run(l, M::None, 0.3f);
    CHECK(l.Current == C::SprintOut && Near(l.Weight, 1.0f)); // the out plays in full
    run(l, M::None, 0.6f);
    CHECK(l.Current == C::None && Near(l.Weight, 0.0f));
    // Sprint to walk goes through the out; walk to sprint through the in.
    l = fresh();
    run(l, M::Sprint, 1.0f);
    run(l, M::Walk, 0.3f);
    CHECK(l.Current == C::SprintOut);
    run(l, M::Walk, 0.4f);
    CHECK(l.Current == C::Walk && Near(l.Weight, 1.0f));
    run(l, M::Sprint, 0.1f);
    CHECK(l.Current == C::SprintIn);
    // An action or the sights take the arms: the sprint eases out but keeps running, and comes back without the in.
    l = fresh();
    run(l, M::Sprint, 1.0f);
    run(l, M::Sprint, 0.3f, /*free=*/false);
    CHECK(l.Current == C::Sprint && Near(l.Weight, 0.0f));
    CHECK(!run(l, M::Sprint, 0.3f) && l.Current == C::Sprint && Near(l.Weight, 1.0f));
    // A clip that isn't there: no in (straight to the loop), no walk (the idle shows).
    l = fresh();
    l.Length[(int)C::SprintIn] = 0.0f;
    run(l, M::Sprint, 0.05f);
    CHECK(l.Current == C::Sprint);
    l = fresh();
    l.Length[(int)C::Walk] = 0.0f;
    run(l, M::Walk, 0.5f);
    CHECK(l.Current == C::None && Near(l.Weight, 0.0f));

    // In step with the legs: the body's stride (a walk's 1.167 s, 0.857 strides a second) drives the loops, the dip on
    // a footfall (either), whatever the loop's own length.
    struct Legs {
        float Phase = 0.3f, Rate = 1.0f / 1.1667f;
    };
    auto loopShare = [](const L& x) { return x.Time / x.Length[(int)x.Current]; };
    auto offStep = [&](const L& x, const Legs& legs) { // how far the loop's dip is from a footfall, in loops
        float e = loopShare(x) - (x.Dip[(int)x.Current] + legs.Phase);
        e -= 0.5f * std::floor(e / 0.5f + 0.5f);
        return std::fabs(e);
    };
    auto runLegs = [&](L& x, M want, float seconds, Legs& legs, float* maxStep = nullptr) {
        for (float t = 0.0f; t < seconds - 1e-4f; t += dt) {
            const float before = x.Time;
            const C cur = x.Current;
            x.Step(want, true, dt, legs.Phase, legs.Rate); // the body's phase from its last update ...
            legs.Phase += legs.Rate * dt;                  // ... then the body moves on
            legs.Phase -= std::floor(legs.Phase);
            if (maxStep && cur == x.Current && !x.Switched && x.Weight > 0.0f) {
                float d = (x.Time - before) / x.Length[(int)x.Current];
                d -= std::floor(d);
                *maxStep = std::max(*maxStep, d);
            }
        }
    };
    l = fresh();
    l.Dip[(int)C::Walk] = 0.12f;
    l.Dip[(int)C::Sprint] = 0.31f;
    Legs legs;
    runLegs(l, M::Walk, 0.05f, legs);
    CHECK(l.Current == C::Walk && offStep(l, legs) < 0.005f); // straight into step
    float maxStep = 0.0f;
    runLegs(l, M::Walk, 2.0f, legs, &maxStep);
    CHECK(offStep(l, legs) < 0.005f);
    CHECK(Near(maxStep, legs.Rate * dt, 0.002f)); // at the legs' pace (a 1 s loop: 0.857 a second, not 1)
    // Knocked out of step (a hitch): drawn back within a second, never more than a third faster or slower a frame.
    l.Time = std::fmod(l.Time + 0.1f * l.Length[(int)C::Walk], l.Length[(int)C::Walk]);
    maxStep = 0.0f;
    runLegs(l, M::Walk, 1.0f, legs, &maxStep);
    CHECK(offStep(l, legs) < 0.01f);
    CHECK(maxStep < 1.36f * legs.Rate * dt);
    // Into the sprint: the in on its own clock, then the loop straight into step (its own dip), the legs now a jog's.
    legs.Rate = 1.0f / 0.7f;
    runLegs(l, M::Sprint, 0.8f, legs);
    CHECK(l.Current == C::Sprint && offStep(l, legs) < 0.005f);
    runLegs(l, M::Sprint, 2.0f, legs);
    CHECK(offStep(l, legs) < 0.005f);
    // Turned off: the loops play on their own clock with the legs there all the same.
    l = fresh();
    l.StrideLock = false;
    legs = Legs{};
    runLegs(l, M::Walk, 1.6f, legs);
    CHECK(Near(l.Time, std::fmod(1.6f, 1.0f), 2.0f * dt));
    // PhaseOffset: the dip lands that share of a stride after the footfall.
    l = fresh();
    l.PhaseOffset = 0.1f;
    legs = Legs{};
    runLegs(l, M::Walk, 1.0f, legs);
    {
        float e = loopShare(l) - (l.Dip[(int)C::Walk] + legs.Phase - 0.1f);
        e -= 0.5f * std::floor(e / 0.5f + 0.5f);
        CHECK(std::fabs(e) < 0.005f);
    }
}

void TestTimeWarp() {
    // Identity: no shared events, same length.
    WeaponTimeWarp w;
    CHECK(WeaponTimeWarp::Build(2.0f, {}, 2.0f, {}, w));
    CHECK(Near(w.ClipTime(0.7f), 0.7f) && Near(w.ActionTime(1.3f), 1.3f));
    // Events land exactly: the timeline's mag_out at 1.0 is the clip's 0.8, mag_in 2.0 is 2.4.
    const auto action = Ev({{"mag_out", 1.0f}, {"mag_in", 2.0f}, {"ammo_refill", 2.0f}});
    const auto clip = Ev({{"mag_out", 0.8f}, {"mag_in", 2.4f}, {"clip_only", 0.1f}});
    std::string err;
    CHECK(WeaponTimeWarp::Build(3.0f, action, 3.2f, clip, w, &err));
    CHECK(Near(w.ClipTime(1.0f), 0.8f) && Near(w.ClipTime(2.0f), 2.4f));
    CHECK(Near(w.ClipTime(0.0f), 0.0f) && Near(w.ClipTime(3.0f), 3.2f)); // first and last frame kept
    CHECK(Near(w.ClipTime(0.5f), 0.4f));                                  // linear inside a segment
    CHECK(Near(w.RateAt(1.5f), 1.6f) && Near(w.RateAt(0.5f), 0.8f));
    CHECK(w.Knots().size() == 4); // start, the two shared events, end (clip_only and ammo_refill are not knots)
    {
        // Paced by the clip's motion: still over its first 0.4 s, fast after. The stretched first segment (0.8 clip s
        // over 1.0 action s) spends its extra time in the still part; the events still land exactly.
        WeaponTimeWarp p = w;
        std::vector<float> speed;
        for (int k = 0; k <= 96; ++k) speed.push_back(k < 12 ? 0.0f : 2.0f);
        p.Pace(speed);
        CHECK(Near(p.ClipTime(1.0f), 0.8f) && Near(p.ClipTime(2.0f), 2.4f) && Near(p.ClipTime(3.0f), 3.2f));
        CHECK(p.RateAt(0.2f) < 0.78f && p.RateAt(0.9f) > 0.84f); // the still part slowed more than the moving (even: 0.8)
        float last = -1.0f;
        bool up = true;
        for (float t = 0.0f; t <= 3.0f; t += 0.01f) {
            up = up && p.ClipTime(t) >= last;
            last = p.ClipTime(t);
        }
        CHECK(up);
        // Squeezed (the second segment: 1.6 clip s in 1.0 action s), the speed-up goes to the slow frames too; nothing
        // still means nothing to favour: it stays close to even.
        CHECK(Near(p.RateAt(1.5f), 1.6f, 0.05f));
    }
    {
        // A big stretch (the AK's tac reload: 0.37 clip s over 0.9 action s): no slow motion through the moves (none
        // under 0.8x away from the pause), the rest one eased pause at the stillest moment (the clip's 0.2 s), and the
        // event still exactly on its time.
        WeaponTimeWarp big;
        CHECK(WeaponTimeWarp::Build(1.5f, Ev({{"mag_out", 0.9f}}), 0.97f, Ev({{"mag_out", 0.37f}}), big, &err));
        std::vector<float> speed;
        for (int k = 0; k <= 30; ++k) speed.push_back(k == 6 ? 0.05f : 1.0f + 0.5f * (float)(k % 3));
        big.Pace(speed);
        CHECK(Near(big.ClipTime(0.9f), 0.37f) && Near(big.ClipTime(1.5f), 0.97f));
        float slowest = 9.0f, slowestAway = 9.0f;
        for (float t = 0.005f; t < 0.9f; t += 0.01f) {
            const float r = big.RateAt(t);
            slowest = std::min(slowest, r);
            const float c = big.ClipTime(t);
            if (c < 0.2f - 0.25f || c > 0.2f + 0.25f) slowestAway = std::min(slowestAway, r);
        }
        CHECK(slowest < 0.3f);       // a pause...
        CHECK(slowestAway > 0.79f);  // ...and full-speed moves around it
    }
    // Monotonic and invertible.
    float prev = -1.0f;
    bool rising = true, inverts = true;
    for (int i = 0; i <= 300; ++i) {
        const float t = 3.0f * i / 300.0f;
        const float c = w.ClipTime(t);
        rising = rising && c >= prev;
        inverts = inverts && Near(w.ActionTime(c), t, 1e-3f);
        prev = c;
    }
    CHECK(rising && inverts);
    CHECK(Near(w.ClipTime(-1.0f), 0.0f) && Near(w.ClipTime(9.0f), 3.2f)); // clamped
    // Disagreeing orders, coincident events and out-of-range times are refused.
    CHECK(!WeaponTimeWarp::Build(3.0f, action, 3.2f, Ev({{"mag_out", 2.4f}, {"mag_in", 0.8f}}), w, &err));
    CHECK(!err.empty());
    CHECK(!WeaponTimeWarp::Build(3.0f, Ev({{"a", 1.0f}, {"b", 1.0f}}), 3.0f, Ev({{"a", 1.0f}, {"b", 2.0f}}), w));
    CHECK(!WeaponTimeWarp::Build(3.0f, action, 2.0f, clip, w)); // mag_in 2.4 past the clip's end
    CHECK(!WeaponTimeWarp::Build(0.0f, {}, 1.0f, {}, w));
    // The AK's real data: every action's clip is played straight (its events are the timeline's own).
    WeaponDefinition d;
    if (LoadAk(d))
        for (const WeaponAction& a : d.Actions) {
            WeaponTimeWarp aw;
            CHECK(WeaponTimeWarp::Build(a.Duration, a.Events, a.FirstPerson.Timing.Length > 0.0f ? a.FirstPerson.Timing.Length : a.Duration,
                                        a.FirstPerson.Timing.Events, aw));
            for (const WeaponEvent& e : a.FirstPerson.Timing.Events) CHECK(Near(aw.ClipTime(a.FindEvent(e.Name)->Time), e.Time));
        }
}

void TestTimeline() {
    WeaponAction a;
    a.Id = "test";
    a.Duration = 2.0f;
    a.Events = Ev({{"start", 0.0f}, {"one", 0.5f}, {"two", 0.5f}, {"three", 1.25f}, {"end", 2.0f}});
    WeaponActionTimeline t;
    std::vector<const WeaponEvent*> fired;
    t.Start(a);
    t.Advance(0.0f, fired); // a zero step still fires what is at 0
    CHECK(fired.size() == 1 && fired[0]->Name == "start");
    fired.clear();
    t.Advance(0.5f, fired); // (0, 0.5]: both events at 0.5, in file order
    CHECK(fired.size() == 2 && fired[0]->Name == "one" && fired[1]->Name == "two");
    fired.clear();
    t.Advance(0.5f, fired); // (0.5, 1.0]: nothing
    CHECK(fired.empty() && !t.Finished());
    fired.clear();
    t.Advance(10.0f, fired); // one huge step: everything left, in order, and clamped at the end
    CHECK(fired.size() == 2 && fired[0]->Name == "three" && fired[1]->Name == "end");
    CHECK(t.Finished() && Near(t.Time(), 2.0f));
    // A fresh start fires from 0 again; one big first step catches all of them.
    fired.clear();
    t.Start(a);
    t.Advance(5.0f, fired);
    CHECK(fired.size() == 5);
}

void TestReloadGameplay() {
    if (AkAbsent()) return;
    WeaponDefinition d;
    if (!LoadAk(d)) {
        CHECK(false);
        return;
    }
    WeaponController c;
    c.Reset(d, /*draw=*/false);
    CHECK(c.Ammo().Magazine == 30 && c.Ammo().Chambered && c.Ammo().Total() == 31);
    CHECK(c.ReloadAction().empty()); // full: R does nothing
    // Tac reload: ten rounds gone, refilled exactly at ammo_refill (1.55 s), not a frame before; the chamber keeps its round.
    c.SetAmmo({20, true});
    CHECK(c.ReloadAction() == "tac_reload");
    WeaponInput r;
    r.ReloadPressed = true;
    c.Update(0.0f, r);
    CHECK(c.Timeline().Is("tac_reload"));
    const float refill = d.FindAction("tac_reload")->FindEvent("ammo_refill")->Time;
    const float step = 1.0f / 64.0f; // exact in binary: the sums below are the timeline's own, to the bit
    float t = 0.0f;
    bool early = false;
    while (t + step < refill) {
        c.Update(step, {});
        t += step;
        early = early || c.Ammo().Magazine != 20;
    }
    CHECK(!early);
    c.Update(step, {});
    CHECK(c.Ammo().Magazine == 30 && c.Ammo().Chambered);
    bool sawOut = false, sawIn = false;
    // A second reload can't start mid-reload; the rest plays out.
    c.Update(0.0f, r);
    CHECK(c.Timeline().Is("tac_reload"));
    for (int i = 0; i < 400 && c.Timeline().Playing(); ++i) c.Update(step, {});
    CHECK(!c.Timeline().Playing());
    // Empty reload: dry gun; the magazine refills at ammo_refill, the chamber loads at chamber (one round from it).
    c.SetAmmo({0, false});
    CHECK(c.ReloadAction() == "empty_reload");
    c.Update(0.0f, r);
    CHECK(c.Timeline().Is("empty_reload"));
    std::vector<std::string> order;
    for (int i = 0; i < 400 && c.Timeline().Playing(); ++i) {
        c.Update(step, {});
        for (const WeaponEventRecord& e : c.Events()) {
            order.push_back(e.Event);
            if (e.Event == "mag_out") sawOut = c.Ammo().Total() == 0;
            if (e.Event == "ammo_refill") sawIn = c.Ammo().Magazine == 30 && !c.Ammo().Chambered;
        }
    }
    CHECK(sawOut && sawIn);
    CHECK(c.Ammo().Magazine == 29 && c.Ammo().Chambered && c.Ammo().Total() == 30);
    const std::vector<std::string> want{"mag_out", "mag_in", "ammo_refill", "bolt_back", "bolt_release", "chamber"};
    CHECK(order == want);
    // One round left (in the chamber): still a tac reload.
    c.SetAmmo({0, true});
    CHECK(c.ReloadAction() == "tac_reload");
    // Holster / draw: holstered, nothing fires; the draw brings it back.
    WeaponInput h;
    h.HolsterPressed = true;
    c.SetAmmo({30, true});
    c.Update(0.0f, h);
    for (int i = 0; i < 100; ++i) c.Update(step, {});
    CHECK(c.Holstered());
    WeaponInput fire;
    fire.FirePressed = fire.FireHeld = true;
    c.Update(step, fire);
    CHECK(c.ShotsThisStep() == 0 && !c.AimAllowed());
    c.Update(0.0f, h);
    CHECK(c.Timeline().Is("draw") && !c.Holstered());
}

// A pump shotgun in code (no files): a 4-round tube plus the chamber.
WeaponDefinition MakeShotgun(bool startEmpty, bool loopEnd) {
    WeaponDefinition d;
    d.Id = "test_shotgun";
    d.Class = WeaponClass::Shotgun;
    d.Fire.Rpm = 300.0f;
    d.Fire.Magazine = 4;
    d.Fire.Chamber = true;
    d.Fire.Cycle = WeaponCycle::Pump;
    auto add = [&](const char* id, float dur, std::vector<WeaponEvent> ev, bool aimable = false) {
        WeaponAction a;
        a.Id = id;
        a.Duration = dur;
        a.Events = std::move(ev);
        a.Aimable = aimable;
        d.Actions.push_back(a);
    };
    add("fire", 0.7f, Ev({{"shot", 0.0f}}), true);
    add("pump", 0.75f, Ev({{"chamber", 0.4f}}), true);
    add("reload_start", 0.5f, {});
    if (startEmpty) add("reload_start_empty", 2.0f, Ev({{"round_in", 1.2f}}));
    add("reload_loop", 1.0f, Ev({{"round_in", 0.5f}}));
    if (loopEnd) add("reload_loop_end", 1.5f, Ev({{"round_in", 0.5f}}));
    add("reload_end", 0.8f, {});
    add("draw", 0.5f, {});
    add("holster", 0.5f, {});
    return d;
}

// Runs the controller until it rests (or `frames` run out), with `in` each step; the actions it played, in order.
std::vector<std::string> RunActions(WeaponController& c, const WeaponInput& first, int frames = 1000,
                                    const WeaponInput* each = nullptr) {
    const float step = 1.0f / 64.0f;
    std::vector<std::string> seen;
    c.Update(0.0f, first);
    if (c.Timeline().Playing()) seen.push_back(c.Timeline().Action()->Id);
    for (int i = 0; i < frames && c.Timeline().Playing(); ++i) {
        const WeaponAction* before = c.Timeline().Action();
        const float t = c.Timeline().Time();
        c.Update(step, each ? *each : WeaponInput{});
        // A new action, or the same one again (a loop restarts: its time goes back).
        if (c.Timeline().Playing() && (c.Timeline().Action() != before || c.Timeline().Time() < t))
            seen.push_back(c.Timeline().Action()->Id);
    }
    return seen;
}

void TestShotgunGameplay() {
    using V = std::vector<std::string>;
    const float step = 1.0f / 64.0f;
    WeaponDefinition d = MakeShotgun(/*startEmpty=*/true, /*loopEnd=*/true);
    WeaponController c;
    c.Reset(d, /*draw=*/false);
    CHECK(c.Ammo().Total() == 5 && c.ReloadAction().empty());

    // Fire: the shot empties the chamber (no round stripped); the pump follows on its own and chambers from the tube.
    WeaponInput fire;
    fire.FirePressed = fire.FireHeld = true;
    c.Update(0.0f, fire);
    CHECK(c.ShotsThisStep() == 1 && !c.Ammo().Chambered && c.Ammo().Magazine == 4);
    CHECK(c.AimAllowed());
    WeaponInput hold;
    hold.FireHeld = true;
    bool shotEarly = false, aimAll = true, sawPump = false;
    for (int i = 0; i < 200 && c.Timeline().Playing(); ++i) {
        c.Update(step, i == 20 ? fire : hold); // a press mid-fire: the chamber is empty, nothing leaves
        shotEarly = shotEarly || c.ShotsThisStep() > 0;
        aimAll = aimAll && c.AimAllowed();
        sawPump = sawPump || c.Timeline().Is("pump");
    }
    CHECK(!shotEarly && aimAll && sawPump);
    CHECK(c.Ammo().Chambered && c.Ammo().Magazine == 3);

    // The pump picks up the fire's leftover time: one long step across the fire's end lands inside the pump.
    c.Update(0.0f, fire);
    c.Update(1.0f, {});
    CHECK(c.Timeline().Is("pump") && Near(c.Timeline().Time(), 0.3f, 1e-4f));
    for (int i = 0; i < 100 && c.Timeline().Playing(); ++i) c.Update(step, {});
    CHECK(c.Ammo().Chambered && c.Ammo().Magazine == 2);

    // Reload with the chamber loaded: start, a loop per round, the last round by loop_end (no reload_end after it).
    WeaponInput r;
    r.ReloadPressed = true;
    CHECK(c.ReloadAction() == "reload_start");
    CHECK(RunActions(c, r) == V({"reload_start", "reload_loop", "reload_loop_end"}));
    CHECK(c.Ammo().Magazine == 4 && c.Ammo().Chambered && !c.Timeline().Playing());

    // Dry: start_empty loads the chamber, then the tube.
    c.SetAmmo({0, false});
    CHECK(c.ReloadAction() == "reload_start_empty");
    CHECK(RunActions(c, r) == V({"reload_start_empty", "reload_loop", "reload_loop", "reload_loop", "reload_loop_end"}));
    CHECK(c.Ammo().Magazine == 4 && c.Ammo().Chambered);

    // Only the chamber short and the tube full: the pump, not a reload; the trigger on that empty chamber pumps too.
    c.SetAmmo({4, false});
    CHECK(c.ReloadAction() == "pump");
    c.Update(0.0f, fire);
    CHECK(c.Timeline().Is("pump") && c.ShotsThisStep() == 0);
    for (int i = 0; i < 100 && c.Timeline().Playing(); ++i) c.Update(step, {});
    CHECK(c.Ammo().Chambered && c.Ammo().Magazine == 3);

    // The trigger mid-reload: the round in hand goes in, then reload_end; still held as it ends, the gun fires at once.
    c.SetAmmo({1, true});
    c.Update(0.0f, r);
    for (int i = 0; i < 40; ++i) c.Update(step, {}); // into the first loop (start is 0.5 s)
    CHECK(c.Timeline().Is("reload_loop"));
    c.Update(step, fire);
    bool firedAtEnd = false, sawEnd = false;
    for (int i = 0; i < 400; ++i) {
        c.Update(step, hold);
        sawEnd = sawEnd || c.Timeline().Is("reload_end");
        if (c.ShotsThisStep() > 0) {
            firedAtEnd = sawEnd;
            break;
        }
    }
    CHECK(sawEnd && firedAtEnd);
    CHECK(c.Ammo().Magazine == 2 && !c.Ammo().Chambered); // one round loaded, then the one in the chamber fired

    // Without the optional actions: plain start, loops, reload_end; a dry gun's first loop round goes to the chamber.
    WeaponDefinition plain = MakeShotgun(false, false);
    WeaponController p;
    p.Reset(plain, false);
    p.SetAmmo({2, false});
    CHECK(p.ReloadAction() == "reload_start");
    CHECK(RunActions(p, r) == V({"reload_start", "reload_loop", "reload_loop", "reload_loop", "reload_end"}));
    CHECK(p.Ammo().Magazine == 4 && p.Ammo().Chambered);

    // Nothing to fire: the trigger doesn't cut a dry reload short.
    p.SetAmmo({0, false});
    p.Update(0.0f, r);
    for (int i = 0; i < 40; ++i) p.Update(step, {});
    p.Update(step, fire);
    for (int i = 0; i < 1000 && p.Timeline().Playing(); ++i) p.Update(step, {});
    CHECK(p.Ammo().Magazine == 4 && p.Ammo().Chambered);
}

// Cut-off actions leave the gun right: a reload switched away after its refill but before the rack still racks the next
// time (it was left full and dead for good); the trigger cuts an inspect; a revolver's crane out dumps the cylinder.
void TestCutOffActions() {
    if (AkAbsent()) return;
    const float step = 1.0f / 60.0f;
    WeaponDefinition d;
    if (!LoadAk(d)) {
        CHECK(false);
        return;
    }
    WeaponController c;
    c.Reset(d, false);
    WeaponInput r;
    r.ReloadPressed = true;
    c.SetAmmo({0, false});
    c.Update(0.0f, r);
    CHECK(c.Timeline().Is("empty_reload"));
    bool refilled = false;
    for (int i = 0; i < 400 && !refilled; ++i) {
        c.Update(step, {});
        for (const WeaponEventRecord& e : c.Events()) refilled |= e.Event == "ammo_refill";
    }
    CHECK(refilled && !c.Ammo().Chambered);
    CHECK(c.HolsterForSwitch());
    for (int i = 0; i < 200 && !c.Holstered(); ++i) c.Update(step, {});
    CHECK(c.Holstered() && c.Ammo().Magazine == 30 && !c.Ammo().Chambered);
    CHECK(c.TryStart("draw"));
    for (int i = 0; i < 200 && c.Timeline().Playing(); ++i) c.Update(step, {});
    CHECK(c.ReloadAction() == "empty_reload");
    c.Update(0.0f, r);
    for (int i = 0; i < 400 && c.Timeline().Playing(); ++i) c.Update(step, {});
    CHECK(c.Ammo().Chambered && c.Ammo().Total() == 30);
    // The trigger cuts an inspect; the round waits for the gun to come back up, and goes only if the trigger is still
    // held then. Pressed and let go at once: the inspect cut, nothing fired.
    WeaponInput look;
    look.InspectPressed = true;
    c.Update(0.0f, look);
    CHECK(c.Timeline().Is("inspect"));
    for (int i = 0; i < 20; ++i) c.Update(step, {});
    WeaponInput fire;
    fire.FirePressed = fire.FireHeld = true;
    c.Update(step, fire);
    CHECK(c.ShotsThisStep() == 0 && !c.Timeline().Playing());
    WeaponInput held;
    held.FireHeld = true;
    int shots = 0, firstAt = -1;
    for (int i = 0; i < 30; ++i) {
        c.Update(step, held);
        if (c.ShotsThisStep() > 0 && firstAt < 0) firstAt = i + 1;
        shots += c.ShotsThisStep();
    }
    CHECK(firstAt >= 13 && firstAt <= 15); // 0.22 s at 60 Hz
    CHECK(shots >= 1);
    for (int i = 0; i < 30; ++i) c.Update(step, {});
    c.Update(0.0f, look);
    CHECK(c.Timeline().Is("inspect"));
    for (int i = 0; i < 20; ++i) c.Update(step, {});
    const int before = c.Ammo().Total();
    c.Update(step, fire);
    for (int i = 0; i < 30; ++i) c.Update(step, {});
    CHECK(c.Ammo().Total() == before && !c.Timeline().Playing());
    // The revolver: switched away after the crane is out, the cylinder holds nothing (its rounds were thrown out).
    WeaponDefinition rv;
    std::string err;
    if (!WeaponDefinition::LoadFile(ProjectPaths::Resolve("weapons/revolver38.weapon.json"), rv, err)) {
        CHECK(false);
        return;
    }
    WeaponController g;
    g.Reset(rv, false);
    g.SetAmmo({3, false});
    g.Update(0.0f, r);
    CHECK(g.Timeline().Playing());
    bool out = false;
    for (int i = 0; i < 600 && !out; ++i) {
        g.Update(step, {});
        for (const WeaponEventRecord& e : g.Events()) out |= e.Event == "mag_out";
    }
    CHECK(out && g.Ammo().Total() == 0);
    CHECK(g.HolsterForSwitch());
    for (int i = 0; i < 200 && !g.Holstered(); ++i) g.Update(step, {});
    CHECK(g.Ammo().Total() == 0 && g.ReloadAction() == "empty_reload");
}

void TestFireRate() {
    if (AkAbsent()) return;
    WeaponDefinition d;
    if (!LoadAk(d)) {
        CHECK(false);
        return;
    }
    WeaponController c;
    c.Reset(d, false);
    CHECK(c.Mode() == WeaponFireMode::Auto);
    CHECK(Near(d.Fire.CycleSeconds(), 60.0f / 700.0f));
    // Auto, held for one second at 60 Hz: the first round at once, then one per 60/700 s -> 12.
    WeaponInput hold;
    hold.FireHeld = true;
    hold.FirePressed = true;
    int shots = 0;
    for (int i = 0; i < 60; ++i) {
        c.Update(1.0f / 60.0f, hold);
        hold.FirePressed = false;
        shots += c.ShotsThisStep();
    }
    CHECK(shots == 12);
    CHECK(c.Ammo().Total() == 31 - 12);
    // The same second in two half-second steps: the same rounds (a long frame neither loses nor adds any).
    c.Reset(d, false);
    shots = 0;
    for (int i = 0; i < 2; ++i) {
        c.Update(0.5f, hold);
        shots += c.ShotsThisStep();
    }
    CHECK(shots >= 11 && shots <= 12);
    // Until it runs dry: 31 rounds (30 + the chamber), then nothing; the gun asks for an empty reload.
    c.Reset(d, false);
    shots = 0;
    for (int i = 0; i < 600; ++i) {
        c.Update(1.0f / 60.0f, hold);
        shots += c.ShotsThisStep();
    }
    CHECK(shots == 31 && c.Ammo().Total() == 0 && c.ReloadAction() == "empty_reload");
    // Semi: holding fires once; each new press fires once, never faster than the cycle.
    c.Reset(d, false);
    WeaponInput mode;
    mode.ModePressed = true;
    c.Update(0.0f, mode);
    CHECK(c.Mode() == WeaponFireMode::Semi);
    shots = 0;
    WeaponInput press;
    press.FireHeld = press.FirePressed = true;
    c.Update(1.0f / 60.0f, press);
    shots += c.ShotsThisStep();
    for (int i = 0; i < 30; ++i) {
        c.Update(1.0f / 60.0f, hold);
        hold.FirePressed = false;
        shots += c.ShotsThisStep();
    }
    CHECK(shots == 1);
    c.Update(1.0f / 60.0f, press);
    CHECK(c.ShotsThisStep() == 1);
    c.Update(1.0f / 60.0f, press); // a second press inside the cycle: held back
    CHECK(c.ShotsThisStep() == 0);
    // Firing can be cut by a reload; a reload is not cut by firing.
    c.SetAmmo({10, true});
    WeaponInput r;
    r.ReloadPressed = true;
    c.Update(0.0f, r);
    CHECK(c.Timeline().Is("tac_reload"));
    c.Update(0.2f, press);
    CHECK(c.ShotsThisStep() == 0 && c.Timeline().Is("tac_reload"));
}

void TestClipEventMeasure() {
    // A synthetic magazine: still, out from sample 10, gone, back and seated from sample 40 on.
    BoneTrack t;
    for (int i = 0; i <= 60; ++i) {
        float y = 0.0f;
        if (i >= 10 && i < 40) y = -0.01f * float(std::min(i - 9, 40 - i));
        t.Transforms.push_back(glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, y, 0.0f)));
    }
    ClipEventSettings s;
    CHECK(ClipEvents::FirstDepartureFromStart(t, s) == 10);
    CHECK(ClipEvents::SettledAtEnd(t, s) == 40);
    CHECK(Near(ClipEvents::TimeOf(t, 30), 0.5f));
    // A bolt: back to its furthest at 20, home again at 26.
    BoneTrack b;
    for (int i = 0; i <= 40; ++i) {
        float z = 0.0f;
        if (i > 12 && i <= 20) z = 0.01f * float(i - 12);
        if (i > 20 && i < 26) z = 0.08f - 0.016f * float(i - 20);
        b.Transforms.push_back(glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, z)));
    }
    CHECK(ClipEvents::FurthestFromStart(b, s) == 20);
    CHECK(ClipEvents::ReturnToStartAfter(b, 20, s) == 25); // 0.08 - 0.016*5 = 0: back at rest
    // A rotation counts through the lever arm: 0.1 rad at 0.1 m = 1 cm.
    const glm::mat4 turned = glm::rotate(glm::mat4(1.0f), 0.1f, glm::vec3(1.0f, 0.0f, 0.0f));
    CHECK(Near(ClipEvents::Offset(turned, glm::mat4(1.0f), 0.1f), 0.01f, 1e-4f));
}

// The data file's clip event times against the clips themselves (the method in ClipEventExtraction.h), each within one
// 60 Hz frame. Skipped when the AK's clips are not on disk (they are not in git).
void TestAkClipEvents() {
    if (AkAbsent()) return;
    WeaponDefinition d;
    if (!LoadAk(d)) {
        CHECK(false);
        return;
    }
    const WeaponAction* tac = d.FindAction("tac_reload");
    std::error_code ec;
    if (!tac || !std::filesystem::is_regular_file(ProjectPaths::Resolve(tac->FirstPerson.Weapon), ec)) {
        std::cout << "[UnitTest]   skipped: the AK's clips are not on disk\n";
        return;
    }
    const ClipEventSettings s;
    const float frame = 1.0f / 60.0f + 1e-3f;
    auto clipTime = [](const WeaponAction& a, const char* e) {
        for (const WeaponEvent& x : a.FirstPerson.Timing.Events)
            if (x.Name == e) return x.Time;
        return -1.0f;
    };
    auto track = [&](const WeaponAction& a, const char* bone, BoneTrack& t) {
        std::string err;
        auto clip = WeaponClip::Load(ProjectPaths::Resolve(a.FirstPerson.Weapon), err);
        if (!clip) std::cout << "[UnitTest]   " << err << "\n";
        return clip && ClipEvents::TrackFromClip(*clip, bone, d.FirstPerson.WeaponRoot, 60.0f, t);
    };
    for (const char* id : {"tac_reload", "empty_reload"}) {
        const WeaponAction& a = *d.FindAction(id);
        BoneTrack mag;
        CHECK(track(a, d.MagazineBone.c_str(), mag));
        if (mag.Transforms.empty()) continue;
        const float out = ClipEvents::TimeOf(mag, ClipEvents::FirstDepartureFromStart(mag, s));
        const float in = ClipEvents::TimeOf(mag, ClipEvents::SettledAtEnd(mag, s));
        std::cout << "[UnitTest]   " << id << ": mag_out " << out << " s, mag_in " << in << " s (measured)\n";
        CHECK(std::abs(out - clipTime(a, "mag_out")) <= frame);
        CHECK(std::abs(in - clipTime(a, "mag_in")) <= frame);
    }
    for (const char* id : {"empty_reload", "fire", "inspect"}) {
        const WeaponAction& a = *d.FindAction(id);
        BoneTrack bolt;
        CHECK(track(a, "bolt", bolt));
        if (bolt.Transforms.empty()) continue;
        const int back = ClipEvents::FurthestFromStart(bolt, s);
        const float tBack = ClipEvents::TimeOf(bolt, back);
        const float tHome = ClipEvents::TimeOf(bolt, ClipEvents::ReturnToStartAfter(bolt, back, s));
        std::cout << "[UnitTest]   " << id << ": bolt_back " << tBack << " s, home " << tHome << " s (measured)\n";
        CHECK(std::abs(tBack - clipTime(a, "bolt_back")) <= frame);
        const float home = clipTime(a, std::string(id) == "fire" ? "bolt_home" : "bolt_release");
        CHECK(std::abs(tHome - home) <= frame);
    }
    // Each first-person clip's length is the data's.
    for (const WeaponAction& a : d.Actions) {
        std::string err;
        auto arms = WeaponClip::Load(ProjectPaths::Resolve(a.FirstPerson.Arms), err);
        CHECK(arms != nullptr);
        if (arms && a.FirstPerson.Timing.Length > 0.0f) CHECK(std::abs(arms->Length() - a.FirstPerson.Timing.Length) <= frame);
    }
    // The movement clips load and run longer than a frame.
    for (const std::string* rel : {&d.FirstPerson.Move.WalkClip, &d.FirstPerson.Move.SprintInClip,
                                   &d.FirstPerson.Move.SprintClip, &d.FirstPerson.Move.SprintOutClip}) {
        if (!std::filesystem::is_regular_file(ProjectPaths::Resolve(*rel), ec)) continue;
        std::string err;
        auto clip = WeaponClip::Load(ProjectPaths::Resolve(*rel), err);
        CHECK(clip != nullptr);
        if (clip) std::cout << "[UnitTest]   " << *rel << ": " << clip->Length() << " s\n";
        CHECK(clip && clip->Length() > frame);
    }
}
const char* const k870File = "weapons/remington870.weapon.json";

// The 870: its file loads; the pump and shell events measured from its weapon-rig clips are the data's; every clip is
// the data's length; and it plays a dry reload to full (skips when the clips are not on disk).
void TestR870() {
    if (!std::filesystem::exists(std::filesystem::u8path(ProjectPaths::Resolve(k870File)))) {
        UnitTestSupport::Skip("the 870 weapon file is not in this project (packaged build)");
        return;
    }
    WeaponDefinition d;
    std::string err;
    CHECK(WeaponDefinition::LoadFile(ProjectPaths::Resolve(k870File), d, err));
    if (!err.empty()) std::cout << "[UnitTest]   " << err << "\n";
    if (d.Id.empty()) return;
    CHECK(d.Class == WeaponClass::Shotgun && d.Fire.Cycle == WeaponCycle::Pump && d.Fire.Magazine == 4);
    CHECK(d.HolsterSlot == WeaponHolsterSlot::BackSecondary);
    CHECK(d.FindAction("pump")->Aimable && d.FindAction("fire")->Aimable && !d.FindAction("reload_loop")->Aimable);

    // Gameplay on the real timelines: a dry gun reloads to 4 + 1, the shot then pumps the next one in.
    WeaponController c;
    c.Reset(d, false);
    c.SetAmmo({0, false});
    WeaponInput r;
    r.ReloadPressed = true;
    CHECK(c.ReloadAction() == "reload_start_empty");
    c.Update(0.0f, r);
    for (int i = 0; i < 2000 && c.Timeline().Playing(); ++i) c.Update(1.0f / 60.0f, {});
    CHECK(c.Ammo().Magazine == 4 && c.Ammo().Chambered);
    WeaponInput fire;
    fire.FirePressed = fire.FireHeld = true;
    c.Update(0.0f, fire);
    CHECK(c.ShotsThisStep() == 1);
    for (int i = 0; i < 200 && c.Timeline().Playing(); ++i) c.Update(1.0f / 60.0f, {});
    CHECK(c.Ammo().Magazine == 3 && c.Ammo().Chambered);

    std::error_code ec;
    if (!std::filesystem::is_regular_file(ProjectPaths::Resolve(d.FindAction("pump")->FirstPerson.Weapon), ec)) {
        std::cout << "[UnitTest]   skipped the clip measures: the 870's clips are not on disk\n";
        return;
    }
    const ClipEventSettings s;
    const float frame = 1.0f / 60.0f + 1e-3f;
    auto clipTime = [](const WeaponAction& a, const char* e) {
        for (const WeaponEvent& x : a.FirstPerson.Timing.Events)
            if (x.Name == e) return x.Time;
        return -1.0f;
    };
    auto track = [&](const WeaponAction& a, const char* bone, BoneTrack& t) {
        std::string e;
        auto clip = WeaponClip::Load(ProjectPaths::Resolve(a.FirstPerson.Weapon), e);
        if (!clip) std::cout << "[UnitTest]   " << e << "\n";
        return clip && ClipEvents::TrackFromClip(*clip, bone, d.FirstPerson.WeaponRoot, 60.0f, t);
    };
    // The pump's stroke: back, then home (the action closes: the chamber, or the shell put in the port).
    for (const char* id : {"pump", "reload_start_empty"}) {
        const WeaponAction& a = *d.FindAction(id);
        BoneTrack pump;
        CHECK(track(a, "Pump", pump));
        if (pump.Transforms.empty()) continue;
        const int back = ClipEvents::FurthestFromStart(pump, s);
        const float tBack = ClipEvents::TimeOf(pump, back);
        const float tHome = ClipEvents::TimeOf(pump, ClipEvents::ReturnToStartAfter(pump, back, s));
        std::cout << "[UnitTest]   " << id << ": pump_back " << tBack << " s, home " << tHome << " s (measured)\n";
        CHECK(std::abs(tBack - clipTime(a, "pump_back")) <= frame);
        CHECK(std::abs(tHome - clipTime(a, std::string(id) == "pump" ? "chamber" : "round_in")) <= frame);
    }
    // A shell pushed into the tube.
    for (const char* id : {"reload_loop", "reload_loop_end"}) {
        const WeaponAction& a = *d.FindAction(id);
        BoneTrack shell;
        CHECK(track(a, "Shell", shell));
        if (shell.Transforms.empty()) continue;
        const float in = ClipEvents::TimeOf(shell, ClipEvents::LastBeforeJump(shell, s));
        std::cout << "[UnitTest]   " << id << ": round_in " << in << " s (measured)\n";
        CHECK(std::abs(in - clipTime(a, "round_in")) <= frame);
    }
    // Each clip's length is the data's (the weapon rig's clips stop when the gun stops moving: never longer).
    for (const WeaponAction& a : d.Actions) {
        std::string e;
        auto arms = WeaponClip::Load(ProjectPaths::Resolve(a.FirstPerson.Arms), e);
        CHECK(arms != nullptr);
        if (arms) {
            std::cout << "[UnitTest]   " << a.Id << ": arms " << arms->Length() << " s\n";
            CHECK(std::abs(arms->Length() - a.FirstPerson.Timing.Length) <= frame);
        }
        if (a.FirstPerson.Weapon.empty()) continue;
        auto gun = WeaponClip::Load(ProjectPaths::Resolve(a.FirstPerson.Weapon), e);
        CHECK(gun != nullptr);
        if (gun) std::cout << "[UnitTest]   " << a.Id << ": weapon " << gun->Length() << " s\n";
        if (gun) CHECK(gun->Length() <= a.FirstPerson.Timing.Length + frame);
    }
}
// Abuse: random presses and steps (0 to 0.4 s, some exactly 0) on every gun. The rules that must hold whatever the
// player does: the rounds stay in range and only a reload event adds any; a shot needs a round and a drawn gun; the
// sights only with an aimable action (or none); nothing plays forever; the same inputs give the same result.
void TestControllerFuzz() {
    std::vector<WeaponDefinition> guns{MakeShotgun(true, true), MakeShotgun(false, false)};
    for (const char* file : {kAkFile, k870File}) {
        WeaponDefinition d;
        std::string err;
        if (std::filesystem::exists(std::filesystem::u8path(ProjectPaths::Resolve(file))) &&
            WeaponDefinition::LoadFile(ProjectPaths::Resolve(file), d, err))
            guns.push_back(d);
    }
    for (const WeaponDefinition& d : guns) {
        auto run = [&](unsigned seed, std::vector<int>* trace) {
            WeaponController c;
            c.Reset(d, seed % 2 == 0);
            unsigned x = seed * 2654435761u + 1u;
            auto rnd = [&] { x ^= x << 13; x ^= x >> 17; x ^= x << 5; return x; };
            bool ok = true;
            float playingFor = 0.0f, lastTime = 0.0f;
            std::string playing;
            const int cap = d.Fire.Magazine + (d.Fire.Chamber ? 1 : 0);
            for (int i = 0; i < 4000; ++i) {
                WeaponInput in;
                const unsigned r = rnd();
                in.FireHeld = (r & 3) != 0 && (r & 64);
                in.FirePressed = in.FireHeld && (r & 8);
                in.ReloadPressed = (r % 23) == 0;
                in.HolsterPressed = (r % 97) == 0;
                in.InspectPressed = (r % 131) == 0;
                in.ModePressed = (r % 61) == 0;
                in.AimHeld = (r & 16) != 0;
                const float dt = (r % 11) == 0 ? 0.0f : float(rnd() % 400) / 1000.0f;
                const int before = c.Ammo().Total();
                const bool holstered = c.Holstered();
                c.Update(dt, in);
                const WeaponAmmo& a = c.Ammo();
                ok = ok && a.Magazine >= 0 && a.Magazine <= d.Fire.Magazine && a.Total() <= cap;
                bool refilled = false;
                for (const WeaponEventRecord& e : c.Events())
                    refilled = refilled || e.Event == "ammo_refill" || e.Event == "round_in" || e.Event == "chamber";
                ok = ok && (a.Total() <= before || refilled);                    // rounds only come from a reload
                ok = ok && a.Total() >= before - c.ShotsThisStep();               // and only leave by the shot
                ok = ok && (c.ShotsThisStep() == 0 || (!holstered && before > 0)); // no shot from nothing
                if (c.AimAllowed()) ok = ok && !c.Holstered() && (!c.Timeline().Playing() || c.Timeline().Action()->Aimable);
                const std::string now = c.Timeline().Playing() ? c.Timeline().Action()->Id : std::string();
                const float t = c.Timeline().Time();
                // The same action still going (not ended and started again this step: its time went on).
                playingFor = now == playing && !now.empty() && t >= lastTime ? playingFor + dt : 0.0f;
                playing = now;
                lastTime = t;
                ok = ok && playingFor < 6.0f; // the longest action is 5 s: nothing is stuck on one
                if (trace) trace->push_back(a.Total() * 1000 + c.ShotsThisStep() * 100 + (int)now.size());
                if (!ok) {
                    std::cout << "[UnitTest]   " << d.Id << " seed " << seed << " step " << i << ": ammo " << a.Magazine
                              << "+" << a.Chambered << " before " << before << " action '" << now << "'\n";
                    break;
                }
            }
            return ok;
        };
        for (unsigned seed = 1; seed <= 24; ++seed) CHECK(run(seed, nullptr));
        std::vector<int> t1, t2;
        run(7, &t1);
        run(7, &t2);
        CHECK(t1 == t2);
    }
}
// The extra actions, back from the old guns: the mag check (R held), the melee (Q) and the idle regrip (the fidget).
// A cylinder loaded a round at a time: an event listed with several times ("round_in": [..]), one per chamber, between
// the crane out and in; the list survives a save and load; a round short, a round outside the swing or a bad entry fail.
// The .38's cylinder index (RevolverCylinderIndex): still before the hand takes it, never back on itself on the way,
// at full speed when it reaches the stop (no ease into it), a little past the stop, then settled on it.
void TestRevolverCylinderIndex() {
    const float T = 0.065f, over = 2.0f / 60.0f, dt = 1.0f / 600.0f;
    CHECK(RevolverCylinderIndex(0.0f, T, over) == 0.0f);
    CHECK(RevolverCylinderIndex(-1.0f, T, over) == 0.0f);
    float prev = 0.0f;
    bool forward = true;
    for (float t = dt; t < T - 0.5f * dt; t += dt) {
        const float x = RevolverCylinderIndex(t, T, over);
        forward = forward && x >= prev;
        prev = x;
    }
    CHECK(forward);
    const float atStop = (RevolverCylinderIndex(T, T, over) - over) - RevolverCylinderIndex(T - dt, T, over);
    CHECK(std::abs(atStop / dt * T - 1.0f / 0.85f) < 0.02f); // the steady speed, right up to the stop
    float most = 0.0f, least = 2.0f;
    for (float t = T; t < T + 0.12f; t += dt) {
        const float x = RevolverCylinderIndex(t, T, over);
        most = std::max(most, x);
        least = std::min(least, x);
    }
    CHECK(std::abs(most - (1.0f + over)) < 1e-4f);
    CHECK(least > 1.0f - over && least < 1.0f);
    CHECK(RevolverCylinderIndex(T + 0.2f, T, over) == 1.0f);
}

// The .38's double action (fire.doubleActionPull): a press draws the hammer back over the pull and the round leaves as
// it gets there (not on the press); a tap is a whole pull; an empty cylinder clicks; a reload started mid-pull takes it;
// the data checks.
void TestDoubleActionPull() {
    const char* file = "weapons/revolver38.weapon.json";
    if (!std::filesystem::exists(std::filesystem::u8path(ProjectPaths::Resolve(file)))) {
        UnitTestSupport::Skip(std::string(file) + " is not in this project (packaged build)");
        return;
    }
    const std::string text = UnitTestSupport::ReadAll(ProjectPaths::Resolve(file));
    WeaponDefinition d;
    std::string err;
    CHECK(WeaponDefinition::FromJsonString(text, d, err));
    CHECK(std::abs(d.Fire.DoubleActionPull - 0.06f) < 1e-6f);
    WeaponDefinition back;
    CHECK(WeaponDefinition::FromJsonString(d.ToJsonString(), back, err) && back.Fire.DoubleActionPull == d.Fire.DoubleActionPull);
    const auto loads = [&](auto edit) {
        nlohmann::json j = nlohmann::json::parse(text);
        edit(j["fire"]);
        WeaponDefinition x;
        std::string e;
        return WeaponDefinition::FromJsonString(j.dump(), x, e);
    };
    CHECK(!loads([](nlohmann::json& f) { f["doubleActionPull"] = 0.6; }));
    CHECK(!loads([](nlohmann::json& f) { f["doubleActionPull"] = -0.1; }));
    CHECK(!loads([](nlohmann::json& f) { f["modes"] = {"semi", "auto"}; }));

    const float dt = 1.0f / 60.0f;
    WeaponController c;
    c.Reset(d, false);
    // A tap: the press only. Frame 0 starts the pull; the round goes on frame 3 (0.06 s at 60 Hz), the hammer back to 0.
    int shotAt = -1;
    float hammerBefore = 0.0f;
    for (int f = 0; f < 10; ++f) {
        WeaponInput in;
        in.FirePressed = in.FireHeld = f == 0;
        if (shotAt < 0) hammerBefore = c.Hammer();
        c.Update(dt, in);
        if (f == 0) CHECK(c.ShotsThisStep() == 0 && c.Pulling() && c.Hammer() > 0.2f && c.Hammer() < 0.35f);
        if (c.ShotsThisStep() > 0 && shotAt < 0) shotAt = f;
    }
    CHECK(shotAt == 3);
    CHECK(hammerBefore > 0.8f && hammerBefore < 1.0f);
    CHECK(!c.Pulling() && c.Hammer() == 0.0f && c.Ammo().Total() == 5);
    // A press inside the cycle (200 rpm, 0.3 s after the shot) starts nothing; one after it does.
    {
        WeaponInput in;
        in.FirePressed = in.FireHeld = true;
        c.Update(dt, in);
        CHECK(!c.Pulling() && c.Hammer() == 0.0f); // 0.13 s after the shot: still cycling
    }
    c.Reset(d, false);
    // A reload pressed mid-pull (three rounds in: something to load) takes the gun: no round.
    WeaponAmmo three = c.Ammo();
    three.Magazine = 3;
    c.SetAmmo(three);
    int shots = 0;
    for (int f = 0; f < 20; ++f) {
        WeaponInput in;
        in.FirePressed = in.FireHeld = f == 0;
        in.ReloadPressed = in.ReloadHeld = f == 1;
        c.Update(dt, in);
        shots += c.ShotsThisStep();
    }
    CHECK(shots == 0 && !c.Pulling() && c.Hammer() == 0.0f);
    // Empty: the pull ends in a click (an event, no round).
    c.Reset(d, false);
    WeaponAmmo empty = c.Ammo();
    empty.Magazine = 0;
    empty.Chambered = false;
    c.SetAmmo(empty);
    bool click = false;
    shots = 0;
    for (int f = 0; f < 6; ++f) {
        WeaponInput in;
        in.FirePressed = in.FireHeld = f == 0;
        c.Update(dt, in);
        shots += c.ShotsThisStep();
        for (const WeaponEventRecord& e : c.Events()) click = click || e.Event == "dry_fire";
    }
    CHECK(click && shots == 0);
}

void TestCylinderRoundByRound() {
    const char* file = "weapons/revolver38.weapon.json";
    if (!std::filesystem::exists(std::filesystem::u8path(ProjectPaths::Resolve(file)))) {
        UnitTestSupport::Skip(std::string(file) + " is not in this project (packaged build)");
        return;
    }
    const std::string text = UnitTestSupport::ReadAll(ProjectPaths::Resolve(file));
    WeaponDefinition d;
    std::string err;
    CHECK(WeaponDefinition::FromJsonString(text, d, err));
    for (const char* id : {"tac_reload", "empty_reload"}) {
        const WeaponAction* a = d.FindAction(id);
        CHECK(a != nullptr);
        if (!a) continue;
        int rounds = 0;
        for (const WeaponEvent& e : a->Events) rounds += e.Name == "round_in";
        CHECK(rounds == 6 && !a->FindEvent("ammo_refill"));
    }
    WeaponDefinition back;
    CHECK(WeaponDefinition::FromJsonString(d.ToJsonString(), back, err));
    CHECK(back.FindAction("tac_reload") && back.FindAction("tac_reload")->Events.size() == d.FindAction("tac_reload")->Events.size());
    const auto loads = [&](auto edit) {
        nlohmann::json j = nlohmann::json::parse(text);
        edit(j["actions"]["tac_reload"]["events"]);
        WeaponDefinition x;
        std::string e;
        return WeaponDefinition::FromJsonString(j.dump(), x, e);
    };
    CHECK(!loads([](nlohmann::json& ev) { ev["round_in"].erase(ev["round_in"].size() - 1); }));
    CHECK(!loads([](nlohmann::json& ev) { ev["round_in"][0] = 0.5; }));
    CHECK(!loads([](nlohmann::json& ev) { ev["round_in"][5] = 9.5; }));
    CHECK(!loads([](nlohmann::json& ev) { ev["round_in"][2] = "x"; }));
    CHECK(!loads([](nlohmann::json& ev) { ev["round_in"] = nlohmann::json::array(); }));
    CHECK(loads([](nlohmann::json& ev) { ev.erase("round_in"); ev["ammo_refill"] = 9.2; })); // all at once still loads
}

// Every gun has the mag check and the melee, all but the Makarov a regrip (Omar's file has none); each plays its whole
// first-person clip; the third-person body plays them where its set has them (the 870's and the .38's).
void TestExtraActionsData() {
    const float frame = 1.0f / 60.0f + 1e-3f;
    for (const char* file : {kAkFile, "weapons/makarov.weapon.json", k870File, "weapons/revolver38.weapon.json"}) {
        if (!std::filesystem::exists(std::filesystem::u8path(ProjectPaths::Resolve(file)))) {
            UnitTestSupport::Skip(std::string(file) + " is not in this project (packaged build)");
            continue;
        }
        WeaponDefinition d;
        std::string err;
        CHECK(WeaponDefinition::LoadFile(ProjectPaths::Resolve(file), d, err));
        const WeaponAction* check = d.FindAction("mag_check");
        const WeaponAction* melee = d.FindAction("melee");
        const WeaponAction* regrip = d.FindAction("regrip");
        CHECK(check && melee);
        if (!check || !melee) continue;
        CHECK((regrip == nullptr) == (d.Id == "makarov"));
        CHECK(!check->Fidget && !melee->Fidget && (!regrip || regrip->Fidget));
        CHECK(!check->Aimable && !melee->Aimable && (!regrip || !regrip->Aimable));
        CHECK(!check->FirstPerson.Weapon.empty()); // the gun's own clip: the magazine (the cylinder, the tube) shown
        // The inspect and the mag check are first person only (no third-person clip); the melee and the regrip play on
        // the body where its set has them (all but the Makarov's).
        const WeaponAction* inspect = d.FindAction("inspect");
        CHECK(inspect && inspect->FirstPersonOnly && inspect->ThirdPerson.Body.empty());
        CHECK(check->FirstPersonOnly && check->ThirdPerson.Body.empty());
        CHECK(!melee->FirstPersonOnly && (!regrip || !regrip->FirstPersonOnly));
        // A pistol aims with its arms out: the gun goes forward with the sights up (third person 12 cm in its sights'
        // frame, first person 10 cm along the view; the arms' reach measured, harness reach_l / reach_r). The long
        // guns' first-person sights stay where their clips put them.
        if (d.Class == WeaponClass::Pistol) {
            CHECK(Near(d.ThirdPersonAimOffset.z, -0.12f) && Near(d.ThirdPersonAimOffset.x, 0.0f) && Near(d.ThirdPersonAimOffset.y, 0.0f));
            CHECK(Near(d.FirstPerson.AimViewOffset.z, -0.10f));
        } else {
            CHECK(d.FirstPerson.AimViewOffset == glm::vec3(0.0f));
        }
        const bool tpSet = d.Id != "makarov";
        for (const WeaponAction* a : {check, melee, regrip}) {
            if (!a) continue;
            if (a != check) CHECK(a->ThirdPerson.Body.empty() != tpSet);
            CHECK(Near(a->Duration, a->FirstPerson.Timing.Length));
            std::error_code ec;
            if (!std::filesystem::is_regular_file(ProjectPaths::Resolve(a->FirstPerson.Arms), ec)) continue;
            auto arms = WeaponClip::Load(ProjectPaths::Resolve(a->FirstPerson.Arms), err);
            CHECK(arms != nullptr);
            if (arms) std::cout << "[UnitTest]   " << d.Id << " " << a->Id << ": " << arms->Length() << " s\n";
            if (arms) CHECK(std::abs(arms->Length() - a->Duration) <= frame);
            if (a->FirstPerson.Weapon.empty() || !std::filesystem::is_regular_file(ProjectPaths::Resolve(a->FirstPerson.Weapon), ec))
                continue;
            auto gun = WeaponClip::Load(ProjectPaths::Resolve(a->FirstPerson.Weapon), err);
            CHECK(gun && std::abs(gun->Length() - a->Duration) <= frame);
        }
        // Written and read back, the fidget mark stays.
        WeaponDefinition back;
        CHECK(WeaponDefinition::FromJsonString(d.ToJsonString(), back, err));
        CHECK(back.ToJsonString() == d.ToJsonString());
        CHECK(!regrip || back.FindAction("regrip")->Fidget);
        // The 870's melee clip lets go of the grip (its hand drifts 76 mm off): it keeps the idle's grip instead.
        CHECK(melee->KeepGrip == (d.Id == "remington870") && back.FindAction("melee")->KeepGrip == melee->KeepGrip);
        CHECK(!check->KeepGrip && (!regrip || !regrip->KeepGrip));
    }
}

// R: a tap reloads as it's let go, a hold checks the magazine (and then reloads nothing); Q swings the melee, which plays
// out and doesn't restart; a gun with no mag check reloads as R goes down.
void TestMagCheckAndMelee() {
    if (AkAbsent()) return;
    WeaponDefinition d;
    if (!LoadAk(d)) {
        CHECK(false);
        return;
    }
    const float step = 1.0f / 64.0f;
    WeaponController c;
    c.Reset(d, false);
    c.SetAmmo({20, true});
    WeaponInput press, hold, up;
    press.ReloadPressed = press.ReloadHeld = true;
    hold.ReloadHeld = true;
    // A tap: down for 0.2 s, then let go. Nothing while it's down; the tac reload as it comes up.
    c.Update(step, press);
    for (float t = step; t < 0.2f; t += step) c.Update(step, hold);
    CHECK(!c.Timeline().Playing());
    c.Update(step, up);
    CHECK(c.Timeline().Is("tac_reload"));
    for (int i = 0; i < 400 && c.Timeline().Playing(); ++i) c.Update(step, {});
    CHECK(c.Ammo().Magazine == 30);
    // A hold: the mag check at 0.35 s; letting go after reloads nothing (the magazine is spent on the check).
    c.SetAmmo({20, true});
    c.Update(step, press);
    float held = step;
    while (!c.Timeline().Playing() && held < 1.0f) {
        c.Update(step, hold);
        held += step;
    }
    CHECK(c.Timeline().Is("mag_check"));
    CHECK(std::abs(held - WeaponController::kReloadHoldSeconds) <= step + 1e-4f);
    for (int i = 0; i < 20; ++i) c.Update(step, hold);
    c.Update(step, up);
    CHECK(c.Timeline().Is("mag_check"));
    CHECK(!c.AimAllowed()); // the sights stay down through it
    for (int i = 0; i < 1000 && c.Timeline().Playing(); ++i) c.Update(step, {});
    CHECK(!c.Timeline().Playing() && c.Ammo().Magazine == 20); // a look, not a reload
    // One step's press and release (a script, the harness): a tap.
    WeaponInput tap;
    tap.ReloadPressed = true;
    c.Update(step, tap);
    CHECK(c.Timeline().Is("tac_reload"));
    for (int i = 0; i < 400 && c.Timeline().Playing(); ++i) c.Update(step, {});
    // The melee: Q starts it; Q again mid-swing doesn't restart it; R doesn't cut it; it plays to its end.
    WeaponInput q;
    q.MeleePressed = true;
    c.Update(0.0f, q);
    CHECK(c.Timeline().Is("melee"));
    c.Update(0.25f, {});
    c.Update(0.0f, q);
    CHECK(c.Timeline().Is("melee") && Near(c.Timeline().Time(), 0.25f));
    c.SetAmmo({10, true});
    c.Update(0.0f, tap);
    CHECK(c.Timeline().Is("melee"));
    float swing = 0.25f;
    while (c.Timeline().Playing() && swing < 5.0f) {
        c.Update(step, {});
        swing += step;
    }
    CHECK(std::abs(swing - d.FindAction("melee")->Duration) <= step + 1e-4f);
    // The trigger cuts a melee short? No: only fire and a fidget give way.
    WeaponInput fire;
    fire.FirePressed = fire.FireHeld = true;
    c.Update(0.0f, q);
    c.Update(step, fire);
    CHECK(c.Timeline().Is("melee") && c.ShotsThisStep() == 0);
    // No mag check on the gun: R reloads as it goes down, held or not.
    WeaponDefinition bare = d;
    bare.Actions.erase(std::remove_if(bare.Actions.begin(), bare.Actions.end(),
                                      [](const WeaponAction& a) { return a.Id == "mag_check"; }),
                       bare.Actions.end());
    WeaponController b;
    b.Reset(bare, false);
    b.SetAmmo({5, true});
    b.Update(step, press);
    CHECK(b.Timeline().Is("tac_reload"));
    // Third person: the inspect and the mag check don't start (R reloads as it goes down, held or not); the melee does;
    // going to third person cuts an inspect short.
    WeaponController t;
    t.Reset(d, false);
    t.SetAmmo({20, true});
    WeaponInput tpInspect, tpPress, tpHold, tpQ;
    tpInspect.InspectPressed = true;
    tpPress.ReloadPressed = tpPress.ReloadHeld = true;
    tpHold.ReloadHeld = true;
    tpQ.MeleePressed = true;
    for (WeaponInput* in : {&tpInspect, &tpPress, &tpHold, &tpQ}) in->FirstPerson = false;
    t.Update(step, tpInspect);
    CHECK(!t.Timeline().Playing());
    CHECK(!t.TryStart("inspect") && !t.TryStart("mag_check"));
    t.Update(step, tpPress);
    CHECK(t.Timeline().Is("tac_reload"));
    for (int i = 0; i < 60; ++i) t.Update(step, tpHold);
    CHECK(t.Timeline().Is("tac_reload"));
    for (int i = 0; i < 400 && t.Timeline().Playing(); ++i) t.Update(step, {});
    t.Update(0.0f, tpQ);
    CHECK(t.Timeline().Is("melee"));
    for (int i = 0; i < 400 && t.Timeline().Playing(); ++i) t.Update(step, {});
    WeaponInput fpInspect;
    fpInspect.InspectPressed = true;
    t.Update(step, fpInspect);
    CHECK(t.Timeline().Is("inspect"));
    WeaponInput tp;
    tp.FirstPerson = false;
    t.Update(step, tp);
    CHECK(!t.Timeline().Playing());
}

// The idle regrip: after 10..20 s standing idle it plays by itself, once, and the clock starts again; moving, the sights
// or a pressed key keep it from starting; anything the player does cuts it short, and the trigger still fires.
void TestFidget() {
    if (AkAbsent()) return;
    WeaponDefinition d;
    if (!LoadAk(d)) {
        CHECK(false);
        return;
    }
    const float step = 1.0f / 64.0f;
    WeaponController c;
    c.Reset(d, false);
    auto idleUntilFidget = [&](const WeaponInput& in, float limit) {
        float t = 0.0f;
        while (!c.Timeline().Is("regrip") && t < limit) {
            c.Update(step, in);
            t += step;
        }
        return t;
    };
    const float first = idleUntilFidget({}, 30.0f);
    std::cout << "[UnitTest]   the first regrip after " << first << " s idle\n";
    CHECK(c.Timeline().Is("regrip"));
    CHECK(first >= WeaponController::kFidgetMinSeconds - step && first <= WeaponController::kFidgetMaxSeconds + step);
    // It plays out, and the next waits its own 10..20 s.
    for (int i = 0; i < 200 && c.Timeline().Playing(); ++i) c.Update(step, {});
    CHECK(!c.Timeline().Playing());
    const float second = idleUntilFidget({}, 30.0f);
    CHECK(second >= WeaponController::kFidgetMinSeconds - step && second <= WeaponController::kFidgetMaxSeconds + step);
    // Moving or aiming: none starts, however long.
    for (int i = 0; i < 200 && c.Timeline().Playing(); ++i) c.Update(step, {});
    WeaponInput moving, aiming;
    moving.Moving = true;
    aiming.AimHeld = true;
    CHECK(idleUntilFidget(moving, 25.0f) >= 25.0f && !c.Timeline().Playing());
    CHECK(idleUntilFidget(aiming, 25.0f) >= 25.0f && !c.Timeline().Playing());
    // Cut short: by the sights, by moving, by a key; and by the trigger, whose shot still goes that step.
    WeaponInput fire, r, q;
    fire.FirePressed = fire.FireHeld = true;
    r.ReloadPressed = true;
    q.MeleePressed = true;
    for (const WeaponInput* cut : {&aiming, &moving, &q, &fire}) {
        idleUntilFidget({}, 30.0f);
        CHECK(c.Timeline().Is("regrip"));
        c.Update(step, {});
        const int before = c.Ammo().Total();
        c.Update(step, *cut);
        CHECK(!c.Timeline().Is("regrip"));
        if (cut == &q) CHECK(c.Timeline().Is("melee"));
        if (cut == &fire) CHECK(c.ShotsThisStep() == 1 && c.Ammo().Total() == before - 1);
        for (int i = 0; i < 400 && c.Timeline().Playing(); ++i) c.Update(step, {});
    }
    c.SetAmmo({10, true});
    idleUntilFidget({}, 30.0f);
    c.Update(step, r);
    CHECK(c.Timeline().Is("tac_reload"));
    // The same run of delays every time (the harness replays to the frame).
    WeaponController x, y;
    x.Reset(d, false);
    y.Reset(d, false);
    std::vector<int> tx, ty;
    for (int i = 0; i < 64 * 60; ++i) {
        x.Update(step, {});
        y.Update(step, {});
        if (x.Timeline().Is("regrip") && x.Timeline().Time() <= step) tx.push_back(i);
        if (y.Timeline().Is("regrip") && y.Timeline().Time() <= step) ty.push_back(i);
    }
    CHECK(tx == ty && tx.size() >= 2);
}
// Switching guns: the one in hand goes away (cutting a reload where it is), then the other comes out; each keeps its
// rounds; asking again mid-switch changes where it goes.
void TestWeaponLoadout() {
    const float step = 1.0f / 64.0f;
    WeaponDefinition a = MakeShotgun(true, true), b = MakeShotgun(false, false);
    b.Id = "test_shotgun_b";
    WeaponController guns[2];
    guns[0].Reset(a, false);
    guns[1].Reset(b, false);
    guns[1].SetHolstered();
    WeaponLoadout l;
    l.Reset(2, 0);
    // Runs the switch the way Play does: Step, act on it, then the gun in hand's Update. The steps it took.
    auto run = [&](int maxSteps, const WeaponInput& in = {}) {
        int n = 0;
        for (; n < maxSteps; ++n) {
            switch (l.Step(guns[l.Active()])) {
                case WeaponLoadout::Do::Holster: CHECK(guns[l.Active()].HolsterForSwitch()); break;
                case WeaponLoadout::Do::Swap:
                    if (!guns[l.Active()].Holstered()) guns[l.Active()].SetHolstered();
                    CHECK(guns[l.Active()].TryStart("draw"));
                    break;
                case WeaponLoadout::Do::Nothing: break;
            }
            guns[l.Active()].Update(step, in);
            if (!l.Switching() && !guns[l.Active()].Timeline().Playing()) break;
        }
        return n;
    };
    CHECK(l.Active() == 0 && !l.Switching());
    l.Select(0); // the one in hand: nothing
    CHECK(!l.Switching());
    l.Select(5); // no such slot
    CHECK(!l.Switching());

    // Mid-reload switch: the reload stops where it is (one shell in), the other gun comes out drawn.
    guns[0].SetAmmo({1, true});
    WeaponInput r;
    r.ReloadPressed = true;
    guns[0].Update(0.0f, r);
    for (int i = 0; i < 60; ++i) guns[0].Update(step, {}); // past the start, into the first loop
    for (int i = 0; i < 40; ++i) guns[0].Update(step, {}); // past the first shell's round_in (0.5 s into the loop)
    const WeaponAmmo cut = guns[0].Ammo();
    CHECK(cut.Magazine == 2 && guns[0].Timeline().Is("reload_loop"));
    l.Select(1);
    CHECK(l.Switching() && l.Pending() == 1);
    run(400);
    CHECK(l.Active() == 1 && !l.Switching() && !guns[1].Holstered() && !guns[1].Timeline().Playing());
    CHECK(guns[0].Holstered() && guns[0].Ammo().Magazine == cut.Magazine && guns[0].Ammo().Chambered == cut.Chambered);
    CHECK(guns[1].Ammo().Total() == 5);

    // Changing your mind mid-switch: the gun being put away comes straight back out once it's away.
    l.Select(0);
    run(5);
    CHECK(guns[1].Timeline().Is("holster"));
    l.Select(1);
    CHECK(l.Pending() == 1);
    run(400);
    CHECK(l.Active() == 1 && !guns[1].Holstered());

    // Cycling wraps and follows a switch already going.
    l.Cycle(+1);
    CHECK(l.Pending() == 0);
    l.Cycle(+1);
    CHECK(l.Pending() == 1);
    l.Cycle(-1);
    CHECK(l.Pending() == 0);
    run(400);
    CHECK(l.Active() == 0 && !guns[0].Holstered() && guns[0].Ammo().Magazine == cut.Magazine);
    // A gun holstered by the player's own Holster key: the switch skips straight to the swap.
    WeaponInput h;
    h.HolsterPressed = true;
    guns[0].Update(0.0f, h);
    for (int i = 0; i < 100; ++i) guns[0].Update(step, {});
    CHECK(guns[0].Holstered());
    l.Select(1);
    CHECK(l.Step(guns[0]) == WeaponLoadout::Do::Swap && l.Active() == 1);
}
} // namespace

void RegisterWeaponsTests(UnitTestSupport::TestList& tests) {
    tests.push_back({"weapons: the AK file loads", TestAkFile});
    tests.push_back({"weapons: validation names what is wrong", TestValidation});
    tests.push_back({"weapons: time warp lands clip events on the timeline", TestTimeWarp});
    tests.push_back({"weapons: timeline fires events in order", TestTimeline});
    tests.push_back({"weapons: reloads refill at their events", TestReloadGameplay});
    tests.push_back({"weapons: fire cadence and modes", TestFireRate});
    tests.push_back({"weapons: cut-off actions leave the gun right", TestCutOffActions});
    tests.push_back({"weapons: clip event measures", TestClipEventMeasure});
    tests.push_back({"weapons: AK clip events match the data", TestAkClipEvents});
    tests.push_back({"weapons: first-person arms walk and sprint", TestFpMovementLayer});
    tests.push_back({"weapons: shotgun pump and per-round reload", TestShotgunGameplay});
    tests.push_back({"weapons: the 870 file, its clip events and its reload", TestR870});
    tests.push_back({"weapons: the controller under random abuse", TestControllerFuzz});
    tests.push_back({"weapons: switching guns", TestWeaponLoadout});
    tests.push_back({"weapons: the mag check, melee and regrip in every gun's file", TestExtraActionsData});
    tests.push_back({"weapons: a cylinder loaded a round at a time (an event listed with several times)", TestCylinderRoundByRound});
    tests.push_back({"weapons: a revolver's cylinder index (steady to the stop, past it, settled)", TestRevolverCylinderIndex});
    tests.push_back({"weapons: a double-action pull (the round on the let-off, a tap a whole pull, a click when empty)", TestDoubleActionPull});
    tests.push_back({"weapons: R held checks the magazine, Q swings the melee", TestMagCheckAndMelee});
    tests.push_back({"weapons: the idle regrip plays by itself and gives way", TestFidget});
}
