#include "SceneViewRender.h"

#include <algorithm>
#include <functional>
#include <vector>

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include "Camera.h"
#include "Components.h"
#include "EditorLayer.h"
#include "EditorSettings.h"
#include "EditorTheme.h" // grid axis colours (GridColors)
#include "Framebuffer.h"
#include "FullscreenPass.h"
#include "GLStateCache.h"
#include "gl.h"
#include "Grid.h"
#include "HdrTarget.h"
#include "Model.h"
#include "Profiler.h"
#include "RenderFrameContext.h"
#include "SelectionOutline.h"
#include "Ssao.h"
#include "TintOverlayRenderer.h"
#include "Tonemapper.h"
#include "Window.h"
#include "World.h"

ViewRenderSettings EditorViewSettings(const EditorLayer& editor) {
    const EditorSettings& es = EditorSettings::Get();
    ViewRenderSettings s;
    switch (editor.GetShadingMode()) {
        case EditorLayer::ShadingMode::Wireframe: s.shading = ViewShading::Wireframe; break;
        case EditorLayer::ShadingMode::Unlit:     s.shading = ViewShading::Unlit; break;
        case EditorLayer::ShadingMode::Normals:   s.shading = ViewShading::Normals; break;
        default:                                  s.shading = ViewShading::Shaded; break;
    }
    s.lightDebug = es.FRowLightDebug;
    s.voxelDebug = es.VoxelDebugView;
    s.postFxOff = es.PostFxOff;
    s.playDebugOverlay = es.PlayDebugOverlay;
    s.showColliders = es.ShowColliders;
    s.renderSharpness = es.RenderSharpness;
    return s;
}

// Rendered into its own framebuffer rather than straight into the backbuffer, then
// displayed via ImGui::Image inside the "Scene" window (see
// EditorLayer::SetSceneTexture's comment for why the old raw-GL-underneath technique
// broke once Scene became a real, named, tabbed window).
void RenderSceneView(ViewPipeline& pipe, const ViewPipelineInputs& in, EditorLayer& editor, Camera& editorCamera) {
    PROFILE_SCOPE("Scene View Render");
    PROFILE_GPU_SCOPE("Scene View Render");
    World& world = *in.world;
    const ViewTargets& t = in.scene;
    HdrTarget& sceneHdr = *t.hdr;
    Framebuffer& sceneFramebuffer = *in.sceneLdr;
    const int windowW = in.window->GetWidth(), windowH = in.window->GetHeight();

    glm::vec2 available = editor.GetLastSceneContentRegion();
    if (available.x < 1.0f || available.y < 1.0f) {
        available = {(float)windowW, (float)windowH};
    }
    int scW = std::max((int)available.x, 1);
    int scH = std::max((int)available.y, 1);

    sceneFramebuffer.Resize(scW, scH);
    float sceneAspect = (float)scW / (float)scH;
    glm::mat4 sceneViewMat = editorCamera.ViewMatrix();
    glm::mat4 sceneProjMat = editorCamera.ProjectionMatrix(sceneAspect);
    pipe.BeginView(in, t, scW, scH);

    const ViewShading shading = in.settings.shading;
    bool sceneWireframe = shading == ViewShading::Wireframe;
    bool sceneUnlit = shading == ViewShading::Unlit;
    const int sceneDebugView = ViewPipeline::DebugViewFor(in.settings); // model shader uDebugView
    if (sceneWireframe) glPolygonMode(GL_FRONT_AND_BACK, GL_LINE);

    // Skipped in unlit/wireframe modes where SSAO has no visual effect.
    const bool sceneSsaoFromPrepass = pipe.SsaoPrepass(in, t, world.Render.SsaoEnabled && !sceneUnlit && !sceneWireframe, scW, scH, sceneViewMat,
                                                  sceneProjMat, /*editorView=*/true, "SSAO Depth Pre-pass");

    RenderStats sceneStats;
    {
        RenderFrameContext sceneCtx{ sceneViewMat, sceneProjMat, editorCamera.Position,
                                     sceneUnlit, /*EditorView=*/true, /*DebugView=*/sceneDebugView,
                                     &sceneHdr, t.ssao };
        pipe.DrawWorld(in, t, sceneCtx, sceneSsaoFromPrepass, &sceneStats);
    }

    editor.SetRenderStats(sceneStats);

    // #178 - Search in Scene: while the Hierarchy search is active, wash every visible
    // object that doesn't match it in flat grey, so the matches stand out (Unity).
    if (editor.SceneSearchActive() && !editor.OverlaysHidden()) {
        PROFILE_SCOPE("Scene Search Wash");
        PROFILE_GPU_SCOPE("Scene Search Wash");
        if (sceneWireframe) glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
        for (auto e : world.Registry.view<const TransformComponent, const RenderableComponent>()) {
            if (world.Registry.any_of<InactiveTag, LodCulledTag, HiddenInSceneTag>(e)) continue;
            if (editor.MatchesSceneSearch(world, e)) continue;
            const auto& r = world.Registry.get<const RenderableComponent>(e);
            if (!world.ModelOf(r) || r.CastShadows == RenderableComponent::ShadowCasting::ShadowsOnly) continue;
            in.tintOverlay->Render(*world.ModelOf(r), world.GetCachedWorldTransform(e), sceneViewMat, sceneProjMat,
                                   glm::vec3(0.18f), 0.85f);
        }
        if (sceneWireframe) glPolygonMode(GL_FRONT_AND_BACK, GL_LINE);
        GLStateCache::Invalidate();
    }
    // NB: in Wireframe mode the polygon mode stays GL_LINE through the selection
    // passes below, so the inverted-hull "outline" draws as an enlarged orange
    // wireframe over the object rather than a filled orange silhouette that buries
    // its own wireframe (#13 P2). Reset to GL_FILL before the drag-preview ghost.

    // Selection outline (Renderer/SelectionOutline): the hover pre-highlight and the selection's ring.
    if (!editor.OverlaysHidden() && !editor.CleanShots()) {
        SelectionOutlineInputs outlineIn;
        outlineIn.world = &world;
        const std::vector<entt::entity> selected = editor.GetSelectedItems();
        outlineIn.selection = &selected;
        if (!*in.playing) { // the hover pre-highlight: the mesh under the cursor (no pick in Play)
            editor.UpdateHoverPick(world, editorCamera);
            outlineIn.hovered = editor.HoveredEntity();
        }
        outlineIn.color = editor.SelectionOutlineColor(); // theme-driven
        outlineIn.maskShader = in.outlineModelShader;
        outlineIn.dilateShader = in.outlineDilateShader;
        outlineIn.fsQuadVao = in.fsQuadVao;
        outlineIn.target = &sceneHdr;
        outlineIn.view = sceneViewMat;
        outlineIn.proj = sceneProjMat;
        outlineIn.width = scW;
        outlineIn.height = scH;
        outlineIn.wireframe = sceneWireframe;
        PROFILE_SCOPE("Selection Outline");
        PROFILE_GPU_SCOPE("Selection Outline");
        in.selectionOutline->Render(outlineIn);
    }

    if (sceneWireframe) glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);

    // "Drag from Asset Browser" placement preview: a translucent ghost at wherever
    // the dragged model would land if released right now (raycast + grid-snap +
    // bottom-alignment, computed each frame by EditorLayer::DrawViewportDropTarget
    // while the drag is over the viewport) - see TintOverlayRenderer's own comment
    // for why this is a flat tint rather than the real PBR material shader.
    const EditorLayer::DragPreview& dragPreview = editor.GetDragPreview();
    if (dragPreview.Active) {
        PROFILE_GPU_SCOPE("Drag Preview");
        const glm::mat4 pose = glm::translate(glm::mat4(1.0f), dragPreview.Position) *
                               glm::mat4_cast(dragPreview.Rotation);
        for (const auto& part : dragPreview.Parts)
            if (part.Mesh)
                in.tintOverlay->Render(*part.Mesh, pose * part.Local, sceneViewMat, sceneProjMat,
                    glm::vec3(0.3f, 0.85f, 1.0f), dragPreview.Alpha);
    }

    // Resolve MSAA now, before the grid/axis-line and collider-wireframe overlays
    // below — this snapshot is what Bloom reads. Editor-only overlays are never real
    // scene lighting, so they must never bloom/glow; capturing the bloom source here,
    // before they're drawn, guarantees that regardless of their color or opacity.
    { PROFILE_GPU_SCOPE("MSAA Resolve"); sceneHdr.ResolveTo(); }
    // Screen-space GI lights next frame's rays with this frame's colour: before the editor overlays below.
    if (world.Render.SsaoEnabled && !sceneUnlit && !sceneWireframe) {
        PROFILE_GPU_SCOPE("SSGI Capture");
        t.ssao->CaptureLit(sceneHdr.ResolvedColorTexture());
    }

    unsigned int bloomGlowTex  = 0u;
    float        bloomIntensity = 0.0f;
    pipe.ComputeBloom(in, t, sceneHdr.ResolvedColorTexture(), scW, scH, "Bloom", bloomGlowTex, bloomIntensity);

    // The collider wireframe overlay — drawn AFTER the bloom source snapshot above so it
    // never contributes to bloom. Bloom::Compute (when it ran) leaves FBO 0 bound, so the
    // MSAA HDR target is rebound here; the overlay still depth-tests correctly against
    // the real scene geometry already in that target's depth buffer.
    sceneHdr.BindForRender();
    bool overlayDrawn = false;
    // Collider wireframe overlay (#185 PR 2) — depth-tested so scene geometry
    // occludes it, no depth write so it never blocks anything drawn after. Also
    // carries the physics visual debug-draw channels (#185 A), which have their own
    // toggle, so it runs when either is on.
    {
        const bool showShapes = EditorSettings::Get().ShowColliders;
        const bool showDebug  = EditorSettings::Get().PhysicsDebugDrawFlags != 0u;
        if ((showShapes || showDebug) && !editor.OverlaysHidden() && !editor.CleanShots()) {
            overlayDrawn = true;
            PROFILE_SCOPE("Collider Overlay");
            PROFILE_GPU_SCOPE("Collider Overlay");
            glEnable(GL_DEPTH_TEST);
            glDepthMask(GL_FALSE);
            // Selected-only: just the selection's colliders and its descendants' (F3's Play overlay below shows all).
            const std::function<bool(entt::entity)> inSelection = [&](entt::entity e) { return editor.InSelectionTree(world, e); };
            ViewPipeline::DrawDebugLines(in, world, sceneViewMat, sceneProjMat, showShapes,
                           EditorSettings::Get().CollidersSelectedOnly ? &inSelection : nullptr);
            glDepthMask(GL_TRUE);
        }
    }
    // Skeleton overlay (Mesh Renderer > Skeleton > Show Skeleton): drawn through the body, no depth test.
    if (Model::SkeletonOverlays() > 0 && !editor.OverlaysHidden() && !editor.CleanShots()) {
        PROFILE_SCOPE("Skeleton Overlay");
        overlayDrawn = true;
        glDisable(GL_DEPTH_TEST);
        ViewPipeline::DrawSkeletonLines(in, world, sceneViewMat, sceneProjMat);
        glEnable(GL_DEPTH_TEST);
    }

    // Resolve again now that the collider overlay is drawn, so the Scene tab
    // still shows them — only the earlier, overlay-free resolve above ever reached
    // Bloom. Tonemap the linear-HDR scene into the LDR texture the Scene tab displays
    // (exposure -> curve -> gamma, once, in Tonemapper). Without the overlay the first resolve already holds it.
    if (overlayDrawn) { PROFILE_GPU_SCOPE("MSAA Resolve"); sceneHdr.ResolveTo(); }
    unsigned int sceneColorTex = sceneHdr.ResolvedColorTexture();
    {
    FullscreenPass post;
    PROFILE_GPU_SCOPE("Tonemap");
    in.tonemapper->Apply(sceneColorTex, sceneFramebuffer.Handle(), scW, scH,
                         ViewPipeline::MakePostSettings(in, bloomGlowTex, bloomIntensity));
    }

    // Grid / axis lines — drawn AFTER the tonemap, straight into the LDR image the Scene
    // tab shows, so their colours are the editor's own sRGB values (EditorTheme::Axis*,
    // the traffic lights' family) rather than linear light pushed through exposure, the
    // tonemap curve, grading and gamma, which washed them out toward white. Also keeps
    // them out of bloom. The grid quad sits at a constant depth and
    // never occluded against the scene, so no depth test is lost by drawing here.
    sceneFramebuffer.Bind();
    if (editor.ShowGrid() && !editor.OverlaysHidden()) {
        PROFILE_GPU_SCOPE("Grid");
        const GLboolean gridHadDepthTest = glIsEnabled(GL_DEPTH_TEST);
        glDisable(GL_DEPTH_TEST);
        // The grid shader fades lines by literal world-space distance from the
        // camera. That distance is meaningless in orthographic mode — scroll-zoom
        // there resizes OrthoHalfHeight without moving the camera (see
        // UpdateEditorCamera), so "how zoomed in you are" and "how far the camera
        // physically sits" are decoupled, and a fixed fade radius would fade the grid
        // out at high zoom for no visual reason. Orthographic views don't need the
        // radial fade anyway (no perspective depth cue to blend into), so just push
        // it out far enough to never kick in.
        const EditorSettings& gset = EditorSettings::Get();
        float gridFade = editorCamera.Orthographic ? 100000.0f : gset.GridFadeDistance;
        auto toVec3 = [](ImVec4 c) { return glm::vec3(c.x, c.y, c.z); };
        GridColors gridColors;
        gridColors.AxisX = toVec3(EditorTheme::AxisX);
        gridColors.AxisY = toVec3(EditorTheme::AxisY);
        gridColors.AxisZ = toVec3(EditorTheme::AxisZ);
        in.grid->Draw(sceneViewMat, sceneProjMat, editorCamera.Position,
                      gset.GridMinorSpacing, (float)gset.GridMajorEvery, gridFade,
                      gset.GridOpacity, gset.GridShowAxisLines, gset.GridAxisThickness,
                      gridColors);
        if (gridHadDepthTest) glEnable(GL_DEPTH_TEST);
    }

    Framebuffer::BindDefault(windowW, windowH);
    editor.SetSceneTexture(sceneFramebuffer.ColorTexture());
}
