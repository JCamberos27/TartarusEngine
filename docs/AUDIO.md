# Audio

The game's sound: a mixing engine (`src/Audio/`, miniaudio 0.11.25 underneath) and a small game layer on top of it
(`src/Game/Audio/`). Sounds are data: `project/audio/` says what plays, how loud, where and in which space; the recordings
themselves are copied from the packs, as recorded, into `project/assets/Sound/<Pack>/` (on the Drive, not in git).

## Engine (`src/Audio/`)

- **Mix**: float, at the output device's own rate (48 or 44.1 kHz), so nothing is resampled on the way out. Buses `Weapons`, `Footsteps`, `Ambience` → master peak limiter (true-peak ceiling) → device.
  Each bus has a meter (peak, K-weighted momentary and short-term loudness).
- **Ducking**: a bus's level pulls another down on the audio thread (`AudioEngine::SetDucking`): the depth scales with how
  far the source bus is above a threshold, with an attack / release envelope and a per-block gain ramp (no zipper).
- **Voices**: preloaded or streamed; a region of a file plays as its own sound (`VoiceFx::RegionStart/End`); a start can be
  scheduled to the sample (`VoiceFx::StartFrame`, the engine's frame clock); fades on start, stop and steal (no clicks).
- **Spans**: a preload path `<file>#span=<start>-<end>` decodes only those seconds of the file (`AudioEngine::SpanPath`).
  The footsteps are cut out of 30 s walk and run takes; only the steps played are held in memory, not the takes.
- **Files** are decoded at their own rate and converted to the mix rate with a Kaiser-windowed sinc resampler
  (`Resampler`): flat to 0.1 dB in the band, folded content more than 80 dB down. Streamed beds (long ambience loops) go
  through miniaudio's own resampler as they play.
- **Reverb**: partitioned FFT convolution (`ConvolutionReverb`) with a crossfade on a change of space. An IR path ending in
  `#ms` is a mid-side pair (OpenAIR's MS recordings), decoded to left / right; a mono IR plays on both sides.
- `TARTARUS_AUDIO_OFF=1`: no device (tests, CI). `TARTARUS_MUTE=1`: everything plays, silently.
  `TARTARUS_AUDIO_CAPTURE=<wav>`: records the master output.

## Game layer (`src/Game/Audio/`)

- **`SoundBank`**: the events in `project/audio/sounds/*.sound.json`. An event plays one or more layers at once; each layer
  picks one take (a file, or a `start`/`end` region of one) without repeating its last `noRepeat` picks.
  An id may carry a variant (`weapon.aks74u.shot#A`, `#B`...): the Sound Test panel switches and rates them, and
  `mix.json`'s `variants` says which one the game plays (the first, A, when it says nothing). A file that every take uses
  as a region gets spans (`AssignSpans`): the regions merged and padded, so the preload decodes just them.
- **`SoundPlayer`**: plays events as voices. A shared random pitch / level per play (so the layers stay one sound),
  `near` / `far` layers crossfaded at equal power over the event's `crossfade` range (metres), per-event instance caps
  and a global voice cap (48; the lowest priority, then the oldest, is stolen with a fade), the distance low-pass
  (air absorption), wall occlusion (a few rays a frame, smoothed) and the environment's echoes.
- **`AudioSpace`**: where the listener is, acoustically. `project/audio/reverb.json` names the presets (an IR and its wet
  level), each scene's outdoor preset, and the room rules: a scene's GI Volumes are its rooms, and the first rule whose
  `match` the room's name contains picks its preset. A ring of 12 probe rays (2 a frame) finds the surfaces around the
  listener; an event with `"reflections": true` replays its `echo` layer off them, delayed by the extra path at 343 m/s.
- **`GameAudio`**: one per session. Loads and hot-reloads `project/audio/` (edits are heard without a restart), decodes on a
  worker thread, follows the listener, and maps game time to engine frames (`FrameFor`), 12 ms ahead of the device, so
  events stated in game time land evenly at the speaker (700 rpm is 85.7 ms apart, to the sample). In Play it runs the
  outdoor bed (`mix.json` `ambience`: day or night by the scene's time of day, or a scene's own) and muffles every
  `"outdoor": true` event while the listener is in a room (-13 dB, a low-pass down to 650 Hz, eased over 0.35 s). When Play
  stops it logs one line: the sounds the session played, by event.
- **`PlayerAudio`**: the player's body. A foot planting in the body's animation plays `foot.<surface>.<walk|run>` at the
  foot: the surface from a ray down (the hit's tag, name, materials and model, by keyword: `FootSurfaceFromName`), the gait
  from the speed (run from 2.6 m/s), the level from the speed, -9 dB crouched. Under the steps, well below them
  (`ClothGainDb`: a walk ~20 dB down): the clothes on every other step (`foley.cloth.step`), and on a run with a gun out
  its rattle on the steps between (`foley.gear.run`). A jump (`foley.jump` and a scuff), a
  landing over 2.5 m/s (`foot.<surface>.land` and `foley.land`, louder the harder), a skid on a sharp stop from a run
  (`foot.<surface>.scuff`), crouching and standing, the gun up into the aim and down.
- **`WeaponAudio`**: each gun's sounds. The shot, the selector (`mode`) and the trigger on an empty chamber (`dry_fire`)
  play `weapon.<gun id>.<name>` at their own instant inside the frame (shots in one frame lie a cycle apart). Everything
  else plays on **cues**: an action's `"sounds"` in its weapon file (`"mag_out": 0.93, "mag_in": 1.545`, action
  seconds), each at the instant the first-person animation shows that contact: the magazine leaving and latching, the bolt
  at its stops, the pump at each end of its stroke, the crane swinging out and shut, a round seating, a hand closing on
  the gun. The times were measured off the clips' own part and hand curves (the magazine's, bolt's, pump's, crane's
  tracks; the left hand's stops on the gun). A cue is scheduled 0.5 s ahead, so its recording's lead-in plays before the
  **sync point** (a take's `"sync"`: the click) that lands on the cue; an action cut short (a sprint, a switch) stops
  the cues it had still to come. An action with cues is heard only through them. The project-data test fails on a cue
  with no sound and on a sound named after nothing the gun does.

### Event fields (`*.sound.json`)

`bus` (weapons / footsteps / ambience), `gainDb`, `pitchSemitones` and `volumeDb` (random ±), `maxInstances`,
`stealFadeMs`, `priority`, `loop`, `stream`, `spatial`, `minDistance`, `maxDistance`, `rolloff` (exponential / inverse /
linear), `rolloffFactor`, `airAbsorption`, `occlusion`, `reverbSend`, `crossfade: [start, end]`, `reflections`,
`reflectionGainDb`, `maxReflections`, `maxEchoInstances`, `notes`, `layers`.
Layer: `name`, `range` (all / near / far), `echo`, `gainDb`, `delayMs`, `fadeInMs`, `fadeOutMs`, `noRepeat`, `takes`.
Take: a path, or `{ "file", "start", "end", "gainDb", "sync" }` (seconds; `sync`, up to 0.5, from the take's start to the
moment that lands on the time it is played at).

### The sounds (`project/audio/sounds/`)

| File | What |
|---|---|
| `foot.sound.json` | Ocular Stride: boots on concrete, wood, metal, carpet; generic footwear on grass, gravel, sand, snow. 12 walk and 12 run steps per surface cut from the sequences, 5 stomps (landings) and 5 short slides (scuffs). The forest floor (`foot.dirt.*`) layers two real surfaces: A sand + grass (the default), B grass + a little gravel, C sand + snow, D gravel. |
| `foley.sound.json` | Clothes with each step (Lord of War fabric holster), the rifle's rattle on a run (M4 short rattles), jump, landing, crouch, stand, aim in and out (Tactical Shooter Pack General). |
| `ambience.sound.json` | Ocular The Provence field loops, night and day (streamed, outdoor). |
| `weapon.aks74u.sound.json` | Shot A: Tactical AK105 close, Lord of War M4 distant far and echoes; B: M4 close. Cut from the AK105 reloads and magazine check: the magazine out, its hook and latch, the bolt at the rear and home; AK105 draw and holster; M4 selector, dry fire, grabs. |
| `weapon.makarov.sound.json` | Shot A: Glock 17 (9 mm); B: 1911 (.45). 1911 magazine out and in, slide eased back; Glock and 1911 slide forward; holster draw and put-away; Glock dry fire. |
| `weapon.remington870.sound.json` | Shot A: Mossberg 590; B: Tactical Herrington 11-87 with its tail. The Mossberg charges cut into back and forward strokes, shell inserts (and the Herrington loop), a shell into the open port, Mossberg dry fire. |
| `weapon.revolver38.sound.json` | Shot A: Tactical R08; B: S&W .357. R08 crane out, ejector and empties, rounds in, crane shut, draw, holster; Winchester 1886 hammer cock and dry fire (the hammer). |

Every gun also has `grip` (a hand closing on it: M4 grabs), `handle` (turned in the hands: General aim in / out, equip),
`melee` (the swing's whoosh), and the long guns `pouch` (a magazine or shell out of its carrier: fabric holster draws).

Levels: every take of a layer is evened to the layer's median loudest 100 ms, and the layer set to a level for its kind
(shots, mechanics, steps, clothes), at most +15 dB. Each event's `notes` say where its takes come from.

## Tools

- **Sound Test** (Window menu): pick an event, play it, loop it or hold to fire at a rate; switch its variants and rate
  them (`project/audio/ratings.json`); move the emitter (distance, direction), put walls in the way, force an environment;
  bus meters, limiter gain reduction, duck depth, voice and steal counts.
- **`tools/audio/catalogue.py`**: measures every file of a pack (loudness, true peak, crest, band balance, centroid,
  attack, tail, hits and their regions) into `docs/audio/catalogue.csv` and `docs/audio/CATALOGUE.md`, with a
  plain-language description. Regions in sound events come from it.
- **`tools/audio/slice.py`**: `steps` cuts a walk or run take into its steps (onsets, a region to just before the next,
  the most even in level); `hits` lists a foley take's hits for cutting by hand.

## Rules

- Recordings are used as recorded: chosen, cut into regions, layered and levelled, never pitched or EQ'd into a new sound.
  (The Tactical Shooter Pack may be chopped.)
- Payloads stay out of git (`.gitignore`); their `.meta` files are tracked, and `project/external_assets.csv` lists them.
- No whizz-bys.

## To do

- With Jacob, by ear: the forest floor blend (A-D), each gun's shot (A / B), the levels, the reverb sends.
- Footsteps on stairs (Stride has stair takes), and water (Stride has water; no scene has any yet).
- The timing of whole-file actions against their animations (magazine checks, inspects) once heard in game.
- On hold: bullet impacts, shell casings (except the revolver's cylinder dump), ambience one-shots, wind, doors,
  safety selector, weather, suppressed shots (with the suppressors).
- Koli and York are mono / ORTF; the OpenAIR B-format sets could give a wider outdoor image if stereo falls short.
