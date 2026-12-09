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
  An id may carry a variant (`test.shot#A`, `#B`...): the Sound Test panel switches and rates them, and `mix.json`'s
  `variants` says which one the game plays.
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
  events stated in game time land evenly at the speaker (700 rpm is 85.7 ms apart, to the sample).

### Event fields (`*.sound.json`)

`bus` (weapons / footsteps / ambience), `gainDb`, `pitchSemitones` and `volumeDb` (random ±), `maxInstances`,
`stealFadeMs`, `priority`, `loop`, `stream`, `spatial`, `minDistance`, `maxDistance`, `rolloff` (exponential / inverse /
linear), `rolloffFactor`, `airAbsorption`, `occlusion`, `reverbSend`, `crossfade: [start, end]`, `reflections`,
`reflectionGainDb`, `maxReflections`, `maxEchoInstances`, `notes`, `layers`.
Layer: `name`, `range` (all / near / far), `echo`, `gainDb`, `delayMs`, `fadeInMs`, `fadeOutMs`, `noRepeat`, `takes`.
Take: a path, or `{ "file", "start", "end", "gainDb" }` (seconds).

## Tools

- **Sound Test** (Window menu): pick an event, play it, loop it or hold to fire at a rate; switch its variants and rate
  them (`project/audio/ratings.json`); move the emitter (distance, direction), put walls in the way, force an environment;
  bus meters, limiter gain reduction, duck depth, voice and steal counts.
- **`tools/audio/catalogue.py`**: measures every file of a pack (loudness, true peak, crest, band balance, centroid,
  attack, tail, hits and their regions) into `docs/audio/catalogue.csv` and `docs/audio/CATALOGUE.md`, with a
  plain-language description. Regions in sound events come from it.

## Rules

- Recordings are used as recorded: chosen, cut into regions, layered and levelled, never pitched or EQ'd into a new sound.
  (The Tactical Shooter Pack may be chopped.)
- Payloads stay out of git (`.gitignore`); their `.meta` files are tracked, and `project/external_assets.csv` lists them.
- No whizz-bys.

## To do

- Footsteps by surface, speed and stance; cloth and gear rustle; jump and landing (stage 2).
- Ambience beds per scene and time of day (stage 2).
- Weapons: layered shots, mechanics, reloads, full-auto tails, A/B/C with Jacob (stage 3).
- On hold: bullet impacts, shell casings (except the revolver's cylinder dump), ambience one-shots, wind, doors,
  safety selector, weather, suppressed shots (with the suppressors).
- Koli and York are mono / ORTF; the OpenAIR B-format sets could give a wider outdoor image if stereo falls short.
