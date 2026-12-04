# Tartarus documentation

## Editor authoring

The repository [README](../README.md) is authoritative for asset setup and Git policy.
Licensed third-party models, animations, textures and audio stay in the private asset library;
only their `.meta` sidecars, authored settings and `project/external_assets.csv` belong in Git.
Run `python tools/assets/check_git_assets.py` before committing or pushing.

* [History and Inspectors](EDITOR_HISTORY_AND_INSPECTORS.md): global undo and gameplay Inspectors.

## Gameplay code

[Gameplay code](GAMEPLAY_CODE.md): where the player and the other gameplay code live, components, and
hot-reloading the editor module. Everything is native C++.

**The F-row** (`src/Editor/Shortcuts.cpp`, every key rebindable in the Shortcuts Manager). Shift picks the next
variant; Ctrl is the key's second action.

| Key | Shift | Ctrl |
|---|---|---|
| F1 Play / Stop | | |
| F2 Pause | | time scale 1x > 1/2 > 1/4 > 1/10 (Play) |
| F3 Step one frame (paused) | | |
| F4 Maximize the Game view | | |
| F12 | | screenshot of the Game view |

## Related engine systems

* [Project assets](PROJECT_ASSETS.md): folder layout and duplicate consolidation.
* [Decals](DECALS.md): the decal system.
* [House GI validation](GI_VALIDATION.md): the pass/fail checks for the Forest house lighting (walk stability, dark spots, seams, switches, perf).
