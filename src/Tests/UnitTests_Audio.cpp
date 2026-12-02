#include "UnitTestSupport.h"

#include "../Game/Audio/AmbienceBed.h"
#include "../Game/Audio/FoleyAudio.h"
#include "../Game/Audio/EnvironmentProbe.h"
#include "../Game/Audio/ImpactAudio.h"
#include "../Audio/AudioEngine.h"
#include "../Audio/Convolution.h"
#include "../Audio/ConvolutionReverb.h"
#include "../Audio/LoudnessMeter.h"
#include "../Audio/MasterLimiter.h"
#include "../Game/Audio/ReverbZones.h"
#include "../Game/Audio/WeaponAudio.h"
#include "../App/PlayAssetsWarmup.h"
#include "../Game/ComponentRegistry.h"
#include "../Game/Components.h"
#include "World.h"
#include "AssetLibrary.h"
#include "SceneSerializer.h"
#include "Paths.h"

#include <json.hpp>

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <limits>
#include <chrono>
#include <cstdio>
#include <set>
#include <thread>

// Unit tests for the engine audio wiring (Game/Audio: SoundSet playback rules, weapon audio profiles, foley, the manifest).

namespace {

// The Forest scene's Foley Audio Surface Table (project/scenes/Forest.json); keep the two in step.
constexpr const char* kForestSurfaceTable =
    "concrete=rock,stone,walkway;wood=log,stump,porch,stair;gravel=grass,forest,moss,leaf,litter,soil,dirt,mud,ground,gravel,driveway;"
    "wood=wood,plank,floor,parquet;metal=metal,steel,iron,grate;glass=glass;carpet=carpet,rug;"
    "water=water,puddle;concrete=concrete,asphalt,tile,sand";

// Records every voice instead of playing it; a voice plays until Age() runs its life out or it is stopped.
struct FakeBackend : SoundBackend {
    struct V {
        SoundVoice Voice;
        bool Playing = true;
        float Volume = 0.0f;
        float Life = 1e9f;
    };
    std::vector<V> Voices;
    std::vector<std::pair<AudioEngine::SoundHandle, float>> Occlusion; // every SetOcclusion
    AudioEngine::ReverbSpec LastReverb;
    int ReverbCalls = 0;
    float LastGain = 1.0f;
    AudioEngine::ReverbSpec LastRemote;
    int RemoteCalls = 0;
    bool RemoteActive = false;
    std::vector<std::pair<AudioEngine::SoundHandle, int>> SendBus;
    std::vector<std::pair<AudioEngine::SoundHandle, glm::vec3>> Positions;
    void SetOcclusion(AudioEngine::SoundHandle h, float hz, float gain) override { Occlusion.push_back({h, hz}); LastGain = gain; }
    void SetVoicePosition(AudioEngine::SoundHandle h, const glm::vec3& p) override { Positions.push_back({h, p}); }
    void SetReverbSendBus(AudioEngine::SoundHandle h, int bus) override { SendBus.push_back({h, bus}); }
    void SetReverb(const AudioEngine::ReverbSpec& p, int bus) override {
        if (bus == 1) { LastRemote = p; ++RemoteCalls; }
        else { LastReverb = p; ++ReverbCalls; }
    }
    void SetReverbBusActive(int bus, bool active) override { if (bus == 1) RemoteActive = active; }
    float DefaultLife = 1e9f;
    AudioEngine::SoundHandle Start(const SoundVoice& v) override {
        V x;
        x.Voice = v;
        x.Volume = v.Volume;
        x.Life = DefaultLife;
        Voices.push_back(x);
        return (AudioEngine::SoundHandle)Voices.size();
    }
    void Stop(AudioEngine::SoundHandle h) override {
        if (h >= 1 && h <= Voices.size()) Voices[h - 1].Playing = false;
    }
    void SetVolume(AudioEngine::SoundHandle h, float v) override {
        if (h >= 1 && h <= Voices.size()) Voices[h - 1].Volume = v;
    }
    std::vector<std::pair<AudioEngine::SoundHandle, float>> Ducks; // every SetDuck
    void SetDuck(AudioEngine::SoundHandle h, float gain, float) override { Ducks.push_back({h, gain}); }
    bool IsPlaying(AudioEngine::SoundHandle h) override { return h >= 1 && h <= Voices.size() && Voices[h - 1].Playing; }
    void Age(float dt) {
        for (V& v : Voices)
            if (v.Playing && (v.Life -= dt) <= 0.0f) v.Playing = false;
    }
    int Live() const { return (int)std::count_if(Voices.begin(), Voices.end(), [](const V& v) { return v.Playing; }); }
    int Started(const std::string& file) const {
        return (int)std::count_if(Voices.begin(), Voices.end(), [&](const V& v) { return v.Voice.File == file; });
    }
};

SoundSet MakeSet(const char* key, std::vector<std::string> files, int maxVoices = 8, float fade = 0.0f) {
    SoundSet s;
    s.Key = key;
    s.Files = std::move(files);
    s.MaxVoices = maxVoices;
    s.StealFadeTime = fade;
    return s;
}

void TestSoundSetRoundRobinNeverRepeats() {
    FakeBackend be;
    SoundPlayer player(&be);
    player.Seed(7u);
    const SoundSet three = MakeSet("t.rr3", {"a.wav", "b.wav", "c.wav"}, 0);
    std::string last;
    std::set<std::string> seen;
    bool repeated = false;
    for (int i = 0; i < 300; ++i) {
        const SoundPlayer::Played p = player.Play(three, {});
        if (p.File == last) repeated = true;
        last = p.File;
        seen.insert(p.File);
    }
    CHECK(!repeated);
    CHECK(seen.size() == 3); // every variant gets used
    // Two variants must strictly alternate.
    const SoundSet two = MakeSet("t.rr2", {"x.wav", "y.wav"}, 0);
    std::string prev = player.Play(two, {}).File;
    bool alternates = true;
    for (int i = 0; i < 50; ++i) {
        const std::string f = player.Play(two, {}).File;
        if (f == prev) alternates = false;
        prev = f;
    }
    CHECK(alternates);
    // A single file just plays; round robin off may repeat.
    SoundSet one = MakeSet("t.rr1", {"only.wav"}, 0);
    CHECK(player.Play(one, {}).File == "only.wav" && player.Play(one, {}).File == "only.wav");
    SoundSet free = MakeSet("t.rrfree", {"p.wav", "q.wav"}, 0);
    free.NoImmediateRepeat = false;
    int repeats = 0;
    std::string f0;
    for (int i = 0; i < 200; ++i) {
        const std::string f = player.Play(free, {}).File;
        if (f == f0) ++repeats;
        f0 = f;
    }
    CHECK(repeats > 0);
    // Each set has its own round robin: interleaving two sets doesn't break either.
    const SoundSet other = MakeSet("t.other", {"u.wav", "v.wav", "w.wav"}, 0);
    last.clear();
    repeated = false;
    for (int i = 0; i < 100; ++i) {
        player.Play(other, {});
        const std::string f = player.Play(three, {}).File;
        if (f == last) repeated = true;
        last = f;
    }
    CHECK(!repeated);
}

void TestSoundSetStealOldest() {
    FakeBackend be;
    SoundPlayer player(&be);
    const SoundSet cut = MakeSet("t.steal", {"a.wav", "b.wav"}, 3, 0.0f);
    std::vector<AudioEngine::SoundHandle> handles;
    for (int i = 0; i < 5; ++i) handles.push_back(player.Play(cut, {}).Handle);
    CHECK(player.Voices("t.steal") == 3);
    CHECK(be.Live() == 3);
    // The two oldest were the ones that went.
    CHECK(!be.IsPlaying(handles[0]) && !be.IsPlaying(handles[1]));
    CHECK(be.IsPlaying(handles[2]) && be.IsPlaying(handles[3]) && be.IsPlaying(handles[4]));
    // Another pool is untouched.
    const SoundSet other = MakeSet("t.steal2", {"c.wav"}, 3, 0.0f);
    player.Play(other, {});
    CHECK(player.Voices("t.steal") == 3 && player.Voices("t.steal2") == 1);

    // With a fade the stolen voice rings on while it fades, then goes; it no longer counts toward the cap.
    FakeBackend be2;
    SoundPlayer p2(&be2);
    const SoundSet fade = MakeSet("t.fade", {"a.wav", "b.wav"}, 2, 0.2f);
    const AudioEngine::SoundHandle first = p2.Play(fade, {}).Handle;
    p2.Play(fade, {});
    p2.Play(fade, {}); // steals `first`
    CHECK(p2.Voices("t.fade") == 2);
    CHECK(p2.AudibleVoices("t.fade") == 3);
    CHECK(be2.IsPlaying(first));
    p2.Update(0.1f);
    CHECK(be2.IsPlaying(first) && be2.Voices[first - 1].Volume < 0.75f && be2.Voices[first - 1].Volume > 0.25f); // half faded
    p2.Update(0.15f);
    CHECK(!be2.IsPlaying(first));
    CHECK(p2.AudibleVoices("t.fade") == 2);
    // Finished voices are forgotten, so the cap never counts the dead.
    be2.DefaultLife = 0.05f;
    SoundPlayer p3(&be2);
    const SoundSet quick = MakeSet("t.quick", {"a.wav"}, 1, 0.0f);
    const AudioEngine::SoundHandle h1 = p3.Play(quick, {}).Handle;
    be2.Age(0.1f);
    const AudioEngine::SoundHandle h2 = p3.Play(quick, {}).Handle;
    CHECK(h1 != h2 && !be2.IsPlaying(h1) && be2.IsPlaying(h2));
}

void TestSoundSetJitterPitchAndRequest() {
    FakeBackend be;
    SoundPlayer player(&be);
    player.Seed(99u);
    SoundSet s = MakeSet("t.jit", {"a.wav"}, 0);
    s.Volume = 0.5f;
    s.VolumeJitterDb = 3.0f;
    s.PitchMin = 0.9f;
    s.PitchMax = 1.1f;
    s.Bus = AudioEngine::Bus::UI;
    float minV = 9.0f, maxV = 0.0f, minP = 9.0f, maxP = 0.0f;
    for (int i = 0; i < 200; ++i) {
        SoundPlayer::Request r;
        r.Gain = 2.0f;
        const SoundPlayer::Played p = player.Play(s, r);
        minV = std::min(minV, p.Volume);
        maxV = std::max(maxV, p.Volume);
        minP = std::min(minP, p.Pitch);
        maxP = std::max(maxP, p.Pitch);
    }
    const float lo = 1.0f * std::pow(10.0f, -3.0f / 20.0f), hi = 1.0f * std::pow(10.0f, 3.0f / 20.0f);
    CHECK(minV >= lo - 1e-4f && maxV <= hi + 1e-4f);
    CHECK(maxV - minV > 0.2f); // it really jitters
    CHECK(minP >= 0.9f - 1e-4f && maxP <= 1.1f + 1e-4f && maxP - minP > 0.1f);
    CHECK(be.Voices.back().Voice.Bus == AudioEngine::Bus::UI);
    // 3D requests carry the position and the set's range.
    SoundSet spatial = MakeSet("t.3d", {"a.wav"}, 0);
    spatial.MinDistance = 3.0f;
    spatial.MaxDistance = 77.0f;
    SoundPlayer::Request r3;
    r3.At2D = false;
    r3.Position = glm::vec3(1.0f, 2.0f, 3.0f);
    player.Play(spatial, r3);
    const SoundVoice& v = be.Voices.back().Voice;
    CHECK(v.Spatial && v.Position == r3.Position && v.MinDistance == 3.0f && v.MaxDistance == 77.0f);
    player.Play(spatial, {});
    CHECK(!be.Voices.back().Voice.Spatial);
    // A set with no files starts nothing but still reports the play to the log.
    int logged = 0;
    player.SetLog([&](double, const std::string& key, const std::string& file, int, const SoundPlayer::Request&, float, float, const SoundVoice*) {
        if (key == "t.empty" && file.empty()) ++logged;
    });
    const size_t before = be.Voices.size();
    const SoundPlayer::Played none = player.Play(MakeSet("t.empty", {}), {});
    CHECK(!none.Started && be.Voices.size() == before && logged == 1);
}

void TestSoundSetJsonRoundTrip() {
    SoundSet s = MakeSet("snd.test.x", {"assets/a.wav", "assets/b.wav"}, 5, 0.07f);
    s.Volume = 0.6f;
    s.VolumeJitterDb = 2.0f;
    s.PitchMin = 0.8f;
    s.PitchMax = 1.3f;
    s.Bus = AudioEngine::Bus::Ambient;
    s.MinDistance = 4.0f;
    s.MaxDistance = 55.0f;
    s.Rolloff = AudioEngine::Rolloff::Linear;
    s.NoImmediateRepeat = false;
    s.Loop = true;
    const SoundSet back = SoundSet::FromJson("snd.test.x", s.ToJson());
    CHECK(back.Files == s.Files && back.Volume == s.Volume && back.VolumeJitterDb == s.VolumeJitterDb);
    CHECK(back.PitchMin == s.PitchMin && back.PitchMax == s.PitchMax && back.Bus == s.Bus);
    CHECK(back.MinDistance == s.MinDistance && back.MaxDistance == s.MaxDistance && back.Rolloff == s.Rolloff);
    CHECK(!back.NoImmediateRepeat && back.MaxVoices == 5 && back.StealFadeTime == s.StealFadeTime && back.Loop);
    // Every rolloff survives the trip (Exponential used to come back Logarithmic).
    for (AudioEngine::Rolloff r : {AudioEngine::Rolloff::Linear, AudioEngine::Rolloff::Logarithmic, AudioEngine::Rolloff::Exponential}) {
        SoundSet x = s;
        x.Rolloff = r;
        CHECK(SoundSet::FromJson("snd.test.x", x.ToJson()).Rolloff == r);
    }
    // A partial json only overrides what it names.
    const SoundSet part = SoundSet::FromJson("k", R"({"volume":0.25})", s);
    CHECK(part.Volume == 0.25f && part.Files == s.Files && part.MaxVoices == 5);
}

void TestDistanceBlendWeights() {
    const WeaponAudioProfile ak = WeaponAudioProfile::Default("ak");
    // Close: full to 18 m, gone by 43 m, linear between.
    CHECK(ak.Close.Curve.Weight(0.0f) == 1.0f && ak.Close.Curve.Weight(18.0f) == 1.0f);
    CHECK(std::fabs(ak.Close.Curve.Weight(30.5f) - 0.5f) < 1e-4f);
    CHECK(ak.Close.Curve.Weight(43.0f) == 0.0f && ak.Close.Curve.Weight(500.0f) == 0.0f);
    // Far: a tenth up close (it is the field's echo), full past the crack.
    CHECK(std::fabs(ak.Far.Curve.Weight(5.0f) - 0.1f) < 1e-4f);
    CHECK(std::fabs(ak.Far.Curve.Weight(30.5f) - 0.55f) < 1e-4f);
    CHECK(std::fabs(ak.Far.Curve.Weight(100.0f) - 1.0f) < 1e-4f);
    // The tail never drops out; the sub carries further than the mech.
    CHECK(ak.Tail.Curve.Weight(200.0f) > 0.5f);
    CHECK(ak.Sub.Curve.Weight(40.0f) > ak.Mech.Curve.Weight(40.0f));

    // Through Shot(): a soldier's rifle.
    FakeBackend be;
    WeaponAudio& wa = WeaponAudio::Get();
    wa.StartForTest("", &be);
    wa.Profile("ak")->Close.Set.Files = {"test/fire_close.wav"};
    wa.Profile("ak")->Far.Set.Files = {"test/fire_far.wav"};
    wa.SetListener(glm::vec3(0.0f));
    auto volumeOf = [&](const char* file) {
        float v = -1.0f;
        for (const auto& x : be.Voices)
            if (x.Voice.File == file) v = x.Voice.Volume;
        return v;
    };
    wa.Shot("ak", glm::vec3(10.0f, 0.0f, 0.0f), false);
    CHECK(volumeOf("test/fire_close.wav") > 0.7f); // the crack, full (+-1 dB)
    CHECK(volumeOf("test/fire_far.wav") > 0.05f && volumeOf("test/fire_far.wav") < 0.15f);
    be.Voices.clear();
    wa.Update(1.0f); // a new burst
    wa.Shot("ak", glm::vec3(70.0f, 0.0f, 0.0f), false);
    CHECK(volumeOf("test/fire_close.wav") < 0.0f); // no crack at 70 m
    CHECK(volumeOf("test/fire_far.wav") > 0.7f);
    CHECK(be.Voices.back().Voice.Spatial);
    be.Voices.clear();
    // The player's own gun: 2D, no distant layer, at the player gain.
    wa.Shot("ak", glm::vec3(0.0f), true);
    CHECK(be.Voices.size() == 1 && !be.Voices[0].Voice.Spatial && be.Voices[0].Voice.Volume < 0.75f * 1.13f + 1e-3f && be.Voices[0].Voice.Volume > 0.75f * 0.88f);
    wa.Stop();
}

void TestAutofireVoiceCap() {
    FakeBackend be;
    be.DefaultLife = 1.5f; // a tail rings 1.5 s
    WeaponAudio& wa = WeaponAudio::Get();
    wa.StartForTest("", &be);
    WeaponAudioProfile* p = wa.Profile("ak");
    CHECK(p != nullptr);
    p->Tail.Every = 1; // (the decimation has its own test)
    p->Tail.Set.Files = {"tail_1.wav", "tail_2.wav"};
    p->Mech.Set.Files = {"mech_1.wav"};
    p->Sub.Set.Files = {"sub_1.wav"};
    const std::string tailKey = p->Tail.Set.Key;
    int peakTail = 0, peakAudible = 0, peakClose = 0;
    float peakTailGain = 0.0f;
    // 900 rpm for six seconds: 90 shots, every 1/15 s.
    const float dt = 1.0f / 15.0f;
    for (int i = 0; i < 90; ++i) {
        wa.Shot("ak", glm::vec3(0.0f), true);
        wa.Update(dt);
        be.Age(dt);
        peakTail = std::max(peakTail, wa.Player().Voices(tailKey));
        peakAudible = std::max(peakAudible, wa.Player().AudibleVoices(tailKey));
        peakClose = std::max(peakClose, wa.Player().Voices(p->Close.Set.Key));
        float sum = 0.0f;
        for (const auto& v : be.Voices)
            if (v.Playing && (v.Voice.File == "tail_1.wav" || v.Voice.File == "tail_2.wav")) sum += v.Volume;
        peakTailGain = std::max(peakTailGain, sum);
    }
    CHECK(peakTail <= p->Tail.Set.MaxVoices); // the cap holds ...
    CHECK(peakTail == p->Tail.Set.MaxVoices); // ... and is reached: the test really overlapped them
    CHECK(peakAudible <= p->Tail.Set.MaxVoices + 4); // stolen ones are fading out, a few at most
    CHECK(peakClose <= p->Close.Set.MaxVoices);
    // Ducking: three tails at full gain would be 3 x the player gain; the tail ducking keeps them under that (with the stolen ones
    // still fading out).
    CHECK(peakTailGain < 0.75f * 3.0f * 0.9f);
    // Every shot played its short layers: close, mech and sub, none dropped by the cap (steal, not refuse).
    CHECK(be.Started("mech_1.wav") == 90 && be.Started("sub_1.wav") == 90);
    // A minimum tail interval spaces them: 10 shots in 0.5 s with 0.25 s between tails = 2-3 tails.
    be.Voices.clear();
    p->TailMinInterval = 0.25f;
    wa.Update(1.0f);
    for (int i = 0; i < 10; ++i) {
        wa.Shot("ak", glm::vec3(0.0f), true);
        wa.Update(0.05f);
    }
    const int tails = be.Started("tail_1.wav") + be.Started("tail_2.wav");
    CHECK(tails >= 2 && tails <= 3);
    wa.Stop();
}

void TestAnimEventPlaysItsSet() {
    FakeBackend be;
    WeaponAudio& wa = WeaponAudio::Get();
    wa.StartForTest("", &be);
    WeaponAudioProfile* ak = wa.Profile("ak");
    WeaponAudioProfile* sg = wa.Profile("870");
    CHECK(ak && sg);
    ak->Events["mag_out"] = MakeSet("snd.ak.mag_out", {"assets/ak_magout_1.wav"});
    sg->Events["pump_back"] = MakeSet("snd.870.pump_back", {"assets/pump_back_1.wav"});
    // The first-person player's gun: 2D, the key picks the gun's set.
    CHECK(wa.PlayEvent("snd.ak.mag_out", "", glm::vec3(0.0f), true));
    CHECK(be.Voices.size() == 1 && be.Voices[0].Voice.File == "assets/ak_magout_1.wav" && !be.Voices[0].Voice.Spatial);
    // A soldier's: 3D at his gun.
    CHECK(wa.PlayEvent("snd.870.pump_back", "", glm::vec3(4.0f, 1.0f, -2.0f), false));
    CHECK(be.Voices.size() == 2 && be.Voices[1].Voice.File == "assets/pump_back_1.wav" && be.Voices[1].Voice.Spatial);
    CHECK(be.Voices[1].Voice.Position == glm::vec3(4.0f, 1.0f, -2.0f));
    // Not a weapon key: ignored by the parse; a gun with the key but no recorded files plays nothing (and doesn't throw).
    CHECK(!wa.PlayEvent("Shot", "", glm::vec3(0.0f), true));
    CHECK(wa.PlayEvent("snd.ak.not_recorded_yet", "", glm::vec3(0.0f), true) && be.Voices.size() == 2);
    // Foley keys on a weapon's animation play the foley set.
    SoundSet* cloth = wa.FoleySet("cloth", "regrip");
    cloth->Files = {"assets/cloth_regrip_1.wav"};
    CHECK(wa.PlayEvent("snd.foley.cloth.regrip", "", glm::vec3(0.0f), true) && be.Voices.back().Voice.File == "assets/cloth_regrip_1.wav");
    // Disabled gun: silent.
    ak->Enabled = false;
    CHECK(!wa.PlayEvent("snd.ak.mag_out", "", glm::vec3(0.0f), true));
    // Every play is in the history, in order, with its 2D / 3D.
    const auto& h = wa.History();
    CHECK(h.size() >= 4 && h[0].Key == "snd.ak.mag_out" && h[0].At2D && h[1].Key == "snd.870.pump_back" && !h[1].At2D);
    std::string gun, element;
    CHECK(WeaponAudio::ParseKey("snd.870.shell_insert", gun, element) && gun == "870" && element == "shell_insert");
    CHECK(!WeaponAudio::ParseKey("Shot", gun, element) && !WeaponAudio::ParseKey("snd.", gun, element) && !WeaponAudio::ParseKey("snd.ak", gun, element));
    CHECK(WeaponAudioGunId("assets/Weapons/AKS74U/AKS74U.fpsanim") == "ak" && WeaponAudioGunId("assets/Weapons/Remington870/Remington870.fpsanim") == "870");
    CHECK(WeaponAudioGunId("assets/Weapons/Revolver38/Revolver38.fpsanim") == "revolver38" && wa.Profile("revolver38") != nullptr);
    wa.Stop();
}

void TestProfileComponentAndJson() {
    WeaponAudioComponent c=WeaponAudioComponent{};
    c.Gun = "ak";
    c.Volume = 0.5f;
    c.CloseFullDistance = 30.0f;
    c.CloseZeroDistance = 80.0f;
    c.FarMinWeight = 0.2f;
    c.TailMaxVoices = 2;
    c.TailFadeTime = 0.4f;
    c.PlayerGain = 0.6f;
    WeaponAudioProfile p = WeaponAudioProfile::Default("ak");
    p.ApplyComponent(c);
    CHECK(p.Volume == 0.5f && p.PlayerGain == 0.6f && p.Close.Curve.NearDistance == 30.0f && p.Close.Curve.FarDistance == 80.0f);
    CHECK(p.Far.Curve.NearWeight == 0.2f && p.Far.Curve.NearDistance == 30.0f);
    CHECK(p.Tail.Set.MaxVoices == 2 && p.Tail.Set.StealFadeTime == 0.4f);
    p.ApplyJson(R"({"layers":{"close":{"volume":0.4,"curve":{"farDistance":60}}},"events":{"mag_out":{"files":["a.wav","b.wav"],"maxVoices":2,"volume":0.8}}})");
    CHECK(p.Close.Set.Volume == 0.4f && p.Close.Curve.FarDistance == 60.0f && p.Close.Curve.NearDistance == 30.0f);
    CHECK(p.Close.Set.Key == "snd.ak.fire_close"); // keys stay put
    CHECK(p.Events.count("mag_out") == 1 && p.Events["mag_out"].Files.size() == 2 && p.Events["mag_out"].MaxVoices == 2);
    CHECK(p.Events["mag_out"].Key == "snd.ak.mag_out");
    // The profile writes itself out and reads back the same.
    WeaponAudioProfile q = WeaponAudioProfile::Default("ak");
    q.ApplyJson(p.ToJson());
    CHECK(q.Close.Curve.FarDistance == 60.0f && q.Events["mag_out"].Files == p.Events["mag_out"].Files && q.Tail.Set.MaxVoices == 2);
    // The reflected components are registered (inspector + scene serialization).
    if (ComponentRegistry::All().empty()) ComponentRegistry::RegisterEngineComponents();
    bool weapon = false, foley = false;
    for (const auto& rc : ComponentRegistry::All()) {
        weapon |= std::string(rc.Meta.Name) == "Weapon Audio";
        foley |= std::string(rc.Meta.Name) == "Foley Audio";
    }
    CHECK(weapon && foley);
}

void TestAudioManifestGroupsVariants() {
    const char* text = R"({"files":[
        {"file":"Weapons/AKS74U/mag_out_2.wav","key":"snd.ak.mag_out","category":"weapon","layer":""},
        {"file":"Weapons/AKS74U/mag_out_1.wav","key":"snd.ak.mag_out","category":"weapon","layer":""},
        {"file":"Weapons/AKS74U/shot_close_1.wav","key":"snd.ak.shot","category":"weapon","layer":"close"},
        {"file":"assets/Audio/Foley/concrete/walk_3.wav","key":"snd.foley.concrete.walk","category":"foley","layer":""},
        {"file":"Weapons/AKS74U/mag_out_3.wav","key":"snd.ak.mag_out","category":"weapon","layer":""}]})";
    SoundManifest m;
    std::string err;
    CHECK(SoundManifest::FromJson(text, m, &err));
    CHECK(m.Entries.size() == 5);
    const std::vector<std::string> mag = m.FilesFor("snd.ak.mag_out");
    CHECK(mag.size() == 3 && mag[0] == "assets/Audio/Weapons/AKS74U/mag_out_1.wav" && mag[2] == "assets/Audio/Weapons/AKS74U/mag_out_3.wav");
    CHECK(m.FilesFor("snd.foley.concrete.walk").size() == 1 && m.FilesFor("snd.foley.concrete.walk")[0] == "assets/Audio/Foley/concrete/walk_3.wav");
    CHECK(m.FilesFor("snd.nope").empty());
    CHECK(m.Keys().size() == 3);
    // The object form (file -> fields) and a bare list read the same.
    SoundManifest obj, arr;
    CHECK(SoundManifest::FromJson(R"({"Weapons/x_1.wav":{"key":"snd.k.a"},"Weapons/x_2.wav":{"key":"snd.k.a"}})", obj));
    CHECK(obj.FilesFor("snd.k.a").size() == 2);
    CHECK(SoundManifest::FromJson(R"([{"file":"a_1.wav","key":"snd.k.b"}])", arr) && arr.FilesFor("snd.k.b").size() == 1);
    CHECK(!SoundManifest::FromJson("{not json", obj));

    // The contract's file layout as the fallback: variants are <element>_<n>.wav in the gun's / category's folder.
    CHECK(SoundKeyFilePrefix("snd.ak.mag_out") == "assets/Audio/Weapons/AKS74U/mag_out_");
    CHECK(SoundKeyFilePrefix("snd.870.pump_back") == "assets/Audio/Weapons/Remington870/pump_back_");
    CHECK(SoundKeyFilePrefix("snd.revolver38.hammer_cock") == "assets/Audio/Weapons/Revolver38/hammer_cock_");
    CHECK(SoundKeyFilePrefix("snd.foley.concrete.walk") == "assets/Audio/Foley/concrete/walk_");
    CHECK(SoundKeyFilePrefix("Shot").empty() && SoundKeyFilePrefix("snd.ak").empty());
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "tartarus_audio_layout_test";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root / "assets/Audio/Weapons/AKS74U", ec);
    fs::create_directories(root / "assets/Audio/Foley/concrete", ec);
    for (const char* f : {"assets/Audio/Weapons/AKS74U/mag_out_2.wav", "assets/Audio/Weapons/AKS74U/mag_out_1.wav",
                          "assets/Audio/Weapons/AKS74U/mag_out_long_1.wav", "assets/Audio/Weapons/AKS74U/mag_in_1.wav",
                          "assets/Audio/Foley/concrete/walk_1.wav"})
        std::ofstream(root / f).put('x');
    const std::vector<std::string> files = SoundFilesByLayout(root.string(), "snd.ak.mag_out");
    CHECK(files.size() == 2 && files[0] == "assets/Audio/Weapons/AKS74U/mag_out_1.wav" && files[1] == "assets/Audio/Weapons/AKS74U/mag_out_2.wav");
    CHECK(SoundFilesByLayout(root.string(), "snd.foley.concrete.walk").size() == 1);
    CHECK(SoundFilesByLayout(root.string(), "snd.ak.missing").empty());
    // A set with no files of its own is filled from the layout, and variants are what plays.
    FakeBackend be;
    WeaponAudio& wa = WeaponAudio::Get();
    wa.StartForTest(root.string(), &be);
    WeaponAudioProfile* ak = wa.Profile("ak");
    SoundSet* s = wa.EventSet(*ak, "mag_out");
    CHECK(s->Files.size() == 2);
    wa.PlayEvent("snd.ak.mag_out", "", glm::vec3(0.0f), true);
    CHECK(be.Voices.size() == 1 && be.Voices[0].Voice.File.find("mag_out_") != std::string::npos);
    wa.Stop();
    fs::remove_all(root, ec);
}

void TestFoleyFootstepCadence() {
    World world;
    FakeBackend be;
    WeaponAudio::Get().StartForTest("", &be);
    FoleyAudio& fo = FoleyAudio::Get();
    FoleyAudioComponent t=FoleyAudioComponent{}; // defaults
    auto stepsAt = [&](float speed, bool sprint, bool crouch, float seconds) {
        fo.StartForTest(t);
        WeaponAudio::Get().ClearHistory();
        FoleyPlayerInput in;
        in.Velocity = glm::vec3(speed, 0.0f, 0.0f);
        in.Sprinting = sprint;
        in.Crouched = crouch;
        const float dt = 1.0f / 60.0f;
        for (float x = 0.0f; x < seconds; x += dt) fo.UpdatePlayer(world, dt, in);
        return fo.StepsPlayed();
    };
    // One footfall every half stride (0.8 m walking at the default 1.6 m stride): the cadence follows the speed.
    const int walk2 = stepsAt(2.0f, false, false, 10.0f);
    const int walk4 = stepsAt(4.0f, false, false, 10.0f);
    CHECK(std::abs(walk2 - 25) <= 1);
    CHECK(std::abs(walk4 - 50) <= 1);
    const int run6 = stepsAt(6.0f, true, false, 10.0f);
    CHECK(std::abs(run6 - 55) <= 1); // 60 m / 1.1 m
    const int crouch = stepsAt(1.5f, false, true, 10.0f);
    CHECK(std::abs(crouch - 23) <= 1); // 15 m / 0.64 m
    CHECK(stepsAt(0.3f, false, false, 10.0f) == 0); // below the minimum speed: standing still makes no steps
    // The set follows the gait, on the default surface (no physics world here).
    stepsAt(2.0f, false, false, 1.0f);
    CHECK(!WeaponAudio::Get().History().empty() && WeaponAudio::Get().History().front().Key == "snd.foley.step_concrete.walk" && WeaponAudio::Get().History().front().At2D);
    stepsAt(6.0f, true, false, 1.0f);
    CHECK(WeaponAudio::Get().History().front().Key == "snd.foley.step_concrete.run");
    stepsAt(1.5f, false, true, 1.0f);
    CHECK(WeaponAudio::Get().History().front().Key == "snd.foley.step_concrete.crouch");
    // Slower strides (the scale tunes it) mean fewer steps.
    t.StepStrideScale = 2.0f;
    CHECK(std::abs(stepsAt(2.0f, false, false, 10.0f) - 12) <= 1);
    t = FoleyAudioComponent{};
    // Airborne: no steps. Disabled: none either.
    {
        fo.StartForTest(t);
        FoleyPlayerInput in;
        in.Velocity = glm::vec3(4.0f, -1.0f, 0.0f);
        in.Grounded = false;
        for (int i = 0; i < 120; ++i) fo.UpdatePlayer(world, 1.0f / 60.0f, in);
        CHECK(fo.StepsPlayed() == 0);
        t.Enabled = false;
        fo.StartForTest(t);
        in.Grounded = true;
        for (int i = 0; i < 120; ++i) fo.UpdatePlayer(world, 1.0f / 60.0f, in);
        CHECK(fo.StepsPlayed() == 0);
        t.Enabled = true;
    }
    // Soldiers: per-id strides on the same rule, 3D, never counted against each other.
    fo.StartForTest(t);
    WeaponAudio::Get().ClearHistory();
    for (int i = 0; i < 600; ++i) {
        fo.NpcWalk(world, 1, glm::vec3(0.0f), glm::vec3(2.0f, 0.0f, 0.0f), false, 1.0f / 60.0f);
        fo.NpcWalk(world, 2, glm::vec3(0.0f), glm::vec3(4.0f, 0.0f, 0.0f), false, 1.0f / 60.0f);
    }
    int npcSteps = 0;
    bool all3D = true;
    for (const auto& e : WeaponAudio::Get().History()) {
        ++npcSteps;
        all3D &= !e.At2D;
    }
    CHECK(std::abs(npcSteps - 75) <= 2 && all3D); // 25 + 50

    // Steps From Feet: a step on each animated touch-down, not by distance. A gait at 1 stride/s (each ankle 9 cm up planted,
    // lifting 12 cm, the feet half a cycle apart) on a slope that raises both by 10 cm over the run: one step per foot per
    // stride, whatever the speed says, each on the frame the foot comes down.
    {
        const float dt = 1.0f / 60.0f, pi = 3.14159265f;
        auto gait = [&](float time, int s) { return 0.09f + 0.01f * time + 0.12f * std::max(0.0f, std::sin(2.0f * pi * time + s * pi)); };
        fo.StartForTest(t);
        FoleyPlayerInput in;
        in.Velocity = glm::vec3(9.0f, 0.0f, 0.0f); // the stride rule would make ~80 steps in 10 s
        in.HaveFootHeights = true;
        int offBeat = 0, steps = 0;
        for (float time = 0.0f; time < 10.0f; time += dt) {
            for (int s = 0; s < 2; ++s) in.FootHeight[s] = gait(time, s);
            const int before = fo.StepsPlayed();
            fo.UpdatePlayer(world, dt, in);
            if (fo.StepsPlayed() > before) {
                steps += fo.StepsPlayed() - before;
                // The left foot lands at half a cycle, the right at the whole: within 3 frames of it, never between.
                const float phase = std::fmod(time, 1.0f);
                const float off = std::min(std::abs(phase - 0.5f), std::min(phase, 1.0f - phase));
                offBeat += off > 3.0f * dt;
            }
        }
        CHECK(steps >= 18 && steps <= 20); // 10 strides x 2 feet, the first touch-downs only learn the floor
        CHECK(offBeat == 0);
        // Standing: the idle sways the ankles a centimetre - no steps. In the air: none.
        fo.StartForTest(t);
        in.Velocity = glm::vec3(0.0f);
        for (float time = 0.0f; time < 5.0f; time += dt) {
            for (int s = 0; s < 2; ++s) in.FootHeight[s] = 0.09f + 0.01f * std::sin(3.0f * time + s);
            fo.UpdatePlayer(world, dt, in);
        }
        CHECK(fo.StepsPlayed() == 0);
        fo.StartForTest(t);
        in.Grounded = false;
        for (float time = 0.0f; time < 3.0f; time += dt) {
            for (int s = 0; s < 2; ++s) in.FootHeight[s] = gait(time, s);
            fo.UpdatePlayer(world, dt, in);
        }
        CHECK(fo.StepsPlayed() == 0);
        // Soldiers: the same rule per id, in 3D; Steps From Feet off hands them back to the stride rule (NpcWalk).
        fo.StartForTest(t);
        WeaponAudio::Get().ClearHistory();
        for (float time = 0.0f; time < 5.0f; time += dt) {
            const float h[2] = {gait(time, 0), gait(time, 1)};
            CHECK(fo.NpcFeet(world, 7, glm::vec3(0.0f), h, false, 2.0f, dt));
        }
        const auto& hist = WeaponAudio::Get().History();
        CHECK(hist.size() >= 8 && hist.size() <= 10 && !hist.front().At2D);
        t.StepsFromFeet = false;
        fo.StartForTest(t);
        const float h[2] = {0.1f, 0.1f};
        CHECK(!fo.NpcFeet(world, 7, glm::vec3(0.0f), h, false, 2.0f, dt));
        t = FoleyAudioComponent{};
    }
    {
        // The detector alone: a foot that never rose past Lift Height never lands.
        FootContactDetector d;
        const float a[2] = {0.10f, 0.10f}, b[2] = {0.14f, 0.10f}, c[2] = {0.10f, 0.10f}, e[2] = {0.20f, 0.10f};
        CHECK(d.Update(a, 0.016f, 0.05f, 0.02f) == 0 && d.Update(b, 0.016f, 0.05f, 0.02f) == 0 && d.Update(c, 0.016f, 0.05f, 0.02f) == 0);
        CHECK(d.Update(e, 0.016f, 0.05f, 0.02f) == 0 && d.Update(c, 0.016f, 0.05f, 0.02f) == 1);
        // A step up (stairs): up 30 cm, down onto a tread 18 cm higher, standing there - one touch-down, as it stops.
        FootContactDetector up;
        const float dt = 1.0f / 60.0f;
        int downs = 0, landedAt = -1;
        for (int i = 0; i < 42; ++i) {
            const float time = i * dt;
            const float y = time < 0.25f ? 0.1f + 1.2f * time : time < 0.4f ? 0.4f - 0.8f * (time - 0.25f) : 0.28f;
            const float h2[2] = {y, 0.1f};
            if (up.Update(h2, dt, 0.05f, 0.02f) & 1) { ++downs; landedAt = i; }
        }
        CHECK(downs == 1 && landedAt >= 24 && landedAt <= 26); // the tread is reached at frame 24
        // A walk's first stride lifts the ankle ~3.5 cm: a step when moving (Foot Lift Moving), none when standing (Foot Lift Height).
        FoleyAudioComponent ft=FoleyAudioComponent{};
        CHECK(FoleyAudio::LiftHeight(ft, 2.0f) == ft.FootLiftMoving && FoleyAudio::LiftHeight(ft, 0.0f) == ft.FootLiftHeight);
        auto shuffle = [&](float lift) {
            FootContactDetector sd;
            int n = 0;
            for (int i = 0; i < 40; ++i) {
                const float y = 0.088f + 0.035f * std::max(0.0f, std::sin(3.14159265f * (i * dt) / 0.4f));
                const float h2[2] = {y, 0.088f};
                n += sd.Update(h2, dt, lift, ft.FootContactHeight) & 1;
            }
            return n;
        };
        CHECK(shuffle(FoleyAudio::LiftHeight(ft, 2.0f)) == 1 && shuffle(FoleyAudio::LiftHeight(ft, 0.0f)) == 0);
        // Recorded sprint: a descending foot rebounds upward before the actual ground contact.
        // The old stopped test reported an early landing, then another 50 ms later.
        FootContactDetector rebound;
        const float heights[]={.065f,.12f,.2f,.4f,.61f,.60f,.59f,.55f,.51f,.448f,.393f,.337f,
            .293f,.248f,.219f,.189f,.163f,.204f,.244f,.265f,.204f,.142f,.101f,.079f,.074f,.069f};
        int contacts=0,contactAt=-1;
        for(int i=0;i<(int)std::size(heights);++i) {
            const float feet[2]={heights[i],.08f};
            if(rebound.Update(feet,dt,ft.FootLiftMoving,ft.FootContactHeight)&1) { ++contacts; contactAt=i; }
        }
        CHECK(contacts==1 && contactAt>=23);
        // A real walking heel strike can have just one still frame before the foot rolls
        // down onto its sole. Preserve that contact, without requiring a stationary pause.
        FootContactDetector heel;
        const float heelHeights[]={.029f,.35f,.3f,.180f,.160f,.145f,.139f,.136f,.135f,.128f,.119f,.105f,.090f,.080f,.074f};
        int heelContacts=0,heelAt=-1;
        for(int i=0;i<(int)std::size(heelHeights);++i) {
            const float feet[2]={heelHeights[i],.08f};
            if(heel.Update(feet,dt,ft.FootLiftMoving,ft.FootContactHeight)&1) { ++heelContacts; heelAt=i; }
        }
        CHECK(heelContacts==1 && heelAt==8);
        // A planted foot's IK bounce must not rearm it; the next real swing still counts.
        for(float h:{.11f,.12f,.08f,.11f,.08f}) {
            const float feet[2]={h,.08f};
            CHECK(rebound.Update(feet,dt,ft.FootLiftMoving,ft.FootContactHeight)==0);
        }
        for(int i=0;i<15;++i) { const float feet[2]={.08f,.08f}; rebound.Update(feet,dt,ft.FootLiftMoving,ft.FootContactHeight); }
        const float raised[2]={.2f,.08f},ground[2]={.08f,.08f};
        CHECK(rebound.Update(raised,dt,ft.FootLiftMoving,ft.FootContactHeight)==0);
        CHECK(rebound.Update(ground,dt,ft.FootLiftMoving,ft.FootContactHeight)==1);
    }
    WeaponAudio::Get().Stop();
}

void TestForestSceneAudio() {
    // The Forest's Audio group as saved (project/scenes/Forest.json), loaded on its own: the surface table the Foley rules test
    // checks, the night bed, the outdoor and house zones, and the two exterior doors' portals following their doors.
    const std::filesystem::path path = ProjectPaths::Resolve("scenes/Forest.json");
    if (!std::filesystem::exists(path)) return;
    std::ifstream in(path, std::ios::binary);
    const nlohmann::json scene = nlohmann::json::parse(in, nullptr, false);
    CHECK(!scene.is_discarded() && scene.contains("empties"));
    if (scene.is_discarded() || !scene.contains("empties")) return;
    long long audio = -2;
    for (const auto& e : scene["empties"])
        if (e.value("name", std::string()) == "Audio" && e.value("parentId", 0LL) == -1) audio = e.value("id", -2LL);
    CHECK(audio >= 0);
    nlohmann::json mini = {{"formatVersion", scene.value("formatVersion", 4)}, {"empties", nlohmann::json::array()}};
    for (const auto& e : scene["empties"])
        if (e.value("id", -3LL) == audio || e.value("parentId", -3LL) == audio) mini["empties"].push_back(e);
    World world;
    AssetLibrary assets;
    CHECK(SceneSerializer::LoadFromString(world, assets, mini.dump()));
    int foley = 0, beds = 0, indoor = 0, outdoor = 0, portals = 0;
    for (const entt::entity e : world.Registry.view<FoleyAudioComponent>()) {
        const FoleyAudioComponent& f = world.Registry.get<FoleyAudioComponent>(e);
        CHECK(f.SurfaceTable == kForestSurfaceTable && f.DefaultSurface == "gravel");
        ++foley;
    }
    for (const entt::entity e : world.Registry.view<AmbienceBedComponent>()) {
        const AmbienceBedComponent& b = world.Registry.get<AmbienceBedComponent>(e);
        CHECK(b.Enabled && b.Sound == "snd.amb.night_field" && b.Radius == 15.0f && b.IndoorGainDb == -10.0f && b.IndoorCutoffHz == 4000.0f &&
              b.Glide == 1.5f && b.DoorReach == 4.0f);
        ++beds;
    }
    for (const entt::entity e : world.Registry.view<ReverbZoneComponent>()) {
        const ReverbZoneComponent& z = world.Registry.get<ReverbZoneComponent>(e);
        CHECK(z.Ambience.empty()); // no room tone: the house hears the muffled night bed only
        if (z.TailClass == (int)SpaceClass::OutdoorOpen) {
            CHECK(z.Priority == 0 && z.ReverbMode == 0 && z.Extents.x >= 100.0f && z.Extents.z >= 100.0f); // the class's forest IR and tails
            ++outdoor;
        } else {
            CHECK(z.TailClass == (int)SpaceClass::IndoorSmall && z.Priority > 0 && z.ReverbMode == 1);
            CHECK(z.Ir == "assets/Audio/IR/tavern_1.wav" || z.Ir == "assets/Audio/IR/apartment_1.wav");
            ++indoor;
        }
    }
    for (const entt::entity e : world.Registry.view<ReverbPortalComponent>()) {
        const ReverbPortalComponent& p = world.Registry.get<ReverbPortalComponent>(e);
        CHECK(p.Door == "Door_exterior_paneled_mesh" || p.Door == "Door_exterior_white_mesh");
        ++portals;
    }
    CHECK(foley == 1 && beds == 1 && outdoor == 1 && indoor == 5 && portals == 2);
}

void TestFoleyStopSettles() {
    // Walking, then stopping: the body plants its feet a few times settling into idle. Heard: one soft settle step, not a shuffle.
    World world;
    FakeBackend be;
    WeaponAudio::Get().StartForTest("", &be);
    FoleyAudio& fo = FoleyAudio::Get();
    FoleyAudioComponent t = FoleyAudioComponent{};
    fo.StartForTest(t);
    const float dt = 1.0f / 60.0f;
    FoleyPlayerInput in;
    in.HaveFootHeights = true;
    // One foot's swing: up to 0.08 m and back down over `secs`, the other planted.
    auto swing = [&](int foot, float secs, float speed) {
        in.Velocity = glm::vec3(speed, 0.0f, 0.0f);
        const int frames = std::max(2, (int)(secs / dt));
        for (int i = 0; i <= frames; ++i) {
            const float u = (float)i / (float)frames;
            in.FootHeight[foot] = 0.08f * std::sin(u * 3.14159265f);
            in.FootHeight[1 - foot] = 0.0f;
            fo.UpdatePlayer(world, dt, in);
        }
        in.FootHeight[foot] = 0.0f;
    };
    auto stand = [&](float secs) {
        in.Velocity = glm::vec3(0.0f);
        in.FootHeight[0] = in.FootHeight[1] = 0.0f;
        for (float x = 0.0f; x < secs; x += dt) fo.UpdatePlayer(world, dt, in);
    };
    stand(0.3f);
    for (int i = 0; i < 6; ++i) swing(i & 1, 0.4f, 1.6f);   // walking: a step per swing
    const int walked = fo.StepsPlayed();
    CHECK(walked >= 5);
    const size_t voicesBefore = be.Voices.size();
    // Stopping: three quick settling touch-downs, the last two 0.1 s apart.
    swing(0, 0.2f, 0.0f);
    swing(1, 0.1f, 0.0f);
    swing(0, 0.1f, 0.0f);
    stand(0.3f);
    CHECK(fo.StepsPlayed() - walked == 1);
    // The settle step is the soft one.
    if (be.Voices.size() > voicesBefore) {
        float walkVol = 0.0f;
        for (size_t i = 0; i < voicesBefore; ++i) walkVol = std::max(walkVol, be.Voices[i].Voice.Volume);
        CHECK(be.Voices.back().Voice.Volume < walkVol * 0.8f);
    }
    // Stood still a while, a step on the spot (turning) sounds again, at full volume.
    stand(1.0f);
    const int settled = fo.StepsPlayed();
    swing(1, 0.4f, 0.0f);
    CHECK(fo.StepsPlayed() - settled == 1);
    // Moving again: steps as before; a run then a stop: again one settle step.
    for (int i = 0; i < 4; ++i) swing(i & 1, 0.25f, 5.0f);
    const int ran = fo.StepsPlayed();
    swing(0, 0.15f, 0.0f);
    swing(1, 0.15f, 0.0f);
    stand(0.3f);
    CHECK(fo.StepsPlayed() - ran == 1);
    // Both feet planting in the same instant are one footfall.
    fo.StartForTest(t);
    stand(1.0f);
    in.Velocity = glm::vec3(1.6f, 0.0f, 0.0f);
    for (int i = 0; i <= 20; ++i) {
        const float h = 0.08f * std::sin((float)i / 20.0f * 3.14159265f);
        in.FootHeight[0] = in.FootHeight[1] = h;
        fo.UpdatePlayer(world, dt, in);
    }
    CHECK(fo.StepsPlayed() == 1);
    fo.Stop();
    WeaponAudio::Get().Stop();
}

void TestFoleyRules() {
    FoleyAudioComponent t=FoleyAudioComponent{};
    // Surfaces by the ground's material / tag / name, in table order, case-insensitive; the default otherwise.
    CHECK(FoleyAudio::SurfaceFromName(t.SurfaceTable, "Assets/Materials/WoodPlank.physicmaterial", "concrete") == "wood");
    CHECK(FoleyAudio::SurfaceFromName(t.SurfaceTable, "Metal Grate 02", "concrete") == "metal");
    CHECK(FoleyAudio::SurfaceFromName(t.SurfaceTable, "Red CARPET", "concrete") == "carpet");
    // Outdoor surfaces with their own takes (Generic Footwear): grass and gravel; dirt and sand stay concrete.
    CHECK(FoleyAudio::SurfaceFromName(t.SurfaceTable, "Field Ground Grass", "concrete") == "grass");
    CHECK(FoleyAudio::SurfaceFromName(t.SurfaceTable, "Gravel Path", "concrete") == "gravel");
    CHECK(FoleyAudio::SurfaceFromName(t.SurfaceTable, "Dirt Mound", "concrete") == "concrete");
    // The Forest's table (Forest.json Foley Audio): the forest floor, its scans and the driveway are gravel (the Generic Footwear
    // gravel takes read best as the forest's dirt and twigs), rocks concrete
    // even when mossy, the house and porch wood.
    {
        const std::string forest = kForestSurfaceTable;
        CHECK(FoleyAudio::SurfaceFromName(forest, "Forest Floor", "gravel") == "gravel");
        CHECK(FoleyAudio::SurfaceFromName(forest, "Forest_ground_scan_var2_Collider", "gravel") == "gravel");
        CHECK(FoleyAudio::SurfaceFromName(forest, "Road_driveway_piece", "grass") == "gravel");
        CHECK(FoleyAudio::SurfaceFromName(forest, "Road_walkway_piece", "grass") == "concrete");
        CHECK(FoleyAudio::SurfaceFromName(forest, "Mossy_Rock_var3_Collider", "grass") == "concrete");
        CHECK(FoleyAudio::SurfaceFromName(forest, "Floor_3x_5x (stairwell fill)", "grass") == "wood");
        CHECK(FoleyAudio::SurfaceFromName(forest, "Porch_4x (2)", "grass") == "wood");
        CHECK(FoleyAudio::SurfaceFromName(forest, "Mossy_log_var2_Collider", "grass") == "wood");
    }
    // Footwear picks the step takes' category: boots step_<surface>, barefoot barefoot_<surface> (the boots' where one is missing).
    CHECK(FoleyAudio::StepCategory("wood", 0) == "step_wood");
    CHECK(FoleyAudio::StepCategory("wood", 1) == "barefoot_wood");
    CHECK(t.Footwear == 0 && t.NpcFootwear == 0); // boots unless a scene says otherwise
    CHECK(FoleyAudio::SurfaceFromName(t.SurfaceTable, "Cube (12)", "concrete") == "concrete");
    CHECK(FoleyAudio::SurfaceFromName(t.SurfaceTable, "Cube (12)", "dirt") == "dirt");
    CHECK(FoleyAudio::SurfaceFromName("a=x;b=y,z", "ZZ", "q") == "b" && FoleyAudio::SurfaceFromName("", "x", "q") == "q");
    // Landings scale with the fall: silent below the minimum, ramping to the full volume.
    CHECK(FoleyAudio::LandGain(t, 1.0f) == 0.0f && FoleyAudio::LandGain(t, t.LandMinSpeed - 0.01f) == 0.0f);
    const float soft = FoleyAudio::LandGain(t, 4.0f), hard = FoleyAudio::LandGain(t, 8.0f), huge = FoleyAudio::LandGain(t, 30.0f);
    CHECK(soft > 0.0f && soft < hard && hard < huge + 1e-6f && std::fabs(huge - t.LandVolume) < 1e-5f);
    // Stride: half the (walk .. sprint) stride, scaled; crouching shortens it.
    FoleyPlayerInput in;
    in.WalkStride = 2.0f;
    in.SprintStride = 3.0f;
    CHECK(std::fabs(FoleyAudio::StepDistance(t, in) - 1.0f) < 1e-5f);
    in.Sprinting = true;
    CHECK(std::fabs(FoleyAudio::StepDistance(t, in) - 1.5f) < 1e-5f);
    in.Sprinting = false;
    in.Crouched = true;
    CHECK(std::fabs(FoleyAudio::StepDistance(t, in) - 0.8f) < 1e-5f);
    FoleyStepper st;
    CHECK(st.Advance(0.5f, 1.0f) == 0 && st.Advance(0.6f, 1.0f) == 1 && std::fabs(st.Accum - 0.1f) < 1e-5f && st.Advance(2.45f, 1.0f) == 2);
}

void TestFoleyLandingAndJump() {
    World world;
    FakeBackend be;
    WeaponAudio& wa = WeaponAudio::Get();
    wa.StartForTest("", &be);
    FoleyAudio& fo = FoleyAudio::Get();
    FoleyAudioComponent t=FoleyAudioComponent{};
    auto land = [&](float fallSpeed) {
        fo.StartForTest(t);
        wa.ClearHistory();
        FoleyPlayerInput in;
        in.Grounded = false;
        in.Velocity = glm::vec3(0.0f, -fallSpeed, 0.0f);
        for (int i = 0; i < 10; ++i) fo.UpdatePlayer(world, 1.0f / 60.0f, in);
        in.Grounded = true;
        in.Velocity = glm::vec3(0.0f);
        fo.UpdatePlayer(world, 1.0f / 60.0f, in);
        return (int)std::count_if(wa.History().begin(), wa.History().end(), [](const WeaponAudio::Emitted& e) { return e.Key == "snd.foley.move.land_heavy"; });
    };
    CHECK(land(1.0f) == 0); // a hop: silent
    CHECK(land(9.0f) == 1); // a hard landing: once
    fo.StartForTest(t);
    wa.ClearHistory();
    FoleyPlayerInput j;
    j.Jumped = true;
    fo.UpdatePlayer(world, 1.0f / 60.0f, j);
    CHECK(wa.History().size() == 1 && wa.History()[0].Key == "snd.foley.move.jump");
    wa.Stop();
}

void TestFullAutoDecimationAndHeadroom() {
    FakeBackend be;
    WeaponAudio& wa = WeaponAudio::Get();
    wa.StartForTest("", &be);
    WeaponAudioProfile* p = wa.Profile("ak");
    for (WeaponAudioProfile::Layer* l : {&p->Close, &p->Mech, &p->Sub, &p->Tail, &p->Far}) {
        l->Set.Files = {std::string("f_") + l->Set.Key + ".wav"};
        l->Set.FilePeakDb = {-9.0f}; // each layer peaks at -9 dBTP
        l->Set.StealFadeTime = 0.0f;
        l->Set.MaxVoices = 64;
    }
    auto count = [&](const WeaponAudioProfile::Layer& l) { return be.Started(l.Set.Files[0]); };
    // Policy: close / mech / sub every shot, tail every 2nd, far every 3rd of a burst; the first shot of a burst plays all.
    CHECK(p->Tail.Every == 2 && p->Far.Every == 3 && p->Close.Every == 1);
    const float dt = 60.0f / 650.0f; // 650 rpm
    for (int i = 0; i < 30; ++i) {
        wa.Shot("ak", glm::vec3(60.0f, 0.0f, 0.0f), false); // far away: tail and far audible, the crack is out of range
        wa.Update(dt);
    }
    CHECK(count(p->Tail) == 15);
    CHECK(count(p->Far) == 10);
    be.Voices.clear();
    wa.Update(2.0f);
    for (int i = 0; i < 30; ++i) {
        wa.Shot("ak", glm::vec3(0.0f), true);
        wa.Update(dt);
    }
    CHECK(count(p->Close) == 30 && count(p->Mech) == 30 && count(p->Sub) == 30);
    CHECK(count(p->Tail) == 15 && count(p->Far) == 0); // the shooter doesn't hear the distant layer
    // A new burst starts on a full report again.
    be.Voices.clear();
    wa.Update(1.0f);
    wa.Shot("ak", glm::vec3(0.0f), true);
    CHECK(count(p->Tail) == 1 && count(p->Close) == 1);
    // The rate is the profile's: every 1 plays every shot.
    p->Tail.Every = 1;
    be.Voices.clear();
    wa.Update(1.0f);
    for (int i = 0; i < 6; ++i) {
        wa.Shot("ak", glm::vec3(0.0f), true);
        wa.Update(dt);
    }
    CHECK(count(p->Tail) == 6);

    // No ducking: every layer of every shot in a burst plays at its contract level, whatever is still ringing (peaks are the
    // master limiter's, TestMasterLimiterNeverExceedsCeiling).
    {
        FakeBackend fb;
        wa.StartForTest("", &fb);
        WeaponAudioProfile* q = wa.Profile("ak");
        q->PlayerGain = 1.0f;
        q->ShotPitchMin = q->ShotPitchMax = 1.0f;
        for (WeaponAudioProfile::Layer* l : {&q->Close, &q->Mech, &q->Sub}) {
            l->Set.Files = {"x.wav"};
            l->Set.FilePeakDb = {-1.0f};
            l->Set.VolumeJitterDb = 0.0f;
        }
        q->Tail.Set.Files.clear();
        q->Far.Set.Files.clear();
        for (int i = 0; i < 10; ++i) {
            wa.Shot("ak", glm::vec3(0.0f), true);
            wa.Update(60.0f / 800.0f);
        }
        CHECK(fb.Voices.size() == 30);
        for (const auto& v : fb.Voices) CHECK(std::fabs(v.Voice.Volume - fb.Voices[0].Voice.Volume) < 1e-5f);
        wa.Stop(); // (before `fb` goes: the player still holds its backend)
    }
    wa.Stop();
}

void TestAnchoredEventsLandOnTheContact() {
    FakeBackend be;
    WeaponAudio& wa = WeaponAudio::Get();
    wa.StartForTest("", &be);
    WeaponAudioProfile* ak = wa.Profile("ak");
    // Two takes of one sound: the contact transient is 20 ms into the first file and 100 ms into the second.
    SoundSet s = MakeSet("snd.ak.bolt_back", {"a_20.wav", "b_100.wav"}, 8);
    s.NoImmediateRepeat = false;
    s.FileAnchorMs = {20.0f, 100.0f};
    ak->Events["bolt_back"] = s;
    float lead = 0.0f;
    std::string gun, el;
    CHECK(WeaponAudio::ParseKey("snd.ak.bolt_back@100", gun, el, &lead) && gun == "ak" && el == "bolt_back" && lead == 100.0f);
    CHECK(WeaponAudio::ParseKey("snd.ak.bolt_back", gun, el, &lead) && lead < 0.0f);
    // The event fires 100 ms ahead of the contact: whichever take plays, its transient lands on the contact.
    std::set<std::string> seen;
    for (int i = 0; i < 40 && seen.size() < 2; ++i) {
        be.Voices.clear();
        const double t0 = wa.Player().Now();
        wa.PlayEvent("snd.ak.bolt_back@100", "", glm::vec3(0.0f), true);
        double started = -1.0;
        float seek = 0.0f;
        std::string file;
        for (int f = 0; f < 200 && started < 0.0; ++f) {
            if (!be.Voices.empty()) {
                started = wa.Player().Now();
                seek = be.Voices[0].Voice.StartOffset;
                file = be.Voices[0].Voice.File;
            } else {
                wa.Update(0.001f);
            }
        }
        CHECK(started >= 0.0);
        const float anchor = file == "a_20.wav" ? 0.020f : 0.100f;
        // The transient's place on the timeline (start - seek + anchor) must be the contact, t0 + 100 ms.
        CHECK(std::fabs((started - seek + anchor) - (t0 + 0.100)) < 0.0025);
        seen.insert(file);
        wa.Update(0.3f);
    }
    CHECK(seen.size() == 2);
    // A clamped event (the contact is only 30 ms away, nearer than the second take's lead-in): it starts at once, 70 ms in.
    be.Voices.clear();
    wa.Update(0.5f);
    ak->Events["bolt_back"].Files = {"b_100.wav"};
    ak->Events["bolt_back"].FileAnchorMs = {100.0f};
    wa.PlayEvent("snd.ak.bolt_back@30", "", glm::vec3(0.0f), true);
    CHECK(be.Voices.size() == 1 && std::fabs(be.Voices[0].Voice.StartOffset - 0.070f) < 1e-4f);
    // A start that lands a frame late skips the overshoot, so the contact is still on time.
    be.Voices.clear();
    ak->Events["bolt_back"].FileAnchorMs = {0.0f};
    wa.PlayEvent("snd.ak.bolt_back@100", "", glm::vec3(0.0f), true);
    CHECK(be.Voices.empty());
    wa.Update(1.0f / 60.0f * 7.0f); // 117 ms: 17 ms past due
    CHECK(be.Voices.size() == 1 && std::fabs(be.Voices[0].Voice.StartOffset - 0.0167f) < 0.002f);
    // Gear sounds the shared foley owns are its keys; the gun's own stay the gun's.
    be.Voices.clear();
    CHECK(wa.PlayEvent("ads_in", "ak", glm::vec3(0.0f), true));
    CHECK(wa.History().back().Key == "snd.foley.weapon.ads_in");
    CHECK(wa.PlayEvent("firemode", "ak", glm::vec3(0.0f), true) && wa.History().back().Key == "snd.ak.firemode");
    wa.Stop();
}

} // namespace


// --- environment tails: probe, classifier, zones ----------------------------------------------------------------------

// A box room around the origin as the physics world would answer: the ray exits through the first face it crosses, which
// is a wall (hit) only when that face is solid; an open face (no ceiling, a doorway) is a miss.
struct BoxRoom {
    glm::vec3 Min, Max;
    bool Solid[6] = {true, true, true, true, true, true}; // -x +x -y +y -z +z
    EnvironmentProbe::RayFn Fn(int* casts = nullptr) const {
        const BoxRoom room = *this;
        return [room, casts](const glm::vec3& o, const glm::vec3& d, float maxD, float& hit) {
            if (casts) ++*casts;
            float tBest = 1e30f;
            int face = -1;
            for (int a = 0; a < 3; ++a) {
                if (std::fabs(d[a]) < 1e-6f) continue;
                const bool pos = d[a] > 0.0f;
                const float t = ((pos ? room.Max[a] : room.Min[a]) - o[a]) / d[a];
                if (t > 0.0f && t < tBest) {
                    tBest = t;
                    face = a * 2 + (pos ? 1 : 0);
                }
            }
            if (face < 0 || !room.Solid[face] || tBest > maxD) return false;
            hit = tBest;
            return true;
        };
    }
};

EnvironmentReading ProbeRoom(const BoxRoom& room, const EnvironmentSettings& s = EnvironmentSettings{}) {
    EnvironmentProbe probe;
    probe.SetRayFn(room.Fn());
    return probe.Probe(glm::vec3(0.0f, 1.5f, 0.0f), s);
}

float WeightSum(const float w[kSpaceClassCount]) { return w[0] + w[1] + w[2] + w[3]; }

void TestEnvironmentClassifier() {
    const EnvironmentSettings s;
    // The ray set: one up, a diagonal ring, a horizontal ring; count follows the setting.
    for (int n : {6, 12, 24, 64}) {
        const std::vector<EnvironmentRay> rays = EnvironmentProbe::Rays(n);
        CHECK((int)rays.size() == n);
        CHECK(rays[0].Type == EnvironmentRay::Kind::Up);
        int h = 0;
        for (const EnvironmentRay& r : rays) {
            CHECK(std::fabs(glm::length(r.Dir) - 1.0f) < 1e-4f);
            h += r.Type == EnvironmentRay::Kind::Horizontal ? 1 : 0;
        }
        CHECK(h >= 3);
    }
    CHECK(EnvironmentProbe::Rays(1).size() == 6 && EnvironmentProbe::Rays(500).size() == 64); // clamped

    // A 4 x 3 x 5 m room: tight, covered -> indoor_small.
    const EnvironmentReading small = ProbeRoom({{-2.0f, 0.0f, -2.5f}, {2.0f, 3.0f, 2.5f}});
    CHECK(small.Valid && small.Dominant == SpaceClass::IndoorSmall && small.CeilingHit && small.Cover > 0.95f);
    CHECK(small.Weights[(int)SpaceClass::IndoorSmall] > 0.9f);
    // A 40 x 12 x 50 m hall: covered, far walls -> indoor_large.
    const EnvironmentReading large = ProbeRoom({{-20.0f, 0.0f, -25.0f}, {20.0f, 12.0f, 25.0f}});
    CHECK(large.Dominant == SpaceClass::IndoorLarge && large.MeanWallDistance > s.LargeRoomDistance);
    CHECK(large.Weights[(int)SpaceClass::IndoorLarge] > 0.9f);
    // A courtyard: walls 10 m around, open to the sky -> outdoor_urban.
    BoxRoom court{{-10.0f, -50.0f, -10.0f}, {10.0f, 50.0f, 10.0f}};
    court.Solid[3] = false; // no ceiling
    const EnvironmentReading urban = ProbeRoom(court);
    CHECK(urban.Dominant == SpaceClass::OutdoorUrban && !urban.CeilingHit && urban.Wall > 0.9f);
    CHECK(urban.Weights[(int)SpaceClass::OutdoorUrban] > 0.9f);
    // Open ground: nothing in reach -> outdoor_open.
    BoxRoom field{{-500.0f, -50.0f, -500.0f}, {500.0f, 500.0f, 500.0f}};
    const EnvironmentReading open = ProbeRoom(field);
    CHECK(open.Dominant == SpaceClass::OutdoorOpen && open.Enclosure == 0.0f && open.Weights[(int)SpaceClass::OutdoorOpen] > 0.99f);
    CHECK(std::fabs(open.MeanDistance - s.MaxDistance) < 1e-3f); // a miss counts as the max distance
    // The same hall under a smaller max distance: its far walls are out of reach, so the room reads as open.
    EnvironmentSettings shortSight = s;
    shortSight.MaxDistance = 6.0f;
    CHECK(ProbeRoom({{-20.0f, 0.0f, -25.0f}, {20.0f, 12.0f, 25.0f}}, shortSight).Dominant == SpaceClass::OutdoorOpen);
    // A tunable threshold moves the decision: the courtyard stops being urban when its walls count as too far away.
    EnvironmentSettings farWalls = s;
    farWalls.UrbanDistance = 5.0f;
    CHECK(ProbeRoom(court, farWalls).Dominant == SpaceClass::OutdoorOpen);
    for (const EnvironmentReading& r : {small, large, urban, open}) CHECK(std::fabs(WeightSum(r.Weights) - 1.0f) < 1e-4f);
}

void TestEnvironmentCrossfadeWeights() {
    EnvironmentSettings s;
    // Every feature sweep: the weights sum to 1, stay in [0,1] and move in small steps (no hard switch), through each threshold.
    auto sweep = [&](auto feature, float from, float to, int steps, float maxStep) {
        float prev[kSpaceClassCount] = {0, 0, 0, 0};
        float worst = 0.0f;
        for (int i = 0; i <= steps; ++i) {
            const float x = from + (to - from) * (float)i / (float)steps;
            float w[kSpaceClassCount];
            feature(x, w);
            CHECK(std::fabs(WeightSum(w) - 1.0f) < 1e-4f);
            for (int c = 0; c < kSpaceClassCount; ++c) {
                CHECK(w[c] >= -1e-6f && w[c] <= 1.0f + 1e-6f);
                if (i > 0) worst = std::max(worst, std::fabs(w[c] - prev[c]));
                prev[c] = w[c];
            }
        }
        CHECK(worst <= maxStep);
    };
    sweep([&](float x, float* w) { EnvironmentProbe::Weights(x, 0.0f, 3.0f, s, w); }, 0.0f, 1.0f, 1000, 0.01f);      // cover
    sweep([&](float x, float* w) { EnvironmentProbe::Weights(0.0f, x, 3.0f, s, w); }, 0.0f, 1.0f, 1000, 0.01f);      // wall
    sweep([&](float x, float* w) { EnvironmentProbe::Weights(1.0f, 0.0f, x, s, w); }, 0.0f, 30.0f, 3000, 0.01f);     // wall distance
    // At each threshold the two classes it separates are even.
    float w[kSpaceClassCount];
    EnvironmentProbe::Weights(s.IndoorCover, 0.0f, 3.0f, s, w);
    CHECK(std::fabs(w[(int)SpaceClass::IndoorSmall] - 0.5f) < 1e-4f && std::fabs(w[(int)SpaceClass::OutdoorOpen] - 0.5f) < 1e-4f);
    EnvironmentProbe::Weights(0.0f, s.UrbanWall, 3.0f, s, w);
    CHECK(std::fabs(w[(int)SpaceClass::OutdoorUrban] - 0.5f) < 1e-4f && std::fabs(w[(int)SpaceClass::OutdoorOpen] - 0.5f) < 1e-4f);
    EnvironmentProbe::Weights(1.0f, 0.0f, s.LargeRoomDistance, s, w);
    CHECK(std::fabs(w[(int)SpaceClass::IndoorSmall] - 0.5f) < 1e-4f && std::fabs(w[(int)SpaceClass::IndoorLarge] - 0.5f) < 1e-4f);
    // Just either side of a threshold the dominant class flips but only by a hair of weight.
    float a[kSpaceClassCount], b[kSpaceClassCount];
    EnvironmentProbe::Weights(s.IndoorCover - 0.001f, 0.0f, 3.0f, s, a);
    EnvironmentProbe::Weights(s.IndoorCover + 0.001f, 0.0f, 3.0f, s, b);
    CHECK(std::fabs(a[(int)SpaceClass::IndoorSmall] - b[(int)SpaceClass::IndoorSmall]) < 0.01f);
    // A zero blend width is a hard switch, still a valid mix.
    s.BlendFraction = 0.0f;
    EnvironmentProbe::Weights(s.IndoorCover - 0.01f, 0.0f, 3.0f, s, a);
    EnvironmentProbe::Weights(s.IndoorCover + 0.01f, 0.0f, 3.0f, s, b);
    CHECK(a[(int)SpaceClass::OutdoorOpen] == 1.0f && b[(int)SpaceClass::IndoorSmall] == 1.0f);
}

void TestEnvironmentRefreshThrottle() {
    EnvironmentSettings s; // 0.25 s, 1 m
    int casts = 0;
    EnvironmentProbe probe;
    probe.SetRayFn(BoxRoom{{-2.0f, 0.0f, -2.0f}, {2.0f, 3.0f, 2.0f}}.Fn(&casts));
    const int rays = s.RayCount;
    bool refreshed = false;
    glm::vec3 p(0.0f, 1.5f, 0.0f);
    probe.Query(7, p, 0.0, s, &refreshed);
    CHECK(refreshed && casts == rays);
    probe.Query(7, p, 0.10, s, &refreshed);
    CHECK(!refreshed && casts == rays); // cached
    probe.Query(7, p + glm::vec3(0.5f, 0.0f, 0.0f), 0.20, s, &refreshed);
    CHECK(!refreshed); // moved less than a metre, younger than 0.25 s
    probe.Query(7, p, 0.26, s, &refreshed);
    CHECK(refreshed && casts == 2 * rays); // aged out
    probe.Query(7, p + glm::vec3(1.5f, 0.0f, 0.0f), 0.30, s, &refreshed);
    CHECK(refreshed && casts == 3 * rays); // moved more than a metre
    CHECK(probe.GetStats().Refreshes == 3 && probe.GetStats().Rays == 3 * rays);
    // Ten seconds of a shooter firing at 600 rpm (10 shots a second): 100 shots, a refresh every 0.25 s - not per shot.
    EnvironmentProbe burst;
    int bc = 0;
    burst.SetRayFn(BoxRoom{{-2.0f, 0.0f, -2.0f}, {2.0f, 3.0f, 2.0f}}.Fn(&bc));
    for (int i = 0; i < 100; ++i) burst.Query(1, p, 0.1 * i, s);
    CHECK(burst.GetStats().Refreshes >= 32 && burst.GetStats().Refreshes <= 36); // one per 0.3 s (the first shot past 0.25 s), not 100
    // The cadence is a setting: no refresh interval re-probes only on movement, a long one holds the reading.
    s.RefreshInterval = 100.0f;
    EnvironmentProbe held;
    held.SetRayFn(BoxRoom{{-2.0f, 0.0f, -2.0f}, {2.0f, 3.0f, 2.0f}}.Fn());
    for (int i = 0; i < 100; ++i) held.Query(1, p, 0.1 * i, s);
    CHECK(held.GetStats().Refreshes == 1);
    // Unnamed shooters are told apart by position: two close shots are one shooter, a far one another.
    s = EnvironmentSettings{};
    EnvironmentProbe npcs;
    npcs.SetRayFn(BoxRoom{{-2.0f, 0.0f, -2.0f}, {2.0f, 3.0f, 2.0f}}.Fn());
    npcs.Query(0, glm::vec3(0.0f), 0.0, s);
    npcs.Query(0, glm::vec3(0.4f, 0.0f, 0.0f), 0.05, s);
    CHECK(npcs.Shooters() == 1);
    npcs.Query(0, glm::vec3(30.0f, 0.0f, 0.0f), 0.1, s);
    CHECK(npcs.Shooters() == 2);
    // The number of rays and their reach come from the settings.
    int c2 = 0;
    EnvironmentProbe custom;
    custom.SetRayFn(BoxRoom{{-2.0f, 0.0f, -2.0f}, {2.0f, 3.0f, 2.0f}}.Fn(&c2));
    s.RayCount = 20;
    custom.Probe(p, s);
    CHECK(c2 == 20);
}

// A tail layer playing from fake files: key -> the file its set plays.
void GiveTailFiles(WeaponAudioProfile* p, bool generic, std::initializer_list<SpaceClass> classes) {
    if (generic) p->Tail.Set.Files = {"tail_generic.wav"};
    for (SpaceClass c : classes) p->TailClass[(int)c].Set.Files = {std::string("tail_") + SpaceClassName(c) + ".wav"};
    p->Tail.Set.FilePeakDb = {-30.0f}; // quiet files: the bus limiter does not duck these test voices
    for (auto& tc : p->TailClass) tc.Set.FilePeakDb = {-30.0f};
    for (WeaponAudioProfile::Layer* l : {&p->Tail, &p->TailClass[0], &p->TailClass[1], &p->TailClass[2], &p->TailClass[3]}) {
        l->Set.StealFadeTime = 0.0f;
        l->Set.MaxVoices = 64;
    }
    p->Tail.Every = 1;
}

void TestEnvironmentTailSelectionAndFallback() {
    FakeBackend be;
    WeaponAudio& wa = WeaponAudio::Get();
    wa.StartForTest("", &be);
    WeaponAudioProfile* p = wa.Profile("ak");
    for (WeaponAudioProfile::Layer* l : {&p->Close, &p->Mech, &p->Sub, &p->Far}) l->Set.Files.clear();
    p->PlayerGain = 1.0f;
    p->Tail.Set.VolumeJitterDb = 0.0f;
    for (auto& tc : p->TailClass) tc.Set.VolumeJitterDb = 0.0f;
    GiveTailFiles(p, true, {SpaceClass::OutdoorOpen, SpaceClass::IndoorSmall}); // urban and large have no recordings yet
    auto fire = [&](const BoxRoom& room, double dt = 1.0) {
        wa.Probe().Clear();
        wa.Probe().SetRayFn(room.Fn());
        be.Voices.clear();
        wa.Update((float)dt);
        wa.Shot("ak", glm::vec3(0.0f, 1.5f, 0.0f), true);
    };
    BoxRoom small{{-2.0f, 0.0f, -2.5f}, {2.0f, 3.0f, 2.5f}};
    BoxRoom hall{{-20.0f, 0.0f, -25.0f}, {20.0f, 12.0f, 25.0f}};
    BoxRoom field{{-500.0f, -50.0f, -500.0f}, {500.0f, 500.0f, 500.0f}};
    fire(small);
    CHECK(be.Started("tail_indoor_small.wav") == 1 && be.Started("tail_generic.wav") == 0 && be.Voices.size() == 1);
    CHECK(wa.LastSpace().Valid && wa.LastSpace().Probed && wa.LastSpace().Reading.Dominant == SpaceClass::IndoorSmall);
    fire(field);
    CHECK(be.Started("tail_outdoor_open.wav") == 1 && be.Started("tail_generic.wav") == 0);
    // A space with no files falls back to the generic fire_tail.
    fire(hall);
    CHECK(be.Started("tail_generic.wav") == 1 && be.Started("tail_indoor_large.wav") == 0 && be.Voices.size() == 1);
    // The logical emission stays the layer's key (the weapon test counts snd.ak.fire_tail) and says which space it was.
    const auto& hist = wa.History();
    CHECK(!hist.empty() && hist.back().Key == "snd.ak.fire_tail" && hist.back().Space == "generic");
    // Environment off: always the generic tail, and no probing at all.
    p->Env.Enabled = false;
    int casts = 0;
    wa.Probe().SetRayFn(small.Fn(&casts));
    be.Voices.clear();
    wa.Update(1.0f);
    wa.Shot("ak", glm::vec3(0.0f, 1.5f, 0.0f), true);
    CHECK(be.Started("tail_generic.wav") == 1 && casts == 0 && !wa.LastSpace().Valid);
    p->Env.Enabled = true;
    // The generic set empty and the class's empty too: nothing to play, nothing crashes.
    p->Tail.Set.Files.clear();
    fire(hall);
    CHECK(be.Voices.empty());
    // Per-space tail gain scales the class tail.
    GiveTailFiles(p, true, {SpaceClass::IndoorSmall});
    p->Env.TailGain[(int)SpaceClass::IndoorSmall] = 0.5f;
    fire(small);
    CHECK(be.Voices.size() == 1 && std::fabs(be.Voices[0].Voice.Volume - 0.5f * p->Tail.Set.Volume) < 0.02f);
    // The probe is not asked per shot: a burst at 600 rpm probes about every 0.25 s.
    p->Env.TailGain[(int)SpaceClass::IndoorSmall] = 1.0f;
    int burstCasts = 0;
    wa.Probe().Clear();
    wa.Probe().SetRayFn(small.Fn(&burstCasts));
    wa.Update(5.0f);
    for (int i = 0; i < 40; ++i) { // 4 s at 10 shots / s
        wa.Shot("ak", glm::vec3(0.0f, 1.5f, 0.0f), true);
        wa.Update(0.1f);
    }
    CHECK(burstCasts >= 12 * p->Env.RayCount && burstCasts <= 16 * p->Env.RayCount); // ~ 14 probes (one per 0.3 s), not 40
    wa.Stop();
}

void TestReverbZoneContainmentPriorityAndBlend() {
    // Containment: a box turned 90 degrees (extents 8 x 2 x 3 -> 3 deep in world x, 8 in world z).
    ReverbZoneVolume box;
    box.Center = glm::vec3(10.0f, 0.0f, 0.0f);
    box.Shape = 0;
    box.Extents = glm::vec3(8.0f, 2.0f, 3.0f);
    box.ToLocal = glm::transpose(glm::mat3(glm::rotate(glm::mat4(1.0f), glm::radians(90.0f), glm::vec3(0.0f, 1.0f, 0.0f))));
    box.FadeDistance = 0.0f;
    box.Class = SpaceClass::IndoorLarge;
    CHECK(box.Weight(glm::vec3(10.0f, 0.0f, 7.5f)) == 1.0f);  // along the long (rotated) axis
    CHECK(box.Weight(glm::vec3(10.0f, 0.0f, -7.5f)) == 1.0f);
    CHECK(box.Weight(glm::vec3(16.0f, 0.0f, 0.0f)) == 0.0f);  // beyond the short side
    CHECK(box.Weight(glm::vec3(12.5f, 0.0f, 0.0f)) == 1.0f);
    CHECK(box.Weight(glm::vec3(10.0f, 2.5f, 0.0f)) == 0.0f);  // above
    ReverbZoneVolume ball;
    ball.Center = glm::vec3(0.0f);
    ball.Shape = 1;
    ball.Radius = 5.0f;
    ball.FadeDistance = 0.0f;
    CHECK(ball.Weight(glm::vec3(3.0f, 3.0f, 0.0f)) == 1.0f && ball.Weight(glm::vec3(3.6f, 3.6f, 0.0f)) == 0.0f);
    // Edge blend: weight 0 at the surface, smoothstep to 1 FadeDistance inside (half way = 0.5).
    ball.FadeDistance = 4.0f;
    CHECK(ball.Weight(glm::vec3(5.0f, 0.0f, 0.0f)) == 0.0f);
    CHECK(std::fabs(ball.Weight(glm::vec3(3.0f, 0.0f, 0.0f)) - 0.5f) < 1e-4f);
    CHECK(ball.Weight(glm::vec3(1.0f, 0.0f, 0.0f)) == 1.0f && ball.Weight(glm::vec3(0.0f)) == 1.0f);
    float prev = 0.0f;
    for (int i = 0; i <= 500; ++i) { // continuous and monotonic across the fade
        const float w = ball.Weight(glm::vec3(5.0f - 0.01f * (float)i, 0.0f, 0.0f));
        CHECK(w >= prev - 1e-6f && w - prev < 0.02f);
        prev = w;
    }

    // Layering: indoor_small (priority 1) inside a hall (priority 0) inside nothing; what no zone claims is the probe's.
    ReverbZoneVolume hall = ball, room = ball;
    hall.Radius = 20.0f;
    hall.FadeDistance = 4.0f;
    hall.Class = SpaceClass::IndoorLarge;
    hall.Priority = 0;
    hall.TailGain = 2.0f;
    room.Radius = 5.0f;
    room.FadeDistance = 2.0f;
    room.Class = SpaceClass::IndoorSmall;
    room.Priority = 1;
    ReverbZones zones;
    zones.Set({hall, room}); // given low-priority first: Set sorts
    CHECK(zones.Zones().size() == 2 && zones.Zones()[0].Priority == 1);
    ReverbZoneMix deep = zones.Mix(glm::vec3(0.0f));
    CHECK(deep.Weights[(int)SpaceClass::IndoorSmall] == 1.0f && deep.Weights[(int)SpaceClass::IndoorLarge] == 0.0f && deep.ProbeShare == 0.0f); // priority wins
    ReverbZoneMix mid = zones.Mix(glm::vec3(4.0f, 0.0f, 0.0f)); // on the room's fade, deep in the hall
    CHECK(mid.Weights[(int)SpaceClass::IndoorSmall] > 0.05f && mid.Weights[(int)SpaceClass::IndoorSmall] < 0.95f);
    CHECK(mid.Weights[(int)SpaceClass::IndoorLarge] > 0.05f && mid.ProbeShare == 0.0f);
    CHECK(std::fabs(WeightSum(mid.Weights) + mid.ProbeShare - 1.0f) < 1e-5f);
    CHECK(mid.Gain > 1.0f && mid.Gain < 2.0f && mid.ClaimCount == 2); // the hall's gain is only partly in
    const ReverbZoneMix edge = zones.Mix(glm::vec3(21.0f, 0.0f, 0.0f)); // outside both
    CHECK(edge.ProbeShare == 1.0f && edge.ClaimCount == 0 && edge.Gain == 1.0f && WeightSum(edge.Weights) == 0.0f);
    const ReverbZoneMix rim = zones.Mix(glm::vec3(18.0f, 0.0f, 0.0f)); // on the hall's fade: part zone, part probe
    CHECK(rim.ProbeShare > 0.05f && rim.ProbeShare < 0.95f && std::fabs(WeightSum(rim.Weights) + rim.ProbeShare - 1.0f) < 1e-5f);
    // Same priority: the order is by entity id, deterministic.
    ReverbZoneVolume a = ball, b = ball;
    a.Entity = 5; a.Class = SpaceClass::OutdoorUrban;
    b.Entity = 3; b.Class = SpaceClass::OutdoorOpen;
    ReverbZones tie;
    tie.Set({a, b});
    CHECK(tie.Zones()[0].Entity == 3);

    // Zones come from the scene: Reverb Zone components placed by their entities, disabled ones left out.
    World world;
    auto mk = [&](const glm::vec3& at, int cls, bool enabled) {
        const entt::entity e = world.Registry.create();
        world.Registry.emplace<TransformComponent>(e).Position = at;
        ReverbZoneComponent& z = world.Registry.emplace<ReverbZoneComponent>(e);
        z.TailClass = cls;
        z.Enabled = enabled;
        z.FadeDistance = 0.0f;
        z.Extents = glm::vec3(2.0f);
        return e;
    };
    mk(glm::vec3(100.0f, 0.0f, 0.0f), 3, true);
    mk(glm::vec3(0.0f, 0.0f, 100.0f), 2, false);
    ReverbZones built;
    built.Build(world);
    CHECK(built.Zones().size() == 1 && built.Zones()[0].Class == SpaceClass::IndoorLarge);
    CHECK(built.Mix(glm::vec3(101.0f, 0.5f, -1.0f)).Weights[(int)SpaceClass::IndoorLarge] == 1.0f);
    CHECK(built.Mix(glm::vec3(0.0f, 0.0f, 100.0f)).ProbeShare == 1.0f);
    // The reverb a zone asks for: the class's defaults, or the component's own values with Custom.
    ReverbZoneComponent zc;
    zc.TailClass = 3;
    const ReverbPreset def = zc.Resolved();
    CHECK(def.Class == 3 && def.Ir.empty() && def.WetDb == 0.0f && def.PreDelayMs < 0.0f && def.LowCutHz < 0.0f && def.HfDampDb == 0.0f);
    zc.ReverbMode = 1;
    zc.Ir = "assets/Audio/IR/x.wav";
    zc.WetDb = -3.0f;
    zc.PreDelayMs = 33.0f;
    zc.HfDampDb = 4.0f;
    zc.LowCutHz = 120.0f;
    const ReverbPreset own = zc.Resolved();
    CHECK(own.Ir == "assets/Audio/IR/x.wav" && own.WetDb == -3.0f && own.PreDelayMs == 33.0f && own.HfDampDb == 4.0f && own.LowCutHz == 120.0f && own.Class == 3);
    // Scenes saved before the convolution reverb: their Wet Level is a trim against that class's old default, their HF Damping 0..1 is 0..10 dB.
    zc.WetDb = 0.0f;
    zc.HfDampDb = 0.0f;
    zc.Old.WetLevel = ReverbZoneComponent::LegacyDefaultWet(3);
    CHECK(std::fabs(zc.Resolved().WetDb) < 1e-4f);                                   // the old default = no trim
    zc.Old.WetLevel = 0.5f * ReverbZoneComponent::LegacyDefaultWet(3);
    CHECK(std::fabs(zc.Resolved().WetDb + 6.0206f) < 1e-3f);                          // half = -6 dB
    zc.Old.WetLevel = 0.0f;
    CHECK(zc.Resolved().WetDb == -12.0f);                                            // clamped
    zc.Old.WetLevel = -1.0f;
    zc.Old.HfDamping = 0.5f;
    CHECK(std::fabs(zc.Resolved().HfDampDb - 5.0f) < 1e-4f);
    zc.ReverbMode = 0; // Class Default ignores all of it
    CHECK(zc.Resolved().WetDb == 0.0f && zc.Resolved().HfDampDb == 0.0f);
    if (ComponentRegistry::All().empty()) ComponentRegistry::RegisterEngineComponents();
    bool registered = false;
    for (const auto& rc : ComponentRegistry::All()) registered |= std::string(rc.Meta.Name) == "Reverb Zone";
    CHECK(registered);
}

void TestEnvironmentZonesBeatTheProbe() {
    FakeBackend be;
    WeaponAudio& wa = WeaponAudio::Get();
    wa.StartForTest("", &be);
    WeaponAudioProfile* p = wa.Profile("ak");
    for (WeaponAudioProfile::Layer* l : {&p->Close, &p->Mech, &p->Sub, &p->Far}) l->Set.Files.clear();
    p->PlayerGain = 1.0f;
    p->Tail.Set.VolumeJitterDb = 0.0f;
    for (auto& tc : p->TailClass) tc.Set.VolumeJitterDb = 0.0f;
    GiveTailFiles(p, true, {SpaceClass::OutdoorOpen, SpaceClass::OutdoorUrban, SpaceClass::IndoorSmall, SpaceClass::IndoorLarge});
    int casts = 0;
    BoxRoom field{{-500.0f, -50.0f, -500.0f}, {500.0f, 500.0f, 500.0f}};
    wa.Probe().SetRayFn(field.Fn(&casts)); // the probe says: open ground
    ReverbZoneVolume z;
    z.Center = glm::vec3(0.0f);
    z.Shape = 0;
    z.Extents = glm::vec3(10.0f, 5.0f, 10.0f);
    z.FadeDistance = 4.0f;
    z.Class = SpaceClass::IndoorLarge;
    wa.Zones().Set({z});
    // Deep inside the zone: its class, and the probe is never asked.
    wa.Update(1.0f);
    wa.Shot("ak", glm::vec3(0.0f, 0.0f, 0.0f), true);
    CHECK(be.Started("tail_indoor_large.wav") == 1 && be.Voices.size() == 1 && casts == 0 && !wa.LastSpace().Probed);
    // Outside every zone: the probe decides.
    be.Voices.clear();
    wa.Update(1.0f);
    wa.Shot("ak", glm::vec3(50.0f, 0.0f, 0.0f), true);
    CHECK(be.Started("tail_outdoor_open.wav") == 1 && be.Voices.size() == 1 && casts > 0 && wa.LastSpace().Probed);
    // On the zone's edge: the two classes crossfade (equal-power) and sum to the same loudness as a single class at the middle.
    be.Voices.clear();
    wa.Update(1.0f);
    wa.Shot("ak", glm::vec3(8.0f, 0.0f, 0.0f), true); // 2 m inside a 4 m fade: half the zone, half the probe
    CHECK(be.Started("tail_indoor_large.wav") == 1 && be.Started("tail_outdoor_open.wav") == 1 && be.Voices.size() == 2);
    const float gl = be.Voices[0].Voice.File == "tail_indoor_large.wav" ? be.Voices[0].Volume : be.Voices[1].Volume;
    const float go = be.Voices[0].Voice.File == "tail_outdoor_open.wav" ? be.Voices[0].Volume : be.Voices[1].Volume;
    CHECK(std::fabs(gl - go) < 0.05f && std::fabs(gl * gl + go * go - 1.0f) < 0.1f); // sqrt(0.5) each
    CHECK(wa.History().back().Space.find('+') != std::string::npos);
    wa.Stop();
}


// --- reverb bus, sends, occlusion, impacts, casings, flyby -----------------------------------------------------------

// A deterministic noise burst (no <random>: the same samples everywhere).
struct Lcg {
    std::uint32_t S = 12345u;
    float Next() { S = S * 1664525u + 1013904223u; return (float)(S >> 8) / (float)(1u << 24) * 2.0f - 1.0f; }
};

double Db(double ratio) { return 10.0 * std::log10(std::max(ratio, 1e-30)); }

void TestReverbSendRoutingByCategory() {
    FakeBackend be;
    WeaponAudio& wa = WeaponAudio::Get();
    wa.StartForTest("", &be);
    const ReverbBusComponent& b = wa.Bus();
    CHECK(wa.SendFor("snd.ak.fire_tail") == 0.0f && wa.SendFor("snd.870.fire_tail_indoor_large") == 0.0f && wa.SendFor("snd.ak.fire_far") == 0.0f); // tails: recorded, no send
    CHECK(wa.SendFor("snd.ak.fire_close") == b.SendShot && wa.SendFor("snd.870.fire_mech") == b.SendShot && wa.SendFor("snd.ak.fire_sub") == b.SendShot);
    CHECK(wa.SendFor("snd.ak.mag_out") == b.SendActions && wa.SendFor("snd.870.pump_back") == b.SendActions);
    CHECK(wa.SendFor("snd.foley.step_wood.walk") == b.SendFootsteps && wa.SendFor("snd.foley.step_concrete.land") == b.SendFootsteps);
    CHECK(wa.SendFor("snd.foley.move.jump") == b.SendFoley && wa.SendFor("snd.foley.weapon.ads_in") == b.SendFoley && wa.SendFor("snd.foley.move.land_light") == b.SendFoley);
    CHECK(wa.SendFor("snd.casing.rifle.concrete") == b.SendCasings && wa.SendFor("snd.impact.metal") == b.SendImpacts && wa.SendFor("snd.flyby") == b.SendImpacts);
    CHECK(wa.SendFor("not_a_key") == 0.0f);
    // Calibrated: a send of 1 is the space's calibrated wet level (the categories are trims around it); the recorded tails send nothing.
    CHECK(b.SendTail == 0.0f && b.SendFoley == 1.0f && b.SendFootsteps == 1.0f && b.SendActions == 1.0f && b.SendImpacts == 1.0f && b.SendCasings == 1.0f && b.SendShot == 1.0f);
    CHECK(b.WetIndoorSmallDb == -6.0f && b.WetIndoorLargeDb == -4.0f && b.WetOutdoorUrbanDb == -12.0f && b.WetOutdoorOpenDb == -20.0f);
    // Voices start with their category's send, from the player: a keyed set, a gun layer, a tail.
    SoundSet* imp = wa.KeySet("snd.impact.metal", [](SoundSet& s) { s.Files = {"imp.wav"}; });
    wa.PlayKeyed(*imp, glm::vec3(5.0f, 0.0f, 0.0f), false, 1.0f);
    CHECK(be.Voices.size() == 1 && be.Voices[0].Voice.ReverbSend == b.SendImpacts);
    WeaponAudioProfile* p = wa.Profile("ak");
    p->Close.Set.Files = {"close.wav"};
    p->Tail.Set.Files = {"tail.wav"};
    p->Tail.Every = 1;
    wa.Shot("ak", glm::vec3(5.0f, 0.0f, 0.0f), true);
    int closeSend = -1, tailSend = -1;
    for (const auto& v : be.Voices) {
        if (v.Voice.File == "close.wav") closeSend = (int)std::lround(v.Voice.ReverbSend * 1000.0f);
        if (v.Voice.File == "tail.wav") tailSend = (int)std::lround(v.Voice.ReverbSend * 1000.0f);
    }
    CHECK(closeSend == (int)std::lround(b.SendShot * 1000.0f) && tailSend == 0);
    // A set's own value beats the category's; -1 asks the category.
    imp->ReverbSend = 0.9f;
    be.Voices.clear();
    wa.Update(1.0f);
    wa.PlayKeyed(*imp, glm::vec3(5.0f, 0.0f, 0.0f), false, 1.0f);
    CHECK(be.Voices.size() == 1 && be.Voices[0].Voice.ReverbSend == 0.9f);
    // The set's json carries it.
    SoundSet fromJson = SoundSet::FromJson("snd.x.y", R"({"files":["a.wav"],"reverbSend":0.25,"occlusion":false})");
    CHECK(fromJson.ReverbSend == 0.25f && fromJson.Occlusion == 0);
    CHECK(SoundSet::FromJson("snd.x.y", SoundSet{}.ToJson()).ReverbSend == -1.0f);
    // The bus off: no sends at all.
    wa.Bus().Enabled = false;
    be.Voices.clear();
    imp->ReverbSend = -1.0f;
    wa.Update(1.0f);
    wa.PlayKeyed(*imp, glm::vec3(5.0f, 0.0f, 0.0f), false, 1.0f);
    CHECK(be.Voices.size() == 1 && be.Voices[0].Voice.ReverbSend == 0.0f);
    wa.Stop();
}

// A suppressed gun is dry: the close / mech / sub play with a touch of reverb send (DrySend of the shot's), and the tail and the
// far report never start.
void TestSuppressedShotsDry() {
    FakeBackend be;
    WeaponAudio& wa = WeaponAudio::Get();
    wa.StartForTest("", &be);
    const ReverbBusComponent& b = wa.Bus();
    CHECK(b.SendShot > 0.0f);
    const float drySend = b.SendShot * 0.25f;
    for (const char* gun : {kSuppressedAkGunId, kSuppressedRevolverGunId}) {
        const std::string k = std::string("snd.") + gun + ".";
        CHECK(wa.Profile(gun) && wa.Profile(gun)->Dry && wa.Profile(gun)->DrySend == 0.25f);
        CHECK(wa.SendFor(k + "fire_close") == drySend && wa.SendFor(k + "fire_mech") == drySend && wa.SendFor(k + "fire_sub") == drySend);
    }
    CHECK(!wa.Profile("ak")->Dry && !wa.Profile(kRevolverGunId)->Dry && wa.SendFor("snd.ak.fire_close") == b.SendShot);
    WeaponAudioProfile* p = wa.Profile(kSuppressedAkGunId);
    p->Close.Set.Files = {"close.wav"};
    p->Tail.Set.Files = {"tail.wav"};
    p->Far.Set.Files = {"far.wav"};
    for (WeaponAudioProfile::Layer& l : p->TailClass) l.Set.Files = {"tail_class.wav"};
    p->Tail.Every = p->Far.Every = 1;
    p->Far.Curve = {0.0f, 1.0f, 1.0f, 1.0f}; // the far report at full weight everywhere
    wa.Update(1.0f);
    wa.Shot(kSuppressedAkGunId, glm::vec3(0.0f), true);
    wa.Shot(kSuppressedAkGunId, glm::vec3(30.0f, 0.0f, 0.0f), false, 7u);
    CHECK(be.Started("close.wav") == 2 && be.Started("tail.wav") == 0 && be.Started("far.wav") == 0 && be.Started("tail_class.wav") == 0);
    for (const auto& v : be.Voices) CHECK(v.Voice.ReverbSend == drySend);
    // The json carries the flag and the amount both ways.
    p->DrySend = 0.4f;
    WeaponAudioProfile q = WeaponAudioProfile::Default("ak");
    q.ApplyJson(p->ToJson());
    CHECK(q.Dry && q.DrySend == 0.4f);
    CHECK(wa.SendFor("snd.ak_suppressed.fire_close") == b.SendShot * 0.4f);
    q.ApplyJson(R"({"dry":false})");
    CHECK(!q.Dry);
    wa.Stop();
}

void TestOcclusionLowPass() {
    FakeBackend be;
    WeaponAudio& wa = WeaponAudio::Get();
    wa.StartForTest("", &be);
    SoundPlayer& pl = wa.Player();
    bool wall = true;
    int casts = 0;
    pl.SetBlockedFn([&](const glm::vec3&, const glm::vec3&) { ++casts; return wall; });
    pl.SetListener(glm::vec3(0.0f));
    SoundPlayer::OcclusionSettings occ = pl.GetOcclusion();
    CHECK(occ.CutoffHz == 900.0f && occ.Enabled);
    SoundSet* s = wa.KeySet("snd.impact.concrete", [](SoundSet& set) { set.Files = {"i.wav"}; set.MaxVoices = 64; });
    // A voice behind the wall starts muffled (its low-pass already closed), one that is close is never occluded, one in 2D is not either.
    wa.PlayKeyed(*s, glm::vec3(20.0f, 0.0f, 0.0f), false, 1.0f);
    wa.PlayKeyed(*s, glm::vec3(1.0f, 0.0f, 0.0f), false, 1.0f);
    wa.PlayKeyed(*s, glm::vec3(20.0f, 0.0f, 0.0f), true, 1.0f);
    CHECK(be.Voices.size() == 3);
    CHECK(be.Voices[0].Voice.Occlusion && std::fabs(be.Voices[0].Voice.OcclusionHz - 900.0f) < 1.0f);
    CHECK(be.Voices[1].Voice.Occlusion && be.Voices[1].Voice.OcclusionHz == 20000.0f); // inside the minimum distance
    CHECK(!be.Voices[2].Voice.Occlusion);                                                // 2D
    CHECK(be.Occlusion.empty());                                                       // (the chain starts with its cutoff: no later call needed)
    // The wall goes away: the low-pass opens over a few frames (a smoothed amount), not in one click.
    wall = false;
    const size_t told = be.Occlusion.size();
    float first = 0.0f;
    for (int i = 0; i < 30 && be.Occlusion.size() == told; ++i) pl.Update(0.02f); // until the voice sees the wall is gone
    if (be.Occlusion.size() > told) first = be.Occlusion[told].second;
    CHECK(first > 900.0f && first < 20000.0f); // the first step is on its way, not the whole way
    for (int i = 0; i < 40; ++i) pl.Update(0.02f);
    float last = 0.0f;
    for (const auto& o : be.Occlusion) last = o.second;
    CHECK(last >= 19999.0f);
    // Back behind it: it closes again.
    wall = true;
    for (int i = 0; i < 80; ++i) pl.Update(0.02f);
    for (const auto& o : be.Occlusion) last = o.second;
    CHECK(last < 1000.0f);
    // Throttled: the checks a frame never exceed the budget, however many voices there are.
    be.Voices.clear();
    be.Occlusion.clear();
    pl.StopAll();
    SoundPlayer::OcclusionSettings few = pl.GetOcclusion();
    few.RaysPerFrame = 4;
    few.Interval = 0.05f;
    pl.SetOcclusion(few);
    for (int i = 0; i < 30; ++i) wa.PlayKeyed(*s, glm::vec3(20.0f + (float)i, 0.0f, 0.0f), false, 1.0f);
    CHECK(pl.OccludedVoices() == 30);
    pl.Update(0.06f); // all due now
    casts = 0;
    pl.Update(0.016f);
    CHECK(casts <= few.RaysPerFrame);
    casts = 0;
    for (int i = 0; i < 20; ++i) pl.Update(0.02f); // 0.4 s: every voice (30 / 4 = 8 frames) was checked at least once
    CHECK(casts >= 30);
    // Off in the component: nothing is tracked.
    few.Enabled = false;
    pl.SetOcclusion(few);
    pl.StopAll();
    be.Voices.clear();
    wa.PlayKeyed(*s, glm::vec3(20.0f, 0.0f, 0.0f), false, 1.0f);
    CHECK(!be.Voices[0].Voice.Occlusion && pl.OccludedVoices() == 0);
    // The cutoff law: open at 0, the setting at 1, log-spaced between.
    CHECK(SoundPlayer::OcclusionCutoff(occ, 0.0f) == 20000.0f && std::fabs(SoundPlayer::OcclusionCutoff(occ, 1.0f) - 900.0f) < 0.5f);
    CHECK(std::fabs(SoundPlayer::OcclusionCutoff(occ, 0.5f) - std::sqrt(20000.0f * 900.0f)) < 1.0f);
    wa.Stop();
}

// A manifest with the four class impulse responses (ir.<class>), as lane SM writes them.
SoundManifest IrManifest() {
    SoundManifest m;
    const char* text = R"({"files":[
        {"file":"IR/outdoor_open_1.wav","key":"ir.outdoor_open","layer":"ir","rt60_s":2.5,"predelay_ms":30},
        {"file":"IR/outdoor_urban_1.wav","key":"ir.outdoor_urban","layer":"ir","rt60_s":1.2,"predelay_ms":15},
        {"file":"IR/indoor_small_1.wav","key":"ir.indoor_small","layer":"ir","rt60_s":0.4,"predelay_ms":2},
        {"file":"IR/indoor_large_1.wav","key":"ir.indoor_large","layer":"ir","rt60_s":1.8,"predelay_ms":22}]})";
    CHECK(SoundManifest::FromJson(text, m));
    return m;
}

void TestReverbFollowsListenerSpace() {
    FakeBackend be;
    WeaponAudio& wa = WeaponAudio::Get();
    wa.StartForTest("", &be);
    wa.SetManifestForTest(IrManifest());
    const ReverbBusComponent& bus = wa.Bus();
    CHECK(wa.ClassIr((int)SpaceClass::IndoorLarge) == "assets/Audio/IR/indoor_large_1.wav" && wa.ClassPreDelayMs((int)SpaceClass::OutdoorUrban) == 15.0f);
    BoxRoom field{{-500.0f, -50.0f, -500.0f}, {500.0f, 500.0f, 500.0f}};
    wa.ListenerProbe().SetRayFn(field.Fn());
    // No zone, open ground: the outdoor_open impulse response at its calibrated level.
    wa.SetListener(glm::vec3(0.0f, 1.5f, 0.0f));
    wa.Update(0.016f);
    CHECK(be.ReverbCalls >= 1 && be.LastReverb.Count == 1);
    CHECK(be.LastReverb.Layers[0].Ir == "assets/Audio/IR/outdoor_open_1.wav" && std::fabs(be.LastReverb.Layers[0].Weight - 1.0f) < 1e-4f);
    CHECK(std::fabs(be.LastReverb.Layers[0].WetDb - (bus.WetOutdoorOpenDb + bus.WetTrimDb)) < 1e-3f && std::fabs(be.LastReverb.Layers[0].PreDelayMs - 30.0f) < 1e-3f);
    CHECK(be.LastReverb.Layers[0].LowCutHz == bus.LowCutHz);
    // The probe says small room: its impulse response.
    auto roomAround = [](const glm::vec3& o, const glm::vec3& d, float maxD, float& hit) { // a small room around wherever the listener is
        return BoxRoom{o + glm::vec3(-2.0f, -1.5f, -2.5f), o + glm::vec3(2.0f, 1.5f, 2.5f)}.Fn()(o, d, maxD, hit);
    };
    wa.ListenerProbe().Clear();
    wa.ListenerProbe().SetRayFn(roomAround);
    wa.Update(0.5f);
    CHECK(be.LastReverb.Count == 1 && be.LastReverb.Layers[0].Ir == "assets/Audio/IR/indoor_small_1.wav" && std::fabs(be.LastReverb.Layers[0].WetDb - (bus.WetIndoorSmallDb + bus.WetTrimDb)) < 1e-3f);
    // A Reverb Zone with its own reverb beats the probe inside it, and crossfades into it at the edge.
    ReverbZoneVolume z;
    z.Center = glm::vec3(100.0f, 0.0f, 0.0f);
    z.Shape = 1;
    z.Radius = 10.0f;
    z.FadeDistance = 4.0f;
    z.Class = SpaceClass::IndoorLarge;
    z.Reverb.Class = (int)SpaceClass::IndoorLarge;
    z.Reverb.Ir = "assets/Audio/IR/custom_hall.wav";
    z.Reverb.WetDb = 2.5f;
    z.Reverb.PreDelayMs = 40.0f;
    z.Reverb.HfDampDb = 6.0f;
    z.Reverb.LowCutHz = 150.0f;
    wa.Zones().Set({z});
    wa.SetListener(glm::vec3(100.0f, 0.0f, 0.0f));
    wa.Update(0.5f);
    const AudioEngine::ReverbLayerSpec& L = be.LastReverb.Layers[0];
    CHECK(be.LastReverb.Count == 1 && L.Ir == "assets/Audio/IR/custom_hall.wav" && std::fabs(L.WetDb - (bus.WetIndoorLargeDb + bus.WetTrimDb + 2.5f)) < 1e-3f);
    CHECK(L.PreDelayMs == 40.0f && L.HfDampDb == 6.0f && L.LowCutHz == 150.0f);
    // Walk out through the 4 m fade: two layers (the zone's IR, the probe's), weights summing to 1 and moving continuously; then one.
    float prevZoneWeight = 1.0f, worst = 0.0f;
    bool sawTwo = false;
    for (int i = 0; i <= 100; ++i) {
        wa.SetListener(glm::vec3(100.0f + 6.0f + 0.05f * (float)i, 0.0f, 0.0f));
        wa.Update(0.016f);
        const AudioEngine::ReverbSpec& r = be.LastReverb;
        float sum = 0.0f, zoneW = 0.0f;
        for (int k = 0; k < r.Count; ++k) {
            sum += r.Layers[k].Weight;
            if (r.Layers[k].Ir == "assets/Audio/IR/custom_hall.wav") zoneW = r.Layers[k].Weight;
        }
        CHECK(std::fabs(sum - 1.0f) < 1e-3f);
        sawTwo |= r.Count == 2;
        worst = std::max(worst, std::fabs(zoneW - prevZoneWeight));
        prevZoneWeight = zoneW;
    }
    CHECK(sawTwo && worst < 0.12f && be.LastReverb.Count == 1 && be.LastReverb.Layers[0].Ir == "assets/Audio/IR/indoor_small_1.wav");
    // The wet scale is a linear gain on every space's level; the bus off: the reverb is not driven.
    wa.Bus().WetScale = 0.5f;
    wa.SetListener(glm::vec3(0.0f, 1.5f, 0.0f));
    wa.Update(0.5f);
    CHECK(std::fabs(be.LastReverb.Layers[0].WetDb - (bus.WetIndoorSmallDb + bus.WetTrimDb - 6.0206f)) < 1e-2f);
    const int calls = be.ReverbCalls;
    wa.Bus().Enabled = false;
    wa.SetListener(glm::vec3(300.0f, 1.5f, 0.0f));
    wa.Update(0.5f);
    CHECK(be.ReverbCalls == calls);
    // No impulse response for a space (no manifest entry, no zone IR): the reverb is silently off there.
    wa.Bus().Enabled = true;
    wa.SetManifestForTest(SoundManifest{});
    wa.Update(0.5f);
    CHECK(be.LastReverb.Count == 0);
    wa.Stop();
}

void TestCasingContactGating() {
    auto t=ImpactAudioComponent{};
    CHECK(t.CasingMaxContacts == 2);
    // The first contacts of a case sound, the third does not; a soft touch is silent; a case that never lands fast enough is silent.
    CHECK(ImpactAudio::CasingContactAudible(t, 0, 3.0f) && ImpactAudio::CasingContactAudible(t, 1, 3.0f));
    CHECK(!ImpactAudio::CasingContactAudible(t, 2, 3.0f) && !ImpactAudio::CasingContactAudible(t, 5, 9.0f));
    CHECK(!ImpactAudio::CasingContactAudible(t, 0, t.CasingMinSpeed - 0.01f) && ImpactAudio::CasingContactAudible(t, 0, t.CasingMinSpeed));
    CHECK(!ImpactAudio::CasingContactAudible(t, -1, 3.0f));
    t.CasingMaxContacts = 3;
    CHECK(ImpactAudio::CasingContactAudible(t, 2, 3.0f)); // tunable
    t.CasingMaxContacts = 2;
    t.CasingsEnabled = false;
    CHECK(!ImpactAudio::CasingContactAudible(t, 0, 3.0f));
    t.CasingsEnabled = true;
    // Gain by impact speed: GainMin x volume at the minimum, volume at the full speed and above, rising between.
    CHECK(std::fabs(ImpactAudio::CasingGain(t, t.CasingMinSpeed) - t.CasingGainMin * t.CasingVolume) < 1e-4f);
    CHECK(std::fabs(ImpactAudio::CasingGain(t, t.CasingFullSpeed) - t.CasingVolume) < 1e-4f && std::fabs(ImpactAudio::CasingGain(t, 40.0f) - t.CasingVolume) < 1e-4f);
    float prev = 0.0f;
    for (float v = t.CasingMinSpeed; v <= t.CasingFullSpeed; v += 0.1f) {
        const float g = ImpactAudio::CasingGain(t, v);
        CHECK(g >= prev - 1e-6f);
        prev = g;
    }
    CHECK(ImpactAudio::IsShell(t, 0.009f) && !ImpactAudio::IsShell(t, 0.005f));
    // Through the weapon audio: the right set for the kind and the surface, 3D, only while it counts.
    FakeBackend be;
    WeaponAudio& wa = WeaponAudio::Get();
    wa.StartForTest("", &be);
    ImpactAudio& ia = ImpactAudio::Get();
    ia.StartForTest(t);
    for (const char* k : {"snd.casing.rifle.concrete", "snd.casing.rifle.wood", "snd.casing.shell.concrete", "snd.casing.shell.wood"})
        wa.KeySet(k, [&](SoundSet& s) { s.Files = {std::string(k) + ".wav"}; s.MaxVoices = 6; });
    World world;
    auto mk = [&](const char* name, const char* material = "") {
        const entt::entity e = world.Registry.create();
        world.Registry.emplace<NameComponent>(e).Name = name;
        if (*material) world.Registry.emplace<ColliderComponent>(e).Material = material;
        return (std::uint32_t)e;
    };
    const std::uint32_t floorWood = mk("Oak floor planks"), tile = mk("Bathroom tile"), slab = mk("Slab", "concrete.physmat");
    CHECK(ia.CasingContact(world, glm::vec3(3.0f, 0.0f, 0.0f), 3.0f, floorWood, false, 0));
    CHECK(be.Voices.size() == 1 && be.Voices[0].Voice.File == "snd.casing.rifle.wood.wav" && be.Voices[0].Voice.Spatial);
    CHECK(ia.CasingContact(world, glm::vec3(3.0f, 0.0f, 0.0f), 3.0f, slab, true, 1));
    CHECK(be.Voices.back().Voice.File == "snd.casing.shell.concrete.wav");
    CHECK(!ia.CasingContact(world, glm::vec3(3.0f, 0.0f, 0.0f), 3.0f, slab, false, 2)); // the third
    CHECK(!ia.CasingContact(world, glm::vec3(3.0f, 0.0f, 0.0f), 0.3f, slab, false, 0)); // too soft
    // A surface with no takes (tile) plays the default's.
    CHECK(ia.CasingContact(world, glm::vec3(3.0f, 0.0f, 0.0f), 3.0f, tile, false, 0) && be.Voices.back().Voice.File == "snd.casing.rifle.concrete.wav");
    CHECK(ia.Played().Casings == 3 && be.Voices.size() == 3);
    // Louder when it lands harder.
    be.Voices.clear();
    wa.Update(1.0f);
    SoundSet* wood = wa.KeySet("snd.casing.rifle.wood");
    wood->VolumeJitterDb = 0.0f;
    wood->FilePeakDb = {-30.0f};
    ia.CasingContact(world, glm::vec3(3.0f, 0.0f, 0.0f), 1.0f, floorWood, false, 0);
    ia.CasingContact(world, glm::vec3(3.0f, 0.0f, 0.0f), 5.0f, floorWood, false, 0);
    CHECK(be.Voices.size() == 2 && be.Voices[0].Voice.Volume < be.Voices[1].Voice.Volume);
    // Voice cap: past Max Voices the oldest is stolen.
    be.Voices.clear();
    wa.Player().StopAll();
    wood->StealFadeTime = 0.0f;
    for (int i = 0; i < 10; ++i) ia.CasingContact(world, glm::vec3(3.0f, 0.0f, 0.0f), 3.0f, floorWood, false, 0);
    CHECK(be.Live() <= 6);
    ia.Stop();
    wa.Stop();
}

void TestImpactSurfaceMappingAndFlesh() {
    auto t=ImpactAudioComponent{};
    FakeBackend be;
    WeaponAudio& wa = WeaponAudio::Get();
    wa.StartForTest("", &be);
    ImpactAudio& ia = ImpactAudio::Get();
    ia.StartForTest(t);
    World world;
    auto mk = [&](const char* name, const char* material, const char* tag) {
        const entt::entity e = world.Registry.create();
        world.Registry.emplace<NameComponent>(e).Name = name;
        if (*material) world.Registry.emplace<ColliderComponent>(e).Material = material;
        if (*tag) world.Registry.emplace<TagComponent>(e).Tag = tag;
        return (std::uint32_t)e;
    };
    // Surface from material, tag, then name; the default when nothing matches; a dead / null entity is the default.
    CHECK(ia.SurfaceOf(world, mk("Wall", "metal_sheet.physmat", "")) == "metal");
    CHECK(ia.SurfaceOf(world, mk("Wall", "", "Glass")) == "glass");
    CHECK(ia.SurfaceOf(world, mk("Garden dirt mound", "", "")) == "dirt");
    CHECK(ia.SurfaceOf(world, mk("Plank wall", "", "")) == "wood");
    CHECK(ia.SurfaceOf(world, mk("Thing", "", "")) == "concrete");
    CHECK(ia.SurfaceOf(world, 0xFFFFFFFFu) == "concrete" && ia.SurfaceOf(world, 12345u) == "concrete");
    t.SurfaceTable = "wood=thing;metal=wall";
    ia.SetTuning(t);
    CHECK(ia.SurfaceOf(world, mk("Thing", "", "")) == "wood" && ia.SurfaceOf(world, mk("Wall", "", "")) == "metal"); // the table is the component's
    t=ImpactAudioComponent{};
    ia.SetTuning(t);
    // Impact plays its surface's set at the hit point, 3D; surfaces with no takes use the default; two within the interval are one.
    for (const char* s : {"concrete", "metal", "flesh"})
        wa.KeySet(std::string("snd.impact.") + s, [&](SoundSet& set) { set.Files = {std::string(s) + ".wav"}; set.MaxVoices = 8; });
    const std::uint32_t steel = mk("Door", "steel.physmat", ""), sand = mk("Sandbag", "", "sand"), crate = mk("Crate", "", "");
    CHECK(ia.Impact(world, steel, glm::vec3(1.0f, 2.0f, 3.0f)));
    CHECK(be.Voices.size() == 1 && be.Voices[0].Voice.File == "metal.wav" && be.Voices[0].Voice.Spatial && be.Voices[0].Voice.Position == glm::vec3(1.0f, 2.0f, 3.0f));
    CHECK(!ia.Impact(world, steel, glm::vec3(1.0f, 2.0f, 3.0f))); // the same surface within 30 ms: one voice (a shotgun's pellets)
    wa.Update(0.1f);
    CHECK(ia.Impact(world, sand, glm::vec3(0.0f)) && be.Voices.back().Voice.File == "concrete.wav"); // dirt has no takes here: the default's
    wa.Update(0.1f);
    CHECK(ia.Impact(world, crate, glm::vec3(0.0f)) && be.Voices.back().Voice.File == "concrete.wav");
    // Flesh: the recording replaces the placeholder (true = handled, the caller plays nothing else); false = the caller's placeholder.
    CHECK(ia.Flesh(glm::vec3(0.0f), false, 0.7f) && be.Voices.back().Voice.File == "flesh.wav" && be.Voices.back().Voice.Spatial);
    CHECK(ia.Flesh(glm::vec3(0.0f), true, 0.7f) && !be.Voices.back().Voice.Spatial);
    t.FleshUsesRecordings = false;
    ia.SetTuning(t);
    CHECK(!ia.Flesh(glm::vec3(0.0f), false, 1.0f));
    t.FleshUsesRecordings = true;
    t.ImpactsEnabled = false;
    ia.SetTuning(t);
    CHECK(!ia.Impact(world, steel, glm::vec3(0.0f)) && ia.Flesh(glm::vec3(0.0f), false, 1.0f)); // the flesh hit has its own switch
    ia.Stop();
    CHECK(!ia.Impact(world, steel, glm::vec3(0.0f)) && !ia.Flesh(glm::vec3(0.0f), false, 1.0f)); // stopped: silent
    wa.Stop();
}

void TestFlybyRadiusAndNoDoubling() {
    auto t=ImpactAudioComponent{};
    // Gain: full at a graze, FlybyFarGain at the radius, gone beyond.
    CHECK(std::fabs(ImpactAudio::FlybyGain(t, 0.0f) - t.FlybyVolume) < 1e-5f);
    CHECK(std::fabs(ImpactAudio::FlybyGain(t, t.FlybyRadius) - t.FlybyVolume * t.FlybyFarGain) < 1e-4f);
    CHECK(ImpactAudio::FlybyGain(t, t.FlybyRadius + 0.01f) == 0.0f);
    CHECK(ImpactAudio::FlybyGain(t, 1.0f) < ImpactAudio::FlybyGain(t, 0.2f) && ImpactAudio::FlybyGain(t, 4.0f) < ImpactAudio::FlybyGain(t, 1.0f));
    FakeBackend be;
    WeaponAudio& wa = WeaponAudio::Get();
    wa.StartForTest("", &be);
    ImpactAudio& ia = ImpactAudio::Get();
    ia.StartForTest(t);
    // No flyby recordings: false, so the caller's placeholder whizz plays (and there is no flyby voice).
    CHECK(!ia.Flyby(glm::vec3(1.0f, 1.0f, 0.0f), 0.5f) && be.Voices.empty());
    wa.KeySet("snd.flyby")->Files = {"flyby.wav"};
    CHECK(ia.FlybyRadius() == t.FlybyRadius);
    // Within the radius: one recorded flyby, handled (true: the caller plays no placeholder).
    CHECK(ia.Flyby(glm::vec3(1.0f, 1.0f, 0.0f), 0.5f) && be.Voices.size() == 1 && be.Voices[0].Voice.Spatial && be.Voices[0].Voice.File == "flyby.wav");
    // A second inside the minimum interval is swallowed - still "handled", so the placeholder does not pick it up.
    CHECK(ia.Flyby(glm::vec3(1.0f, 1.0f, 0.0f), 0.5f) && be.Voices.size() == 1);
    wa.Update(0.1f);
    CHECK(ia.Flyby(glm::vec3(1.0f, 1.0f, 0.0f), 0.5f) && be.Voices.size() == 2);
    // Beyond the radius: not heard (false), not even by the placeholder (CombatFx keeps that to 1.6 m).
    wa.Update(0.1f);
    CHECK(!ia.Flyby(glm::vec3(8.0f, 1.0f, 0.0f), t.FlybyRadius + 0.5f) && be.Voices.size() == 2);
    // The radius is a setting.
    t.FlybyRadius = 12.0f;
    ia.SetTuning(t);
    CHECK(ia.Flyby(glm::vec3(8.0f, 1.0f, 0.0f), 10.0f) && be.Voices.size() == 3 && ia.FlybyRadius() == 12.0f);
    t.FlybyEnabled = false;
    ia.SetTuning(t);
    wa.Update(0.1f);
    CHECK(!ia.Flyby(glm::vec3(1.0f, 1.0f, 0.0f), 0.5f) && ia.FlybyRadius() == 0.0f);
    ia.Stop();
    wa.Stop();
}


// --- movable zones and portals ---------------------------------------------------------------------------------------

entt::entity MakeZone(World& world, const glm::vec3& at, int tailClass, const glm::vec3& extents, const char* name = "Zone", float fade = 0.0f) {
    const entt::entity e = world.Registry.create();
    world.Registry.emplace<TransformComponent>(e).Position = at;
    world.Registry.emplace<NameComponent>(e).Name = name;
    ReverbZoneComponent& z = world.Registry.emplace<ReverbZoneComponent>(e);
    z.TailClass = tailClass;
    z.Extents = extents;
    z.FadeDistance = fade;
    return e;
}
entt::entity MakePortal(World& world, const glm::vec3& at, float yawDeg, float open = 1.0f) {
    const entt::entity e = world.Registry.create();
    TransformComponent& t = world.Registry.emplace<TransformComponent>(e);
    t.Position = at;
    t.SetRotationEuler(glm::vec3(0.0f, yawDeg, 0.0f));
    world.Registry.emplace<NameComponent>(e).Name = "Portal";
    ReverbPortalComponent& p = world.Registry.emplace<ReverbPortalComponent>(e);
    p.Extents = glm::vec3(1.0f, 1.2f, 0.1f);
    p.OpenAmount = open;
    return e;
}

void TestAmbienceBed() {
    // Speakers at fixed compass points round the listener: north +Z, east +X, south, west.
    CHECK(AmbienceBed::SpeakerOffset(0, 15.0f, 2.0f) == glm::vec3(0.0f, 2.0f, 15.0f));
    CHECK(AmbienceBed::SpeakerOffset(1, 15.0f, 2.0f) == glm::vec3(15.0f, 2.0f, 0.0f));
    CHECK(AmbienceBed::SpeakerOffset(2, 15.0f, 2.0f) == glm::vec3(0.0f, 2.0f, -15.0f));
    CHECK(AmbienceBed::SpeakerOffset(3, 15.0f, 2.0f) == glm::vec3(-15.0f, 2.0f, 0.0f));
    // Indoors: the share indoor zones claim; outdoor zones and no zone count nothing.
    ReverbZoneVolume room, yard;
    room.Shape = yard.Shape = 1;
    room.Radius = 5.0f;
    room.FadeDistance = 0.0f;
    room.Class = SpaceClass::IndoorSmall;
    room.Priority = 1;
    yard.Radius = 50.0f;
    yard.FadeDistance = 0.0f;
    yard.Class = SpaceClass::OutdoorOpen;
    ReverbZones zones;
    zones.Set({yard, room});
    CHECK(std::fabs(AmbienceBed::IndoorShare(zones.Mix(glm::vec3(0.0f)), zones) - 1.0f) < 1e-4f);
    CHECK(AmbienceBed::IndoorShare(zones.Mix(glm::vec3(20.0f, 0.0f, 0.0f)), zones) == 0.0f);
    CHECK(AmbienceBed::IndoorShare(zones.Mix(glm::vec3(200.0f, 0.0f, 0.0f)), zones) == 0.0f);
    AmbienceBedComponent c;
    CHECK(std::fabs(AmbienceBed::IndoorGain(c, 0.0f) - 1.0f) < 1e-6f && std::fabs(AmbienceBed::IndoorGain(c, 1.0f) - std::pow(10.0f, -0.5f)) < 1e-5f);
    CHECK(std::fabs(AmbienceBed::IndoorCutoff(c, 0.0f) - 20000.0f) < 1.0f && std::fabs(AmbienceBed::IndoorCutoff(c, 1.0f) - 4000.0f) < 1.0f);
    const float half = AmbienceBed::IndoorCutoff(c, 0.5f);
    CHECK(std::fabs(half - std::sqrt(20000.0f * 4000.0f)) < 1.0f); // log-interpolated
    // The crickets must survive indoors: the default cutoff stays above the bed's band (2.5 kHz and up).
    CHECK(c.IndoorCutoffHz >= 2500.0f && c.IndoorGainDb > -20.0f);

    // Runtime: one variant per speaker, looping on the Ambient bus, filtered, following the listener; fading in; muffled indoors.
    FakeBackend fb;
    SoundPlayer player(&fb);
    SoundSet set = MakeSet("snd.amb.test_bed", {"n.wav", "e.wav", "s.wav", "w.wav"}, 4);
    set.Loop = true;
    set.Bus = AudioEngine::Bus::Ambient;
    c.FadeIn = 1.0f;
    c.Glide = 0.0f; // (the glide has its own checks below)
    AmbienceBed bed;
    bed.Start(c);
    CHECK(bed.Active());
    glm::vec3 l(10.0f, 0.0f, -3.0f);
    bed.Update(0.5f, l, 0.0f, player, &set);
    CHECK(fb.Live() == 4);
    const char* order[4] = {"n.wav", "e.wav", "s.wav", "w.wav"};
    for (int i = 0; i < 4; ++i) {
        const FakeBackend::V& v = fb.Voices[(size_t)i];
        CHECK(v.Voice.File == order[i] && v.Voice.Loop && v.Voice.Spatial && v.Voice.Occlusion && v.Voice.Bus == AudioEngine::Bus::Ambient);
        CHECK(std::fabs(v.Volume - v.Voice.Volume * 0.5f) < 1e-5f); // half way through the fade-in
    }
    CHECK(fb.Positions.back().second == l + AmbienceBed::SpeakerOffset(3, c.Radius, c.Height));
    l += glm::vec3(3.0f, 0.0f, 4.0f);
    bed.Update(0.6f, l, 1.0f, player, &set);
    CHECK(fb.Live() == 4 && fb.Voices.size() == 4); // the same voices, moved
    CHECK(fb.Positions.back().second == l + AmbienceBed::SpeakerOffset(3, c.Radius, c.Height));
    CHECK(std::fabs(fb.Occlusion.back().second - 4000.0f) < 1.0f);
    CHECK(std::fabs(fb.Voices[0].Volume - fb.Voices[0].Voice.Volume * std::pow(10.0f, -0.5f)) < 1e-5f); // faded in, indoors
    bed.Stop(player);
    CHECK(fb.Live() == 0 && !bed.Active());
    // Glide: the first frame takes the target, then the indoor amount moves at most dt / Glide a frame - no snap at a doorway.
    c.Glide = 1.5f;
    bed.Start(c);
    bed.Update(0.1f, l, 0.0f, player, &set);
    CHECK(bed.Indoor() == 0.0f);
    bed.Update(0.3f, l, 1.0f, player, &set);
    CHECK(std::fabs(bed.Indoor() - 0.2f) < 1e-5f);
    for (int i = 0; i < 20; ++i) bed.Update(0.1f, l, 1.0f, player, &set);
    CHECK(bed.Indoor() == 1.0f);
    bed.Update(0.75f, l, 0.0f, player, &set);
    CHECK(std::fabs(bed.Indoor() - 0.5f) < 1e-5f);
    bed.Stop(player);
    // Door relief: an open portal between an indoor zone and the outside opens the bed by its open amount and nearness.
    {
        World world;
        MakeZone(world, glm::vec3(0.0f, 0.0f, 6.0f), (int)SpaceClass::IndoorSmall, glm::vec3(5.0f), "House");
        const entt::entity door = MakePortal(world, glm::vec3(0.0f, 0.0f, 0.5f), 0.0f, 1.0f); // in the house's wall at z = 1
        ReverbZones z2;
        z2.Build(world);
        CHECK(z2.Portals().size() == 1);
        CHECK(std::fabs(AmbienceBed::DoorRelief(z2, glm::vec3(0.0f, 0.0f, 2.5f), 4.0f) - 0.5f) < 1e-4f); // 2 m in: half open
        CHECK(AmbienceBed::DoorRelief(z2, glm::vec3(0.0f, 0.0f, 9.0f), 4.0f) == 0.0f);                   // deep inside
        CHECK(AmbienceBed::DoorRelief(z2, glm::vec3(0.0f, 0.0f, 2.5f), 0.0f) == 0.0f);                   // off
        world.Registry.get<ReverbPortalComponent>(door).OpenAmount = 0.0f;
        z2.Refresh(world);
        CHECK(AmbienceBed::DoorRelief(z2, glm::vec3(0.0f, 0.0f, 2.5f), 4.0f) == 0.0f);                   // shut
    }
    // Off, or no sound: nothing plays.
    AmbienceBedComponent off;
    off.Enabled = false;
    const size_t started = fb.Voices.size();
    bed.Start(off);
    bed.Update(0.1f, l, 0.0f, player, &set);
    CHECK(fb.Voices.size() == started);
}

void TestPortalFollowsItsDoor() {
    // A portal naming an Openable takes how far that door is open as its Open Amount, every Refresh, once the door has started.
    World world;
    MakeZone(world, glm::vec3(0.0f, 0.0f, -6.0f), (int)SpaceClass::IndoorSmall, glm::vec3(5.0f), "Room");
    const entt::entity portal = MakePortal(world, glm::vec3(0.0f), 0.0f, 0.25f);
    world.Registry.get<ReverbPortalComponent>(portal).Door = "Front Door";
    const entt::entity door = world.Registry.create();
    world.Registry.emplace<TransformComponent>(door);
    world.Registry.emplace<NameComponent>(door).Name = "Front Door";
    OpenableComponent& o = world.Registry.emplace<OpenableComponent>(door);
    ReverbZones zones;
    zones.Build(world);
    CHECK(zones.Portals().size() == 1 && zones.Portals()[0].DoorEntity == (unsigned)door);
    CHECK(std::fabs(zones.Portals()[0].Open - 0.25f) < 1e-6f); // not started yet: Open Amount as set
    o.Started = true;
    o.Progress = 0.35f;
    CHECK(zones.Refresh(world) && std::fabs(zones.Portals()[0].Open - 0.35f) < 1e-6f);
    CHECK(!zones.Refresh(world)); // the door holds still: nothing to do
    o.Progress = 0.0f;
    CHECK(zones.Refresh(world) && zones.Portals()[0].Open == 0.0f); // shut
    o.Progress = 1.0f;
    CHECK(zones.Refresh(world) && zones.Portals()[0].Open == 1.0f);
    // No such door: the portal keeps its own Open Amount.
    world.Registry.get<ReverbPortalComponent>(portal).Door = "Nowhere";
    CHECK(zones.Refresh(world) && zones.Portals()[0].DoorEntity == 0xFFFFFFFFu && std::fabs(zones.Portals()[0].Open - 0.25f) < 1e-6f);
}

void TestZonesMoveAtRuntime() {
    World world;
    const entt::entity zone = MakeZone(world, glm::vec3(100.0f, 0.0f, 0.0f), (int)SpaceClass::IndoorLarge, glm::vec3(5.0f));
    ReverbZones zones;
    zones.Build(world);
    CHECK(zones.Zones().size() == 1 && zones.Mix(glm::vec3(100.0f, 0.0f, 0.0f)).Weights[(int)SpaceClass::IndoorLarge] == 1.0f);
    CHECK(zones.Mix(glm::vec3(200.0f, 0.0f, 0.0f)).ProbeShare == 1.0f);
    // Nothing changed: nothing is done.
    CHECK(!zones.Refresh(world) && !zones.LastRefreshRebuilt());
    // The entity moves: the very next Refresh re-reads it in place - the zone vector is not touched, so nothing is allocated.
    const ReverbZoneVolume* before = zones.Zones().data();
    const size_t cap = zones.Zones().capacity();
    world.Registry.get<TransformComponent>(zone).Position = glm::vec3(200.0f, 0.0f, 0.0f);
    CHECK(zones.Refresh(world) && !zones.LastRefreshRebuilt());
    CHECK(zones.Zones().data() == before && zones.Zones().capacity() == cap);
    CHECK(zones.Mix(glm::vec3(100.0f, 0.0f, 0.0f)).ProbeShare == 1.0f);                                 // gone from where it was
    CHECK(zones.Mix(glm::vec3(200.0f, 0.0f, 0.0f)).Weights[(int)SpaceClass::IndoorLarge] == 1.0f);       // here now
    // Rotated, resized: the same cheap path.
    TransformComponent& t = world.Registry.get<TransformComponent>(zone);
    t.SetRotationEuler(glm::vec3(0.0f, 90.0f, 0.0f));
    world.Registry.get<ReverbZoneComponent>(zone).Extents = glm::vec3(2.0f, 5.0f, 9.0f); // 9 m along local z = world x after the turn
    CHECK(zones.Refresh(world) && !zones.LastRefreshRebuilt() && zones.Zones().data() == before);
    CHECK(zones.Mix(glm::vec3(207.0f, 0.0f, 0.0f)).ClaimCount == 1 && zones.Mix(glm::vec3(200.0f, 0.0f, 3.0f)).ClaimCount == 0);
    // Zones that appear, go or are switched off rebuild (rare).
    const entt::entity second = MakeZone(world, glm::vec3(0.0f), (int)SpaceClass::IndoorSmall, glm::vec3(3.0f), "Second");
    CHECK(zones.Refresh(world) && zones.LastRefreshRebuilt() && zones.Zones().size() == 2);
    CHECK(zones.Mix(glm::vec3(0.0f)).Weights[(int)SpaceClass::IndoorSmall] == 1.0f);
    world.Registry.get<ReverbZoneComponent>(second).Enabled = false;
    CHECK(zones.Refresh(world) && zones.LastRefreshRebuilt() && zones.Zones().size() == 1);
    world.Registry.get<ReverbZoneComponent>(second).Enabled = true;
    world.Registry.get<ReverbZoneComponent>(second).Priority = 5; // a priority change re-sorts
    CHECK(zones.Refresh(world) && zones.Zones().size() == 2 && zones.Zones()[0].Priority == 5);
    world.Registry.destroy(second);
    CHECK(zones.Refresh(world) && zones.Zones().size() == 1);
    CHECK(!zones.Refresh(world));
    // A parented zone follows its parent.
    // Through the weapon audio: the reverb the listener hears changes the frame after the zone moves.
    FakeBackend be;
    WeaponAudio& wa = WeaponAudio::Get();
    wa.StartForTest("", &be);
    wa.SetManifestForTest(IrManifest());
    wa.SetWorld(&world);
    wa.Zones().Build(world);
    BoxRoom field{{-5000.0f, -50.0f, -5000.0f}, {5000.0f, 500.0f, 5000.0f}};
    wa.ListenerProbe().SetRayFn(field.Fn());
    wa.SetListener(glm::vec3(200.0f, 0.0f, 0.0f));
    wa.Update(0.5f);
    CHECK(be.LastReverb.Count == 1 && be.LastReverb.Layers[0].Ir == "assets/Audio/IR/indoor_large_1.wav");
    world.Registry.get<TransformComponent>(zone).Position = glm::vec3(900.0f, 0.0f, 0.0f);
    wa.Update(0.016f);
    CHECK(be.LastReverb.Count == 1 && be.LastReverb.Layers[0].Ir == "assets/Audio/IR/outdoor_open_1.wav");
    wa.Stop();
}

void TestPortalPathsAndLoss() {
    World world;
    // Room A x in [-5, 6.5], room B x in [5.5, 17]; a portal at x = 6 facing +x (into B); a third room C beyond B with no portal to it.
    const entt::entity roomA = MakeZone(world, glm::vec3(0.75f, 0.0f, 0.0f), (int)SpaceClass::IndoorSmall, glm::vec3(5.75f, 3.0f, 6.0f), "RoomA");
    const entt::entity roomB = MakeZone(world, glm::vec3(11.25f, 0.0f, 0.0f), (int)SpaceClass::IndoorLarge, glm::vec3(5.75f, 3.0f, 6.0f), "RoomB");
    MakeZone(world, glm::vec3(60.0f, 0.0f, 0.0f), (int)SpaceClass::IndoorSmall, glm::vec3(5.0f), "RoomC");
    const entt::entity portal = MakePortal(world, glm::vec3(6.0f, 0.0f, 0.0f), 90.0f);
    ReverbZones z;
    z.Build(world);
    CHECK(z.Zones().size() == 3 && z.Portals().size() == 1);
    const ReverbPortalVolume& pv = z.Portals()[0];
    CHECK(glm::length(pv.Normal - glm::vec3(1.0f, 0.0f, 0.0f)) < 1e-4f);                   // faces +x
    CHECK(pv.RoomA == (unsigned)roomA && pv.RoomB == (unsigned)roomB);                      // the zones found on its two sides
    const glm::vec3 src(-3.0f, 0.0f, 0.0f), lis(14.0f, 0.0f, 0.0f);
    PortalPath path;
    CHECK(z.FindPath(src, lis, path) && path.Count == 1 && path.SourceRoom == (unsigned)roomA && path.ListenerRoom == (unsigned)roomB);
    // Heard from the portal, as far away as the way round: the direction of the portal, the path's length.
    CHECK(std::fabs(path.Length - (9.0f + 8.0f)) < 1e-3f);
    CHECK(std::fabs(glm::length(path.Virtual - lis) - path.Length) < 1e-3f && glm::normalize(path.Virtual - lis).x < -0.99f);
    CHECK(path.Gain > 0.97f && path.CutoffHz > 19000.0f); // an open doorway straight through: no loss
    // The sound has to bend round the opening: quieter and darker; the more, the more.
    PortalPath bent;
    CHECK(z.FindPath(glm::vec3(3.0f, 0.0f, 5.0f), glm::vec3(8.0f, 0.0f, 5.0f), bent)); // in from one side of the door, out the same side: ~127 degrees
    CHECK(bent.Gain < 0.8f && bent.CutoffHz < 18000.0f);
    PortalPath nearBend;
    CHECK(z.FindPath(glm::vec3(3.0f, 0.0f, 1.0f), glm::vec3(9.0f, 0.0f, -1.0f), nearBend) && nearBend.Gain > bent.Gain && nearBend.CutoffHz > bent.CutoffHz);
    // A closed portal lets very little through; half open lies between.
    world.Registry.get<ReverbPortalComponent>(portal).OpenAmount = 0.0f;
    CHECK(z.Refresh(world));
    PortalPath shut;
    CHECK(z.FindPath(src, lis, shut) && shut.Gain < 0.04f && shut.Gain > 0.02f && shut.CutoffHz < 600.0f); // -30 dB, 500 Hz
    world.Registry.get<ReverbPortalComponent>(portal).OpenAmount = 0.5f;
    z.Refresh(world);
    PortalPath half;
    CHECK(z.FindPath(src, lis, half) && half.Gain < path.Gain && half.Gain > shut.Gain && half.CutoffHz < path.CutoffHz && half.CutoffHz > shut.CutoffHz);
    // No portal between the rooms (C), the same room, a listener outside every zone: no path - the direct sound, with occlusion.
    PortalPath none;
    CHECK(!z.FindPath(src, glm::vec3(60.0f, 0.0f, 0.0f), none) && !none.Valid);
    CHECK(!z.FindPath(glm::vec3(-3.0f, 0.0f, 0.0f), glm::vec3(2.0f, 0.0f, 3.0f), none)); // same room
    CHECK(!z.FindPath(src, glm::vec3(500.0f, 0.0f, 0.0f), none));                         // outside: this portal does not open to it
    // A disabled portal is not there.
    world.Registry.get<ReverbPortalComponent>(portal).Enabled = false;
    CHECK(z.Refresh(world) && z.Portals().empty() && !z.FindPath(src, lis, none));
    world.Registry.get<ReverbPortalComponent>(portal).Enabled = true;
    z.Refresh(world);
    // Two hops: C joined to B by a second portal; a sound in A reaches a listener in C through both, the shortest way.
    const entt::entity portal2 = MakePortal(world, glm::vec3(54.5f, 0.0f, 0.0f), -90.0f);
    world.Registry.get<ReverbZoneComponent>(roomB).Extents = glm::vec3(24.5f, 3.0f, 6.0f); // B reaches to C's door (x 5.5 .. 54.5)
    world.Registry.get<TransformComponent>(roomB).Position = glm::vec3(30.0f, 0.0f, 0.0f);
    (void)portal2;
    z.Refresh(world);
    PortalPath two;
    CHECK(z.FindPath(src, glm::vec3(60.0f, 0.0f, 0.0f), two) && two.Count == 2 && two.Gain <= 1.0f && two.Length > 62.9f);
    // Moving the portal re-resolves its rooms: shifted into A's middle it no longer sits on the boundary.
    world.Registry.get<TransformComponent>(portal).Position = glm::vec3(-1.0f, 0.0f, 0.0f);
    CHECK(z.Refresh(world));
    auto byEntity = [&](entt::entity e) -> const ReverbPortalVolume& {
        for (const ReverbPortalVolume& p : z.Portals())
            if (p.Entity == (unsigned)e) return p;
        return z.Portals()[0];
    };
    CHECK(byEntity(portal).RoomA == (unsigned)roomA && byEntity(portal).RoomB == (unsigned)roomA); // both sides are room A now
    // Named rooms override the sides.
    world.Registry.get<ReverbPortalComponent>(portal).RoomA = "RoomA";
    world.Registry.get<ReverbPortalComponent>(portal).RoomB = "RoomB";
    z.Refresh(world);
    CHECK(byEntity(portal).RoomA == (unsigned)roomA && byEntity(portal).RoomB == (unsigned)roomB);
}

void TestPortalVoicesAndFallback() {
    World world;
    const entt::entity roomA = MakeZone(world, glm::vec3(0.75f, 0.0f, 0.0f), (int)SpaceClass::IndoorSmall, glm::vec3(5.75f, 3.0f, 6.0f), "RoomA");
    ReverbZoneComponent& zb = world.Registry.get<ReverbZoneComponent>(MakeZone(world, glm::vec3(11.25f, 0.0f, 0.0f), (int)SpaceClass::IndoorLarge, glm::vec3(5.75f, 3.0f, 6.0f), "RoomB"));
    zb.ReverbMode = 1;
    zb.Ir = "assets/Audio/IR/room_b.wav";
    zb.WetDb = 1.5f;
    MakeZone(world, glm::vec3(60.0f, 0.0f, 0.0f), (int)SpaceClass::IndoorSmall, glm::vec3(5.0f), "RoomC");
    const entt::entity portal = MakePortal(world, glm::vec3(6.0f, 0.0f, 0.0f), 90.0f);
    (void)roomA;
    FakeBackend be;
    WeaponAudio& wa = WeaponAudio::Get();
    wa.StartForTest("", &be);
    wa.SetManifestForTest(IrManifest());
    wa.SetWorld(&world);
    wa.Zones().Build(world);
    SoundPlayer& pl = wa.Player();
    pl.SetPathFn([&](const glm::vec3& l, const glm::vec3& s) { return wa.PathForTest(l, s); });
    BoxRoom field{{-5000.0f, -50.0f, -5000.0f}, {5000.0f, 500.0f, 5000.0f}};
    wa.ListenerProbe().SetRayFn(field.Fn());
    SoundSet* s = wa.KeySet("snd.impact.concrete", [](SoundSet& set) { set.Files = {"i.wav"}; set.MaxVoices = 64; set.VolumeJitterDb = 0.0f; });
    // The listener in B. A sound in A is heard from the portal, with the portal's loss, and sends to the remote room's reverb.
    pl.SetListener(glm::vec3(14.0f, 0.0f, 0.0f));
    wa.SetListener(glm::vec3(14.0f, 0.0f, 0.0f));
    wa.PlayKeyed(*s, glm::vec3(5.0f, 0.0f, 5.0f), false, 1.0f); // bent round the opening
    CHECK(be.Voices.size() == 1);
    const SoundVoice& v = be.Voices[0].Voice;
    PortalPath pp;
    CHECK(wa.Zones().FindPath(glm::vec3(5.0f, 0.0f, 5.0f), glm::vec3(14.0f, 0.0f, 0.0f), pp));
    CHECK(glm::length(v.Position - pp.Virtual) < 1e-3f && v.ReverbBus == 1 && std::fabs(v.PortalGain - pp.Gain) < 1e-4f && v.OcclusionHz < 19000.0f);
    CHECK(v.PortalGain < 1.0f && v.Spatial);
    // The same sound with the listener in the sound's own room: the direct path, the listener's reverb, nothing taken off.
    pl.SetListener(glm::vec3(-3.0f, 0.0f, 0.0f));
    be.Voices.clear();
    wa.PlayKeyed(*s, glm::vec3(5.0f, 0.0f, 5.0f), false, 1.0f);
    CHECK(be.Voices.size() == 1 && be.Voices[0].Voice.Position == glm::vec3(5.0f, 0.0f, 5.0f) && be.Voices[0].Voice.ReverbBus == 0 && be.Voices[0].Voice.PortalGain == 1.0f);
    // No portal to the room the listener is in (C): the direct path, the occlusion low-pass applies when geometry is in the way.
    bool wall = true;
    pl.SetBlockedFn([&](const glm::vec3&, const glm::vec3&) { return wall; });
    pl.SetListener(glm::vec3(60.0f, 0.0f, 0.0f));
    be.Voices.clear();
    wa.PlayKeyed(*s, glm::vec3(5.0f, 0.0f, 5.0f), false, 1.0f);
    CHECK(be.Voices.size() == 1 && be.Voices[0].Voice.ReverbBus == 0 && be.Voices[0].Voice.PortalGain == 1.0f);
    CHECK(be.Voices[0].Voice.Position == glm::vec3(5.0f, 0.0f, 5.0f) && std::fabs(be.Voices[0].Voice.OcclusionHz - 900.0f) < 1.0f);
    pl.SetBlockedFn(nullptr);
    pl.StopAll();

    // The remote room's reverb: running while a portal voice plays, with the source room's preset; it rings out after.
    pl.SetListener(glm::vec3(14.0f, 0.0f, 0.0f));
    wa.SetListener(glm::vec3(14.0f, 0.0f, 0.0f));
    be.Voices.clear();
    be.RemoteActive = false;
    wa.PlayKeyed(*s, glm::vec3(-3.0f, 0.0f, 0.0f), false, 1.0f);
    wa.Update(0.1f);
    CHECK(be.RemoteActive && be.RemoteCalls >= 1);
    CHECK(be.LastRemote.Count == 1 && be.LastRemote.Layers[0].Ir == "assets/Audio/IR/indoor_small_1.wav"); // room A's reverb
    CHECK(be.LastReverb.Count == 1 && be.LastReverb.Layers[0].Ir == "assets/Audio/IR/room_b.wav");          // the listener's own room (B, custom) on the main bus
    be.Voices[0].Playing = false; // the voice ends
    wa.Update(1.0f);
    CHECK(be.RemoteActive); // still ringing
    wa.Update(wa.Bus().RemoteReverbHold + 1.0f);
    CHECK(!be.RemoteActive);

    // A door closing: the voice's gain glides down to the closed portal's, and the low-pass with it; opening brings it back. Not a jump.
    pl.StopAll();
    be.Voices.clear();
    be.Occlusion.clear();
    wa.PlayKeyed(*s, glm::vec3(-3.0f, 0.0f, 0.0f), false, 1.0f);
    const float openGain = be.Voices[0].Voice.PortalGain;
    CHECK(openGain > 0.95f);
    world.Registry.get<ReverbPortalComponent>(portal).OpenAmount = 0.0f;
    float first = 1.0f;
    for (int i = 0; i < 400 && be.Occlusion.empty(); ++i) wa.Update(0.016f);
    if (!be.Occlusion.empty()) first = be.LastGain;
    CHECK(first < openGain && first > 0.2f); // the first step is not the whole way
    for (int i = 0; i < 200; ++i) wa.Update(0.016f);
    CHECK(be.LastGain < 0.04f && be.Occlusion.back().second < 600.0f); // shut: -30 dB, ~500 Hz
    world.Registry.get<ReverbPortalComponent>(portal).OpenAmount = 1.0f;
    for (int i = 0; i < 300; ++i) wa.Update(0.016f);
    CHECK(be.LastGain > 0.95f && be.Occlusion.back().second > 15000.0f);
    // The portal voice's apparent position follows the path: the listener walking across room B moves it (the backend
    // is told). (A door opening or closing changes the path's loss, not where the portal is heard from.)
    be.Positions.clear();
    for (int i = 0; i < 60; ++i) {
        pl.SetListener(glm::vec3(14.0f, 0.0f, -3.0f + 0.1f * (float)i));
        wa.SetListener(glm::vec3(14.0f, 0.0f, -3.0f + 0.1f * (float)i));
        wa.Update(0.016f);
    }
    CHECK(!be.Positions.empty());
    // Portals off in the component: the direct path again.
    wa.Bus().PortalsEnabled = false;
    pl.StopAll();
    be.Voices.clear();
    wa.PlayKeyed(*s, glm::vec3(-3.0f, 0.0f, 0.0f), false, 1.0f);
    CHECK(be.Voices[0].Voice.ReverbBus == 0 && be.Voices[0].Voice.Position == glm::vec3(-3.0f, 0.0f, 0.0f));
    wa.Stop();
}

// --- convolution reverb, limiter, meters, mix_db, ambience (the sound engine, round SE-1) -------------------------------------------

// A decaying noise burst: an impulse response fixture (a test signal, not engine audio).
std::vector<float> NoiseIr(int n, float rt60Seconds, std::uint32_t seed, int rate = 48000) {
    Lcg rng;
    rng.S = seed;
    std::vector<float> h((size_t)n);
    for (int i = 0; i < n; ++i) h[(size_t)i] = rng.Next() * std::exp(-6.9078f * (float)i / (rt60Seconds * (float)rate));
    return h;
}

void ProcessInBlocks(Convolver& c, const std::vector<float>& in, std::vector<float>& l, std::vector<float>& r, int sleepMs = 0) {
    const int sizes[] = {480, 37, 1024, 256, 255, 4096, 1}; // an audio callback is not a multiple of anything
    l.assign(in.size(), 0.0f);
    r.assign(in.size(), 0.0f);
    size_t pos = 0;
    int k = 0;
    while (pos < in.size()) {
        const size_t b = std::min((size_t)sizes[k++ % 7], in.size() - pos);
        c.Process(in.data() + pos, l.data() + pos, r.data() + pos, (int)b);
        pos += b;
        if (sleepMs > 0) std::this_thread::sleep_for(std::chrono::milliseconds(sleepMs));
    }
}

void TestConvolverUnitImpulseAndPartitionBoundaries() {
    // A unit impulse in gives the impulse response out (both channels), across the direct taps (< 256), the head partitions (256 ..
    // 8191) and the tail's 4096 partitions (8192 ..): 17288 taps = three tail partitions.
    const int n = 3 * 4096 + 5000;
    Lcg rng;
    std::vector<float> l((size_t)n), r((size_t)n);
    for (int i = 0; i < n; ++i) {
        const float decay = std::exp(-3.0f * (float)i / (float)n);
        l[(size_t)i] = rng.Next() * decay;
        r[(size_t)i] = rng.Next() * decay;
    }
    IrBuildOptions raw;
    raw.Normalize = false;
    raw.FadeSeconds = 0.0f;
    const auto ir = IrData::FromSamples(l.data(), r.data(), n, 48000, raw);
    CHECK(ir->Length == n && ir->HeadParts == Conv::kHeadParts && ir->TailParts == 3);
    const int total = n + 2500;
    std::vector<float> in((size_t)total, 0.0f), yl, yr;
    in[0] = 1.0f;
    Convolver c(ir, nullptr);
    ProcessInBlocks(c, in, yl, yr);
    float worst = 0.0f;
    for (int i = 0; i < total; ++i) {
        const float el = i < n ? l[(size_t)i] : 0.0f, er = i < n ? r[(size_t)i] : 0.0f;
        worst = std::max({worst, std::fabs(yl[(size_t)i] - el), std::fabs(yr[(size_t)i] - er)});
    }
    CHECK(worst < 1e-4f);
    // The boundaries themselves: the taps either side of 256, 8192 and each partition edge.
    for (int edge : {255, 256, 257, 8191, 8192, 8193, 12287, 12288, 16383, 16384})
        CHECK(std::fabs(yl[(size_t)edge] - l[(size_t)edge]) < 1e-4f && std::fabs(yr[(size_t)edge] - r[(size_t)edge]) < 1e-4f);
    // An impulse later in the stream: the response starts there (no wrap, no history error).
    std::vector<float> in2((size_t)total, 0.0f);
    in2[5000] = 0.5f;
    Convolver c2(ir, nullptr);
    ProcessInBlocks(c2, in2, yl, yr);
    float worst2 = 0.0f;
    for (int i = 5000; i < total; ++i) worst2 = std::max(worst2, std::fabs(yl[(size_t)i] - (i - 5000 < n ? 0.5f * l[(size_t)(i - 5000)] : 0.0f)));
    for (int i = 0; i < 5000; ++i) worst2 = std::max(worst2, std::fabs(yl[(size_t)i]));
    CHECK(worst2 < 1e-4f);
    // Reset forgets the history: the same impulse again gives the same response.
    c.Reset();
    ProcessInBlocks(c, in, yl, yr);
    CHECK(std::fabs(yl[300] - l[300]) < 1e-4f && std::fabs(yl[9000] - l[9000]) < 1e-4f);
}

void TestConvolverAgainstDirectConvolution() {
    // Arbitrary input: the output is the direct convolution (brute force), IR 9500 taps (a head, one tail partition), input long enough
    // for the tail to matter.
    Lcg rng;
    const int ni = 10000, nh = 9500;
    std::vector<float> h = NoiseIr(nh, 0.15f, 7u), x((size_t)ni);
    for (float& v : x) v = rng.Next();
    IrBuildOptions raw;
    raw.Normalize = false;
    raw.FadeSeconds = 0.0f;
    const auto ir = IrData::FromSamples(h.data(), nullptr, nh, 48000, raw); // mono IR: both channels the same
    const int total = ni + nh;
    std::vector<float> in((size_t)total, 0.0f), yl, yr;
    std::copy(x.begin(), x.end(), in.begin());
    Convolver c(ir, nullptr);
    ProcessInBlocks(c, in, yl, yr);
    double worst = 0.0;
    for (int i = 0; i < total; i += 7) { // every 7th output frame against the sum
        double ref = 0.0;
        const int k0 = std::max(0, i - (ni - 1)), k1 = std::min(nh - 1, i);
        for (int k = k0; k <= k1; ++k) ref += (double)h[(size_t)k] * x[(size_t)(i - k)];
        worst = std::max({worst, std::fabs(ref - yl[(size_t)i]), std::fabs(ref - yr[(size_t)i])});
    }
    CHECK(worst < 1e-3);
}

void TestConvolverWorkerThreadMatchesInline() {
    // The tail blocks on the worker thread give the same signal as the inline run (paced like real time: the audio thread never waits),
    // with none missed.
    const int n = 3 * 4096 + 5000;
    std::vector<float> l = NoiseIr(n, 0.3f, 11u), r = NoiseIr(n, 0.3f, 12u);
    IrBuildOptions raw;
    raw.Normalize = false;
    raw.FadeSeconds = 0.0f;
    const auto ir = IrData::FromSamples(l.data(), r.data(), n, 48000, raw);
    const int total = n + 2000;
    std::vector<float> in((size_t)total, 0.0f), a, ar, b, br;
    Lcg rng;
    for (int i = 0; i < 9000; ++i) in[(size_t)i] = 0.3f * rng.Next();
    Convolver inl(ir, nullptr);
    ProcessInBlocks(inl, in, a, ar);
    // The pacing is what lets the worker keep up; a machine busy with other jobs can starve it, so a run with late blocks
    // (which the audio thread drops rather than waits for) is tried again with more time per block. What is checked is
    // the signal of a run where the worker kept up.
    unsigned long long late = 0, jobs = 0;
    float worst = 1e9f;
    for (int sleepMs : {5, 20, 60}) {
        TailWorker worker;
        Convolver thr(ir, &worker);
        ProcessInBlocks(thr, in, b, br, sleepMs);
        while (!thr.Idle()) std::this_thread::yield();
        late = thr.LateBlocks();
        jobs = worker.Jobs();
        if (late > 0) continue;
        worst = 0.0f;
        for (size_t i = 0; i < a.size(); ++i) worst = std::max({worst, std::fabs(a[i] - b[i]), std::fabs(ar[i] - br[i])});
        break;
    }
    CHECK(late == 0 && worst < 1e-5f && jobs >= 4);
}

void TestConvolutionReverbCrossfadeContinuity() {
    const int rate = 48000;
    const std::vector<float> a = NoiseIr(rate / 3, 0.25f, 21u), b = NoiseIr(rate / 3, 0.25f, 22u);
    const auto irA = IrData::FromSamples(a.data(), b.data(), (int)a.size(), rate), irB = IrData::FromSamples(b.data(), a.data(), (int)a.size(), rate);
    ConvolutionReverb verb(rate, false);
    const int ia = verb.AddIr(irA), ib = verb.AddIr(irB);
    CHECK(ia == 0 && ib == 1 && verb.GetInfo().Active == 0);
    auto target = [&](int inst) {
        ReverbRtTarget t;
        t.Count = 1;
        t.Layers[0].Instance = inst;
        t.Layers[0].Weight = 1.0f;
        t.Layers[0].WetLin = 1.0f;
        t.GlideSeconds = 0.5f;
        verb.SetTarget(t);
    };
    // A steady tone through space A, then B: the output is one continuous tone-ish signal (no step at the change of space), and the second
    // convolver only runs while the layers cross.
    const int block = 480;
    std::vector<float> in((size_t)block * 2), out((size_t)block * 2);
    float phase = 0.0f;
    std::vector<float> wet;
    auto run = [&](int blocks, bool tone) {
        Lcg rng;
        for (int k = 0; k < blocks; ++k) {
            for (int i = 0; i < block; ++i) {
                phase += 6.2831853f * 220.0f / (float)rate;
                in[(size_t)(2 * i)] = in[(size_t)(2 * i + 1)] = tone ? 0.3f * std::sin(phase) : 0.3f * rng.Next();
            }
            verb.Process(in.data(), out.data(), block);
            for (int i = 0; i < block; ++i) wet.push_back(out[(size_t)(2 * i)]);
        }
    };
    target(0);
    run(100, true); // 1 s in A
    const size_t steadyEnd = wet.size();
    CHECK(verb.GetInfo().Active == 1 && verb.GetInfo().Weight[0] > 0.99f);
    target(1);
    run(5, true);
    CHECK(verb.GetInfo().Active == 2); // crossfading: both run
    run(60, true);                     // the whole 0.5 s glide and then some
    CHECK(verb.GetInfo().Active == 1 && !verb.GetInfo().On[0] && verb.GetInfo().On[1]);
    float steadyStep = 0.0f, steadyStepB = 0.0f, crossStep = 0.0f;
    for (size_t i = steadyEnd - 4800 + 1; i < steadyEnd; ++i) steadyStep = std::max(steadyStep, std::fabs(wet[i] - wet[i - 1]));
    for (size_t i = wet.size() - 4800 + 1; i < wet.size(); ++i) steadyStepB = std::max(steadyStepB, std::fabs(wet[i] - wet[i - 1]));
    for (size_t i = steadyEnd + 1; i < wet.size(); ++i) crossStep = std::max(crossStep, std::fabs(wet[i] - wet[i - 1]));
    CHECK(steadyStep > 1e-4f && steadyStepB > 1e-4f && crossStep < 1.6f * std::max(steadyStep, steadyStepB)); // a click would be many times the tone's own step
    // Equal power: noise through two uncorrelated responses of the same energy keeps its level across the crossfade.
    ConvolutionReverb v2(rate, false);
    v2.AddIr(irA);
    v2.AddIr(irB);
    ReverbRtTarget t;
    t.Count = 1;
    t.Layers[0] = {0, 1.0f, 1.0f, 0.0f, 0.0f, 0.0f};
    t.GlideSeconds = 1.0f;
    v2.SetTarget(t);
    Lcg rng;
    std::vector<double> e; // energy per block
    auto runNoise = [&](int blocks) {
        for (int k = 0; k < blocks; ++k) {
            for (int i = 0; i < block * 2; ++i) in[(size_t)i] = 0.3f * rng.Next();
            for (int i = 0; i < block; ++i) in[(size_t)(2 * i + 1)] = in[(size_t)(2 * i)];
            v2.Process(in.data(), out.data(), block);
            double s = 0.0;
            for (int i = 0; i < block * 2; ++i) s += (double)out[(size_t)i] * out[(size_t)i];
            e.push_back(s);
        }
    };
    runNoise(150);
    t.Layers[0].Instance = 1;
    v2.SetTarget(t);
    runNoise(150); // the 1 s crossfade and 0.5 s after
    auto mean = [&](size_t from, size_t to) { double s = 0.0; for (size_t i = from; i < to; ++i) s += e[i]; return s / (double)(to - from); };
    const double before = mean(100, 150), mid = mean(150 + 40, 150 + 60), after = mean(150 + 110, 300);
    CHECK(std::fabs(Db(mid / before)) < 2.0 && std::fabs(Db(after / before)) < 2.0);
}

void TestConvolutionReverbLevelAndFilters() {
    const int rate = 48000;
    // Calibration: a normalised response and a wet gain of 0.5 return -6 dB of the dry energy (the send x wet contract).
    const std::vector<float> h = NoiseIr(rate * 2 / 5, 0.3f, 31u), h2 = NoiseIr(rate * 2 / 5, 0.3f, 32u);
    const auto ir = IrData::FromSamples(h.data(), h2.data(), (int)h.size(), rate);
    ConvolutionReverb verb(rate, false);
    verb.AddIr(ir);
    ReverbRtTarget t;
    t.Count = 1;
    t.Layers[0] = {0, 1.0f, 0.5f, 0.0f, 0.0f, 0.0f};
    t.GlideSeconds = 0.01f;
    verb.SetTarget(t);
    Lcg rng;
    std::vector<float> in(960), out(960);
    double dry = 0.0, wet = 0.0;
    for (int k = 0; k < 400; ++k) { // 4 s: 3 s of noise, 1 s of tail
        for (int i = 0; i < 480; ++i) in[(size_t)(2 * i)] = in[(size_t)(2 * i + 1)] = k < 300 ? 0.2f * rng.Next() : 0.0f;
        verb.Process(in.data(), out.data(), 480);
        for (int i = 0; i < 960; ++i) {
            dry += (double)in[(size_t)i] * in[(size_t)i];
            wet += (double)out[(size_t)i] * out[(size_t)i];
        }
    }
    CHECK(std::fabs(Db(wet / dry) - 20.0 * std::log10(0.5)) < 1.0);
    // Pre-delay: an impulse through a one-tap response comes out Pre-Delay later.
    std::vector<float> delta(600, 0.0f);
    delta[0] = 1.0f;
    const auto tap = IrData::FromSamples(delta.data(), delta.data(), 600, rate, IrBuildOptions{true, 8.0f, 0.0f});
    auto impulseResponse = [&](float preMs, float hfDb, float lowCutHz, float toneHz) {
        ConvolutionReverb v(rate, false);
        v.AddIr(tap);
        ReverbRtTarget tt;
        tt.Count = 1;
        tt.Layers[0] = {0, 1.0f, 1.0f, preMs, hfDb, lowCutHz};
        tt.GlideSeconds = 0.01f;
        v.SetTarget(tt);
        std::vector<float> a(960, 0.0f), o(960), res;
        if (toneHz <= 0.0f) a[0] = a[1] = 1.0f;
        float ph = 0.0f;
        for (int k = 0; k < (toneHz > 0.0f ? 100 : 4); ++k) {
            if (toneHz > 0.0f)
                for (int i = 0; i < 480; ++i) {
                    ph += 6.2831853f * toneHz / (float)rate;
                    a[(size_t)(2 * i)] = a[(size_t)(2 * i + 1)] = 0.5f * std::sin(ph);
                }
            v.Process(a.data(), o.data(), 480);
            for (int i = 0; i < 480; ++i) res.push_back(o[(size_t)(2 * i)]);
            std::fill(a.begin(), a.end(), 0.0f);
        }
        return res;
    };
    const std::vector<float> pd = impulseResponse(10.0f, 0.0f, 0.0f, 0.0f);
    size_t peak = 0;
    for (size_t i = 0; i < pd.size(); ++i)
        if (std::fabs(pd[i]) > std::fabs(pd[peak])) peak = i;
    CHECK(peak >= 478 && peak <= 482 && std::fabs(pd[100]) < 1e-3f);
    // HF damping: 12 dB on a high shelf at 4 kHz takes ~12 dB off a 10 kHz tone and leaves a 200 Hz tone alone.
    auto level = [&](const std::vector<float>& x) { double s = 0.0; for (size_t i = x.size() / 2; i < x.size(); ++i) s += (double)x[i] * x[i]; return Db(s); };
    const double flat10k = level(impulseResponse(0.0f, 0.0f, 0.0f, 10000.0f)), damped10k = level(impulseResponse(0.0f, 12.0f, 0.0f, 10000.0f));
    const double flat200 = level(impulseResponse(0.0f, 0.0f, 0.0f, 200.0f)), damped200 = level(impulseResponse(0.0f, 12.0f, 0.0f, 200.0f));
    CHECK(flat10k - damped10k > 10.0 && flat10k - damped10k < 13.0 && std::fabs(flat200 - damped200) < 1.0);
    // Low cut: 500 Hz takes a 100 Hz tone well down and leaves 2 kHz alone.
    const double cut100 = level(impulseResponse(0.0f, 0.0f, 500.0f, 100.0f)), free100 = level(impulseResponse(0.0f, 0.0f, 0.0f, 100.0f));
    const double cut2k = level(impulseResponse(0.0f, 0.0f, 500.0f, 2000.0f)), free2k = level(impulseResponse(0.0f, 0.0f, 0.0f, 2000.0f));
    CHECK(free100 - cut100 > 15.0 && std::fabs(free2k - cut2k) < 1.5);
}

void TestConvolverCost() {
    // The budget: <= 2 % of one core per active convolver (a 3 s response, 48 kHz, 480-frame callbacks). Measured here and printed:
    // `inline` is the head and the tail together (the worst case, no worker); `audio thread` is what the callback does with the tail
    // on the worker.
    const int rate = 48000, n = 3 * rate;
    const std::vector<float> l = NoiseIr(n, 1.2f, 41u), r = NoiseIr(n, 1.2f, 42u);
    const auto ir = IrData::FromSamples(l.data(), r.data(), n, rate);
    const int seconds = 10, block = 480, blocks = seconds * rate / block;
    std::vector<float> in((size_t)block), a((size_t)block), b((size_t)block);
    Lcg rng;
    for (float& v : in) v = 0.2f * rng.Next();
    auto measure = [&](Convolver& c) {
        for (int k = 0; k < 40; ++k) c.Process(in.data(), a.data(), b.data(), block); // warm
        const auto t0 = std::chrono::steady_clock::now();
        for (int k = 0; k < blocks; ++k) c.Process(in.data(), a.data(), b.data(), block);
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    };
    Convolver inl(ir, nullptr);
    double tInline = measure(inl);
    for (int k = 0; k < 2; ++k) tInline = std::min(tInline, measure(inl)); // the best of three: other jobs share the machine
    TailWorker worker;
    Convolver thr(ir, &worker);
    const double tAudio = measure(thr);
    while (!thr.Idle()) std::this_thread::yield();
    const double tWorker = worker.TotalMicros() * 1e-6;
    std::printf("[AudioPerf] convolver, 3 s IR, 48 kHz: inline %.2f %% of a core; audio thread %.2f %%, tail worker %.2f %% (%llu blocks, %llu late)\n",
                100.0 * tInline / (double)(seconds + 0.4), 100.0 * tAudio / (double)(seconds + 0.4), 100.0 * tWorker / (double)(seconds + 0.4),
                (unsigned long long)worker.Jobs(), (unsigned long long)thr.LateBlocks());
#ifdef NDEBUG
    // A bound for a gross regression only (the budget is 2 %, a quiet machine measures well under it): CI runners and a
    // machine building in parallel slow it down several times. The printed numbers are the report.
    CHECK(tInline / (double)seconds < 0.20);
#endif
    // (A Debug build's unoptimised FFTs run many times slower: the budget is the shipped build's, so it's only
    // checked there; the numbers above still print.)
}


SoundManifest MixManifest(); // (below: the mix_db / distance fixture)

void TestDistanceModelAndMixGroups() {
    DistanceModel m;
    m.RefM = 10.0f;
    m.SlopeDb = 5.0f;
    m.NearDb = 5.0f;
    m.MaxM = 250.0f;
    m.OffsetDb = -10.5f;
    CHECK(m.Valid() && std::fabs(m.MinDistance() - 5.0f) < 1e-4f); // 5 dB up at 5 dB per halving: one halving
    CHECK(std::fabs(m.GainDbAt(10.0f) + 10.5f) < 1e-4f);             // the offset at the reference
    CHECK(std::fabs(m.GainDbAt(1.0f) - (-10.5f + 5.0f)) < 1e-4f);    // capped close up
    CHECK(std::fabs(m.GainDbAt(20.0f) - (-10.5f - 5.0f)) < 1e-4f);   // one doubling past: the slope
    CHECK(std::fabs(m.GainDbAt(1000.0f) - m.GainDbAt(250.0f)) < 1e-4f); // held past Max
    CHECK(!DistanceModel{}.Valid());
    CHECK(MixGroupForKey("snd.ak.fire_close", true) == MixGroup::Weapon && MixGroupForKey("snd.ak.fire_close", false) == MixGroup::Threat);
    CHECK(MixGroupForKey("snd.ak.mag_in", true) == MixGroup::OwnFoley && MixGroupForKey("snd.ak.mag_in", false) == MixGroup::NpcFoley);
    CHECK(MixGroupForKey("snd.foley.step_wood.walk", true) == MixGroup::OwnFoley && MixGroupForKey("snd.foley.step_wood.walk", false) == MixGroup::NpcFoley);
    CHECK(MixGroupForKey("snd.flyby", false) == MixGroup::Threat && MixGroupForKey("snd.ui.hitmarker", true) == MixGroup::Feedback);
    CHECK(MixGroupForKey("snd.impact.flesh", false) == MixGroup::Feedback && MixGroupForKey("snd.impact.wood", false) == MixGroup::World);
    CHECK(MixGroupForKey("snd.casing.rifle.wood", false) == MixGroup::Debris && MixGroupForKey("snd.amb.outdoor_open", true) == MixGroup::Bed);
    CHECK(MixGroupForKey("snd.body_fall", false) == MixGroup::World);
    // The air: open up to the start, then darker with distance, never below the floor.
    AudioMixComponent mix;
    CHECK(AirCutoffHz(mix, 10.0f) == 20000.0f && AirCutoffHz(mix, 60.0f) < 12000.0f && AirCutoffHz(mix, 60.0f) > 6000.0f && AirCutoffHz(mix, 1e5f) == mix.AirMinHz);
    mix.AirEnabled = false;
    CHECK(AirCutoffHz(mix, 1e5f) == 20000.0f);
}

void TestMixDuckerEnvelope() {
    AudioMixComponent s;
    MixDucker d;
    d.Configure(s);
    CHECK(d.Gain(MixGroup::Bed) == 1.0f && d.Amount() == 0.0f);
    d.Key(-30.0f); // under the threshold: nothing
    CHECK(d.Amount() == 0.0f);
    d.Key(-13.0f); // half way between the threshold (-20) and full (-6)
    CHECK(std::fabs(d.Amount() - 0.5f) < 1e-4f && std::fabs(d.GainDb(MixGroup::Bed) + 0.5f * s.DuckBedDb) < 1e-4f);
    d.Key(0.0f); // a shot: full depth on the groups under it, nothing on the protected ones
    CHECK(d.Amount() == 1.0f && std::fabs(d.GainDb(MixGroup::Bed) + s.DuckBedDb) < 1e-4f && std::fabs(d.GainDb(MixGroup::OwnFoley) + s.DuckOwnFoleyDb) < 1e-4f);
    for (MixGroup g : {MixGroup::Threat, MixGroup::Feedback, MixGroup::NpcFoley, MixGroup::Weapon}) CHECK(d.GainDb(g) == 0.0f);
    // Hold, then release over DuckRelease.
    d.Update(s.DuckHold * 0.5f);
    CHECK(d.Amount() == 1.0f);
    d.Update(s.DuckHold);
    d.Update(s.DuckRelease * 0.5f);
    CHECK(d.Amount() > 0.3f && d.Amount() < 0.7f);
    d.Update(s.DuckRelease);
    CHECK(d.Amount() == 0.0f);
    // Focus glides in and out.
    d.SetFocus(true);
    d.Update(s.FocusTime * 0.5f);
    CHECK(d.Focus() > 0.4f && d.Focus() < 0.6f);
    d.Update(s.FocusTime);
    CHECK(d.Focus() == 1.0f && std::fabs(d.GainDb(MixGroup::Bed) + s.FocusBedDb) < 1e-4f && d.GainDb(MixGroup::Threat) == 0.0f);
    d.SetFocus(false);
    d.Update(s.FocusTime * 2.0f);
    CHECK(d.Focus() == 0.0f);
    // Off: nothing ducks.
    s.DuckEnabled = false;
    d.Configure(s);
    d.Key(0.0f);
    d.Update(0.0f);
    CHECK(d.Amount() == 0.0f);

    // In the player: a gunshot (its file's loudness at the reference) keys the duck; a live bed voice follows it down, a voice
    // started while ducked starts there, a soldier's step (protected) is never touched.
    FakeBackend be;
    WeaponAudio& wa = WeaponAudio::Get();
    wa.StartForTest("", &be);
    SoundManifest man = MixManifest();
    wa.SetManifestForTest(man);
    wa.Mix().DuckEnabled = true;
    wa.ApplyMix();
    SoundSet* bed = wa.KeySet("snd.amb.a", [](SoundSet& x) { x.Loop = true; x.Bus = AudioEngine::Bus::Ambient; });
    const SoundPlayer::Played bp = wa.PlayKeyed(*bed, glm::vec3(0.0f), true, 1.0f);
    CHECK(bp.Started && be.Voices.back().Voice.Duck == 1.0f);
    WeaponAudioProfile* p = wa.Profile("ak");
    p->Close.Set.VolumeJitterDb = 0.0f;
    wa.FillSet(p->Close.Set);
    p->PlayerGain = 1.0f;
    wa.Shot("ak", glm::vec3(0.0f), true); // -14 LUFS file at mix_db -3 against a -15 reference: -2 dB, past "full"
    CHECK(wa.Ducker().Amount() == 1.0f);
    be.Ducks.clear();
    wa.Update(1.0f / 60.0f);
    bool bedDucked = false;
    for (const auto& [h, g] : be.Ducks)
        if (h == bp.Handle) bedDucked = std::fabs(20.0f * std::log10(g) + wa.Mix().DuckBedDb) < 0.1f;
    CHECK(bedDucked);
    SoundSet* step = wa.FoleySet("step_wood", "walk");
    wa.PlayKeyed(*step, glm::vec3(3.0f, 0.0f, 0.0f), false, 1.0f);
    CHECK(be.Voices.back().Voice.Group == MixGroup::NpcFoley && be.Voices.back().Voice.Duck == 1.0f);
    wa.PlayKeyed(*step, glm::vec3(0.0f), true, 1.0f);
    CHECK(be.Voices.back().Voice.Group == MixGroup::OwnFoley && std::fabs(20.0f * std::log10(be.Voices.back().Voice.Duck) + wa.Mix().DuckOwnFoleyDb) < 0.1f);
    wa.Stop();
}

void TestGlueCompressorAndIntegratedLoudness() {
    const int rate = 48000;
    std::vector<float> x(2 * (size_t)rate * 2);
    for (size_t i = 0; i < x.size() / 2; ++i) x[2 * i] = x[2 * i + 1] = 0.5f * (float)std::sin(2.0 * 3.14159265358979 * 1000.0 * (double)i / rate); // -6 dBFS peak
    // The glue: threshold -12, ratio 2, hard knee: a steady -6 dBFS tone is 6 dB over and comes out 3 dB down (the limiter, at -1, is idle).
    MasterLimiter lim(rate);
    LimiterSettings st;
    st.GlueEnabled = true;
    st.GlueThresholdDb = -12.0f;
    st.GlueRatio = 2.0f;
    st.GlueKneeDb = 0.0f;
    lim.Configure(st);
    std::vector<float> y(x.size());
    lim.Process(x.data(), y.data(), (int)(x.size() / 2));
    const float outPk = LoudnessMeter::PeakDb(y, (size_t)rate, y.size() / 2);
    CHECK(std::fabs(outPk - (-6.02f - 3.0f)) < 0.5f);
    CHECK(lim.TakeGlueReductionDb() > 2.5f && lim.TakeGainReductionDb() == 0.0f);
    // The trim scales everything before it.
    MasterLimiter lim2(rate);
    LimiterSettings t;
    t.TrimDb = -6.0f;
    lim2.Configure(t);
    lim2.Process(x.data(), y.data(), (int)(x.size() / 2));
    CHECK(std::fabs(LoudnessMeter::PeakDb(y, (size_t)rate, y.size() / 2) - (-12.04f)) < 0.1f);
    // Integrated loudness of a steady tone is its loudness; a steady tone has no range; silence is -120.
    std::vector<float> s(2 * (size_t)rate * 4);
    for (size_t i = 0; i < s.size() / 2; ++i) s[2 * i] = s[2 * i + 1] = 0.1f * (float)std::sin(2.0 * 3.14159265358979 * 1000.0 * (double)i / rate);
    CHECK(std::fabs(LoudnessMeter::Integrated(s, rate) + 20.0f) < 0.2f);
    CHECK(LoudnessMeter::ShortTermRange(s, rate) < 0.2f);
    std::vector<float> z(2 * (size_t)rate, 0.0f);
    CHECK(LoudnessMeter::Integrated(z, rate) == -120.0f);
    // The relative gate: 4 s of the tone and 4 s of it 30 dB down read the tone (the quiet half is gated out).
    std::vector<float> two = s;
    for (size_t i = 0; i < s.size(); ++i) two.push_back(s[i] * 0.0316f);
    CHECK(std::fabs(LoudnessMeter::Integrated(two, rate) + 20.0f) < 0.3f);
}

void TestMixDuckerCachedGainsMatchTheFormula() {
    AudioMixComponent s;
    MixDucker d;
    auto matches = [&]() {
        for (int g = 0; g < (int)MixGroup::Count; ++g)
            if (d.Gain((MixGroup)g) != std::pow(10.0f, d.GainDb((MixGroup)g) / 20.0f)) return false;
        return true;
    };
    CHECK(matches()); // before any Configure
    d.Configure(s);
    CHECK(matches());
    d.Key(-13.0f);
    CHECK(matches() && d.Gain(MixGroup::Bed) < 1.0f);
    d.Key(0.0f);
    CHECK(matches());
    d.Update(s.DuckHold * 0.5f);
    CHECK(matches());
    d.Update(s.DuckHold); // (the hold runs out first)
    d.Update(s.DuckRelease * 0.4f);
    CHECK(matches() && d.Amount() > 0.0f && d.Amount() < 1.0f);
    d.SetFocus(true);
    d.Update(s.FocusTime * 0.5f);
    CHECK(matches() && d.Focus() > 0.0f);
    d.Update(s.FocusTime);
    CHECK(matches() && d.Gain(MixGroup::Bed) < 1.0f && d.Gain(MixGroup::Threat) == 1.0f);
    d.Reset();
    CHECK(matches() && d.Gain(MixGroup::Bed) == 1.0f);
    s.DuckEnabled = false;
    d.Configure(s);
    d.Key(0.0f);
    d.Update(0.1f);
    CHECK(matches() && d.Gain(MixGroup::Bed) == 1.0f);
}

// The limiter ring is a power of two now; the original modulo-indexed version, kept here, must produce the same samples.
void TestMasterLimiterMatchesModuloReference() {
    struct Ref {
        int Cap, L;
        std::vector<float> X[2], QVal, Mv;
        std::vector<long long> QIdx;
        int QHead = 0, QCount = 0;
        double Sum, Gs = 1.0, Alpha;
        long long N = 0;
        float PrevSeg = 0.0f, Ceil;
        Ref(int rate, const LimiterSettings& s) {
            Cap = (int)(10.0f * 0.001f * (float)rate) + 16;
            for (auto& x : X) x.assign((size_t)Cap, 0.0f);
            QIdx.assign((size_t)Cap, 0);
            QVal.assign((size_t)Cap, 1.0f);
            Mv.assign((size_t)Cap, 1.0f);
            L = std::clamp((int)std::lround(std::clamp(s.LookaheadMs, 0.1f, 10.0f) * 0.001f * (float)rate), 1, Cap - 16);
            Alpha = 1.0 - std::exp(-1.0 / ((double)std::max(s.ReleaseMs, 1.0f) * 0.001 * (double)rate));
            Ceil = std::pow(10.0f, std::min(s.CeilingDb, 0.0f) / 20.0f);
            Sum = (double)(L + 1);
        }
        static float Cat(float p0, float p1, float p2, float p3, float t) {
            return 0.5f * ((2.0f * p1) + (-p0 + p2) * t + (2.0f * p0 - 5.0f * p1 + 4.0f * p2 - p3) * t * t + (-p0 + 3.0f * p1 - 3.0f * p2 + p3) * t * t * t);
        }
        void Process(const float* in, float* out, int frames) {
            const int cap = Cap;
            for (int f = 0; f < frames; ++f) {
                const float inL = in[2 * f], inR = in[2 * f + 1];
                const long long n = N++;
                X[0][(size_t)(n % cap)] = inL;
                X[1][(size_t)(n % cap)] = inR;
                out[2 * f] = out[2 * f + 1] = 0.0f;
                if (n < 2) continue;
                const long long j = n - 2;
                auto at = [&](int c, long long k) { return X[c][(size_t)(((k % cap) + cap) % cap)]; };
                float seg = 0.0f, peak = 0.0f;
                for (int c = 0; c < 2; ++c) {
                    const float p0 = at(c, j - 1), p1 = at(c, j), p2 = at(c, j + 1), p3 = at(c, j + 2);
                    peak = std::max(peak, std::fabs(p1));
                    for (int q = 1; q <= 3; ++q) seg = std::max(seg, std::fabs(Cat(p0, p1, p2, p3, 0.25f * (float)q)));
                }
                const float need = std::max({peak, seg, PrevSeg});
                PrevSeg = seg;
                const float t = need > Ceil ? Ceil / need : 1.0f;
                while (QCount > 0 && QVal[(size_t)((QHead + QCount - 1) % cap)] >= t) --QCount;
                const int slot = (QHead + QCount) % cap;
                QIdx[(size_t)slot] = j;
                QVal[(size_t)slot] = t;
                ++QCount;
                while (QCount > 0 && QIdx[(size_t)QHead] < j - L) {
                    QHead = (QHead + 1) % cap;
                    --QCount;
                }
                const float m = QVal[(size_t)QHead];
                const long long old = j - L - 1;
                Sum += (double)m - (double)Mv[(size_t)(((old % cap) + cap) % cap)];
                Mv[(size_t)(j % cap)] = m;
                const double g = std::min(Sum / (double)(L + 1), 1.0);
                if (g < Gs) Gs = g;
                else Gs += Alpha * (g - Gs);
                const long long o = j - L;
                if (o >= 0) {
                    const float gs = (float)Gs;
                    out[2 * f] = std::clamp(at(0, o) * gs, -Ceil, Ceil);
                    out[2 * f + 1] = std::clamp(at(1, o) * gs, -Ceil, Ceil);
                }
            }
        }
    };
    const int rate = 48000;
    std::vector<float> x(2 * 6000);
    unsigned r = 12345u;
    for (size_t i = 0; i < x.size() / 2; ++i) {
        r = r * 1664525u + 1013904223u;
        const float noise = (float)(r >> 8) / (float)(1u << 24) * 2.0f - 1.0f;
        const float amp = (i / 1500) % 2 ? 3.0f : 0.3f; // bursts well over the ceiling, then quiet
        x[2 * i] = amp * noise;
        x[2 * i + 1] = amp * (0.7f * noise + 0.3f * (float)std::sin(0.05 * (double)i));
    }
    for (float lookMs : {0.1f, 1.5f, 5.0f, 10.0f}) {
        LimiterSettings ls;
        ls.LookaheadMs = lookMs;
        MasterLimiter lim(rate);
        lim.Configure(ls);
        Ref ref(rate, ls);
        std::vector<float> a(x.size()), b(x.size());
        for (size_t at = 0; at < x.size() / 2; at += 700) { // (blocks of an awkward size, past several ring wraps)
            const int n = (int)std::min<size_t>(700, x.size() / 2 - at);
            lim.Process(x.data() + 2 * at, a.data() + 2 * at, n);
            ref.Process(x.data() + 2 * at, b.data() + 2 * at, n);
        }
        CHECK(a == b);
    }
}

void TestPathCheckRunsOncePerInterval() {
    FakeBackend be;
    WeaponAudio& wa = WeaponAudio::Get();
    wa.StartForTest("", &be);
    SoundPlayer& pl = wa.Player();
    int paths = 0;
    pl.SetPathFn([&](const glm::vec3&, const glm::vec3&) {
        ++paths;
        return SoundPlayer::VoicePath{};
    });
    pl.SetBlockedFn([](const glm::vec3&, const glm::vec3&) { return false; });
    pl.SetListener(glm::vec3(0.0f));
    SoundPlayer::OcclusionSettings occ = pl.GetOcclusion();
    occ.RaysPerFrame = 0; // starved of line-of-sight casts: the path checks still have to keep to the interval
    occ.Interval = 0.2f;
    pl.SetOcclusion(occ);
    SoundSet* s = wa.KeySet("snd.impact.concrete", [](SoundSet& set) { set.Files = {"i.wav"}; set.MaxVoices = 8; });
    wa.PlayKeyed(*s, glm::vec3(20.0f, 0.0f, 0.0f), false, 1.0f);
    paths = 0; // (Play asks once for its start)
    for (int i = 0; i < 100; ++i) pl.Update(0.01f); // 1 s
    CHECK(paths >= 3 && paths <= 6);
    wa.Stop();
}

void TestHistoryIsOptIn() {
    FakeBackend be;
    WeaponAudio& wa = WeaponAudio::Get();
    wa.StartForTest("", &be);
    CHECK(wa.HistoryEnabled());
    wa.Shot("ak", glm::vec3(0.0f), true);
    CHECK(!wa.History().empty());
    wa.SetHistoryEnabled(false);
    CHECK(wa.History().empty());
    wa.Shot("ak", glm::vec3(0.0f), true);
    CHECK(wa.History().empty());
    wa.SetHistoryEnabled(true);
    wa.Stop();
}

void TestZoneFadeIgnoresTheFloor() {
    // A box zone 6 m tall with a 3 m fade: at head height over its floor, in the middle, the listener is fully inside (the fade is
    // across the walls and the ceiling, not the floor stood on).
    ReverbZoneVolume z;
    z.Shape = 0;
    z.Center = glm::vec3(0.0f, 3.0f, 0.0f);
    z.Extents = glm::vec3(20.0f, 3.0f, 20.0f);
    z.FadeDistance = 3.0f;
    CHECK(z.Weight(glm::vec3(0.0f, 1.6f, 0.0f)) == 1.0f);
    CHECK(z.Weight(glm::vec3(0.0f, 0.1f, 0.0f)) == 1.0f);
    CHECK(z.Weight(glm::vec3(0.0f, 5.5f, 0.0f)) < 0.5f);  // near the ceiling: fading
    CHECK(z.Weight(glm::vec3(19.0f, 1.6f, 0.0f)) < 0.5f); // near a wall: fading
    CHECK(z.Weight(glm::vec3(0.0f, -0.5f, 0.0f)) == 0.0f); // under the floor: outside
}

void TestMasterLimiterNeverExceedsCeiling() {
    const int rate = 48000;
    MasterLimiter lim(rate);
    const float ceil = std::pow(10.0f, -1.0f / 20.0f);
    CHECK(lim.LatencyFrames() == (int)std::lround(0.0015f * (float)rate) + 2);
    // quiet, a +12 dB burst (a 1 kHz tone at 4.0, then noise at +-4), quiet again.
    std::vector<float> in;
    Lcg rng;
    auto tone = [&](int frames, float amp, float hz) {
        for (int i = 0; i < frames; ++i) {
            const float v = amp * std::sin(6.2831853f * hz * (float)in.size() / 2.0f / (float)rate);
            in.push_back(v);
            in.push_back(v);
        }
    };
    tone(rate / 10, 0.05f, 1000.0f);
    const size_t burstStart = in.size() / 2;
    tone(rate / 25, 3.98f, 1000.0f);
    for (int i = 0; i < 2000; ++i) {
        const float v = 3.98f * rng.Next();
        in.push_back(v);
        in.push_back(-v);
    }
    const size_t burstEnd = in.size() / 2;
    tone(rate * 7 / 10, 0.05f, 1000.0f);
    std::vector<float> out(in.size());
    for (size_t pos = 0; pos < in.size() / 2; pos += 480) lim.Process(in.data() + 2 * pos, out.data() + 2 * pos, (int)std::min<size_t>(480, in.size() / 2 - pos));
    float peak = 0.0f, inter = 0.0f;
    for (size_t i = 0; i < out.size() / 2; ++i) {
        peak = std::max({peak, std::fabs(out[2 * i]), std::fabs(out[2 * i + 1])});
        if (i >= 3 && i + 1 < out.size() / 2) // an inter-sample estimate (the same cubic the limiter reads)
            for (int q = 1; q <= 3; ++q) {
                const float p0 = out[2 * (i - 2)], p1 = out[2 * (i - 1)], p2 = out[2 * i], p3 = out[2 * (i + 1)], t = 0.25f * (float)q;
                inter = std::max(inter, std::fabs(0.5f * ((2.0f * p1) + (-p0 + p2) * t + (2.0f * p0 - 5.0f * p1 + 4.0f * p2 - p3) * t * t + (-p0 + 3.0f * p1 - 3.0f * p2 + p3) * t * t * t)));
            }
    }
    CHECK(peak <= ceil + 1e-6f);  // the sample peak is a guarantee
    CHECK(inter <= ceil * 1.04f); // and the reconstructed peak stays within a few tenths of a dB of it
    CHECK(lim.TakeGainReductionDb() > 11.0f);
    // Below the ceiling it does nothing: the input, delayed by the latency, bit for bit.
    const int lat = lim.LatencyFrames();
    float maxDiff = 0.0f;
    for (int i = 0; i < (int)burstStart - 100 - lat; ++i) maxDiff = std::max(maxDiff, std::fabs(out[2 * (size_t)(i + lat)] - in[2 * (size_t)i]));
    CHECK(maxDiff < 1e-6f);
    // The release: not instant (a few ms after the burst the quiet tone is still ducked), and fully back well after it.
    auto amp = [&](size_t from, size_t frames) { float m = 0.0f; for (size_t i = from; i < from + frames; ++i) m = std::max(m, std::fabs(out[2 * i])); return m; };
    CHECK(amp(burstEnd + (size_t)lat + 100, 48) < 0.7f * 0.05f);
    CHECK(amp(burstEnd + (size_t)(0.6f * (float)rate), 480) > 0.95f * 0.05f * 0.99f);
    // The ceiling is a setting; off passes everything (delayed).
    LimiterSettings s;
    s.CeilingDb = -6.0f;
    lim.Configure(s);
    std::vector<float> loud(2 * 48000), y(loud.size());
    for (size_t i = 0; i < 48000; ++i) loud[2 * i] = loud[2 * i + 1] = 2.0f * std::sin(0.05f * (float)i);
    lim.Process(loud.data(), y.data(), 48000);
    float p6 = 0.0f;
    for (float v : y) p6 = std::max(p6, std::fabs(v));
    CHECK(p6 <= std::pow(10.0f, -6.0f / 20.0f) + 1e-6f && p6 > 0.4f);
    s.Enabled = false;
    lim.Configure(s);
    lim.Process(loud.data(), y.data(), 48000);
    float pOff = 0.0f;
    for (float v : y) pOff = std::max(pOff, std::fabs(v));
    CHECK(pOff > 1.9f);
}

void TestLoudnessMeterReadsALevel() {
    const int rate = 48000;
    LoudnessMeter m(rate);
    std::vector<float> x((size_t)rate * 2 * 5);
    for (size_t i = 0; i < x.size() / 2; ++i) x[2 * i] = x[2 * i + 1] = 0.1f * std::sin(6.2831853f * 1000.0f * (float)i / (float)rate);
    for (size_t pos = 0; pos < x.size() / 2; pos += 480) m.Process(x.data() + 2 * pos, 480);
    // The K-weighting is +0.69 dB at 1 kHz, which the -0.691 offset takes back: two channels of a 0.1 sine read 10 log10(2 x 0.005) = -20 LUFS,
    // the peak -20 dBFS.
    CHECK(std::fabs(m.MomentaryLufs() + 20.0f) < 0.2f && std::fabs(m.ShortTermLufs() + 20.0f) < 0.2f && std::fabs(m.PeakDb() + 20.0f) < 0.2f);
    CHECK(std::fabs(LoudnessMeter::MomentaryMax(x, rate, 0, x.size() / 2) + 20.0f) < 0.2f);
    CHECK(std::fabs(LoudnessMeter::PeakDb(x, 0, x.size() / 2) + 20.0f) < 0.1f && std::fabs(LoudnessMeter::RmsDb(x, 0, x.size() / 2) + 23.0f) < 0.1f);
    // Louder by 6 dB reads 6 dB more.
    for (float& v : x) v *= 2.0f;
    LoudnessMeter m2(rate);
    for (size_t pos = 0; pos < x.size() / 2; pos += 480) m2.Process(x.data() + 2 * pos, 480);
    CHECK(std::fabs((m2.MomentaryLufs() - m.MomentaryLufs()) - 6.02f) < 0.1f);
}

SoundManifest MixManifest() {
    SoundManifest m;
    const char* text = R"({"mix":{"reference_lufs_m":-15,"shot_lufs_m":-12.5,"distance":{
        "impact":{"ref_m":4,"near_db":6,"slope_db":6,"max_m":60},
        "npc_shot":{"ref_m":10,"near_db":6,"slope_db":6,"max_m":200,"offset_db":-10},
        "body_fall":{"ref_m":5,"near_db":5,"slope_db":6,"max_m":40}}},"files":[
        {"file":"Impacts/concrete_1.wav","key":"snd.impact.concrete","layer":"","mix_db":-6,"lufs_m_max":-20},
        {"file":"Weapons/AKS74U/fire_close_1.wav","key":"snd.ak.fire_close","layer":"close","mix_db":-3,"lufs_m_max":-14},
        {"file":"Foley/step_wood/walk_1.wav","key":"snd.foley.step_wood.walk","layer":"","mix_db":-9.5},
        {"file":"Ambience/amb_a_1.wav","key":"snd.amb.a","layer":"ambience","mix_db":-4,"loop":true},
        {"file":"Ambience/amb_b_1.wav","key":"snd.amb.b","layer":"ambience","mix_db":-8,"loop":true}]})";
    CHECK(SoundManifest::FromJson(text, m));
    return m;
}

void TestMixDbAppliedOnceAndRefDistance() {
    FakeBackend be;
    WeaponAudio& wa = WeaponAudio::Get();
    wa.StartForTest("", &be);
    wa.SetManifestForTest(MixManifest());
    CHECK(wa.Manifest().DistanceRef("impact") == 4.0f && wa.Manifest().DistanceRef("npc_shot") == 10.0f && wa.Manifest().DistanceRef("nope") == 0.0f);
    CHECK(wa.Manifest().HasReference && wa.Manifest().ReferenceLufs == -15.0f && std::fabs(wa.Manifest().ShotOverReferenceDb - 2.5f) < 1e-4f);
    // A keyed set: every voice plays at the set's volume x 10^(mix_db / 20), once. 2D: nothing else on it.
    SoundSet* imp = wa.KeySet("snd.impact.concrete", [](SoundSet& s) { s.MinDistance = 2.0f; s.MaxDistance = 60.0f; s.VolumeJitterDb = 0.0f; });
    CHECK(imp->Files.size() == 1 && imp->FileGainDb.size() == 1 && imp->FileGainDb[0] == -6.0f && imp->Distance.RefM == 4.0f);
    const float lin = std::pow(10.0f, -6.0f / 20.0f);
    wa.PlayKeyed(*imp, glm::vec3(0.0f), true, 1.0f);
    CHECK(std::fabs(be.Voices.back().Volume - lin) < 1e-4f);
    // 3D: the distance model. The cap (near_db = 6) is reached at Min = 4 x 2^(-6/6) = 2 m; the voice starts 6 dB up and an exponential
    // rolloff of 6 dB per doubling takes it back to mix_db at the 4 m reference. The set's own Min / Max are not used.
    wa.PlayKeyed(*imp, glm::vec3(8.0f, 0.0f, 0.0f), false, 1.0f);
    const SoundVoice& iv = be.Voices.back().Voice;
    CHECK(std::fabs(iv.Volume - lin * std::pow(10.0f, 6.0f / 20.0f)) < 1e-3f);
    CHECK(iv.Rolloff == AudioEngine::Rolloff::Exponential && std::fabs(iv.MinDistance - 2.0f) < 1e-3f && std::fabs(iv.RolloffFactor - 6.0f / 6.0206f) < 1e-3f &&
          iv.MaxDistance == 60.0f);
    CHECK(std::fabs(iv.Volume * std::pow(4.0f / iv.MinDistance, -iv.RolloffFactor) - lin) < 2e-3f); // x the rolloff at 4 m = mix_db
    CHECK(iv.Group == MixGroup::World);
    // The gun's layers: close at -3 dB, the player's shot also at the player gain (and that only), a soldier's at the 10 m reference.
    WeaponAudioProfile* p = wa.Profile("ak");
    p->Close.Set.VolumeJitterDb = 0.0f;
    wa.FillSet(p->Close.Set);
    CHECK(p->Close.Set.Files.size() == 1 && p->Close.Set.FileGainDb[0] == -3.0f && p->Close.Set.Distance.RefM == 10.0f);
    be.Voices.clear();
    wa.Shot("ak", glm::vec3(0.0f), true);
    CHECK(be.Voices.size() == 1 && std::fabs(be.Voices[0].Volume - p->PlayerGain * p->Volume * std::pow(10.0f, -3.0f / 20.0f)) < 1e-3f);
    be.Voices.clear();
    wa.Update(1.0f);
    wa.SetListener(glm::vec3(0.0f));
    wa.Shot("ak", glm::vec3(10.0f, 0.0f, 0.0f), false);
    // A soldier's: its offset (-10) and the cap (+6) on the file's mix_db; Min 5 m.
    CHECK(be.Voices.size() == 1 && std::fabs(be.Voices[0].Volume - std::pow(10.0f, (-3.0f - 10.0f + 6.0f) / 20.0f)) < 2e-3f &&
          std::fabs(be.Voices[0].Voice.MinDistance - 5.0f) < 1e-3f && be.Voices[0].Voice.Group == MixGroup::Threat);
    // Foley steps (no ref distance): the same single mix_db.
    SoundSet* step = wa.FoleySet("step_wood", "walk");
    step->VolumeJitterDb = 0.0f;
    be.Voices.clear();
    SoundPlayer::Request r;
    wa.Player().Play(*step, r);
    CHECK(be.Voices.size() == 1 && std::fabs(be.Voices[0].Volume - std::pow(10.0f, -9.5f / 20.0f)) < 1e-4f);
    // A Data File's own files and mixDb win over the manifest's: the manifest does not replace them, the set's mixDb replaces mix_db.
    p->ApplyJson(R"({"layers":{"mech":{"files":["assets/mine.wav"],"mixDb":-12}}})");
    CHECK(p->Mech.Set.FilesExplicit && p->Mech.Set.Files.size() == 1 && p->Mech.Set.FileGainDb.empty() && std::fabs(p->Mech.Set.GainLin(0) - std::pow(10.0f, -12.0f / 20.0f)) < 1e-5f);
    wa.FillSet(p->Mech.Set); // (has files: left alone)
    CHECK(p->Mech.Set.Files[0] == "assets/mine.wav");
    SoundSet viaJson = SoundSet::FromJson("snd.x.y", R"({"files":["a.wav"],"mixDb":-3})");
    CHECK(viaJson.HasMixDb && viaJson.MixDb == -3.0f && SoundSet::FromJson("snd.x.y", viaJson.ToJson()).MixDb == -3.0f);
    wa.Stop();
}

ReverbZoneVolume AmbienceZone(const glm::vec3& at, float radius, SpaceClass c, const char* key, float volume, int priority, float fade) {
    ReverbZoneVolume z;
    z.Center = at;
    z.Shape = 1;
    z.Radius = radius;
    z.FadeDistance = fade;
    z.Class = c;
    z.Reverb.Class = (int)c;
    z.Priority = priority;
    z.Ambience = key;
    z.AmbienceVolume = volume;
    return z;
}

void TestZoneAmbienceBeds() {
    FakeBackend be;
    WeaponAudio& wa = WeaponAudio::Get();
    wa.StartForTest("", &be);
    wa.SetManifestForTest(MixManifest());
    BoxRoom field{{-5000.0f, -50.0f, -5000.0f}, {5000.0f, 500.0f, 5000.0f}};
    wa.ListenerProbe().SetRayFn(field.Fn());
    // Two zones side by side: A (hall) with "snd.amb.a", B (room) with "snd.amb.b" at half volume, a 4 m fade on each.
    wa.Zones().Set({AmbienceZone(glm::vec3(0.0f), 10.0f, SpaceClass::IndoorLarge, "snd.amb.a", 1.0f, 0, 4.0f),
                    AmbienceZone(glm::vec3(30.0f, 0.0f, 0.0f), 10.0f, SpaceClass::IndoorSmall, "snd.amb.b", 0.5f, 0, 4.0f)});
    auto level = [&](const char* file) {
        float v = -1.0f;
        for (const auto& x : be.Voices)
            if (x.Playing && x.Voice.File == file) v = x.Volume;
        return v;
    };
    auto step = [&](float seconds) {
        for (float t = 0.0f; t < seconds - 1e-4f; t += 0.05f) wa.Update(0.05f);
    };
    const float baseA = std::pow(10.0f, -4.0f / 20.0f), baseB = std::pow(10.0f, -8.0f / 20.0f);
    // Nothing yet: outside both zones, no bed plays.
    wa.SetListener(glm::vec3(15.0f, 0.0f, 0.0f));
    step(1.5f);
    CHECK(level("assets/Audio/Ambience/amb_a_1.wav") < 0.0f && level("assets/Audio/Ambience/amb_b_1.wav") < 0.0f);
    // Inside A: the bed starts, a 2D loop on the ambient bus with no reverb send, fading in over a second to its mix_db level.
    wa.SetListener(glm::vec3(0.0f));
    step(0.25f);
    const float early = level("assets/Audio/Ambience/amb_a_1.wav");
    CHECK(early > 0.0f && early < 0.4f * baseA); // a quarter of the way up the 1 s fade
    step(1.2f);
    CHECK(std::fabs(level("assets/Audio/Ambience/amb_a_1.wav") - baseA) < 0.01f && level("assets/Audio/Ambience/amb_b_1.wav") < 0.0f);
    int loops = 0;
    for (const auto& v : be.Voices)
        if (v.Playing && v.Voice.Loop) {
            ++loops;
            CHECK(!v.Voice.Spatial && v.Voice.Bus == AudioEngine::Bus::Ambient && v.Voice.ReverbSend == 0.0f && !v.Voice.Occlusion);
        }
    CHECK(loops == 1);
    // On the edge shared by two zones the beds crossfade by their zone weights (equal power): half each -> sqrt(0.5) of A, sqrt(0.5) x 0.5 of B.
    wa.Zones().Set({AmbienceZone(glm::vec3(0.0f), 12.0f, SpaceClass::IndoorLarge, "snd.amb.a", 1.0f, 0, 4.0f),
                    AmbienceZone(glm::vec3(20.0f, 0.0f, 0.0f), 12.0f, SpaceClass::IndoorSmall, "snd.amb.b", 0.5f, 0, 4.0f)});
    wa.SetListener(glm::vec3(10.0f, 0.0f, 0.0f)); // 2 m inside each 4 m fade: both zones at weight 0.5
    const ReverbZoneMix mid = wa.Zones().Mix(glm::vec3(10.0f, 0.0f, 0.0f));
    CHECK(mid.ClaimCount == 2);
    float wa_ = 0.0f, wb = 0.0f;
    for (int i = 0; i < mid.ClaimCount; ++i) (wa.Zones().Zones()[(size_t)mid.Claims[i].Zone].Ambience == "snd.amb.a" ? wa_ : wb) = mid.Claims[i].Weight;
    step(2.5f);
    CHECK(std::fabs(level("assets/Audio/Ambience/amb_a_1.wav") - std::sqrt(wa_) * baseA) < 0.01f);
    CHECK(std::fabs(level("assets/Audio/Ambience/amb_b_1.wav") - std::sqrt(wb) * 0.5f * baseB) < 0.01f);
    // A teleport is a fade, not a step: from B back to A, A comes up by at most 1 per second.
    wa.SetListener(glm::vec3(0.0f));
    wa.Update(0.1f);
    CHECK(level("assets/Audio/Ambience/amb_a_1.wav") < std::sqrt(wa_) * baseA + 0.1f * baseA + 0.01f);
    step(2.0f);
    CHECK(std::fabs(level("assets/Audio/Ambience/amb_a_1.wav") - baseA) < 0.01f && level("assets/Audio/Ambience/amb_b_1.wav") < 0.0f); // B faded out and stopped
    // No ambience key: nothing plays; a key with no recording: nothing plays either.
    wa.Zones().Set({AmbienceZone(glm::vec3(0.0f), 12.0f, SpaceClass::IndoorLarge, "", 1.0f, 0, 0.0f)});
    step(1.5f);
    CHECK(level("assets/Audio/Ambience/amb_a_1.wav") < 0.0f);
    wa.Zones().Set({AmbienceZone(glm::vec3(0.0f), 12.0f, SpaceClass::IndoorLarge, "snd.amb.missing", 1.0f, 0, 0.0f)});
    const size_t before = be.Voices.size();
    step(1.5f);
    CHECK(be.Voices.size() == before);
    // Stop (the end of Play) stops them all.
    wa.Zones().Set({AmbienceZone(glm::vec3(0.0f), 12.0f, SpaceClass::IndoorLarge, "snd.amb.a", 1.0f, 0, 0.0f)});
    step(1.5f);
    CHECK(level("assets/Audio/Ambience/amb_a_1.wav") > 0.0f);
    wa.Stop();
    CHECK(be.Live() == 0);
}

void TestReverbZoneOldKeysAndNewFields() {
    if (ComponentRegistry::All().empty()) ComponentRegistry::RegisterEngineComponents();
    // A scene saved before the convolution reverb: its Reverb Zone keys still load and mean something sensible.
    const char* oldScene = R"({"formatVersion":4,"empties":[
        {"id":1,"name":"Hall","parentId":-1,"position":[0,0,0],"rotation":[0,0,0,1],"scale":[1,1,1],
         "Reverb Zone":{"Decay Time":3.4,"Early/Late Mix":0.4,"Enabled":true,"Extents":[25,8,15],"Fade Distance":1.5,"HF Damping":0.2,"Pre-Delay ms":36.0,
                        "Priority":30,"Radius":6.0,"Reverb Mode":"Custom","Room Size":0.95,"Shape":"Box","Tail Class":"Indoor Large","Tail Gain":1.1,"Wet Level":0.35}}]})";
    World world;
    AssetLibrary assets;
    CHECK(SceneSerializer::LoadFromString(world, assets, oldScene));
    const ReverbZoneComponent* z = nullptr;
    for (const entt::entity e : world.Registry.view<ReverbZoneComponent>()) z = &world.Registry.get<ReverbZoneComponent>(e);
    CHECK(z != nullptr);
    if (!z) return;
    CHECK(z->ReverbMode == 1 && z->TailClass == 3 && z->PreDelayMs == 36.0f && z->Old.WetLevel == 0.35f && z->Old.HfDamping == 0.2f && z->Priority == 30);
    const ReverbPreset r = z->Resolved();
    CHECK(std::fabs(r.WetDb) < 1e-4f && std::fabs(r.HfDampDb - 2.0f) < 1e-4f && r.PreDelayMs == 36.0f && r.Ir.empty() && r.Class == 3); // 0.35 is that class's old default: no trim
    CHECK(z->Ambience.empty() && z->AmbienceVolume == 1.0f && z->WetDb == 0.0f && z->LowCutHz == 80.0f);
    // The new fields round-trip, under their own keys.
    World w2;
    {
        const entt::entity e = w2.Registry.create();
        w2.Registry.emplace<TransformComponent>(e);
        w2.Registry.emplace<NameComponent>(e).Name = "Room";
        ReverbZoneComponent& c = w2.Registry.emplace<ReverbZoneComponent>(e);
        c.ReverbMode = 1;
        c.Ir = "assets/Audio/IR/x.wav";
        c.WetDb = -2.5f;
        c.PreDelayMs = 12.0f;
        c.HfDampDb = 3.0f;
        c.LowCutHz = 140.0f;
        c.Ambience = "snd.amb.indoor_large";
        c.AmbienceVolume = 0.6f;
    }
    const std::string saved = SceneSerializer::SaveToString(w2, assets);
    CHECK(saved.find("\"Wet dB\"") != std::string::npos && saved.find("\"Ambience\"") != std::string::npos && saved.find("\"Ambience Volume\"") != std::string::npos);
    World w3;
    CHECK(SceneSerializer::LoadFromString(w3, assets, saved));
    const ReverbZoneComponent* c3 = nullptr;
    for (const entt::entity e : w3.Registry.view<ReverbZoneComponent>()) c3 = &w3.Registry.get<ReverbZoneComponent>(e);
    CHECK(c3 && c3->Ir == "assets/Audio/IR/x.wav" && c3->WetDb == -2.5f && c3->PreDelayMs == 12.0f && c3->HfDampDb == 3.0f && c3->LowCutHz == 140.0f &&
          c3->Ambience == "snd.amb.indoor_large" && std::fabs(c3->AmbienceVolume - 0.6f) < 1e-6f);
    // The fields are reflected with tooltips and the labels the scene lanes write.
    for (const char* label : {"IR", "Wet (dB)", "Pre-Delay (ms)", "HF Damping (dB)", "Low Cut (Hz)", "Ambience", "Ambience Volume", "Tail Class", "Reverb Mode"}) {
        bool found = false;
        for (const auto& rc : ComponentRegistry::All())
            if (std::string(rc.Meta.Name) == "Reverb Zone")
                for (const ReflectField& f : rc.Meta.Fields)
                    if (std::string(f.Name) == label) found = f.Tooltip && f.Tooltip[0];
        CHECK(found);
    }
}

// --- the real node graph, offline (no audio device) -------------------------------------------------------------------------

void WriteWav16(const std::filesystem::path& path, const std::vector<float>& stereo, int rate) {
    std::ofstream f(path, std::ios::binary);
    auto u32 = [&](std::uint32_t v) { f.write(reinterpret_cast<const char*>(&v), 4); };
    auto u16 = [&](std::uint16_t v) { f.write(reinterpret_cast<const char*>(&v), 2); };
    const std::uint32_t bytes = (std::uint32_t)stereo.size() * 2;
    f.write("RIFF", 4);
    u32(36 + bytes);
    f.write("WAVEfmt ", 8);
    u32(16);
    u16(1);
    u16(2);
    u32((std::uint32_t)rate);
    u32((std::uint32_t)rate * 4);
    u16(4);
    u16(16);
    f.write("data", 4);
    u32(bytes);
    for (float v : stereo) {
        const std::int16_t s = (std::int16_t)std::lround(std::clamp(v, -1.0f, 1.0f) * 32767.0f);
        f.write(reinterpret_cast<const char*>(&s), 2);
    }
}

void TestOfflineEngineLimiterAndReverbCalibration() {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "tartarus_audio_ut";
    std::error_code ec;
    fs::create_directories(dir, ec);
    const int rate = 48000;
    Lcg rng;
    std::vector<float> tone((size_t)rate / 2 * 2), noise((size_t)rate * 2 * 2), ir;
    for (size_t i = 0; i < tone.size() / 2; ++i) tone[2 * i] = tone[2 * i + 1] = std::sin(6.2831853f * 1000.0f * (float)i / (float)rate);
    for (size_t i = 0; i < noise.size() / 2; ++i) noise[2 * i] = noise[2 * i + 1] = 0.25f * rng.Next();
    const std::vector<float> hl = NoiseIr(rate * 3 / 10, 0.25f, 51u), hr = NoiseIr(rate * 3 / 10, 0.25f, 52u);
    for (size_t i = 0; i < hl.size(); ++i) { ir.push_back(hl[i]); ir.push_back(hr[i]); }
    const std::string tonePath = (dir / "tone.wav").string(), noisePath = (dir / "noise.wav").string(), irPath = (dir / "ir.wav").string();
    WriteWav16(tonePath, tone, rate);
    WriteWav16(noisePath, noise, rate);
    WriteWav16(irPath, ir, rate);

    AudioEngine::InitOffline(rate);
    CHECK(AudioEngine::IsInitialized() && AudioEngine::IsOffline() && AudioEngine::SampleRate() == rate);
    if (!AudioEngine::IsInitialized()) return;
    AudioEngine::EnableTaps(true);
    CHECK(AudioEngine::Load(tonePath) && AudioEngine::Load(noisePath) && AudioEngine::PreloadIr(irPath));
    std::vector<float> master, pre, wet;
    auto render = [&](float seconds) {
        for (int done = 0; done < (int)(seconds * (float)rate); done += 480) {
            AudioEngine::RenderOffline(nullptr, 480);
            AudioEngine::Update();
        }
        AudioEngine::DrainTaps(master, pre, wet);
    };
    // The master limiter: a full-scale tone played at +12 dB comes out under the ceiling (the tap before the limiter proves it was over).
    AudioEngine::SetReverbGlide(0.01f);
    const AudioEngine::SoundHandle h = AudioEngine::Play(tonePath, 4.0f);
    CHECK(h != AudioEngine::InvalidHandle);
    render(0.7f);
    CHECK(LoudnessMeter::PeakDb(pre, 0, pre.size() / 2) > 9.0f);                       // +12 dBFS going in
    CHECK(LoudnessMeter::PeakDb(master, 0, master.size() / 2) <= -1.0f + 1e-3f);      // never over the ceiling
    CHECK(AudioEngine::TakeLimiterGainReductionDb() > 10.0f && AudioEngine::GetMeter(AudioEngine::MeterMaster).PeakDb <= -0.99f);
    CHECK(AudioEngine::VoiceCount() >= 0);
    // The limiter is a setting: lowered to -6 dB the same tone comes out at -6 dB.
    LimiterSettings ls = AudioEngine::GetMasterLimiter();
    CHECK(ls.Enabled && ls.CeilingDb == -1.0f && ls.LookaheadMs == 1.5f && ls.ReleaseMs == 80.0f);
    ls.CeilingDb = -6.0f;
    AudioEngine::SetMasterLimiter(ls);
    master.clear(); pre.clear(); wet.clear();
    AudioEngine::Play(tonePath, 4.0f);
    render(0.7f);
    CHECK(LoudnessMeter::PeakDb(master, 0, master.size() / 2) <= -6.0f + 1e-3f && LoudnessMeter::PeakDb(master, 0, master.size() / 2) > -6.5f);
    ls.CeilingDb = -1.0f;
    AudioEngine::SetMasterLimiter(ls);
    AudioEngine::StopAll();
    render(0.3f);

    // The calibration contract: a send of 1 into a space at Wet -6 dB returns -6 dB of the dry sound (RMS over the event and its tail).
    AudioEngine::ReverbSpec spec;
    spec.Count = 1;
    spec.Layers[0].Ir = irPath;
    spec.Layers[0].Weight = 1.0f;
    spec.Layers[0].WetDb = -6.0f;
    AudioEngine::SetReverb(spec);
    master.clear(); pre.clear(); wet.clear();
    AudioEngine::VoiceFx fx;
    fx.ReverbSend = 1.0f;
    AudioEngine::Play(noisePath, 1.0f, false, AudioEngine::Bus::SFX, 0.0f, &fx);
    render(2.8f);
    std::vector<float> dry(pre.size());
    for (size_t i = 0; i < pre.size(); ++i) dry[i] = pre[i] - wet[i];
    const float ratio = LoudnessMeter::RmsDb(wet, 0, wet.size() / 2) - LoudnessMeter::RmsDb(dry, 0, dry.size() / 2);
    std::printf("[AudioTest] offline engine: wet/dry %.2f dB (expected -6.0)\n", ratio);
    CHECK(std::fabs(ratio + 6.0f) < 1.5f);
    CHECK(AudioEngine::GetReverbInfo().Instances == 1);
    CHECK(AudioEngine::GetMeter(AudioEngine::MeterBusFirst).ShortTermLufs > -60.0f); // the SFX bus meter saw the noise
    // No layers (no impulse response for the space): the reverb fades to silence.
    AudioEngine::SetReverb(AudioEngine::ReverbSpec{});
    render(0.5f);
    master.clear(); pre.clear(); wet.clear();
    AudioEngine::Play(noisePath, 1.0f, false, AudioEngine::Bus::SFX, 0.0f, &fx);
    render(1.0f);
    CHECK(LoudnessMeter::RmsDb(wet, 0, wet.size() / 2) < -100.0f);
    // Constant-power panning (the patched miniaudio spatializer): a 3D voice inside its Min Distance has the power of the same voice
    // played 2D, whether it is ahead, to the side or behind; only the balance of the channels moves.
    AudioEngine::SetListener(glm::vec3(0.0f), glm::vec3(0.0f, 0.0f, -1.0f));
    AudioEngine::StopAll(); // (the noise above is still playing)
    auto powerAt = [&](const glm::vec3* where, float* rightShare) {
        render(0.2f);
        master.clear(); pre.clear(); wet.clear();
        const AudioEngine::SoundHandle v = AudioEngine::Play(tonePath, 0.25f);
        if (where) {
            AudioEngine::SetPosition(v, *where);
            AudioEngine::SetRolloff(v, AudioEngine::Rolloff::Logarithmic, 2.0f, 50.0f);
        }
        render(0.4f);
        double l = 0.0, r = 0.0;
        for (size_t i = pre.size() / 4; i < pre.size() / 2; ++i) { l += (double)pre[2 * i] * pre[2 * i]; r += (double)pre[2 * i + 1] * pre[2 * i + 1]; }
        if (rightShare) *rightShare = (float)(r / std::max(l + r, 1e-30));
        return 10.0 * std::log10(std::max(l + r, 1e-30));
    };
    const double flat = powerAt(nullptr, nullptr);
    const glm::vec3 ahead(0.0f, 0.0f, -1.0f), right(1.0f, 0.0f, 0.0f), behind(0.0f, 0.0f, 1.0f);
    float shareAhead = 0.0f, shareRight = 0.0f;
    const double pAhead = powerAt(&ahead, &shareAhead), pRight = powerAt(&right, &shareRight), pBehind = powerAt(&behind, nullptr);
    std::printf("[AudioTest] 3D power re 2D: ahead %+.2f dB, right %+.2f dB, behind %+.2f dB\n", pAhead - flat, pRight - flat, pBehind - flat);
    CHECK(std::fabs(pAhead - flat) < 0.3 && std::fabs(pRight - flat) < 0.3 && std::fabs(pBehind - flat) < 0.3);
    CHECK(std::fabs(shareAhead - 0.5f) < 0.02f && shareRight > 0.8f); // centred ahead, panned (not just louder) to the side
    AudioEngine::Shutdown();
    CHECK(!AudioEngine::IsInitialized());
    fs::remove_all(dir, ec);
}

// --- engine fixes -------------------------------------------------------------------------------------------------

// A NaN / Inf sample never poisons the limiter, the reverb or the meter; a changed trim ramps instead of stepping.
void TestAudioNonFiniteInputIsScrubbed() {
    const int rate = 48000;
    const float nan = std::numeric_limits<float>::quiet_NaN(), inf = std::numeric_limits<float>::infinity();
    {
        MasterLimiter lim(rate);
        LimiterSettings s;
        s.GlueEnabled = true;
        lim.Configure(s);
        const int block = 480;
        std::vector<float> in((size_t)block * 2, 0.3f), out((size_t)block * 2);
        lim.Process(in.data(), out.data(), block);
        in[10] = nan;
        in[11] = inf;
        in[300] = -inf;
        lim.Process(in.data(), out.data(), block);
        bool finite = true;
        for (float v : out) finite = finite && std::isfinite(v);
        CHECK(finite);
        std::fill(in.begin(), in.end(), 0.3f);
        for (int k = 0; k < 4; ++k) lim.Process(in.data(), out.data(), block); // and it keeps working afterwards
        CHECK(std::fabs(out[(size_t)block]) > 0.1f && std::fabs(out[(size_t)block]) <= std::pow(10.0f, -1.0f / 20.0f) + 1e-6f);
    }
    {
        ConvolutionReverb verb(rate, false);
        const std::vector<float> h = NoiseIr(rate / 4, 0.2f, 31u);
        verb.AddIr(IrData::FromSamples(h.data(), h.data(), (int)h.size(), rate));
        ReverbRtTarget t;
        t.Count = 1;
        t.Layers[0] = {0, 1.0f, 1.0f, 0.0f, 0.0f, 0.0f};
        verb.SetTarget(t);
        Lcg rng;
        std::vector<float> in(960), out(960);
        bool finite = true;
        for (int k = 0; k < 20; ++k) {
            for (float& v : in) v = 0.3f * rng.Next();
            if (k == 3) in[100] = nan;
            if (k == 4) in[200] = inf;
            verb.Process(in.data(), out.data(), 480);
            if (k >= 3) for (float v : out) finite = finite && std::isfinite(v);
        }
        CHECK(finite);
    }
    {
        LoudnessMeter meter(rate); // (noise, not DC: the K-weighting's high-pass takes DC out)
        Lcg rng;
        std::vector<float> in((size_t)rate / 5 * 2);
        for (float& v : in) v = 0.3f * rng.Next();
        in[50] = nan;
        meter.Process(in.data(), (int)in.size() / 2);
        for (float& v : in) v = 0.3f * rng.Next();
        meter.Process(in.data(), (int)in.size() / 2);
        meter.Process(in.data(), (int)in.size() / 2);
        CHECK(std::isfinite(meter.MomentaryLufs()) && meter.MomentaryLufs() > -40.0f && meter.PeakDb() > -20.0f);
    }
    {
        // a trim change is a ramp across the block, not a step
        MasterLimiter lim(rate);
        const int block = 480;
        std::vector<float> in((size_t)block * 2, 0.1f), out((size_t)block * 2);
        lim.Process(in.data(), out.data(), block); // (fills the look-ahead)
        LimiterSettings s;
        s.TrimDb = -20.0f;
        lim.Configure(s);
        lim.Process(in.data(), out.data(), block);
        float step = 0.0f;
        for (int i = 1; i < block; ++i) step = std::max(step, std::fabs(out[(size_t)(2 * i)] - out[(size_t)(2 * i - 2)]));
        CHECK(step < 1e-3f && out[(size_t)(2 * (block - 1))] < 0.1f);
    }
}

// the pre-delay ring follows the sample rate (a fixed 16384 frames wrapped a 250 ms delay above ~65 kHz).
void TestConvolutionReverbPreDelayAtHighRates() {
    for (int rate : {48000, 192000}) {
        ConvolutionReverb verb(rate, false);
        std::vector<float> h((size_t)4096, 0.0f);
        h[0] = 1.0f;
        verb.AddIr(IrData::FromSamples(h.data(), h.data(), (int)h.size(), rate));
        ReverbRtTarget t;
        t.Count = 1;
        t.Layers[0] = {0, 1.0f, 1.0f, 250.0f, 0.0f, 0.0f};
        verb.SetTarget(t);
        const int delay = rate / 4, total = delay + 2000, block = 480;
        std::vector<float> in((size_t)block * 2, 0.0f), out((size_t)block * 2);
        int peakAt = -1;
        float peak = 0.0f;
        for (int pos = 0; pos < total; pos += block) {
            std::fill(in.begin(), in.end(), 0.0f);
            if (pos == 0) in[0] = in[1] = 1.0f;
            verb.Process(in.data(), out.data(), block);
            for (int i = 0; i < block; ++i)
                if (std::fabs(out[(size_t)(2 * i)]) > peak) {
                    peak = std::fabs(out[(size_t)(2 * i)]);
                    peakAt = pos + i;
                }
        }
        CHECK(peak > 0.05f && std::abs(peakAt - delay) <= 2);
    }
}

// two layers on one IR average their settings by weight instead of the last one winning.
void TestConvolutionReverbSharedInstanceAveragesLayers() {
    const int rate = 48000;
    const std::vector<float> h = NoiseIr(rate / 4, 0.2f, 41u);
    auto run = [&](bool twoLayers) {
        ConvolutionReverb verb(rate, false);
        verb.AddIr(IrData::FromSamples(h.data(), h.data(), (int)h.size(), rate));
        ReverbRtTarget t;
        t.GlideSeconds = 0.05f;
        if (twoLayers) {
            t.Count = 2;
            t.Layers[0] = {0, 0.5f, 1.0f, 0.0f, 0.0f, 0.0f};
            t.Layers[1] = {0, 0.5f, 0.0f, 0.0f, 0.0f, 0.0f}; // (the second layer is silent: the last-one-wins bug returned silence)
        } else {
            t.Count = 1;
            t.Layers[0] = {0, 1.0f, 0.5f, 0.0f, 0.0f, 0.0f};
        }
        verb.SetTarget(t);
        Lcg rng;
        std::vector<float> in(960), out(960);
        double e = 0.0;
        for (int k = 0; k < 100; ++k) {
            for (float& v : in) v = 0.3f * rng.Next();
            verb.Process(in.data(), out.data(), 480);
            if (k >= 60) for (float v : out) e += (double)v * v;
        }
        return e;
    };
    const double a = run(true), b = run(false);
    CHECK(b > 1e-6 && std::fabs(Db(a / b)) < 0.5);
}

// with every slot taken, an idle one the target does not name is recycled for a new IR.
void TestConvolutionReverbRecyclesIdleSlots() {
    const int rate = 48000;
    ConvolutionReverb verb(rate, false);
    std::vector<std::shared_ptr<const IrData>> irs;
    for (int i = 0; i < ConvolutionReverb::kMaxInstances + 2; ++i) {
        const std::vector<float> h = NoiseIr(rate / 8, 0.1f, 60u + (unsigned)i);
        irs.push_back(IrData::FromSamples(h.data(), h.data(), (int)h.size(), rate));
    }
    for (int i = 0; i < ConvolutionReverb::kMaxInstances; ++i) CHECK(verb.AddIr(irs[(size_t)i]) == i);
    ReverbRtTarget t;
    t.Count = 1;
    t.Layers[0] = {0, 1.0f, 1.0f, 0.0f, 0.0f, 0.0f};
    verb.SetTarget(t);
    CHECK(verb.AddIr(irs[12]) == -1); // the audio thread has not picked the target up yet: nothing is recycled
    std::vector<float> in(960, 0.1f), out(960);
    verb.Process(in.data(), out.data(), 480);
    const int a = verb.AddIr(irs[12]);
    CHECK(a > 0 && a < ConvolutionReverb::kMaxInstances); // never slot 0 (the running one)
    CHECK(verb.AddIr(irs[13], 1u << 5) != 5);             // a slot the caller still uses is left alone
    CHECK(verb.GetInfo().Instances == ConvolutionReverb::kMaxInstances);
    t.Layers[0].Instance = a; // and the recycled slot works
    verb.SetTarget(t);
    for (int k = 0; k < 20; ++k) verb.Process(in.data(), out.data(), 480);
    CHECK(verb.GetInfo().On[a]);
}

// switching a bus off resets the reverb, so switching it on does not replay the old tail.
void TestConvolutionReverbSilenceDropsTail() {
    const int rate = 48000;
    const std::vector<float> h = NoiseIr(rate / 2, 0.5f, 51u);
    auto tailEnergy = [&](bool silence) {
        ConvolutionReverb verb(rate, false);
        verb.AddIr(IrData::FromSamples(h.data(), h.data(), (int)h.size(), rate));
        ReverbRtTarget t;
        t.Count = 1;
        t.Layers[0] = {0, 1.0f, 1.0f, 0.0f, 0.0f, 0.0f};
        t.GlideSeconds = 0.01f;
        verb.SetTarget(t);
        Lcg rng;
        std::vector<float> in(960), out(960);
        for (int k = 0; k < 20; ++k) {
            for (float& v : in) v = 0.3f * rng.Next();
            verb.Process(in.data(), out.data(), 480);
        }
        if (silence) verb.Silence();
        std::fill(in.begin(), in.end(), 0.0f);
        double e = 0.0;
        for (int k = 0; k < 5; ++k) {
            verb.Process(in.data(), out.data(), 480);
            for (float v : out) e += (double)v * v;
        }
        return e;
    };
    CHECK(tailEnergy(false) > 1e-4 && tailEnergy(true) < 1e-9);
}

// a convolver with tail blocks queued on the worker destroys cleanly (the worker drains its queue first).
void TestConvolverDestroyWithQueuedTail() {
    const int rate = 48000;
    const std::vector<float> h = NoiseIr(rate, 0.8f, 71u);
    auto worker = std::make_unique<TailWorker>();
    {
        Convolver c(IrData::FromSamples(h.data(), h.data(), (int)h.size(), rate), worker.get());
        std::vector<float> in(4096, 0.2f), l(4096), r(4096);
        for (int k = 0; k < 6; ++k) c.Process(in.data(), l.data(), r.data(), 4096);
    } // (~Convolver waits, bounded, for the posted blocks)
    worker.reset(); // (reaching here is the check: the destructor waited for the queued blocks and returned)
}

// disabled foley is silent but every footfall still reaches the step listener (the blood's footprints); NpcGone drops a soldier's stride.
void TestFoleyDisabledStillReportsSteps() {
    World world;
    FakeBackend be;
    WeaponAudio::Get().StartForTest("", &be);
    FoleyAudio& fo = FoleyAudio::Get();
    FoleyAudioComponent t;
    t.Enabled = false;
    fo.StartForTest(t);
    WeaponAudio::Get().ClearHistory();
    int playerSteps = 0, npcSteps = 0;
    fo.SetStepListener([&](int walker, const glm::vec3&, const glm::vec3&, int) { (walker < 0 ? playerSteps : npcSteps)++; });
    FoleyPlayerInput in;
    in.Velocity = glm::vec3(2.0f, 0.0f, 0.0f);
    const float dt = 1.0f / 60.0f;
    for (int i = 0; i < 600; ++i) {
        fo.UpdatePlayer(world, dt, in);
        fo.NpcWalk(world, 1, glm::vec3(0.0f), glm::vec3(2.0f, 0.0f, 0.0f), false, dt);
    }
    CHECK(std::abs(playerSteps - 25) <= 1 && std::abs(npcSteps - 25) <= 1);
    CHECK(WeaponAudio::Get().History().empty() && be.Voices.empty() && fo.StepsPlayed() == 0);
    // Enabled again: the same steps are heard.
    t.Enabled = true;
    fo.StartForTest(t);
    for (int i = 0; i < 600; ++i) fo.UpdatePlayer(world, dt, in);
    CHECK(fo.StepsPlayed() > 20 && !WeaponAudio::Get().History().empty());

    // NpcGone: half a stride walked, the soldier goes, a new one with his id walks the other half - no step yet.
    fo.StartForTest(t);
    int steps = 0;
    fo.SetStepListener([&](int, const glm::vec3&, const glm::vec3&, int) { ++steps; });
    for (int i = 0; i < 20; ++i) fo.NpcWalk(world, 3, glm::vec3(0.0f), glm::vec3(2.0f, 0.0f, 0.0f), false, dt);
    fo.NpcGone(3);
    for (int i = 0; i < 20; ++i) fo.NpcWalk(world, 3, glm::vec3(0.0f), glm::vec3(2.0f, 0.0f, 0.0f), false, dt);
    CHECK(steps == 0);
    fo.SetStepListener(nullptr);
    WeaponAudio::Get().Stop();
}

// portals find their named rooms among the enabled zones only; the first of two same-named zones wins; an unknown name
// falls back to the zone on that side; a rename re-resolves; past 8 claims the rest stays with the probe.
void TestReverbZoneNamesAndClaimCap() {
    World world;
    auto zone = [&](const char* name, const glm::vec3& at, bool enabled) {
        const entt::entity e = world.Registry.create();
        world.Registry.emplace<TransformComponent>(e).Position = at;
        world.Registry.emplace<NameComponent>(e).Name = name;
        ReverbZoneComponent& z = world.Registry.emplace<ReverbZoneComponent>(e);
        z.Enabled = enabled;
        z.FadeDistance = 0.0f;
        z.Extents = glm::vec3(2.0f);
        return e;
    };
    const entt::entity offTwin = zone("Twin", glm::vec3(100.0f, 0.0f, 0.0f), false);
    const entt::entity twin = zone("Twin", glm::vec3(200.0f, 0.0f, 0.0f), true);
    zone("Dup", glm::vec3(300.0f, 0.0f, 0.0f), true);
    zone("Dup", glm::vec3(400.0f, 0.0f, 0.0f), true);
    const entt::entity side = zone("Side", glm::vec3(0.0f, 0.0f, -0.6f), true); // holds the portal's -Z probe point
    const entt::entity renamed = zone("Before", glm::vec3(500.0f, 0.0f, 0.0f), true);
    const entt::entity portal = world.Registry.create();
    world.Registry.emplace<TransformComponent>(portal);
    ReverbPortalComponent& pc = world.Registry.emplace<ReverbPortalComponent>(portal);
    pc.RoomA = "Twin";
    pc.RoomB = "Dup";
    ReverbZones zones;
    zones.Build(world);
    CHECK(zones.Portals().size() == 1);
    CHECK(zones.Portals()[0].RoomA == (unsigned)twin && zones.Portals()[0].RoomA != (unsigned)offTwin); // a disabled zone is no room
    {
        const ReverbZoneVolume* first = nullptr;
        for (const ReverbZoneVolume& z : zones.Zones())
            if (z.Name == "Dup") { first = &z; break; }
        CHECK(first && zones.Portals()[0].RoomB == first->Entity); // two Dup: the first by priority order
    }
    // A name nobody has: the zone on that side of the portal.
    world.Registry.get<ReverbPortalComponent>(portal).RoomA = "Nobody";
    zones.Build(world);
    CHECK(zones.Portals()[0].RoomA == (unsigned)side);
    // A rename: the portal names "After"; renaming the zone re-resolves it.
    world.Registry.get<ReverbPortalComponent>(portal).RoomA = "After";
    zones.Build(world);
    CHECK(zones.Portals()[0].RoomA == (unsigned)side);
    world.Registry.get<NameComponent>(renamed).Name = "After";
    zones.Refresh(world);
    CHECK(zones.Portals()[0].RoomA == (unsigned)renamed);

    // Claim cap: ten zones each taking a sliver; what no claim records stays with the probe, so the shares still total 1.
    std::vector<ReverbZoneVolume> many;
    for (int i = 0; i < 10; ++i) {
        ReverbZoneVolume v;
        v.Shape = 1;
        v.Radius = 10.0f;
        v.FadeDistance = 100.0f;
        v.Priority = 10 - i;
        v.Entity = (unsigned)i;
        many.push_back(v);
    }
    ReverbZones crowd;
    crowd.Set(many);
    const ReverbZoneMix mix = crowd.Mix(glm::vec3(0.0f));
    float claimed = 0.0f, weights = 0.0f;
    for (int i = 0; i < mix.ClaimCount; ++i) claimed += mix.Claims[i].Weight;
    for (float w : mix.Weights) weights += w;
    CHECK(mix.ClaimCount == ReverbZoneMix::kMaxClaims);
    CHECK(std::fabs(claimed - weights) < 1e-5f && std::fabs(claimed + mix.ProbeShare - 1.0f) < 1e-4f);
}

// a burst is counted per shooter, an unknown gun makes no profile, and bad distances are made sane.
void TestWeaponShooterBurstsUnknownGunAndDistances() {
    FakeBackend be;
    WeaponAudio& wa = WeaponAudio::Get();
    wa.StartForTest("", &be);
    WeaponAudioProfile* ak = wa.Profile("ak");
    ak->Close.Set.Files = {"close.wav"};
    ak->Close.Every = 2; // every other round of a burst
    wa.SetListener(glm::vec3(0.0f));
    const glm::vec3 at(5.0f, 0.0f, 0.0f);
    wa.Shot("ak", at, false, 1u);
    wa.Shot("ak", at, false, 2u); // another soldier's first round of his own burst
    CHECK(be.Started("close.wav") == 2);
    wa.Shot("ak", at, false, 1u); // his second round: skipped
    CHECK(be.Started("close.wav") == 2);

    // An unknown gun: nothing is created, nothing plays.
    CHECK(wa.Profile("nope") == nullptr);
    CHECK(wa.Shot("nope", at, false, 1u) == 0);
    CHECK(!wa.HasEventFiles("nope", "mag_out"));
    CHECK(!wa.PlayEvent("snd.nope.mag_out", "", at, false));
    CHECK(wa.Profile("nope") == nullptr);

    // Distances: Min 0 / Max below Min reach the voice as Min > 0, Max >= Min.
    be.Voices.clear();
    ak->Close.Every = 1;
    ak->Close.Set.MinDistance = 0.0f;
    ak->Close.Set.MaxDistance = -4.0f;
    wa.Update(1.0f);
    wa.Shot("ak", at, false, 1u);
    bool sane = false;
    for (const auto& v : be.Voices)
        if (v.Voice.File == "close.wav") sane = v.Voice.MinDistance > 0.0f && v.Voice.MaxDistance >= v.Voice.MinDistance;
    CHECK(sane);
    ak->ApplyJson(R"({"layers":{"close":{"minDistance":0,"maxDistance":-1}}})");
    CHECK(ak->Close.Set.MinDistance > 0.0f && ak->Close.Set.MaxDistance >= ak->Close.Set.MinDistance);
    // A Data File's generic tail files do not leave the class tails marked explicit.
    ak->ApplyJson(R"({"layers":{"tail":{"files":["t.wav"]}}})");
    CHECK(ak->Tail.Set.FilesExplicit);
    for (const WeaponAudioProfile::Layer& l : ak->TailClass) CHECK(!l.Set.FilesExplicit && l.Set.Files.empty());
    wa.Stop();
}

// Moved from UnitTests.cpp (pure move).
namespace {

// #171 - Doppler velocities: metres per second between frames, zero when there's no previous
// frame and for teleports.
void TestDopplerVelocity() {
    const glm::vec3 v = AudioEngine::FrameVelocity(glm::vec3(0.0f), glm::vec3(1.0f, 0.0f, 0.0f), 0.1f);
    CHECK(std::abs(v.x - 10.0f) < 1e-4f && v.y == 0.0f && v.z == 0.0f);
    CHECK(AudioEngine::FrameVelocity(glm::vec3(0.0f), glm::vec3(1.0f), 0.0f) == glm::vec3(0.0f));
    CHECK(AudioEngine::FrameVelocity(glm::vec3(0.0f), glm::vec3(50.0f, 0.0f, 0.0f), 0.1f) == glm::vec3(0.0f));
}

} // namespace

// P-56's Play assets warm-up: the manifest's files once each, resolved as WeaponAudio preloads them; decoded off the
// main thread, then adopted into the preload table as Load would - a path already there (or failed) keeps its own.
void TestPlayAssetsWarmupSounds() {
    const char* text = R"({"files":[
        {"file":"Weapons/AKS74U/mag_out_2.wav","key":"snd.ak.mag_out"},
        {"file":"Weapons/AKS74U/mag_out_1.wav","key":"snd.ak.mag_out"},
        {"file":"Weapons/AKS74U/shot_close_1.wav","key":"snd.ak.shot","layer":"close"},
        {"file":"assets/Audio/Foley/concrete/walk_3.wav","key":"snd.foley.concrete.walk"}]})";
    const std::vector<std::string> files = PlayAssetsWarmup::ManifestSoundFiles(text);
    CHECK(files.size() == 4);
    CHECK(std::find(files.begin(), files.end(), ProjectPaths::Resolve("assets/Audio/Weapons/AKS74U/mag_out_1.wav")) != files.end());
    CHECK(std::find(files.begin(), files.end(), ProjectPaths::Resolve("assets/Audio/Foley/concrete/walk_3.wav")) != files.end());
    CHECK(PlayAssetsWarmup::ManifestSoundFiles("{not json").empty());

    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / UnitTestSupport::TempName("tartarus_warmup", "");
    std::error_code ec;
    fs::create_directories(dir, ec);
    std::vector<float> tone(2 * 4800);
    for (size_t i = 0; i < tone.size(); ++i) tone[i] = 0.25f * std::sin((float)i * 0.05f);
    const std::string a = (dir / "a.wav").u8string(), b = (dir / "b.wav").u8string(), missing = (dir / "missing.wav").u8string();
    WriteWav16(a, tone, 48000);
    WriteWav16(b, tone, 48000);
    CHECK(AudioEngine::Load(b)); // already preloaded: the warm-up's copy must not replace it
    std::atomic<bool> cancel{false};
    auto decoded = AudioEngine::DecodeForPreload({a, b, missing}, AudioEngine::PreloadDecodeFormat(), &cancel);
    CHECK(decoded != nullptr);
    CHECK(AudioEngine::DecodedBytes(*decoded) > 0);
    CHECK(!AudioEngine::IsPreloaded(a)); // decoding alone touches no engine state
    CHECK(AudioEngine::AdoptPreloaded(*decoded) == 1); // a only: b was there, missing failed (logged, as Load's)
    CHECK(AudioEngine::IsPreloaded(a) && AudioEngine::IsPreloaded(b) && !AudioEngine::IsPreloaded(missing));
    CHECK(!AudioEngine::Load(missing)); // remembered as failed, as a Load of it would have been
    // A cancel stops it before the next file.
    cancel = true;
    auto none = AudioEngine::DecodeForPreload({a, b}, AudioEngine::PreloadDecodeFormat(), &cancel);
    CHECK(none && AudioEngine::DecodedBytes(*none) == 0);
    // Waited on (hurry): no breathers. Four files with a 250 ms pause each would take a second.
    cancel = false;
    std::atomic<bool> hurry{true};
    const auto t0 = std::chrono::steady_clock::now();
    auto quick = AudioEngine::DecodeForPreload({a, b, a, b}, AudioEngine::PreloadDecodeFormat(), &cancel,
                                               std::chrono::milliseconds(250), &hurry);
    CHECK(quick && AudioEngine::DecodedCount(*quick) == 4);
    CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::milliseconds(500));
    fs::remove_all(dir, ec);
}

void RegisterAudioTests(UnitTestSupport::TestList& tests) {
    tests.push_back({"AudioNonFiniteInputIsScrubbed", TestAudioNonFiniteInputIsScrubbed});
    tests.push_back({"ConvolutionReverbPreDelayAtHighRates", TestConvolutionReverbPreDelayAtHighRates});
    tests.push_back({"ConvolutionReverbSharedInstanceAveragesLayers", TestConvolutionReverbSharedInstanceAveragesLayers});
    tests.push_back({"ConvolutionReverbRecyclesIdleSlots", TestConvolutionReverbRecyclesIdleSlots});
    tests.push_back({"ConvolutionReverbSilenceDropsTail", TestConvolutionReverbSilenceDropsTail});
    tests.push_back({"ConvolverDestroyWithQueuedTail", TestConvolverDestroyWithQueuedTail});
    tests.push_back({"SoundSetRoundRobinNeverRepeats", TestSoundSetRoundRobinNeverRepeats});
    tests.push_back({"SoundSetStealOldest", TestSoundSetStealOldest});
    tests.push_back({"SoundSetJitterPitchAndRequest", TestSoundSetJitterPitchAndRequest});
    tests.push_back({"SoundSetJsonRoundTrip", TestSoundSetJsonRoundTrip});
    tests.push_back({"DistanceBlendWeights", TestDistanceBlendWeights});
    tests.push_back({"AutofireVoiceCap", TestAutofireVoiceCap});
    tests.push_back({"FullAutoDecimationAndHeadroom", TestFullAutoDecimationAndHeadroom});
    tests.push_back({"AnchoredEventsLandOnTheContact", TestAnchoredEventsLandOnTheContact});
    tests.push_back({"AnimEventPlaysItsSet", TestAnimEventPlaysItsSet});
    tests.push_back({"WeaponAudioProfileComponentAndJson", TestProfileComponentAndJson});
    tests.push_back({"AudioManifestGroupsVariants", TestAudioManifestGroupsVariants});
    tests.push_back({"PlayAssetsWarmupSounds", TestPlayAssetsWarmupSounds});
    tests.push_back({"FoleyFootstepCadence", TestFoleyFootstepCadence});
    tests.push_back({"FoleyRules", TestFoleyRules});
    tests.push_back({"FoleyStopSettles", TestFoleyStopSettles});
    tests.push_back({"ForestSceneAudio", TestForestSceneAudio});
    tests.push_back({"AmbienceBed", TestAmbienceBed});
    tests.push_back({"FoleyLandingAndJump", TestFoleyLandingAndJump});
    tests.push_back({"EnvironmentClassifier", TestEnvironmentClassifier});
    tests.push_back({"EnvironmentCrossfadeWeights", TestEnvironmentCrossfadeWeights});
    tests.push_back({"EnvironmentRefreshThrottle", TestEnvironmentRefreshThrottle});
    tests.push_back({"EnvironmentTailSelectionAndFallback", TestEnvironmentTailSelectionAndFallback});
    tests.push_back({"ReverbZoneContainmentPriorityAndBlend", TestReverbZoneContainmentPriorityAndBlend});
    tests.push_back({"EnvironmentZonesBeatTheProbe", TestEnvironmentZonesBeatTheProbe});
    tests.push_back({"ReverbSendRoutingByCategory", TestReverbSendRoutingByCategory});
    tests.push_back({"SuppressedShotsDry", TestSuppressedShotsDry});
    tests.push_back({"FoleyDisabledStillReportsSteps", TestFoleyDisabledStillReportsSteps});
    tests.push_back({"ReverbZoneNamesAndClaimCap", TestReverbZoneNamesAndClaimCap});
    tests.push_back({"WeaponShooterBurstsUnknownGunAndDistances", TestWeaponShooterBurstsUnknownGunAndDistances});
    tests.push_back({"OcclusionLowPass", TestOcclusionLowPass});
    tests.push_back({"ReverbFollowsListenerSpace", TestReverbFollowsListenerSpace});
    tests.push_back({"CasingContactGating", TestCasingContactGating});
    tests.push_back({"ImpactSurfaceMappingAndFlesh", TestImpactSurfaceMappingAndFlesh});
    tests.push_back({"FlybyRadiusAndNoDoubling", TestFlybyRadiusAndNoDoubling});
    tests.push_back({"ZonesMoveAtRuntime", TestZonesMoveAtRuntime});
    tests.push_back({"PortalFollowsItsDoor", TestPortalFollowsItsDoor});
    tests.push_back({"PortalPathsAndLoss", TestPortalPathsAndLoss});
    tests.push_back({"PortalVoicesAndFallback", TestPortalVoicesAndFallback});
    tests.push_back({"ConvolverUnitImpulseAndPartitionBoundaries", TestConvolverUnitImpulseAndPartitionBoundaries});
    tests.push_back({"ConvolverAgainstDirectConvolution", TestConvolverAgainstDirectConvolution});
    tests.push_back({"ConvolverWorkerThreadMatchesInline", TestConvolverWorkerThreadMatchesInline});
    tests.push_back({"ConvolutionReverbCrossfadeContinuity", TestConvolutionReverbCrossfadeContinuity});
    tests.push_back({"ConvolutionReverbLevelAndFilters", TestConvolutionReverbLevelAndFilters});
    tests.push_back({"ConvolverCost", TestConvolverCost});
    tests.push_back({"MasterLimiterNeverExceedsCeiling", TestMasterLimiterNeverExceedsCeiling});
    tests.push_back({"LoudnessMeterReadsALevel", TestLoudnessMeterReadsALevel});
    tests.push_back({"MixDbAppliedOnceAndRefDistance", TestMixDbAppliedOnceAndRefDistance});
    tests.push_back({"DistanceModelAndMixGroups", TestDistanceModelAndMixGroups});
    tests.push_back({"MixDuckerEnvelope", TestMixDuckerEnvelope});
    tests.push_back({"GlueCompressorAndIntegratedLoudness", TestGlueCompressorAndIntegratedLoudness});
    tests.push_back({"MixDuckerCachedGainsMatchTheFormula", TestMixDuckerCachedGainsMatchTheFormula});
    tests.push_back({"MasterLimiterMatchesModuloReference", TestMasterLimiterMatchesModuloReference});
    tests.push_back({"PathCheckRunsOncePerInterval", TestPathCheckRunsOncePerInterval});
    tests.push_back({"HistoryIsOptIn", TestHistoryIsOptIn});
    tests.push_back({"ZoneFadeIgnoresTheFloor", TestZoneFadeIgnoresTheFloor});
    tests.push_back({"ZoneAmbienceBeds", TestZoneAmbienceBeds});
    tests.push_back({"ReverbZoneOldKeysAndNewFields", TestReverbZoneOldKeysAndNewFields});
    tests.push_back({"OfflineEngineLimiterAndReverbCalibration", TestOfflineEngineLimiterAndReverbCalibration});
    tests.push_back({"DopplerVelocity", TestDopplerVelocity});
}
