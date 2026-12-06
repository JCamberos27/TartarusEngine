#pragma once
// Finding an action's events in its clips, from how the weapon rig's bones move (the times WeaponDefinition's clip
// timings hold; the unit test "weapons: AK clip events match the data" measures them from the real clips and checks the
// data file).
//
// The method, per event:
//   A bone's motion is tracked in the weapon root's frame (so carrying the whole gun about doesn't count), as one
//   number per sample: its offset from a reference pose, |position change| + LeverArm x |rotation change in radians|
//   (a rotation about the bone's pivot moves a point LeverArm metres out by that much: a magazine rocked out about its
//   front lug moves at its far end even while its pivot hardly does).
//     mag_out  - the magazine bone's first sample past Threshold from where it sits at the clip's start (it leaves the
//                magwell).
//     mag_in   - the magazine bone's last sample past Threshold from where it sits at the clip's end, plus one sample (it
//                is seated, and stays seated).
//     bolt_back- the bolt's furthest sample from its rest (frame 0): the end of the charging stroke.
//     bolt_release / chamber - the first sample after bolt_back that is back within Threshold of rest.
//     pump_back / chamber (a pump gun) - the same two measures on the pump bone: the end of its rearward stroke, and
//                back home (the action closed).
//     round_in - the shell bone's last sample before its biggest one-sample move: a shell pushed into the tube is let
//                go there, and the bone snaps back to where it waits for the next one (out of sight in the stock).
// Every time is a sample time (frame accurate at the sample rate, 60 Hz for these 60 fps clips).
//
// Third person the body clips carry no weapon rig, so the hand that holds the magazine stands in for it, tracked in
// the gun's frame (the body's ik_hand_gun x thirdPerson.attach), speeds over one sample:
//     mag_out  - the hand leaves the grip, slows to a stop at the magazine (its first speed minimum within 25 cm of the
//                magwell): the grab; mag_out is its first sample over 1 cm from where it grabbed (the pull starts).
//     mag_in   - after it has been away (over 40 cm), on the way back and before it is on the grip again: the speed
//                minimum closest to the magwell (the push that seats the new one ends).
// And the hand taking the gun off the back (grab) or leaving it there (release): the clip's gun bone tracked in the
// holster's frame (spine_03 x thirdPerson.holster), its sample nearest where the gun sits holstered.
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <string>
#include <vector>

class WeaponClip;

struct BoneTrack {
    float SampleRate = 60.0f;          // samples per second; sample i is at i / SampleRate
    std::vector<glm::mat4> Transforms; // the bone in the weapon root's frame, per sample
};

struct ClipEventSettings {
    float Threshold = 0.005f; // m of motion measure
    float LeverArm = 0.10f;   // m
};

namespace ClipEvents {
// The motion measure between two transforms (see the top of this file).
float Offset(const glm::mat4& a, const glm::mat4& b, float leverArm);
// Sample index -> seconds.
inline float TimeOf(const BoneTrack& t, int sample) { return t.SampleRate > 0.0f ? float(sample) / t.SampleRate : 0.0f; }

// -1 when the bone never moves past the threshold.
int FirstDepartureFromStart(const BoneTrack& t, const ClipEventSettings& s);
int SettledAtEnd(const BoneTrack& t, const ClipEventSettings& s); // the sample after its last departure from the end pose
int FurthestFromStart(const BoneTrack& t, const ClipEventSettings& s);
int ReturnToStartAfter(const BoneTrack& t, int from, const ClipEventSettings& s);
int LastBeforeJump(const BoneTrack& t, const ClipEventSettings& s); // -1 when it never moves past the threshold

// `bone`'s track through `clip` in `frame`'s frame (the weapon root), sampled at `rate` from 0 to the clip's end.
// False when the clip lacks either node.
bool TrackFromClip(const WeaponClip& clip, const std::string& bone, const std::string& frame, float rate, BoneTrack& out);
// A hand's path (positions in some frame) sampled evenly.
struct HandTrack {
    float SampleRate = 30.0f;
    std::vector<glm::vec3> Points;
};

// See the top of this file. False when the hand never does what the rule looks for.
bool MagazineEventsFromHand(const HandTrack& handInGun, const glm::vec3& magwell, const glm::vec3& grip, float& magOut,
                            float& magIn);
// The sample nearest `point` (-1 for an empty track).
int NearestSample(const HandTrack& track, const glm::vec3& point);
} // namespace ClipEvents
