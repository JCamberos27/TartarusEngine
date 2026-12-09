#include "WeaponAudio.h"

#include "GameAudio.h"
#include "Weapons/WeaponActionTimeline.h"

#include <algorithm>

std::string WeaponAudio::EventId(const std::string& gunId, const std::string& name) {
    const std::string n = name == "mode_auto" || name == "mode_semi" ? std::string("mode") : name;
    return "weapon." + gunId + "." + n;
}

std::vector<float> WeaponAudio::Ago(const std::vector<WeaponEventRecord>& events, const std::string& playingAction, float playingTime,
                                    float cycleSeconds, float stepDt) {
    std::vector<float> ago(events.size(), 0.0f);
    int shotsAfter = 0; // shots later in the step than this one
    float lastShotAgo = 0.0f;
    bool lastShotSeen = false;
    for (size_t k = events.size(); k-- > 0;) {
        const WeaponEventRecord& e = events[k];
        float a = 0.0f;
        if (e.Event == "shot") {
            if (!lastShotSeen) {
                lastShotSeen = true;
                lastShotAgo = e.Action == playingAction ? std::max(0.0f, playingTime - e.Time) : 0.0f;
                a = lastShotAgo;
            } else {
                a = lastShotAgo + cycleSeconds * (float)shotsAfter;
            }
            ++shotsAfter;
        } else if (!e.Action.empty() && e.Action == playingAction && e.Time <= playingTime) {
            a = playingTime - e.Time;
        }
        ago[k] = std::clamp(a, 0.0f, std::max(stepDt, 0.0f));
    }
    return ago;
}

void WeaponAudio::Step(WeaponController& c, float stepDt, double stepStart, const glm::vec3& source, float clockPerGame) {
    GameAudio* ga = GameAudio::Get();
    const WeaponDefinition* def = c.Definition();
    std::vector<std::string> started = c.TakeStarted();
    if (!ga || !def) return;
    const double scale = clockPerGame > 0.0f ? (double)clockPerGame : 1.0;
    const double stepEnd = stepStart + std::max(stepDt, 0.0f) * scale;
    const WeaponActionTimeline& tl = c.Timeline();
    const std::string playing = tl.Action() ? tl.Action()->Id : std::string();
    // The actions begun: the playing one at its own start, any other (begun and already over, or begun before the step) now.
    for (const std::string& a : started) {
        if (a == "fire") continue; // the shot is the fire's sound
        const double at = a == playing ? stepEnd - std::min((double)tl.Time(), (double)stepDt) * scale : stepStart;
        ga->Play(EventId(def->Id, a), &source, at);
    }
    const std::vector<WeaponEventRecord>& events = c.Events();
    if (events.empty()) return;
    const std::vector<float> ago = Ago(events, playing, tl.Time(), def->Fire.CycleSeconds(), stepDt);
    for (size_t k = 0; k < events.size(); ++k) ga->Play(EventId(def->Id, events[k].Event), &source, stepEnd - ago[k] * scale);
}

void WeaponAudio::StepIdle(WeaponController& c, double now, const glm::vec3& source) {
    GameAudio* ga = GameAudio::Get();
    const WeaponDefinition* def = c.Definition();
    std::vector<std::string> started = c.TakeStarted();
    if (!ga || !def) return;
    for (const std::string& a : started)
        if (a != "fire") ga->Play(EventId(def->Id, a), &source, now);
}
