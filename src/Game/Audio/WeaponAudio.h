#pragma once
#include "SoundPlayer.h"

#include <glm/glm.hpp>

#include <string>
#include <unordered_map>
#include <vector>

class WeaponController;
struct WeaponAction;
struct WeaponDefinition;
struct WeaponEventRecord;

// A gun's sounds, from what its controller did (WeaponController::Events, TakeStarted): each event and each action begun plays
// "weapon.<gun id>.<name>" when the sound data has it - the shot ("shot"), the trigger on an empty chamber ("dry_fire"), the
// selector ("mode"), the gameplay events of an action without cues, and such an action itself as it starts.
//
// An action with sound cues (WeaponAction::Sounds: the magazine's release, its latch, the bolt's clack, each at the instant
// the first-person animation shows it) is heard through those alone. A cue is scheduled up to SoundTake::kMaxSync ahead of
// its time, so its recording's lead-in plays before the sync point that lands on it; if the action is cut short (a sprint,
// a switch), its cues still to come are stopped.
//
// Timing: an event lands at its own instant inside the frame's step, not at the frame's end: shots at 700 rpm reach the speaker
// 85.7 ms apart however the frames fall (GameAudio's clock, a fixed lookahead ahead of the device).
class WeaponAudio {
public:
    // After the gun's step this frame (`stepDt` of game time), with `stepStart` the audio clock's time the step began at
    // (GameAudio::Now()) and `clockPerGame` the audio clock's seconds per game second (the time scale's inverse: 1 at speed).
    void Step(WeaponController& c, float stepDt, double stepStart, const glm::vec3& source, float clockPerGame = 1.0f);
    // A gun that did not step this frame (put away, another in hand): only its begun actions (a holster, a draw just started).
    void StepIdle(WeaponController& c, double now, const glm::vec3& source);

    // (Pure: tests.) The sound id for a controller event or action name ("mode_auto" / "mode_semi" are "mode").
    // The shot's sound for gun `c` from now on: the event after "weapon.<id>." ("shot.suppressed"), empty for its own.
    void SetShotSound(const WeaponController& c, const std::string& event) { m_Guns[&c].Shot = event; }
    static std::string EventId(const std::string& gunId, const std::string& name);
    // How long before the step's end each of `events` happened (seconds, 0..stepDt), from the playing action's time and, for
    // shots, the cadence: several shots in one step lie a cycle apart, the last at the fire action's time.
    static std::vector<float> Ago(const std::vector<WeaponEventRecord>& events, const std::string& playingAction, float playingTime,
                                  float cycleSeconds, float stepDt);
    // The cues of `a` that come due this step: those whose time is in (from, to] (from < 0: [0, to]), with `to` the action's
    // time at the step's end plus the lookahead.
    static std::vector<int> DueCues(const WeaponAction& a, float from, float to);
    // Whether a controller event plays a sound of its own: the shot does; the fire's other events (its bolt in the
    // animation) do not, the shot's recording has the gun's mechanics; nor do the events of an action with cues.
    static bool EventSounds(const WeaponDefinition& def, const WeaponEventRecord& e);
    static constexpr float kCueLookahead = 0.5f; // = SoundTake::kMaxSync

private:
    struct Pending {
        SoundPlayer::InstanceId Id = SoundPlayer::kNone;
        double At = 0.0; // the audio clock's time its sync point lands at
    };
    struct GunState {
        std::string Action;   // the action whose cues are scheduled
        float Through = -1.0f; // its cues are scheduled through this action time (-1: none yet)
        std::vector<Pending> Pending;
        std::string Shot; // SetShotSound's event, empty for the gun's own
    };
    void CutPending(GunState& s, double now);
    std::unordered_map<const WeaponController*, GunState> m_Guns;
};
