// The Remington 870 on the third-person body. Synthetic: the model-space override blend its upper body rides on.
// With the character, the library and the 870 on disk: the armed graph's shotgun states (the 870's hold and shouldered
// pose over the rifle legs, the per-round reload's parts, the pump added on top, its own recoil), and the weapon file's
// third-person data against the clips it was measured from (the gun on the right hand, the left hand riding the pump,
// the shell seated at round_in, the holster where the draw's grab takes the gun).

#include "UnitTestSupport.h"

#include "AnimBlend.h"
#include "AnimGraph.h"
#include "AnimPose.h"
#include "Core/Paths.h"
#include "LibraryClips.h"
#include "Model.h"
#include "../Game/Weapons/WeaponClip.h"
#include "../Game/Weapons/WeaponDefinition.h"
#include "../Game/Weapons/WeaponTimeWarp.h"
#include "RotationMath.h"

#include <glm/gtc/quaternion.hpp>

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <memory>

using namespace Anim;

namespace {

float AngleDeg(const glm::quat& a, const glm::quat& b) {
    return glm::degrees(2.0f * std::acos(std::clamp(std::fabs(glm::dot(glm::normalize(a), glm::normalize(b))), 0.0f, 1.0f)));
}

// A masked bone keeps the layer's model-space rotation whatever its unmasked parent does; translations blend as an
// override's; half weight lands half way (in model space).
void TestMeshSpaceOverride() {
    Skeleton skel;
    skel.Names = {"root", "pelvis", "spine", "arm"};
    skel.Parents = {-1, 0, 1, 2};
    skel.Bind.assign(4, LocalTRS{});
    for (int i = 1; i < 4; ++i) skel.Bind[(size_t)i].T = glm::vec3(0.0f, 0.2f, 0.0f);
    const glm::vec3 up(0.0f, 1.0f, 0.0f);
    Pose base = skel.Bind, layer = skel.Bind;
    base[1].R = glm::angleAxis(glm::radians(35.0f), up);   // the legs' pelvis turned
    layer[1].R = glm::angleAxis(glm::radians(-10.0f), up); // the layer's own pelvis, another way
    layer[2].R = glm::angleAxis(glm::radians(20.0f), glm::vec3(1.0f, 0.0f, 0.0f));
    layer[3].R = glm::angleAxis(glm::radians(15.0f), glm::vec3(0.0f, 0.0f, 1.0f));
    layer[2].T = glm::vec3(0.0f, 0.25f, 0.0f);
    BoneMask mask;
    mask.Weight = {0.0f, 0.0f, 1.0f, 1.0f};
    std::vector<glm::quat> want, got, sa, sb;
    LocalToModelRotations(skel, layer, want);
    Pose out = base;
    BlendMaskedMeshSpace(skel, out, layer, &mask, 1.0f, sa, sb);
    LocalToModelRotations(skel, out, got);
    CHECK(AngleDeg(got[1], glm::angleAxis(glm::radians(35.0f), up)) < 1e-3f); // unmasked: the base's
    CHECK(AngleDeg(got[2], want[2]) < 1e-3f && AngleDeg(got[3], want[3]) < 1e-3f);
    CHECK(glm::length(out[2].T - layer[2].T) < 1e-6f);
    // The plain override would leave the spine turned by the base's pelvis (45 degrees off).
    Pose local = base;
    BlendMasked(local, layer, &mask, 1.0f);
    std::vector<glm::quat> localModel;
    LocalToModelRotations(skel, local, localModel);
    CHECK(AngleDeg(localModel[2], want[2]) > 40.0f);
    // Half weight: the model rotation half way between the base's and the layer's.
    std::vector<glm::quat> baseModel;
    LocalToModelRotations(skel, base, baseModel);
    out = base;
    BlendMaskedMeshSpace(skel, out, layer, &mask, 0.5f, sa, sb);
    LocalToModelRotations(skel, out, got);
    CHECK(AngleDeg(got[2], glm::slerp(baseModel[2], want[2], 0.5f)) < 1e-2f);
}

// ---- with the assets ----------------------------------------------------------------------------------------------------

// Set when the 870's weapon file is on disk but does not load: a failure, not a skip.
std::string g_LoadError;

struct ShotgunRig {
    std::shared_ptr<Model> Body, Gun;
    Skeleton Skel;
    LibraryClipProvider Lib;
    WeaponDefinition Def;
    AnimGraphDef Graph;
    bool Ok = false;
};

const ShotgunRig* Rig() {
    static ShotgunRig r;
    static bool tried = false;
    if (tried) return r.Ok ? &r : nullptr;
    tried = true;
    auto exists = [](const char* rel) { return std::filesystem::exists(std::filesystem::u8path(ProjectPaths::Resolve(rel))); };
    const char* body = "assets/Characters/Quantum/Models/European/Quantum_Body_Full.fbx";
    if (!exists(body) || !exists("animations/library.manifest.json") || !exists("assets/Animations/Library") ||
        !exists("weapons/remington870.weapon.json") || !exists("animations/graphs/quantum_armed.graph.json"))
        return nullptr;
    std::string err;
    r.Body = Model::ImportDeferred(ProjectPaths::Resolve(body), ModelImportSettings{});
    if (!r.Body || !WeaponDefinition::LoadFile(ProjectPaths::Resolve("weapons/remington870.weapon.json"), r.Def, err)) {
        g_LoadError = err;
        return nullptr;
    }
    if (!exists(r.Def.WeaponModel.c_str())) return nullptr;
    r.Gun = Model::ImportDeferred(ProjectPaths::Resolve(r.Def.WeaponModel), ModelImportSettings{});
    r.Skel = r.Body->MakeSkeleton();
    if (!r.Gun || !r.Lib.Load(ProjectPaths::Resolve("animations/library.manifest.json"),
                              ProjectPaths::Resolve("assets/Animations/Library"), r.Skel, &err)) {
        std::printf("[UnitTest]   870 gun / library: %s\n", err.c_str());
        return nullptr;
    }
    if (!r.Graph.LoadFile(ProjectPaths::Resolve("animations/graphs/quantum_armed.graph.json"), &err)) {
        std::printf("[UnitTest]   armed graph: %s\n", err.c_str());
        return nullptr;
    }
    r.Ok = r.Lib.FindClip("W870_StandShotgun_Idle_N_Loop") != nullptr;
    return r.Ok ? &r : nullptr;
}

bool RigAbsent(const ShotgunRig*& r) {
    r = Rig();
    if (r) return false;
    if (!g_LoadError.empty()) {
        std::printf("[UnitTest]   %s\n", g_LoadError.c_str());
        CHECK(g_LoadError.empty());
        return true;
    }
    UnitTestSupport::Skip("the Quantum character, its clip library or the 870 is not in this checkout");
    return true;
}

void TestShotgunGraphStates() {
    const ShotgunRig* r = nullptr;
    if (RigAbsent(r)) return;
    AnimGraphInstance g;
    std::vector<std::string> missing;
    CHECK(g.Bind(r->Graph, r->Skel, r->Lib, &missing));
    CHECK(missing.empty());
    for (const std::string& m : missing) std::printf("[UnitTest]   missing %s\n", m.c_str());
    Pose out;
    AnimParams p;
    p.Grounded = true;
    auto settle = [&](float seconds) {
        for (int i = 0; i < (int)(seconds * 60.0f); ++i) g.Update(1.0f / 60.0f, p, out);
    };
    auto layer = [&](const char* name) { return g.CurrentStateName(r->Graph.FindLayer(name)); };
    p.WeaponClass = AnimHash("shotgun");
    settle(1.5f);
    CHECK(layer("locomotion").rfind("RIdle", 0) == 0);
    CHECK(r->Graph.FindLayer("shotgun") < 0); // aimed as the rifle is: no layer of its own
    // At the hip, its own set's hold (the Rifle pack's put the long stock through the right forearm); sprinting, its
    // own carry; shouldered (or the upper body aiming), the Rifle pack's aim.
    CHECK(layer("holdOnHand") == "ShotgunHip");
    CHECK(layer("hold") == "None"); // the pistols' hold layer moves the gun bone; the 870's own leaves it alone
    {
        // Its layer's mask never covers the gun bone: the gun rides the right hand, and the set's own gun bone (a high
        // port) blended into its place through every fade.
        const int L = r->Graph.FindLayer("holdOnHand");
        const int gun = r->Skel.Find("ik_hand_gun");
        CHECK(L >= 0 && gun >= 0 && r->Graph.Layers[(size_t)L].Mask >= 0);
        if (L >= 0 && gun >= 0 && r->Graph.Layers[(size_t)L].Mask >= 0) {
            const BoneMask m = BuildMask(r->Skel, r->Graph.Masks[(size_t)r->Graph.Layers[(size_t)L].Mask]);
            CHECK(!m.Empty() && m.At(gun) == 0.0f && m.At(r->Skel.Find("hand_r")) == 1.0f);
        }
    }
    // The sprint carry follows the sprint key (moving), not the speed the body has reached: in through its own
    // IdleToSprint take, out through SprintToIdle when the key or the stick is let go.
    const int hl = r->Graph.FindLayer("holdOnHand");
    auto takeIs = [&](int l, const char* id) { return g.TransitionClip(l) && g.TransitionClip(l) == r->Lib.FindClip(id); };
    p.WishSpeed = 6.0f;
    p.WishGait = 3.0f;
    g.Update(1.0f / 60.0f, p, out);
    CHECK(layer("holdOnHand") == "ShotgunSprint" && takeIs(hl, "W870_StandShotgun_Static_N_IdleToSprint"));
    settle(0.5f);
    CHECK(layer("holdOnHand") == "ShotgunSprint" && !g.PlayingTransitionClip(hl));
    p.WishGait = 2.0f; // the key let go, still moving
    g.Update(1.0f / 60.0f, p, out);
    CHECK(layer("holdOnHand") == "ShotgunHip" && takeIs(hl, "W870_StandShotgun_Static_N_SprintToIdle"));
    settle(0.8f);
    p.WishGait = 3.0f;
    settle(0.5f);
    p.WishSpeed = 0.0f; // the stick let go, the key held
    g.Update(1.0f / 60.0f, p, out);
    CHECK(layer("holdOnHand") == "ShotgunHip" && takeIs(hl, "W870_StandShotgun_Static_N_SprintToIdle"));
    // Aimed in the middle of the start take: straight out to the Rifle pack's aim.
    settle(0.8f);
    p.WishSpeed = 6.0f;
    g.Update(1.0f / 60.0f, p, out);
    settle(0.05f);
    CHECK(g.PlayingTransitionClip(hl));
    p.Stance = AnimStance::Aim;
    g.Update(1.0f / 60.0f, p, out);
    CHECK(layer("holdOnHand") == "None");
    p.Stance = AnimStance::Relaxed;
    p.WishSpeed = p.WishGait = 0.0f;
    settle(0.8f);
    CHECK(layer("holdOnHand") == "ShotgunHip");
    p.UpperAim = true;
    settle(0.3f);
    CHECK(layer("holdOnHand") == "None");
    p.UpperAim = false;
    settle(0.3f);
    CHECK(layer("holdOnHand") == "ShotgunHip");
    p.Stance = AnimStance::Aim;
    settle(1.0f);
    CHECK(layer("holdOnHand") == "None");
    CHECK(layer("locomotion").rfind("AIdle", 0) == 0);
    CHECK(layer("aim") == "Stand");
    p.Fire = AnimFire::Single;
    settle(0.2f);
    CHECK(layer("recoil") == "Shotgun");
    // Crouched, the crouched take's kick (braced on the knee).
    p.Posture = AnimPosture::Crouch;
    settle(0.1f);
    CHECK(layer("recoil") == "CrouchShotgun");
    p.Posture = AnimPosture::Stand;
    settle(0.1f);
    p.Fire = AnimFire::None;
    p.Action = AnimAction::Pump;
    settle(0.2f);
    CHECK(layer("cycle") == "Pump" && layer("action") == "None");
    const struct { AnimAction a; const char* state; } parts[] = {
        {AnimAction::ReloadStart, "ShotgunReloadStart"}, {AnimAction::ReloadStartEmpty, "ShotgunReloadStartEmpty"},
        {AnimAction::ReloadLoop, "ShotgunReloadLoop"},   {AnimAction::ReloadLoopEnd, "ShotgunReloadLoopEnd"},
        {AnimAction::ReloadEnd, "ShotgunReloadEnd"},
        {AnimAction::Draw, "Draw"},                      {AnimAction::Holster, "Holster"}, // the rifle's equip takes, as the AK
        {AnimAction::Melee, "ShotgunMelee"},
        {AnimAction::Regrip, "ShotgunRegrip"}};
    for (const auto& part : parts) {
        p.Action = part.a;
        settle(0.2f);
        CHECK(layer("action") == part.state);
        CHECK(layer("cycle") == "None");
        CHECK(layer("aim") == "None"); // the reload's own pose, not bent by the aim offset
    }
    // The rifle's reload is the rifle's: a shotgun asking for it gets nothing.
    p.Action = AnimAction::Reload;
    settle(0.4f);
    CHECK(layer("action") != "Reload" && layer("action") != "CrouchReload");
    // Back to the rifle: the rifle's recoil comes back.
    p.Action = AnimAction::None;
    p.WeaponClass = AnimHash("rifle");
    p.Fire = AnimFire::Single;
    settle(0.5f);
    CHECK(layer("recoil") == "Single");
    CHECK(AnimActionForWeaponAction("reload_loop_end") == AnimAction::ReloadLoopEnd);
    CHECK(AnimActionForWeaponAction("tac_reload") == AnimAction::Reload);
    CHECK(std::string(AnimActionName(AnimAction::ReloadStartEmpty)) == "reload_start_empty");
    for (const char* id : {"mag_check", "melee", "regrip"})
        CHECK(std::string(AnimActionName(AnimActionForWeaponAction(id))) == id);
    // The inspect and the mag check are first person only: no state for them, the body keeps holding the gun.
    for (AnimAction a : {AnimAction::Inspect, AnimAction::MagCheck}) {
        p.Action = AnimAction::None;
        settle(0.4f);
        p.Action = a;
        settle(0.2f);
        CHECK(layer("action") == "None");
    }
    // A pistol: the .38's set has the melee and the regrip; the Makarov's has neither, so its body keeps holding the
    // gun (no action state) while its first-person view plays them.
    p.Fire = AnimFire::None;
    p.WeaponClass = AnimHash("pistol");
    const struct { AnimAction a; const char* state; } pistol[] = {
        {AnimAction::Melee, "PistolMelee"}, {AnimAction::Regrip, "PistolRegrip"}};
    for (const auto& part : pistol) {
        p.Weapon = AnimHash("revolver38");
        p.Action = AnimAction::None;
        settle(0.4f);
        p.Action = part.a;
        settle(0.2f);
        CHECK(layer("action") == part.state);
        p.Weapon = AnimHash("makarov");
        p.Action = AnimAction::None;
        settle(0.4f);
        p.Action = part.a;
        settle(0.2f);
        CHECK(layer("action") == "None");
    }
    // Each pistol kicks with its own set's Fire clip, not the rifle's.
    p.Action = AnimAction::None;
    for (const auto& [weapon, state] : {std::pair{"revolver38", "PistolFire"}, std::pair{"makarov", "PMFire"}}) {
        p.Weapon = AnimHash(weapon);
        p.Fire = AnimFire::None;
        settle(0.4f);
        p.Fire = AnimFire::Single;
        settle(0.1f);
        CHECK(layer("recoil") == state);
    }
    p.Fire = AnimFire::None;
}

// The weapon file's third-person numbers, against the clips: the gun rides the right hand as the 870's clips carry it;
// the left hand rides the pump through the pump clip; the shell sits in the hand at round_in; the holster is the gun
// where the draw's grab takes it, off the back.
void TestShotgunThirdPersonData() {
    const ShotgunRig* r = nullptr;
    if (RigAbsent(r)) return;
    const WeaponDefinition& d = r->Def;
    // Held as the rifle is (on ik_hand_gun); its own clips (onHand) carry it on the right hand, as actionAttach has it.
    const int handR = r->Skel.Find(d.ThirdPersonActionAttach.Bone), ikg = r->Skel.Find("ik_hand_gun"), handL = r->Skel.Find("hand_l");
    CHECK(d.ThirdPersonAttach.Bone == "ik_hand_gun" && d.ThirdPersonActionAttach.Bone == "hand_r" && handR >= 0 && ikg >= 0 && handL >= 0);
    const glm::mat4 attach = d.ThirdPersonActionAttach.Offset.Matrix();
    for (const char* id : {"reload_start", "reload_start_empty", "reload_loop", "reload_loop_end", "reload_end", "melee",
                           "regrip"}) {
        const WeaponAction* a = d.FindAction(id);
        CHECK(a != nullptr && a->ThirdPerson.OnHand);
    }
    Pose pose;
    std::vector<glm::mat4> g;
    float worstMm = 0.0f, worstDeg = 0.0f;
    for (const char* id : {"W870_StandShotgun_Static_N_Pump", "W870_StandShotgun_Static_N_ReloadLoop",
                           "W870_StandShotgun_Static_N_ReloadStartEmpty", "W870_StandShotgun_Static_N_Inspect"}) {
        const ClipSource* c = r->Lib.FindClip(id);
        CHECK(c != nullptr);
        if (!c) continue;
        for (float t = 0.0f; t <= c->Meta().Length; t += 0.1f) {
            c->Sample(t, pose);
            LocalToModel(r->Skel, pose, g);
            const glm::mat4 onHand = g[(size_t)handR] * attach;
            worstMm = std::max(worstMm, glm::length(glm::vec3(onHand[3]) - glm::vec3(g[(size_t)ikg][3])) * 1000.0f);
            worstDeg = std::max(worstDeg, AngleDeg(glm::quat_cast(glm::mat3(onHand)), glm::quat_cast(glm::mat3(g[(size_t)ikg]))));
        }
    }
    std::printf("[UnitTest]   870 on the right hand vs the clips' gun: %.2f mm, %.2f deg worst\n", worstMm, worstDeg);
    CHECK(worstMm < 2.0f && worstDeg < 0.5f);

    // The pump: the rig's pump clip and the body's, both on the action timeline; the left grip (on the Pump node) where
    // the hand is all the way through the stroke.
    std::vector<LocalTRS> bind, rig;
    r->Gun->BindLocalPose(bind);
    const int rootN = r->Gun->NodeIndex(d.FirstPerson.WeaponRoot), gripN = r->Gun->NodeIndex(d.LeftHandGrip.Bone);
    CHECK(d.LeftHandGrip.Bone == "Pump" && rootN >= 0 && gripN >= 0);
    const WeaponAction* pump = d.FindAction("pump");
    CHECK(pump != nullptr);
    std::string err;
    auto pumpRig = pump ? WeaponClip::Load(ProjectPaths::Resolve(pump->FirstPerson.Weapon), err) : nullptr;
    WeaponClipBinding pb;
    CHECK(pumpRig && pb.Bind(pumpRig, *r->Gun));
    const ClipSource* pumpBody = r->Lib.FindClip(pump ? pump->ThirdPerson.Body : std::string());
    CHECK(pumpBody != nullptr);
    if (pump && pumpRig && pumpBody) {
        WeaponTimeWarp rigWarp, bodyWarp;
        CHECK(WeaponTimeWarp::Build(pump->Duration, pump->Events, pumpRig->Length(), pump->FirstPerson.Timing.Events, rigWarp));
        CHECK(WeaponTimeWarp::Build(pump->Duration, pump->Events, pumpBody->Meta().Length, pump->ThirdPerson.TimingFor(false).Events, bodyWarp));
        float worst = 0.0f, travel = 0.0f;
        glm::vec3 first(0.0f);
        for (float t = 0.0f; t <= pump->Duration + 1e-4f; t += 1.0f / 60.0f) {
            rig = bind;
            pb.Apply(rigWarp.ClipTime(t), rig);
            r->Gun->SetLocalPose(rig);
            glm::mat4 root(1.0f), grip(1.0f);
            r->Gun->NodeModelTransform(rootN, root);
            r->Gun->NodeModelTransform(gripN, grip);
            const glm::vec3 want(glm::inverse(root) * grip * d.LeftHandGrip.Offset.Matrix()[3]);
            pumpBody->Sample(bodyWarp.ClipTime(t), pose);
            LocalToModel(r->Skel, pose, g);
            const glm::vec3 hand(glm::inverse(g[(size_t)handR] * attach) * g[(size_t)handL][3]);
            worst = std::max(worst, glm::length(hand - want));
            if (t == 0.0f) first = want;
            travel = std::max(travel, glm::length(want - first));
        }
        r->Gun->SetLocalPose(bind);
        std::printf("[UnitTest]   870 pump: grip travels %.1f mm, the hand off it by %.1f mm at worst\n", travel * 1000.0f, worst * 1000.0f);
        CHECK(travel > 0.06f && travel < 0.09f); // the stroke (7.5 cm)
        CHECK(worst < 0.01f);
    }

    // The shell in the left hand: each per-round part's shellInHand is the first-person arms' hold on the rig's shell at
    // round_in (the shell in hand_l's frame), so the third-person hand carries it the way first person shows it.
    const int shellN = r->Gun->NodeIndex(d.ShellBone);
    CHECK(shellN >= 0);
    auto arms = Model::ImportDeferred(ProjectPaths::Resolve(d.ArmsModel), ModelImportSettings{});
    CHECK(arms != nullptr);
    for (const char* id : {"reload_loop", "reload_loop_end", "reload_start_empty"}) {
        const WeaponAction* a = d.FindAction(id);
        CHECK(a != nullptr && a->FirstPerson.HasShellInHand);
        if (!a || !a->FirstPerson.HasShellInHand || shellN < 0 || !arms) continue;
        auto clip = WeaponClip::Load(ProjectPaths::Resolve(a->FirstPerson.Weapon), err);
        auto armsClip = WeaponClip::Load(ProjectPaths::Resolve(a->FirstPerson.Arms), err);
        WeaponClipBinding b, ab;
        CHECK(clip && b.Bind(clip, *r->Gun) && armsClip && ab.Bind(armsClip, *arms));
        float rigAt = -1.0f;
        for (const WeaponEvent& e : a->FirstPerson.Timing.Events)
            if (e.Name == "round_in") rigAt = e.Time;
        CHECK(rigAt >= 0.0f);
        if (!clip || !armsClip || rigAt < 0.0f) continue;
        rig = bind;
        b.Apply(rigAt, rig);
        r->Gun->SetLocalPose(rig);
        glm::mat4 root(1.0f), shell(1.0f);
        r->Gun->NodeModelTransform(rootN, root);
        r->Gun->NodeModelTransform(shellN, shell);
        std::vector<LocalTRS> ap;
        arms->BindLocalPose(ap);
        ab.Apply(rigAt, ap);
        arms->SetLocalPose(ap);
        glm::mat4 sock(1.0f), hl(1.0f);
        arms->NodeModelTransform(arms->NodeIndex(d.FirstPerson.Socket), sock);
        arms->NodeModelTransform(arms->NodeIndex("hand_l"), hl);
        const glm::mat4 measured = glm::inverse(hl) * sock * d.FirstPerson.Mount.Matrix() * glm::inverse(root) * shell;
        const glm::mat4 data = a->FirstPerson.ShellInHand.Matrix();
        const float mm = glm::length(glm::vec3(measured[3]) - glm::vec3(data[3])) * 1000.0f;
        const float deg = AngleDeg(glm::quat_cast(glm::mat3(measured)), glm::quat_cast(glm::mat3(data)));
        std::printf("[UnitTest]   870 %s: shellInHand vs the first-person hold %.2f mm, %.2f deg\n", id, mm, deg);
        CHECK(mm < 1.0f && deg < 0.5f);
    }
    r->Gun->SetLocalPose(bind);

    // The holster: the gun where the standing draw's grab has it, 4 cm further off the back (spine_03's +Y). Slung
    // (thirdPerson.holster.sling), the holster's position / rotation are not used: the third-person gun places it from
    // the sling (ThirdPersonWeapon::SlingOffset, from the spawned gun's sights and grip), which needs the gun spawned (a
    // GPU model: not here, it crashed the run). So slung, there is nothing of the data's to compare.
    const glm::mat4 holster = d.Holster.Offset.Matrix();
    if (d.HolsterSling) std::printf("[UnitTest]   870 holster: slung (SlingOffset at spawn), holster.position / rotation unused: not compared\n");
    const WeaponAction* draw = d.FindAction("draw");
    CHECK(draw != nullptr);
    const int spine = r->Skel.Find(d.Holster.Bone);
    if (draw && spine >= 0 && !d.HolsterSling) {
        float grab = -1.0f;
        for (const WeaponEvent& e : draw->ThirdPerson.TimingFor(false).Events)
            if (e.Name == "grab") grab = e.Time;
        const ClipSource* c = r->Lib.FindClip(draw->ThirdPerson.Body);
        CHECK(c && grab > 0.0f);
        if (c && grab > 0.0f) {
            c->Sample(grab, pose);
            LocalToModel(r->Skel, pose, g);
            const glm::mat4 atGrab = glm::inverse(g[(size_t)spine]) * g[(size_t)ikg] * d.ThirdPersonAttach.Offset.Matrix();
            const glm::vec3 off = glm::vec3(holster[3]) - glm::vec3(atGrab[3]);
            std::printf("[UnitTest]   870 holster vs the grab: (%.3f %.3f %.3f) m, %.2f deg\n", off.x, off.y, off.z,
                        AngleDeg(glm::quat_cast(glm::mat3(holster)), glm::quat_cast(glm::mat3(atGrab))));
            CHECK(std::fabs(off.y - 0.04f) < 0.003f && std::fabs(off.x) < 0.003f && std::fabs(off.z) < 0.003f);
            CHECK(AngleDeg(glm::quat_cast(glm::mat3(holster)), glm::quat_cast(glm::mat3(atGrab))) < 0.5f);
        }
    }
}

} // namespace

// The graph's pose through the 870's actions, frame by frame: the right hand (the gun rides it) never jumps. A jump is a
// one-frame step over 2 cm and 4x the steps either side (the soak's rule).
void TestShotgunGraphContinuity() {
    const ShotgunRig* r = nullptr;
    if (RigAbsent(r)) return;
    AnimGraphInstance g;
    CHECK(g.Bind(r->Graph, r->Skel, r->Lib, nullptr));
    const int handR = r->Skel.Find("hand_r");
    Pose out;
    std::vector<glm::mat4> m;
    AnimParams p;
    p.Grounded = true;
    p.WeaponClass = AnimHash("shotgun");
    std::vector<glm::vec3> path;
    std::vector<std::string> what;
    auto step = [&](float dt, const char* label) {
        g.Update(dt, p, out);
        LocalToModel(r->Skel, out, m);
        path.push_back(glm::vec3(m[(size_t)handR][3]));
        char w[160];
        std::snprintf(w, sizeof(w), "%s action %s t=%.3f fire t=%.3f", label, AnimActionName(p.Action), p.ActionTime, p.FireTime);
        what.push_back(w);
    };
    auto run = [&](AnimAction a, float seconds, const char* label) {
        p.Action = a;
        p.ActionTime = 0.0f;
        for (int i = 0; i < (int)(seconds * 60.0f); ++i) {
            step(1.0f / 60.0f, label);
            p.ActionTime += 1.0f / 60.0f;
            if (p.Fire != AnimFire::None) p.FireTime += 1.0f / 60.0f;
        }
    };
    auto idle = [&](float seconds, const char* label) { run(AnimAction::None, seconds, label); };
    idle(1.0f, "hold");
    for (AnimStance stance : {AnimStance::Relaxed, AnimStance::Aim}) {
        p.Stance = stance;
        idle(0.5f, "stance");
        p.Fire = AnimFire::Single;
        p.FireTime = 0.0f;
        idle(0.05f, "fire");
        run(AnimAction::Pump, 0.317f, "pump");
        p.Fire = AnimFire::None;
        idle(0.6f, "after pump");
    }
    // Hip fire as the game plays it: the shot puts him in the aim stance (the ready hold) for 1 s, the fire clip runs
    // under the pump, and at 1 s the recoil and the stance end on the same frame.
    for (int variant = 0; variant < 4; ++variant) {
        p.Stance = AnimStance::Relaxed;
        p.Fire = AnimFire::None;
        idle(0.6f, "relaxed");
        p.Stance = AnimStance::Aim;
        p.Fire = AnimFire::Single;
        p.FireTime = 0.0f;
        run(AnimAction::None, 0.7f, "hip shot");
        run(AnimAction::Pump, 0.3f, "hip pump");
        if (variant & 1) p.Fire = AnimFire::None;
        if (variant & 2) p.Stance = AnimStance::Relaxed;
        run(AnimAction::None, 0.6f, variant == 0 ? "hip end: neither" : variant == 1 ? "hip end: recoil" : variant == 2 ? "hip end: stance" : "hip end: both");
        p.Fire = AnimFire::None;
    }
    p.Stance = AnimStance::Relaxed;
    run(AnimAction::ReloadStart, 0.5f, "reload start");
    run(AnimAction::ReloadLoop, 1.167f, "reload loop");
    run(AnimAction::ReloadEnd, 0.8f, "reload end");
    idle(0.6f, "after reload");
    run(AnimAction::Holster, 0.6f, "holster");
    p.WeaponClass = 0;
    idle(0.5f, "holstered");
    p.WeaponClass = AnimHash("shotgun");
    run(AnimAction::Draw, 1.0f, "draw");
    idle(0.6f, "after draw");
    int jumps = 0;
    float worst = 0.0f;
    for (size_t i = 2; i + 1 < path.size(); ++i) {
        const float before = glm::length(path[i - 1] - path[i - 2]), d = glm::length(path[i] - path[i - 1]),
                    after = glm::length(path[i + 1] - path[i]);
        worst = std::max(worst, d);
        if (d > 0.02f && d > 4.0f * std::max(before, after)) {
            ++jumps;
            std::printf("[UnitTest]   hand_r jumps %.1f cm (before %.1f, after %.1f) at %s\n", d * 100.0f, before * 100.0f,
                        after * 100.0f, what[i].c_str());
        }
    }
    std::printf("[UnitTest]   870 graph: %zu frames, worst hand step %.1f cm, %d jump(s)\n", path.size(), worst * 100.0f, jumps);
    CHECK(jumps == 0);
}

// The weapon sets' own takes, as baked (the bake config's repairs): no hand teleports in a frame. The Makarov's reload
// jumped its left hand 12-14 cm four times; the melees snapped out of a stray first pose (up to 58 cm a frame).
void TestWeaponClipsNoTeleports() {
    const ShotgunRig* r = nullptr;
    if (RigAbsent(r)) return;
    const int bones[] = {r->Skel.Find("hand_l"), r->Skel.Find("hand_r"), r->Skel.Find("ik_hand_gun")};
    const char* names[] = {"hand_l", "hand_r", "ik_hand_gun"};
    Pose pose;
    std::vector<glm::mat4> g;
    for (const char* id : {"PM_StandPistol_Static_N_Reload", "AK_StandRifle_Static_N_Melee", "W870_StandShotgun_Static_N_Melee",
                           "R38_StandRevolver_Static_N_Melee"}) {
        const ClipSource* c = r->Lib.FindClip(id);
        CHECK(c != nullptr);
        if (!c) continue;
        // Each bone's step per 30 Hz frame. A teleport is a step over 5 cm and 2.5x both steps beside it (a strike is
        // fast too, but it builds up and slows down).
        std::vector<glm::vec3> at[3];
        const int frames = (int)std::lround(c->Meta().Length * 30.0f);
        for (int f = 0; f <= frames; ++f) {
            c->Sample((float)f / 30.0f, pose);
            LocalToModel(r->Skel, pose, g);
            for (int b = 0; b < 3; ++b) at[b].push_back(glm::vec3(g[(size_t)bones[b]][3]));
        }
        int jumps = 0;
        for (int b = 0; b < 3; ++b)
            for (size_t f = 1; f < at[b].size(); ++f) {
                const float d = glm::length(at[b][f] - at[b][f - 1]);
                const float before = f >= 2 ? glm::length(at[b][f - 1] - at[b][f - 2]) : 0.0f;
                const float after = f + 1 < at[b].size() ? glm::length(at[b][f + 1] - at[b][f]) : 0.0f;
                if (d > 0.05f && d > 2.5f * std::max(before, after)) {
                    ++jumps;
                    std::printf("[UnitTest]   %s: %s jumps %.1f cm at frame %zu (beside it %.1f / %.1f)\n", id, names[b],
                                d * 100.0f, f, before * 100.0f, after * 100.0f);
                }
            }
        CHECK(jumps == 0);
    }
}

void RegisterShotgunTests(UnitTestSupport::TestList& tests) {
    tests.emplace_back("Weapon sets: baked takes have no hand teleports (Makarov reload, melees)", TestWeaponClipsNoTeleports);
    tests.emplace_back("Shotgun: 870 graph pose has no one-frame jumps through fire, pump, reload, holster, draw", TestShotgunGraphContinuity);
    tests.emplace_back("Shotgun: model-space override keeps the layer's orientation over a turned parent", TestMeshSpaceOverride);
    tests.emplace_back("Shotgun: armed graph's 870 hold, aim, per-round reload parts, pump and recoil states", TestShotgunGraphStates);
    tests.emplace_back("Shotgun: 870 third-person data = the clips (right-hand carry, pump grip, shell, holster)", TestShotgunThirdPersonData);
}
