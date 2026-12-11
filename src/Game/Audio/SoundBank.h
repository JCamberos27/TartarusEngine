#pragma once
#include "AudioEngine.h"

#include "Core/StringId.h"

#include <cstdint>
#include <deque>
#include <map>
#include <random>
#include <string>
#include <unordered_map>
#include <vector>

// The game's sound events, loaded from project/audio/sounds/*.sound.json. An event is what game code asks for ("aks74u.shot",
// "foley.step.concrete"); it plays 1..n layers at once (close / far / mechanical / echo), each picking one take from its pool.
// A take is a file, or a region of one (one hit out of a multi-hit recording), played as recorded: everything else (level,
// pitch and volume variation, timing, distance, reverb) is data here, applied at runtime. Pure data + selection: no device.
//
// File shape:
//   { "version": 1, "events": { "<id>": { "bus": "weapons", "layers": [ { "takes": [ "assets/Sound/a.wav",
//       { "file": "assets/Sound/b.wav", "start": 0.12, "end": 0.48, "gainDb": -2 } ] } ] } } }
// An id may carry a variant after '#' ("aks74u.shot#B"): variants are alternatives for the Sound Test panel's A/B/C rating, and
// Find("aks74u.shot") answers the selected one (SelectVariant), else the first in name order.

struct SoundTake {
    std::string File;          // project-relative
    float Start = 0.0f;        // seconds into the file (0 = its start)
    float End = 0.0f;          // seconds (0 = its end)
    float GainDb = 0.0f;
    // The sync point: seconds from the take's start to the moment that lands on the time it is played at (a magazine's
    // latch, a bolt's clack); what comes before it plays ahead of that time. 0: the take starts there.
    float Sync = 0.0f;
    static constexpr float kMaxSync = 0.5f; // what a cue is scheduled ahead by (WeaponAudio): a sync point is no later
    // The span of File that is decoded for it (SoundBank::AssignSpans): set when every take of the file is a region, so only the
    // used pieces of a long take are held in memory. 0..0 = the whole file.
    float SpanStart = 0.0f, SpanEnd = 0.0f;
    bool Spanned() const { return SpanEnd > SpanStart; }
    // What the engine plays: the resolved file, with the span's tag when there is one.
    std::string PlayPath(const std::string& resolvedFile) const;
    // The region within what PlayPath decodes.
    float PlayStart() const { return Spanned() ? Start - SpanStart : Start; }
    float PlayEnd() const { return Spanned() ? End - SpanStart : End; }
};

enum class SoundRange { All, Near, Far };

struct SoundLayer {
    std::string Name;
    SoundRange Range = SoundRange::All; // Near / Far: crossfaded by distance (SoundEvent::CrossfadeStart/End)
    bool Echo = false;                  // the takes the environment's reflections replay (not played directly)
    float GainDb = 0.0f;
    float DelayMs = 0.0f;               // offset from the event's start (a mechanical layer after the report)
    float FadeInMs = 0.0f, FadeOutMs = 0.0f;
    int NoRepeat = 1;                   // the last N picks are not picked again (clamped below the pool size)
    std::vector<SoundTake> Takes;
};

struct SoundEvent {
    std::string Id;                     // with its variant ("x#B")
    std::string Base;                   // without ("x")
    std::string Variant;                // "B", or "" when the id has none
    std::string Notes;
    AudioEngine::Bus Bus = AudioEngine::Bus::Weapons;
    float GainDb = 0.0f;
    float PitchSemitones = 0.0f;        // random +/- per play (shared by the layers, so they stay one sound)
    float VolumeDb = 0.0f;              // random +/- per play
    int MaxInstances = 0;               // 0 = no cap; at the cap the oldest instance is stolen (faded over StealFadeMs)
    float StealFadeMs = 30.0f;
    int Priority = 50;                  // the voice cap steals the lowest first
    bool Loop = false;
    bool Stream = false;                // read from disk as it plays (long beds) instead of preloaded
    bool Spatial = true;
    float MinDistance = 1.0f, MaxDistance = 80.0f;
    AudioEngine::Rolloff Rolloff = AudioEngine::Rolloff::Exponential;
    float RolloffFactor = 1.0f;
    float AirAbsorption = 1.0f;         // scales the distance low-pass (0 = none)
    bool Occlusion = true;              // walls between the listener and the source muffle it
    bool Outdoor = false;               // an outside bed: muffled while the listener is in a room (SoundPlayer::IndoorTarget)
    float ReverbSend = 0.0f;            // linear send into the listener's space
    float CrossfadeStart = 0.0f, CrossfadeEnd = 0.0f; // metres: Near layers fade into Far ones over this range
    bool Reflections = false;           // the Echo layer replays off the surfaces around the listener
    float ReflectionGainDb = -6.0f;
    int MaxReflections = 4;             // per play
    int MaxEchoInstances = 8;           // echo voices of this event alive at once (full-auto keeps this many, steals the oldest)
    std::vector<SoundLayer> Layers;
};

// Equal-power near / far weights for a distance (both 1 when the event has no crossfade range).
struct NearFar { float Near = 1.0f, Far = 1.0f; };
NearFar NearFarWeights(const SoundEvent& e, float distance);

class SoundBank {
public:
    // Parses one .sound.json text into `out` (adds / replaces its events). False (and `error`) on a malformed file; events
    // before the error are kept out.
    static bool ParseInto(const std::string& json, const std::string& sourceName, std::map<std::string, SoundEvent>& out,
                          std::string& error);

    // Loads every project/audio/sounds/*.sound.json (replacing what was loaded). Returns the number of events.
    int LoadDirectory(const std::string& dir, std::vector<std::string>* errors = nullptr);
    void Clear() { m_Events.clear(); m_History.clear(); }
    void Add(const SoundEvent& e) { m_Events[e.Id] = e; }

    const SoundEvent* Find(const std::string& id) const;          // a base id answers its selected variant
    const SoundEvent* FindExact(const std::string& id) const;
    const std::map<std::string, SoundEvent>& Events() const { return m_Events; }
    std::vector<std::string> Variants(const std::string& base) const; // "", "A", "B"... in name order
    void SelectVariant(const std::string& base, const std::string& variant) { m_Selected[base] = variant; }
    const std::map<std::string, std::string>& SelectedVariants() const { return m_Selected; }

    // A take from a layer: uniform over the pool minus the last NoRepeat picks (a shuffle without immediate repeats).
    int PickTake(const SoundEvent& e, int layer);
    float RandomUniform(float lo, float hi); // the bank's own generator (seeded: tests are deterministic)
    void Seed(std::uint32_t seed) { m_Rng.seed(seed); }

    // Every take file (of streamed events, or of preloaded ones); a spanned file once per span, with its tag
    // (AudioEngine::SpanPath on the project-relative file).
    std::vector<std::string> AllFiles(bool streamed) const;
    // Gives each take of a file used only in regions (by preloaded events) its span: the regions merged where they lie within
    // kSpanMergeGap of each other, padded by kSpanPad. LoadDirectory calls it; Add() does not (tests call it themselves).
    void AssignSpans();
    static constexpr float kSpanPad = 0.02f, kSpanMergeGap = 0.25f;

private:
    std::map<std::string, SoundEvent> m_Events;
    std::map<std::string, std::string> m_Selected;
    std::unordered_map<std::uint64_t, std::deque<int>> m_History; // (id hash, layer) -> last picks: no key string per play
    std::mt19937 m_Rng{0x5EED1234u};
};
