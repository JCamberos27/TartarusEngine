#pragma once
#include <glm/glm.hpp>

#include <string>
#include <vector>

class WeaponController;
struct WeaponEventRecord;

// A gun's sounds, from what its controller did (WeaponController::Events, TakeStarted): each event and each action begun plays
// "weapon.<gun id>.<name>" when the sound data has it - the shot ("shot"), the mechanics on the animation's own timeline
// ("bolt_back", "mag_out", "round_in", ...), the trigger on an empty chamber ("dry_fire"), the selector ("mode"), and the actions
// themselves as they start ("draw", "holster", "inspect", "reload_start", ...). A name the data lacks is silent.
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
    static std::string EventId(const std::string& gunId, const std::string& name);
    // How long before the step's end each of `events` happened (seconds, 0..stepDt), from the playing action's time and, for
    // shots, the cadence: several shots in one step lie a cycle apart, the last at the fire action's time.
    static std::vector<float> Ago(const std::vector<WeaponEventRecord>& events, const std::string& playingAction, float playingTime,
                                  float cycleSeconds, float stepDt);
};
