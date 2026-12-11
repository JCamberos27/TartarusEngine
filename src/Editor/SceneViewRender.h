#pragma once

#include "ViewPipeline.h"

class Camera;
class EditorLayer;

// The editor's view modes (F5 draw mode, F7 light views, F8, the physics overlay, sharpness) as the render paths
// read them. The host refreshes ViewPipelineInputs::settings from this before each view it renders.
ViewRenderSettings EditorViewSettings(const EditorLayer& editor);

// The Scene tab's offscreen pass: the shared ViewPipeline stages (world, bloom, tonemap) with the editor's own
// overlays around them (search wash, selection outline, drag ghost, collider and skeleton overlays, grid), into
// in.sceneLdr, handed to the editor (SetSceneTexture / SetRenderStats).
void RenderSceneView(ViewPipeline& pipe, const ViewPipelineInputs& in, EditorLayer& editor, Camera& editorCamera);
