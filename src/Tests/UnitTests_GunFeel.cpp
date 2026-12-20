// Gun feel: the recoil solver (the pre-purge port of the Unity RecoilAnimation, restored for the new weapons) and the
// shipped weapons' recoil files; the weapon plays its file's recoil.

#include "UnitTestSupport.h"

#include "Core/Paths.h"
#include "../Game/Weapons/FirstPersonWeapon.h"
#include "../Game/Weapons/MuzzleFx.h"
#include "../Game/Weapons/Tracers.h"
#include "Renderer/FxSpriteRenderer.h"
#include "SceneRender/Renderer.h"
#include "../Game/Weapons/ShotImpacts.h"
#include "../Game/Weapons/ShellCasings.h"
#include "Renderer/Resources/AssetLibrary.h"
#include "../Renderer/Model.h"
#include "Components.h"
#include "World.h"
#include "../Game/Weapons/WeaponCameraShake.h"
#include "FxSpriteRenderer.h"
#include "../Game/Weapons/WeaponRecoil.h"
#include "../Game/Weapons/WeaponTimeWarp.h"
#include "../Game/ViewMotion.h"
#include "Camera.h"

#include <glm/gtx/euler_angles.hpp>

#include <algorithm>
#include <cmath>

#include "Flashlight.h"
#include <filesystem>
#include <fstream>
#include <random>

namespace {
bool Near(float a,float b,float epsilon=1e-5f) { return std::abs(a-b)<epsilon; }
RecoilAnimData Fixture() {
    RecoilAnimData d; d.PlayRate=1; d.Pitch={-10,-10}; d.Yaw={2,2,2,2}; d.Roll={3,3,3,3};
    d.KickRight={0.02f,0.02f}; d.KickUp={0.03f,0.03f}; d.Kickback={-0.1f,-0.1f};
    Curve triangle; triangle.Keys={{0,0,0,10},{0.1f,1,10,-5},{0.3f,0,-5,0}};
    d.SemiRotCurve=d.SemiLocCurve=d.AutoRotCurve=d.AutoLocCurve={triangle,triangle,triangle};
    d.AimRot={0.5f,0.25f,0.75f}; d.AimLoc={0.25f,0.5f,0.75f};
    return d;
}
// The shipped guns' files: a packaged build's project has none, so the tests that load them skip there.
bool GunsAbsent() {
    for (const char* f : {"weapons/aks74u.weapon.json", "weapons/remington870.weapon.json", "weapons/revolver38.weapon.json",
                          "weapons/makarov.weapon.json"})
        if (!std::filesystem::exists(std::filesystem::u8path(ProjectPaths::Resolve(f)))) {
            UnitTestSupport::Skip(std::string(f) + " is not in this project (packaged build)");
            return true;
        }
    return false;
}

void TestRecoilAnimationPort() {
    auto d=Fixture(); std::mt19937 rng(7);
    RecoilAnimation state;
    state.Play(d,false,600,RecoilFireMode::Semi,rng);
    state.Update(d,false,0.05f,rng); CHECK(state.OutLoc==glm::vec3(0)); // solver before timeline
    state.Update(d,false,0.05f,rng);
    CHECK(glm::length(state.OutLoc-glm::vec3(0.01f,0.015f,-0.05f))<1e-5f);
    glm::quat expected=glm::quat_cast(glm::yawPitchRoll(glm::radians(1.0f),glm::radians(-5.0f),glm::radians(1.5f)));
    CHECK(std::abs(glm::dot(state.OutRot,expected))>0.99999f);
    // Aim scales are chosen at target generation, not continuously blended onto a shot.
    state=RecoilAnimation{}; state.Play(d,true,600,RecoilFireMode::Semi,rng);
    state.Update(d,true,0.05f,rng); state.Update(d,true,0.05f,rng);
    CHECK(glm::length(state.OutLoc-glm::vec3(0.0025f,0.0075f,-0.0375f))<1e-5f);
    auto aimed=state.OutLoc; state.Update(d,false,0,rng); CHECK(glm::length(state.OutLoc-aimed*2.0f)<1e-5f); // next alpha at 0.1, target stays aimed
    // First auto round is semi; rapid subsequent Play enters the looping state.
    state=RecoilAnimation{}; state.Play(d,false,600,RecoilFireMode::Auto,rng); CHECK(!state.IsLooping());
    state.Update(d,false,0.05f,rng); state.Play(d,false,600,RecoilFireMode::Auto,rng); CHECK(state.IsLooping());
    d.ExtraRot=glm::vec3(0); d.SmoothRot=glm::vec3(0); d.ExtraLoc=glm::vec3(0); d.SmoothLoc=glm::vec3(0);
    state.Update(d,false,0.05f,rng); state.Update(d,false,0.05f,rng);
    CHECK(std::isfinite(state.OutLoc.z));
    state.Stop(); CHECK(!state.IsLooping() && state.IsPlaying());
    for (int i=0;i<15;++i) state.Update(d,false,0.05f,rng);
    CHECK(!state.IsPlaying());
    state=RecoilAnimation{};
    state.Play(d,false,600,RecoilFireMode::Auto,rng,10,0.025f);
    state.Update(d,false,0.025f,rng);
    state.Play(d,false,600,RecoilFireMode::Auto,rng,10.2,0.025f);
    CHECK(!state.IsLooping()); // state transitions use unscaled shot time, not scaled playback time
    state.Play(d,false,600,RecoilFireMode::Auto,rng,10.25,0.025f); CHECK(state.IsLooping());
    state.Stop(); state.Play(d,false,600,RecoilFireMode::Auto,rng,20,0.025f); CHECK(!state.IsLooping());
    d=Fixture(); state=RecoilAnimation{};
    state.Play(d,false,600,RecoilFireMode::Semi,rng); state.Update(d,false,0.05f,rng);
    d.SemiLocCurve.X=Curve::Line(0,1,1,1); state.Update(d,false,0.05f,rng);
    CHECK(Near(state.OutLoc.x,0.02f)); // active curve edits behave like Unity AnimationCurve references
    // Roll alternation follows the preceding target's sign, irrespective of random side.
    d=Fixture(); d.Pitch=glm::vec2(0); d.Yaw=glm::vec4(0); d.Roll=glm::vec4(4); d.SmoothRoll=true;
    state=RecoilAnimation{}; state.Play(d,false,600,RecoilFireMode::Semi,rng);
    state.Update(d,false,0.05f,rng); state.Update(d,false,0.05f,rng); CHECK(state.OutRot.z>0);
    state.Play(d,false,600,RecoilFireMode::Semi,rng);
    state.Update(d,false,0.05f,rng); state.Update(d,false,0.05f,rng);
    state.Update(d,false,0.05f,rng); CHECK(state.OutRot.z<0);
    // Per-axis layers: noise decays before following; progression follows before damping.
    d=RecoilAnimData{}; d.PlayRate=1; d.NoiseX=glm::vec2(1); d.NoiseY=glm::vec2(2);
    d.NoiseAccel={2,3}; d.NoiseDamp={4,5}; d.PitchProgress={2,3,4}; d.UpProgress={5,6,7};
    state=RecoilAnimation{}; state.Play(d,false,600,RecoilFireMode::Semi,rng); state.Update(d,false,0.1f,rng);
    CHECK(Near(state.OutLoc.x,std::exp(-0.4f)*(1-std::exp(-0.2f))));
    CHECK(Near(state.OutLoc.y,2*std::exp(-0.5f)*(1-std::exp(-0.3f))+7*(1-std::exp(-0.5f))));
    expected=glm::angleAxis(glm::radians(4*(1-std::exp(-0.2f))),glm::vec3(1,0,0));
    CHECK(std::abs(glm::dot(state.OutRot,expected))>0.99999f);
    // Composition: main pivot translation is applied before the independent sway rotation/pivot.
    d=Fixture(); d.HipPivotOffset={0,0,0.2f}; d.Sway.PitchSway=glm::vec2(2); d.Sway.YawSway=glm::vec2(3);
    d.Sway.Acceleration=10; d.Sway.RollMultiplier=0.5f; d.Sway.PivotOffset={0,0,0.1f};
    state=RecoilAnimation{}; state.Play(d,false,600,RecoilFireMode::Semi,rng); state.Update(d,false,0.1f,rng);
    float a=1-std::exp(-1.0f); auto sway=glm::quat_cast(glm::yawPitchRoll(glm::radians(3*a),glm::radians(2*a),glm::radians(1.5f*a)));
    CHECK(glm::length(state.OutLoc-(sway*d.Sway.PivotOffset-d.Sway.PivotOffset))<1e-5f);
    CHECK(std::abs(glm::dot(state.OutRot,sway))>0.99999f);
}
void TestUnityControllerRecoil() {
    RecoilAnimData d; d.VerticalRecoil=glm::vec2(2); d.HorizontalRecoil=glm::vec2(1);
    std::mt19937 rng(9); RecoilAnimation state;
    state.Play(d,false,600,RecoilFireMode::Semi,rng); state.Update(d,false,0.1f,rng);
    CHECK(state.RecoilDelta==glm::vec2(0)); // unlike the legacy solver, zero smoothing means alpha zero
    d.HorizontalSmoothing=d.VerticalSmoothing=std::log(2.0f)/0.1f; d.Damping=std::log(2.0f)/0.1f;
    state=RecoilAnimation{}; state.Play(d,false,600,RecoilFireMode::Semi,rng); state.Update(d,false,0.1f,rng);
    CHECK(glm::length(state.RecoilDelta-glm::vec2(0.5f,1))<1e-5f);
    state.UpdateDeltaInput({-0.25f,-0.5f}); state.Update(d,false,0,rng); state.UpdateDeltaInput({0,0}); state.Stop();
    state.Update(d,false,0.1f,rng); CHECK(state.RecoilDelta==glm::vec2(0)); // damp target after following
    state.Update(d,false,0.1f,rng); CHECK(glm::length(state.RecoilDelta-glm::vec2(-0.0625f,-0.125f))<1e-5f);
    // Controller target is unscaled in ADS, independent of the visual aim multipliers.
    RecoilAnimation hip,aim; hip.Play(d,false,600,RecoilFireMode::Semi,rng); aim.Play(d,true,600,RecoilFireMode::Semi,rng);
    hip.Update(d,false,0.1f,rng); aim.Update(d,true,0.1f,rng); CHECK(hip.RecoilDelta==aim.RecoilDelta);
}
// A semi round's view climb (the shipped files): peaks, then settles at once, not after the gun's fire cycle.
void TestSemiClimbSettles() {
    if (GunsAbsent()) return;
    const char* guns[3] = {"remington870", "revolver38", "makarov"};
    for (const char* name : guns) {
        FirstPersonWeapon gun;
        std::string why;
        CHECK(gun.Load(std::string("weapons/") + name + ".weapon.json", why) && gun.HasRecoil());
        const RecoilAnimData& d = gun.RecoilData();
        // The climb over time for a hold (the controller's Stop after it), as FirstPersonWeapon steps it at 120 Hz.
        const auto run = [&](float hold, float& peak, float& peakAt, float& settled) {
            std::mt19937 rng(3);
            RecoilAnimation r;
            const float dt = 1.0f / 120.0f;
            r.Play(d, true, gun.Definition().Fire.Rpm, RecoilFireMode::Semi, rng, -1.0, dt);
            float climb = 0.0f, t = 0.0f, release = hold;
            peak = peakAt = 0.0f; settled = -1.0f;
            for (int i = 0; i < 240; ++i) {
                t += dt;
                if (release >= 0.0f) { release -= dt; if (release <= 0.0f) { r.Stop(); release = -1.0f; } }
                r.Update(d, true, dt, rng);
                climb += r.RecoilDelta.y;
                if (climb > peak) { peak = climb; peakAt = t; }
                if (settled < 0.0f && t > peakAt && climb < 0.2f * peak) settled = t;
            }
        };
        float oldPeak, oldPeakAt, oldSettled, peak, peakAt, settled;
        run(gun.Definition().Fire.CycleSeconds(), oldPeak, oldPeakAt, oldSettled);
        run(SemiClimbHold(gun.Definition()), peak, peakAt, settled);
        std::printf("[UnitTest]   climb: %s, %.2f deg at %.0f ms, back to 20%% by %.0f ms (holding the %.0f ms cycle: %.2f deg at %.0f ms, %.0f ms)\n",
                    name, peak, peakAt * 1000.0f, settled * 1000.0f, gun.Definition().Fire.CycleSeconds() * 1000.0f, oldPeak,
                    oldPeakAt * 1000.0f, oldSettled * 1000.0f);
        CHECK(peak > 0.85f * oldPeak);          // the kick as big
        CHECK(peakAt <= 0.1f);                  // up at once
        CHECK(settled > 0.0f && settled < 0.4f); // and straight back down
    }
}
// The shipped guns name their recoil files (feel.recoil); each parses and the weapon loads it.
void TestShippedWeaponsLoadTheirRecoil() {
    if (GunsAbsent()) return;
    for (const char* file : {"weapons/aks74u.weapon.json", "weapons/remington870.weapon.json", "weapons/revolver38.weapon.json",
                             "weapons/makarov.weapon.json"}) {
        FirstPersonWeapon gun;
        std::string why;
        CHECK(gun.Load(file, why));
        CHECK(!gun.Definition().Feel.Recoil.empty());
        CHECK(gun.HasRecoil());
        std::ifstream in(ProjectPaths::Resolve(gun.Definition().Feel.Recoil), std::ios::binary);
        const nlohmann::json j = nlohmann::json::parse(in, nullptr, false);
        RecoilAnimData d;
        CHECK(!j.is_discarded() && RecoilAnimData::FromJson(j["recoil"], d, &why));
        CHECK(d.PlayRate > 0.0f && d.VerticalRecoil.x > 0.0f && d.Kickback.x < 0.0f); // it kicks back and climbs
    }
}
// The camera shake: a shot's curves scaled per axis (less aimed, less in third person), summed while live, gone after
// its duration; on the camera for a frame and taken off exactly; the shipped files load.
void TestCameraShake() {
    if (GunsAbsent()) return;
    CameraShakeAsset a;
    a.Duration = 0.2f;
    a.AdsScale = 0.5f;
    Curve bump;
    bump.Keys = {{0, 0, 0, 0}, {0.5f, 1, 0, 0}, {1, 0, 0, 0}};
    a.Rotation[0] = bump;              // pitch, 1 deg at the middle
    a.Position[2] = bump;              // back, 1 m at the middle (big, to read)
    CameraShakeState s;
    s.Trigger(a, false);
    CameraEffectPose p = s.Update(0.1f);
    const glm::vec3 fwd = -glm::mat3_cast(p.Rotation)[2];
    CHECK(std::abs(glm::degrees(std::asin(fwd.y)) - 1.0f) < 1e-3f);
    CHECK(std::abs(p.Position.z - 1.0f) < 1e-4f);
    s.Trigger(a, true);
    s.Trigger(a, false, 0.5f);
    CHECK(s.Live() == 3);
    p = s.Update(0.0f); // the first at its peak; the new ones at their start (zero)
    CHECK(std::abs(p.Position.z - 1.0f) < 1e-4f);
    p = s.Update(0.1f); // first done; the aimed one 0.5 at its peak, the third person one 0.5
    CHECK(s.Live() == 2);
    CHECK(std::abs(p.Position.z - 1.0f) < 1e-4f);
    p = s.Update(0.1f);
    CHECK(s.Live() == 0 && p.Position == glm::vec3(0.0f));
    // On the camera and off again: the view is the player's own.
    Camera cam;
    cam.Position = glm::vec3(1, 2, 3);
    cam.Pitch = 10.0f;
    cam.Yaw = -40.0f;
    CameraEffectPose e;
    e.Position = glm::vec3(0.01f, 0.02f, 0.03f);
    e.Rotation = glm::angleAxis(glm::radians(0.7f), glm::vec3(1, 0, 0)) * glm::angleAxis(glm::radians(-1.5f), glm::vec3(0, 0, 1));
    CameraEffectApplied on = ApplyCameraEffect(cam, e);
    CHECK(std::abs(cam.Pitch - 10.7f) < 0.05f && std::abs(cam.Roll) > 1.0f);
    on.Remove(cam);
    CHECK(glm::length(cam.Position - glm::vec3(1, 2, 3)) < 1e-5f);
    CHECK(std::abs(cam.Pitch - 10.0f) < 1e-4f && std::abs(cam.Yaw + 40.0f) < 1e-4f && std::abs(cam.Roll) < 1e-4f);
    for (const char* file : {"weapons/aks74u.weapon.json", "weapons/remington870.weapon.json", "weapons/revolver38.weapon.json",
                             "weapons/makarov.weapon.json"}) {
        FirstPersonWeapon gun;
        std::string why;
        CHECK(gun.Load(file, why) && gun.HasShake());
    }
}
} // namespace

// The muzzle effects: the shipped files load (the AK's flash, core and two smokes, the 870's), bad data is refused; a
// round makes each burst's sprites; the flash rides the muzzle (and is drawn with the view model in first person) and is
// gone after its life, the smoke stays where it was made and rises; the light peaks at intensity x the player's share and
// fades with the square of the time left.
void TestMuzzleFx() {
    if (GunsAbsent()) return;
    for (const char* file : {"weapons/aks74u.weapon.json", "weapons/remington870.weapon.json", "weapons/revolver38.weapon.json",
                             "weapons/makarov.weapon.json"}) {
        FirstPersonWeapon gun;
        std::string why;
        CHECK(gun.Load(file, why));
        CHECK(gun.HasMuzzleFx());
        MuzzleFxAsset a;
        CHECK(MuzzleFxAsset::LoadFile(ProjectPaths::Resolve(gun.Definition().Feel.MuzzleFx), a, &why));
        // flash + core always; the rifle and the shotgun smoke too, the .38 never did (its old prefab had no smoke), nor
        // the Makarov (its file is the .38's)
        const std::string name(file);
        const bool smoke = name.find("revolver38") == std::string::npos && name.find("makarov") == std::string::npos;
        CHECK(a.Bursts.size() >= (smoke ? 3u : 2u) && a.Flash.Intensity > 0.0f);
        for (const MuzzleFxAsset::Burst& b : a.Bursts)
            if (b.Shade == MuzzleFxAsset::Burst::Look::Flash) {
                CHECK(b.Local && !b.Texture.empty() && b.Life < 0.1f);
                CHECK(std::filesystem::exists(ProjectPaths::Resolve(b.Texture) + ".meta")); // its texture is a project asset
            }
    }
    MuzzleFxAsset bad;
    CHECK(!MuzzleFxAsset::FromJsonString("{\"bursts\": [{\"look\": \"fire\"}]}", bad));
    CHECK(!MuzzleFxAsset::FromJsonString("{\"bursts\": [{\"life\": -1}]}", bad));
    CHECK(!MuzzleFxAsset::FromJsonString("{\"bursts\": [{\"alpha\": [[0.5, 1], [0.2, 0]]}]}", bad));
    CHECK(Near(MuzzleFxAsset::CurveAt({{0, 1}, {0.5f, 0.5f}, {1, 0}}, 0.25f), 0.75f));

    MuzzleFxAsset a;
    MuzzleFxAsset::Burst flash;
    flash.Shade = MuzzleFxAsset::Burst::Look::Flash;
    flash.Life = 0.05f;
    flash.StartSize = flash.EndSize = 0.1f;
    flash.AlphaCurve = {{0, 1}, {1, 0}};
    MuzzleFxAsset::Burst smoke;
    smoke.Shade = MuzzleFxAsset::Burst::Look::Smoke;
    smoke.Local = false;
    smoke.Count = 2;
    smoke.Life = 1.0f;
    smoke.Direction = glm::vec3(0, 1, 0);
    smoke.Speed = 1.0f;
    smoke.StartAlpha = smoke.EndAlpha = 0.5f;
    smoke.AlphaCurve = {{0, 0}, {0.1f, 1}, {1, 0}};
    a.Bursts = {flash, smoke};
    a.Flash.Intensity = 20.0f;
    a.Flash.PlayerScale = 0.5f;
    a.Flash.FlashTime = 0.1f;
    MuzzleFx fx;
    fx.Load(a, nullptr);
    glm::mat4 muzzle = glm::translate(glm::mat4(1.0f), glm::vec3(1, 2, 3));
    fx.Update(0.0f, muzzle, 0.02f);
    fx.Fire(muzzle);
    fx.PlaceLight();
    CHECK(fx.Live() == 3);
    CHECK(Near(fx.LightIntensity(), 10.0f));
    FxSpriteRenderer& r = Renderer::Get().Fx();
    r.BeginFrame();
    fx.Submit(r);
    CHECK(r.Queued() == 1); // the smoke fades in from 0 (its alpha at t 0); the flash is up at once
    CHECK(r.Queue()[0].Shade == FxSpriteRenderer::Mode::Additive && Near(r.Queue()[0].ViewModelDepth, 0.02f));
    CHECK(glm::length(r.Queue()[0].Pos - glm::vec3(1, 2, 3)) < 1e-5f);
    // 30 ms on, the muzzle moved: the flash goes with it, the smoke doesn't; the light is at (1 - 0.3)^2.
    const glm::mat4 moved = glm::translate(glm::mat4(1.0f), glm::vec3(1, 2, 2));
    fx.Update(0.03f, moved, 0.0f);
    fx.PlaceLight();
    CHECK(Near(fx.LightIntensity(), 10.0f * 0.49f, 1e-3f));
    r.BeginFrame();
    fx.Submit(r);
    CHECK(r.Queued() == 3);
    int flashes = 0;
    for (const FxSpriteRenderer::Sprite& s : r.Queue()) {
        if (s.Shade == FxSpriteRenderer::Mode::Additive) {
            ++flashes;
            CHECK(glm::length(s.Pos - glm::vec3(1, 2, 2)) < 1e-5f && s.ViewModelDepth == 0.0f); // third person: world depth
        } else {
            CHECK(Near(s.Pos.z, 3.0f, 1e-3f) && s.Pos.y > 2.0f); // left in the world where it was made, rising
        }
    }
    CHECK(flashes == 1);
    fx.Update(0.05f, moved, 0.0f);
    fx.PlaceLight();
    CHECK(fx.Live() == 2 && Near(fx.LightIntensity(), 10.0f * 0.04f, 1e-3f)); // the flash's life is over, the light nearly out
    fx.Update(1.0f, moved, 0.0f);
    fx.PlaceLight();
    CHECK(fx.Live() == 0 && fx.LightIntensity() == 0.0f);
    r.BeginFrame();

    // A suppressor: its own effects (smoke, no light) replace the gun's flash; the gun's chamber smoke still leaves the
    // chamber, though the muzzle moved out 0.2 m along the bore; off again, the gun's flash is back.
    MuzzleFxAsset::Burst chamber = smoke;
    chamber.Anchor = MuzzleFxAsset::Burst::From::Chamber;
    chamber.Count = 1;
    chamber.Speed = 0.0f;
    chamber.Offset = glm::vec3(0.0f, 0.0f, 0.25f);
    a.Bursts = {flash, smoke, chamber};
    MuzzleFxAsset can;
    MuzzleFxAsset::Burst puff = smoke;
    puff.Count = 1;
    can.Bursts = {puff};
    can.Flash.Intensity = 0.0f;
    MuzzleFx sup;
    sup.Load(a, nullptr);
    const int device = sup.AddDevice(can, nullptr);
    CHECK(device == 1);
    sup.Fit(device, 0.1f, 0.2f);
    const glm::mat4 bare(1.0f);
    sup.Update(0.0f, bare);
    sup.Fire(bare);
    sup.PlaceLight();
    CHECK(sup.Live() == 2 && sup.LightIntensity() == 0.0f); // the can's puff and the chamber's smoke: no flash, no light
    sup.Update(0.05f, bare);
    r.BeginFrame();
    sup.Submit(r);
    int additive = 0, atChamber = 0;
    for (const FxSpriteRenderer::Sprite& s : r.Queue()) {
        additive += s.Shade == FxSpriteRenderer::Mode::Additive;
        atChamber += Near(s.Pos.z, 0.45f, 1e-3f); // 0.25 behind the bare muzzle, which is 0.2 behind this one
    }
    CHECK(additive == 0 && atChamber == 1);
    sup.Fit(0, 1.0f, 0.0f);
    sup.Update(2.0f, bare);
    sup.Fire(bare);
    sup.PlaceLight();
    CHECK(sup.Live() == 4 && sup.LightIntensity() > 0.0f); // the gun's own: flash, two smokes, the chamber's
    MuzzleFxAsset parsed;
    CHECK(MuzzleFxAsset::FromJsonString("{\"bursts\": [{\"look\": \"smoke\", \"from\": \"chamber\"}]}", parsed) &&
          parsed.Bursts[0].Anchor == MuzzleFxAsset::Burst::From::Chamber);
    CHECK(!MuzzleFxAsset::FromJsonString("{\"bursts\": [{\"from\": \"barrel\"}]}", parsed));
    r.BeginFrame();
}

// Pellets: every direction inside its cone, spread over it (not bunched on the axis or the rim); no spread is dead on.
// The shipped 870 carries its old numbers (8 pellets, 3.5 / 2.2 degrees, 14 N*s capped at 9 m/s); damage falls off.
void TestPelletsAndDamage() {
    if (GunsAbsent()) return;
    const glm::vec3 axis = glm::normalize(glm::vec3(0.3f, -0.2f, -1.0f));
    CHECK(PelletDirection(axis, 0.0f, 0.7f, 0.2f) == axis);
    std::mt19937 rng(7);
    std::uniform_real_distribution<float> u(0.0f, 1.0f);
    const float cosMax = std::cos(glm::radians(3.5f));
    int inner = 0;
    const int n = 4000;
    for (int i = 0; i < n; ++i) {
        const glm::vec3 d = PelletDirection(axis, 3.5f, u(rng), u(rng));
        CHECK(Near(glm::length(d), 1.0f, 1e-4f));
        CHECK(glm::dot(d, axis) >= cosMax - 1e-6f);
        if (glm::dot(d, axis) > std::cos(glm::radians(3.5f / std::sqrt(2.0f)))) ++inner; // half the cone's area
    }
    CHECK(std::abs(inner / (float)n - 0.5f) < 0.04f);
    const glm::vec3 up = PelletDirection(glm::vec3(0.0f, 1.0f, 0.0f), 10.0f, 0.5f, 0.5f); // the axis along +Y
    CHECK(glm::dot(up, glm::vec3(0.0f, 1.0f, 0.0f)) >= std::cos(glm::radians(10.0f)) - 1e-6f);

    FirstPersonWeapon ak, shotgun;
    std::string why;
    CHECK(ak.Load("weapons/aks74u.weapon.json", why) && shotgun.Load("weapons/remington870.weapon.json", why));
    const WeaponFire& a = ak.Definition().Fire;
    const WeaponFire& s = shotgun.Definition().Fire;
    CHECK(a.Pellets == 1 && Near(a.SpreadHip, 1.5f) && a.SpreadAim == 0.0f && Near(a.Impulse, 5.0f) && Near(a.MaxPushSpeed, 7.0f) && Near(a.HoleRadius, 0.0027f));
    CHECK(s.Pellets == 8 && Near(s.SpreadHip, 3.5f) && Near(s.SpreadAim, 2.2f) && Near(s.Impulse, 14.0f) && Near(s.MaxPushSpeed, 9.0f));
    CHECK(Near(a.DamageAt(10.0f), 34.0f) && Near(a.DamageAt(60.0f), 34.0f * 0.6f) && Near(a.DamageAt(42.5f), 34.0f * 0.8f));
    CHECK(Near(s.DamageAt(8.0f), 14.0f) && Near(s.DamageAt(100.0f), 14.0f * 0.2f));
    // The fields round-trip through the writer.
    WeaponDefinition back;
    CHECK(WeaponDefinition::FromJsonString(shotgun.Definition().ToJsonString(), back, why));
    CHECK(back.Fire.Pellets == 8 && Near(back.Fire.SpreadAim, 2.2f) && Near(back.Fire.FalloffMin, 0.2f) && Near(back.Fire.HoleRadius, 0.0042f));
    WeaponDefinition bad;
    std::string text = shotgun.Definition().ToJsonString();
    text.replace(text.find("\"pellets\": 8"), 12, "\"pellets\": 0");
    CHECK(!WeaponDefinition::FromJsonString(text, bad, why) && why.find("fire.pellets") != std::string::npos);
}

// The old framing: both guns carry the old view (head bone on the camera, the scene's offsets, the AK's 6 cm back) and the
// old view-model FOV (50 degrees vertical, x1.1 aimed); its stretch against the 90-degree-horizontal camera at 16:9
// (58.7 degrees vertical) is 1.206, the sights' 1.1 zoom on it as they come up; off (F10) it is 1.
void TestOldFraming() {
    if (GunsAbsent()) return;
    FirstPersonWeapon ak, shotgun;
    std::string why;
    CHECK(ak.Load("weapons/aks74u.weapon.json", why) && shotgun.Load("weapons/remington870.weapon.json", why));
    const WeaponFirstPersonView& a = ak.Definition().FirstPerson;
    const WeaponFirstPersonView& s = shotgun.Definition().FirstPerson;
    CHECK(a.HasHipFraming && s.HasHipFraming && ak.HasOldFraming());
    CHECK(glm::length(a.HipFramingOffset - glm::vec3(0.0562f, -0.032f, 0.06f)) < 1e-6f);
    CHECK(glm::length(s.HipFramingOffset - glm::vec3(0.0562f, -0.032f, 0.0f)) < 1e-6f);
    CHECK(glm::length(a.HipFramingRotation - glm::vec3(-0.24f, 0.39f, 0.0f)) < 1e-6f);
    CHECK(Near(a.ViewModelFov, 50.0f) && Near(a.AimViewModelZoom, 1.1f) && Near(s.ViewModelFov, 50.0f));
    const float vertical = glm::degrees(2.0f * std::atan(std::tan(glm::radians(45.0f)) * 9.0f / 16.0f));
    CHECK(Near(vertical, 58.7155f, 1e-3f));
    CHECK(Near(ak.ViewModelScaleFor(vertical), 0.5625f / std::tan(glm::radians(25.0f)), 1e-4f));
    CHECK(Near(ak.ViewModelScaleFor(vertical), 1.2063f, 1e-3f));
    CHECK(ak.ViewModelScaleFor(0.0f) == 1.0f);
    ak.OldFraming = false;
    CHECK(ak.ViewModelScaleFor(vertical) == 1.0f);
    // Round trip.
    WeaponDefinition back;
    CHECK(WeaponDefinition::FromJsonString(ak.Definition().ToJsonString(), back, why));
    CHECK(back.FirstPerson.HasHipFraming && Near(back.FirstPerson.HipFramingOffset.z, 0.06f) && Near(back.FirstPerson.ViewModelFov, 50.0f) &&
          Near(back.FirstPerson.AimViewModelZoom, 1.1f));
}

// Impacts: the surface table; the old procedural hole (dark bore, soot ring, clear corners, a lip in the normal map);
// the burst (sparks off metal and none off wood, fewer per pellet, all gone after their lives); a hole is a hidden
// runtime decal entity facing out of the surface, the oldest going past the cap, all gone on Clear.
void TestShotImpacts() {
    using PS = PhysicalSurface;
    CHECK(SurfaceQuery::FromName("Steel_Grate_01") == PS::Metal);
    CHECK(SurfaceQuery::FromName("SM_Oak_Trunk") == PS::Bark);
    CHECK(SurfaceQuery::FromName("Terrain") == PS::Dirt);
    CHECK(SurfaceQuery::FromName("brick wall") == PS::Bricks);
    CHECK(SurfaceQuery::FromName("M_Plywood_Sheet") == PS::Plywood);
    CHECK(SurfaceQuery::FromName("Corrugated roof") == PS::SheetMetal);
    CHECK(SurfaceQuery::FromName("Painting") == PS::Default); // "tin" is not a word in the table
    CHECK(SurfaceQuery::FromName("") == PS::Default);
    PS parsed = PS::Default;
    CHECK(PhysicalSurfaces::Parse("Sheet Metal", parsed) && parsed == PS::SheetMetal && !PhysicalSurfaces::Parse("lava", parsed));
    for (size_t i = 0; i < (size_t)PS::Count; ++i) CHECK(PhysicalSurfaces::Parse(PhysicalSurfaces::Name((PS)i), parsed) && parsed == (PS)i);

    // The table: built-in looks for every surface; a file's entry inherits another's and changes some of it; a surface
    // without one falls back; a bad value keeps its default with a warning; Default resolves to Concrete.
    {
        ImpactTable t;
        CHECK(t.Resolve(PS::Default) == PS::Concrete && t.Resolve(PS::Bark) == PS::Wood && t.Look(PS::Foliage).Decals.empty());
        std::string warn;
        CHECK(t.FromJsonString(R"({"version": 1, "surfaces": {
            "wood": {"decals": ["a.decal", "b.decal"], "decalSize": [0.05, 0.07], "chips": {"count": 9}},
            "bark": {"inherit": "wood", "tint": [0.5, 0.4, 0.3], "chips": {"color": [0.2, 0.1, 0.05]}},
            "mud": {"fallback": "sand", "dust": {"alpha": "lots"}},
            "lava": {}
        }})", &warn));
        CHECK(t.Resolve(PS::Bark) == PS::Bark && t.Look(PS::Bark).Decals.size() == 2 && t.Look(PS::Bark).Chips == 9 &&
              Near(t.Look(PS::Bark).DecalTint.x, 0.5f) && Near(t.Look(PS::Bark).DecalSize.y, 0.07f));
        CHECK(t.Resolve(PS::Plywood) == PS::Wood); // no entry: its built-in fallback
        CHECK(t.Resolve(PS::Mud) == PS::Mud && warn.find("alpha") != std::string::npos && warn.find("lava") != std::string::npos);
        CHECK(!t.FromJsonString("[1, 2]") && t.Look(PS::Bark).Chips == 9); // a broken file leaves the table as it was
    }
    // The project's table: every surface resolves, and every decal it names is a .decal of the project's.
    {
        ImpactTable t;
        std::string warn;
        const std::string file = ProjectPaths::Resolve(ImpactTable::kDefaultFile);
        if (std::filesystem::exists(std::filesystem::u8path(file))) {
            CHECK(t.Load(file, &warn) && warn.empty());
            for (size_t i = 0; i < (size_t)PS::Count; ++i)
                for (const std::string& d : t.Look((PS)i).Decals) {
                    const bool there = std::filesystem::exists(std::filesystem::u8path(ProjectPaths::Resolve(d)));
                    CHECK(there);
                    if (!there) std::printf("    missing decal %s\n", d.c_str());
                }
            CHECK(t.Look(PS::Foliage).Decals.empty() && t.Look(PS::Water).Decals.empty());
            CHECK(!t.Look(PS::Concrete).Decals.empty() && !t.Look(PS::Wood).Decals.empty() && !t.Look(PS::Dirt).Decals.empty());
        }
    }

    std::vector<std::uint8_t> albedo, normal;
    HoleMaps::Bake(32, albedo, normal);
    CHECK(albedo.size() == 64u * 64u * 4u && normal.size() == albedo.size());
    auto at = [&](const std::vector<std::uint8_t>& im, int x, int y, int c) { return (int)im[((size_t)y * 64 + x) * 4 + c]; };
    CHECK(at(albedo, 16, 16, 3) == 255 && at(albedo, 16, 16, 0) < 30); // cell 0's centre: the bore, black
    CHECK(at(albedo, 0, 0, 3) < 8 && at(albedo, 48, 48, 3) == 255);    // a corner: clear; cell 3's centre: the bore
    CHECK(at(albedo, 16 + 9, 16, 3) > 20 && at(albedo, 16 + 9, 16, 3) < 200); // the soot ring, between
    CHECK(at(normal, 16, 16, 2) > 250 && std::abs(at(normal, 16 + 6, 16, 0) - 128) > 20); // flat in the bore, a lip at its edge

    World world;
    // A tree as the Forest builds it: an empty LOD Group holding its meshes and a bare capsule child. The capsule has no
    // model; its surface is the LOD0 sibling's (the trunk), not the first mesh child's (here the crown).
    {
        const entt::entity group = world.CreateEmptyEntity(glm::vec3(0.0f), glm::vec3(0.0f), glm::vec3(1.0f), "Group");
        const entt::entity crown = world.CreateEmptyEntity(glm::vec3(0.0f), glm::vec3(0.0f), glm::vec3(1.0f), "SM_Fir_Leaves_LOD1");
        const entt::entity trunk = world.CreateEmptyEntity(glm::vec3(0.0f), glm::vec3(0.0f), glm::vec3(1.0f), "SM_Fir_Trunk_LOD0");
        const entt::entity capsule = world.CreateEmptyEntity(glm::vec3(0.0f), glm::vec3(0.0f), glm::vec3(1.0f), "Collider");
        world.Registry.emplace<RenderableComponent>(crown);
        world.Registry.emplace<RenderableComponent>(trunk);
        for (entt::entity c : {crown, trunk, capsule}) world.SetParent(c, group);
        CHECK(SurfaceQuery::OfEntity(world, (std::uint32_t)capsule) == PS::Bark);
        CHECK(SurfaceQuery::OfEntity(world, (std::uint32_t)crown) == PS::Foliage);
        world.DestroyEntityAndChildren(group);
    }
    { // Ahead of the first hit: every .decal the table can put down, each once, the procedural hole among them.
        ShotImpacts warm;
        warm.MapsReady(); // no file touched
        warm.PollTable = false;
        const std::vector<std::string> decals = warm.Warm();
        CHECK(std::count(decals.begin(), decals.end(), std::string(ShotImpacts::kHoleDecal)) == 1);
        for (const std::string& d : decals) CHECK(std::count(decals.begin(), decals.end(), d) == 1);
    }
    { // A case model that isn't there gives no material to warm (and nothing is thrown later either).
        AssetLibrary assets;
        ShellCasings cs;
        CHECK(cs.Preload(assets, "assets/NoSuchCase.glb", "") == nullptr);
        CHECK(cs.Reserve(world, assets, "assets/NoSuchCase.glb", "", 8) == 0 && cs.Parked() == 0);
    }
    ShotImpacts fx;
    fx.Seed(3);
    fx.MakeHoles = false;
    fx.PollTable = false; // the built-in looks (the old table's numbers), whatever the project's file says
    WeaponHit hit;
    hit.Point = glm::vec3(0.0f);
    hit.Normal = glm::vec3(0.0f, 1.0f, 0.0f);
    hit.Dir = glm::normalize(glm::vec3(0.0f, -1.0f, -1.0f));
    const entt::entity plate = world.CreateEmptyEntity(glm::vec3(0.0f), glm::vec3(0.0f), glm::vec3(1.0f), "Steel Plate");
    const entt::entity log = world.CreateEmptyEntity(glm::vec3(0.0f), glm::vec3(0.0f), glm::vec3(1.0f), "Wood Log");
    hit.Entity = (std::uint32_t)plate;
    fx.Hit(world, hit);
    CHECK(fx.LastSurface() == PS::Metal);
    const int metal = fx.Live();
    CHECK(metal == 1 + 2 + 10); // dust, chips, sparks
    fx.Clear(world);
    hit.Entity = (std::uint32_t)log;
    fx.Hit(world, hit);
    CHECK(fx.LastSurface() == PS::Wood && fx.Live() == 1 + 7);
    fx.Clear(world);
    hit.Pellets = 8;
    fx.Hit(world, hit);
    CHECK(fx.Live() == 1 + 2); // a pellet: about 1/sqrt(8) of the chips
    FxSpriteRenderer& r = Renderer::Get().Fx();
    fx.Update(0.02f); // the dust fades in from nothing: at age 0 it is skipped
    r.BeginFrame();
    fx.Submit(r);
    CHECK(r.Queued() == fx.Live());
    for (int i = 0; i < 40; ++i) fx.Update(0.05f);
    CHECK(fx.Live() == 0);
    r.BeginFrame();

    // Holes: a runtime decal facing out of the surface, the cap, Clear.
    fx.MakeHoles = true;
    hit.Pellets = 1;
    hit.HoleRadius = 0.004f;
    hit.Normal = glm::vec3(1.0f, 0.0f, 0.0f);
    fx.Hit(world, hit);
    if (fx.Holes() == 1) { // the maps can be written (a project folder)
        entt::entity hole = entt::null;
        for (auto e : world.Registry.view<DecalComponent, HiddenInSceneTag, SceneLockedTag>()) hole = e;
        CHECK(world.Registry.valid(hole));
        const DecalComponent& d = world.Registry.get<DecalComponent>(hole);
        // The procedural hole, 5 radii of the reference round wide, wider by the root of the calibre; on the world only.
        const float span = ImpactTable::RefHoleRadius * 5.0f * std::sqrt(std::sqrt(0.004f / ImpactTable::RefHoleRadius));
        CHECK(d.AssetPath == ShotImpacts::kHoleDecal && Near(d.Size.x, span) && Near(d.Size.z, 0.03f));
        CHECK(d.AffectStatic && !d.AffectDynamic);
        const glm::mat4 m = world.ComposeWorldTransform(hole);
        CHECK(glm::dot(glm::normalize(glm::vec3(m[2])), glm::vec3(1.0f, 0.0f, 0.0f)) > 0.999f);
        for (int i = 0; i < ShotImpacts::kMaxHoles + 5; ++i) fx.Hit(world, hit);
        CHECK(fx.Holes() == ShotImpacts::kMaxHoles);
        int alive = 0;
        for (auto e : world.Registry.view<DecalComponent>()) (void)e, ++alive;
        CHECK(alive == ShotImpacts::kMaxHoles);
        fx.Clear(world);
        alive = 0;
        for (auto e : world.Registry.view<DecalComponent>()) (void)e, ++alive;
        CHECK(alive == 0 && fx.Holes() == 0);
    }
    r.BeginFrame();
}

// The pooled effects: a shot creates and destroys no entities once the pools are full (the holes and the cases are
// moved, the oldest first), the muzzle's sprites stay in their fixed storage, and a weapon's pending lists are
// handed out without being copied out.
void TestPooledEffects() {
    // Holes: the 128 entities made as they fill are the same 128 after a few hundred more shots, each new hole the oldest moved.
    {
        World world;
        ShotImpacts fx;
        fx.Seed(5);
        fx.MapsReady();
        fx.PollTable = false;
        const entt::entity plate = world.CreateEmptyEntity(glm::vec3(0.0f), glm::vec3(0.0f), glm::vec3(1.0f), "Steel Plate");
        const entt::entity body = world.CreateEmptyEntity(glm::vec3(10.0f, 0.0f, 0.0f), glm::vec3(0.0f), glm::vec3(1.0f), "Crate");
        world.Registry.emplace<RigidbodyComponent>(body); // a body that moves: the first hole rides it
        WeaponHit hit;
        hit.Normal = glm::vec3(0.0f, 1.0f, 0.0f);
        hit.Dir = glm::vec3(0.0f, -1.0f, 0.0f);
        hit.Entity = (std::uint32_t)body;
        hit.Point = glm::vec3(10.0f, 1.0f, 0.0f);
        fx.Hit(world, hit);
        CHECK(fx.Holes() == 1);
        hit.Entity = (std::uint32_t)plate;
        auto holeEntities = [&] {
            std::vector<entt::entity> v;
            for (auto e : world.Registry.view<DecalComponent>()) v.push_back(e);
            std::sort(v.begin(), v.end());
            return v;
        };
        const entt::entity first = holeEntities().front();
        CHECK(world.Registry.get<HierarchyComponent>(first).Parent == body);
        for (int i = 1; i < ShotImpacts::kMaxHoles; ++i) {
            hit.Point = glm::vec3((float)i * 0.1f, 0.0f, 0.0f);
            fx.Hit(world, hit);
        }
        CHECK(fx.Holes() == ShotImpacts::kMaxHoles);
        const std::vector<entt::entity> pool = holeEntities();
        CHECK((int)pool.size() == ShotImpacts::kMaxHoles);
        const std::size_t entities = world.Registry.storage<entt::entity>().size();
        hit.Point = glm::vec3(-3.0f, 0.5f, 2.0f);
        fx.Hit(world, hit); // the oldest (the one on the body) is the one moved
        CHECK(world.Registry.get<HierarchyComponent>(first).Parent == entt::null);
        const glm::mat4 m = world.ComposeWorldTransform(first);
        CHECK(glm::length(glm::vec3(m[3]) - hit.Point) < 1e-4f);
        for (int i = 0; i < 400; ++i) {
            hit.Point = glm::vec3((float)(i % 50) * 0.1f, 0.0f, (float)(i % 9) * 0.1f);
            fx.Hit(world, hit);
            fx.Update(0.016f);
        }
        CHECK(fx.Holes() == ShotImpacts::kMaxHoles);
        CHECK(holeEntities() == pool);                                      // the same entities
        CHECK(world.Registry.storage<entt::entity>().size() == entities);   // none made or freed on the way
        fx.Clear(world);
        CHECK(holeEntities().empty());
    }
    // Holes made ahead (Play's start): blank until hit, and no hit ever makes an entity - the first one included.
    {
        World world;
        ShotImpacts fx;
        fx.Seed(6);
        fx.MapsReady();
        fx.PollTable = false;
        const entt::entity plate = world.CreateEmptyEntity(glm::vec3(0.0f), glm::vec3(0.0f), glm::vec3(1.0f), "Steel Plate");
        fx.Reserve(world);
        CHECK(fx.Holes() == 0);
        int blank = 0;
        for (auto [e, d] : world.Registry.view<DecalComponent>().each()) blank += d.AssetPath.empty() ? 1 : 0;
        CHECK(blank == ShotImpacts::kMaxHoles);
        const std::size_t entities = world.Registry.storage<entt::entity>().size();
        fx.Reserve(world); // twice: nothing more
        CHECK(world.Registry.storage<entt::entity>().size() == entities);
        WeaponHit hit;
        hit.Normal = glm::vec3(0.0f, 1.0f, 0.0f);
        hit.Dir = glm::vec3(0.0f, -1.0f, 0.0f);
        hit.Entity = (std::uint32_t)plate;
        hit.Point = glm::vec3(1.0f, 0.0f, 2.0f);
        fx.Hit(world, hit);
        CHECK(fx.Holes() == 1);
        CHECK(world.Registry.storage<entt::entity>().size() == entities);
        int filled = 0;
        for (auto [e, d] : world.Registry.view<DecalComponent>().each())
            if (!d.AssetPath.empty()) {
                ++filled;
                CHECK(glm::length(glm::vec3(world.ComposeWorldTransform(e)[3]) - hit.Point) < 1e-4f);
            }
        CHECK(filled == 1);
        for (int i = 0; i < ShotImpacts::kMaxHoles + 20; ++i) {
            hit.Point = glm::vec3((float)(i % 40) * 0.1f, 0.0f, 0.0f);
            fx.Hit(world, hit);
        }
        CHECK(fx.Holes() == ShotImpacts::kMaxHoles);
        CHECK(world.Registry.storage<entt::entity>().size() == entities);
        fx.Clear(world);
        CHECK(world.Registry.view<DecalComponent>().size() == 0);
    }
    // Cases: past the soft cap the oldest unseen case of the kind is thrown again; one in view is never taken.
    {
        const std::string rel = ProjectPaths::Resolve("assets/Test/UVTransform/uv_transform_quad.gltf");
        if (!std::filesystem::exists(std::filesystem::u8path(rel))) {
            UnitTestSupport::Skip("no test model (assets/Test/UVTransform)");
        } else {
            const auto mesh = Model::ImportDeferred(rel, ModelImportSettings{});
            World world;
            ShellCasings cs;
            cs.Config().Gravity = 0.0f; // they stay where they are thrown
            Camera cam;
            cam.Position = glm::vec3(0.0f, 1.7f, 0.0f);
            cam.Yaw = 90.0f; // looking away from them (+Z)
            const glm::vec3 player(0.0f, 1.7f, 0.0f);
            CasingSpawn s;
            s.Position = glm::vec3(0.0f, 1.7f, -3.0f);
            auto shot = [&] {
                cs.Spawn(world, mesh, nullptr, s);
                cs.Update(world, 0.016f, cam, player);
            };
            auto casings = [&] {
                std::vector<entt::entity> v;
                for (auto e : world.Registry.view<RenderableComponent>()) v.push_back(e);
                std::sort(v.begin(), v.end());
                return v;
            };
            const int cap = cs.Config().SoftCap;
            for (int i = 0; i < cap + 10; ++i) shot();
            CHECK(cs.Count() == cap);
            const std::vector<entt::entity> pool = casings();
            CHECK((int)pool.size() == cap);
            for (int i = 0; i < 300; ++i) shot();
            CHECK(cs.Count() == cap && cs.SpawnedTotal() == (std::uint64_t)(cap + 310));
            CHECK(casings() == pool); // 300 more shots, no entity made or destroyed
            // Now in view: the pile grows past the soft cap, nothing the player can see is taken.
            cam.Yaw = -90.0f;
            cs.Update(world, 0.016f, cam, player);
            for (int i = 0; i < 12; ++i) shot();
            CHECK(cs.Count() == cap + 12 && (int)casings().size() == cap + 12);
            cs.Clear(world);
            CHECK(casings().empty());
        }
    }
    // Muzzle sprites: never more than the storage made at Load.
    {
        MuzzleFxAsset a;
        MuzzleFxAsset::Burst smoke;
        smoke.Shade = MuzzleFxAsset::Burst::Look::Smoke;
        smoke.Local = false;
        smoke.Count = 4;
        smoke.Life = 100.0f;
        a.Bursts = {smoke};
        MuzzleFx fx;
        fx.Load(a, nullptr);
        for (int i = 0; i < 100; ++i) fx.Fire(glm::mat4(1.0f));
        CHECK(fx.Live() == 96);
    }
    // The pending lists a weapon hands out keep their storage.
    {
        std::vector<int> list;
        list.reserve(8);
        const int* data = list.data();
        for (int i = 0; i < 5; ++i) list.push_back(i);
        int sum = 0;
        for (int v : Drained<int>(list)) sum += v;
        CHECK(sum == 10 && list.empty() && list.capacity() == 8 && list.data() == data);
    }
}

// Casings: both guns' eject blocks load (the AK's one a shot, the 870's on pump_back, their old values) and survive a
// round trip, a bad one is refused; the lifetime rules: a case far behind and out of sight goes, one in view stays
// however far; past the soft cap the oldest unseen go first, past the hard cap the oldest even in view; the view test.
void TestShellCasings() {
    if (GunsAbsent()) return;
    for (const char* file : {"weapons/aks74u.weapon.json", "weapons/remington870.weapon.json", "weapons/revolver38.weapon.json",
                             "weapons/makarov.weapon.json"}) {
        FirstPersonWeapon gun;
        std::string why;
        CHECK(gun.Load(file, why));
        const WeaponEject& e = gun.Definition().Eject;
        CHECK(e.Enabled && !e.Model.empty() && std::filesystem::exists(ProjectPaths::Resolve(e.Model) + ".meta"));
        CHECK(e.Material.empty() || std::filesystem::exists(ProjectPaths::Resolve(e.Material)));
        WeaponDefinition back;
        CHECK(WeaponDefinition::FromJsonString(gun.Definition().ToJsonString(), back, why));
        CHECK(back.Eject.On == e.On && back.Eject.Bone == e.Bone && back.Eject.Origin == e.Origin && back.Eject.Speed == e.Speed);
    }
    {
        FirstPersonWeapon ak, pump;
        std::string why;
        CHECK(ak.Load("weapons/aks74u.weapon.json", why) && pump.Load("weapons/remington870.weapon.json", why));
        CHECK(ak.Definition().Eject.On == "shot" && Near(ak.Definition().Eject.Speed, 4.5f) && Near(ak.Definition().Eject.Spin, 30.0f));
        CHECK(pump.Definition().Eject.On == "pump_back" && pump.Definition().Eject.Bone == "Main" && Near(pump.Definition().Eject.Speed, 2.5f));
        std::string text = ak.Definition().ToJsonString();
        const size_t at = text.find("\"speed\": 4.5");
        CHECK(at != std::string::npos);
        if (at != std::string::npos) {
            text.replace(at, 12, "\"speed\": 99.0");
            WeaponDefinition bad;
            CHECK(!WeaponDefinition::FromJsonString(text, bad, why) && why.find("eject.speed") != std::string::npos);
        }
    }

    ShellCasings::Settings s;
    s.DespawnDistance = 10.0f;
    s.SoftCap = 3;
    s.HardCap = 5;
    std::vector<ShellCasings::LifeInput> c(4);
    for (int i = 0; i < 4; ++i) c[(size_t)i].Order = (std::uint64_t)i, c[(size_t)i].Position = glm::vec3(1.0f, 0.0f, 0.0f);
    c[0].Position = glm::vec3(20.0f, 0.0f, 0.0f), c[0].Seen = false; // far, unseen: goes
    c[1].Position = glm::vec3(30.0f, 0.0f, 0.0f), c[1].Seen = true;  // far, seen: stays
    CHECK(ShellCasings::PickRemovals(c, glm::vec3(0.0f), s) == std::vector<int>{0});
    c[0].Position = glm::vec3(1.0f, 0.0f, 0.0f), c[0].Seen = true;
    c[2].Seen = false; // 4 > soft cap 3: the oldest unseen (2) goes, not the older seen ones
    CHECK(ShellCasings::PickRemovals(c, glm::vec3(0.0f), s) == std::vector<int>{2});
    std::vector<ShellCasings::LifeInput> many(7);
    for (int i = 0; i < 7; ++i) many[(size_t)i].Order = (std::uint64_t)(10 - i); // all seen; index 6 the oldest
    const std::vector<int> gone = ShellCasings::PickRemovals(many, glm::vec3(0.0f), s);
    CHECK(gone.size() == 2 && gone[0] == 5 && gone[1] == 6); // down to the hard cap, oldest first

    const glm::vec3 eye(0.0f), front(0.0f, 0.0f, -1.0f), right(1.0f, 0.0f, 0.0f), up(0.0f, 1.0f, 0.0f);
    CHECK(ShellCasings::InView(eye, front, right, up, 60.0f, 1.78f, glm::vec3(0.0f, 0.0f, -5.0f), 0.01f));
    CHECK(!ShellCasings::InView(eye, front, right, up, 60.0f, 1.78f, glm::vec3(0.0f, 0.0f, 5.0f), 0.01f));  // behind
    CHECK(!ShellCasings::InView(eye, front, right, up, 60.0f, 1.78f, glm::vec3(0.0f, 4.0f, -5.0f), 0.01f)); // above the top
    CHECK(ShellCasings::InView(eye, front, right, up, 60.0f, 1.78f, glm::vec3(0.0f, 2.9f, -5.0f), 0.05f));
}

// Sway and breathing: both guns' .sway files load (the old blocks); the breath is the old curve (0.12 degrees of pitch at
// a quarter breath); a turn moves the gun and it settles back once the turn stops; the sights up make all of it smaller;
// sprinting winds the breath and it recovers; a bad file is refused.
// The view's own motion (Game/ViewMotion.h): still, nothing; the view follows an action's gun by its share, overshoots a
// sudden stop a little and settles, caps, and eases back when the action ends; a strafe leans into it; speeding up tips
// the view up, slowing tips it down; each planted foot rolls it that way; a fall's landing dips it by its speed, capped;
// off, it all eases back to rest.
void TestViewMotion() {
    const float dt = 1.0f / 60.0f;
    auto run = [&](ViewMotion& m, int frames, auto&& step) { for (int i = 0; i < frames; ++i) step(m, i); };
    auto deg = [](const CameraEffectPose& p) { return glm::degrees(glm::angle(p.Rotation)); };
    {
        ViewMotion m;
        ViewMotionLocomotion lm;
        lm.Dt = dt;
        ViewMotionAction am;
        am.Dt = dt;
        run(m, 120, [&](ViewMotion& v, int) { v.UpdateLocomotion(lm); v.UpdateAction(am); });
        CHECK(deg(m.Locomotion()) < 1e-4f && deg(m.Action()) < 1e-4f && glm::length(m.Locomotion().Position) < 1e-6f);
    }
    {   // The gun moved 10 cm right and turned 20 degrees about the view's axis: the view looks a share of the way right
        // and rolls a share of the turn.
        ViewMotion m;
        const ViewMotionTuning& t = m.Tuning;
        ViewMotionAction am;
        am.Dt = dt;
        am.Weight = 1.0f;
        am.Move = glm::vec3(0.1f, 0.0f, 0.0f);
        am.Turn = glm::angleAxis(glm::radians(20.0f), glm::vec3(0.0f, 0.0f, 1.0f));
        const auto soft = [&](float d, int i) { return t.ActionMax[i] * std::tanh(d / t.ActionMax[i]); }; // the soft limit
        const float yawRaw = glm::degrees(std::atan2(-0.1f, t.ActionDepth)) * t.ActionLookShare;
        const float yaw = soft(yawRaw, 1);
        const float roll = soft(20.0f * t.ActionTurnShare, 2);
        float peak = 0.0f;
        run(m, 90, [&](ViewMotion& v, int) { v.UpdateAction(am); peak = std::min(peak, v.ActionDegrees().y); });
        std::printf("[UnitTest]   view motion: gun 10 cm right -> yaw %.2f deg (target %.2f, peak %.2f), roll %.2f\n",
                    m.ActionDegrees().y, yaw, peak, m.ActionDegrees().z);
        CHECK(Near(m.ActionDegrees().y, yaw, 0.02f) && Near(m.ActionDegrees().z, roll, 0.02f) && std::fabs(m.ActionDegrees().x) < 0.02f);
        CHECK(peak < yaw * 1.03f && peak > yaw * 1.3f); // a little past it, then back
        am.Weight = 0.0f;
        run(m, 120, [&](ViewMotion& v, int) { v.UpdateAction(am); });
        CHECK(glm::length(m.ActionDegrees()) < 0.01f);
        // Capped (softly: never past ActionMax), and less of it with the sights up, at ActionAimScale; a draw at half.
        am.Weight = 1.0f;
        am.Move = glm::vec3(0.0f, -20.0f, 0.0f);
        run(m, 120, [&](ViewMotion& v, int) { v.UpdateAction(am); });
        CHECK(m.ActionDegrees().x < 0.0f && m.ActionDegrees().x > -t.ActionMax.x && Near(m.ActionDegrees().x, -t.ActionMax.x, 0.1f));
        am.Share = 0.5f;
        run(m, 120, [&](ViewMotion& v, int) { v.UpdateAction(am); });
        CHECK(Near(m.ActionDegrees().x, -0.5f * t.ActionMax.x, 0.06f));
        am.Share = 1.0f;
        am.Move = glm::vec3(0.1f, 0.0f, 0.0f);
        am.Turn = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
        am.Aim = 1.0f;
        run(m, 120, [&](ViewMotion& v, int) { v.UpdateAction(am); });
        CHECK(Near(m.ActionDegrees().y, soft(yawRaw * t.ActionAimScale, 1), 0.02f));
        am.On = false;
        run(m, 120, [&](ViewMotion& v, int) { v.UpdateAction(am); });
        CHECK(glm::length(m.ActionDegrees()) < 0.01f);
    }
    {   // Strafing right at the run's speed: the right side down by StrafeRoll (no stride: the roll is the lean alone).
        ViewMotion m;
        ViewMotionLocomotion lm;
        lm.Dt = dt;
        lm.Forward = glm::vec3(0.0f, 0.0f, -1.0f);
        lm.Velocity = glm::vec3(m.Tuning.RunSpeed, 0.0f, 0.0f); // forward -Z: right is +X
        run(m, 120, [&](ViewMotion& v, int) { v.UpdateLocomotion(lm); });
        CHECK(Near(m.LocomotionDegrees().z, -m.Tuning.StrafeRoll, 0.02f));
        // Off: back to rest.
        lm.On = false;
        run(m, 120, [&](ViewMotion& v, int) { v.UpdateLocomotion(lm); });
        CHECK(std::fabs(m.LocomotionDegrees().z) < 0.01f);
    }
    {   // Speeding up forward tips the view up; stopping tips it down; both capped.
        ViewMotion m;
        ViewMotionLocomotion lm;
        lm.Dt = dt;
        float up = 0.0f, down = 0.0f;
        run(m, 90, [&](ViewMotion& v, int i) {
            lm.Velocity = glm::vec3(0.0f, 0.0f, -std::min(4.5f, 4.5f * i / 18.0f));
            v.UpdateLocomotion(lm);
            up = std::max(up, v.LocomotionDegrees().x);
        });
        run(m, 90, [&](ViewMotion& v, int i) {
            lm.Velocity = glm::vec3(0.0f, 0.0f, -std::max(0.0f, 4.5f - 4.5f * i / 18.0f));
            v.UpdateLocomotion(lm);
            down = std::min(down, v.LocomotionDegrees().x);
        });
        std::printf("[UnitTest]   view motion: start nod %+.2f deg, stop nod %+.2f deg\n", up, down);
        CHECK(up > 0.5f && up <= m.Tuning.NodMax * 1.1f && down < -0.5f && down >= -m.Tuning.NodMax * 1.1f);
    }
    {   // Walking: the roll onto each planted foot, StrideRollWalk at the walk's speed, right foot down StridePeak after.
        ViewMotion m;
        ViewMotionLocomotion lm;
        lm.Dt = dt;
        lm.Velocity = glm::vec3(0.0f, 0.0f, -m.Tuning.WalkSpeed);
        lm.StrideRate = 60.0f / 70.0f;
        float lo = 0.0f, hi = 0.0f, phaseAtLo = 0.0f;
        run(m, 240, [&](ViewMotion& v, int i) {
            lm.StridePhase = std::fmod(i / 70.0f, 1.0f);
            v.UpdateLocomotion(lm);
            if (i > 120 && v.LocomotionDegrees().z < lo) lo = v.LocomotionDegrees().z, phaseAtLo = lm.StridePhase;
            if (i > 120) hi = std::max(hi, v.LocomotionDegrees().z);
        });
        CHECK(Near(lo, -m.Tuning.StrideRollWalk, 0.02f) && Near(hi, m.Tuning.StrideRollWalk, 0.02f));
        CHECK(Near(phaseAtLo, m.Tuning.StridePeak, 0.03f));
        // The stride dropping out (a stop, a transition clip) and coming back at another phase: no pop.
        float step = 0.0f, last = m.LocomotionDegrees().z;
        run(m, 120, [&](ViewMotion& v, int i) {
            lm.StridePhase = i < 40 ? -1.0f : std::fmod(0.6f + i / 70.0f, 1.0f);
            v.UpdateLocomotion(lm);
            step = std::max(step, std::fabs(v.LocomotionDegrees().z - last));
            last = v.LocomotionDegrees().z;
        });
        CHECK(step < 0.06f);
    }
    {   // An action cut off at full turn (a fire, a switch): let go of over ActionRelease, no frame-to-frame jump.
        ViewMotion m;
        ViewMotionAction am;
        am.Dt = dt;
        am.Weight = 1.0f;
        am.Move = glm::vec3(0.0f, -0.2f, 0.0f);
        run(m, 90, [&](ViewMotion& v, int) { v.UpdateAction(am); });
        const float held = m.ActionDegrees().x;
        am.Weight = 0.0f;
        float step = 0.0f, last = held;
        run(m, 120, [&](ViewMotion& v, int) {
            v.UpdateAction(am);
            step = std::max(step, std::fabs(v.ActionDegrees().x - last));
            last = v.ActionDegrees().x;
        });
        std::printf("[UnitTest]   view motion: an action cut off at %.2f deg: largest step %.3f deg a frame\n", held, step);
        CHECK(std::fabs(held) > 1.0f && step < std::fabs(held) * 0.12f && std::fabs(last) < 0.02f);
    }
    {   // The same at any frame rate: an action held at a turn, then the next one (the other way) fading in over 0.12 s.
        float at[3];
        int k = 0;
        for (const int fps : {30, 60, 240}) {
            const float step = 1.0f / static_cast<float>(fps);
            ViewMotion m;
            ViewMotionAction am;
            am.Dt = step;
            am.Weight = 1.0f;
            am.Move = glm::vec3(0.0f, -0.2f, 0.0f);
            for (int i = 0; i < fps; ++i) m.UpdateAction(am);
            am.Move = glm::vec3(0.0f, 0.2f, 0.0f);
            for (int i = 0; i < fps / 10; ++i) { // 0.1 s into the fade
                am.Weight = std::min(1.0f, static_cast<float>(i + 1) * step / 0.12f);
                m.UpdateAction(am);
            }
            at[k++] = m.ActionTarget().x; // what the spring chases (its output also carries the frame's own sampling)
        }
        std::printf("[UnitTest]   view motion: 0.1 s into a fade, target %.3f / %.3f / %.3f deg at 30 / 60 / 240 fps\n",
                    at[0], at[1], at[2]);
        CHECK(Near(at[0], at[2], 0.02f) && Near(at[1], at[2], 0.02f));
    }
    {   // Landing from 8 m/s: the dip peaks near (8 - LandMinSpeed) * LandDipPerSpeed, then settles; from a step down
        // (1.5 m/s) nothing.
        for (const float fall : {8.0f, 1.5f, 30.0f}) {
            ViewMotion m;
            ViewMotionLocomotion lm;
            lm.Dt = dt;
            lm.Grounded = false;
            lm.Velocity = glm::vec3(0.0f, -fall, 0.0f);
            run(m, 10, [&](ViewMotion& v, int) { v.UpdateLocomotion(lm); });
            lm.Grounded = true;
            lm.Velocity = glm::vec3(0.0f);
            float dip = 0.0f, nod = 0.0f, firstStep = -1.0f, peakAt = 0.0f, last = 0.0f, step = 0.0f;
            run(m, 90, [&](ViewMotion& v, int i) {
                v.UpdateLocomotion(lm);
                if (firstStep < 0.0f) firstStep = std::fabs(v.LocomotionDegrees().x);
                step = std::max(step, std::fabs(v.LocomotionDegrees().x - last));
                last = v.LocomotionDegrees().x;
                if (v.LandDip() > dip) dip = v.LandDip(), peakAt = (i + 1) * dt;
                nod = std::min(nod, v.LocomotionDegrees().x);
            });
            // Starts from rest (not fastest on the first frame), down over about a tenth of a second.
            if (dip > 0.0f) {
                std::printf("[UnitTest]   view motion: landing at %.1f m/s, first frame %.2f deg, largest step %.2f deg, peak at %.0f ms\n",
                            fall, firstStep, step, peakAt * 1000.0f);
                CHECK(firstStep < step * 0.5f && peakAt > 0.07f && peakAt < 0.16f);
            }
            const ViewMotionTuning& t = m.Tuning;
            const float want = std::min(std::max(0.0f, fall - t.LandMinSpeed) * t.LandDipPerSpeed, t.LandDipMax);
            std::printf("[UnitTest]   view motion: landing at %.1f m/s, dip %.1f mm (want %.1f), nod %.2f deg\n", fall,
                        dip * 1000.0f, want * 1000.0f, nod);
            CHECK(Near(dip, want, 0.15f * want + 1e-4f));
            CHECK(-nod <= t.LandNodMax * 1.05f);
            CHECK(std::fabs(m.LandDip()) < 0.002f); // settled within 1.5 s
            CHECK(m.Locomotion().Position.y <= 1e-6f || fall < t.LandMinSpeed);
        }
    }
}

void TestSwayAndBreath() {
    if (GunsAbsent()) return;
    for (const char* file : {"weapons/aks74u.weapon.json", "weapons/remington870.weapon.json", "weapons/revolver38.weapon.json",
                             "weapons/makarov.weapon.json"}) {
        FirstPersonWeapon gun;
        std::string why;
        CHECK(gun.Load(file, why));
        CHECK(gun.HasSway());
        WeaponSwayAsset a;
        CHECK(WeaponSwayAsset::LoadFile(ProjectPaths::Resolve(gun.Definition().Feel.Sway), a, &why));
        CHECK(a.SwayEnabled && a.Breath.Enabled && Near(a.Breath.Period, 4.0f) && Near(a.Breath.AdsScale, 0.35f));
        CHECK(Near(a.Breath.Pitch.Evaluate(0.25f), 0.12f) && Near(a.Breath.PositionY.Evaluate(0.25f), 0.0006f));

        WeaponSwayAsset still = a;
        still.Breath.Enabled = false; // the sway alone
        WeaponSway hip, ads;
        float peakHip = 0.0f, peakAds = 0.0f, lagHip = 0.0f;
        for (int i = 0; i < 20; ++i) { // 45 degrees right in a quarter second, then a twelfth of a second to land
            const glm::vec2 look(0.0f, i < 15 ? 3.0f : 0.0f);
            hip.Update(still, glm::vec2(0.0f), look, 0.0f, false, 1.0f / 60.0f);
            ads.Update(still, glm::vec2(0.0f), look, 1.0f, false, 1.0f / 60.0f);
            peakHip = std::max(peakHip, glm::degrees(glm::angle(hip.Rotation())));
            peakAds = std::max(peakAds, glm::degrees(glm::angle(ads.Rotation())));
            lagHip = std::max(lagHip, glm::length(hip.Position()));
        }
        std::printf("[UnitTest]   sway: %s, a 180 deg/s turn: %.2f deg and %.1f mm at the hip, %.2f deg in the sights (inputGain %.1f)\n",
                    file, peakHip, lagHip * 1000.0f, peakAds, a.Aim.InputGain);
        // It reads: a few degrees and about a centimetre on a quick turn (the old port's 1 deg and 3 mm didn't), capped.
        CHECK(peakHip > 2.5f && peakHip < 8.0f && lagHip > 0.006f && lagHip < 0.025f);
        CHECK(peakAds < peakHip * 0.7f);
        for (int i = 0; i < 180; ++i) hip.Update(still, glm::vec2(0.0f), glm::vec2(0.0f), 0.0f, false, 1.0f / 60.0f);
        CHECK(glm::degrees(glm::angle(hip.Rotation())) < 0.05f && glm::length(hip.Position()) < 0.0002f); // settled

        WeaponSway breath;
        float peak = 0.0f;
        for (int i = 0; i < 240; ++i) breath.Update(a, glm::vec2(0.0f), glm::vec2(0.0f), 0.0f, false, 1.0f / 60.0f), peak = std::max(peak, glm::length(breath.Position()));
        CHECK(peak > 0.0002f && peak < 0.003f); // under 3 mm: small
        for (int i = 0; i < 240; ++i) breath.Update(a, glm::vec2(0.0f, 1.0f), glm::vec2(0.0f), 0.0f, true, 1.0f / 60.0f);
        CHECK(breath.Exertion() > 0.99f);
        for (int i = 0; i < 300; ++i) breath.Update(a, glm::vec2(0.0f), glm::vec2(0.0f), 0.0f, false, 1.0f / 60.0f);
        CHECK(breath.Exertion() < 0.01f);
    }
    WeaponSwayAsset bad;
    std::string why;
    CHECK(!WeaponSwayAsset::FromJsonString("{\"version\": 1, \"breath\": {\"period\": 0}}", bad, &why) && why.find("period") != std::string::npos);
    CHECK(!WeaponSwayAsset::FromJsonString("{\"version\": 2}", bad, &why));
    CHECK(!WeaponSwayAsset::FromJsonString("{\"version\": 1, \"sway\": {\"aimingSway\": {\"inputGain\": -1}}}", bad, &why) &&
          why.find("inputGain") != std::string::npos);
}

// The sights' zoom: the AK 1.3x over 0.18 s and the 870 1.2x over 0.13 s (their old values); full zoom narrows the view's
// width by exactly that and slows the mouse by as much; the spring is ~98% there at its time, never overshoots, and a
// release mid-way turns round smoothly.
void TestAimZoom() {
    if (GunsAbsent()) return;
    FirstPersonWeapon ak, pump;
    std::string why;
    CHECK(ak.Load("weapons/aks74u.weapon.json", why) && pump.Load("weapons/remington870.weapon.json", why));
    CHECK(Near(ak.Definition().FirstPerson.AimZoom, 1.3f) && Near(ak.Definition().FirstPerson.AimZoomTime, 0.18f));
    CHECK(Near(pump.Definition().FirstPerson.AimZoom, 1.2f) && Near(pump.Definition().FirstPerson.AimZoomTime, 0.13f));
    const float base = 58.7155f; // 90 degrees across at 16:9
    const float zoomed = WeaponZoomedFov(base, 1.3f, 1.0f);
    CHECK(Near(std::tan(glm::radians(base) * 0.5f) / std::tan(glm::radians(zoomed) * 0.5f), 1.3f, 1e-4f));
    CHECK(Near(WeaponZoomedFov(base, 1.3f, 0.0f), base) && WeaponZoomedFov(base, 1.3f, 0.5f) < base && WeaponZoomedFov(base, 1.3f, 0.5f) > zoomed);
    CHECK(Near(ak.FovScale(base), 1.0f) && Near(ak.LookScale(base), 1.0f)); // at the hip
    float z = 0.0f, rate = 0.0f, prev = 0.0f;
    bool monotonic = true;
    for (int i = 0; i < 11; ++i) { // 0.18 s at 60 fps (and a little)
        WeaponZoomSpring(z, rate, 1.0f, 0.18f, 1.0f / 60.0f);
        monotonic = monotonic && z >= prev;
        prev = z;
    }
    CHECK(monotonic && z > 0.95f && z <= 1.0f);
    z = 0.5f, rate = 4.0f; // half way in, still opening: let go
    WeaponZoomSpring(z, rate, 0.0f, 0.18f, 1.0f / 60.0f);
    CHECK(z > 0.5f && z < 0.6f); // it carries on a little, then turns round
    for (int i = 0; i < 60; ++i) WeaponZoomSpring(z, rate, 0.0f, 0.18f, 1.0f / 60.0f);
    CHECK(z < 0.001f);
    WeaponZoomSpring(z, rate, 1.0f, 0.0f, 1.0f / 60.0f);
    CHECK(z == 1.0f && rate == 0.0f); // no time: straight there
}

// The .38: a revolver on the pistol rules (fire.cylinder: no magazine bone; mag_out / mag_in are the crane), the shot on
// the press with the clip started at its hammer fall (the trigger pull skipped), six rounds and no chamber, and the
// cylinder dump: the eject block's six chambers, the live rounds' own model, kept through a round trip.
void TestRevolver38() {
    if (GunsAbsent()) return;
    FirstPersonWeapon gun;
    std::string why;
    CHECK(gun.Load("weapons/revolver38.weapon.json", why));
    const WeaponDefinition& d = gun.Definition();
    CHECK(d.Class == WeaponClass::Pistol && d.Fire.Cylinder && !d.Fire.Chamber && d.Fire.Magazine == 6 && d.MagazineBone.empty());
    CHECK(d.Eject.On == "mag_out" && d.Eject.Origins.size() == 6 && !d.Eject.LiveModel.empty() && d.Eject.LiveModel != d.Eject.Model);
    CHECK(std::filesystem::exists(ProjectPaths::Resolve(d.Eject.LiveModel) + ".meta"));
    CHECK(Near(d.FirstPerson.AimZoom, 1.2f) && Near(d.FirstPerson.AimZoomTime, 0.13f));
    CHECK(gun.HasRecoil() && gun.HasShake() && gun.HasMuzzleFx() && gun.HasSway());
    WeaponDefinition back;
    CHECK(WeaponDefinition::FromJsonString(d.ToJsonString(), back, why));
    CHECK(back.Fire.Cylinder && back.Eject.LiveModel == d.Eject.LiveModel && back.Eject.Origins == d.Eject.Origins);
    {   // Without the cylinder it is a pistol missing its magazine bone; live rounds need chambers and an event.
        std::string text = d.ToJsonString();
        const size_t at = text.find("\"cylinder\": true");
        CHECK(at != std::string::npos);
        if (at != std::string::npos) {
            text.replace(at, 16, "\"cylinder\": false");
            WeaponDefinition bad;
            CHECK(!WeaponDefinition::FromJsonString(text, bad, why) && why.find("magazineBone") != std::string::npos);
        }
        text = d.ToJsonString();
        const size_t on = text.find("\"on\": \"mag_out\"");
        CHECK(on != std::string::npos);
        if (on != std::string::npos) {
            text.replace(on, 15, "\"on\": \"shot\"");
            WeaponDefinition bad;
            CHECK(!WeaponDefinition::FromJsonString(text, bad, why) && why.find("liveModel") != std::string::npos);
        }
    }
    {   // The fire clip starts at its shot (the hammer falls on the press) and runs to its end over the action.
        const WeaponAction* fire = d.FindAction("fire");
        CHECK(fire && fire->FindEvent("shot") && fire->FindEvent("shot")->Time == 0.0f);
        WeaponTimeWarp w;
        CHECK(fire && WeaponTimeWarp::Build(fire->Duration, fire->Events, fire->FirstPerson.Timing.Length, fire->FirstPerson.Timing.Events, w, &why));
        CHECK(Near(w.ClipTime(0.0f), 0.1167f, 1e-4f) && Near(w.ClipTime(fire->Duration), 0.7667f, 1e-4f));
        CHECK(Near(w.ClipTime(fire->Duration * 0.5f), (0.1167f + 0.7667f) * 0.5f, 1e-3f));
    }
    {   // Six shots then dry; the reload swings the crane out (mag_out), then the rounds go in one at a time: each
        // round_in adds exactly one, in order, and the crane closes (mag_in) on six.
        WeaponController c;
        c.Reset(d, false);
        CHECK(c.Ammo().Total() == 6);
        int shots = 0;
        for (int i = 0; i < 200 && shots < 8; ++i) {
            WeaponInput in;
            in.FirePressed = in.FireHeld = (i % 25) == 0;
            c.Update(1.0f / 60.0f, in);
            shots += c.ShotsThisStep();
        }
        CHECK(shots == 6 && c.Ammo().Total() == 0);
        CHECK(c.TryStart(c.ReloadAction()));
        float out = -1.0f, closed = -1.0f, t = 0.0f;
        int rounds = 0;
        bool oneEach = true;
        for (int i = 0; i < 60 * 11; ++i) {
            c.Update(1.0f / 60.0f, WeaponInput{});
            t += 1.0f / 60.0f;
            for (const WeaponEventRecord& e : c.Events()) {
                if (e.Event == "mag_out" && out < 0.0f) out = t;
                if (e.Event == "round_in") oneEach = oneEach && e.AmmoAfter == ++rounds;
                if (e.Event == "mag_in" && closed < 0.0f) closed = t;
            }
        }
        CHECK(out > 0.9f && out < 1.05f && closed > 9.0f && closed < 9.25f);
        CHECK(rounds == 6 && oneEach && c.Ammo().Total() == 6);
        // Cut off halfway (the third round in), it keeps what went in; the next reload dumps them and loads six.
        c.Reset(d, false);
        for (int i = 0; i < 200; ++i) {
            WeaponInput in;
            in.FirePressed = in.FireHeld = (i % 25) == 0;
            c.Update(1.0f / 60.0f, in);
        }
        CHECK(c.TryStart(c.ReloadAction()));
        for (int i = 0; i < 300; ++i) c.Update(1.0f / 60.0f, WeaponInput{}); // 5.0 s: past the third round (4.8)
        CHECK(c.Ammo().Total() == 3);
        c.HolsterForSwitch();
        for (int i = 0; i < 60; ++i) c.Update(1.0f / 60.0f, WeaponInput{});
        CHECK(c.Ammo().Total() == 3);
    }
}

// The Makarov: a magazine pistol (eight in the magazine and one chambered, the magazine bone carried by the left hand),
// the shot on the press with its clip started at the hammer fall, the last round's own weapon clip (the slide locked
// back), which only the fire may have; empty, the reload is the empty one and its chamber event racks a round.
void TestWhoseKick() {
    if (GunsAbsent()) return;
    const char* guns[4] = {"aks74u", "remington870", "revolver38", "makarov"};
    for (const char* name : guns) {
        FirstPersonWeapon gun;
        std::string why;
        CHECK(gun.Load(std::string("weapons/") + name + ".weapon.json", why));
        const WeaponDefinition& d = gun.Definition();
        const bool pistol = std::string(name) == "revolver38" || std::string(name) == "makarov";
        // The old rule: the rifle and the shotgun kick by the solver alone; the pistols play the clip from the hip.
        CHECK(gun.HasRecoil() && d.FirstPerson.HipFireClip == pistol);
        CHECK(!WeaponFireClipShown(d, true, true));
        CHECK(WeaponFireClipShown(d, true, false) == pistol);
        CHECK(WeaponFireClipShown(d, false, true) && WeaponFireClipShown(d, false, false)); // no recoil file: the clip
        CHECK(d.Fire.CycleDelay == (std::string(name) == "remington870" ? 0.12f : 0.0f));
        WeaponDefinition back;
        CHECK(WeaponDefinition::FromJsonString(d.ToJsonString(), back, why));
        CHECK(back.FirstPerson.HipFireClip == d.FirstPerson.HipFireClip && back.Fire.CycleDelay == d.Fire.CycleDelay);
    }
    {   // A cycle delay is a pump gun's only.
        FirstPersonWeapon ak;
        std::string why;
        CHECK(ak.Load("weapons/aks74u.weapon.json", why));
        std::string text = ak.Definition().ToJsonString();
        const size_t at = text.find("\"rpm\"");
        CHECK(at != std::string::npos);
        if (at != std::string::npos) {
            text.insert(at, "\"cycleDelay\": 0.1, ");
            WeaponDefinition bad;
            CHECK(!WeaponDefinition::FromJsonString(text, bad, why) && why.find("cycleDelay") != std::string::npos);
        }
    }
    {   // The 870: the pump starts 0.12 s after the shot (it waited out the 0.7 s fire before), and the next shot follows it.
        FirstPersonWeapon gun;
        std::string why;
        CHECK(gun.Load("weapons/remington870.weapon.json", why));
        WeaponController c;
        c.Reset(gun.Definition(), false);
        const float dt = 1.0f / 120.0f;
        float t = 0.0f, pumpAt = -1.0f, pumpEnd = -1.0f;
        int shots = 0;
        for (int i = 0; i < 240; ++i) {
            WeaponInput in;
            in.FirePressed = in.FireHeld = i == 0;
            c.Update(dt, in);
            shots += c.ShotsThisStep();
            t = c.ShotsThisStep() > 0 ? 0.0f : t + dt; // from the shot (it goes off at the step's end)
            if (pumpAt < 0.0f && c.Timeline().Is("pump")) pumpAt = t;
            if (pumpAt >= 0.0f && pumpEnd < 0.0f && !c.Timeline().Playing()) pumpEnd = t;
        }
        CHECK(shots == 1 && c.Ammo().Chambered);
        CHECK(pumpAt >= 0.12f - 1e-4f && pumpAt <= 0.12f + dt + 1e-4f);
        const WeaponAction* pump = gun.Definition().FindAction("pump");
        CHECK(pump && pumpEnd > 0.0f && Near(pumpEnd, 0.12f + pump->Duration, dt + 1e-4f));
    }
}

void TestMakarov() {
    if (GunsAbsent()) return;
    FirstPersonWeapon gun;
    std::string why;
    CHECK(gun.Load("weapons/makarov.weapon.json", why));
    const WeaponDefinition& d = gun.Definition();
    CHECK(d.Class == WeaponClass::Pistol && !d.Fire.Cylinder && d.Fire.Chamber && d.Fire.Magazine == 8);
    CHECK(d.MagazineBone == "Magazine_Full" && d.Fire.Modes == std::vector<WeaponFireMode>{WeaponFireMode::Semi});
    CHECK(gun.HasRecoil() && gun.HasShake() && gun.HasMuzzleFx() && gun.HasSway());
    const WeaponAction* fire = d.FindAction("fire");
    CHECK(fire && !fire->FirstPerson.LastShotWeapon.empty() && fire->FirstPerson.LastShotWeapon != fire->FirstPerson.Weapon);
    CHECK(fire && std::filesystem::exists(ProjectPaths::Resolve(fire->FirstPerson.LastShotWeapon) + ".meta"));
    WeaponDefinition back;
    CHECK(WeaponDefinition::FromJsonString(d.ToJsonString(), back, why));
    CHECK(back.FindAction("fire") && fire && back.FindAction("fire")->FirstPerson.LastShotWeapon == fire->FirstPerson.LastShotWeapon);
    {   // A last shot on any other action is refused.
        std::string text = d.ToJsonString();
        const size_t at = text.find("\"weapon\": \"assets/Weapons/MakarovPM/Weapon/MakarovPM_A_W_Reload.fbx\"");
        CHECK(at != std::string::npos);
        if (at != std::string::npos) {
            text.insert(at, "\"lastShotWeapon\": \"assets/Weapons/MakarovPM/Weapon/MakarovPM_A_W_LastShot.fbx\", ");
            WeaponDefinition bad;
            CHECK(!WeaponDefinition::FromJsonString(text, bad, why) && why.find("lastShotWeapon") != std::string::npos);
        }
    }
    {   // The fire clip starts at its shot (the hammer falls on the press) and runs to its end over the action.
        CHECK(fire && fire->FindEvent("shot") && fire->FindEvent("shot")->Time == 0.0f);
        WeaponTimeWarp w;
        CHECK(fire && WeaponTimeWarp::Build(fire->Duration, fire->Events, fire->FirstPerson.Timing.Length, fire->FirstPerson.Timing.Events, w, &why));
        CHECK(fire && Near(w.ClipTime(0.0f), 0.0333f, 1e-4f) && Near(w.ClipTime(fire->Duration), 0.5667f, 1e-4f));
    }
    {   // Nine shots then dry; empty, the reload is the empty one: the magazine out and in, then the slide racks a round.
        WeaponController c;
        c.Reset(d, false);
        CHECK(c.Ammo().Total() == 9);
        int shots = 0;
        for (int i = 0; i < 400 && shots < 12; ++i) {
            WeaponInput in;
            in.FirePressed = in.FireHeld = (i % 40) == 0;
            c.Update(1.0f / 60.0f, in);
            shots += c.ShotsThisStep();
        }
        CHECK(shots == 9 && c.Ammo().Total() == 0);
        CHECK(c.ReloadAction() == "empty_reload");
        CHECK(c.TryStart(c.ReloadAction()));
        float out = -1.0f, chamber = -1.0f, t = 0.0f;
        for (int i = 0; i < 60 * 5; ++i) {
            c.Update(1.0f / 60.0f, WeaponInput{});
            t += 1.0f / 60.0f;
            for (const WeaponEventRecord& e : c.Events()) {
                if (e.Event == "mag_out" && out < 0.0f) out = t;
                if (e.Event == "chamber" && chamber < 0.0f) chamber = t;
            }
        }
        CHECK(out > 0.65f && out < 0.75f && chamber > 3.0f && chamber < 3.1f);
        CHECK(c.Ammo().Chambered && c.Ammo().Total() == 8); // a full magazine, one of it racked into the chamber
        c.SetAmmo({3, true});
        CHECK(c.ReloadAction() == "tac_reload");
    }
}

// The hands on the gun: an arm whose hand is welded to the gun socket in each of two poses drifts off it when the poses
// blend joint by joint (the arm's chain and the socket's are separate branches); the lock puts it back exactly, at the
// weld's turn too.
void TestHandsLockToGun() {
    const std::vector<int> parents = {-1, 0, 0, 2, 3}; // root; the gun socket; shoulder, elbow, hand
    std::vector<LocalTRS> bind(5);
    bind[2].T = glm::vec3(0.2f, 1.4f, 0.0f);
    bind[3].T = glm::vec3(0.3f, 0.0f, 0.0f);
    bind[3].R = glm::angleAxis(glm::radians(-40.0f), glm::vec3(0, 1, 0)); // a bent elbow: the pole
    bind[4].T = glm::vec3(0.28f, 0.0f, 0.0f);
    const glm::mat4 grip = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.02f, 0.05f)) *
                           glm::mat4_cast(glm::angleAxis(glm::radians(25.0f), glm::normalize(glm::vec3(1, 1, 0))));
    std::vector<glm::mat4> g;
    std::vector<LocalTRS> a = bind, b = bind;
    a[1].T = glm::vec3(0.1f, 1.2f, -0.4f);
    a[1].R = glm::angleAxis(glm::radians(10.0f), glm::vec3(0, 1, 0));
    b[1].T = glm::vec3(-0.05f, 1.05f, -0.25f);
    b[1].R = glm::angleAxis(glm::radians(-60.0f), glm::vec3(1, 0, 0)) * glm::angleAxis(glm::radians(30.0f), glm::vec3(0, 0, 1));
    float after = 1.0f;
    WeaponLockHand(a, parents, g, 1, 2, 3, 4, grip, &after); // each pose welded, as the clips are
    CHECK(after < 1e-4f);
    WeaponLockHand(b, parents, g, 1, 2, 3, 4, grip, &after);
    CHECK(after < 1e-4f);
    const auto near = [](const glm::mat4& x, const glm::mat4& y) {
        float d = glm::length(glm::vec3(x[3]) - glm::vec3(y[3]));
        for (int c = 0; c < 3; ++c) d = std::max(d, glm::length(glm::normalize(glm::vec3(x[c])) - glm::normalize(glm::vec3(y[c]))));
        return d;
    };
    CHECK(near(WeaponHandInSocket(a, parents, 1, 4), grip) < 1e-4f && near(WeaponHandInSocket(b, parents, 1, 4), grip) < 1e-4f);
    std::vector<LocalTRS> mid = a; // half way, joint by joint
    for (size_t i = 0; i < mid.size(); ++i) {
        mid[i].T = glm::mix(a[i].T, b[i].T, 0.5f);
        mid[i].R = glm::slerp(a[i].R, b[i].R, 0.5f);
    }
    const float drift = WeaponLockHand(mid, parents, g, 1, 2, 3, 4, grip, &after);
    CHECK(drift > 0.005f); // off the gun by more than 5 mm before
    CHECK(after < 1e-4f && near(WeaponHandInSocket(mid, parents, 1, 4), grip) < 1e-3f); // on it after, turned as welded
    CHECK(glm::length(mid[1].T - glm::mix(a[1].T, b[1].T, 0.5f)) < 1e-6f); // the gun itself not moved
}

// A tracer flies as its round: the drag a 5.45 round has (k ~1.3e-3 /m), slowing it as a drag-only flight does and
// dropping it under gravity; one that struck something ends there and is gone a trail later; one that struck nothing
// flies until the world stops it (the ray) or it burns out; the streak is never thinner than its angle floor; the data
// parses and round-trips, and the shipped guns carry their rounds' numbers.
// The flashlight rides low and right of the eyes but aims in at what the crosshair is on: its beam's centre crosses the
// view's line at the hit, near or far (eased there, not snapped); nothing in range -> its far distance. It comes up over a
// few frames rather than popping, and dies the same way.
void TestFlashlightAim() {
    Camera cam;
    cam.Position = glm::vec3(0.0f, 1.7f, 0.0f);
    cam.Yaw = -90.0f; // -Z
    cam.Pitch = 0.0f;
    const auto missAt = [&](const Flashlight& f, float d) { // how far the beam's centre passes from the view's line at d
        const glm::vec3 onView = cam.Position + cam.Front() * d;
        const glm::vec3 to = onView - f.Position;
        const float along = glm::dot(to, f.Aim);
        return glm::length(f.Position + f.Aim * along - onView);
    };
    Flashlight f;
    f.On = true;
    f.Update(cam, 0.0f, 1.5f); // placed: straight onto a wall 1.5 m off
    CHECK(missAt(f, 1.5f) < 0.002f);
    CHECK(glm::length(f.Position - cam.Position) > 0.15f); // still held off the eyes
    CHECK(f.Brightness() == 1.0f);
    // The crosshair runs off the wall onto nothing: the beam eases out to the far distance, not in one frame.
    f.Update(cam, 1.0f / 60.0f, -1.0f);
    CHECK(f.Converge > 1.5f && f.Converge < f.ConvergeMax);
    for (int i = 0; i < 120; ++i) f.Update(cam, 1.0f / 60.0f, -1.0f);
    CHECK(Near(f.Converge, f.ConvergeMax, 0.05f) && missAt(f, f.ConvergeMax) < 0.01f);
    // Something right in the face: no nearer than ConvergeMin (it would swing across the face).
    for (int i = 0; i < 120; ++i) f.Update(cam, 1.0f / 60.0f, 0.1f);
    CHECK(Near(f.Converge, f.ConvergeMin, 0.01f));
    // Off: it dies over a few frames; on again: it comes up over a few.
    f.Toggle();
    f.Update(cam, 1.0f / 60.0f, 2.0f);
    CHECK(f.Lit() && f.Brightness() < 1.0f);
    for (int i = 0; i < 6; ++i) f.Update(cam, 1.0f / 60.0f, 2.0f);
    CHECK(!f.Lit());
    f.Toggle();
    f.Update(cam, 1.0f / 60.0f, 2.0f);
    CHECK(f.Lit() && f.Brightness() < 0.5f);
    for (int i = 0; i < 6; ++i) f.Update(cam, 1.0f / 60.0f, 2.0f);
    CHECK(f.Brightness() == 1.0f);
}

void TestTracers() {
    WeaponBallistics b;
    b.Velocity = 735.0f;
    b.MassGrams = 3.4f;
    b.DiameterMm = 5.6f;
    b.DragCoefficient = 0.29f;
    const float k = b.DragPerMetre();
    CHECK(k > 1.2e-3f && k < 1.4e-3f);
    // Fired level along +X: x(t) = ln(1 + k v0 t) / k (drag alone), the drop a little under g t^2 / 2 (drag damps it).
    glm::vec3 pos(0.0f), vel(b.Velocity, 0.0f, 0.0f);
    Tracers::Step(pos, vel, k, 0.3f);
    const float x = std::log(1.0f + k * b.Velocity * 0.3f) / k;
    CHECK(std::abs(pos.x - x) < 0.01f * x);
    const float drop = 0.5f * Tracers::kGravity * 0.09f;
    CHECK(-pos.y > 0.75f * drop && -pos.y < drop);
    CHECK(vel.x < b.Velocity * 0.8f && vel.x > b.Velocity * 0.7f); // ~25% of its speed gone in 200 m

    FxSpriteRenderer& r = Renderer::Get().Fx();
    WeaponTracer look;
    look.Trail = 0.02f;
    Tracers t;
    // Struck something 30 m off: half a frame out at once, there in ~43 ms, gone a trail later.
    const glm::vec3 end(0.0f, 0.0f, -30.0f);
    t.Fire(look, b, glm::vec3(0.0f), end, &end, false, 0.5f / 60.0f);
    t.Fire(look, b, glm::vec3(0.0f), glm::vec3(0.0f, 0.0f, -0.01f), nullptr); // a muzzle against a wall: none
    CHECK(t.Live() == 1);
    r.BeginFrame();
    t.Submit(r);
    CHECK(r.Queued() == 2 && r.Queue()[1].Axis == glm::vec3(0.0f)); // the streak out of the muzzle, and the head's glow
    CHECK(Near(glm::length(r.Queue()[0].Axis) * r.Queue()[0].Size, 735.0f * 0.5f / 60.0f, 0.2f));
    for (int i = 0; i < 2; ++i) t.Update(1.0f / 60.0f);
    CHECK(t.Live() == 1);
    for (int i = 0; i < 2; ++i) t.Update(1.0f / 60.0f);
    CHECK(t.Live() == 0);
    // Into the sky at 30 degrees, nothing struck: still flying (and higher) at 2 s, out at its burn time.
    const glm::vec3 up(0.0f, std::sin(glm::radians(30.0f)), -std::cos(glm::radians(30.0f)));
    t.Fire(look, b, glm::vec3(0.0f), up * 100.0f, nullptr);
    for (int i = 0; i < 120; ++i) t.Update(1.0f / 60.0f);
    CHECK(t.Live() == 1);
    r.BeginFrame();
    const glm::vec3 eye(0.0f);
    t.Submit(r, &eye);
    CHECK(r.Queued() >= 2);
    const FxSpriteRenderer::Sprite& head = r.Queue().back();
    CHECK(head.Pos.y > 50.0f && glm::length(head.Pos) > 400.0f);
    // Seen at any distance: the renderer drops neither for distance nor for size (it used to past 150 m, and the streak's
    // own width floor read as too small to draw, so a round into the sky went out long before its burn time).
    for (const FxSpriteRenderer::Sprite& q : r.Queue()) CHECK(q.Distant);
    CHECK(look.BurnTime >= 10.0f);
    CHECK(Near(r.Queue()[0].Size, glm::length(r.Queue()[0].Pos) * look.MinAngle, 0.01f)); // as wide as its floor, far off
    // Still up there just before its burn time (long enough to watch it fall), out just after.
    const int burnFrames = (int)std::ceil(look.BurnTime * 60.0f);
    for (int i = 120; i < burnFrames - 2; ++i) t.Update(1.0f / 60.0f);
    CHECK(t.Live() == 1);
    for (int i = 0; i < 3; ++i) t.Update(1.0f / 60.0f);
    CHECK(t.Live() == 0);
    // ... and the world stops one: a wall 50 m down the line.
    t.Fire(look, b, glm::vec3(0.0f), glm::vec3(0.0f, 0.0f, -100.0f), nullptr);
    bool stopped = false;
    const Tracers::Raycast wall = [&](const glm::vec3& a, const glm::vec3& c, glm::vec3& hit) {
        if (!(a.z > -50.0f && c.z <= -50.0f)) return false;
        hit = glm::mix(a, c, (a.z + 50.0f) / (a.z - c.z));
        stopped = true;
        return true;
    };
    for (int i = 0; i < 10; ++i) t.Update(1.0f / 60.0f, wall);
    CHECK(stopped && t.Live() == 0);
    // Off: nothing. Past kMax: the oldest go.
    look.Enabled = false;
    t.Fire(look, b, glm::vec3(0.0f), end, &end);
    CHECK(t.Live() == 0);
    for (int i = 0; i < Tracers::kMax + 10; ++i) t.Fire(WeaponTracer{}, b, glm::vec3(0.0f), end, &end);
    CHECK(t.Live() == Tracers::kMax);
    r.BeginFrame();

    // The guns' rounds, parsed and written back.
    if (GunsAbsent()) return;
    FirstPersonWeapon ak, mak, r38, shotgun;
    std::string why;
    CHECK(ak.Load("weapons/aks74u.weapon.json", why) && mak.Load("weapons/makarov.weapon.json", why) &&
          r38.Load("weapons/revolver38.weapon.json", why) && shotgun.Load("weapons/remington870.weapon.json", why));
    CHECK(Near(ak.Definition().Fire.Ballistics.Velocity, 735.0f) && Near(mak.Definition().Fire.Ballistics.Velocity, 315.0f) &&
          Near(r38.Definition().Fire.Ballistics.Velocity, 240.0f) && Near(shotgun.Definition().Fire.Ballistics.Velocity, 400.0f));
    CHECK(shotgun.Definition().Fire.Ballistics.DragPerMetre() > ak.Definition().Fire.Ballistics.DragPerMetre()); // a ball
    WeaponDefinition d = shotgun.Definition();
    d.Fire.Tracer.BurnTime = 2.0f;
    d.Fire.Tracer.Color = glm::vec3(1.0f, 0.5f, 0.2f);
    d.Fire.Ballistics.DragCoefficient = 0.5f;
    WeaponDefinition back;
    CHECK(WeaponDefinition::FromJsonString(d.ToJsonString(), back, why));
    CHECK(back.Fire.Tracer.BurnTime == 2.0f && back.Fire.Tracer.Color == glm::vec3(1.0f, 0.5f, 0.2f) && back.Fire.Tracer.Enabled);
    CHECK(back.Fire.Ballistics.DragCoefficient == 0.5f && Near(back.Fire.Ballistics.Velocity, 400.0f));
}

// The AK and the .38 carry their suppressors (the shipped files): the attachment parses and saves, the toggle puts it on
// and off, and the shot's sound follows it.
void TestSuppressors() {
    if (GunsAbsent()) return;
    for (const char* name : {"aks74u", "revolver38"}) {
        FirstPersonWeapon gun;
        std::string why;
        CHECK(gun.Load(std::string("weapons/") + name + ".weapon.json", why));
        const WeaponDefinition& d = gun.Definition();
        const WeaponAttachment* a = d.FindAttachmentInSlot("muzzle");
        CHECK(a != nullptr);
        if (!a) continue;
        CHECK(!a->Models.empty() && !a->Bone.empty() && a->Exit.z > 0.05f && a->ShotSound == "shot.suppressed");
        // Its own muzzle effects: smoke out of the can, no flash and no light.
        MuzzleFxAsset can;
        CHECK(MuzzleFxAsset::LoadFile(ProjectPaths::Resolve(a->MuzzleFx), can, &why) && can.Flash.Intensity == 0.0f && !can.Bursts.empty());
        for (const MuzzleFxAsset::Burst& b : can.Bursts) CHECK(b.Shade == MuzzleFxAsset::Burst::Look::Smoke);
        WeaponDefinition back;
        CHECK(WeaponDefinition::FromJsonString(d.ToJsonString(), back, why));
        CHECK(back.Attachments.size() == d.Attachments.size() && back.Attachments[0].Mount.Position == a->Mount.Position &&
              back.Attachments[0].Exit == a->Exit && back.Attachments[0].HideBones == a->HideBones &&
              back.Attachments[0].MuzzleFx == a->MuzzleFx);
        CHECK(gun.Fitted() == -1 && gun.ShotSound().empty());
        CHECK(gun.ToggleSlot("muzzle") && gun.Fitted() == 0 && gun.ShotSound() == "shot.suppressed");
        CHECK(gun.ToggleSlot("muzzle") && gun.Fitted() == -1 && gun.ShotSound().empty());
        CHECK(!gun.ToggleSlot("optic"));
    }
    // The 870 and the Makarov have none.
    for (const char* name : {"remington870", "makarov"}) {
        FirstPersonWeapon gun;
        std::string why;
        CHECK(gun.Load(std::string("weapons/") + name + ".weapon.json", why) && gun.Definition().Attachments.empty());
        CHECK(!gun.ToggleSlot("muzzle") && gun.Fitted() == -1);
    }
}

void RegisterGunFeelTests(UnitTestSupport::TestList& tests) {
    tests.emplace_back("Gun feel: the flashlight's beam lands on the crosshair, near or far, and ramps on and off", TestFlashlightAim);
    tests.emplace_back("Gun feel: tracers fly as their rounds (drag, drop, struck, the sky, burn-out, the guns' ammunition)", TestTracers);
    tests.emplace_back("Gun feel: the hands lock to the gun (a blended pose drifts off it; the lock puts each hand back)", TestHandsLockToGun);
    tests.emplace_back("Gun feel: whose kick a round is (solver-only rifle and shotgun, the pistols' hip clip), the 870's pump 0.12 s after the shot", TestWhoseKick);
    tests.emplace_back("Gun feel: the Makarov (magazine and chamber, the shot on the press, the slide's last shot, the empty reload)", TestMakarov);
    tests.emplace_back("Gun feel: the .38 (cylinder, the shot on the press, the six-round dump with live rounds)", TestRevolver38);
    tests.emplace_back("Gun feel: the sights' zoom (old magnification and time, the mouse slowed by as much, the spring)", TestAimZoom);
    tests.emplace_back("Gun feel: sway and breathing (files, the breath curve, turn and settle, sights calmer, winded)", TestSwayAndBreath);
    tests.emplace_back("View motion: an action's gun followed, strafe lean, start / stop nod, stride roll, landing dip", TestViewMotion);
    tests.emplace_back("Gun feel: casings (eject blocks, lifetime rules, the view test)", TestShellCasings);
    tests.emplace_back("Gun feel: pooled effects (the holes and the cases are moved, not made, once the pools are full)", TestPooledEffects);
    tests.emplace_back("Gun feel: impacts (surfaces, the procedural hole, bursts by surface and pellet, hole decals and their cap)", TestShotImpacts);
    tests.emplace_back("Gun feel: the old framing (hip hold off the head bone, the gun's own 50-degree FOV, its stretch)", TestOldFraming);
    tests.emplace_back("Gun feel: pellets (inside the cone, spread over it), the shipped push and damage numbers", TestPelletsAndDamage);
    tests.emplace_back("Gun feel: the AK and .38 suppressors (parse and save, on and off, the suppressed shot)", TestSuppressors);
    tests.emplace_back("Gun feel: recoil solver (kick targets, aim scales, auto loop, smoothing, noise, progression, sway)", TestRecoilAnimationPort);
    tests.emplace_back("Gun feel: recoil camera climb (smoothing, recovery, pull-down compensation, unscaled aimed)", TestUnityControllerRecoil);
    tests.emplace_back("Gun feel: the shipped guns load their recoil files", TestShippedWeaponsLoadTheirRecoil);
    tests.emplace_back("Gun feel: a semi round's view climb peaks, then settles at once (not after the fire cycle)", TestSemiClimbSettles);
    tests.emplace_back("Gun feel: camera shake (per-axis curves, aimed and third-person scales, on the camera and off)", TestCameraShake);
    tests.emplace_back("Gun feel: muzzle flash, smoke and light (files, lifetimes, following the muzzle, the light's fade)", TestMuzzleFx);
}
