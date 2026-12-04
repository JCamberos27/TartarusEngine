#pragma once

#include <string>

class AssetLibrary;
class Camera;
class EditorLayer;
class World;

// The --smoke-test harness's scene-specific checks, run once on a scene whose file name asks for them (15 frames in,
// from main's smoke loop). Each prints a "[SmokeTest]" line and logs an error on failure, which fails the scene.
namespace SmokeChecks {

// smoke_project_sync*: files added, renamed, moved and deleted outside the editor, applied by SyncProjectChanges.
void ProjectSync(EditorLayer& editor, World& world, AssetLibrary& assets);
// smoke_materials*: every loaded material (and a chrome, a plastic and a see-through one) through the material preview.
void MaterialPreviews(World& world);
// smoke_prefab*: a Prefab Mode round trip - a child added in the prefab reaches both placed instances.
void PrefabMode(EditorLayer& editor, World& world, AssetLibrary& assets);

// Run once on every scene right after it loads (a smoke_min* one gets the triangle raycast check too): the undo
// snapshot round-trip and the shared model data.
void SceneLoaded(World& world, AssetLibrary& assets, const std::string& path);
// smoke_play*: what a Play cycle left behind, printed at its end - the bodies, animations, the camera Play ran through,
// the filtered physics queries (and a deactivated collider leaving the PhysX scene), animators and particles.
void PlayProbe(World& world, const Camera& playCamera, bool playUsesPlayer);
// smoke_ssao_off*: no linked program (every live one, plus ImpostorLit built here) has two sampler types on one texture
// unit - that fails each draw through it with GL_INVALID_OPERATION. The scene renders with SSAO off, where uSSAOMap
// once sat on unit 0 beside the impostor atlas; the harness's zero-GL-error rule covers the frames themselves.
void SamplerUnits();

} // namespace SmokeChecks
