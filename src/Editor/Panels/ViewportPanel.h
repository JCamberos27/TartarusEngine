#pragma once
// The Scene viewport's editing layer: picking and hover, the transform / light / probe gizmos and entity icons, drop targets,
// view transitions, framing and look-through, modular and surface snapping.
#include "EditorLayer.h"

class ViewportPanel {
public:
    explicit ViewportPanel(EditorLayer& ed) : m_Ed(ed) {}
    ViewportPanel(const ViewportPanel&) = delete;
    ViewportPanel& operator=(const ViewportPanel&) = delete;

    EditorLayer& m_Ed; // the shared editor state (selection, scene, undo) and the services every panel uses


    // Entity-icon occlusion cache: one camera-to-icon ray per entity, refreshed round-robin (the
    // stalest first, a few dozen per frame) once the camera, the icon or any renderable moved;
    // an entity never checked counts as visible.
    struct IconOcclusion {
        bool Occluded = false;
        std::uint32_t FrameChecked = 0;        // last frame it was checked or found still current
        glm::vec3 CamPos{0.0f}, IconPos{0.0f}; // the camera and the icon at its last ray
        std::uint64_t GeometrySerial = 0;      // m_IconGeometrySerial at its last ray
    };


    // Unity-style grab dots on the selected light's gizmo: drag to scale Range, open/close the
    // spot cone, or re-aim a spot/directional light — no trip to the Inspector. Draws the dots
    // and runs their hover/drag; called from Draw() just before HandleViewportPicking so a
    // handle grab suppresses the box-select/deselect click.
    enum class LightHandle { None, Range, SpotAngle, Aim };

    // The pose a dragged model/prefab would land in right now: rests the lowest point of
    // `parts` on the surface under the cursor and, with m_SurfaceSnapAlign, turns local +Y to
    // that surface's normal. Shared by the ghost and the on-release commit.
    // A kit piece (`path` in an asset_library.json kit) also gets ModularSnap against the scene.
    struct DropPose {
        glm::vec3 Position{0.0f};
        glm::quat Rotation{1.0f, 0.0f, 0.0f, 0.0f};
        bool Snapped = false;
        AABB Face{glm::vec3(0.0f), glm::vec3(0.0f)};
    };

    // NearbyBoxes' kit-piece world boxes, gathered once per drag (see NearbyBoxes).
    struct KitBoxCache {
        const World* Owner = nullptr;
        entt::entity Skip = entt::null;
        int Frame = -2;
        size_t Renderables = 0;
        std::vector<AABB> Boxes;
    };


    // Pull the editor camera back to fit the whole scene's bounds in view, keeping its current
    // aim. No-op on an empty scene. Called once on startup so the editor doesn't open staring
    // at empty space next to the geometry (audit #87).
    void FrameSceneBounds(World& world, Camera& editorCamera);
    void UpdateHoverPick(World& world, Camera& editorCamera);

    // World-space center of the current selection's bounding box (single object or group) —
    // main.cpp reads this to know what to orbit the editor camera around while Alt+Left-drag
    // is held. False (outCenter untouched) when nothing is selected.
    bool GetSelectionCenter(World& world, glm::vec3& outCenter) const;

    // The ray under a Scene-view pixel (EditorLayer_Gizmos.cpp).
    bool ViewportRay(Camera& cam, const glm::vec2& screenPx, glm::vec3& origin, glm::vec3& dir) const;
    // A world point in screen pixels over the Scene viewport through `viewProj`; false at/behind the eye.
    bool WorldToViewport(const glm::mat4& viewProj, const glm::vec3& p, ImVec2& out) const;
    void DrawGroupGizmo(World& world, Camera& editorCamera);
    // Shared setup/teardown behind DrawGizmo() (single-object) and DrawGroupGizmo() (multi-select):
    // opens the fullscreen transparent overlay window ImGuizmo's hit-testing needs and configures
    // its per-frame global state (ortho, drawlist, rect, gizmo size). `overlayName` is the one
    // difference between the two call sites (distinct ImGui window IDs). Returns false — with no
    // overlay left open — if the current window size is degenerate and the caller should bail out;
    // EndGizmoOverlay() must only be called after a true return.
    bool BeginGizmoOverlay(Camera& editorCamera, const char* overlayName);
    void EndGizmoOverlay();
    // Shared bounds computation behind FocusOnSelection() and GetSelectionCenter() — world-space
    // AABB of the current selection (single object or group). False if nothing is selected.
    bool ComputeSelectionBounds(World& world, glm::vec3& outMin, glm::vec3& outMax) const;
    // World-space AABB over every renderable/placed entity in the scene. False if the scene has
    // nothing to frame. Used as the last resort for view snapping when there's no selection and
    // the camera isn't pointed at anything.
    bool ComputeSceneBounds(World& world, glm::vec3& outMin, glm::vec3& outMax) const;
    // Repositions the camera along its current view direction so the whole selection (single
    // or group) fits in frame, without changing where it's looking (matches most editors'
    // basic "frame selection" behavior — it centers distance, not aim).
    void FocusOnSelection(World& world, Camera& editorCamera);
    // Drops the primary selection straight down onto its own lowest point — a toolbar action
    // (not tied to any one component) since it acts on the whole entity's placement, not a
    // single field. No-op if nothing selected or the selection has no mesh to measure.
    bool CanSnapSelectionToGround(World& world) const;
    void SnapSelectionToGround(World& world);
    // True when `entity` is selected or sits under a selected entity (the Volume / Collider "selected only" rule).
    bool IsSelectedOrUnderSelected(const World& world, entt::entity entity) const;

    // Nearest vertex on the SELECTED model to the cursor, in local space. Used both for the
    // continuous hover preview (so you can see you're in range before clicking) and to start
    // a drag. Returns false if no model is selected or nothing is within range.
    bool FindVertexUnderCursor(World& world, Camera& editorCamera, glm::vec3& outLocalPos) const;
    void UpdateVertexDrag(World& world, Camera& editorCamera);
    void DrawGizmo(World& world, Camera& editorCamera);
    // #185 — while playing, mirror a transform-gizmo edit into the live PhysX actor so the drag
    // sticks instead of being overwritten by the next simulation step. `worldMatrix` is the
    // entity's final world transform this frame. No-op outside Play / for a non-physics entity.
    void PushGizmoEditToPhysics(entt::entity e, const glm::mat4& worldMatrix);
    // Small screen-space markers for entities with no mesh (lights, empties) — without these
    // they'd be invisible and unclickable in the viewport, since there's nothing to rasterize.
    void DrawEntityIcons(World& world, Camera& editorCamera);
    // 3D wireframe shapes for lights — range sphere (point), cone (spot), aim arrow
    // (directional) — projected to screen and drawn into the Scene window's draw list, same
    // clipping treatment as DrawEntityIcons. Gated on EditorSettings::ShowLightGizmos.
    void DrawLightGizmos(World& world, Camera& editorCamera);
    // PR14: wireframe box overlay for placed ReflectionProbeComponents.
    void DrawReflectionProbeGizmos(World& world, Camera& editorCamera);

    void UpdateLightHandles(World& world, Camera& editorCamera);
    void HandleViewportPicking(World& world, Camera& editorCamera);
    void HandleHandToolPan(Camera& editorCamera);              // #236 E — Hand tool (Q)
    void UpdateLockViewToSelection(World& world, Camera& editorCamera); // #236 E — Lock View (Shift+F)
    void DrawGizmoDragReadout(const glm::vec3& pos, const glm::vec3& rot, const glm::vec3& scale); // #236 E
    // #236 E — during a translate drag with surface-snap on: move `sel` to where the cursor ray
    // hits another entity's surface (optionally aligning its local +Y to that normal).
    void ApplySurfaceSnap(World& world, Camera& editorCamera, entt::entity sel, const glm::mat4& parentWorld);
    // Blender/Godot-style navigation gizmo (ImViewGuizmo) pinned to the viewport's top-right
    // corner: a rotate ring plus small dolly/pan buttons underneath. Camera is yaw/pitch, not
    // quaternion, so this converts to/from a quaternion around the call into the library.
    void DrawViewGizmo(World& world, Camera& editorCamera);

    // Lets a Model entry from the Asset Browser be dropped into the 3D view to place a new
    // instance, active only while a drag from the Asset Browser is in progress so it never
    // otherwise sits on top of the viewport intercepting camera input.
    void DrawViewportDropTarget(World& world, AssetLibrary& assets, Camera& editorCamera);
    // The object (and its material slot) under the mouse in the viewport; null if none.
    entt::entity ObjectUnderMouse(World& world, Camera& editorCamera, int& outSlot) const;

    void RestoreMaterialDropPreview(World& world);

    // Raycasts from the mouse through the viewport (existing box colliders first, then the
    // Y=0 ground plane, then a fixed fallback distance if neither hits) and applies grid
    // snapping (XZ only — Y comes from the hit itself) — the "where does the cursor point"
    // half of a viewport drop, shared by the model and prefab placement paths below.
    glm::vec3 ComputeDropRayPosition(World& world, Camera& editorCamera, glm::vec3* outNormal = nullptr) const;

    DropPose ComputeDropPose(World& world, Camera& editorCamera, const std::vector<EditorLayer::DragPreview::Part>& parts,
                             const std::string& path) const;
    // Modular snap for the Move gizmo: nudges `sel` by ModularSnap::Solve against nearby pieces.
    void ApplyModularSnap(World& world, entt::entity sel, const glm::mat4& parentWorld);
    // The kit module (metres) of an entity's prefab/model, 0 when it isn't a kit piece.
    float KitModuleOf(World& world, entt::entity e) const;
    // World boxes of every renderable within `reach` of `box`, skipping `skip`'s own subtree.
    std::vector<AABB> NearbyBoxes(World& world, const AABB& box, float reach, entt::entity skip) const;
    // Thin white outline of m_ModularSnapFace on the Scene view (drawn and cleared once a frame).
    void DrawModularSnapFace(Camera& editorCamera);
    // A prefab's renderables, stamped once into a scratch World per dragged path (so the ghost
    // never touches the scene, its undo or its serializer).
    const std::vector<EditorLayer::DragPreview::Part>& PrefabGhostParts(AssetLibrary& assets, const std::string& path);
    void BeginViewTransition(const Camera& cam); // from the camera's pose; callers set the To fields they change
    void LookThroughLight(World& world, Camera& editorCamera, entt::entity light);
    void ExitLookThrough(Camera& editorCamera);
    // Per-frame: consume Esc, drop out if the light is gone, draw the "Looking through…" banner.
    void UpdateLookThrough(World& world, Camera& editorCamera);
    // Drop `light` straight down onto the nearest mesh AABB below it (+ a small lift). Returns
    // false (and does nothing) if there's no geometry under it. One PushUndo.
    bool DropLightToSurface(World& world, entt::entity light);

    // What to orbit/frame around for a view snap: the current selection's bounds center if
    // there is one, else whatever the camera is currently looking straight at (a raycast into
    // the world), else the whole scene's bounds centre, else a fixed distance in front of the
    // camera. `outFrameRadius` is >0 only for the whole-scene fallback — SnapToView uses it to
    // pull the camera to a distance that actually fits the scene in view (rather than keeping
    // whatever distance it had, which is how a preset used to leave you staring at black).
    void ComputeViewPivot(World& world, Camera& editorCamera, glm::vec3& outPivot,
                          float& outFrameRadius) const;
    // Smoothly (see UpdateViewTransition) reorients the camera to `yaw`/`pitch`, switches
    // projection mode, and repositions it to keep the same pivot centered and the same apparent
    // scale (the ortho<->perspective size conversion uses Fov, so switching mid-view doesn't jump).
    void SnapToView(World& world, Camera& editorCamera, float yaw, float pitch, bool orthographic);
    void ToggleOrthographic(World& world, Camera& editorCamera);
    // Advances the in-progress view transition (if any) by `dt`, easing yaw/pitch (shortest
    // angular path), position, and ortho size toward their targets. Any manual camera input
    // this frame (WASD, look-drag, orbit, pan, scroll) cancels the transition in place instead
    // of fighting it to completion — the same feel as interrupting the nav gizmo's axis-snap
    // animation by moving the mouse.
    void UpdateViewTransition(Camera& editorCamera, float dt);

    glm::vec2 m_HoverMouse{-1.0f};

    glm::mat4 m_GroupGizmoMatrix{1.0f}; // pivot frame for the multi-select gizmo, updated across a drag
    bool m_GizmoWasUsing = false;
    glm::vec3 m_LockViewCentroid{0.0f};
    std::vector<entt::entity> m_LockViewSelection; // what the centroid was measured on: another selection re-arms it
    bool m_HandPanActive = false;         // a Hand-tool left-drag is in progress (started over the viewport)
    // Live gizmo drag readout: the transform at the instant a drag began, for the delta text.
    glm::vec3 m_GizmoDragStartPos{0.0f};
    glm::vec3 m_GizmoDragStartRot{0.0f};
    bool m_PrevLeftMouseDown = false;

    // Box/marquee select: press-drag-release in empty viewport space. Whether it turns out to
    // be a plain click (single-object pick, existing behavior) or a real drag (select every
    // object whose screen-space bounds fall in the rectangle) is only decided on release.
    bool m_BoxSelectActive = false;
    glm::vec2 m_BoxSelectStart{0.0f, 0.0f};

    std::unordered_map<entt::entity, IconOcclusion> m_IconOcclusion;
    // Bumped whenever a world-transform rebuild moved, added or removed a renderable.
    std::uint64_t m_IconGeometrySerial = 0;
    std::uint64_t m_IconGeometryStamp = 0;                              // the World::TransformCacheStamp it last looked at
    std::vector<std::pair<std::uint32_t, size_t>> m_IconOcclusionStale; // DrawEntityIcons scratch
    std::vector<entt::entity> m_IconOcclusionSkipChain;                 // DrawEntityIcons scratch
    std::uint32_t m_IconOcclusionFrame = 0;
    bool m_ModularSnapFaceActive = false; // the face it is flush against, highlighted this frame
    bool m_ModularSnapWasActive = false;  // ...and last frame
    AABB m_ModularSnapFace{glm::vec3(0.0f), glm::vec3(0.0f)};
    LightHandle m_HotLightHandle = LightHandle::None; // hovered, or (while dragging) the grabbed one
    int   m_HotLightHandleIndex  = -1;   // which dot of that kind, for the hover highlight
    bool  m_LightHandleDragging  = false;
    bool  m_LightHandleEngaged   = false; // this frame a handle owns the cursor -> no viewport pick
    glm::vec3 m_LightHandleGrabAxis{0.0f}; // world direction the grabbed dot slides along
    float m_LightHandleGrabParam = 0.0f;  // aim-handle distance captured at grab time
    // True for the frame(s) the mouse is hovering or dragging the nav gizmo above — set inside
    // DrawViewGizmo() (called before HandleViewportPicking() in Draw()) so picking can skip
    // starting a box-select/pick from a click that's actually meant for the nav gizmo. The nav
    // gizmo's own overlay window is NoInputs (so it doesn't steal WantCaptureMouse from the
    // rest of the viewport), so without this its clicks fell straight through to picking.
    bool m_ViewGizmoBlocking = false;

    mutable KitBoxCache m_KitBoxCache;
    std::string m_PrefabGhostPath;
    std::vector<EditorLayer::DragPreview::Part> m_PrefabGhostParts;

    EditorLayer::CameraPose m_LookThroughRestore;
};
