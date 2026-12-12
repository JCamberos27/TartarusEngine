# Gameplay code

All gameplay is native C++ and builds into the engine executable.

## Where things live

| Area | Files |
| --- | --- |
| Player (a bodiless walker: move, look, gravity, jump, crouch) | `src/Game/Player.{h,cpp}`, driven by the scene's First Person Controller |
| Flashlight | `src/Game/Flashlight.h` |
| Doors, drawers and other openables | `src/Game/Openable.{h,cpp}` |
| Light switches and circuits | `src/Game/LightSwitch.{h,cpp}` |
| Flickering lights | `src/Game/LightFlickerSystem.{h,cpp}` |
| The Play-mode update that calls them | `src/App/PlayFrame.cpp` |
| Bullet impacts: holes, dust, chips, sparks by physical surface (`docs/DECALS.md`, Bullet impacts) | `src/Game/Weapons/ShotImpacts.{h,cpp}`, `ImpactTable.{h,cpp}`, `src/Game/SurfaceQuery.{h,cpp}`, `project/assets/Effects/Impacts/Bullets.impacts` |
| Muzzle flash, smoke and light; a muzzle device (suppressor) replaces the bore's bursts and light with its own `.muzzlefx` (`"muzzleFx"` on the attachment), the chamber's (`"from": "chamber"`) stay | `src/Game/Weapons/MuzzleFx.{h,cpp}`, `project/assets/Weapons/Attachments/Muzzle/*/*.muzzlefx` |
| Tracers: burn 10 s, drawn as distant sprites (never culled by distance or size, pulled onto the far plane past it) | `src/Game/Weapons/Tracers.{h,cpp}`, `FxSpriteRenderer::Sprite::Distant` |

## Components

Components are plain structs in the per-area headers `src/Scene/Components*.h` (Core, Render, Physics,
Character, Gameplay; `Components.h` includes them all), registered once in the matching
`src/Game/ComponentRegistry*.cpp` file with `ReflectComponent`. Registration gives the component its
scene/prefab JSON, its Inspector (groups, bounds, tooltips, enums, asset pickers), Add Component
menu entry, copy/paste and undo. The JSON key is the display name; enums are written as their
label. Fields left out of the registration are runtime scratch and never saved.

`python tools/check_component_registration.py` fails if a component in those headers (or any other `src/` header the
code uses as an ECS component) is neither registered nor allow-listed with a reason.

## Hot reload

Gameplay code needs a normal rebuild and restart (**File > Rebuild & Restart** keeps the open scene, unsaved
edits and selection). Only the editor's panels and tools (`src/Editor/EditorModule*.cpp`, the TartarusEditor DLL)
reload while the editor runs: edit them, then use **File > Rebuild Editor Module**. The host notices the new DLL,
loads a copy of it and swaps it in; a failed build leaves the running module alone. The module compiles with
`/W4 /WX`, so warnings fail the build.

## Asset hot reload

| Asset | Reloads | Where |
| --- | --- | --- |
| Shaders and material shaders | on save, within a second | `ShaderLibrary::PollChangedFiles` |
| Textures, models, materials, prefabs | when changed outside the editor | `EditorLayer::OnExternalModify` |
| `settings.json` (Project Settings) | when changed outside the editor | `EditorLayer::OnExternalModify` |

Scenes don't reload under you: the editor warns and **File > Revert Scene** loads the new
version. A shipped game turns all of this off at startup (`LiveReload.h`) so it never polls its
files; a development build keeps it.

## Adding a gameplay component

1. Add the struct to the matching `Components*.h` header.
2. Register its fields in the matching `ComponentRegistry*.cpp`.
3. Write its system and call it from `PlayFrame.cpp`.
4. Add a unit test in `src/Tests/UnitTests_Gameplay.cpp`.

`LightFlickerComponent` and `src/Game/LightFlickerSystem.cpp` are a small complete example.
