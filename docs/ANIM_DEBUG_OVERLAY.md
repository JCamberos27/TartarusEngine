# Animation debug overlay

An overlay on the Game view, in editor Play, for seeing why the player's body animates wrong: its feet and step rhythm,
the clip motion matching plays, and its bounce, over the last few seconds, plus a third-person camera to watch the world
body from outside. Code: `src/Game/AnimDebug/`.

## Keys

| Key | What |
|---|---|
| F10 | Overlay on / off (kept in the editor settings, `animOverlay`) |
| Shift+F10 | Camera: first person, third person chase, third person feet (`animCamera`) |
| Ctrl+F10 | Save the moment: the last 10 s, with the input, to a file a session can replay (see Saved moments). With the overlay on it keeps the poses too: ~20 MB at 60 fps, ~47 MB at 144 fps |

Paused (the toolbar's Pause), with the overlay on - the rewind:

| Key | What |
|---|---|
| Left / Right | One frame back / forward (held, they repeat after 0.35 s, 30 a second) |
| Shift+Left / Shift+Right | Ten frames |
| Home / End | The oldest / the newest frame |
| Drag on the timelines | The cursor follows the mouse |
| Right drag over the view | Third person: the camera orbits the body (round it, and up and down) |

The keys act while the mouse is over the Game view or the game has the input, so an editor panel keeps its arrows. All
are in the Shortcuts Manager (`anim.overlay`, `anim.camera`, `anim.save`, `anim.back`, `anim.forward`, `anim.back10`,
`anim.forward10`, `anim.oldest`, `anim.newest`). The whole F-row: [docs/README.md](README.md).

## What it shows

In third person, along the bottom: the last 5 s (seconds ticked), newest on the right. In first person the band is compact
and at the top (the clip, the feet, the pelvis and the eye), so the hands and the gun stay in sight.

* **CLIP**: one colour per mocap take; a white tick at each motion matching jump, with its search's cause (S start,
  t timer, V velocity, F facing, f filter, E take end, N no-search tail, X excluded, R refused, I idle refit, ! forced).
  A flicker between two takes reads as two colours alternating.
* **L FOOT / R FOOT** (cyan / orange): a bar while the foot is down, the feet read off the drawn bones - the foot slide
  meter's contact rule (the ankle or the ball within 1.5 cm of its own lowest height), or within 6 cm and moving under
  0.3 m/s (a jog's forefoot plant). Solid while the foot lock holds it, faint while not. Red under it where the planted
  foot has slid more than 2 cm since it settled (the lesser of the ankle's and the ball's travel: a pivot on the heel or
  ball is not a slide). A red tick over a bar: a re-plant - the foot came down again without swinging since its last plant.
  A red block across both rows: a walk flight - neither foot down while the clip walks (a walk always has one down).
* **PELVIS**, **EYE** (white: the body's eye over the feet; yellow: the clip's head), **CHEST** (white pitch, yellow roll):
  each graph scaled to its own range over the window, the range printed under its name.
* **GRIP** (armed): each hand off the arms rig's (L cyan, R orange) and each world twin's hand off the world gun's grip
  (faded).
* Red ticks along the band's foot: frames the first-person jank meter (`FirstPersonJankMeter`) flagged.

On the right: the take playing, its frame, style and gait; jumps a second (red over 2.3, the mmplayer limit); a flicker
(two takes swapped back and forth within 1 s, at least twice) with both names; the step rhythm and its bars; walk flights
and re-plants (red, with counts); the worst planted slide in the window, the foot slide meter's worst finished plant (the
--npc-test scenarios' number), stance width, which feet the lock holds, and foot IK.

**Down.** A foot is down when its sole is: the heel (3 cm behind the ankle) or the toe tip (5 cm past the ball) within
2 cm of the ground under it (the capsule's feet plus foot IK's ground offset), the two points carried rigidly on the
ankle-ball line from the foot's flat pose (its ankle and ball at their lowest). A heel strike (toes up) and a push-off (on
the toe tip) are down; the ankle and the ball alone read both as up. Also down: low (6 cm) and nearly still (0.3 m/s, a
jog's forefoot plant). Never down while moving faster than 0.8 m/s (a swing passing low). It counts once down for 0.05 s
(3 frames at 60 fps, 8 at 144), and a walk flight once both are up for 0.05 s: every threshold is in seconds, so the
readings are the same at any frame rate.

**Steps.** A step is a foot coming down after it swung (moved over the ground faster than 1.5 m/s since its last plant):
heel strike to the other foot's heel strike. A walk's double support (both feet down) doesn't shorten it, and a foot put
back down without a swing is a re-plant, not a step. A plant counts from 0.05 s (a shuffle's taps are down 0.07-0.08 s), and a lift under 0.06 s doesn't end one.
The rhythm is the time from a left step to the next right one and back, the median of each over the last 6 (the first
step off a stand doesn't count against it). UNEVEN (not counting a start's steps, within 0.5 s of a stand) flags a limp (the two over 1.25x apart), short steps (a step's travel
under 0.45 m moving at 0.9 m/s or more - a walk's or a jog's step is ~0.65-0.8 m) and double steps (the same foot twice in
a row): a shuffle of half-length steps is even left to right but short and doubled. The bars are the last 10 steps' gaps
from the step before (whichever foot), coloured by the foot that came down, outlined red when short, a red dot over a
double step.

## Third person

The cameras look at the world copy of the body (the world twins and the world gun) as every other view does
(`ViewPipelineInputs::thirdPersonView`). Chase sits 2.8 m behind the body's heading and 1.7 m up; feet sits low at the
front right. Both ease after the body. Neither comes within 0.9 m of the capsule's axis: a wall between the body and the
camera pulls it in, and where that would come closer it rises over the body, looking down.

## Rewind

Paused, a yellow cursor runs down the band with how far back it is (`-1.17 s`); the window follows it (it stays in the
window's middle half), the readings on the right are the cursor's frame and the window round it, and the body stands as it
was drawn then - the pieces, their world twins, the arms and both guns (`AnimDebug::PoseRing`), so the third-person camera
(which jumps to that frame's feet) shows that frame's pose from any side. Resume or Step and the live pose is put back
first: the game carries on from where it was paused. A frame recorded while the overlay was off has no pose (the keys row
says so) and the body stays as it is.

The pose ring keeps each posed model's local pose and each entity's transform for every recorded frame. A body is ~23
models of ~355 nodes, but only ~80 of a model's nodes move off its bind pose and models on one skeleton share values, so
each pose is stored as the nodes that differ from a reference (the earlier model sharing the most by node name, or its own
bind pose): ~450-770 nodes a frame of ~7000, 45-70 MB for 1440 frames.

## Recording and cost

`AnimDebug::Recorder` keeps the last 1440 frames (10 s at 144 fps) of plain data, allocated once; a frame is a copy of
the numbers `BodyDebug::Info()` already holds plus the matcher's frame and search, and the player's input (below). With the overlay off nothing is recorded
or drawn and the game view keeps the player's camera, except that `animAlwaysRecord` (on by default) keeps recording so
the last 10 s are there when the overlay comes on. The capture costs under 10 us a frame (the testbed course: mean 6.5-10 us,
worst 39 us); the overlay's drawing ~0.2-0.3 ms while it is on; the ring is 334 KB (232-byte frames with the input), plus the foot lock's copies (352 bytes a frame, 507 KB). The body's poses (the rewind) are
recorded only while the overlay is on: ~50-60 us a frame more (reading ~23 poses), 45-70 MB.

`--npc-test mmplayer` records (`rec`) unless told otherwise, and prints each moving leg's gait readings (`[MmGait]`: steps,
re-plants, walk flights with their times, the rhythm, short and double steps, jumps); `M walk long` and `M walk long armed`
are checked on them.

For harness runs: `TARTARUS_ANIM_OVERLAY=on|rec|off` and `TARTARUS_ANIM_CAM=fp|chase|feet` override the settings for the
run, and with `TARTARUS_ANIM_OVERLAY` set the capture's and the draw's cost print every 1200 frames (`[AnimDebug]`, with
the pose ring's size, nodes a frame and push time).

## Saved moments

Ctrl+F10 in Play writes the recording's last 10 s to `%LOCALAPPDATA%\TartarusEngine\AnimMoments\moment_YYYYMMDD_HHMMSS.tanim`
(the key row shows the name; the log prints the path). It works whenever something was recorded - the overlay on, or
Always Record. Each frame carries, besides the readings, the player's input as `Player::Update` read it (`Player::LastInput`:
the move axes, Sprint / Crouch / Walk / Jump, the sprint under way, the sights) and the look it ended with before the
weapon's kick, the capsule's velocity and the gun's slot. Saved with the overlay on, the moment also holds the body as
drawn on every frame (the rewind's pose ring, `PoseRing::Save`: each entity by its place in the body's list, its transform,
its pose's stored nodes) - ~21 MB for 10 s at 60 fps, ~50 MB at 144 fps; with only Always Record, ~0.2 MB and no poses.
The save is written on the spot: one hitch (71 ms for 21 MB; the log line gives each save's size and time). The
file (`AnimDebug::Moment`, `AnimMoment.h`) is the frames as they are in memory (zeroed first: no leftovers) behind a header
(the scene, when, the build's git describe, the motion database's counts); a build whose `Frame` differs refuses it
(version and frame size are checked) instead of misreading it.

A session replays one with

    python tools/anim_replay.py b/Release/TartarusEngine.exe <moment.tanim>

which runs `--npc-test animreplay` (`TARTARUS_ANIM_REPLAY=<file>`) once per camera (chase and feet), hidden and muted,
in the moment's own scene. The capsule always goes the recorded way (the input, frame by frame); the body, by
`TARTARUS_ANIM_REPLAY_MODE`:

| Mode | The body | Use it for |
|---|---|---|
| `playback` (the default when the moment has poses) | the recorded pose on every frame, the cameras on the recording's feet, heading and eye: what was seen, bit for bit (the foot bones are checked against the recording's: 0.000 mm) | looking at what went wrong from any camera |
| `resim` (the default without poses) | simulated again from the input, started as the recording left it | trying a change on the same input - with the caveat below |
| `fresh` | simulated again from a fresh body | a build's own start |

Playback prints the recording's readings:

    [AnimReplay] mode PLAYBACK (the recorded poses: what was seen)
    [AnimReplay] PLAYBACK: the body showed the recorded poses on 600 of 600 frames ...; foot bones off the recording: worst 0.000 mm over 1200
    [AnimReplay] recorded  steps 17 (L 9 R 8), re-plants 4, walk flights 6 ..., worst slide 1.8 cm (L), jumps 1.80/s, flicker ...

and a resim leads with how far its body strayed, so a drifted take isn't read as the recording's:

    [AnimReplay] RESIM: the body was simulated again (...) - its takes can part from what was seen; read 'apart' ...
    [AnimReplay] recorded  steps 17 ...
    [AnimReplay] replayed  steps 17 ...
    [AnimReplay] apart (from 0.0 s, 600 frames): capsule feet ... 0.0 cm; foot bones mean 7.9 cm, worst 24.3 cm; same take 58%; ...

The script makes one video in the comparison format (`anim_replay/<moment>/<moment>_replay.mp4`: the chase camera over the feet
camera, labelled with the mode, a clock, real speed then 0.25x, 60 fps), with `replay.csv` next to each camera's frames: frame by frame,
both capsules, both takes, both feet's plants (a run of its own writes it to `NPC_TEST_TRACE` or `NPC_TEST_RECORD`). To compare two builds, replay the same moment with each.

How the replay runs: the player stands 1 s at the moment's first place, then starts there at the recorded speed, the body
restarted and seeded as the recording's first frame left it - its motion matching on the recorded clip frame
(`FirstPersonBodyMotion::SeedForReplay`) and its foot lock's whole state (`FirstPersonBody::SeedFootLockForReplay`; every
recorded frame keeps a copy, ~0.4 KB) - and every frame after takes the next recorded frame's input at that frame's own
step (the host's step follows the recording, so a 144 fps moment replays at 144 fps steps). Both seeds are harness only
(`fresh` skips them; the comparison then from 1 s in). Playback seeds too, then puts each recorded pose on the body after
the frame's capture (`Session::Playback`, by place in the body's list; another outfit or gun - a list that doesn't fit, or
a model with another node count - fails the frame and the run says which). The overlay's own recording in a replay (its
readings, the rewind's pose ring) is the body as simulated underneath - it is captured before the played pose goes on - so
pausing a playback replay and scrubbing shows the resim body, not the played one.

What a resim brings back: the capsule's path exactly (the testbed's walk and jog: 0.0 cm apart over the 10 s), and the body in step
until the matcher's first search that goes another way (the testbed moment: 1.2 s, foot bones within 8 cm until then).
The matcher's own running state - the trajectory's facing springs, the time warp, the reselect history, the blend - is not
seeded, so a search can pick another take than the recording did and the pose drifts from there (that moment: the same
take 58% of the time, foot bones mean 7.9 cm, worst 24 cm, back within 6 cm between the stretches). The readings
(steps, rhythm, slide) still compare. Not replayed: the trigger and the weapon's actions (reloads, inspects). Of the
player itself only the capsule's place and velocity are put back: a moment that starts in the air, or halfway into or out
of a crouch (the lead-in holds the crouch key, so a settled crouch is fine), parts from its first frame for that reason,
not the body's.

The moment also records the motion database it indexes (its frame and take counts). Replayed on a rebaked database
(other counts) the clip frame isn't seeded and takes aren't compared by index; the replay says so
(`[AnimReplay] WARNING: the motion database differs ...`, same take `n/a`). `TARTARUS_ANIM_SAVE_AT=<s>` saves a
moment once the recording reaches that time, for making one from any harness run.
