# Tartarus documentation

## Editor authoring

The repository [README](../README.md) is authoritative for asset setup and Git policy.
Licensed third-party models, animations, textures and audio stay in the private asset library;
only their `.meta` sidecars, authored settings and `project/external_assets.csv` belong in Git.
This also applies to re-exported weapon FBXs and sounds derived from third-party recordings.
Run `python tools/assets/check_git_assets.py` before committing or pushing.

* [Editor Enhancers](EDITOR_ENHANCERS.md): hierarchy and folder styles, Inspector attributes, tabs, favorites and ruler.
* [History and Inspectors](EDITOR_HISTORY_AND_INSPECTORS.md): global undo and gameplay Inspectors.
* [Script IDE](SCRIPT_IDE.md): embedded C++, shader and .tescript editing, module rebuilds and recovery.
* [Curve editor](CURVE_EDITOR.md): shared curve authoring tools.
* [Black Glass design system](EDITOR_DESIGN_SYSTEM.md): the default editor theme (tinted black panels, real blurred glass under everything that floats), its motion language, Glass Workspace panels and viewport HUDs.

## Gameplay code

[Gameplay code](GAMEPLAY_CODE.md): where player, weapon and body code lives, components, and
hot-reloading the game and editor modules. Everything is native C++.

[Motion Matching](MOTION_MATCHING.md): how the player's body and the NPC dummies are posed from the mocap database - the
data, the bake, the runtime, tuning and tests ([implementation notes](MOTION_MATCHING_HANDOFF.md): decisions, what each phase shipped, testing, open issues).

[Animation debug overlay](ANIM_DEBUG_OVERLAY.md): F10 in Play - the body's feet, step rhythm, clip and bounce over the
last seconds, and a third-person camera (Shift+F10).

**The F-row** (`src/Editor/FKeyRow.h`, every key rebindable in the Shortcuts Manager). Shift steps back or picks the next
variant; Ctrl is the key's second action.

| Key | Shift | Ctrl |
|---|---|---|
| F1 Play / Stop | | |
| F2 Pause | | time scale 1x > 1/2 > 1/4 > 1/10 (Play) |
| F3 Step one frame (paused) | | |
| F4 Maximize the Game view | | |
| F5 View: draw modes, then the light views | back | back to Shaded |
| F6 Overlay: Physics, AI, Nav, Hitboxes | back | off |
| F7 New random outfit (Play) | next look (body + race) | next outfit style |
| F8 Dev panel: god mode, infinite ammo, time scale, Blood Lab, the dummies (Play) | | |
| F9 Spawn a dummy (Play) | next variant | |
| F10 Animation debug overlay (Play) | its camera | save the moment |
| F11 Drop an item (Play) | next item | |
| F12 Clear what F9 / F11 spawned (Play) | | screenshot of the Game view |

## Related engine systems

* [Project assets](PROJECT_ASSETS.md): folder layout, weapon files, and duplicate consolidation.
* [Weapon reimport](WEAPON_REIMPORT.md): how the AKS74U and Remington 870 authored exports were imported (the one-off scripts are retired).
* [Procedural recoil](PROCEDURAL_RECOIL.md), [weapon camera](WEAPON_CAMERA.md),
  [weapon sway](WEAPON_SWAY.md).
* [Particle system](PARTICLE_SYSTEM.md).
* [Decals](DECALS.md) and the [Graffiti Designer](GRAFFITI_DESIGNER.md): the decal system, its editor tools and painted pieces.
* [Character outfits](CHARACTER_OUTFITS.md) and the [Quantum swap](QUANTUM_SWAP.md): the wardrobe, outfit pieces and the character pack move.
* [Revolver .38](WEAPON_REVOLVER38.md): the sidearm's import and setup.
* [House GI validation](GI_VALIDATION.md): the pass/fail checks for the Forest house lighting (walk stability, dark spots, seams, switches, perf).
* [Mocap export findings](MOCAP_EXPORT_FINDINGS.md) and the [motion matching audit](mm_audit.md): notes behind the motion matching data.
