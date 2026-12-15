# Hot-reload audit (2026-12-12)

What changes reach a running editor without a rebuild, what doesn't, and why. Read-only audit of `main` at 020fb1f17.

## Binaries and what each costs to change

| Binary | Contains | To pick up a code change |
|---|---|---|
| `TartarusCore.dll` | Core, Assets, Animation, Renderer, Scene (incl. `Components*.h`), SceneRender, Physics, Audio | Rebuild & Restart (core is loaded, can't relink) |
| `TartarusEngine.exe` | App, Game, Host, ~55 of 65 Editor .cpp (EditorLayer*, Panels/**, Undo, PlaySession) | Rebuild & Restart |
| `TartarusEditor.dll` | 10 `EditorModule*.cpp` (~2.8k lines: toolbar, asset browser, hierarchy, inspector, console, stats, history, physics debug, status bar shells) | **Hot reload**: File > Rebuild Editor Module |
| `TartarusGame.exe` | Standalone player | Full rebuild; no shader/asset watcher |

* **Rebuild & Restart** (`EditorRestart.cpp`, `RestartState.h:28-34`) keeps scene path, unsaved edits, selection and was-playing. It loses Play-session state (Play restarts fresh), undo/redo, the in-memory console, and anything not in EditorSettings. One Game .cpp touch rebuilds in ~19 s (commit 200d3bb9b) plus relaunch and scene load.
* **Editor module reload** (`HotReloadEditorModule.cpp`, `HotReloadSwap.h`): copy-load-swap with rollback works. It keeps no state (`SaveState` null). Risks: editing `EditorModuleAPI.h` without bumping `kEditorModuleAPIVersion` corrupts memory silently; editing `Components*.h` makes the module build try to relink the loaded core (LNK1104).
* **Prior art:** a `TartarusGame.dll` gameplay module (`GameModuleAPI.h` v15, `HotReloadGameModule.cpp`, `GameModuleBuild.cpp`) existed and was folded into the exe in Purge 3 (2dfc12f33). Recover with `git show 2dfc12f33^:src/Game/GameModuleAPI.h`.
* **No** scripting language, Live++, `/hotpatch`, `/ZI` Edit-and-Continue, or cvar system. Release (the config `run-editor.cmd` builds) links `/INCREMENTAL:NO`. Generator is Visual Studio 18 2026 (MSBuild), PCH on, no unity builds.

## Data and assets

| Type | Hot reloads? | Trigger | In Play? | Gaps |
|---|---|---|---|---|
| Engine GLSL | **Partial** | folder watch, 100 ms | Yes | **Watches the staged copy `build/Release/assets/shaders`, not `src/Renderer/shaders`** (`Engine.cpp:33`, `Paths.cpp:108`). Only 14 vert/frag programs registered. No compute path at all. |
| Material `.shader` | Yes | same | Yes | A failed compile drops to the fallback shader instead of keeping the last good variant (`ShaderAsset.cpp:366,525`) |
| Textures | Yes | external change, window focus | Yes | Textures loaded via `Model::LoadCachedTexture` aren't reimported |
| HDRI | Partial | focus only | Yes | hook removed in Purge 2 |
| Models | Yes | external | Yes | PhysX actors keep the old cooked mesh until rebuilt |
| `.mat` | Yes | external + Inspector | Yes | |
| `.prefab` | Edit mode only | external + Apply | No (by design) | |
| Scene `.json` | No | warning; File > Revert | | |
| `settings.json` | Yes | external | Yes | |
| `.physicmaterial` | Yes | external + save | Yes | |
| `.decal` | Yes | 1 s mtime | Yes | Referenced PNG edits ignored |
| `Bullets.impacts` | Yes | 1 s mtime | Yes | |
| Audio JSON (`*.sound.json`, `mix.json`, `reverb.json`) | Yes | 0.5 s scan | Yes | |
| **Audio clips + reverb IRs** | **No** | | | `AudioEngine::Reload` has zero callers since Purge 2 |
| **`.weapon.json`, `.sway`, `.recoil`, `.camerashake`, `.muzzlefx`, weapon clips** | **No** | first Play of the process | No | `PlayFrame::m_WeaponLoadTried` is never reset: needs an editor restart |
| Anim graph, clip manifest, `.tanim`, helpers | Partial | each Play start | No mid-Play | |
| `.gi` | Yes | 1 s stat | Yes | |
| Impostors | No | first use | | |
| `layers.json`, `editor_prefs.json`, `shortcuts.json` | No | startup | | |

`LiveReload.h` says a shipped game turns reload off. Nothing calls `SetEnabled(false)` any more, and the audio/impacts/GI/decal polls ignore the flag, so `TartarusGame.exe` still polls those.

## Shaders not covered by reload

* **Compute (no API path):** cluster build/cull/decal-cull, atmosphere LUTs, sky ambient/env capture, 4 cloud passes, fog inject/integrate, `Grass.comp`.
* **C++ string literals:** HiZ copy/down/cull (`HiZCuller.cpp:22-58`), GrassClamp.
* **Unregistered vert/frag:** Tonemapper, Upscale/RCAS, sky composite, VolumetricSky, 4 IBL passes, FxSprite, Grid, DebugLine, TintOverlay, previews, ImpostorBake.
* **Dangling risk:** Grass/Impostor renderers register raw `Shader*` without unregistering. `GameRenderer::ClearHotReload` also wipes the outline registrations.

## Gameplay values that need a recompile

Most feel values are already data: `FirstPersonControllerComponent` and `PlayerCameraSettings` (reflected), weapon JSON and feel files, the anim graph JSON, audio JSON. Gaps:

* **Component edits during Play are ignored.** `SpawnPlayer` (`PlayStart.cpp:54-89`) copies controller values into `Player` once per Play.
* **Named structs that nothing exposes** (cheapest to fix): `ViewMotionTuning` (~30 fields, `ViewMotion.h:20-55`), `FootGroundingSettings` (~18, `AnimIK.h:113`), `InertializationParams`, `TakenArms`, `PlayerBody` tuning floats (~20, `PlayerBody.h:134-183`), `CharacterMover` step/slope (`CharacterMover.h:41-45`), `WeaponTracer` defaults.
* **Literal constants:** ~40 weapon timing constexprs (`FirstPersonWeapon.h`, `WeaponActionTimeline.h`, `WeaponMechanics.h`, `ThirdPersonWeapon.h`), spark/impact FX (`ShotImpacts.cpp:239-260`), player audio thresholds and dB offsets (`PlayerAudio.h:36-38`, `.cpp:156-194`), interaction reach/padding, flicker timing, camera dolly/probe, the loadout list (`PlayFrame.h:94`).
* **Renderer constants:** cloud/fog quality tables, bloom mip count, SSAO kernel, atmosphere LUT sizes and Mie/ozone, IBL sizes, shadow kernels/refresh, grass shadow distance. The pass order is fixed C++ (`ViewPipeline.cpp:100-213`).
* **Existing base for a tweak system:** `src/Core/Env.h` has 99 typed `TARTARUS_*` variables (X-macro, help text), read at startup only.

## Moving gameplay code into a hot-reloadable DLL

Helps: `check_layering.py` already keeps Game above Core; PhysX callbacks are all in core; `PlayFrameInputs` (`PlayFrame.h:36-44`) is nearly an API struct; `HotReloadSwap` and the old GameModuleAPI exist.

Blockers:
1. **Component structs live in the core DLL.** Changing a layout means a core relink, so a restart (or serialize World, swap, deserialize).
2. **ComponentRegistry** registers at static init and holds lambdas, `kDefault`s, field pointers and `const char*` names that dangle on unload. Needs clear-and-re-register.
3. **Inbound coupling:** Editor (26 files), App, Host and Player include Game headers. SceneSerializer and ComponentRegistry would need splitting into a stable framework part and a reloadable gameplay part.
4. **SystemScheduler** stores function pointers, ctx and names from the adding module, and has no `Clear()`.
5. **EnTT pools:** a `basic_storage<T>` vtable lives in the module that first called `storage<T>()`. Pools must be assured outside the game DLL.
6. **Closures into core:** `AnimGraph::OnEvent` captures `PlayerBody*` (`PlayerBody.cpp:166`). In-flight `Jobs` must drain before unload. `SetupWatch` signal connections must be disconnected.
7. **State in `Player`/`PlayFrame`/`PlayerBody`** (weapons, rigs, entities) needs SaveState or a rebuild after reload. The smoke harness holds raw pointers into them.
