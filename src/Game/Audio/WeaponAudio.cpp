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

std::vector<int> WeaponAudio::DueCues(const WeaponAction& a, float from, float to) {
    std::vector<int> due;
    for (int i = 0; i < (int)a.Sounds.size(); ++i) {
        const float t = a.Sounds[(size_t)i].Time;
        if ((from < 0.0f ? t >= 0.0f : t > from) && t <= to) due.push_back(i);
    }
    return due;
}

bool WeaponAudio::EventSounds(const WeaponDefinition& def, const WeaponEventRecord& e) {
    if (e.Event == "shot") return true;
    if (e.Action == "fire") return false;
    const WeaponAction* a = def.FindAction(e.Action);
    return !(a && !a->Sounds.empty());
}

void WeaponAudio::CutPending(GunState& s, double now) {
    if (GameAudio* ga = GameAudio::Get())
        for (const Pending& p : s.Pending)
            if (p.At > now) ga->Player().Stop(p.Id, 30.0f);
    s.Pending.clear();
}

void WeaponAudio::Step(WeaponController& c, float stepDt, double stepStart, const glm::vec3& source, float clockPerGame) {
    GameAudio* ga = GameAudio::Get();
    const WeaponDefinition* def = c.Definition();
    std::vector<std::string> started = c.TakeStarted();
    if (!ga || !def) return;
    const double scale = clockPerGame > 0.0f ? (double)clockPerGame : 1.0;
    const double stepEnd = stepStart + std::max(stepDt, 0.0f) * scale;
    const WeaponActionTimeline& tl = c.Timeline();
    const WeaponAction* action = tl.Action();
    const std::string playing = action ? action->Id : std::string();
    const float time = tl.Time();
    auto cued = [&](const std::string& id) {
        const WeaponAction* a = def->FindAction(id);
        return a && !a->Sounds.empty();
    };

    // The playing action's cues: a new action (another, or this one begun again) drops what the last one had still to come.
    GunState& s = m_Guns[&c];
    const bool restarted = std::find(started.begin(), started.end(), playing) != started.end();
    if (playing != s.Action || restarted || time + 1e-4f < s.Through - kCueLookahead) {
        CutPending(s, stepStart);
        s.Action = playing;
        s.Through = -1.0f;
    }
    s.Pending.erase(std::remove_if(s.Pending.begin(), s.Pending.end(), [&](const Pending& p) { return p.At <= stepStart; }),
                    s.Pending.end());
    if (action && !action->Sounds.empty()) {
        const float to = std::min(time + kCueLookahead, action->Duration);
        for (int i : DueCues(*action, s.Through, to)) {
            const WeaponEvent& cue = action->Sounds[(size_t)i];
            const double at = stepEnd + (double)(cue.Time - time) * scale;
            const SoundPlayer::InstanceId id = ga->Play(EventId(def->Id, cue.Name), &source, at);
            if (id != SoundPlayer::kNone) s.Pending.push_back({id, at});
        }
        s.Through = std::max(s.Through, to);
    }

    // The actions begun without cues: the playing one at its own start, any other (begun and already over) now.
    for (const std::string& a : started) {
        if (a == "fire" || cued(a)) continue; // the shot is the fire's sound
        const double at = a == playing ? stepEnd - std::min((double)time, (double)stepDt) * scale : stepStart;
        ga->Play(EventId(def->Id, a), &source, at);
    }
    const std::vector<WeaponEventRecord>& events = c.Events();
    if (events.empty()) return;
    const std::vector<float> ago = Ago(events, playing, time, def->Fire.CycleSeconds(), stepDt);
    for (size_t k = 0; k < events.size(); ++k)
        if (EventSounds(*def, events[k]))
            ga->Play(EventId(def->Id, events[k].Event == "shot" && !s.Shot.empty() ? s.Shot : events[k].Event), &source,
                     stepEnd - ago[k] * scale);
}

void WeaponAudio::StepIdle(WeaponController& c, double now, const glm::vec3& source) {
    GameAudio* ga = GameAudio::Get();
    const WeaponDefinition* def = c.Definition();
    std::vector<std::string> started = c.TakeStarted();
    if (!ga || !def) return;
    // Put away: whatever it had still to come is cut; an action begun is heard by its own sound, or its first cue.
    auto it = m_Guns.find(&c);
    if (it != m_Guns.end()) {
        CutPending(it->second, now);
        it->second.Action.clear();
        it->second.Through = -1.0f;
    }
    for (const std::string& a : started) {
        if (a == "fire") continue;
        const WeaponAction* act = def->FindAction(a);
        if (act && !act->Sounds.empty()) ga->Play(EventId(def->Id, act->Sounds.front().Name), &source, now);
        else ga->Play(EventId(def->Id, a), &source, now);
    }
}
